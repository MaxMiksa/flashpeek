#include "ChromeLayout.h"
#include "../core/YogaLayout.h"
#include <algorithm>
#include <cmath>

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
    constexpr float logoSize = 16.0f;
    const float symmetricInset = std::max(0.0f, (key.height - logoSize) * 0.5f);
    const float left = std::min(symmetricInset, key.width * .1f);
    const float right = std::min(key.rightPad, key.width * .1f);
    const float usable = key.width - left - right;
    const float count = static_cast<float>(key.count);
    const float gap = std::min(key.gap, usable / (count * 3.0f));
    const float controlsIdeal = count * hitSize + (count - 1) * gap;
    const float controlsWidth = std::min(controlsIdeal, usable - std::min(60.0f, usable * .25f) - gap);
    const float identityRoom = usable - controlsWidth - gap;
    const float hairline = 96.0f / key.dpi;
    const float identityGap = 12.0f;
    const float logoGroup = logoSize + 2 * identityGap + hairline;
    const bool showLogo = identityRoom >= logoGroup;
    const float prefix = showLogo ? logoGroup : 0.0f;
    const bool showMeta = key.metaWidth > 0 &&
        identityRoom >= prefix + std::min(key.titleWidth, 64.0f) + key.metaWidth;
    const float metaWidth = showMeta ? key.metaWidth : 0;

    const LayoutPixels pixels(key.dpi);
    const auto identity = pixels.at({}, left, 0);
    const float identityIdeal = prefix + key.titleWidth + metaWidth;
    const float identityWidth = std::min(identityRoom, identityIdeal);
    const float titleWidth = std::max(0.0f, key.titleWidth + (identityWidth - identityIdeal));
    const float identityRight = pixels.snap(left + identityWidth);
    result.title = pixels.rect(pixels.at(identity, prefix, 0), titleWidth, key.height);
    result.title.right = std::min(result.title.right, identityRight);
    if (showLogo) {
        const float logoHeight = std::min(key.height, logoSize);
        const float dividerHeight = std::min(key.height, 14.0f);
        result.logo = pixels.rect(pixels.at(identity, 0, (key.height - logoHeight) * .5f), logoSize, logoHeight);
        const auto divider = pixels.rect(pixels.at(identity, logoSize + identityGap, (key.height - dividerHeight) * .5f),
                                         hairline, dividerHeight);
        const float mid = (result.logo.right + result.title.left) * .5f;
        const float snappedLeft = std::round(mid * (key.dpi / 96.0f)) * hairline;
        result.divider = {snappedLeft, divider.top, snappedLeft + hairline, divider.bottom};
    }
    if (showMeta) {
        result.meta = pixels.rect(pixels.at(identity, prefix + titleWidth, 0), metaWidth, key.height);
        result.meta.right = std::min(result.meta.right, identityRight);
    }

    const float free = key.width - (left + right) - (identityWidth + gap + controlsWidth);
    const auto strip = pixels.at({}, (left + identityWidth) + (gap + std::max(0.0f, free)), 0);
    std::array<StripItem, maxTopBarButtons> buttons{};
    for (size_t i = 0; i < key.count; ++i) buttons[i].ideal = hitSize;
    fitStrip({buttons.data(), key.count}, controlsWidth, gap);
    const float buttonHeight = std::min(key.height, hitSize);
    const float top = (key.height - buttonHeight) * .5f;
    float x = 0;
    for (size_t i = 0; i < key.count; ++i) {
        result.buttons[i] = pixels.rect(pixels.at(strip, x, top), buttons[i].width, buttonHeight);
        x += gap;
        x += buttons[i].width;
    }
    return result;
}

RailLayout splitRail(D2D1_RECT_F viewport, float railWidth, float dpi) {
    if (!(railWidth > 0) || boxWidth(viewport) <= 0 || boxHeight(viewport) <= 0) return {{}, viewport};
    const LayoutPixels pixels(dpi);
    const float divider = pixels.snap(std::min(railWidth, std::max(0.0f, boxWidth(viewport) - 96.0f)));
    const float width = pixels.snap(boxWidth(viewport)), height = pixels.snap(boxHeight(viewport));
    return {offset({0, 0, divider, height}, viewport.left, viewport.top),
            offset({divider, 0, width, height}, viewport.left, viewport.top)};
}

PillLayout arrangePill(D2D1_RECT_F viewport, const PillKey& key) {
    PillLayout result{};
    const float width = std::min(key.width, boxWidth(viewport));
    if (width <= 0 || key.height <= 0 || boxHeight(viewport) < key.height + key.bottomMargin ||
        key.count > maxPillButtons) return result;
    const float pad = std::min(key.padX, width * .25f);
    const float gap = key.count > 1 ? std::min(key.gap, (width - 2 * pad) / static_cast<float>(key.count * 2)) : 0;
    const float top = std::min(key.controlTop, key.height * .55f);
    const float bottom = std::min(key.controlBottom, key.height * .30f);
    const float controlHeight = key.height - top - bottom;
    const LayoutPixels pixels(key.dpi);
    const auto pill = pixels.at({}, (boxWidth(viewport) - width) * .5f,
                                boxHeight(viewport) - key.bottomMargin - key.height);
    result.bounds = offset(pixels.rect(pill, width, key.height), viewport.left, viewport.top);
    std::array<StripItem, maxPillButtons> buttons{};
    for (size_t i = 0; i < key.count; ++i) buttons[i].ideal = key.widths[i];
    float x = pad + .5f * fitStrip({buttons.data(), key.count}, width - 2 * pad, gap);
    for (size_t i = 0; i < key.count; ++i) {
        auto rect = offset(pixels.rect(pixels.at(pill, x, top), buttons[i].width, controlHeight),
                           viewport.left, viewport.top);
        x += gap;
        x += buttons[i].width;
        // Bound the hit target at extreme sizes and at fractional DPIs.
        rect.left = std::max(result.bounds.left, rect.left);
        rect.right = std::min(result.bounds.right, rect.right);
        rect.bottom = std::min(result.bounds.bottom, rect.bottom);
        if (boxWidth(rect) > 0 && boxHeight(rect) > 0) result.buttons[i] = rect;
    }
    return result;
}

} // namespace fp::ui
