#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <cstdio>
#include <string>
#include <string_view>
#include "../ProcessArguments.h"
#include "LaunchArguments.h"

namespace {
constexpr std::wstring_view dismissFlag = L"--dismiss-preview=";
constexpr wchar_t runnerChannel[] = L"nsh.app.dev.preview.windows.v2";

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

#ifndef PREVIEW_LAUNCHER_TEST
struct Handle {
    HANDLE value;
    explicit Handle(HANDLE value) : value(value) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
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

struct DirectorySearch {
    HANDLE value;
    ~DirectorySearch() { if (value != INVALID_HANDLE_VALUE) FindClose(value); }
};

std::wstring roaming() {
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &value))) return {};
    std::wstring path(value);
    CoTaskMemFree(value);
    return path;
}

int cli(const std::wstring& installed, const preview_launch::Arguments& args) {
    const auto host = installed + L"PreviewRequestHost.exe";
    std::wstring command = quoteArgument(host) + L" --cli";
    for (const auto arg : args.values) command += L" " + quoteArgument(arg);
    // The broker still stages the file and handles edits. Its child launcher
    // consumes this flag only on a CLI request, including retries.
    if (!SetEnvironmentVariableW(preview_launch::cliNewWindowEnv, args.newWindow ? L"1" : nullptr)) return 1;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    startup.dwFlags = STARTF_USESTDHANDLES;
    PROCESS_INFORMATION child{};
    // Inherit the console or redirected standard streams and preserve the caller's CWD.
    if (!CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &child)) {
        std::fputs("preview: could not start PreviewRequestHost.exe\n", stderr);
        return 1;
    }
    Handle process(child.hProcess), thread(child.hThread);
    DWORD result = 1;
    if (WaitForSingleObject(process.value, INFINITE) == WAIT_OBJECT_0) GetExitCodeProcess(process.value, &result);
    return static_cast<int>(result);
}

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

HWND findPreview(const std::wstring& runner, bool visible, DWORD expectedPid = 0) {
    for (HWND window = nullptr; (window = FindWindowExW(nullptr, window, L"NshWindow", nullptr));) {
        if (!compatibleRunner(window) || (visible && !IsWindowVisible(window))) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if ((!expectedPid || pid == expectedPid) && isRunner(pid, runner)) return window;
    }
    return nullptr;
}

DWORD readRunnerMarker(const std::wstring& marker, FILETIME created = {}) {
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
    return pid <= MAXDWORD ? static_cast<DWORD>(pid) : 0;
}

bool pinned(const std::wstring& runner, const std::wstring& root) {
    const auto active = findPreview(runner, true);
    if (!active) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(active, &pid);
    if (!pid) return false;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!process.value || !GetProcessTimes(process.value, &created, &exited, &kernel, &user)) return false;
    // A live request opts into comparison by publishing a regular "pinned"
    // marker containing its runner's decimal PID; remove on unpin. The time
    // check rejects stale markers left by a runner whose PID was reused.
    const auto inScope = [&](const std::wstring& scope) {
        WIN32_FIND_DATAW entry{};
        DirectorySearch search{FindFirstFileW((scope + L"\\*").c_str(), &entry)};
        if (search.value == INVALID_HANDLE_VALUE) return false;
        do {
            if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || wcslen(entry.cFileName) != 36) continue;
            const auto folder = scope + L"\\" + entry.cFileName + L"\\";
            auto path = folder + L"request.previewreq";
            if (requestPath(path, root + L"\\") && !terminal(folder, false) && exists(path) &&
                exists(folder + L"presented") && readRunnerMarker(folder + L"pinned", created) == pid)
                return true;
        } while (FindNextFileW(search.value, &entry));
        return false;
    };
    for (const auto host : {L"windows", L"cli"}) {
        const auto legacy = root + L"\\" + host;
        if (!plainDirectory(legacy)) continue;
        const auto v2 = legacy + L"\\v2";
        if (plainDirectory(v2)) {
            const auto sessions = v2 + L"\\sessions";
            if ((plainDirectory(sessions) && inScope(sessions)) || inScope(v2)) return true;
        }
        if (inScope(legacy)) return true;
    }
    return inScope(root);
}

