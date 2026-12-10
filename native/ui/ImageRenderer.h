#pragma once
#include "PreviewLayout.h"
#include "../core/ThemeTokens.h"
#include <wincodec.h>
#include <span>
#include <memory>
#include <vector>

namespace fp::ui {
class ImageRenderer {
public:
    struct Position { float zoom, x, y; };
    ~ImageRenderer();
    ImageRenderer();
    ImageRenderer(const ImageRenderer&) = delete;
    ImageRenderer& operator=(const ImageRenderer&) = delete;
    HRESULT load(PreviewDocument& doc, UINT stagedWidth = 0, UINT stagedHeight = 0);
    HRESULT loadSvg(PreviewDocument& doc);
    HRESULT loadClipboard(PreviewDocument& doc, std::span<uint8_t> bmp);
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
    void draw(D2DContext& gfx, const ThemePalette& palette, D2D1_RECT_F viewport);
    void zoom(int direction) noexcept;
    bool canPan() const noexcept { return zoom_ > 1.0f; }
    void pan(float dx, float dy) noexcept { panX_ += dx; panY_ += dy; }
    float scale() const noexcept { return zoom_; }
    Position position() const noexcept { return {zoom_, panX_, panY_}; }
    void restore(Position prior) noexcept { zoom_ = prior.zoom; panX_ = prior.x; panY_ = prior.y; }
private:
    struct Animation;
    HRESULT beginAnimation(PreviewDocument& doc, std::unique_ptr<Animation> state, IWICBitmapFrameDecode* first);
    HRESULT loadFrame(PreviewDocument& doc, IWICImagingFactory* wic, IWICBitmapSource* source,
                      unsigned orientation, bool mayHaveAlpha);
    HRESULT paintAnimationFrame(IWICBitmapFrameDecode* frame, UINT index);
    SIZE bounded(UINT width, UINT height, bool rotated = false) const noexcept;
    void scanAlpha() noexcept;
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
    UINT width_ = 0, height_ = 0;
    RECT alphaBounds_{};
    float zoom_ = 1.0f, panX_ = 0.0f, panY_ = 0.0f;
    std::unique_ptr<Animation> animation_;
};
}  // namespace fp::ui
