#include "D2DContext.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <dwmapi.h>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdi32.lib")

namespace fp::ui {
namespace {
unsigned channel(float v) noexcept { return static_cast<unsigned>(v * 255.0f + 0.5f); }
HFONT makeFont(int pixels, int weight, const wchar_t* family) noexcept {
    return CreateFontW(-std::max(1, pixels), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, family);
}
}  // namespace

COLORREF rgb(D2D1_COLOR_F c) noexcept { return RGB(channel(c.r), channel(c.g), channel(c.b)); }
uint32_t bgra(D2D1_COLOR_F c) noexcept {
    return (channel(c.r) << 16) | (channel(c.g) << 8) | channel(c.b);
}

HRESULT D2DContext::create(HWND window) {
    reset();
    RECT client{};
    if (!GetClientRect(window, &client)) return E_HANDLE;
    memoryDC_ = CreateCompatibleDC(nullptr);
    if (!memoryDC_) return E_OUTOFMEMORY;
    SetBkMode(memoryDC_, TRANSPARENT);
    SetTextAlign(memoryDC_, TA_LEFT | TA_TOP | TA_NOUPDATECP);
    window_ = window;
    const HRESULT hr = resize(static_cast<UINT>(std::max(1L, client.right)),
                              static_cast<UINT>(std::max(1L, client.bottom)), GetDpiForWindow(window));
    if (FAILED(hr)) reset();
    return hr;
}

HRESULT D2DContext::resize(UINT width, UINT height, UINT dpi) {
    if (!width || !height) return S_FALSE;
    if (!memoryDC_) return E_UNEXPECTED;
    if (width > INT_MAX / 4 || height > INT_MAX) return E_INVALIDARG;
    dpi = dpi ? dpi : 96u;
    if (width != width_ || height != height_ || !dib_) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = static_cast<LONG>(width);
        info.bmiHeader.biHeight = -static_cast<LONG>(height);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        const HBITMAP next = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!next) return E_OUTOFMEMORY;
        const HGDIOBJ previous = SelectObject(memoryDC_, next);
        if (!previous || previous == HGDI_ERROR) {
            DeleteObject(next);
            return E_FAIL;
        }
        if (dib_) DeleteObject(dib_);
        else originalBitmap_ = previous;
        dib_ = next;
        bits_ = static_cast<uint32_t*>(bits);
        width_ = width;
        height_ = height;
    }
    if (dpi_ != dpi) clearFonts();
    dpi_ = dpi;
    return S_OK;
}

bool D2DContext::present() const noexcept {
    if (!ready()) return false;
    const HDC windowDC = GetDC(window_);
    if (!windowDC) return false;
    const bool copied = present(windowDC, {0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)});
    ReleaseDC(window_, windowDC);
    return copied;
}

