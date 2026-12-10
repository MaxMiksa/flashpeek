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
// The source is tightly packed, top-down BGRA8. The short overload uses straight alpha.
bool copyBgraDib(HWND owner, const void* pixels, UINT width, UINT height) noexcept;
bool copyBgraDib(HWND owner, const void* pixels, UINT width, UINT height,
                 bool premultiplied, unsigned clockwiseTurns) noexcept;
FileIdentity probeSource(std::wstring_view path);
} // namespace fp::ui
