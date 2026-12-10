#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <sddl.h>
#include <cstdint>
#include <tlhelp32.h>
#include <psapi.h>
#include <algorithm>
#include <functional>
#include <cstdio>
#include <string>
#include <string_view>
#include "../ProcessArguments.h"
#include "../ShellIconTheme.h"
#include "ForegroundActivation.h"
#include "LaunchArguments.h"
#include "PolicySync.h"
#include "PrimeWindow.h"

namespace {
constexpr std::wstring_view dismissFlag = L"--dismiss-preview=";
constexpr wchar_t runnerChannel[] = L"nsh.app.dev.flashpeek.windows.v2";
constexpr wchar_t warmStandbyEnv[] = L"FLASHPEEK_WARM_STANDBY_MS";

DWORD standbyMs(std::wstring_view value) {
    constexpr DWORD defaultMs = 2500, maxMs = 5000;
    if (value.empty()) return defaultMs;
    DWORD ms = 0;
    for (auto c : value) {
        if (c < L'0' || c > L'9') return defaultMs;
        if (ms <= maxMs) ms = ms * 10 + (c - L'0');
    }
    return ms > maxMs ? maxMs : ms;
}

bool begins(std::wstring_view text, std::wstring_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool protocolArgument(std::wstring_view text) {
    constexpr std::wstring_view extension = L".previewreq";
    const bool absolute = text.size() > 2 && ((text[1] == L':' && (text[2] == L'\\' || text[2] == L'/')) ||
        text.substr(0, 2) == L"\\\\" || text.substr(0, 2) == L"//");
    return begins(text, dismissFlag) || (absolute && text.size() >= extension.size() &&
        !_wcsnicmp(text.data() + text.size() - extension.size(), extension.data(), extension.size()));
}

bool requestPath(std::wstring& path, const std::wstring& root) {
    for (auto& c : path) if (c == L'/') c = L'\\';
    if (path.size() < root.size() || _wcsnicmp(path.c_str(), root.c_str(), root.size())) return false;
    auto relative = std::wstring_view(path).substr(root.size());
    for (auto host : {std::wstring_view(L"windows\\"), std::wstring_view(L"cli\\")}) {
        if (!begins(relative, host)) continue;
        relative.remove_prefix(host.size());
        if (begins(relative, L"v2\\")) {
            relative.remove_prefix(3);
            if (begins(relative, L"sessions\\")) relative.remove_prefix(9);
        }
        break;
    }
    if (relative.size() < 36 || relative.substr(36) != L"\\request.previewreq") return false;
    for (size_t i = 0; i < 36; ++i) {
        const auto c = relative[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != L'-') return false; }
        else if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return false;
    }
    return true;
}

struct Request { std::wstring path; bool dismiss; bool space; };

bool parse(const std::wstring& root, std::wstring_view first, std::wstring_view second, int count, Request& out) {
    const bool dismiss = begins(first, dismissFlag), space = count == 2 && second == L"--space";
    if (count != 1 && !(space && dismiss)) return false;
    std::wstring path(dismiss ? first.substr(dismissFlag.size()) : first);
    if (!requestPath(path, root)) return false;
    out = {std::move(path), dismiss, space};
    return true;
}

bool exists(const std::wstring& file) {
    const DWORD attrs = GetFileAttributesW(file.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

bool terminal(const std::wstring& folder, bool alreadyRecycling) {
    return GetFileAttributesW(folder.c_str()) == INVALID_FILE_ATTRIBUTES || exists(folder + L"cancelled") ||
        exists(folder + L"blocked") || exists(folder + L"closed") || exists(folder + L"failed") ||
        (!alreadyRecycling && exists(folder + L"recycle"));
}

bool plainDirectory(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool launchable(const std::wstring& root, const std::wstring& path) {
    const auto folder = path.substr(0, path.rfind(L'\\') + 1);
    for (auto end = folder.find(L'\\', root.size() + 1); end != std::wstring::npos; end = folder.find(L'\\', end + 1))
        if (!plainDirectory(folder.substr(0, end))) return false;
    const auto relative = std::wstring_view(folder).substr(root.size() + 1);
    if (begins(relative, L"cli\\v2\\sessions\\") || begins(relative, L"windows\\v2\\sessions\\")) {
        const auto scope = folder.substr(0, folder.rfind(L'\\', folder.size() - 2));
        if (!plainDirectory(scope + L"\\leases")) return false;
    }
    return !terminal(folder, true) && exists(path);
}

bool compatibleRunner(HWND window) {
    return GetPropW(window, runnerChannel) != nullptr;
}

struct Handle {
    HANDLE value;
    explicit Handle(HANDLE value) : value(value) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

std::wstring cliPipeName(const std::wstring& host, DWORD session) {
    Handle token(nullptr);
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value)) return {};
    DWORD size = 0;
    GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
    if (!size) return {};
    std::vector<BYTE> user(size);
    if (!GetTokenInformation(token.value, TokenUser, user.data(), size, &size)) return {};
    wchar_t* sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid)) return {};
    std::wstring name = L"\\\\.\\pipe\\FlashPeek.Cli.v1.";
    name += sid;
    LocalFree(sid);
    const int length = static_cast<int>(host.size());
    const int capacity = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, host.data(), length,
        nullptr, 0, nullptr, nullptr, 0);
    if (!capacity) return {};
    std::wstring canonical(capacity, L'\0');
    const int chars = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, host.data(), length,
        canonical.data(), capacity, nullptr, nullptr, 0);
    if (!chars) return {};
    uint64_t hash = 14695981039346656037ULL;
    for (int i = 0; i < chars; ++i) hash = (hash ^ canonical[i]) * 1099511628211ULL;
    wchar_t suffix[40]{};
    swprintf_s(suffix, L".%lu.%016llx", session, static_cast<unsigned long long>(hash));
    return name + suffix;
}

#ifndef PREVIEW_LAUNCHER_TEST
bool redirected(HANDLE handle) {
    DWORD mode = 0;
    return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN &&
        !GetConsoleMode(handle, &mode);
}

struct CliStreams {
    Handle console{nullptr};
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE), error = GetStdHandle(STD_ERROR_HANDLE);

    CliStreams() {
        if (!redirected(output) || !redirected(error)) {
            if (AttachConsole(ATTACH_PARENT_PROCESS) || GetLastError() == ERROR_ACCESS_DENIED)
                console.value = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr, OPEN_EXISTING, 0, nullptr);
            if (!redirected(output)) output = console.value;
            if (!redirected(error)) error = console.value;
        }
    }

    void write(HANDLE target, std::string_view message) const {
        if (!target || target == INVALID_HANDLE_VALUE || message.empty()) return;
        if (target == console.value) {
            const auto size = static_cast<int>(message.size());
            const auto count = MultiByteToWideChar(CP_UTF8, 0, message.data(), size, nullptr, 0);
            if (!count) return;
            std::wstring wide(count, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, message.data(), size, wide.data(), count);
            DWORD written;
            WriteConsoleW(target, wide.data(), count, &written, nullptr);
        } else {
            DWORD written = 0;
            for (size_t offset = 0; offset < message.size(); offset += written)
                if (!WriteFile(target, message.data() + offset, static_cast<DWORD>(message.size() - offset),
                    &written, nullptr) || !written) break;
        }
    }

    void report(std::string_view message) const { write(error, message); }
};

