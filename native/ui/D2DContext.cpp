#include "D2DContext.h"
#include "../core/DesignTokens.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cwchar>
#include <dwmapi.h>
#include <limits>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdi32.lib")

namespace fp::ui {
namespace {
float unit(float value) noexcept { return value > 0.0f ? std::min(value, 1.0f) : 0.0f; }
unsigned channel(float v) noexcept { return static_cast<unsigned>(unit(v) * 255.0f + 0.5f); }

HFONT tryFont(HDC dc, int pixels, int weight, const wchar_t* family) noexcept {
    const HFONT font = CreateFontW(-std::max(1, pixels), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, family);
    if (!font) return nullptr;
    const HGDIOBJ previous = SelectObject(dc, font);
    wchar_t actual[LF_FACESIZE]{};
    const bool mapped = previous && previous != HGDI_ERROR &&
        GetTextFaceW(dc, LF_FACESIZE, actual) && _wcsicmp(actual, family) == 0;
    if (previous && previous != HGDI_ERROR) SelectObject(dc, previous);
    if (mapped) return font;
    DeleteObject(font);
    return nullptr;
}

uint32_t mixRgb(uint32_t before, uint32_t after, unsigned alpha) noexcept {
    const unsigned inverse = 255u - alpha;
    const auto blend = [&](unsigned shift) {
        return (((before >> shift) & 255u) * inverse + ((after >> shift) & 255u) * alpha + 127u) / 255u;
    };
    return (blend(16) << 16) | (blend(8) << 8) | blend(0);
}

struct Scanline {
    struct Span { float left, right, weight; };
    std::array<Span, 4> spans{};
    static constexpr float infinite = std::numeric_limits<float>::infinity();
    float minLeft = infinite, maxRight = -infinite;
    float maxLeft = -infinite, minRight = infinite, weight = 0.0f;

