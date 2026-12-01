#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <string>

namespace {
DWORD parentPid() {
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD parent = 0;
    for (auto found = Process32FirstW(snapshot, &entry); found; found = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID != GetCurrentProcessId()) continue;
        parent = entry.th32ParentProcessID;
        break;
    }
    CloseHandle(snapshot);
    return parent;
}

bool installedProcess(DWORD pid, const std::wstring& expected) {
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    std::wstring path(expected.size() + 1, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    const bool match = QueryFullProcessImageNameW(process, 0, path.data(), &size) &&
        size == expected.size() && _wcsicmp(path.c_str(), expected.c_str()) == 0;
    CloseHandle(process);
    return match;
}
constexpr wchar_t returnWindow[] = L"FlashPeek.Nested.ReturnWindow";
constexpr wchar_t returnPid[] = L"FlashPeek.Nested.ReturnPid";

HWND visibleViewer(DWORD pid, const std::wstring& runner) {
    if (!pid || !installedProcess(pid, runner)) return nullptr;
    HWND viewer = nullptr;
    for (HWND w = nullptr; (w = FindWindowExW(nullptr, w, L"NshWindow", nullptr));) {
        DWORD owner = 0;
        if (!GetWindowThreadProcessId(w, &owner) || owner != pid || !IsWindowVisible(w) ||
            GetPropW(w, L"nsh.app.dev.flashpeek.windows.v2") || IsIconic(w)) continue;
        if (viewer) return nullptr;
        viewer = w;
    }
    return viewer;
}

// Weak return address, not a Win32 owner: a child with unsaved edits must
// survive closing its parent. Never focus an unrelated or background app.
bool nestedFocus(DWORD caller, DWORD childPid, bool back, bool enter, const std::wstring& runner) {
    const HWND source = visibleViewer(caller, runner);
    if (!source) return false;
    HWND target;
    if (back) {
        target = visibleViewer(HandleToULong(GetPropW(source, returnPid)), runner);
        if (!target || target != GetPropW(source, returnWindow)) return false;
    } else {
        target = visibleViewer(childPid, runner);
        if (!target || target == source || GetPropW(target, returnWindow)) return false;
        if (!SetPropW(target, returnPid, ULongToHandle(caller)) || !SetPropW(target, returnWindow, source)) return false;
    }
    if (!enter || GetForegroundWindow() != source || !IsWindowEnabled(target)) return false;
    return SetForegroundWindow(target) != FALSE;
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int count = 0;
    const auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    DWORD host = 0;
    const bool back = args && count == 2 && !wcscmp(args[1], L"--back");
    const bool enter = args && count == 3 && !wcscmp(args[1], L"--enter");
    const bool link = args && count == 3 && !wcscmp(args[1], L"--link");
    if (args && (count == 2 || enter || link)) {
        const std::wstring value = args[count - 1];
        if (!value.empty() && value.size() <= 10 && value.find_first_not_of(L"0123456789") == value.npos) {
            const auto pid = std::stoull(value);
            if (pid < MAXDWORD) host = static_cast<DWORD>(pid); // Never grant ASFW_ANY.
        }
    }
    if (args) LocalFree(args);
    if (!host && !back) return 1;

    const auto foreground = GetForegroundWindow();
    DWORD source = 0;
    const DWORD caller = parentPid();
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return 1;
    path.resize(length);
    path.resize(path.find_last_of(L'\\') + 1);
    if (back || enter || link)
        return nestedFocus(caller, host, back, back || enter, path + L"FlashPeek.Runner.exe") ? 0 : 1;
    if (!foreground || !GetWindowThreadProcessId(foreground, &source) || !source || source != caller) return 1;
    // This relay has no path or command arguments and never touches the selected file.
    if (!installedProcess(source, path + L"FlashPeek.Runner.exe") ||
        !installedProcess(host, path + L"FlashPeekRequestHost.exe") || GetForegroundWindow() != foreground) return 1;
    return AllowSetForegroundWindow(host) ? 0 : 1;
}