struct HandleList {
    LPPROC_THREAD_ATTRIBUTE_LIST value = nullptr;
    ~HandleList() {
        if (value) {
            DeleteProcThreadAttributeList(value);
            HeapFree(GetProcessHeap(), 0, value);
        }
    }
    template<size_t N> bool init(HANDLE (&handles)[N]) {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        auto list = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, bytes));
        if (!list) return false;
        if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) {
            HeapFree(GetProcessHeap(), 0, list);
            return false;
        }
        value = list;
        return UpdateProcThreadAttribute(value, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles, sizeof(handles), nullptr, nullptr) != FALSE;
    }
};

struct Change {
    HANDLE value;
    explicit Change(const std::wstring& folder, bool watch = true) : value(watch ?
        FindFirstChangeNotificationW(folder.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME |
            FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE) : INVALID_HANDLE_VALUE) {}
    ~Change() { if (value != INVALID_HANDLE_VALUE) FindCloseChangeNotification(value); }
    Change(const Change&) = delete;
    Change& operator=(const Change&) = delete;
};

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &value))) return {};
    std::wstring path(value);
    CoTaskMemFree(value);
    return path;
}

bool isRunner(DWORD processId, const std::wstring& runner);

bool pipeTransfer(HANDLE pipe, bool write, void* buffer, DWORD size, HANDLE event, ULONGLONG deadline) {
    for (DWORD at = 0, count = 0; at < size; at += count) {
        auto bytes = static_cast<char*>(buffer) + at;
        OVERLAPPED io{};
        io.hEvent = event;
        if (event) ResetEvent(event);
        const BOOL done = write ? WriteFile(pipe, bytes, size - at, &count, event ? &io : nullptr) :
            ReadFile(pipe, bytes, size - at, &count, event ? &io : nullptr);
        if (!done) {
            if (!event || GetLastError() != ERROR_IO_PENDING) return false;
            const auto now = GetTickCount64();
            const DWORD wait = !deadline ? INFINITE : now >= deadline ? 0 : static_cast<DWORD>(deadline - now);
            if (WaitForSingleObject(event, wait) != WAIT_OBJECT_0) {
                CancelIoEx(pipe, &io);
                GetOverlappedResult(pipe, &io, &count, TRUE); // OVERLAPPED lives until cancellation completes.
                return false;
            }
            if (!GetOverlappedResult(pipe, &io, &count, FALSE)) return false;
        }
        if (!count) return false;
    }
    return true;
}

int cliReplies(HANDLE pipe, HANDLE event, const CliStreams& streams) {
    for (;;) {
        uint32_t header[2]{};
        if (!pipeTransfer(pipe, false, header, sizeof(header), event, 0) || header[1] > 16 * 1024 * 1024) break;
        if (header[0] >= 10 && header[0] <= 12 && !header[1]) return static_cast<int>(header[0] - 10);
        if (header[0] == 3 && !header[1]) continue; // Ready; --wait still owns the close receipt.
        if (header[0] != 1 && header[0] != 2) break;
        std::string message(header[1], '\0');
        if (!pipeTransfer(pipe, false, message.data(), header[1], event, 0)) break;
        streams.write(header[0] == 1 ? streams.output : streams.error, message);
    }
    streams.report("flashpeek: the preview broker exited unexpectedly\r\n");
    return 1;
}

template<class Value>
void appendCli(std::string& packet, Value value) {
    packet.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

void appendCliString(std::string& packet, std::wstring_view value) {
    static_assert(sizeof(wchar_t) == 2);
    const auto size = static_cast<uint32_t>(value.size() * sizeof(wchar_t));
    appendCli(packet, size);
    packet.append(reinterpret_cast<const char*>(value.data()), size);
}

bool residentCli(const std::wstring& host, const preview_launch::Arguments& args, const CliStreams& streams, int& code) {
    // Per-call launcher overrides must be inherited by the cold broker, not
    // installed into a process serving unrelated concurrent requests.
    for (const auto variable : {warmStandbyEnv, L"NSH_APP_DIR", L"FLASHPEEK_NESTED"})
        if (GetEnvironmentVariableW(variable, nullptr, 0)) return false;
    DWORD session = 0, peer = 0, pid = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return false;
    const auto name = cliPipeName(host, session);
    if (name.empty()) return false;
    Handle pipe(CreateFileW(name.c_str(), FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE, 0, nullptr, OPEN_EXISTING,
        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
    if (pipe.value == INVALID_HANDLE_VALUE) return false; // Missing or busy: no queue before fallback.
    if (!GetNamedPipeServerProcessId(pipe.value, &pid) || !GetNamedPipeServerSessionId(pipe.value, &peer) ||
        peer != session || !isRunner(pid, host)) return false;
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event.value) return false;
    std::wstring cwd(32768, L'\0');
    const auto chars = GetCurrentDirectoryW(static_cast<DWORD>(cwd.size()), cwd.data());
    if (!chars || chars >= cwd.size()) return false;
    cwd.resize(chars);
    std::string packet;
    appendCli(packet, uint32_t{0x31435046});
    appendCli(packet, uint32_t{0});
    appendCli(packet, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(GetForegroundWindow())));
    appendCli(packet, static_cast<uint32_t>(args.newWindow));
    appendCliString(packet, cwd);
    appendCli(packet, static_cast<uint32_t>(args.values.size()));
    for (const auto arg : args.values) appendCliString(packet, arg);
    const auto size = static_cast<uint32_t>(packet.size() - 8);
    if (size > 140000) return false;
    memcpy(packet.data() + 4, &size, sizeof(size));
    AllowSetForegroundWindow(pid);
    const auto deadline = GetTickCount64() + 150;
    unsigned char ack{};
    if (!pipeTransfer(pipe.value, true, packet.data(), static_cast<DWORD>(packet.size()), event.value, deadline) ||
        !pipeTransfer(pipe.value, false, &ack, 1, event.value, deadline) || ack != 0xA1) return false;

    // A pre-commit timeout is safe to replay. After committing, never send a
    // second open/close: even a disconnected client may have been accepted.
    unsigned char commit = 0xA2;
    code = pipeTransfer(pipe.value, true, &commit, 1, event.value, 0)
        ? cliReplies(pipe.value, event.value, streams) : 1;
    return true;
}

int cli(const std::wstring& installed, const preview_launch::Arguments& args) {
    const auto host = installed + L"FlashPeekRequestHost.exe";
    CliStreams streams;
    int result;
    if (residentCli(host, args, streams, result)) return result;
    std::wstring command = quoteArgument(host) + L" --cli --internal-cli-relay";
    for (const auto arg : args.values) command += L" " + quoteArgument(arg);
    if (!SetEnvironmentVariableW(preview_launch::cliNewWindowEnv, args.newWindow ? L"1" : nullptr)) return 1;
    Handle read(nullptr), write(nullptr);
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    Handle nul(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &inherit, OPEN_EXISTING, 0, nullptr));
    if (nul.value == INVALID_HANDLE_VALUE || !CreatePipe(&read.value, &write.value, &inherit, 0) ||
        !SetHandleInformation(read.value, HANDLE_FLAG_INHERIT, 0)) return 1;
    HANDLE handles[]{nul.value, write.value};
    HandleList whitelist;
    if (!whitelist.init(handles)) return 1;
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.hStdInput = startup.StartupInfo.hStdError = nul.value;
    startup.StartupInfo.hStdOutput = write.value;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.lpAttributeList = whitelist.value;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &startup.StartupInfo, &child)) {
        streams.report("flashpeek: could not start FlashPeekRequestHost.exe\r\n");
        return 1;
    }
    CloseHandle(write.value);
    write.value = nullptr;
    Handle process(child.hProcess), thread(child.hThread);
    return cliReplies(read.value, nullptr, streams);
}

