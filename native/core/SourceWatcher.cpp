#include "SourceWatcher.h"

#include <array>
#include <cstddef>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>

namespace fp {
namespace {
struct Close { void operator()(void* h) const { CloseHandle(h); } };
using Handle = std::unique_ptr<void, Close>;
constexpr DWORD changes = FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_FILE_NAME;
constexpr DWORD unavailable = FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_REPARSE_POINT |
    FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;

bool sameVersion(const FileIdentity& a, const FileIdentity& b) {
    return a.valid == b.valid && (!a.valid || (a.volumeSerial == b.volumeSerial && a.fileIndex == b.fileIndex &&
        a.size == b.size && a.lastWriteTime == b.lastWriteTime));
}

FileIdentity readIdentity(const std::wstring& path) {
    const auto raw = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return {};
    const Handle file(raw);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & (unavailable | FILE_ATTRIBUTE_DIRECTORY)) || GetFileType(file.get()) != FILE_TYPE_DISK)
        return {};
    return {(uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow,
        (uint64_t{info.ftLastWriteTime.dwHighDateTime} << 32) | info.ftLastWriteTime.dwLowDateTime,
        info.dwVolumeSerialNumber, (uint64_t{info.nFileIndexHigh} << 32) | info.nFileIndexLow, true};
}

bool localPath(std::wstring_view path) {
    if (path.starts_with(L"\\\\?\\")) path.remove_prefix(4);
    if (path.size() < 3 || path[1] != L':' || path[2] != L'\\' ||
        path.find_first_of(L":/*?\"<>|", 3) != path.npos) return false;
    const wchar_t root[]{path[0], L':', L'\\', 0};
    const auto drive = GetDriveTypeW(root);
    return drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_RAMDISK;
}

std::wstring absolute(const std::wstring& path) {
    if (path.empty() || path.find(L'\0') != path.npos) return {};
    std::wstring result(32768, L'\0');
    const auto length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(result.size()), result.data(), nullptr);
    if (!length || length >= result.size()) return {};
    result.resize(length);
    if (!localPath(result)) return {};
    if (!result.starts_with(L"\\\\?\\")) result.insert(0, L"\\\\?\\");
    return result;
}
} // namespace

struct SourceWatcher::State {
    Handle directory, changed, cancelled;
    OVERLAPPED read{};
    alignas(DWORD) std::array<BYTE, 16 * 1024> buffer{};
    std::wstring path, basename, shortName;
    Callback callback;
    DWORD debounceMs = 180;
    std::mutex baselineMutex;
    FileIdentity baseline;
    std::mutex callbackMutex;
    uint64_t generation = 0;
    bool retry = false;

    bool arm() {
        ResetEvent(changed.get());
        read = {};
        read.hEvent = changed.get();
        return ReadDirectoryChangesW(directory.get(), buffer.data(), static_cast<DWORD>(buffer.size()),
            FALSE, changes, nullptr, &read, nullptr) != FALSE;
    }

    void drain() {
        CancelIoEx(directory.get(), &read);
        DWORD ignored{};
        GetOverlappedResult(directory.get(), &read, &ignored, TRUE);
    }

