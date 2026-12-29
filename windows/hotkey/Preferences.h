#pragma once

#include <windows.h>
#include <string>
#include <string_view>
#include "HotkeyShortcut.h"
#include "SmartResidency.h"

namespace preferences {
enum class Setting { Font, Resident, ResidencyMode, PreviewShortcut, PreviewShortcutEnabled };
constexpr DWORD maxBytes = 16 * 1024;

constexpr std::string_view settingKey(Setting setting) {
    switch (setting) {
    case Setting::ResidencyMode: return "residencyMode";
    case Setting::Resident: return "instantResident";
    case Setting::PreviewShortcut: return "previewShortcut";
    case Setting::PreviewShortcutEnabled: return "previewShortcutEnabled";
    default: return "enableFontPreview";
    }
}

// Validate the object and locate the one value we own. Keep all other bytes
// intact, including nested objects, numeric spelling, and UTF-8/BOM.
class Document {
    std::string_view text;
    std::string_view key;
    size_t pos{};

    char peek() const { return pos < text.size() ? text[pos] : '\0'; }
    void space() { while (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') ++pos; }
    bool take(char c) { if (peek() != c) return false; ++pos; return true; }
    bool token(std::string_view word) {
        if (text.substr(pos, word.size()) != word) return false;
        pos += word.size();
        return true;
    }
    bool digit() const { return peek() >= '0' && peek() <= '9'; }
    bool digits() {
        if (!digit()) return false;
        do { ++pos; } while (digit());
        return true;
    }
    bool number() {
        take('-');
        if (!take('0') && !digits()) return false;
        if (take('.') && !digits()) return false;
        if (take('e') || take('E')) {
            if (!take('+')) take('-');
            if (!digits()) return false;
        }
        return true;
    }
    bool string(bool* matches = nullptr) {
        if (!take('"')) return false;
        size_t matched = 0;
        while (pos < text.size()) {
            unsigned c = static_cast<unsigned char>(text[pos++]);
            if (c == '"') {
                if (matches) *matches = matched == key.size();
                return true;
            }
            if (c < 0x20) return false;
            if (c == '\\') {
                c = static_cast<unsigned char>(peek());
                if (!c) return false;
                ++pos;
                if (c == 'u') {
                    c = 0;
                    constexpr std::string_view hex = "0123456789abcdef0123456789ABCDEF";
                    for (int i = 0; i < 4; ++i) {
                        const auto index = hex.find(peek());
                        if (index == hex.npos) return false;
                        c = c * 16 + static_cast<unsigned>(index % 16);
                        ++pos;
                    }
                } else if (std::string_view("\"\\/bfnrt").find(static_cast<char>(c)) == text.npos) return false;
            }
            matched = matched < key.size() && c == static_cast<unsigned char>(key[matched]) ? matched + 1 : key.size() + 1;
        }
        return false;
    }
    bool value(unsigned depth) {
        if (depth > 64) return false;
        switch (peek()) {
        case '{': return object(depth);
        case '[':
            ++pos;
            space();
            if (take(']')) return true;
            do {
                space();
                if (!value(depth + 1)) return false;
                space();
            } while (take(','));
            return take(']');
        case '"': return string();
        case 't': return token("true");
        case 'f': return token("false");
        case 'n': return token("null");
        default: return number();
        }
    }
    bool object(unsigned depth) {
        if (!take('{')) return false;
        space();
        if (peek() == '}') { if (!depth) insert = pos; ++pos; return true; }
        do {
            space();
            bool ours = false;
            if (!string(depth ? nullptr : &ours)) return false;
            space();
            if (!take(':')) return false;
            space();
            const auto start = pos;
            if (!value(depth + 1)) return false;
            if (ours) {
                if (begin != text.npos) return false;
                begin = start;
                length = pos - start;
                enabled = text.substr(begin, length) == "true";
            }
            if (!depth) { insert = pos; hasMembers = true; }
            space();
        } while (take(','));
        return take('}');
    }

public:
    size_t begin = std::string_view::npos, length{}, insert{};
    bool enabled{}, hasMembers{};

    Document(std::string_view input, Setting setting) :
        text(input), key(settingKey(setting)), enabled(setting == Setting::Resident) {}
    bool read() {
        if (text.empty() || text.size() > maxBytes ||
            !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0)) return false;
        token("\xef\xbb\xbf");
        space();
        if (!object(0)) return false;
        space();
        return pos == text.size();
    }
    std::string_view member() const {
        return begin == text.npos ? std::string_view{} : text.substr(begin, length);
    }
    void assign(std::string& bytes, std::string_view json) const {
        if (begin != text.npos) bytes.replace(begin, length, json);
        else bytes.insert(insert, std::string(hasMembers ? ",\"" : "\"") + std::string(key) + "\":" + std::string(json));
    }
};

struct File {
    HANDLE value;
    ~File() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

inline bool load(const std::wstring& path, std::string& bytes) {
    if (path.empty()) return false;
    File file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return false;
        bytes = "{}";
        return true;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.value, &info) || info.nFileSizeHigh || info.nFileSizeLow > maxBytes ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return false;
    bytes.resize(info.nFileSizeLow);
    DWORD read = 0;
    return ReadFile(file.value, bytes.data(), info.nFileSizeLow, &read, nullptr) && read == info.nFileSizeLow;
}

inline bool enabled(const std::wstring& path, Setting setting) {
    std::string bytes;
    if (!load(path, bytes)) return false;
    Document document(bytes, setting);
    return document.read() && document.enabled;
}

inline residency::Mode mode(const std::wstring& path) {
    using residency::Mode;
    std::string bytes;
    if (!load(path, bytes)) return Mode::LowMemory;
    Document current(bytes, Setting::ResidencyMode);
    if (!current.read()) return Mode::LowMemory;
    if (current.member() == "\"smart\"") return Mode::Smart;
    if (current.member() == "\"instant\"") return Mode::Instant;
    if (current.member() == "\"low-memory\"") return Mode::LowMemory;
    Document legacy(bytes, Setting::Resident);
    return legacy.read() && legacy.enabled ? Mode::Instant : Mode::LowMemory;
}

struct ShortcutConfig {
    hotkey::Shortcut shortcut = hotkey::DefaultShortcut;
    bool enabled = true;
};

inline ShortcutConfig shortcut(const std::wstring& path) {
    ShortcutConfig result;
    std::string bytes;
    if (!load(path, bytes)) return {hotkey::DefaultShortcut, false};
    Document enabled(bytes, Setting::PreviewShortcutEnabled);
    result.enabled = enabled.read() && (enabled.member().empty() || enabled.enabled);
    Document chord(bytes, Setting::PreviewShortcut);
    if (chord.read()) {
        const auto value = chord.member();
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            hotkey::parseShortcut(value.substr(1, value.size() - 2), result.shortcut);
    }
    return result;
}

template<class Edit>
bool updateDocument(const std::wstring& path, Edit edit) {
    const auto slash = path.find_last_of(L'\\');
    if (slash == path.npos) return false;
    const auto folder = path.substr(0, slash);
    if (!CreateDirectoryW(folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    const auto attrs = GetFileAttributesW(folder.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return false;

    // Serialize cooperating tray writers; reread at click time, not when the menu was drawn.
    File lock{CreateFileW((path + L".lock").c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_DELETE_ON_CLOSE, nullptr)};
    if (lock.value == INVALID_HANDLE_VALUE) return false;
    std::string bytes;
    if (!load(path, bytes) || !edit(bytes) || bytes.size() > maxBytes) return false;

    // Exclusive creation in the same directory, then one atomic replacement.
    const auto temporary = path + L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    bool written = false;
    {
        File file{CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (file.value == INVALID_HANDLE_VALUE) return false;
        DWORD count = 0;
        written = WriteFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) &&
            count == bytes.size() && FlushFileBuffers(file.value);
    }
    if (written && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temporary.c_str());
    return false;
}

inline bool assign(std::string& bytes, Setting setting, std::string_view json) {
    Document document(bytes, setting);
    if (!document.read()) return false;
    if (json.empty()) json = document.enabled ? "false" : "true";
    document.assign(bytes, json);
    return true;
}

inline bool update(const std::wstring& path, Setting setting, std::string_view json = {}) {
    return updateDocument(path, [&](std::string& bytes) { return assign(bytes, setting, json); });
}

inline bool toggle(const std::wstring& path, Setting setting) { return update(path, setting); }

inline bool setMode(const std::wstring& path, residency::Mode mode) {
    using residency::Mode;
    return update(path, Setting::ResidencyMode,
        mode == Mode::Smart ? "\"smart\"" : mode == Mode::Instant ? "\"instant\"" : "\"low-memory\"");
}

inline bool setShortcut(const std::wstring& path, hotkey::Shortcut value) {
    const auto text = hotkey::formatShortcut(value);
    return !text.empty() && update(path, Setting::PreviewShortcut, "\"" + text + "\"");
}

inline bool setShortcutEnabled(const std::wstring& path, bool enabled) {
    return update(path, Setting::PreviewShortcutEnabled, enabled ? "true" : "false");
}

inline bool resetShortcut(const std::wstring& path) {
    return updateDocument(path, [](std::string& bytes) {
        return assign(bytes, Setting::PreviewShortcut, "\"Space\"") &&
            assign(bytes, Setting::PreviewShortcutEnabled, "true");
    });
}
}