#endif

bool isRunner(DWORD processId, const std::wstring& runner) {
    if (!processId) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return false;
    std::wstring path(runner.size() + 1, L'\0');
    DWORD count = static_cast<DWORD>(path.size());
    bool matches = QueryFullProcessImageNameW(process, 0, path.data(), &count) && count == runner.size() &&
        !_wcsicmp(path.c_str(), runner.c_str());
    CloseHandle(process);
    return matches;
}

// NSH puts the channel marker on its hidden IPC window, not on the viewer.
HWND findReceiver(const std::wstring& runner, DWORD expectedPid = 0) {
    for (HWND window = nullptr; (window = FindWindowExW(nullptr, window, L"NshWindow", nullptr));) {
        if (!compatibleRunner(window)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if ((!expectedPid || pid == expectedPid) && isRunner(pid, runner)) return window;
    }
    return nullptr;
}

HWND findViewer(const std::wstring& runner, DWORD expectedPid = 0, bool includeHidden = false) {
    for (HWND window = nullptr; (window = FindWindowExW(nullptr, window, L"NshWindow", nullptr));) {
        if ((!includeHidden && !IsWindowVisible(window)) || compatibleRunner(window)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid && (!expectedPid || pid == expectedPid) && findReceiver(runner, pid)) return window;
    }
    return nullptr;
}

DWORD readRunnerMarker(const std::wstring& marker, FILETIME created = {}, FILETIME* written = nullptr) {
    Handle file(CreateFileW(marker.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (file.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file.value, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > 10 ||
        CompareFileTime(&info.ftLastWriteTime, &created) < 0) return 0;
    char bytes[10];
    DWORD read = 0;
    if (!ReadFile(file.value, bytes, info.nFileSizeLow, &read, nullptr) || read != info.nFileSizeLow) return 0;
    unsigned long long pid = 0;
    for (DWORD i = 0; i < read; ++i) {
        if (bytes[i] < '0' || bytes[i] > '9') return 0;
        pid = 10 * pid + static_cast<unsigned>(bytes[i] - '0');
    }
    if (written) *written = info.ftLastWriteTime;
    return pid <= MAXDWORD ? static_cast<DWORD>(pid) : 0;
}

// The channel is shared by comparison windows. Certify only a receiver whose
// exact process was created by this launcher with the ordinary bundle. HWND
// properties disappear with their window (no stale PID files after a crash).
constexpr wchar_t primaryProperty[] = L"FlashPeek.Launcher.OrdinaryReceiver.v1";

bool primaryReceiver(HWND receiver, DWORD pid) {
    DWORD owner = 0;
    return pid && GetWindowThreadProcessId(receiver, &owner) && owner == pid && !IsWindowVisible(receiver) &&
        compatibleRunner(receiver) && GetPropW(receiver, primaryProperty) == ULongToHandle(pid);
}

bool publishPrimary(const std::wstring& runner, HANDLE child, DWORD pid, const std::wstring& folder) {
    if (GetProcessId(child) != pid || WaitForSingleObject(child, 0) != WAIT_TIMEOUT ||
        terminal(folder, false) || !exists(folder + L"presented") || !findViewer(runner, pid)) return false;
    const auto receiver = findReceiver(runner, pid);
    return receiver && !IsWindowVisible(receiver) && SetPropW(receiver, primaryProperty, ULongToHandle(pid));
}

bool missing(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND;
}

bool freshRequest(const std::wstring& folder) {
    for (const auto marker : {L"presented", L"ready", L"isolated", L"pinned", L"pinned.tmp",
            L"recycle", L"recycle.tmp", L"blocked", L"closed", L"cancelled", L"failed", L"open", L"locate"})
        if (!missing(folder + marker)) return false;
    return true;
}

struct Routing {
    bool pinned = false;
    DWORD directPid = 0;
};

Routing sessionRouting(const std::wstring& root, DWORD pid, FILETIME created, bool direct) {
    // Piggyback on the existing comparison scan. Recycle belongs to the
    // *incoming* session, not necessarily the one still painted in the viewer.
    const auto inScope = [&](const std::wstring& scope) {
        WIN32_FIND_DATAW entry{};
        struct Search {
            HANDLE value;
            ~Search() { if (value != INVALID_HANDLE_VALUE) FindClose(value); }
        } search{FindFirstFileW((scope + L"\\*").c_str(), &entry)};
        if (search.value == INVALID_HANDLE_VALUE) {
            if (GetLastError() != ERROR_FILE_NOT_FOUND) direct = false;
            return false;
        }
        do {
            if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || wcslen(entry.cFileName) != 36) continue;
            const auto folder = scope + L"\\" + entry.cFileName + L"\\";
            auto path = folder + L"request.previewreq";
            if (!requestPath(path, root + L"\\")) continue;
            if (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { direct = false; continue; }
            const auto pin = folder + L"pinned";
            if (!missing(pin)) {
                if (!terminal(folder, false) && exists(path) && exists(folder + L"presented") &&
                    readRunnerMarker(pin, created) == pid) return true;
                direct = false;
            }
            if (direct) {
                for (auto marker : {L"pinned.tmp", L"isolated", L"recycle", L"recycle.tmp"}) {
                    if (!missing(folder + marker)) { direct = false; break; }
                }
            }
        } while (FindNextFileW(search.value, &entry));
        if (GetLastError() != ERROR_NO_MORE_FILES) direct = false;
        return false;
    };
    const auto directory = [&](const std::wstring& path) {
        const DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) return false;
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
            !(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
        direct = false;
        return false;
    };
    for (const auto host : {L"windows", L"cli"}) {
        const auto legacy = root + L"\\" + host;
        if (!directory(legacy)) continue;
        const auto v2 = legacy + L"\\v2";
        if (directory(v2)) {
            const auto sessions = v2 + L"\\sessions";
            if ((directory(sessions) && inScope(sessions)) || inScope(v2)) return {true, 0};
        }
        if (inScope(legacy)) return {true, 0};
    }
    if (inScope(root)) return {true, 0};
    return {false, direct ? pid : 0};
}

Routing routing(const std::wstring& runner, const std::wstring& root, Handle* directOwner = nullptr) {
    const auto active = findViewer(runner);
    DWORD pid = 0;
    if (!active || !GetWindowThreadProcessId(active, &pid) || !pid) return {};
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | (directOwner ? SYNCHRONIZE : 0), FALSE, pid));
    if (!process.value && directOwner) {
        directOwner = nullptr;
        process.value = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    }
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!process.value || !GetProcessTimes(process.value, &created, &exited, &kernel, &user)) return {};
    const auto route = sessionRouting(root, pid, created, directOwner && primaryReceiver(findReceiver(runner, pid), pid));
    if (route.directPid && directOwner) {
        // Keep this exact process object through dispatch and presentation;
        // do not reopen a PID which could have been recycled after the scan.
        directOwner->value = process.value;
        process.value = nullptr;
    }
    return route;
}

