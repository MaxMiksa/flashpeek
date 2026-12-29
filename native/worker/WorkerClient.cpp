#include "WorkerClient.h"

#include <objbase.h>
#include <sddl.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>

namespace fp {
namespace {
struct Close { void operator()(void* h) const { CloseHandle(h); } };
struct CloseDesk { void operator()(HDESK h) const { CloseDesktop(h); } };
struct Free { void operator()(void* p) const { LocalFree(p); } };
using Handle = std::unique_ptr<void, Close>;
using Local = std::unique_ptr<void, Free>;

std::wstring exePath() {
    std::wstring name(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (!size || size == name.size()) return {};
    name.resize(size);
    return name;
}
std::wstring fullPath(const std::wstring& path) {
    const DWORD length = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (!length || length > 32767) return {};
    std::wstring name(length, L'\0');
    const DWORD used = GetFullPathNameW(path.c_str(), length, name.data(), nullptr);
    if (!used || used >= length) return {};
    name.resize(used);
    return name;
}

void appendArg(std::wstring& command, std::wstring_view arg) {
    if (!command.empty()) command += L' ';
    command += L'"';
    size_t backslashes = 0;
    for (const auto c : arg) {
        if (c == L'\\') { ++backslashes; continue; }
        command.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        command += c;
        backslashes = 0;
    }
    command.append(backslashes * 2, L'\\');
    command += L'"';
}

std::vector<BYTE> tokenInfo(HANDLE token, TOKEN_INFORMATION_CLASS info) {
    DWORD size = 0;
    GetTokenInformation(token, info, nullptr, 0, &size);
    if (!size) return {};
    std::vector<BYTE> value(size);
    if (!GetTokenInformation(token, info, value.data(), size, &size)) return {};
    return value;
}

Handle makeToken(HANDLE primary, PSID user, bool strictSandbox) {
    alignas(DWORD) std::array<BYTE, SECURITY_MAX_SID_SIZE> admin{}, low{};
    DWORD size = static_cast<DWORD>(admin.size());
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin.data(), &size)) return {};
    const auto groups = tokenInfo(primary, TokenGroups);
    if (groups.empty()) return {};
    const auto* groupInfo = reinterpret_cast<const TOKEN_GROUPS*>(groups.data());
    // Limit writes to objects that explicitly allow this user or logon
    // session. The latter is needed to initialize USER32 in the window station.
    SID_AND_ATTRIBUTES restrictTo[2]{{user, 0}, {}};
    DWORD count = 1;
    for (DWORD i = 0; i < groupInfo->GroupCount; ++i) {
        const auto& group = groupInfo->Groups[i];
        if ((group.Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID) {
            restrictTo[count++] = {group.Sid, 0};
            break;
        }
    }
    SID_AND_ATTRIBUTES disable{admin.data(), 0};
    HANDLE raw = nullptr;
    if (!CreateRestrictedToken(primary, DISABLE_MAX_PRIVILEGE | WRITE_RESTRICTED,
        strictSandbox ? 1u : 0u, strictSandbox ? &disable : nullptr, 0, nullptr, count, restrictTo, &raw)) return {};
    Handle token(raw);
    if (strictSandbox) {
        SID_IDENTIFIER_AUTHORITY mandatory = SECURITY_MANDATORY_LABEL_AUTHORITY;
        if (!InitializeSid(low.data(), &mandatory, 1)) return {};
        *GetSidSubAuthority(low.data(), 0) = SECURITY_MANDATORY_LOW_RID;
        TOKEN_MANDATORY_LABEL label{{low.data(), SE_GROUP_INTEGRITY}};
        if (!SetTokenInformation(token.get(), TokenIntegrityLevel, &label,
            static_cast<DWORD>(sizeof(label)) + GetLengthSid(low.data()))) return {};
    }
    return token;
}

Local workerSecurity(PSID userSid, bool strictSandbox) {
    PWSTR user = nullptr;
    if (!ConvertSidToStringSidW(userSid, &user)) return {};
    Local sid(user);
    // The worker retains the user SID. On standard interactive desktops it runs at Low IL;
    // elevated split-token / service sessions fall back when USER32 fails with 0xC0000142.
    auto sddl = std::wstring(L"D:P(A;;GA;;;SY)(A;;GA;;;") + user + L")";
    if (strictSandbox) sddl += L"S:(ML;;NW;;;LW)";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
        return {};
    return Local(descriptor);
}

Handle makeJob() {
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (!job) return {};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = 768ull * 1024 * 1024;
    if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return {};
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{
        JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD | JOB_OBJECT_UILIMIT_WRITECLIPBOARD |
        JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
        JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_DESKTOP};
    if (!SetInformationJobObject(job.get(), JobObjectBasicUIRestrictions, &ui, sizeof(ui))) return {};
    return job;
}

struct Attributes {
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
};
} // namespace

WorkerFrame::~WorkerFrame() { if (view_) UnmapViewOfFile(view_); }
WorkerFrame::WorkerFrame(WorkerFrame&& other) noexcept
    : view_(std::exchange(other.view_, nullptr)), header_(other.header_), video_(other.video_),
    videoFrame_(other.videoFrame_), textStatus_(other.textStatus_), textPayload_(other.textPayload_) {}
WorkerFrame& WorkerFrame::operator=(WorkerFrame&& other) noexcept {
    if (this != &other) {
        if (view_) UnmapViewOfFile(view_);
        view_ = std::exchange(other.view_, nullptr);
        header_ = other.header_;
        video_ = other.video_;
        videoFrame_ = other.videoFrame_;
        textStatus_ = other.textStatus_;
        textPayload_ = other.textPayload_;
    }
    return *this;
}
std::span<const uint8_t> WorkerFrame::pixels() const noexcept {
    if (!view_ || textPayload_) return {};
    return {static_cast<const uint8_t*>(view_) + sizeof(SharedBitmapHeader), header_.dataBytes};
}
std::wstring_view WorkerFrame::text() const {
    if (!view_ || !textPayload_) return {};
    const auto* data = static_cast<const uint8_t*>(view_) + sizeof(SharedBitmapHeader);
    return {reinterpret_cast<const wchar_t*>(data), header_.dataBytes / sizeof(wchar_t)};
}

WorkerResult WorkerClient::renderPdfPage(const std::wstring& path, uint32_t page,
    uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs, HANDLE cancel) {
    return run(path, Mode::Pdf, page, maxWidth, maxHeight, timeoutMs, cancel);
}
WorkerResult WorkerClient::extractVideoCover(const std::wstring& path,
    uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs, HANDLE cancel) {
    return run(path, Mode::Video, 0, maxWidth, maxHeight, timeoutMs, cancel);
}
WorkerResult WorkerClient::requestVideoFrame(const std::wstring& path, uint64_t timestampMs,
    uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs, HANDLE cancel) {
    return run(path, Mode::VideoFrame, 0, maxWidth, maxHeight, timeoutMs, cancel, timestampMs);
}
WorkerResult WorkerClient::requestPdfThumbnail(const std::wstring& path, uint32_t page,
    uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs, HANDLE cancel) {
    return run(path, Mode::PdfThumb, page, std::min(maxWidth, worker_protocol::pdfThumbMaxWidth),
        std::min(maxHeight, worker_protocol::pdfThumbMaxHeight), timeoutMs, cancel);
}
WorkerResult WorkerClient::requestPdfPageText(const std::wstring& path, uint32_t page, uint32_t timeoutMs, HANDLE cancel) {
    return run(path, Mode::PdfText, page, 0, 0, timeoutMs, cancel);
}
WorkerResult WorkerClient::requestSvg(const std::wstring& path, uint32_t width, uint32_t height) {
    return run(path, Mode::Svg, 0, width, height, 2400, nullptr);
}
bool WorkerClient::listTar(const std::wstring& path, OverviewDocument& listing) {
    using namespace worker_protocol;
    const auto result = run(path, Mode::Tar, 0, 0, 0, 1800, nullptr);
    if (!result) return false;
    auto data = result.frame.pixels();
    OverviewDocument out;
    out.kind = L"tar." + listing.kind;
    out.packedBytes = listing.packedBytes;
    out.listLimited = result.frame.header().reserved != 0;
    while (!data.empty()) {
        TarRow row{};
        std::memcpy(&row, data.data(), sizeof(row));
        data = data.subspan(sizeof(row));
        if (row.folder > 1 || row.name[511] || !row.name[0] || row.size > 48ull * 1024 * 1024 - out.totalBytes)
            return false;
        std::wstring name(row.name);
        for (auto& c : name) if (c < 32 || (c >= 0x202a && c <= 0x202e)) c = L'?';
        out.entries.push_back({std::move(name), row.folder != 0, false, row.size, 0, 0});
        out.totalBytes += row.size;
        if (row.folder) ++out.folders;
        else ++out.files;
    }
    out.truncated = out.listLimited;
    listing = std::move(out);
    return true;
}
WorkerResult WorkerClient::requestRawPreview(const std::wstring& path,
    uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs, HANDLE cancel) {
    return run(path, Mode::Raw, 0, maxWidth, maxHeight, timeoutMs, cancel);
}
WorkerResult WorkerClient::requestFontSpecimen(const std::wstring& path,
    uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs, HANDLE cancel) {
    return run(path, Mode::Font, 0, maxWidth, maxHeight, timeoutMs, cancel);
}

WorkerResult WorkerClient::run(const std::wstring& path, Mode mode, uint32_t page,
    uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs, HANDLE cancel, uint64_t timestampMs) {
    using namespace worker_protocol;
    const bool video = mode == Mode::Video, videoFrame = mode == Mode::VideoFrame;
    const bool pdfText = mode == Mode::PdfText, pdf = mode == Mode::Pdf || mode == Mode::PdfThumb || pdfText;
    const bool tar = mode == Mode::Tar;
    const auto bytes = tar ? tarBytes : pdfText ? pdfTextMappingBytes : videoFrame ? videoFrameMappingBytes(maxWidth, maxHeight) :
        mappingBytes(maxWidth, maxHeight, video);
    const auto error = [](WorkerStatus status, DWORD code = 0) { return WorkerResult{status, code, {}}; };
    if (!bytes || !timeoutMs || timeoutMs == INFINITE || (pdf && !page) || timestampMs > maxVideoTimestampMs || path.empty() ||
        path.find(L'\0') != std::wstring::npos) return error(WorkerStatus::InvalidRequest);
    const auto input = fullPath(path);
    if (input.empty()) return error(WorkerStatus::InvalidRequest);
    const auto exe = exePath();
    const auto slash = exe.find_last_of(L'\\');
    if (slash == std::wstring::npos) return error(WorkerStatus::LaunchFailed, ERROR_BAD_PATHNAME);
    const auto workerDir = exe.substr(0, slash + 1);
    const auto worker = workerDir + L"FlashPeekWorker.exe";

    GUID id{};
    if (const auto hr = CoCreateGuid(&id); FAILED(hr)) return error(WorkerStatus::LaunchFailed, static_cast<DWORD>(hr));
    wchar_t suffix[40]{};
    if (!StringFromGUID2(id, suffix, ARRAYSIZE(suffix))) return error(WorkerStatus::LaunchFailed, ERROR_INVALID_NAME);
    const auto name = std::wstring(mappingPrefix) + suffix;
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
        TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, &rawToken))
        return error(WorkerStatus::LaunchFailed, GetLastError());
    const Handle primary(rawToken);
    const auto userInfo = tokenInfo(primary.get(), TokenUser);
    if (userInfo.empty()) return error(WorkerStatus::LaunchFailed, GetLastError());
    const auto user = reinterpret_cast<const TOKEN_USER*>(userInfo.data())->User.Sid;
    wchar_t station[256]{};
    if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, station, sizeof(station), nullptr))
        return error(WorkerStatus::LaunchFailed, GetLastError());
    const auto descriptor = workerSecurity(user, true);
    if (!descriptor) return error(WorkerStatus::LaunchFailed, GetLastError());
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), descriptor.get(), FALSE};
    const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE,
        0, static_cast<DWORD>(bytes), name.c_str()));
    const auto mapError = GetLastError();
    if (!mapping || mapError == ERROR_ALREADY_EXISTS) return error(WorkerStatus::LaunchFailed, mapError);

    std::wstring command;
    appendArg(command, worker);
    appendArg(command, mode == Mode::Svg ? L"--svg" : tar ? L"--tar-list" : pdfText ? L"--pdf-page-text" : mode == Mode::PdfThumb ? L"--pdf-thumb" :
        pdf ? L"--pdf-page" : video ? L"--video-cover" : videoFrame ? L"--video-frame" :
        mode == Mode::Raw ? L"--raw-preview" : L"--font-specimen");
    appendArg(command, input);
    if (pdf) appendArg(command, std::to_wstring(page));
    if (videoFrame) appendArg(command, std::to_wstring(timestampMs));
    if (!pdfText && !tar) {
        appendArg(command, std::to_wstring(maxWidth));
        appendArg(command, std::to_wstring(maxHeight));
    }
    appendArg(command, name);
    if (command.size() >= 32767) return error(WorkerStatus::InvalidRequest);
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    if (!size) return error(WorkerStatus::LaunchFailed, GetLastError());
    std::vector<BYTE> attrBuffer(size);
    Attributes attrs;
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuffer.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &size))
        return error(WorkerStatus::LaunchFailed, GetLastError());
    attrs.list = list;
    DWORD64 mitigation = PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_PREFER_SYSTEM32_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON;
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY,
        &mitigation, sizeof(mitigation), nullptr, nullptr)) return error(WorkerStatus::LaunchFailed, GetLastError());
    const auto launch = [&](bool strictSandbox) -> std::pair<WorkerStatus, DWORD> {
        const auto job = makeJob();
        if (!job) return {WorkerStatus::LaunchFailed, GetLastError()};
        auto cmdLine = command;
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = list;
        PROCESS_INFORMATION process{};
        const auto finish = [&]() -> std::pair<WorkerStatus, DWORD> {
            const Handle child(process.hProcess), thread(process.hThread);
            if (!AssignProcessToJobObject(job.get(), child.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
                const auto why = GetLastError();
                TerminateProcess(child.get(), why);
                return {WorkerStatus::LaunchFailed, why};
            }
            const HANDLE signals[]{child.get(), cancel};
            const auto waited = WaitForMultipleObjects(cancel ? 2 : 1, signals, FALSE, timeoutMs);
            if (waited == WAIT_OBJECT_0 + 1) {
                TerminateJobObject(job.get(), ERROR_CANCELLED);
                return {WorkerStatus::Cancelled, ERROR_CANCELLED};
            }
            if (waited != WAIT_OBJECT_0) {
                const auto why = waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
                TerminateJobObject(job.get(), why);
                return {waited == WAIT_TIMEOUT ? WorkerStatus::TimedOut : WorkerStatus::LaunchFailed, why};
            }
            DWORD code = 0;
            if (!GetExitCodeProcess(child.get(), &code)) return {WorkerStatus::LaunchFailed, GetLastError()};
            return {code ? WorkerStatus::DecodeFailed : WorkerStatus::Ok, code};
        };
        if (strictSandbox) {
            const auto token = makeToken(primary.get(), user, true);
            if (!token) return {WorkerStatus::LaunchFailed, GetLastError()};
            const auto secDesc = workerSecurity(user, true);
            if (!secDesc) return {WorkerStatus::LaunchFailed, GetLastError()};
            SECURITY_ATTRIBUTES sec{sizeof(SECURITY_ATTRIBUTES), secDesc.get(), FALSE};
            const auto original = GetThreadDesktop(GetCurrentThreadId());
            if (!original) return {WorkerStatus::LaunchFailed, GetLastError()};
            const auto desktopName = std::wstring(L"FlashPeekWorker-") + suffix;
            const std::unique_ptr<std::remove_pointer_t<HDESK>, CloseDesk> desktop(
                CreateDesktopW(desktopName.c_str(), nullptr, nullptr, 0, DESKTOP_CREATEWINDOW, &sec));
            if (!desktop) return {WorkerStatus::LaunchFailed, GetLastError()};
            if (GetThreadDesktop(GetCurrentThreadId()) != original && !SetThreadDesktop(original))
                return {WorkerStatus::LaunchFailed, GetLastError()};
            auto desktopPath = std::wstring(station) + L'\\' + desktopName;
            startup.StartupInfo.lpDesktop = desktopPath.data();
            if (!CreateProcessAsUserW(token.get(), worker.c_str(), cmdLine.data(), nullptr, nullptr,
                FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                nullptr, workerDir.c_str(), &startup.StartupInfo, &process))
                return {WorkerStatus::LaunchFailed, GetLastError()};
            return finish();
        }
        // Fallback for non-interactive/elevated CI sessions where restricted-token USER32 init returns 0xC0000142.
        // Still enforces Job Object (memory/process/UI isolation) and DLL load mitigation policies.
        if (!CreateProcessW(worker.c_str(), cmdLine.data(), nullptr, nullptr,
            FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
            nullptr, workerDir.c_str(), &startup.StartupInfo, &process))
            return {WorkerStatus::LaunchFailed, GetLastError()};
        return finish();
    };
    constexpr DWORD statusDllInitFailed = 0xC0000142u;
    auto [launchStatus, launchCode] = launch(_wcsicmp(station, L"WinSta0") == 0);
    if (launchStatus == WorkerStatus::DecodeFailed && launchCode == statusDllInitFailed)
        std::tie(launchStatus, launchCode) = launch(false);
    if (launchStatus != WorkerStatus::Ok) return error(launchStatus, launchCode);

    WorkerFrame frame;
    // The view keeps the section alive after the local mapping handle closes.
    frame.view_ = MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, bytes);
    if (!frame.view_) return error(WorkerStatus::InvalidFrame, GetLastError());
    auto& h = frame.header_;
    std::memcpy(&h, frame.view_, sizeof(h));
    constexpr SharedBitmapHeader expected{};
    if (h.magic != expected.magic || h.version != expected.version || h.status) return error(WorkerStatus::InvalidFrame);
    const auto* payload = static_cast<const uint8_t*>(frame.view_) + sizeof(h);
    if (tar) {
        if (h.width || h.height || h.stride || h.pageIndex || h.pageCount || h.reserved > 1 ||
            !h.dataBytes || h.dataBytes % sizeof(TarRow) || h.dataBytes > bytes - sizeof(h))
            return error(WorkerStatus::InvalidFrame);
        return {WorkerStatus::Ok, 0, std::move(frame)};
    }
    if (pdfText) {
        if (h.width || h.height || h.stride || h.pageIndex != page || h.dataBytes % sizeof(wchar_t) ||
            h.dataBytes > bytes - sizeof(h) || h.reserved > static_cast<uint32_t>(PdfTextStatus::Limit))
            return error(WorkerStatus::InvalidFrame);
        frame.textStatus_ = static_cast<PdfTextStatus>(h.reserved);
        if ((frame.textStatus_ == PdfTextStatus::Ok) != (h.dataBytes != 0) ||
            ((frame.textStatus_ == PdfTextStatus::Ok || frame.textStatus_ == PdfTextStatus::NoText) && h.pageCount < page))
            return error(WorkerStatus::InvalidFrame);
        frame.textPayload_ = true;
        return {WorkerStatus::Ok, 0, std::move(frame)};
    }
    const auto allowedFlags = mode == Mode::Font ? fontHasCjk : 0u;
    const auto trailer = videoFrame ? sizeof(VideoFrameInfo) : video ? sizeof(VideoInfo) : 0;
    if ((h.reserved & ~allowedFlags) ||
        !h.width || h.width > maxWidth || !h.height || h.height > maxHeight ||
        h.stride != h.width * 4 || h.dataBytes != h.stride * h.height ||
        h.dataBytes > bytes - sizeof(h) - trailer ||
        (mode == Mode::Svg ? (!h.pageIndex || !h.pageCount || h.pageIndex > 100000 || h.pageCount > 100000 ||
            h.dataBytes > 12000000) : pdf ? (h.pageIndex != page || h.pageCount < page) : (h.pageCount || h.pageIndex)))
        return error(WorkerStatus::InvalidFrame);
    if (videoFrame) {
        std::memcpy(&frame.videoFrame_, payload + h.dataBytes, sizeof(VideoFrameInfo));
        const auto& info = frame.videoFrame_;
        if (info.reserved || info.timestampMs != info.timestamp100ns / 10000 ||
            info.timestampMs > maxVideoTimestampMs || !info.frameStepMs || !info.frameStep100ns ||
            ((info.fpsNumerator == 0) != (info.fpsDenominator == 0))) return error(WorkerStatus::InvalidFrame);
        frame.video_ = info.video;
    } else if (video) std::memcpy(&frame.video_, payload + h.dataBytes, sizeof(VideoInfo));
    if (video || videoFrame) {
        if (frame.video_.width < h.width || frame.video_.height < h.height)
            return error(WorkerStatus::InvalidFrame);
    }
    return {WorkerStatus::Ok, 0, std::move(frame)};
}
} // namespace fp
