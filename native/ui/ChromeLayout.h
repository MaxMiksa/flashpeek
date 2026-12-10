#pragma once
#include "../core/DesignTokens.h"
#include <array>
#include <optional>

namespace fp::ui {

// Cache geometry only: content, hover, focus and fades don't rebuild a Yoga
// tree. The temporary nodes and config are freed on each cache miss.
template<class Key, class Result>
class LayoutCache {
public:
    template<class Build>
    const Result& get(const Key& key, Build build) {
        if (!key_ || *key_ != key) {
            result_ = build();
            key_ = key;
        }
        return result_;
    }
private:
    std::optional<Key> key_;
    Result result_{};
};

struct LayoutBox {
    float left, top, right, bottom;
    explicit LayoutBox(D2D1_RECT_F box) noexcept : left(box.left), top(box.top), right(box.right), bottom(box.bottom) {}
    bool operator==(const LayoutBox&) const = default;
};

inline float boxWidth(D2D1_RECT_F r) noexcept { return r.right - r.left; }
inline float boxHeight(D2D1_RECT_F r) noexcept { return r.bottom - r.top; }

inline constexpr size_t maxTopBarButtons = 9;
struct TopBarKey {
    float width, height, dpi, padX, rightPad, gap;
    float brandWidth, titleWidth, metaWidth;
    size_t count;
    bool operator==(const TopBarKey&) const = default;
};
struct TopBarLayout {
    D2D1_RECT_F badge{}, brand{}, divider{}, title{}, meta{};
    std::array<D2D1_RECT_F, maxTopBarButtons> buttons{};
};
TopBarLayout arrangeTopBar(const TopBarKey& key);

struct RailKey {
    LayoutBox box;
    float railWidth, dpi;
    bool operator==(const RailKey&) const = default;
};
struct RailLayout { D2D1_RECT_F rail{}, main{}; };
RailLayout splitRail(D2D1_RECT_F viewport, float railWidth, float dpi);

inline constexpr size_t maxPillButtons = 8;
struct PillKey {
    LayoutBox box;
    float dpi, width, height, bottomMargin, padX, gap, controlTop, controlBottom;
    std::array<float, maxPillButtons> widths;
    size_t count;
    bool operator==(const PillKey&) const = default;
};
struct PillLayout {
    D2D1_RECT_F bounds{};
    std::array<D2D1_RECT_F, maxPillButtons> buttons{};
};
PillLayout arrangePill(D2D1_RECT_F viewport, const PillKey& key);

} // namespace fp::ui
