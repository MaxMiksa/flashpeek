#include "ChromeLayout.h"
#include "../core/YogaLayout.h"
#include <algorithm>

namespace fp::ui {
namespace {
D2D1_RECT_F offset(D2D1_RECT_F r, float x, float y) noexcept {
    return {r.left + x, r.top + y, r.right + x, r.bottom + y};
}
} // namespace

RailLayout splitRail(D2D1_RECT_F viewport, float railWidth, float dpi) {
    if (!(railWidth > 0) || boxWidth(viewport) <= 0 || boxHeight(viewport) <= 0) return {{}, viewport};
    FlexTree tree(dpi);
    const auto root = tree.root().row();
    const auto rail = root.child().width(std::min(railWidth, std::max(0.0f, boxWidth(viewport) - 96.0f))).flexShrink(1);
    const auto main = root.child().flexGrow(1).minWidth(0);
    tree.compute(boxWidth(viewport), boxHeight(viewport));
    return {offset(tree.rect(rail.id()), viewport.left, viewport.top),
            offset(tree.rect(main.id()), viewport.left, viewport.top)};
}

PillLayout arrangePill(D2D1_RECT_F viewport, const PillKey& key) {
    PillLayout result{};
    const float width = std::min(key.width, boxWidth(viewport));
    if (width <= 0 || key.height <= 0 || boxHeight(viewport) < key.height + key.bottomMargin) return result;
    const float pad = std::min(key.padX, width * .25f);
    const float gap = key.count > 1 ? std::min(key.gap, (width - 2 * pad) / static_cast<float>(key.count * 2)) : 0;
    const float top = std::min(key.controlTop, key.height * .55f);
    const float bottom = std::min(key.controlBottom, key.height * .30f);
    const float controlHeight = key.height - top - bottom;
    FlexTree tree(key.dpi);
    const auto root = tree.root().column().justifyContent(YGJustifyFlexEnd).alignItems(YGAlignCenter)
        .padding(0, 0, 0, key.bottomMargin);
    const auto pill = root.child().row().width(width).height(key.height).padding(pad, top, pad, bottom)
        .gap(gap).justifyContent(YGJustifyCenter);
    std::array<std::optional<NodeId>, maxPillButtons> nodes;
    for (size_t i = 0; i < key.count; ++i)
        nodes[i] = pill.child().width(key.widths[i]).height(controlHeight).flexShrink(1).minWidth(0).id();
    tree.compute(boxWidth(viewport), boxHeight(viewport));
    result.bounds = offset(tree.rect(pill.id()), viewport.left, viewport.top);
    for (size_t i = 0; i < key.count; ++i) {
        auto rect = offset(tree.rect(*nodes[i]), viewport.left, viewport.top);
        // Bound the hit target at extreme sizes and at fractional DPIs.
        rect.left = std::max(result.bounds.left, rect.left);
        rect.right = std::min(result.bounds.right, rect.right);
        rect.bottom = std::min(result.bounds.bottom, rect.bottom);
        if (boxWidth(rect) > 0 && boxHeight(rect) > 0) result.buttons[i] = rect;
    }
    return result;
}

} // namespace fp::ui