std::string quotedArgument(const std::wstring& path) {
    const auto length = static_cast<int>(path.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(), length,
        nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string utf8(static_cast<size_t>(size), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(), length,
        utf8.data(), size, nullptr, nullptr)) return {};
    std::string packet = "\"";
    for (const auto c : utf8) {
        if (static_cast<unsigned char>(c) < 0x20) return {};
        if (c == '\\' || c == '"') packet += '\\';
        packet += c;
    }
    return packet + '"';
}

std::string instancePacket(const std::wstring& path, bool space, const std::wstring& display = {}) {
    const auto argument = quotedArgument(path);
    if (argument.empty()) return {};
    return "{\"args\":[" + argument + (space ? ",\"--space\"" : "") +
        (display.empty() ? "" : "," + quotedArgument(display)) + "],\"cwd\":\"\"}";
}

bool sendInstance(HWND window, std::string& packet) {
    if (packet.empty()) return false;
    COPYDATASTRUCT data{0x4E534849, static_cast<DWORD>(packet.size()), packet.data()};
    DWORD_PTR result = 0;
    return SendMessageTimeoutW(window, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data),
        SMTO_ABORTIFHUNG | SMTO_BLOCK, 1500, &result) && result == 1;
}

#ifndef PREVIEW_LAUNCHER_TEST
bool residentListener(const std::wstring& installed);
#endif
#ifndef PREVIEW_LAUNCHER_TEST
void configureFocusRelay(const std::wstring& installed) {
    SetEnvironmentVariableW(L"FLASHPEEK_FOCUS_RELAY", nullptr);
    const auto attributes = GetFileAttributesW((installed + L"FlashPeekFocus.exe").c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        installed.find(L';') != installed.npos) return;
    // NSH executes one exact bare command. Resolve it only in this package,
    // never in user PATH directories or relative to the selected file.
    if (SetEnvironmentVariableW(L"PATH", installed.c_str()))
        SetEnvironmentVariableW(L"FLASHPEEK_FOCUS_RELAY", L"1");
}
#endif

#include "IdleReplacement.inl"
#include "RequestChangeHints.inl"

#ifndef PREVIEW_LAUNCHER_TEST
void primeWarmRunner(const std::wstring& installed, const std::wstring& root,
                     const std::wstring& runner, HANDLE process, DWORD pid) {
    FILETIME birth{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process, &birth, &exit, &kernel, &user)) return;
    const auto warm = root + L"\\resident-" + std::to_wstring(pid);
    const auto primed = root + L"\\primed-" + std::to_wstring(pid);
    const auto deadline = GetTickCount64() + 2500;
    HWND viewer = nullptr;
    while (GetTickCount64() < deadline && WaitForSingleObject(process, 0) == WAIT_TIMEOUT && residentListener(installed)) {
        viewer = findViewer(runner, pid, true);
        if (viewer && readRunnerMarker(warm, birth) == pid) break;
        viewer = nullptr;
        Sleep(10);
    }
    if (!viewer || !prime_window::begin(viewer, pid, GetCurrentProcessId())) return;
    const auto until = GetTickCount64() + 450;
    while (GetTickCount64() < until && WaitForSingleObject(process, 0) == WAIT_TIMEOUT && residentListener(installed) &&
        GetPropW(viewer, prime_window::ownerName) == ULongToHandle(GetCurrentProcessId()) &&
        !GetPropW(viewer, prime_window::claimedName) && readRunnerMarker(primed, birth) != pid) Sleep(10);
    prime_window::finish(viewer, pid, GetCurrentProcessId());
    DeleteFileW(primed.c_str());
}

struct ActivationWatch {
    static inline thread_local ActivationWatch* listening{};
    const std::wstring& runner;
    preview_launch::ForegroundIntent intent;
    HWINEVENTHOOK hook{};
    Handle offer{INVALID_HANDLE_VALUE};
    HWND presenting{};
    HWND reuse{};
    HANDLE child{};
    DWORD childPid{};
    bool exact{};

    ActivationWatch(const std::wstring& runner, HWND source, bool enabled) : runner(runner), intent{source} {
        if (enabled) {
            listening = this;
            hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                changed, 0, 0, WINEVENT_OUTOFCONTEXT);
        }
    }
    ~ActivationWatch() {
        if (hook) UnhookWinEvent(hook);
        if (listening == this) listening = nullptr;
    }
    void offerPresentation(const std::wstring& folder) {
        if (hook && intent.source && missing(folder + L"focus-ready"))
            offer.value = CreateFileW((folder + L"focus-offer").c_str(), DELETE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    }
    static void CALLBACK changed(HWINEVENTHOOK, DWORD, HWND window, LONG, LONG, DWORD, DWORD) {
        if (!listening) return;
        try { listening->observe(window); }
        catch (...) { listening->intent.abandoned = true; }
    }
    bool forwarded() const { return child && !exact && WaitForSingleObject(child, 0) == WAIT_OBJECT_0; }
    bool candidate(HWND window) const {
        if (window == presenting) return true; // Selected and validated for this handoff.
        if (!IsWindowVisible(window)) return false;
        DWORD pid = 0, reusedPid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (reuse) GetWindowThreadProcessId(reuse, &reusedPid);
        return pid && (pid == reusedPid || pid == childPid || forwarded()) && findViewer(runner, pid) == window;
    }
    void observe(HWND window) {
        if (!intent.abandoned && window && window != intent.source && window != intent.entered)
            intent.observe(window, candidate(window));
        else intent.observe(window, false);
    }
    HWND refresh() {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        const auto foreground = GetForegroundWindow();
        observe(foreground);
        return foreground;
    }
    bool permits(HWND target) { return intent.permits(refresh(), target); }
    bool grant(DWORD pid, HWND target = nullptr) {
        if (!pid || !permits(target)) return false;
        const auto granted = AllowSetForegroundWindow(pid);
        return granted || (target && GetForegroundWindow() == target);
    }
    HWND readyWindow(bool includeHidden = false) const {
        // Prefer the actual receiving instance; only fall back after NSH's
        // short-lived forwarding child relinquishes the single-instance path.
        if (childPid) {
            if (auto window = findViewer(runner, childPid, includeHidden)) return window;
            if (!forwarded()) return nullptr;
        }
        DWORD reusedPid = 0;
        if (reuse && GetWindowThreadProcessId(reuse, &reusedPid) && reusedPid)
            if (auto window = findViewer(runner, reusedPid, includeHidden)) return window;
        return exact || includeHidden ? nullptr : findViewer(runner);
    }
};

#endif