    float coverage(float x) const noexcept {
        if (x + 1.0f <= minLeft || x >= maxRight) return 0.0f;
        if (x >= maxLeft && x + 1.0f <= minRight) return weight;
        float area = 0.0f;
        for (const auto& span : spans)
            area += std::max(0.0f, std::min(x + 1.0f, span.right) - std::max(x, span.left)) * span.weight;
        return area;
    }
};

// Integrate horizontal pixel overlap at four subpixel rows. Straight edges use
// exact overlap; only arc intersections use sampled coverage.
Scanline scan(D2D1_RECT_F rect, float radius, float y) noexcept {
    Scanline row;
    if (rect.right <= rect.left || y >= rect.bottom || y + 1.0f <= rect.top) return row;
    const auto add = [&row](Scanline::Span& span, float left, float right, float weight) {
        span = {left, right, weight};
        row.minLeft = std::min(row.minLeft, left);
        row.maxLeft = std::max(row.maxLeft, left);
        row.minRight = std::min(row.minRight, right);
        row.maxRight = std::max(row.maxRight, right);
        row.weight += weight;
    };
    if (radius == 0.0f || (y >= rect.top + radius && y + 1.0f <= rect.bottom - radius)) {
        add(row.spans.front(), rect.left, rect.right, std::min(y + 1.0f, rect.bottom) - std::max(y, rect.top));
        return row;
    }
    constexpr float step = 1.0f / 4.0f;
    for (auto& span : row.spans) {
        const float first = std::max(y, rect.top);
        const float last = std::min(y + step, rect.bottom);
        y += step;
        if (first >= last) continue;
        const float center = (first + last) * 0.5f;
        const float dy = std::max({rect.top + radius - center, center - (rect.bottom - radius), 0.0f});
        const float inset = radius - std::sqrt(std::max(0.0f, radius * radius - dy * dy));
        add(span, rect.left + inset, rect.right - inset, last - first);
    }
    return row;
}

void drawSelectedLabel(D2DContext& gfx, std::wstring_view value, D2D1_RECT_F bounds,
                       D2D1_COLOR_F color, bool centered) noexcept {
    if (value.empty() || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
    auto rect = gfx.pixels(bounds);
    SetTextColor(gfx.dc(), rgb(color));
    if (!centered && gfx.tryPlainLine(value, rect, true)) return;
    const UINT align = centered ? DT_CENTER : DT_LEFT;
    DrawTextW(gfx.dc(), value.data(), static_cast<int>(value.size()), &rect,
              align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}
}  // namespace

COLORREF rgb(D2D1_COLOR_F c) noexcept { return RGB(channel(c.r), channel(c.g), channel(c.b)); }
uint32_t bgra(D2D1_COLOR_F c) noexcept {
    return (channel(c.r) << 16) | (channel(c.g) << 8) | channel(c.b);
}

HRESULT D2DContext::create(HWND window, bool minimal) {
    reset();
    RECT client{0, 0, 1, 1};
    if (!minimal && !GetClientRect(window, &client)) return E_HANDLE;
    memoryDC_ = CreateCompatibleDC(nullptr);
    if (!memoryDC_) return E_OUTOFMEMORY;
    SetBkMode(memoryDC_, TRANSPARENT);
    SetTextAlign(memoryDC_, TA_LEFT | TA_TOP | TA_NOUPDATECP);
    const HRESULT hr = resize(static_cast<UINT>(std::max(1L, client.right)),
                              static_cast<UINT>(std::max(1L, client.bottom)), GetDpiForWindow(window));
    if (FAILED(hr)) reset();
    return hr;
}

HRESULT D2DContext::resize(UINT width, UINT height, UINT dpi, PaintSurface surface) {
    if (!width || !height) return S_FALSE;
    if (!memoryDC_) return E_UNEXPECTED;
    if (width > INT_MAX / 4 || height > INT_MAX) return E_INVALIDARG;
    dpi = dpi ? dpi : 96u;
    // More expensive views get taller bands to amortize per-band drawing.
    // Use the upper budget on wider clients, without exceeding it for a row floor.
    const bool banded = surface != PaintSurface::Contiguous;
    const bool wide = width >= 1024;
    const UINT budgetKi = surface == PaintSurface::PlainText ? (wide ? 96u : 64u) :
        surface == PaintSurface::FormattedText ? (wide ? 128u : 96u) : (wide ? 192u : 128u);
    const UINT rows = surface == PaintSurface::Split ? (height + 1)/2 : banded ? std::min(height, std::max(1u, budgetKi * 1024u / width)) : height;
    if (!setBand(0)) return E_FAIL;
    if (width != width_ || rows != bitmapRows_ || !dib_) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = static_cast<LONG>(width);
        info.bmiHeader.biHeight = -static_cast<LONG>(rows);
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
        bitmapRows_ = rows;
    }
    height_ = height;
    if (banded && !alphaPixels_.empty()) std::vector<uint32_t>().swap(alphaPixels_);
    if (dpi_ != dpi) clearFonts();
    dpi_ = dpi;
    return S_OK;
}

bool D2DContext::setBand(UINT top) noexcept {
    if (top == bandTop_) return true;
    if (top >= height_ || !SetViewportOrgEx(memoryDC_, 0, -static_cast<int>(top), nullptr)) return false;
    bandTop_ = top;
    return true;
}

bool D2DContext::present(HDC paintDC, RECT update) const noexcept {
    if (!ready() || !paintDC) return false;
    const RECT bounds = bandBounds();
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
    fontResolved_.fill(false);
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
    memoryDC_ = nullptr;
    dib_ = nullptr;
    bits_ = nullptr;
    originalBitmap_ = nullptr;
    width_ = height_ = bitmapRows_ = bandTop_ = 0;
    dpi_ = 96;
    std::vector<uint32_t>().swap(alphaPixels_);
    alphaUsed_ = 0;
}

int D2DContext::px(float dip) const noexcept { return static_cast<int>(std::lround(dip / pixelDip())); }
RECT D2DContext::pixels(D2D1_RECT_F r) const noexcept { return {px(r.left), px(r.top), px(r.right), px(r.bottom)}; }

RECT D2DContext::rasterBounds(D2D1_RECT_F r, bool& complexClip) const noexcept {
    complexClip = false;
    if (!ready() || !(r.left < r.right && r.top < r.bottom)) return {};
    RECT clip{};
    const int kind = GetClipBox(memoryDC_, &clip);
    if (kind == NULLREGION || kind == ERROR) return {};
    const RECT client = bandBounds();
    if (!IntersectRect(&clip, &clip, &client)) return {};
    const float scale = pixelDip();
    const auto fit = [](float value, LONG low, LONG high) {
        return static_cast<LONG>(std::clamp(value, static_cast<float>(low), static_cast<float>(high)));
    };
    complexClip = kind == COMPLEXREGION;
    return {fit(std::floor(r.left / scale), clip.left, clip.right),
            fit(std::floor(r.top / scale), clip.top, clip.bottom),
            fit(std::ceil(r.right / scale), clip.left, clip.right),
            fit(std::ceil(r.bottom / scale), clip.top, clip.bottom)};
}

D2DContext::ScopedAlpha::ScopedAlpha(D2DContext& gfx, D2D1_RECT_F bounds, float alpha) noexcept
    : gfx_(gfx), alpha_(channel(alpha)) {
    if (alpha_ == 255u) return;
    bool complexClip = false;
    rect_ = gfx_.rasterBounds(bounds, complexClip);
    if (IsRectEmpty(&rect_)) return;
    const auto stride = static_cast<size_t>(rect_.right - rect_.left);
    const auto count = stride * static_cast<size_t>(rect_.bottom - rect_.top);
    offset_ = gfx_.alphaUsed_;
    if (count > gfx_.alphaPixels_.max_size() - offset_) return;
    try {
        if (offset_ + count > gfx_.alphaPixels_.size()) gfx_.alphaPixels_.resize(offset_ + count);
    } catch (...) {
        return;  // Keep the overlay usable if a fade cannot allocate scratch space.
    }
    auto* saved = gfx_.alphaPixels_.data() + offset_;
    const auto* src = gfx_.writablePixels() + static_cast<size_t>(rect_.top - gfx_.bandTop_) * gfx_.width_;
    for (LONG y = rect_.top; y < rect_.bottom; ++y, src += gfx_.width_, saved += stride)
        std::copy_n(src + rect_.left, stride, saved);
    gfx_.alphaUsed_ += count;
    captured_ = true;
}

D2DContext::ScopedAlpha::~ScopedAlpha() {
    if (!captured_) return;
    const auto stride = static_cast<size_t>(rect_.right - rect_.left);
    const auto* saved = gfx_.alphaPixels_.data() + offset_;
    auto* row = gfx_.writablePixels() + static_cast<size_t>(rect_.top - gfx_.bandTop_) * gfx_.width_;
    for (LONG y = rect_.top; y < rect_.bottom; ++y, row += gfx_.width_, saved += stride) {
        auto* dst = row + rect_.left;
        if (!alpha_) std::copy_n(saved, stride, dst);
        else for (size_t x = 0; x < stride; ++x)
            if (dst[x] != saved[x]) dst[x] = mixRgb(saved[x], dst[x], alpha_);
    }
    gfx_.alphaUsed_ = offset_;
}

void D2DContext::clear(D2D1_COLOR_F color) const noexcept {
    auto* bits = writablePixels();
    std::fill_n(bits, static_cast<size_t>(width_) * (bandBottom() - bandTop_), bgra(color));
}

void D2DContext::fill(D2D1_RECT_F rect, D2D1_COLOR_F color) const noexcept {
    const auto r = pixels(rect);
    SetDCBrushColor(memoryDC_, rgb(color));
    FillRect(memoryDC_, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

template<bool FrostedEdge>
void D2DContext::rasterRounded(D2D1_RECT_F rect, float radius, const D2D1_COLOR_F* fillColor,
                               const D2D1_COLOR_F* edge, float edgePixels) const noexcept {
    const unsigned fillAlpha = fillColor ? channel(fillColor->a) : 0u;
    const unsigned edgeAlpha = edge && edgePixels > 0.0f ? channel(edge->a) : 0u;
    if (!fillAlpha && !edgeAlpha) return;
    bool complexClip = false;
    const auto r = rasterBounds(rect, complexClip);
    if (IsRectEmpty(&r)) return;
    const float d = pixelDip();
    const D2D1_RECT_F shape{rect.left / d, rect.top / d, rect.right / d, rect.bottom / d};
    radius = std::min(std::max(0.0f, radius / d), std::min(shape.right - shape.left, shape.bottom - shape.top) * 0.5f);
    const D2D1_RECT_F inset{shape.left + edgePixels, shape.top + edgePixels,
                           shape.right - edgePixels, shape.bottom - edgePixels};
    const uint32_t fill = fillAlpha ? bgra(*fillColor) : 0;
    const uint32_t border = edgeAlpha ? bgra(*edge) : 0;
    const auto blend = [=](uint32_t p, unsigned body, unsigned rim) {
        if (!rim) return body == 255u ? fill : mixRgb(p, fill, body);
        if (!body) return rim == 255u ? border : mixRgb(p, border, rim);
        const unsigned rest = 255u - body - rim;
        const auto component = [&](unsigned shift) {
            return (((p >> shift) & 255u) * rest + ((fill >> shift) & 255u) * body +
                    ((border >> shift) & 255u) * rim + 127u) / 255u;
        };
        return (component(16) << 16) | (component(8) << 8) | component(0);
    };
    auto* dst = writablePixels() + static_cast<size_t>(r.top - bandTop_) * width_;
    for (LONG y = r.top; y < r.bottom; ++y, dst += width_) {
        const auto outer = scan(shape, radius, static_cast<float>(y));
        const auto inner = edgeAlpha ? scan(inset, std::max(0.0f, radius - edgePixels), static_cast<float>(y))
                                     : Scanline{};
        auto rimAlpha = static_cast<float>(edgeAlpha);
        if constexpr (FrostedEdge) {
            const float t = (static_cast<float>(y) + .5f - shape.top) / (shape.bottom - shape.top);
            rimAlpha *= std::clamp(1.0f - t * 1.35f, .18f, 1.0f);
        }
        // Opaque card interiors are contiguous spans, not per-pixel blends.
        const auto& interior = edgeAlpha ? inner : outer;
        LONG firstSolid = r.right, lastSolid = r.right;
        if (!complexClip && fillAlpha == 255u && interior.weight == 1.0f) {
            firstSolid = std::clamp(static_cast<LONG>(std::ceil(interior.maxLeft)), r.left, r.right);
            lastSolid = std::clamp(static_cast<LONG>(std::floor(interior.minRight)), firstSolid, r.right);
        }
        const auto raster = [&](LONG first, LONG last) {
            for (LONG x = first; x < last; ++x) {
                const float outerArea = outer.coverage(static_cast<float>(x));
                if (outerArea == 0.0f || (complexClip && !PtVisible(memoryDC_, x, y))) continue;
                const float innerArea = edgeAlpha ? std::min(outerArea, inner.coverage(static_cast<float>(x))) : outerArea;
                const float rimWeight = (outerArea - innerArea) * rimAlpha;
                // On glass, the highlight sits on the tinted surface rather than exposing
                // the background through the rim (particularly noticeable on white PDF pages).
                const float bodyArea = FrostedEdge ? outerArea - rimWeight / 255.0f : innerArea;
                const auto body = static_cast<unsigned>(bodyArea * static_cast<float>(fillAlpha) + 0.5f);
                const auto rim = std::min(255u - body, static_cast<unsigned>(rimWeight + 0.5f));
                if (body || rim) dst[x] = blend(dst[x], body, rim);
            }
        };
        raster(r.left, firstSolid);
        std::fill(dst + firstSolid, dst + lastSolid, fill);
        raster(lastSolid, r.right);
    }
}

void D2DContext::rounded(D2D1_RECT_F rect, float radius, const D2D1_COLOR_F* fill,
                         const D2D1_COLOR_F* edge, unsigned edgePixels) const noexcept {
    rasterRounded<false>(rect, radius, fill, edge, static_cast<float>(edgePixels));
}

void D2DContext::floatingPill(D2D1_RECT_F rect, float radius, const D2D1_COLOR_F& fill,
                              const D2D1_COLOR_F& edge, float shadow) const noexcept {
    if (rect.left >= rect.right || rect.top >= rect.bottom) return;
    shadow = unit(shadow);
    // Three low-alpha falloff bands give the glass surface lift without a blur buffer.
    if (shadow > 0.0f) {
        const auto& e = tokens_.elevation;
        const float spreads[]{e.shadowOuterSpread, e.shadowMidSpread, e.shadowInnerSpread};
        const float weights[]{e.shadowOuterWeight, e.shadowMidWeight, e.shadowInnerWeight};
        for (size_t i = 0; i < std::size(spreads); ++i) {
            const float spread = spreads[i];
            const D2D1_COLOR_F shade{0.0f, 0.0f, 0.0f, weights[i] * shadow};
            rounded({rect.left - spread, rect.top + e.shadowOffsetY - spread,
                     rect.right + spread, rect.bottom + e.shadowOffsetY + spread},
                    radius + spread, &shade);
        }
    }
    rounded(rect, radius, &fill, &edge);
}

void D2DContext::capsuleShadow(D2D1_RECT_F rect, float radius, float opacity) const noexcept {
    const auto& e = tokens_.elevation;
    const float spread = e.shadowOuterSpread * 2.2f;
    opacity = unit(opacity);
    if (opacity == 0.0f || !(spread > 0.0f)) return;
    const float offsetY = e.shadowOffsetY;
    bool complexClip = false;
    const auto clip = rasterBounds({rect.left - spread, rect.top + offsetY - spread,
                                    rect.right + spread, rect.bottom + offsetY + spread}, complexClip);
    if (IsRectEmpty(&clip)) return;
    const float d = pixelDip();
    const float low = (rect.left + radius) / d, high = (rect.right - radius) / d;
    const float centerY = ((rect.top + rect.bottom) * .5f + offsetY) / d;
    const float inner = std::max(0.0f, radius - spread * .75f) / d;
    const float outer = (radius + spread) / d;
    const float inner2 = inner * inner, outer2 = outer * outer;
    const float invFalloff = 1.0f / (outer2 - inner2);
    const float peak = opacity * 255.0f;
    const auto alpha = [&](float distance2) noexcept {
        if (distance2 >= outer2) return 0u;
        const float t = std::min(1.0f, (outer2 - distance2) * invFalloff);
        return static_cast<unsigned>(peak * t * t * (3.0f - 2.0f * t) + .5f);
    };
    // A single smooth falloff, composited as black so a shadow can never lighten
    // the underlying page. No layer buffers or blur kernel allocations.
    auto* dst = writablePixels() + static_cast<size_t>(clip.top - bandTop_) * width_;
    for (LONG y = clip.top; y < clip.bottom; ++y, dst += width_) {
        const float dy = static_cast<float>(y) + .5f - centerY;
        const float rowDistance2 = dy * dy;
        const auto centerAlpha = alpha(rowDistance2);
        if (!centerAlpha) continue;
        for (LONG x = clip.left; x < clip.right; ++x) {
            const auto centerX = static_cast<float>(x) + .5f;
            const float dx = std::max(low - centerX, centerX - high);
            const auto amount = dx <= 0.0f ? centerAlpha : alpha(rowDistance2 + dx * dx);
            if (amount && (!complexClip || PtVisible(memoryDC_, x, y))) dst[x] = mixRgb(dst[x], 0, amount);
        }
    }
}

void D2DContext::frostedCapsule(D2D1_RECT_F rect, const D2D1_COLOR_F& fill,
                                const D2D1_COLOR_F& edge, float shadow) const noexcept {
    if (rect.left >= rect.right || rect.top >= rect.bottom) return;
    const float radius = std::min(rect.right - rect.left, rect.bottom - rect.top) * .5f;
    capsuleShadow(rect, radius, shadow);
    rasterRounded<true>(rect, radius, &fill, &edge, 1.0f);
}

void D2DContext::pillDivider(D2D1_RECT_F pill, float center, D2D1_COLOR_F ink) const noexcept {
    if (center <= pill.left || center >= pill.right || pill.bottom <= pill.top) return;
    const float dip = pixelDip();
    const float inset = std::round((pill.bottom - pill.top) * .27f / dip) * dip;
    const float x = static_cast<float>(px(center)) * dip;
    const float top = static_cast<float>(px(pill.top + inset)) * dip;
    const float bottom = static_cast<float>(px(pill.bottom - inset)) * dip;
    ink.a *= tokens_.elevation.glassDividerAlpha;
    rounded({x, top, x + dip, bottom}, 0.0f, &ink);
}

void D2DContext::thinScrollbar(D2D1_RECT_F track, D2D1_RECT_F thumb, const ThemePalette& p, bool hot) const noexcept {
    if (track.left >= track.right || track.top >= track.bottom ||
        thumb.left >= thumb.right || thumb.top >= thumb.bottom) return;
    const bool vertical = track.bottom - track.top >= track.right - track.left;
    const auto& m = tokens_.metrics;
    const auto& e = tokens_.elevation;
    const float thickness = std::min(hot ? m.scrollbarHotWidth : m.scrollbarWidth,
                                     vertical ? track.right - track.left : track.bottom - track.top);
    const float capRadius = std::min(thickness * .5f,
                                     m.scrollbarThumbRadius + (hot ? (m.scrollbarHotWidth - m.scrollbarWidth) * .5f : 0.0f));
    if (vertical) {
        const float center = (track.right + track.left) * 0.5f;
        thumb = {center - thickness * 0.5f, std::max(track.top, thumb.top),
                 center + thickness * 0.5f, std::min(track.bottom, thumb.bottom)};
        track.left = thumb.left;
        track.right = thumb.right;
    } else {
        const float center = (track.top + track.bottom) * 0.5f;
        thumb = {std::max(track.left, thumb.left), center - thickness * 0.5f,
                 std::min(track.right, thumb.right), center + thickness * 0.5f};
        track.top = thumb.top;
        track.bottom = thumb.bottom;
    }
    if (hot) {
        auto well = p.mutedForeground;
        well.a *= e.scrollbarTrackAlpha;
        rounded(track, capRadius, &well);
    }
    auto grip = p.mutedForeground;
    grip.a *= hot ? e.scrollbarHotThumbAlpha : e.scrollbarThumbAlpha;
    rounded(thumb, capRadius, &grip);
}

void D2DContext::gradient(float width, float height, D2D1_COLOR_F top, D2D1_COLOR_F bottom,
                          D2D1_COLOR_F edge) const noexcept {
    if (!ready()) return;
    const auto columns = std::min(width_, static_cast<UINT>(std::max(0, px(width))));
    const auto rows = std::min(height_, static_cast<UINT>(std::max(0, px(height))));
    auto* dst = writablePixels();
    for (UINT y = bandTop_; y < std::min(rows, bandBottom()); ++y, dst += width_) {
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
    const auto index = static_cast<size_t>(kind);
    auto& slot = fonts_[index];
    if (!fontResolved_[index]) {
        fontResolved_[index] = true;
        const auto& t = tokens_.typography;
        const float sizes[]{t.uiTitleSize, t.uiMetaSize, t.uiNormalSize, t.uiHeadingSize,
                                t.uiIconSize, t.uiIconSize};
        const int pixels = px(sizes[index]);
        if (kind == UiFont::Icon) slot = tryFont(memoryDC_, pixels, FW_NORMAL, L"Segoe Fluent Icons");
        else if (kind == UiFont::LegacyIcon) slot = tryFont(memoryDC_, pixels, FW_NORMAL, L"Segoe MDL2 Assets");
        else {
            const int weight = kind == UiFont::Heading ? FW_BOLD : kind == UiFont::Title ? FW_SEMIBOLD : FW_NORMAL;
            slot = tryFont(memoryDC_, pixels, weight, L"Noto Sans SC");
            if (!slot) slot = tryFont(memoryDC_, pixels, weight, L"Segoe UI");
        }
    }
    if (!slot && kind == UiFont::Icon) return font(UiFont::LegacyIcon);
    return slot;
}

HFONT D2DContext::bodyFont(bool code, float zoom, float sizeOverride) noexcept {
    const float size = (sizeOverride > 0.0f ? sizeOverride : tokens_.typography.textSize) * zoom;
    if (!body_ || bodyCode_ != code || bodySize_ != size) {
        if (body_) {
            SelectObject(memoryDC_, GetStockObject(DEFAULT_GUI_FONT));
            DeleteObject(body_);
        }
        const int pixels = px(size);
        if (code) {
            body_ = tryFont(memoryDC_, pixels, FW_NORMAL, L"Cascadia Mono");
            if (!body_) body_ = tryFont(memoryDC_, pixels, FW_NORMAL, L"Consolas");
            if (!body_) body_ = tryFont(memoryDC_, pixels, FW_NORMAL, L"Lucida Console");
        } else {
            body_ = tryFont(memoryDC_, pixels, FW_NORMAL, L"Noto Sans SC");
            if (!body_) body_ = tryFont(memoryDC_, pixels, FW_NORMAL, L"Segoe UI");
        }
        bodySize_ = size;
        bodyCode_ = code;
    }
    return body_ ? body_ : static_cast<HFONT>(GetStockObject(code ? SYSTEM_FIXED_FONT : DEFAULT_GUI_FONT));
}

void D2DContext::selectFont(HFONT f) const noexcept {
    SelectObject(memoryDC_, f ? f : GetStockObject(DEFAULT_GUI_FONT));
}

// Avoid the extra DrawText layout pass on short CJK lines with ample
// room. Latin-only text can use different kerning and numeral glyphs in
// DrawText, so leave it (and wrapping, ellipsis and complex scripts) there.
int D2DContext::tryPlainLine(std::wstring_view text, RECT bounds, bool centerVertically) const noexcept {
    if (text.size() > 256) return 0;
    bool hasHan = false;
    for (const wchar_t ch : text) {
        if (ch >= 0x4e00 && ch <= 0x9fff) hasHan = true;
        else if ((ch < L' ' || ch > L'~') && ch != 0x00b7) return 0;
    }
    if (!hasHan) return 0;
    SIZE size{};
    if (!GetTextExtentPoint32W(memoryDC_, text.data(), static_cast<int>(text.size()), &size) ||
        size.cx + size.cy > bounds.right - bounds.left || size.cy > bounds.bottom - bounds.top) return 0;
    const int y = bounds.top + (centerVertically ? (bounds.bottom - bounds.top - size.cy) / 2 : 0);
    return ExtTextOutW(memoryDC_, bounds.left, y, ETO_CLIPPED, &bounds, text.data(),
                       static_cast<UINT>(text.size()), nullptr) ? size.cy : 0;
}

void D2DContext::text(int x, int y, std::wstring_view value, D2D1_COLOR_F color, const RECT* clip) const noexcept {
    if (value.empty()) return;
    SetTextColor(memoryDC_, rgb(color));
    ExtTextOutW(memoryDC_, x, y, clip ? ETO_CLIPPED : 0, clip, value.data(), static_cast<UINT>(value.size()), nullptr);
}

void D2DContext::setWindowAppearance(HWND window, bool dark, bool fullscreen) noexcept {
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, contrast.cbSize, &contrast, 0) &&
                              (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
    const BOOL useDark = dark && !highContrast;
    if (FAILED(DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark))))
        DwmSetWindowAttribute(window, 19, &useDark, sizeof(useDark));
    const DWM_WINDOW_CORNER_PREFERENCE corners = fullscreen ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    const COLORREF border = highContrast && !fullscreen ? DWMWA_COLOR_DEFAULT :
        (fullscreen ? DWMWA_COLOR_NONE : (dark ? RGB(39, 39, 42) : RGB(228, 228, 231)));
    DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &border, sizeof(border));
    // Keep DWM corner clipping and native shadow without drawing a top glass hairline over the solid header.
    const DWM_SYSTEMBACKDROP_TYPE backdrop = DWMSBT_NONE;
    DwmSetWindowAttribute(window, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
    const MARGINS margins{0, 0, 0, fullscreen ? 0 : 1};
    DwmExtendFrameIntoClientArea(window, &margins);
}

void D2DContext::trimWorkingSet() noexcept {
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}

void drawLabel(D2DContext& gfx, UiFont kind, std::wstring_view value, D2D1_RECT_F bounds,
               D2D1_COLOR_F color, bool centered) {
    if (value.empty() || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
    gfx.selectFont(gfx.font(kind));
    drawSelectedLabel(gfx, value, bounds, color, centered);
}

void drawIconLabel(D2DContext& gfx, std::wstring_view iconAndText, std::wstring_view fallback,
                   D2D1_RECT_F bounds, D2D1_COLOR_F color) {
    if (iconAndText.empty()) return drawLabel(gfx, UiFont::Normal, fallback, bounds, color, true);
    const auto glyph = iconAndText.substr(0, 1);
    const auto caption = iconAndText.substr(1);
    const auto tryGlyph = [&](HFONT font) {
        if (!font) return false;
        gfx.selectFont(font);
        WORD index = 0xFFFFu;
        if (GetGlyphIndicesW(gfx.dc(), glyph.data(), 1, &index, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR &&
            index != 0xFFFFu) {
            if (!caption.empty()) {
                SIZE iconSize{}, captionSize{};
                const bool measuredIcon = GetTextExtentPoint32W(gfx.dc(), glyph.data(), 1, &iconSize) != FALSE;
                const auto normal = gfx.font(UiFont::Normal);
                gfx.selectFont(normal);
                const int gap = gfx.px(gfx.tokens().spacing.xs);
                const auto area = gfx.pixels(bounds);
                if (measuredIcon && GetTextExtentPoint32W(gfx.dc(), caption.data(),
                        static_cast<int>(caption.size()), &captionSize)) {
                    const auto total = iconSize.cx + gap + captionSize.cx;
                    if (total <= area.right - area.left) {
                        const auto left = area.left + (area.right - area.left - total) / 2;
                        const float dip = gfx.pixelDip();
                        const float iconLeft = static_cast<float>(left) * dip;
                        const float iconRight = static_cast<float>(left + iconSize.cx) * dip;
                        gfx.selectFont(font);
                        drawSelectedLabel(gfx, glyph, {iconLeft, bounds.top, iconRight, bounds.bottom}, color, true);
                        gfx.selectFont(normal);
                        drawSelectedLabel(gfx, caption, {static_cast<float>(left + iconSize.cx + gap) * dip,
                            bounds.top, static_cast<float>(left + total) * dip, bounds.bottom}, color, false);
                        return true;
                    }
                }
                gfx.selectFont(font); // Keep the icon if a narrow cell cannot fit both.
            }
            drawSelectedLabel(gfx, glyph, bounds, color, true);
            return true;
        }
        return false;
    };
    const HFONT preferred = gfx.font(UiFont::Icon);
    if (tryGlyph(preferred)) return;
    const HFONT legacy = gfx.font(UiFont::LegacyIcon);
    if (legacy != preferred && tryGlyph(legacy)) return;
    drawLabel(gfx, UiFont::Normal, fallback, bounds, color, true);
}

bool contains(D2D1_RECT_F rect, D2D1_POINT_2F point) noexcept {
    return point.x >= rect.left && point.x < rect.right && point.y >= rect.top && point.y < rect.bottom;
}
}  // namespace fp::ui