bool D2DContext::present(HDC paintDC, RECT update) const noexcept {
    if (!ready() || !paintDC) return false;
    const RECT bounds{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    if (!IntersectRect(&update, &update, &bounds)) return true;
    return BitBlt(paintDC, update.left, update.top, update.right - update.left, update.bottom - update.top,
                  memoryDC_, update.left, update.top, SRCCOPY) != FALSE;
}

void D2DContext::clearFonts() noexcept {
    if (memoryDC_) SelectObject(memoryDC_, GetStockObject(DEFAULT_GUI_FONT));
    for (auto& font : fonts_) {
        if (font) DeleteObject(font);
        font = nullptr;
    }
    if (body_) DeleteObject(body_);
    body_ = nullptr;
}

void D2DContext::reset() noexcept {
    clearFonts();
    if (memoryDC_) {
        if (originalBitmap_) SelectObject(memoryDC_, originalBitmap_);
        DeleteDC(memoryDC_);
    }
    if (dib_) DeleteObject(dib_);
    window_ = nullptr;
    memoryDC_ = nullptr;
    dib_ = nullptr;
    bits_ = nullptr;
    originalBitmap_ = nullptr;
    width_ = height_ = 0;
    dpi_ = 96;
}

int D2DContext::px(float dip) const noexcept { return static_cast<int>(std::lround(dip / pixelDip())); }
RECT D2DContext::pixels(D2D1_RECT_F r) const noexcept { return {px(r.left), px(r.top), px(r.right), px(r.bottom)}; }

void D2DContext::clear(D2D1_COLOR_F color) const noexcept {
    auto* bits = writablePixels();
    std::fill_n(bits, static_cast<size_t>(width_) * height_, bgra(color));
}

void D2DContext::fill(D2D1_RECT_F rect, D2D1_COLOR_F color) const noexcept {
    const auto r = pixels(rect);
    SetDCBrushColor(memoryDC_, rgb(color));
    FillRect(memoryDC_, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void D2DContext::rounded(D2D1_RECT_F rect, float radius, const D2D1_COLOR_F* fillColor,
                         const D2D1_COLOR_F* edge) const noexcept {
    const auto r = pixels(rect);
    if (r.left >= r.right || r.top >= r.bottom) return;
    const HGDIOBJ brush = SelectObject(memoryDC_, GetStockObject(fillColor ? DC_BRUSH : NULL_BRUSH));
    const HGDIOBJ pen = SelectObject(memoryDC_, GetStockObject(edge ? DC_PEN : NULL_PEN));
    if (fillColor) SetDCBrushColor(memoryDC_, rgb(*fillColor));
    if (edge) SetDCPenColor(memoryDC_, rgb(*edge));
    const int diameter = std::max(1, px(radius * 2.0f));
    RoundRect(memoryDC_, r.left, r.top, r.right, r.bottom, diameter, diameter);
    SelectObject(memoryDC_, pen);
    SelectObject(memoryDC_, brush);
}

void D2DContext::gradient(float width, float height, D2D1_COLOR_F top, D2D1_COLOR_F bottom,
                          D2D1_COLOR_F edge) const noexcept {
    const auto columns = std::min(width_, static_cast<UINT>(std::max(0, px(width))));
    const auto rows = std::min(height_, static_cast<UINT>(std::max(0, px(height))));
    auto* dst = writablePixels();
    for (UINT y = 0; y < rows; ++y, dst += width_) {
        const float t = rows > 1 ? static_cast<float>(y) / static_cast<float>(rows - 1) : 0.0f;
        const auto lerp = [t](float a, float b) { return a + (b - a) * t; };
        const float a = lerp(top.a, bottom.a);
        const unsigned inverse = 255u - channel(a);
        const unsigned ar = channel(lerp(top.r, bottom.r) * a);
        const unsigned ag = channel(lerp(top.g, bottom.g) * a);
        const unsigned ab = channel(lerp(top.b, bottom.b) * a);
        for (UINT x = 0; x < columns; ++x) {
            const uint32_t p = dst[x];
            unsigned r = ar + (inverse * ((p >> 16) & 255u) + 127u) / 255u;
            unsigned g = ag + (inverse * ((p >> 8) & 255u) + 127u) / 255u;
            unsigned b = ab + (inverse * (p & 255u) + 127u) / 255u;
            if (y + 1 == rows) {
                const auto bkg = 255u - channel(edge.a);
                r = channel(edge.r * edge.a) + (r * bkg + 127u) / 255u;
                g = channel(edge.g * edge.a) + (g * bkg + 127u) / 255u;
                b = channel(edge.b * edge.a) + (b * bkg + 127u) / 255u;
            }
            dst[x] = (r << 16) | (g << 8) | b;
        }
    }
}

HFONT D2DContext::font(UiFont kind) noexcept {
    auto& slot = fonts_[static_cast<size_t>(kind)];
    if (!slot) {
        constexpr int sizes[]{13, 12, 13, 16, 15};
        const auto index = static_cast<size_t>(kind);
        slot = makeFont(px(static_cast<float>(sizes[index])),
                        kind == UiFont::Heading || kind == UiFont::Title ? FW_SEMIBOLD : FW_NORMAL,
                        kind == UiFont::Icon ? L"Segoe MDL2 Assets" : L"Segoe UI");
    }
    return slot;
}

HFONT D2DContext::bodyFont(bool code, float size) noexcept {
    if (!body_ || bodyCode_ != code || bodySize_ != size) {
        if (body_) {
            SelectObject(memoryDC_, GetStockObject(DEFAULT_GUI_FONT));
            DeleteObject(body_);
        }
        body_ = makeFont(px(size), FW_NORMAL, code ? L"Consolas" : L"Segoe UI");
        bodySize_ = size;
        bodyCode_ = code;
    }
    return body_;
}

void D2DContext::selectFont(HFONT f) const noexcept {
    SelectObject(memoryDC_, f ? f : GetStockObject(DEFAULT_GUI_FONT));
}

void D2DContext::text(int x, int y, std::wstring_view value, D2D1_COLOR_F color, const RECT* clip) const noexcept {
    if (value.empty()) return;
    SetTextColor(memoryDC_, rgb(color));
    ExtTextOutW(memoryDC_, x, y, clip ? ETO_CLIPPED : 0, clip, value.data(), static_cast<UINT>(value.size()), nullptr);
}

void D2DContext::setWindowAppearance(HWND window, bool dark, bool fullscreen) noexcept {
    const BOOL useDark = dark;
    if (FAILED(DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark))))
        DwmSetWindowAttribute(window, 19, &useDark, sizeof(useDark));
    const DWM_WINDOW_CORNER_PREFERENCE corners = fullscreen ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
}

void D2DContext::trimWorkingSet() noexcept {
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}

void drawLabel(D2DContext& gfx, UiFont kind, std::wstring_view value, D2D1_RECT_F bounds,
               D2D1_COLOR_F color, bool centered) {
    if (value.empty() || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
    gfx.selectFont(gfx.font(kind));
    auto rect = gfx.pixels(bounds);
    SetTextColor(gfx.dc(), rgb(color));
    const UINT align = centered ? DT_CENTER : DT_LEFT;
    DrawTextW(gfx.dc(), value.data(), static_cast<int>(value.size()), &rect,
              align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

bool contains(D2D1_RECT_F rect, D2D1_POINT_2F point) noexcept {
    return point.x >= rect.left && point.x < rect.right && point.y >= rect.top && point.y < rect.bottom;
}
}  // namespace fp::ui
