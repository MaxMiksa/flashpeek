#pragma once
#include <windows.h>
#include <algorithm>
#include <string>
#include <string_view>
#include "../ProcessArguments.h"

namespace clipboard_preview {
enum class Result { Opened, Invalid, Busy, Failed };

// No current directory, shell expansion, URI resolution or command parsing.
inline std::wstring pathFromText(std::wstring_view text) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == text.npos) return {};
    text = text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
    if (text.size() >= 2 && text.front() == L'"' && text.back() == L'"')
        text = text.substr(1, text.size() - 2);
    if (text.size() < 3 || text.size() > 32767 ||
        !((text[0] >= L'A' && text[0] <= L'Z') || (text[0] >= L'a' && text[0] <= L'z')) ||
        text[1] != L':' || (text[2] != L'\\' && text[2] != L'/')) return {};
    if (text.find_first_of(L":\"<>|?*", 2) != text.npos ||
        std::any_of(text.begin(), text.end(), [](wchar_t c) { return c < L' '; })) return {};
    return std::wstring(text);
}

inline Result read(DWORD sequence, std::wstring& path) {
    for (int tries = 0; !OpenClipboard(nullptr); ++tries) {
        if (tries == 4) return Result::Busy;
        Sleep(20);
    }
    struct Close { ~Close() { CloseClipboard(); } } close;
    if (sequence && GetClipboardSequenceNumber() != sequence) return Result::Busy;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return Result::Invalid;
    const auto memory = GetClipboardData(CF_UNICODETEXT);
    if (!memory) return Result::Busy;
    const auto limit = (std::min)(GlobalSize(memory) / sizeof(wchar_t), size_t{32772});
    const auto text = static_cast<const wchar_t*>(GlobalLock(memory));
    if (!text) return Result::Busy;
    struct Unlock { HGLOBAL h; ~Unlock() { GlobalUnlock(h); } } unlock{memory};
    const auto end = std::find(text, text + limit, L'\0');
    if (end == text + limit) return Result::Invalid;
    path = pathFromText({text, static_cast<size_t>(end - text)});
    return path.empty() ? Result::Invalid : Result::Opened;
}

inline Result preview(const std::wstring& folder, DWORD sequence) {
    std::wstring path;
    const auto result = read(sequence, path);
    if (result != Result::Opened) return result;
    // The CLI enforces the same local-volume, file-access and save rules.
    const auto launcher = folder + L"FlashPeek.exe";
    auto command = quoteArgument(launcher) + L" -- " + quoteArgument(path);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(launcher.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, folder.c_str(), &startup, &child)) return Result::Failed;
    AllowSetForegroundWindow(child.dwProcessId);
    CloseHandle(child.hThread);
    DWORD code = 1;
    WaitForSingleObject(child.hProcess, INFINITE);
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    return code == 0 ? Result::Opened : Result::Failed;
}
}
