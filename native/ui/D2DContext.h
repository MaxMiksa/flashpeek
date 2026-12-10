#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d2d1.h> // Geometry and palette types only; no Direct2D objects.
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <string_view>

namespace fp::ui {
using Microsoft::WRL::ComPtr;

enum class UiFont { Title, Meta, Normal, Heading, Icon };

class D2DContext {
public:
    D2DContext() = default;
    ~D2DContext() { reset(); }
    D2DContext(const D2DContext&) = delete;
    D2DContext& operator=(const D2DContext&) = delete;
    HRESULT create(HWND window);
    HRESULT resize(UINT width, UINT height, UINT dpi);
    bool present() const noexcept;
    bool present(HDC paintDC, RECT update) const noexcept;
    void reset() noexcept;
    bool ready() const noexcept { return dib_ != nullptr; }
    HDC dc() const noexcept { return memoryDC_; }
    D2D1_SIZE_F size() const noexcept { return {static_cast<float>(width_) * pixelDip(),
                                               static_cast<float>(height_) * pixelDip()}; }
    float pixelDip() const noexcept { return 96.0f / static_cast<float>(dpi_); }
    int px(float dip) const noexcept;
    RECT pixels(D2D1_RECT_F bounds) const noexcept;
    UINT width() const noexcept { return width_; }
    UINT height() const noexcept { return height_; }
    uint32_t* writablePixels() const noexcept { GdiFlush(); return bits_; }

    void clear(D2D1_COLOR_F color) const noexcept;
    void fill(D2D1_RECT_F rect, D2D1_COLOR_F color) const noexcept;
    void rounded(D2D1_RECT_F rect, float radius, const D2D1_COLOR_F* fill,
                 const D2D1_COLOR_F* edge = nullptr) const noexcept;
    void gradient(float width, float height, D2D1_COLOR_F top, D2D1_COLOR_F bottom,
                  D2D1_COLOR_F edge) const noexcept;
    HFONT font(UiFont kind) noexcept;
    HFONT bodyFont(bool code, float size) noexcept;
    void selectFont(HFONT font) const noexcept;
    void text(int x, int y, std::wstring_view value, D2D1_COLOR_F color, const RECT* clip = nullptr) const noexcept;
    static void setWindowAppearance(HWND window, bool dark, bool fullscreen) noexcept;
    static void trimWorkingSet() noexcept;

private:
    void clearFonts() noexcept;
    HWND window_ = nullptr;
    HDC memoryDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ originalBitmap_ = nullptr;
    uint32_t* bits_ = nullptr;
    std::array<HFONT, 5> fonts_{};
    HFONT body_ = nullptr;
    float bodySize_ = 0;
    bool bodyCode_ = false;
    UINT width_ = 0, height_ = 0, dpi_ = 96;
};

COLORREF rgb(D2D1_COLOR_F color) noexcept;
uint32_t bgra(D2D1_COLOR_F color) noexcept;
void drawLabel(D2DContext& gfx, UiFont font, std::wstring_view text,
               D2D1_RECT_F bounds, D2D1_COLOR_F color, bool centered = false);
bool contains(D2D1_RECT_F rect, D2D1_POINT_2F point) noexcept;

class DcClip {
public:
    DcClip(HDC dc, RECT clip) noexcept : dc_(dc), saved_(SaveDC(dc)) {
        if (saved_) IntersectClipRect(dc, clip.left, clip.top, clip.right, clip.bottom);
    }
    ~DcClip() { if (saved_) RestoreDC(dc_, saved_); }
    DcClip(const DcClip&) = delete;
    DcClip& operator=(const DcClip&) = delete;
private:
    HDC dc_;
    int saved_;
};
}  // namespace fp::ui
