#include "MediaSupport.h"
#include <winternl.h>
#include <vector>

namespace preview_media {
namespace {
constexpr ULONG diskOptions = FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE |
    FILE_OPEN_REPARSE_POINT | FILE_OPEN_NO_RECALL;

struct LocalPath {
    File root{INVALID_HANDLE_VALUE};
    UNICODE_STRING relative{};
    OBJECT_ATTRIBUTES attributes{};

    explicit LocalPath(const wchar_t* path) {
        const std::wstring_view input(path);
        require(input.size() >= 4 && input.size() <= 32760 && input[1] == L':' && input[2] == L'\\' &&
            ((input[0] >= L'A' && input[0] <= L'Z') || (input[0] >= L'a' && input[0] <= L'z')) &&
            input.find_first_of(L":/\"*?<>|", 2) == std::wstring_view::npos);
        for (size_t at = 3; at < input.size();) {
            const auto end = std::min(input.find(L'\\', at), input.size());
            require(end > at && input[end - 1] != L'.' && input[end - 1] != L' ' && end != input.size() - 1);
            at = end + 1;
        }
        const wchar_t rootPath[] = {input[0], L':', L'\\', 0};
        const auto drive = GetDriveTypeW(rootPath);
        require(drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_CDROM || drive == DRIVE_RAMDISK);
        // Reject junctions, symlinks and mount points during the actual open,
        // not with a separate attribute check that the path can race.
        root.handle = CreateFileW(rootPath, FILE_TRAVERSE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        checkWin(root.handle != INVALID_HANDLE_VALUE);
        const auto bytes = static_cast<USHORT>((input.size() - 3) * sizeof(wchar_t));
        relative = {bytes, bytes, const_cast<wchar_t*>(path + 3)};
        attributes = {sizeof(attributes), root.handle, &relative, OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE,
            nullptr, nullptr};
    }
};

BY_HANDLE_FILE_INFORMATION validateDisk(HANDLE handle, const wchar_t* path) {
    require(GetFileType(handle) == FILE_TYPE_DISK);
    constexpr DWORD rejected = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT |
        FILE_ATTRIBUTE_OFFLINE | 0x00440000; // RecallOnOpen / RecallOnDataAccess
    BY_HANDLE_FILE_INFORMATION info{};
    require(GetFileInformationByHandle(handle, &info) && !(info.dwFileAttributes & rejected));
    const std::wstring_view input(path);
    std::vector<wchar_t> resolved(input.size() + 5);
    const DWORD len = GetFinalPathNameByHandleW(handle, resolved.data(),
        static_cast<DWORD>(resolved.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    require(len == input.size() + 4 && _wcsnicmp(resolved.data(), L"\\\\?\\", 4) == 0 &&
        _wcsicmp(resolved.data() + 4, path) == 0);
    return info;
}

DWORD WINAPI deadline(void* handle) {
    // A decoder can block inside a codec or an async WinRT call. Don't rely
    // on it cooperating with cancellation or returning to the calling thread.
    File timer(handle);
    WaitForSingleObject(timer.handle, INFINITE);
    TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
    return 0;
}
}

HANDLE openLocalDisk(const wchar_t* path, ULONGLONG& length) {
    LocalPath local(path);
    IO_STATUS_BLOCK io{};
    File file(INVALID_HANDLE_VALUE);
    const auto status = NtOpenFile(&file.handle, FILE_GENERIC_READ, &local.attributes, &io, FILE_SHARE_READ,
        diskOptions | FILE_RANDOM_ACCESS);
    if (status < 0) throw HRESULT_FROM_WIN32(RtlNtStatusToDosError(status));
    const auto info = validateDisk(file.handle, path);
    length = (ULONGLONG(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    require(length > 0);
    const auto handle = file.handle;
    file.handle = INVALID_HANDLE_VALUE;
    return handle;
}

void limitMemory(HANDLE job, SIZE_T bytes) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = bytes;
    checkWin(SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)));
}

HANDLE startLimits(bool capMemory) {
    File job(nullptr);
    if (capMemory) {
        job.handle = CreateJobObjectW(nullptr, nullptr);
        checkWin(job.handle != nullptr);
        limitMemory(job.handle, 160ull << 20);
        checkWin(AssignProcessToJobObject(job.handle, GetCurrentProcess()));
    }
    File timer(CreateWaitableTimerW(nullptr, TRUE, nullptr));
    checkWin(timer.handle != nullptr);
    LARGE_INTEGER relative{};
    relative.QuadPart = -5LL * 1000 * 10000; // Five seconds in units of 100 ns.
    checkWin(SetWaitableTimer(timer.handle, &relative, 0, nullptr, nullptr, FALSE));
    File watchdog(CreateThread(nullptr, 0, deadline, timer.handle, 0, nullptr));
    checkWin(watchdog.handle != nullptr);
    timer.handle = nullptr; // The watchdog owns the timer until process exit.
    const auto handle = job.handle;
    job.handle = nullptr;
    return handle;
}

void publish(IStream* bytes, const wchar_t* output) {
    STATSTG stat{};
    check(bytes->Stat(&stat, STATFLAG_NONAME));
    auto left = stat.cbSize.QuadPart;
    require(left != 0);
    if (left > maxOutputBytes) throw Limit::Bytes;
    seek(bytes);
    // Never overwrite a pre-existing file. Delete-on-close is part of the
    // create itself, so even a killed process can't leave a partial output.
    LocalPath local(output);
    File file(INVALID_HANDLE_VALUE);
    IO_STATUS_BLOCK io{};
    const auto status = NtCreateFile(&file.handle, FILE_GENERIC_WRITE | FILE_READ_ATTRIBUTES | DELETE,
        &local.attributes, &io, nullptr, FILE_ATTRIBUTE_NORMAL, 0, FILE_CREATE,
        diskOptions | FILE_DELETE_ON_CLOSE, nullptr, 0);
    if (status < 0) throw HRESULT_FROM_WIN32(RtlNtStatusToDosError(status));
    validateDisk(file.handle, output);
    BYTE buffer[16384];
    while (left) {
        const auto n = static_cast<DWORD>(std::min<ULONGLONG>(left, sizeof(buffer)));
        readExact(bytes, buffer, n);
        DWORD written = 0;
        checkWin(WriteFile(file.handle, buffer, n, &written, nullptr));
        require(written == n);
        left -= n;
    }
    FILE_DISPOSITION_INFO_EX keep{FILE_DISPOSITION_FLAG_ON_CLOSE | FILE_DISPOSITION_FLAG_DO_NOT_DELETE};
    checkWin(SetFileInformationByHandle(file.handle, FileDispositionInfoEx, &keep, sizeof(keep)));
}
}
