#pragma once
#include <string>
#include <string_view>

// The Windows CRT treats backslashes before a quote (including the closing quote) specially.
inline std::wstring quoteArgument(std::wstring_view argument) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const auto c : argument) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        result += c;
    }
    result.append(slashes * 2, L'\\');
    return result + L'"';
}
