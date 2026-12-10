#include "ChromeLayout.h"
#include "../core/YogaLayout.h"
#include <algorithm>

namespace fp::ui {
namespace {
D2D1_RECT_F offset(D2D1_RECT_F r, float x, float y) noexcept {
    return {r.left + x, r.top + y, r.right + x, r.bottom + y};
}
} // namespace

TopBarLayout arrangeTopBar(const TopBarKey& key) {
    TopBarLayout result{};
    if (key.width <= 0 || key.height <= 0 || key.count == 0 || key.count > maxTopBarButtons) return result;
    constexpr float hitSize = 28.0f;
    constexpr float badgeSize = 22.0f;
    const float left = std::min(key.padX, key.width * .1f);
    const float right = std::min(key.rightPad, key.width * .1f);
    const float usable = key.width - left - right;
    const float count = static_cast<float>(key.count);
    const float gap = std::min(key.gap, usable / (count * 3.0f));
    const float controlsIdeal = count * hitSize + (count - 1) * gap;
    const float controlsWidth = std::min(controlsIdeal, usable - std::min(32.0f, usable * .2f) - gap);
    const float identityRoom = usable - controlsWidth - gap;
    const float hairline = 96.0f / key.dpi;
    const float identityGap = 8.0f;
    const float badgeGroup = badgeSize + identityGap;
    const float brandGroup = key.brandWidth + 2 * identityGap + hairline;
    const bool showBadge = identityRoom >= badgeGroup + std::min(key.titleWidth, 20.0f);
    const bool showBrand = showBadge && identityRoom >= badgeGroup + brandGroup + std::min(key.titleWidth, 48.0f);
    const float prefix = (showBadge ? badgeGroup : 0) + (showBrand ? brandGroup : 0);
    const bool showMeta = key.metaWidth > 0 &&
        identityRoom >= prefix + std::min(key.titleWidth, 64.0f) + key.metaWidth;
    const float metaWidth = showMeta ? key.metaWidth : 0;

    FlexTree tree(key.dpi);
    const auto root = tree.root().row().alignItems(YGAlignCenter).padding(left, 0, right, 0);
    const auto identity = root.child().row().alignItems(YGAlignCenter)
        .width(std::min(identityRoom, prefix + key.titleWidth + metaWidth));
    std::optional<NodeId> badge, brand, divider, meta;
    if (showBadge)
        badge = identity.child().width(badgeSize).height(std::min(key.height, badgeSize)).margin(0, 0, identityGap, 0).id();
    if (showBrand) {
        brand = identity.child().width(key.brandWidth).height(key.height).id();
        divider = identity.child().width(hairline).height(std::min(key.height, 18.0f)).margin(identityGap, 0).id();
    }
    const auto title = identity.child().width(key.titleWidth).height(key.height).minWidth(0).flexShrink(1);
    if (showMeta) meta = identity.child().width(metaWidth).height(key.height).id();

    const auto spacer = root.child().minWidth(gap).flexGrow(1);
    const auto strip = root.child().row().width(controlsWidth).alignItems(YGAlignCenter).gap(gap);
    std::array<std::optional<NodeId>, maxTopBarButtons> buttons;
    for (size_t i = 0; i < key.count; ++i)
        buttons[i] = strip.child().width(hitSize).height(std::min(key.height, hitSize)).flexShrink(1).minWidth(0).id();
    tree.compute(key.width, key.height);
    if (badge) result.badge = tree.rect(*badge);
    if (brand) result.brand = tree.rect(*brand);
    if (divider) {
        result.divider = tree.rect(*divider);
        result.divider.right = result.divider.left + hairline;
    }
    result.title = tree.rect(title.id());
    const float identityRight = tree.rect(spacer.id()).left;
    result.title.right = std::min(result.title.right, identityRight);
    if (meta) {
        result.meta = tree.rect(*meta);
        result.meta.right = std::min(result.meta.right, identityRight);
    }
    for (size_t i = 0; i < key.count; ++i) result.buttons[i] = tree.rect(*buttons[i]);
    return result;
}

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