template<class Watch>
bool deliverVisible(Watch& watch, DWORD pid, const std::wstring& root, const std::wstring& path,
    const std::wstring& folder, HANDLE process) {
    const auto receiver = watch.reuse;
    if (!process || GetProcessId(process) != pid || !watch.hook || !watch.intent.source ||
        !primaryReceiver(receiver, pid)) return false;
    // Never guess between receivers, even if an independent window is hidden.
    for (HWND window = nullptr; (window = FindWindowExW(nullptr, window, L"NshWindow", nullptr));)
        if (window != receiver && compatibleRunner(window)) return false;
    const auto viewer = findViewer(watch.runner, pid);
    auto packet = instancePacket(path, false);
    if (!viewer || IsIconic(viewer) || IsHungAppWindow(viewer) || !plainDirectory(root) || !launchable(root, path) ||
        !freshRequest(folder) || !watch.permits(viewer)) return false;
    const auto stillEligible = [&] {
        DWORD owner = 0;
        SetLastError(ERROR_SUCCESS);
        const auto style = GetWindowLongPtrW(viewer, GWL_EXSTYLE);
        return (style || GetLastError() == ERROR_SUCCESS) && !(style & WS_EX_TOPMOST) &&
            GetWindowThreadProcessId(viewer, &owner) && owner == pid && IsWindowVisible(viewer) && !IsIconic(viewer) &&
            primaryReceiver(receiver, pid) && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    };
    // grant() pumps foreground events. A hide/pin or focus departure during
    // the handoff must not turn a previously valid snapshot into a direct send.
    return stillEligible() && isRunner(pid, watch.runner) && watch.grant(pid, viewer) &&
        stillEligible() && sendInstance(receiver, packet);
}

#ifndef PREVIEW_LAUNCHER_TEST
bool residentListener(const std::wstring& installed) {
    const auto exe = installed + L"FlashPeekHotkey.exe";
    for (const auto name : {L"FlashPeek.Hotkey.Tray", L"FlashPeek.Hotkey.Tray.Test"}) {
        const auto window = FindWindowW(name, nullptr);
        DWORD pid = 0;
        if (window && GetWindowThreadProcessId(window, &pid) &&
            GetPropW(window, L"FlashPeek.InstantResident") == ULongToHandle(pid) && isRunner(pid, exe)) return true;
    }
    return false;
}

std::wstring monitorHint(HWND source);

// No file protocol can be waiting on an unused prewarm. Arm its observer
// on the first real dispatch instead of keeping another executable idle.
void armDeferredHints(const std::wstring& runner, HWND receiver, LPWCH environment = nullptr) {
    if (!receiver) return;
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(receiver, &pid) || !primaryReceiver(receiver, pid) ||
        GetPropW(receiver, deferredObserver) != ULongToHandle(pid)) return;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process.value || !isRunner(pid, runner) || !RemovePropW(receiver, deferredObserver)) return;
    const auto launcher = runner.substr(0, runner.rfind(L'\\') + 1) + L"FlashPeek.exe";
    if (!startChangeHints(launcher, process.value, pid, environment) && primaryReceiver(receiver, pid))
        SetPropW(receiver, deferredObserver, ULongToHandle(pid));
}

bool deliverWarm(ActivationWatch& watch, const std::wstring& root, const std::wstring& path, DWORD ms, bool handoff, bool resident) {
    const auto window = watch.reuse;
    if (!ms || !window) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid || findViewer(watch.runner, pid)) return false;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    FILETIME created{}, exited{}, kernel{}, user{}, written{}, now{};
    if (!process.value || !GetProcessTimes(process.value, &created, &exited, &kernel, &user)) return false;
    const auto marker = root + (resident ? L"\\resident-" : L"\\warm-") + std::to_wstring(pid);
    if (readRunnerMarker(marker, created, &written) != pid) return false;
    GetSystemTimePreciseAsFileTime(&now);
    const auto ticks = [](FILETIME t) { return (ULONGLONG(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    // Leave a short margin for the viewer's timer. Failure uses normal NSH
    // single-instance startup; never extend the lease or kill a runner here.
    constexpr ULONGLONG margin = 1000000; // 100 ms in FILETIME units
    if (ticks(now) < ticks(written) || (!resident && ticks(now) - ticks(written) + margin >= ULONGLONG(ms) * 10000) ||
        WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT) return false;
    auto packet = instancePacket(path, false, handoff ? monitorHint(watch.intent.source) : L"");
    for (HWND other = nullptr; (other = FindWindowExW(nullptr, other, L"NshWindow", nullptr));)
        if (other != window && compatibleRunner(other)) return false;
    if (!plainDirectory(root) || !launchable(root, path) || !isRunner(pid, watch.runner) || findViewer(watch.runner, pid)) return false;
    if (handoff) watch.grant(pid, window);
    DWORD owner = 0;
    if (!GetWindowThreadProcessId(window, &owner) || owner != pid || findViewer(watch.runner, pid) ||
        WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT) return false;
    watch.childPid = pid;
    if (!sendInstance(window, packet)) return false;
    armDeferredHints(watch.runner, window);
    return true;
}

bool deliverIndependent(const std::wstring& runner, const std::wstring& folder, const std::wstring& path,
    const PROCESS_INFORMATION& child) {
    // NSH 0.7.2 uses NSHI for secondInstance. Send only to the window owned by
    // this child; passing the path on its command line would forward openFiles.
    auto packet = instancePacket(path, false);
    if (packet.empty()) return false;
    const auto deadline = GetTickCount64() + 5000;
    const bool alreadyRecycling = exists(folder + L"recycle");
    while (GetTickCount64() < deadline && !terminal(folder, alreadyRecycling)) {
        if (const auto window = findReceiver(runner, child.dwProcessId)) return sendInstance(window, packet);
        if (WaitForSingleObject(child.hProcess, 20) != WAIT_TIMEOUT) break;
    }
    return false;
}

bool running(const std::wstring& runner) {
    if (findReceiver(runner)) return true;
    // A starting runner may not have created its window yet.
    Handle processes(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (processes.value == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(processes.value, &entry)) return false;
    do {
        if (!_wcsicmp(entry.szExeFile, L"FlashPeek.Runner.exe") && isRunner(entry.th32ProcessID, runner))
            return true;
    } while (Process32NextW(processes.value, &entry));
    return false;
}

std::wstring monitorHint(HWND source) {
    const auto previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!previous) return {};
    wchar_t name[64]{};
    if (source) GetClassNameW(source, name, ARRAYSIZE(name));
    const bool desktop = !source || !_wcsicmp(name, L"Progman") || !_wcsicmp(name, L"WorkerW");
    POINT cursor{};
    const auto monitor = desktop && GetPhysicalCursorPos(&cursor) ? MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST) :
        source ? MonitorFromWindow(source, MONITOR_DEFAULTTONEAREST) : nullptr;
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const bool available = monitor && GetMonitorInfoW(monitor, &info);
    SetThreadDpiAwarenessContext(previous);
    if (!available) return {};
    // Optional child-only hint in physical desktop pixels; the request/activation ABI is unchanged.
    const auto& r = info.rcMonitor;
    const auto& w = info.rcWork;
    wchar_t value[256];
    if (swprintf_s(value, L"{\"bounds\":[%ld,%ld,%ld,%ld],\"workArea\":[%ld,%ld,%ld,%ld]}",
        r.left, r.top, r.right, r.bottom, w.left, w.top, w.right, w.bottom) > 0)
        return value;
    return {};
}

bool canAttach(HWND foreground) {
    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    if (!foreground || IsHungAppWindow(foreground) || !GetGUIThreadInfo(0, &gui) ||
        (gui.flags & 0x1e) || gui.hwndCapture) return false;
    for (int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN})
        if (GetAsyncKeyState(key) < 0) return false;
    return GetForegroundWindow() == foreground;
}

