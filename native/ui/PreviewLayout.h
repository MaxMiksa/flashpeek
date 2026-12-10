#pragma once
#include "D2DContext.h"
#include "../core/PreviewModel.h"
#include <span>

namespace fp::ui {
// Renderers can supply already loaded content; opening layout never performs I/O.
struct OpeningContent {
    std::span<const std::wstring> headers;
    std::span<const std::vector<std::wstring>> rows;
    std::wstring_view markdown;
};

class PreviewLayout {
public:
    static RECT openingBounds(HWND anchor, const PreviewDocument& doc, UINT windowDpi,
                              DWORD style, DWORD exStyle, OpeningContent content = {});
    static RECT fullscreenBounds(HWND window);
    static SIZE imageTarget(HWND anchor, UINT windowDpi, DWORD style, DWORD exStyle);
};
std::wstring humanSize(uint64_t size, bool zh);
}  // namespace fp::ui
