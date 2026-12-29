#pragma once
#include "RichSupport.h"

namespace fp::ui {
inline constexpr std::wstring_view clipboardIpcPath = L":flashpeek:clipboard";
class ImageRenderer;
struct ClipboardCapture {
    std::wstring path, text;
    size_t dibBytes = 0;
    bool busy = false, truncated = false;
};
ClipboardCapture captureClipboard(ImageRenderer& image, PreviewDocument& doc, CancelToken cancel);
// The source is tightly packed, top-down BGRA8. The short overload uses straight alpha.
bool copyBgraDib(HWND owner, const void* pixels, UINT width, UINT height) noexcept;
bool copyBgraDib(HWND owner, const void* pixels, UINT width, UINT height,
                 bool premultiplied, unsigned clockwiseTurns) noexcept;
FileIdentity probeSource(std::wstring_view path);
} // namespace fp::ui