struct ScopedInput {
    const DWORD caller = GetCurrentThreadId();
    const DWORD input;
    const bool attached;

    explicit ScopedInput(HWND foreground) : input(GetWindowThreadProcessId(foreground, nullptr)),
        attached(input && input != caller && GetForegroundWindow() == foreground &&
            AttachThreadInput(caller, input, TRUE)) {}
    ~ScopedInput() { if (attached) AttachThreadInput(caller, input, FALSE); }
    ScopedInput(const ScopedInput&) = delete;
    ScopedInput& operator=(const ScopedInput&) = delete;
};

struct ReadyWindow {
    ActivationWatch& watch;
    const std::wstring& folder;
    const bool alreadyRecycling;
    const HWND window;
    const DWORD pid;
    const bool preparingToShow{};

    bool stillOurs(bool includeHidden = false) const {
        DWORD current = 0;
        return GetWindowThreadProcessId(window, &current) && current == pid &&
            findViewer(watch.runner, pid, preparingToShow || includeHidden) == window;
    }
    bool allowed() {
        return watch.permits(window) && !terminal(folder, alreadyRecycling) &&
            (preparingToShow || visible()) && !IsIconic(window) && !IsHungAppWindow(window) && stillOurs();
    }
    bool visible() const { return IsWindowVisible(window) != FALSE; }
    bool topmost() const { return (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; }
    bool position(HWND after, UINT flags) const {
        return stillOurs(after == HWND_NOTOPMOST) && SetWindowPos(window, after, 0, 0, 0, 0, flags);
    }
    bool foreground() const { return GetForegroundWindow() == window; }
    bool awaitActivation() {
        // Cross-thread activation can succeed before the target processes it.
        // A bounded message round trip lets that settle without polling or
        // joining the source and target input queues.
        DWORD_PTR ignored = 0;
        return SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 80, &ignored) &&
            allowed() && foreground();
    }
    bool activate() { return SetForegroundWindow(window) && awaitActivation(); }
    void activateFromSource() {
        const auto source = GetForegroundWindow();
        if (source == window || !canAttach(source) || !allowed()) return;
        bool requested = false;
        {
            const ScopedInput access(source);
            if (access.attached && allowed() && GetForegroundWindow() == source)
                requested = SetForegroundWindow(window) != FALSE;
        }
        if (requested) awaitActivation();
    }
    bool hasKeyboardFocus() const {
        GUITHREADINFO gui{sizeof(gui)};
        const auto thread = GetWindowThreadProcessId(window, nullptr);
        return thread && GetGUIThreadInfo(thread, &gui) && gui.hwndFocus &&
            GetAncestor(gui.hwndFocus, GA_ROOT) == window;
    }
    void focusActiveWindow() {
        // Only repair a missing keyboard target in the already-active viewer.
        // Don't replace focus in a child control or pull the user back to us.
        if (!canAttach(window) || !allowed()) return;
        const ScopedInput access(window);
        if (access.attached && allowed() && foreground() && !hasKeyboardFocus()) SetFocus(window);
    }
};

void activate(ActivationWatch& watch, const std::wstring& folder, bool alreadyRecycling) {
    // Releasing the offer on every exit lets the runner show without activation
    // if the user switched windows, or this launcher couldn't claim its window.
    Handle offer(watch.offer.value);
    watch.offer.value = INVALID_HANDLE_VALUE;
    Change changes(folder);
    const auto deadline = GetTickCount64() + 10000; // Match the broker's presentation budget.
    ULONGLONG pollingSince = 0;
    Handle pollTimer(nullptr);
    bool revealed = false;
    for (;;) {
        watch.refresh();
        if (watch.intent.abandoned || terminal(folder, alreadyRecycling)) return;
        const bool presented = exists(folder + L"presented");
        const DWORD preparedPid = offer.value == INVALID_HANDLE_VALUE ? 0 : readRunnerMarker(folder + L"focus-ready");
        if (!presented && preparedPid) {
            if (const auto window = watch.readyWindow(true)) {
                DWORD owner = 0;
                if (GetWindowThreadProcessId(window, &owner) && owner == preparedPid) {
                    ReadyWindow ready{watch, folder, alreadyRecycling, window, owner, true};
                    if (ready.allowed()) {
                        watch.presenting = window;
                        watch.grant(owner, window);
                        preview_launch::raiseReadyWindow(ready);
                        CloseHandle(offer.value);
                        offer.value = INVALID_HANDLE_VALUE;
                        // The app still acknowledges the visible window. Cold
                        // launches use that marker to certify the receiver.
                        revealed = ready.visible();
                        continue;
                    }
                    if (watch.intent.abandoned) return;
                }
            }
        }
        if (presented) {
            if (const auto window = watch.readyWindow()) {
                DWORD pid = 0;
                GetWindowThreadProcessId(window, &pid);
                ReadyWindow ready{watch, folder, alreadyRecycling, window, pid};
                if (ready.allowed()) {
                    watch.grant(pid, window);
                    preview_launch::finishReadyWindow(ready, revealed && watch.presenting == window);
                    return;
                }
                if (watch.intent.abandoned) return;
            }
        }
        const auto now = GetTickCount64();
        if (now >= deadline) return;
        DWORD count = changes.value != INVALID_HANDLE_VALUE ? 1 : 0;
        HANDLE signals[]{changes.value, nullptr};
        const auto remaining = static_cast<DWORD>(deadline - now);
        // The file marker can arrive before the window is visible. There may
        // be no second filesystem change to wake the watcher in that case.
        DWORD wait = remaining;
        if (presented || preparedPid || revealed || !count) {
            if (!pollingSince) {
                pollingSince = now;
                // Use a local, one-shot timer; never change the system timer resolution.
                pollTimer.value = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                    TIMER_MODIFY_STATE | SYNCHRONIZE);
            }
            const auto fast = now - pollingSince < 60;
            wait = (std::min)(remaining, fast ? 3ul : 12ul);
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>(wait) * 10000;
            if (fast && pollTimer.value && SetWaitableTimer(pollTimer.value, &due, 0, nullptr, nullptr, FALSE)) {
                signals[count++] = pollTimer.value;
                wait = remaining;
            }
        }
        const auto signal = MsgWaitForMultipleObjectsEx(count, signals, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (signal == WAIT_FAILED || (changes.value != INVALID_HANDLE_VALUE && signal == WAIT_OBJECT_0 &&
                !FindNextChangeNotification(changes.value)))
            return;
    }
}
#endif
}

