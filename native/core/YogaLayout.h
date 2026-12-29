#pragma once
#include <d2d1.h>
#include <span>

namespace fp {

// Use the parent's snapped origin for placement, but its unsnapped origin
// for measuring the pixel extent. This preserves nested control hit targets.
class LayoutPixels {
public:
    struct Origin { double x = 0, y = 0, left = 0, top = 0; };
    explicit LayoutPixels(float dpi) noexcept : scale_(dpi / 96.0f) {}
    [[nodiscard]] float snap(double dip) const noexcept;
    [[nodiscard]] Origin at(Origin parent, float left, float top) const noexcept;
    [[nodiscard]] D2D1_RECT_F rect(Origin origin, float width, float height) const noexcept;

private:
    float scale_;
};

struct StripItem {
    float ideal, minimum = 0;
    float width = 0;
};

// Fit a horizontal strip by shrinking in proportion to the ideal widths.
// Returns the spare width for start/center/end alignment (zero on overflow).
float fitStrip(std::span<StripItem> items, float available, float gap = 0) noexcept;

} // namespace fp

#ifdef FLASHPEEK_LAYOUT_TESTS
#include <array>
#include <cstddef>
#include <limits>

// Fixture vocabulary kept for the unchanged Phase4 layout assertions.
enum { YGAlignCenter, YGJustifyCenter };

namespace fp {
class FlexTree;
class FlexNode;
class NodeId {
    friend class FlexTree;
    friend class FlexNode;
    const FlexTree* tree_;
    std::size_t index_;
    NodeId(const FlexTree* tree, std::size_t index) noexcept : tree_(tree), index_(index) {}
};

class FlexNode {
public:
    [[nodiscard]] NodeId id() const noexcept { return {tree_, index_}; }
    [[nodiscard]] FlexNode child() const;
    FlexNode row() const noexcept;
    FlexNode column() const noexcept;
    FlexNode gap(float value) const noexcept;
    FlexNode padding(float value) const noexcept { return padding(value, value); }
    FlexNode padding(float h, float v) const noexcept { return padding(h, v, h, v); }
    FlexNode padding(float l, float t, float r, float b) const noexcept;
    FlexNode margin(float value) const noexcept { return margin(value, value); }
    FlexNode margin(float h, float v) const noexcept;
    FlexNode width(float value) const noexcept;
    FlexNode height(float value) const noexcept;
    FlexNode minWidth(float value) const noexcept;
    FlexNode maxWidth(float value) const noexcept;
    FlexNode minHeight(float value) const noexcept;
    FlexNode maxHeight(float value) const noexcept;
    FlexNode flexGrow(float value) const noexcept;
    FlexNode flexShrink(float value) const noexcept;
    FlexNode alignItems(int) const noexcept;
    FlexNode justifyContent(int) const noexcept;
    FlexNode wrap(bool enabled) const noexcept;
    FlexNode absolute(float l, float t, float r, float b) const noexcept;

private:
    friend class FlexTree;
    FlexNode(FlexTree* tree, std::size_t index) noexcept : tree_(tree), index_(index) {}
    FlexTree* tree_;
    std::size_t index_;
};

class FlexTree {
public:
    explicit FlexTree(float dpi = 96.0f);
    FlexTree(const FlexTree&) = delete;
    FlexTree& operator=(const FlexTree&) = delete;
    [[nodiscard]] FlexNode root() noexcept { return {this, 0}; }
    void compute(float width, float height);
    [[nodiscard]] D2D1_RECT_F rect(NodeId id) const noexcept;

private:
    friend class FlexNode;
    static constexpr std::size_t capacity = 32;
    struct Edges { float left = 0, top = 0, right = 0, bottom = 0; };
    struct Node {
        std::size_t parent = 0;
        std::array<float, 2> size{-1, -1}, min{};
        std::array<float, 2> max{(std::numeric_limits<float>::max)(), (std::numeric_limits<float>::max)()};
        Edges pad, margin, inset;
        float gap = 0, grow = 0, shrink = 0;
        bool row = false, wrap = false, alignCenter = false, justifyCenter = false, absolute = false;
        D2D1_RECT_F rect{};
    };
    void place(std::size_t index, LayoutPixels::Origin origin, std::array<float, 2> size);
    LayoutPixels pixels_;
    std::array<Node, capacity> nodes_{};
    std::size_t count_ = 1;
};
} // namespace fp
#endif
