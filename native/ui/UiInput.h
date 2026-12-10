#pragma once
#include "RichSupport.h"

namespace fp::ui {
inline constexpr std::wstring_view clipboardIpcPath = L":flashpeek:clipboard";
struct ClipboardCapture {
    std::wstring path, text;
    std::vector<uint8_t> bmp;
    bool busy = false, truncated = false;
};
ClipboardCapture captureClipboard(HWND owner);
FileIdentity probeSource(std::wstring_view path);
} // namespace fp::ui
