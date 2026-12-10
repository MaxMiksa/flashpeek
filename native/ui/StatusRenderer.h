#pragma once
#include "TopOverlay.h"

namespace fp::ui {
class StatusRenderer {
public:
    void arrange(Buttons& buttons, D2D1_RECT_F viewport, const PreviewDocument& doc);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc,
              std::wstring_view size) const;
private:
    D2D1_RECT_F card_{};
};
}  // namespace fp::ui