std::string instancePacket(const std::wstring& path, bool space) {
    const auto length = static_cast<int>(path.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(), length,
        nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string utf8(static_cast<size_t>(size), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(), length,
        utf8.data(), size, nullptr, nullptr)) return {};
    std::string packet = "{\"args\":[\"";
    for (const auto c : utf8) {
        if (static_cast<unsigned char>(c) < 0x20) return {};
        if (c == '\\' || c == '"') packet += '\\';
        packet += c;
    }
    packet += space ? "\",\"--space\"],\"cwd\":\"\"}" : "\"],\"cwd\":\"\"}";
    return packet;
}

bool sendInstance(HWND window, std::string& packet) {
    if (packet.empty()) return false;
    COPYDATASTRUCT data{0x4E534849, static_cast<DWORD>(packet.size()), packet.data()};
    DWORD_PTR result = 0;
    return SendMessageTimeoutW(window, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data),
        SMTO_ABORTIFHUNG | SMTO_BLOCK, 1500, &result) && result == 1;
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
        if (const auto window = findPreview(runner, false, child.dwProcessId)) {
            AllowSetForegroundWindow(child.dwProcessId);
            return sendInstance(window, packet);
        }
        if (WaitForSingleObject(child.hProcess, 20) != WAIT_TIMEOUT) break;
    }
    return false;
}

bool running(const std::wstring& runner) {
    if (findPreview(runner, false)) return true;
    // A starting runner may not have created its window yet.
    Handle processes(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (processes.value == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(processes.value, &entry)) return false;
    do {
        if (!_wcsicmp(entry.szExeFile, L"Preview.Runner.exe") && isRunner(entry.th32ProcessID, runner))
            return true;
    } while (Process32NextW(processes.value, &entry));
    return false;
}

void setMonitorHint(HWND source) {
    SetEnvironmentVariableW(L"PREVIEW_LAUNCH_MONITOR", nullptr);
    const auto previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!previous) return;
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
    if (!available) return;
    // Optional child-only hint in physical desktop pixels; the request/activation ABI is unchanged.
    const auto& r = info.rcMonitor;
    const auto& w = info.rcWork;
    wchar_t value[256];
    if (swprintf_s(value, L"{\"bounds\":[%ld,%ld,%ld,%ld],\"workArea\":[%ld,%ld,%ld,%ld]}",
        r.left, r.top, r.right, r.bottom, w.left, w.top, w.right, w.bottom) > 0)
        SetEnvironmentVariableW(L"PREVIEW_LAUNCH_MONITOR", value);
}

bool canSignal(HWND source) {
    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    if (!GetGUIThreadInfo(0, &gui) || (gui.flags & 0x1e) || gui.hwndCapture) return false;
    for (int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN})
        if (GetAsyncKeyState(key) < 0) return false;
    return GetForegroundWindow() == source;
}

void activate(const std::wstring& runner, const std::wstring& folder, HWND source, bool staged, DWORD expectedPid = 0) {
    Change changes(folder);
    bool alreadyRecycling = exists(folder + L"recycle");
    auto ended = [&] {
        return GetForegroundWindow() != source || terminal(folder, alreadyRecycling);
    };
    const auto deadline = GetTickCount64() + (staged ? 3600ull : 1800ull);
    for (;;) {
        if (ended()) return;
        if (exists(folder + L"presented")) {
            const auto target = findPreview(runner, true, expectedPid);
            if (target) {
                if (ended() || !IsWindowVisible(target) || SetForegroundWindow(target)) return;
                // Keep the existing foreground handoff when Windows denies the direct request.
                // Never try again after the user moves to a different window.
                if (!source || !canSignal(source)) return;
                INPUT keys[3]{};
                for (auto& key : keys) key.type = INPUT_KEYBOARD;
                keys[0].ki.wVk = VK_LMENU;
                keys[1].ki.wVk = 0xff;
                keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
                keys[2].ki.wVk = VK_LMENU;
                keys[2].ki.dwFlags = KEYEVENTF_KEYUP;
                const UINT sent = SendInput(ARRAYSIZE(keys), keys, sizeof(INPUT));
                if (sent != ARRAYSIZE(keys)) {
                    if (sent) SendInput(1, keys + 2, sizeof(INPUT));
                    return;
                }
                if (changes.value != INVALID_HANDLE_VALUE) WaitForSingleObject(changes.value, 24);
                if (!ended() && IsWindowVisible(target)) SetForegroundWindow(target);
                return;
            }
        }
        const auto now = GetTickCount64();
        if (now >= deadline || changes.value == INVALID_HANDLE_VALUE ||
            WaitForSingleObject(changes.value, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0 ||
            !FindNextChangeNotification(changes.value)) return;
    }
}
#endif
}

