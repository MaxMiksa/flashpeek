#pragma once
#include <d2d1.h>
#include <memory>
#include <yoga/Yoga.h>

namespace fp {

// Handles and IDs are borrowed; the tree owns every node and its config.
class NodeId {
    friend class FlexNode;
    friend class FlexTree;
    explicit NodeId(YGNodeRef node) noexcept : node_(node) {}
    YGNodeRef node_;
};

class FlexNode {
public:
    [[nodiscard]] NodeId id() const noexcept { return NodeId(node_); }
    [[nodiscard]] FlexNode child() const;

    FlexNode row() const noexcept { YGNodeStyleSetFlexDirection(node_, YGFlexDirectionRow); return *this; }
    FlexNode column() const noexcept { YGNodeStyleSetFlexDirection(node_, YGFlexDirectionColumn); return *this; }
    FlexNode gap(float value) const noexcept { YGNodeStyleSetGap(node_, YGGutterAll, value); return *this; }
    FlexNode padding(float value) const noexcept;
    FlexNode padding(float horizontal, float vertical) const noexcept;
    FlexNode padding(float left, float top, float right, float bottom) const noexcept;
    FlexNode margin(float value) const noexcept;
    FlexNode margin(float horizontal, float vertical) const noexcept;
    FlexNode margin(float left, float top, float right, float bottom) const noexcept;
    FlexNode width(float value) const noexcept { YGNodeStyleSetWidth(node_, value); return *this; }
    FlexNode height(float value) const noexcept { YGNodeStyleSetHeight(node_, value); return *this; }
    FlexNode minWidth(float value) const noexcept { YGNodeStyleSetMinWidth(node_, value); return *this; }
    FlexNode maxWidth(float value) const noexcept { YGNodeStyleSetMaxWidth(node_, value); return *this; }
    FlexNode minHeight(float value) const noexcept { YGNodeStyleSetMinHeight(node_, value); return *this; }
    FlexNode maxHeight(float value) const noexcept { YGNodeStyleSetMaxHeight(node_, value); return *this; }
    FlexNode flexGrow(float value) const noexcept { YGNodeStyleSetFlexGrow(node_, value); return *this; }
    FlexNode flexShrink(float value) const noexcept { YGNodeStyleSetFlexShrink(node_, value); return *this; }
    FlexNode alignItems(YGAlign value) const noexcept { YGNodeStyleSetAlignItems(node_, value); return *this; }
    FlexNode justifyContent(YGJustify value) const noexcept { YGNodeStyleSetJustifyContent(node_, value); return *this; }
    FlexNode wrap(bool enabled = true) const noexcept {
        YGNodeStyleSetFlexWrap(node_, enabled ? YGWrapWrap : YGWrapNoWrap);
        return *this;
    }
    // Insets from the four edges; pass YGUndefined to leave an edge unset.
    FlexNode absolute(float left, float top, float right, float bottom) const noexcept;

private:
    friend class FlexTree;
    explicit FlexNode(YGNodeRef node) noexcept : node_(node) {}
    YGNodeRef node_;
};

class FlexTree {
public:
    explicit FlexTree(float dpi = 96.0f);
    FlexTree(const FlexTree&) = delete;
    FlexTree& operator=(const FlexTree&) = delete;

    [[nodiscard]] FlexNode root() const noexcept { return FlexNode(root_.get()); }
    void compute(float width, float height);
    // Call compute after changing styles. Results are pixel-aligned DIPs,
    // relative to the root's top-left (excluding the root's own position).
    [[nodiscard]] D2D1_RECT_F rect(NodeId id) const noexcept;

private:
    struct FreeConfig { void operator()(YGConfigRef config) const noexcept { YGConfigFree(config); } };
    struct FreeTree { void operator()(YGNodeRef node) const noexcept { YGNodeFreeRecursive(node); } };
    std::unique_ptr<YGConfig, FreeConfig> config_;
    std::unique_ptr<YGNode, FreeTree> root_;
};

} // namespace fp
