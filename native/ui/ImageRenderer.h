#pragma once
#include "ChromeLayout.h"
#include "PreviewLayout.h"
#include "../core/ThemeTokens.h"
#include <wincodec.h>
#include <span>
#include <memory>
#include <vector>

namespace fp::ui {
class Buttons;

class ImageRenderer {
public:
    explicit ImageRenderer(const DesignTokens& tokens) noexcept;
    struct Position { float zoom, x, y; unsigned rotation = 0; bool actualSize = false; };
    ~ImageRenderer();
    ImageRenderer(const ImageRenderer&) = delete;
    ImageRenderer& operator=(const ImageRenderer&) = delete;
    HRESULT load(PreviewDocument& doc, UINT stagedWidth = 0, UINT stagedHeight = 0, CancelToken cancel = nullptr,
                 bool allowOverview = false);
    bool overview() const noexcept { return overview_; }
    HRESULT loadSvg(PreviewDocument& doc, CancelToken cancel = nullptr);
    bool needsDetail() const noexcept {
        return cacheable() && (zoom_ > 1.0f || actualSize_) &&
               width_ < intrinsicWidth_ && height_ < intrinsicHeight_ &&
               size_t{width_} * height_ < pixelLimit * 9 / 10;
    }
    void adoptStill(ImageRenderer& source) noexcept;
    size_t surfaceBytes() const noexcept { return size_t{width_} * height_ * 4; }
    bool canReuse(const PreviewDocument& doc, SIZE target) const noexcept;
    HRESULT loadClipboard(PreviewDocument& doc, IStream* bmp, CancelToken cancel);
    UINT animationDelay() const noexcept;
    bool cacheable() const noexcept { return pixels_ && identity_.valid && !animation_; }
    bool advance();
    void stopAnimation() noexcept;
    void setTarget(SIZE bounds) noexcept {
        target_.width = static_cast<UINT>(bounds.cx);
        target_.height = static_cast<UINT>(bounds.cy);
    }
    bool reuse(PreviewDocument& doc) noexcept;
    void idle() noexcept;
    bool expire() noexcept;
    void reset() noexcept;
    void releasePixels() noexcept;
    void arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F viewport,
                 bool svgSource = false);
    void draw(D2DContext& gfx, const ThemePalette& palette, D2D1_RECT_F viewport);
    void zoom(int direction) noexcept;
    void toggleFit() noexcept;
    void rotate(int direction) noexcept;
    bool copy(HWND owner) const noexcept;
    void toggleInfo() noexcept { showInfo_ = !showInfo_; }
    bool canPan() const noexcept { return actualSize_ ? actualZoom_ > 1.0f : zoom_ > 1.0f; }
    void pan(float dx, float dy) noexcept { panX_ += dx; panY_ += dy; }
    float scale() const noexcept { return actualSize_ ? 1.0f : zoom_ / actualZoom_; }
    Position position() const noexcept { return {zoom_, panX_, panY_, rotation_, actualSize_}; }
    void restore(Position prior) noexcept {
        zoom_ = prior.zoom; panX_ = prior.x; panY_ = prior.y;
        rotation_ = prior.rotation & 3u; actualSize_ = prior.actualSize;
    }
private:
    bool overview_ = false;
    bool loadOverview(const PreviewDocument& doc);
    HRESULT loadPsd(HANDLE file, PreviewDocument& doc, CancelToken cancel);
    const DesignTokens& tokens_;
    LayoutCache<PillKey, PillLayout> pillLayout_;
    std::array<float, 2> dividers_{};
    struct Animation;
    HRESULT beginAnimation(PreviewDocument& doc, std::unique_ptr<Animation> state, IWICBitmapFrameDecode* first);
    HRESULT loadFrame(PreviewDocument& doc, IWICImagingFactory* wic, IWICBitmapSource* source,
                      unsigned orientation, bool mayHaveAlpha, CancelToken cancel = nullptr);
    HRESULT paintAnimationFrame(IWICBitmapFrameDecode* frame, UINT index);
    SIZE bounded(UINT width, UINT height, bool rotated = false) const noexcept;
    void scanAlpha() noexcept;
    uint32_t pixel(UINT x, UINT y) const noexcept;
    void resetView() noexcept;
    float nativePixelDip(float pixelDip) const noexcept;
    void loadExif(const PreviewDocument& doc);
    void drawImage(D2DContext& gfx, const ThemePalette& palette, D2D1_RECT_F viewport);
    void drawRotated(D2DContext& gfx, const ThemePalette& palette, RECT dest, RECT view) const noexcept;
    struct Target {
        UINT width = 2048, height = 2048;
        bool operator==(const Target&) const = default;
    };
    static constexpr UINT pixelLimit = 3000000;
    Target target_{}, decodedTarget_{};
    FileIdentity identity_{};
    UINT intrinsicWidth_ = 0, intrinsicHeight_ = 0;
    ULONGLONG idleUntil_ = 0;
    uint32_t* pixels_ = nullptr;
    UINT bgrStride_ = 0; // Zero for the 32-bit animation and SVG canvases.
    UINT width_ = 0, height_ = 0;
    RECT alphaBounds_{};
    float zoom_ = 1.0f, panX_ = 0.0f, panY_ = 0.0f;
    float actualZoom_ = 1.0f;
    unsigned rotation_ = 0;
    bool actualSize_ = false, showInfo_ = false, exifRead_ = false;
    D2D1_RECT_F pill_{};
    std::wstring exifCamera_, exifDate_, dimensionLabel_, fileSizeLabel_, zoomLabel_;
    std::unique_ptr<Animation> animation_;
};
}  // namespace fp::ui
