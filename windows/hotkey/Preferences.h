#pragma once

#include <windows.h>
#include <string>
#include <string_view>

namespace preferences {
enum class Setting { Font, Resident };
constexpr DWORD maxBytes = 16 * 1024;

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

    Document(std::string_view input, Setting setting) : text(input),
        key(setting == Setting::Resident ? "instantResident" : "enableFontPreview"), enabled(setting == Setting::Resident) {}
    bool read() {
        if (text.empty() || text.size() > maxBytes ||
            !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0)) return false;
        token("\xef\xbb\xbf");
        space();
        if (!object(0)) return false;
        space();
        return pos == text.size();
    }
    void toggle(std::string& bytes) const {
        if (begin != text.npos) bytes.replace(begin, length, enabled ? "false" : "true");
        else bytes.insert(insert, std::string(hasMembers ? ",\"" : "\"") + std::string(key) + (enabled ? "\":false" : "\":true"));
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

inline bool toggle(const std::wstring& path, Setting setting) {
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
    if (!load(path, bytes)) return false;
    Document document(bytes, setting);
    if (!document.read()) return false;
    document.toggle(bytes);
    if (bytes.size() > maxBytes) return false;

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
}