    bool matches(DWORD bytes) const {
        // Zero bytes means overflow: recheck the file without trusting the change list.
        if (!bytes || bytes > buffer.size()) return true;
        size_t at = 0;
        constexpr auto prefix = offsetof(FILE_NOTIFY_INFORMATION, FileName);
        while (bytes - at >= prefix) {
            const auto* event = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data() + at);
            if ((event->FileNameLength & 1) || event->FileNameLength > bytes - at - prefix) return true;
            const auto count = static_cast<int>(event->FileNameLength / sizeof(wchar_t));
            const auto equal = [&](const std::wstring& name) {
                return count > 0 && count == static_cast<int>(name.size()) &&
                    CompareStringOrdinal(event->FileName, count, name.c_str(), count, TRUE) == CSTR_EQUAL;
            };
            if (equal(basename) || equal(shortName)) return true;
            const auto next = event->NextEntryOffset;
            if (!next) return false;
            if (next < prefix + event->FileNameLength || next > bytes - at || (next % alignof(DWORD))) return true;
            at += next;
        }
        return true;
    }

    void refresh(bool checkPath) {
        if (WaitForSingleObject(cancelled.get(), 0) == WAIT_OBJECT_0) return;
        uint64_t version;
        {
            std::lock_guard lock(baselineMutex);
            version = generation;
        }
        const auto identity = checkPath ? readIdentity(path) : FileIdentity{};
        {
            std::lock_guard lock(baselineMutex);
            if (version != generation) {
                // A save raced this probe. Reconcile again after the debounce window.
                if (checkPath) retry = true;
                return;
            }
            if (sameVersion(baseline, identity)) return;
            baseline = identity;
        }
        if (WaitForSingleObject(cancelled.get(), 0) == WAIT_OBJECT_0) return;
        std::lock_guard lock(callbackMutex);
        try { if (callback) callback(identity.valid); } catch (...) {}
    }

    void watch() {
        const HANDLE signals[]{cancelled.get(), changed.get()};
        // Reconcile the supplied baseline after the subscription is armed too.
        uint64_t due = GetTickCount64() + debounceMs;
        for (;;) {
            const auto now = GetTickCount64();
            if (due && now >= due) {
                if (WaitForSingleObject(cancelled.get(), 0) == WAIT_OBJECT_0) break;
                refresh(true);
                due = std::exchange(retry, false) ? GetTickCount64() + debounceMs : 0;
                continue;
            }
            const auto result = WaitForMultipleObjects(ARRAYSIZE(signals), signals, FALSE,
                due ? static_cast<DWORD>(due - now) : INFINITE);
            if (result == WAIT_TIMEOUT) continue;
            if (result != WAIT_OBJECT_0 + 1) break;
            DWORD length{};
            const auto complete = GetOverlappedResult(directory.get(), &read, &length, FALSE);
            if (!complete && GetLastError() != ERROR_NOTIFY_ENUM_DIR) {
                refresh(false);
                return;
            }
            // Re-arm before checking metadata (or calling client code).
            if (!complete || matches(length)) due = GetTickCount64() + debounceMs;
            if (!arm()) {
                refresh(false);
                return;
            }
        }
        drain();
    }
};

SourceWatcher::SourceWatcher() = default;
SourceWatcher::~SourceWatcher() { stop(); }

bool SourceWatcher::start(const std::wstring& filePath, const FileIdentity& baseline, Callback callback, DWORD debounceMs) {
    stop();
    auto path = absolute(filePath);
    if (path.empty() || !callback) return false;
    const auto slash = path.find_last_of(L'\\');
    if (slash == path.npos || slash + 1 == path.size()) return false;
    const auto directory = path.substr(0, slash == 6 ? slash + 1 : slash);
    const auto raw = CreateFileW(directory.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED | FILE_FLAG_OPEN_NO_RECALL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    Handle pinned(raw);
    std::wstring resolved(32768, L'\0');
    const auto size = GetFinalPathNameByHandleW(pinned.get(), resolved.data(), static_cast<DWORD>(resolved.size()),
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!size || size >= resolved.size()) return false;
    resolved.resize(size);
    if (!localPath(resolved)) return false;
    auto state = std::make_shared<State>();
    state->directory = std::move(pinned);
    state->changed.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    state->cancelled.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!state->changed || !state->cancelled) return false;
    state->basename = path.substr(slash + 1);
    if (resolved.back() != L'\\') resolved += L'\\';
    state->path = resolved + state->basename;
    // Some file systems deliver a short name even if the watched path is long.
    std::wstring shortPath(32768, L'\0');
    const auto shortSize = GetShortPathNameW(state->path.c_str(), shortPath.data(), static_cast<DWORD>(shortPath.size()));
    if (shortSize && shortSize < shortPath.size()) {
        shortPath.resize(shortSize);
        state->shortName = shortPath.substr(shortPath.find_last_of(L'\\') + 1);
    }
    state->baseline = baseline;
    state->callback = std::move(callback);
    state->debounceMs = debounceMs;
    if (!state->arm()) return false;
    try { std::thread([state] { state->watch(); }).detach(); }
    catch (...) {
        state->drain();
        return false;
    }
    state_ = std::move(state);
    return true;
}

void SourceWatcher::markSelfSave(const FileIdentity& newIdentity) {
    if (!state_ || !newIdentity.valid) return;
    std::lock_guard lock(state_->baselineMutex);
    ++state_->generation;
    state_->baseline = newIdentity;
}

void SourceWatcher::stop() noexcept {
    if (!state_) return;
    SetEvent(state_->cancelled.get());
    // The watch thread owns the OVERLAPPED until drain() completes.
    CancelIoEx(state_->directory.get(), nullptr);
    {
        std::lock_guard lock(state_->callbackMutex);
        state_->callback = {};
    }
    state_.reset();
}
} // namespace fp
