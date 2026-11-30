#pragma once
#include <windows.h>
#include <shlobj.h>
#include <string>
#include <vector>

namespace shell_icon {
enum class Theme { Light, Dark };
enum class Sync { Unchanged, Updated, Unavailable };

inline Theme systemTheme() {
    constexpr auto key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    for (const auto value : {L"SystemUsesLightTheme", L"AppsUseLightTheme"}) {
        DWORD light = 0, size = sizeof(light);
        if (RegGetValueW(HKEY_CURRENT_USER, key, value, RRF_RT_REG_DWORD, nullptr, &light, &size) == ERROR_SUCCESS)
            return light ? Theme::Light : Theme::Dark;
    }
    return Theme::Dark;
}

inline constexpr auto activeName = L"preview.ico";

inline std::vector<BYTE> readIcon(const std::wstring& path) {
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION info{};
    std::vector<BYTE> result;
    if (GetFileInformationByHandle(file, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        !info.nFileSizeHigh && info.nFileSizeLow >= 6 && info.nFileSizeLow <= 65536) {
        result.resize(info.nFileSizeLow);
        DWORD read = 0;
        if (!ReadFile(file, result.data(), info.nFileSizeLow, &read, nullptr) || read != info.nFileSizeLow ||
            result[0] || result[1] || result[2] != 1 || result[3] || !(result[4] || result[5]))
            result.clear();
    }
    CloseHandle(file);
    return result;
}

// Keep shortcut locations stable across theme switches. Publish by rename so
// Explorer and a tray DPI update can never read a partially written icon.
inline Sync synchronize(const std::wstring& folder, Theme theme) {
    const auto source = folder + (theme == Theme::Light ? L"preview-light.ico" : L"preview-dark.ico");
    const auto active = folder + activeName;
    const auto contents = readIcon(source);
    if (contents.empty()) return Sync::Unavailable;
    if (contents == readIcon(active)) return Sync::Unchanged;
    const auto temporary = active + L"." + std::to_wstring(GetCurrentProcessId()) +
        L"." + std::to_wstring(GetTickCount64()) + L".tmp";
    const auto file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return Sync::Unavailable;
    const auto length = static_cast<DWORD>(contents.size());
    DWORD written = 0;
    const bool complete = WriteFile(file, contents.data(), length, &written, nullptr) && written == length;
    CloseHandle(file);
    if (!complete || !MoveFileExW(temporary.c_str(), active.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(temporary.c_str());
        return Sync::Unavailable;
    }
    // Refresh only this icon's cache entry; don't reset the user's icon cache.
    const int index = Shell_GetCachedImageIndexW(active.c_str(), 0, 0);
    if (index >= 0) SHUpdateImageW(active.c_str(), 0, 0, index);
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, active.c_str(), nullptr);
    return Sync::Updated;
}
}
