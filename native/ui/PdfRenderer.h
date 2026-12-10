#pragma once
#include "RichSupport.h"

namespace fp::ui {
class PdfRenderer {
public:
    void reset(bool keepFrame = false) noexcept;
    bool expire() noexcept { return cache_.expire(); }
    bool reuse(const WorkerRequest& request, PreviewDocument& doc) noexcept;
    bool accept(WorkerPayload& payload, PreviewDocument& doc, const WorkerRequest& request);
    uint32_t turn(int direction) const noexcept;
    void requested(uint32_t page) noexcept { requested_ = page; pending_ = true; failed_ = false; }
    void arrange(Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F viewport);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc);
    RasterView& view() noexcept { return raster_; }
    D2D1_RECT_F content() const noexcept { return content_; }
private:
    void sync(PreviewDocument& doc) noexcept;
    FrameCache cache_;
    uint32_t page_ = 0, pages_ = 0, requested_ = 0;
    bool pending_ = false, failed_ = false;
    RasterView raster_;
    D2D1_RECT_F content_{}, footer_{}, label_{};
};
} // namespace fp::ui
