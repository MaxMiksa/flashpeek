#pragma once
#include "ChromeLayout.h"
#include "TopOverlay.h"

namespace fp::ui {
class StatusRenderer {
public:
    explicit StatusRenderer(const DesignTokens& tokens) noexcept : tokens_(tokens) {}
    void arrange(D2DContext& gfx, Buttons& buttons, D2D1_RECT_F viewport, const PreviewDocument& doc);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc,
              std::wstring_view size) const;
private:
    const DesignTokens& tokens_;
    struct Key {
        LayoutBox box;
        float dpi, pad, gap, iconSize, titleSize, metaSize, bodySize;
        bool operator==(const Key&) const = default;
    };
    struct Layout { D2D1_RECT_F card{}, icon{}, title{}, detail{}, message{}, open{}, locate{}; };
    LayoutCache<Key, Layout> layout_;
    const Layout* current_ = nullptr;
};
}  // namespace fp::ui
