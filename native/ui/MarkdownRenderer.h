#pragma once
#include "TopOverlay.h"

namespace fp::ui {
class MarkdownRenderer {
public:
    struct Position { float scroll, zoom, railScroll; bool outline; };
    Position position() const noexcept { return {scroll_, zoom_, outlineScroll_, outline_}; }
    void restore(Position prior) noexcept {
        scroll_ = prior.scroll; zoom_ = prior.zoom; outlineScroll_ = prior.railScroll; outline_ = prior.outline;
    }
    ~MarkdownRenderer() { fontsReset(); }
    void load(const PreviewDocument& doc, bool preserve = false);
    void load(MarkdownDocument model, bool partial, bool preserve = false);
    void reset() noexcept;
    void arrange(D2DContext& gfx, D2D1_RECT_F viewport);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc);
    void wheel(D2D1_POINT_2F point, float delta, bool horizontal);
    void scroll(float distance) noexcept;
    void scrollTo(bool end) noexcept;
    float page() const noexcept { return article_.bottom - article_.top; }
    void zoom(int direction) noexcept;
    float scale() const noexcept { return zoom_; }
    bool click(D2D1_POINT_2F point);
    void toggleOutline();
    bool hasOutline() const noexcept { return !model_.outline.empty(); }
    bool outline() const noexcept { return outline_; }
    std::wstring_view currentHeading() const noexcept;
private:
    struct BlockLayout {
        float top = 0, height = 0;
        std::vector<float> widths, rowTops;
        float tableWidth = 0, tableScrollX = 0, tableScrollY = 0, tableView = 0;
    };
    void fontsReset() noexcept;
    void reflow(D2DContext& gfx);
    void outlineRows();
    size_t blockAt(float y) const noexcept;
    float maximum() const noexcept;
    D2D1_RECT_F article_{}, rail_{};
    MarkdownDocument model_;
    std::vector<BlockLayout> layout_;
    std::vector<bool> folded_;
    std::vector<size_t> outlineRows_;
    std::vector<unsigned> outlineGuides_;
    std::optional<size_t> anchor_;
    float anchorInset_ = 0;
    std::array<HFONT, 9> fonts_{}; // body, code, table bold, H1–H6
    float width_ = 0, dpiScale_ = 0, scroll_ = 0, outlineScroll_ = 0, zoom_ = 1, total_ = 0;
    bool outline_ = false, partial_ = false;
};
} // namespace fp::ui
