#pragma once
#include "TopOverlay.h"

namespace fp::ui {
class StatusRenderer {
public:
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc,
              D2D1_RECT_F viewport) const;
};
}  // namespace fp::ui
