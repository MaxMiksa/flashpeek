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
#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace fp { struct ThemePalette; struct DesignTokens; }
namespace fp::ui {
using Microsoft::WRL::ComPtr;

enum class UiFont { Title, Meta, Normal, Heading, Icon, LegacyIcon };
enum class PaintSurface { Contiguous, PlainText, FormattedText, Complex, Split };

class D2DContext {
public:
    explicit D2DContext(const DesignTokens& tokens) noexcept : tokens_(tokens) {}
    const DesignTokens& tokens() const noexcept { return tokens_; }
    ~D2DContext() { reset(); }
    D2DContext(const D2DContext&) = delete;
    D2DContext& operator=(const D2DContext&) = delete;
    HRESULT create(HWND window, bool minimal = false);
    HRESULT resize(UINT width, UINT height, UINT dpi, PaintSurface surface = PaintSurface::Contiguous);
    // Layout and GDI coordinates stay client-relative even with a short backing DIB.
    bool setBand(UINT top) noexcept;
    UINT bandTop() const noexcept { return bandTop_; }
    UINT bandRows() const noexcept { return bitmapRows_; }
    UINT bandBottom() const noexcept { return std::min(height_, bandTop_ + bitmapRows_); }
    RECT bandBounds() const noexcept {
        return {0, static_cast<LONG>(bandTop_), static_cast<LONG>(width_), static_cast<LONG>(bandBottom())};
    }
    bool intersectsBand(float top, float bottom) const noexcept {
        return bottom >= static_cast<float>(bandTop_) * pixelDip() &&
               top <= static_cast<float>(bandBottom()) * pixelDip();
    }
    bool present(HDC paintDC, RECT update) const noexcept;
    void reset() noexcept;
    bool ready() const noexcept { return dib_ != nullptr; }
    HDC dc() const noexcept { return memoryDC_; }
    D2D1_SIZE_F size() const noexcept { return {static_cast<float>(width_) * pixelDip(),
                                               static_cast<float>(height_) * pixelDip()}; }
    float dpi() const noexcept { return static_cast<float>(dpi_); }
    float pixelDip() const noexcept { return 96.0f / static_cast<float>(dpi_); }
    int px(float dip) const noexcept;
    RECT pixels(D2D1_RECT_F bounds) const noexcept;
    UINT width() const noexcept { return width_; }
    UINT height() const noexcept { return height_; }
    uint32_t* writablePixels() const noexcept { GdiFlush(); return bits_; }

    void clear(D2D1_COLOR_F color) const noexcept;
    void fill(D2D1_RECT_F rect, D2D1_COLOR_F color) const noexcept;
    void rounded(D2D1_RECT_F rect, float radius, const D2D1_COLOR_F* fill,
                 const D2D1_COLOR_F* edge = nullptr, unsigned edgePixels = 1) const noexcept;
    // Shadow strength is independent of the surface's opacity (zero means no shadow).
    void floatingPill(D2D1_RECT_F rect, float radius, const D2D1_COLOR_F& fill,
                      const D2D1_COLOR_F& edge, float shadow) const noexcept;
    void frostedCapsule(D2D1_RECT_F rect, const D2D1_COLOR_F& fill,
                        const D2D1_COLOR_F& edge, float shadow) const noexcept;
    void pillDivider(D2D1_RECT_F pill, float center, D2D1_COLOR_F ink) const noexcept;
    void thinScrollbar(D2D1_RECT_F track, D2D1_RECT_F thumb, const ThemePalette& palette,
                       bool hot) const noexcept;
    void gradient(float width, float height, D2D1_COLOR_F top, D2D1_COLOR_F bottom,
                  D2D1_COLOR_F edge) const noexcept;
    HFONT font(UiFont kind) noexcept;
    HFONT bodyFont(bool code, float zoom, float sizeOverride = 0.0f) noexcept;
    void clearFonts() noexcept;
    void selectFont(HFONT font) const noexcept;
    int tryPlainLine(std::wstring_view text, RECT bounds, bool centerVertically) const noexcept;
    void text(int x, int y, std::wstring_view value, D2D1_COLOR_F color, const RECT* clip = nullptr) const noexcept;
    static void setWindowAppearance(HWND window, bool dark, bool fullscreen) noexcept;
    static void trimWorkingSet() noexcept;

    // Composites everything drawn within bounds (including GDI text) as a group.
    // Bounds must enclose all drawing being faded; the scope must end before present/resize/reset.
    class ScopedAlpha {
    public:
        ScopedAlpha(D2DContext& gfx, D2D1_RECT_F bounds, float alpha) noexcept;
        ~ScopedAlpha();
        ScopedAlpha(const ScopedAlpha&) = delete;
        ScopedAlpha& operator=(const ScopedAlpha&) = delete;
    private:
        D2DContext& gfx_;
        RECT rect_{};
        size_t offset_ = 0;
        unsigned alpha_ = 255;
        bool captured_ = false;
    };

private:
    const DesignTokens& tokens_;
    RECT rasterBounds(D2D1_RECT_F bounds, bool& complexClip) const noexcept;
    template<bool FrostedEdge>
    void rasterRounded(D2D1_RECT_F rect, float radius, const D2D1_COLOR_F* fill,
                       const D2D1_COLOR_F* edge, float edgePixels) const noexcept;
    void capsuleShadow(D2D1_RECT_F rect, float radius, float opacity) const noexcept;
    HDC memoryDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ originalBitmap_ = nullptr;
    uint32_t* bits_ = nullptr;
    std::array<HFONT, 6> fonts_{};
    std::array<bool, 6> fontResolved_{};
    HFONT body_ = nullptr;
    float bodySize_ = 0;
    bool bodyCode_ = false;
    UINT width_ = 0, height_ = 0, dpi_ = 96;
    UINT bitmapRows_ = 0, bandTop_ = 0;
    std::vector<uint32_t> alphaPixels_;
    size_t alphaUsed_ = 0;
};

COLORREF rgb(D2D1_COLOR_F color) noexcept;
uint32_t bgra(D2D1_COLOR_F color) noexcept;
void drawLabel(D2DContext& gfx, UiFont font, std::wstring_view text,
               D2D1_RECT_F bounds, D2D1_COLOR_F color, bool centered = false);
// The first character is an icon glyph; optional trailing text uses the UI text font.
void drawIconLabel(D2DContext& gfx, std::wstring_view iconAndText, std::wstring_view fallback,
                   D2D1_RECT_F bounds, D2D1_COLOR_F color);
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