#ifndef PREVIEW_LAUNCHER_TEST
int wmain(int count, wchar_t** args) try {
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) return 1;
    executable.resize(length);
    const auto installed = executable.substr(0, executable.rfind(L'\\') + 1);
    preview_launch::Arguments arguments;
    if (!preview_launch::parseArguments(count, args, arguments)) {
        std::fputs("preview: --new-window must accompany a single preview request\n", stderr);
        return 2;
    }
    const auto& values = arguments.values;
    if (values.empty() || !protocolArgument(values[0])) return cli(installed, arguments);
    const auto data = roaming();
    const auto app = data + L"\\dev.preview.windows";
    const auto root = app + L"\\requests";
    Request request{};
    const bool valid = !data.empty() && parse(root + L"\\",
        values[0], values.size() > 1 ? values[1] : L"", static_cast<int>(values.size()), request);
    if (!valid || (request.dismiss && arguments.newWindow) ||
        !plainDirectory(app) || !plainDirectory(root) || !launchable(root, request.path)) return 2;
    auto folder = request.path.substr(0, request.path.rfind(L'\\') + 1);
    const auto runner = installed + L"Preview.Runner.exe";
    const auto isolated = folder + L"isolated";
    if (request.dismiss && exists(isolated)) {
        const auto pid = readRunnerMarker(isolated);
        const auto window = pid ? findPreview(runner, false, pid) : nullptr;
        auto packet = instancePacket(std::wstring(dismissFlag) + request.path, request.space);
        return window && sendInstance(window, packet) ? 0 : 1;
    }
    const HWND source = GetForegroundWindow();
    const bool handoff = !request.dismiss && !exists(folder + L"presented");
    wchar_t cliFlag[2]{};
    const auto relative = std::wstring_view(request.path).substr(root.size() + 1);
    const bool cliNew = begins(relative, L"cli\\") &&
        GetEnvironmentVariableW(preview_launch::cliNewWindowEnv, cliFlag, ARRAYSIZE(cliFlag)) == 1 && cliFlag[0] == L'1';
    const bool independent = !request.dismiss && (arguments.newWindow || cliNew || pinned(runner, root));
    if (independent) {
        const auto bundle = installed + L"nsh-independent";
        if (!plainDirectory(bundle) || !exists(bundle + L"\\app.json") || !exists(bundle + L"\\bundle.nshc") ||
            !SetEnvironmentVariableW(L"NSH_APP_DIR", bundle.c_str())) {
            std::fputs("preview: independent runner bundle is unavailable\n", stderr);
            return 1;
        }
    }
    if (handoff) setMonitorHint(source);
    else SetEnvironmentVariableW(L"PREVIEW_LAUNCH_MONITOR", nullptr);
    auto command = quoteArgument(runner);
    if (!independent) command += L" " + quoteArgument((request.dismiss ? std::wstring(dismissFlag) : L"") + request.path) +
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
    SetEnvironmentVariableW(L"PREVIEW_LAUNCH", pid.value != INVALID_HANDLE_VALUE ? launch.c_str() : nullptr);
    const auto deadline = GetTickCount64() + 3600;
    // NSH resolves its configured dataDir from this child-only anchor. Keep the
    // public Roaming protocol root (including redirected profiles) across app IDs.
    if (!SetEnvironmentVariableW(L"USERPROFILE", data.c_str())) return 1;
    if (!CreateProcessW(runner.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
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
    if (ResumeThread(thread.value) == static_cast<DWORD>(-1)) {
        if (independent) DeleteFileW(isolated.c_str());
        TerminateProcess(process.value, 1);
        return 1;
    }
    if (independent && !deliverIndependent(runner, folder, request.path, child)) {
        TerminateProcess(process.value, 1); // Only our own child; never close the existing preview.
        DeleteFileW(isolated.c_str());
        return 1;
    }
    if (handoff) activate(runner, folder, source, exists(folder + L"preparing"), independent ? child.dwProcessId : 0);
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
    return 0;
} catch (...) { return 1; }
#endif