#ifndef PREVIEW_LAUNCHER_TEST
int launch(int count, wchar_t** args) try {
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) return 1;
    executable.resize(length);
    const auto installed = executable.substr(0, executable.rfind(L'\\') + 1);
    if (count == 2 && std::wstring_view(args[1]) == L"--sync-shell-icon")
        return shell_icon::synchronize(installed, shell_icon::systemTheme()) == shell_icon::Sync::Unavailable ? 1 : 0;
    if (count == 4 && (std::wstring_view(args[1]) == L"--internal-request-hints" ||
                       std::wstring_view(args[1]) == L"--internal-idle-replace")) {
        wchar_t *endPid{}, *endBirth{};
        const auto pid = wcstoul(args[2], &endPid, 10);
        const auto birth = _wcstoui64(args[3], &endBirth, 10);
        if (!pid || *endPid || !birth || *endBirth) return 2;
        if (std::wstring_view(args[1]) == L"--internal-request-hints")
            return observeRequestChanges(installed + L"FlashPeek.Runner.exe", pid, birth);
        const auto data=knownFolder(FOLDERID_RoamingAppData), app=data+L"\\dev.flashpeek.windows",root=app+L"\\requests";
        Handle old(OpenProcess(PROCESS_QUERY_INFORMATION|SYNCHRONIZE,FALSE,pid));
        return old.value && processBirth(old.value)==birth && isRunner(pid,installed+L"FlashPeek.Runner.exe") &&
            !data.empty() && plainDirectory(app) && plainDirectory(root) && replaceIdle(installed,root,data,old.value,pid) ? 0 : 1;
    }
    preview_launch::Arguments arguments;
    if (!preview_launch::parseArguments(count, args, arguments)) {
        CliStreams().report("flashpeek: --new-window must accompany a single preview request\r\n");
        return 2;
    }
    const auto& values = arguments.values;
    const bool sync = count == 2 && values.size() == 1 && values[0] == L"--internal-resident";
    if (!sync && (values.empty() || !protocolArgument(values[0]))) {
        // A shortcut still follows the selected mode when the optional tray is off.
        if (values.empty()) shell_icon::synchronize(installed, shell_icon::systemTheme());
        return cli(installed, arguments);
    }
    const auto data = knownFolder(FOLDERID_RoamingAppData);
    const auto app = data + L"\\dev.flashpeek.windows";
    const auto root = app + L"\\requests";
    Request request{};
    const auto runner = installed + L"FlashPeek.Runner.exe";
    // A foreground change can supersede a mode helper still warming the runner.
    // Serialize only policy helpers (including listener shutdown/crash cleanup),
    // then sample the current property. File delivery never waits for this lock.
    const PolicySyncLease policySync(sync);
    if (!policySync.acquired) return 1;
    // Mode changes and requests share the routing lease, never each other's
    // lock. A replacement cannot commit across startup, forwarding or pin routing.
    const bool validRoot = !data.empty() && plainDirectory(app) && plainDirectory(root);
    RouteLease dispatch(root,false,validRoot);
    if (validRoot && !dispatch) return 1; // Never bypass a concurrent publication.
    const bool resident = residentListener(installed);
    if (dispatch) {
        if (const auto receiver=findReceiver(runner))
            SetPropW(receiver,idleEpoch,ULongToHandle(GetCurrentProcessId()));
    }
    if (sync) {
        // Never forward a prewarm launch into a live window. A mode hint changes
        // only its next idle policy; it cannot show, replace or dismiss content.
        auto packet = instancePacket(resident ? L"--preview-resident" : L"--preview-release", false);
        for (HWND w = nullptr; (w = FindWindowExW(nullptr, w, L"NshWindow", nullptr));) {
            DWORD pid = 0;
            if (compatibleRunner(w) && GetWindowThreadProcessId(w, &pid) && isRunner(pid, runner)) sendInstance(w, packet);
        }
        if (!resident || running(runner)) return 0;
        if (data.empty() || GetEnvironmentVariableW(L"NSH_APP_DIR", nullptr, 0)) return 1;
        for (const auto* dir : {&app, &root})
            if ((!CreateDirectoryW(dir->c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) ||
                !plainDirectory(*dir)) return 1;
    }
    const bool valid = sync || (!data.empty() && parse(root + L"\\",
        values[0], values.size() > 1 ? values[1] : L"", static_cast<int>(values.size()), request));
    if (!valid || (request.dismiss && arguments.newWindow) ||
        !plainDirectory(app) || !plainDirectory(root) || (!sync && !launchable(root, request.path))) return 2;
    if (!sync && !request.dismiss && !request.space && !resident)
        shell_icon::synchronize(installed, shell_icon::systemTheme());
    auto folder = request.path.substr(0, request.path.rfind(L'\\') + 1);
    const auto isolated = folder + L"isolated";
    if (request.dismiss && exists(isolated)) {
        const auto pid = readRunnerMarker(isolated);
        const auto window = pid ? findReceiver(runner, pid) : nullptr;
        auto packet = instancePacket(std::wstring(dismissFlag) + request.path, request.space);
        return window && sendInstance(window, packet) ? 0 : 1;
    }
    const HWND source = GetForegroundWindow();
    // A nested request can finish after the user switches apps. Only its initiating
    // renderer should hand off focus, not whatever window is foreground later.
    wchar_t nestedFlag[2]{};
    const bool nested = arguments.newWindow && GetEnvironmentVariableW(L"FLASHPEEK_NESTED", nestedFlag, 2) == 1 && nestedFlag[0] == L'1';
    const bool handoff = !nested && !sync && !request.dismiss && !exists(folder + L"presented");
    const bool alreadyRecycling = handoff && exists(folder + L"recycle");
    ActivationWatch activation(runner, source, handoff);
    if (handoff) activation.offerPresentation(folder);
    wchar_t cliFlag[2]{};
    const auto relative = sync ? std::wstring_view() : std::wstring_view(request.path).substr(root.size() + 1);
    const bool cliNew = begins(relative, L"cli\\") &&
        GetEnvironmentVariableW(preview_launch::cliNewWindowEnv, cliFlag, ARRAYSIZE(cliFlag)) == 1 && cliFlag[0] == L'1';
    const bool forced = arguments.newWindow || cliNew;
    if (!sync && !request.dismiss && !forced) {
        if (const auto receiver = findReceiver(runner)) {
            DWORD owner = 0;
            if (!GetWindowThreadProcessId(receiver, &owner)) return 1;
            if (const auto viewer = findViewer(runner, owner, true))
                if (!prime_window::claim(viewer, owner)) return 1;
        }
    }
    wchar_t standby[32]{};
    const auto lengthMs = GetEnvironmentVariableW(warmStandbyEnv, standby, ARRAYSIZE(standby));
    const auto ms = standbyMs(lengthMs < ARRAYSIZE(standby) ? std::wstring_view(standby, lengthMs) : L"");
    if (resident && handoff && !forced && !alreadyRecycling) {
        activation.reuse = findReceiver(runner);
        if (deliverWarm(activation, root, request.path, ms, handoff, true)) {
            activation.exact = true;
            activate(activation, folder, false);
            return 0;
        }
    }
    if (!sync && !request.dismiss) armDeferredHints(runner, findReceiver(runner));
    Handle directOwner(nullptr);
    const auto route = !sync && !request.dismiss && !forced ?
        routing(runner, root, handoff && !alreadyRecycling ? &directOwner : nullptr) : Routing{};
    bool independent = !request.dismiss && (forced || route.pinned);
    if (!sync && !request.dismiss && !independent) activation.reuse = findReceiver(runner);
    if (route.directPid) {
        if (deliverVisible(activation, route.directPid, root, request.path, folder, directOwner.value)) {
            activation.childPid = route.directPid;
            activation.exact = true;
            activate(activation, folder, false);
            return 0;
        }
        // The pin may have changed during IPC/timeout. Re-run the legacy
        // comparison decision rather than forwarding with a stale verdict.
        independent = routing(runner, root).pinned;
        if (independent) activation.reuse = nullptr;
    }
    if (independent) {
        const auto bundle = installed + L"nsh-independent";
        if (!plainDirectory(bundle) || !exists(bundle + L"\\app.json") || !exists(bundle + L"\\bundle.nshc") ||
            !SetEnvironmentVariableW(L"NSH_APP_DIR", bundle.c_str())) {
            CliStreams().report("flashpeek: independent runner bundle is unavailable\r\n");
            return 1;
        }
    }
    // Legacy viewers don't consume this opt-in and keep quitting immediately.
    if (!request.dismiss && !independent && deliverWarm(activation, root, request.path, ms, handoff, false)) {
        activation.exact = true;
        if (handoff) activate(activation, folder, alreadyRecycling);
        return 0;
    }
    const auto standbyValue = std::to_wstring(independent ? 0 : ms);
    if (!SetEnvironmentVariableW(warmStandbyEnv, standbyValue.c_str())) return 1;
    const auto display = handoff ? monitorHint(source) : L"";
    SetEnvironmentVariableW(L"FLASHPEEK_LAUNCH_MONITOR", display.empty() ? nullptr : display.c_str());
    auto command = quoteArgument(runner);
    if (!sync && !independent) command += L" " + quoteArgument((request.dismiss ? std::wstring(dismissFlag) : L"") + request.path) +
        (request.space ? L" --space" : L"");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    // NSH 0.7.2 doesn't expose process.pid. Supply the PID before the child can
    // start, in a per-launch file independent of any cancellable request directory.
    const auto launch = std::to_wstring(GetCurrentProcessId());
    const auto pidFile = root + L"\\runner-" + launch;
    Handle pid(request.dismiss || (!independent && running(runner)) ? INVALID_HANDLE_VALUE :
        CreateFileW(pidFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    SetEnvironmentVariableW(L"FLASHPEEK_LAUNCH", pid.value != INVALID_HANDLE_VALUE ? launch.c_str() : nullptr);
    const auto deadline = GetTickCount64() + 3600;
    // The native observer must resolve the *same* Windows known folder as
    // this launcher. NSH's child-only USERPROFILE override below would expand
    // %USERPROFILE%\AppData\Roaming a second time in a native child.
    const ObserverEnvironment observerEnvironment(independent || pid.value != INVALID_HANDLE_VALUE);
    // NSH 0.7.2 uses USERPROFILE for dataDir on Windows, but tries HOME first
    // for filesystem grants. Keep the Roaming protocol and Local settings separate.
    const auto local = knownFolder(FOLDERID_LocalAppData);
    if (!SetEnvironmentVariableW(L"FLASHPEEK_RESIDENT", resident && !independent ? (sync ? L"prewarm" : L"1") : nullptr)) return 1;
    if (local.empty() || !SetEnvironmentVariableW(L"HOME", local.c_str()) ||
        !SetEnvironmentVariableW(L"USERPROFILE", data.c_str())) return 1;
    configureFocusRelay(installed);
    if (!CreateProcessW(runner.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr,
        installed.c_str(), &startup, &child)) return 1;
    Handle process(child.hProcess), thread(child.hThread);
    if (independent) {
        // The managed broker can associate its request with the right runner.
        Handle marker(CreateFileW(isolated.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        const auto value = std::to_string(child.dwProcessId);
        DWORD written = 0;
        if (marker.value == INVALID_HANDLE_VALUE ||
            !WriteFile(marker.value, value.data(), static_cast<DWORD>(value.size()), &written, nullptr) ||
            written != value.size()) {
            if (marker.value != INVALID_HANDLE_VALUE) DeleteFileW(isolated.c_str());
            TerminateProcess(process.value, 1);
            return 1;
        }
    }
    if (pid.value != INVALID_HANDLE_VALUE) {
        const auto value = std::to_string(child.dwProcessId);
        DWORD written = 0;
        WriteFile(pid.value, value.data(), static_cast<DWORD>(value.size()), &written, nullptr);
    }
    Change pidChanges(root, pid.value != INVALID_HANDLE_VALUE);
    activation.child = process.value;
    activation.childPid = child.dwProcessId;
    activation.exact = independent;
    if (handoff) {
        DWORD recipient = 0;
        if (activation.reuse) GetWindowThreadProcessId(activation.reuse, &recipient);
        activation.grant(recipient ? recipient : child.dwProcessId, activation.reuse);
    }
    if (ResumeThread(thread.value) == static_cast<DWORD>(-1)) {
        if (independent) DeleteFileW(isolated.c_str());
        TerminateProcess(process.value, 1);
        return 1;
    }
    if (!sync && observerEnvironment.block)
        startChangeHints(executable, child.hProcess, child.dwProcessId, observerEnvironment.block);
    if (independent && !deliverIndependent(runner, folder, request.path, child)) {
        TerminateProcess(process.value, 1); // Only our own child; never close the existing preview.
        DeleteFileW(isolated.c_str());
        return 1;
    }
    if (handoff) activate(activation, folder, alreadyRecycling);
    // A focus change can end activation before a cold runner has read its PID.
    if (pid.value != INVALID_HANDLE_VALUE) {
        const HANDLE signals[] = {process.value, pidChanges.value};
        while (exists(pidFile)) {
            const auto now = GetTickCount64();
            if (now >= deadline || WaitForMultipleObjects(pidChanges.value == INVALID_HANDLE_VALUE ? 1 : 2,
                signals, FALSE, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0 + 1 ||
                !FindNextChangeNotification(pidChanges.value)) break;
        }
    }
    if (pid.value != INVALID_HANDLE_VALUE && !independent) {
        // Reconcile a tray switch while the child was starting, without ever
        // sending a close command to a visible window.
        const auto receiver = findReceiver(runner, child.dwProcessId);
        if (sync && observerEnvironment.block) {
            if (!receiver || GetEnvironmentVariableW(L"NSH_APP_DIR", nullptr, 0) ||
                !SetPropW(receiver, primaryProperty, ULongToHandle(child.dwProcessId)) ||
                !SetPropW(receiver, deferredObserver, ULongToHandle(child.dwProcessId))) {
                startChangeHints(executable, child.hProcess, child.dwProcessId, observerEnvironment.block);
            } else if (findViewer(runner, child.dwProcessId)) {
                // The first request can race startup. Claim the same property
                // as the dispatching launcher so only one observer is spawned.
                armDeferredHints(runner, receiver, observerEnvironment.block);
            }
        }
        const bool latest = residentListener(installed);
        if (receiver && latest != resident) {
            auto packet = instancePacket(latest ? L"--preview-resident" : L"--preview-release", false);
            sendInstance(receiver, packet);
        }
        if (sync && latest) primeWarmRunner(installed, root, runner, process.value, child.dwProcessId);
    }
    // No legacy runner, forwarding child or independent bundle can opt in by
    // just advertising the NSH channel. Bind the marker to our still-live child.
    if (pid.value != INVALID_HANDLE_VALUE && handoff && !independent && !alreadyRecycling &&
        !GetEnvironmentVariableW(L"NSH_APP_DIR", nullptr, 0) && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        publishPrimary(runner, process.value, child.dwProcessId, folder);
    return 0;
} catch (...) { return 1; }

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int count = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args) return 2;
    const int result = launch(count, args);
    LocalFree(args);
    return result;
}
#endif
