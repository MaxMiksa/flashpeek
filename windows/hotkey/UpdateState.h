#pragma once

#include <initializer_list>
#include <string_view>
#include <utility>

namespace update_state {
// The updater and installer publish flat JSON string records. Parse whole records,
// not substrings that could also appear in a URL or an escaped string value.
class Strings {
    std::wstring_view input;

    bool take(wchar_t expected) {
        const auto first = input.find_first_not_of(L" \t\r\n");
        if (first != input.npos) input.remove_prefix(first);
        if (input.empty() || input.front() != expected) return false;
        input.remove_prefix(1);
        return true;
    }

    bool string(std::wstring& out) {
        if (!take(L'"')) return false;
        while (!input.empty()) {
            wchar_t c = input.front();
            input.remove_prefix(1);
            if (c == L'"') return true;
            if (c < 0x20) return false;
            if (c == L'\\') {
                if (input.empty()) return false;
                c = input.front();
                input.remove_prefix(1);
                constexpr std::wstring_view escaped = L"\"\\/bfnrt", decoded = L"\"\\/\b\f\n\r\t";
                const auto index = escaped.find(c);
                if (index != escaped.npos) c = decoded[index];
                else if (c == L'u' && input.size() >= 4) {
                    unsigned value = 0;
                    for (const auto digit : input.substr(0, 4)) {
                        const auto hex = std::wstring_view(L"0123456789abcdef0123456789ABCDEF").find(digit);
                        if (hex == input.npos) return false;
                        value = (value << 4) | (static_cast<unsigned>(hex) % 16);
                    }
                    input.remove_prefix(4);
                    c = static_cast<wchar_t>(value);
                } else return false;
            }
            out += c;
        }
        return false;
    }

public:
    explicit Strings(std::wstring_view text) : input(text) {}
    bool read(std::initializer_list<std::pair<std::wstring_view, std::wstring&>> fields) {
        if (!take(L'{')) return false;
        do {
            std::wstring key, value;
            if (!string(key) || !take(L':') || !string(value)) return false;
            for (const auto& field : fields) if (field.first == key) {
                if (!field.second.empty() || value.empty()) return false;
                field.second = std::move(value);
                break;
            }
        } while (take(L','));
        return take(L'}') && input.find_first_not_of(L" \t\r\n") == input.npos;
    }
};

inline std::wstring read(const std::wstring& path) {
    if (path.empty()) return {};
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    // Check size and close even if allocation fails.
    struct Close { HANDLE file; ~Close() { CloseHandle(file); } } close{file};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info) || info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > 128 * 1024 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) return {};
    std::string bytes(info.nFileSizeLow, '\0');
    DWORD count = 0;
    if (!ReadFile(file, bytes.data(), info.nFileSizeLow, &count, nullptr) || count != info.nFileSizeLow) return {};
    const int length = static_cast<int>(count);
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length, nullptr, 0);
    if (!size) return {};
    std::wstring result(static_cast<size_t>(size), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length, result.data(), size)) return {};
    if (result.front() == L'\ufeff') result.erase(0, 1);
    return result;
}

struct Installation {
    std::wstring mode, version, channel, feed;
    bool load(const std::wstring& folder) {
        const auto json = read(folder + L"install-manifest.json");
        return Strings(json).read({{L"mode", mode}, {L"version", version}, {L"channel", channel}, {L"feedUrl", feed}}) &&
            mode == L"installed" && !version.empty() && !channel.empty() && !feed.empty();
    }

    std::wstring pending(const std::wstring& path) const {
        const auto json = read(path);
        std::wstring next, current, pendingChannel, pendingFeed;
        if (!Strings(json).read({{L"version", next}, {L"installedVersion", current},
            {L"channel", pendingChannel}, {L"feedUrl", pendingFeed}}) ||
            current != version || pendingChannel != channel || pendingFeed != feed || next == version || next.empty() ||
            next.size() > 128 || next.find_first_not_of(L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz.-+") != next.npos) return {};
        return next;
    }
};
}
