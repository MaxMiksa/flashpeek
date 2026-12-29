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
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int count = 0;
    const auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    DWORD host = 0;
    if (args && count == 2) {
        const std::wstring value = args[1];
        if (!value.empty() && value.size() <= 10 && value.find_first_not_of(L"0123456789") == value.npos) {
            const auto pid = std::stoull(value);
            if (pid < MAXDWORD) host = static_cast<DWORD>(pid); // Never grant ASFW_ANY.
        }
    }
    if (args) LocalFree(args);
    if (!host) return 1;

    const auto foreground = GetForegroundWindow();
    DWORD source = 0;
    if (!foreground || !GetWindowThreadProcessId(foreground, &source) || !source || source != parentPid()) return 1;
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return 1;
    path.resize(length);
    path.resize(path.find_last_of(L'\\') + 1);
    // This relay has no path or command arguments and never touches the selected file.
    if (!installedProcess(source, path + L"FlashPeek.Runner.exe") ||
        !installedProcess(host, path + L"FlashPeekRequestHost.exe") || GetForegroundWindow() != foreground) return 1;
    return AllowSetForegroundWindow(host) ? 0 : 1;
}
