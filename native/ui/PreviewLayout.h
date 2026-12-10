#pragma once
#include "D2DContext.h"
#include "../core/PreviewModel.h"

namespace fp::ui {
class PreviewLayout {
public:
    static RECT openingBounds(HWND anchor, const PreviewDocument& doc, UINT windowDpi,
                              DWORD style, DWORD exStyle);
    static RECT fullscreenBounds(HWND window);
    static SIZE imageTarget(HWND anchor, UINT windowDpi, DWORD style, DWORD exStyle);
};
std::wstring humanSize(uint64_t size, bool zh);
}  // namespace fp::ui
