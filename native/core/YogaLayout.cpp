#include "YogaLayout.h"
#include <cmath>
#include <stdexcept>

namespace fp {
namespace {
using SetEdge = void (*)(YGNodeRef, YGEdge, float);

void edges(SetEdge set, YGNodeRef node, float left, float top, float right, float bottom) noexcept {
    set(node, YGEdgeLeft, left);
    set(node, YGEdgeTop, top);
    set(node, YGEdgeRight, right);
    set(node, YGEdgeBottom, bottom);
}
} // namespace

FlexNode FlexNode::child() const {
    std::unique_ptr<YGNode, decltype(&YGNodeFree)> child(YGNodeNewWithConfig(YGNodeGetConfig(node_)), YGNodeFree);
    YGNodeInsertChild(node_, child.get(), YGNodeGetChildCount(node_));
    return FlexNode(child.release());
}

FlexNode FlexNode::padding(float value) const noexcept { return padding(value, value); }
FlexNode FlexNode::padding(float h, float v) const noexcept { return padding(h, v, h, v); }
FlexNode FlexNode::padding(float l, float t, float r, float b) const noexcept {
    edges(YGNodeStyleSetPadding, node_, l, t, r, b);
    return *this;
}

FlexNode FlexNode::margin(float value) const noexcept { return margin(value, value); }
FlexNode FlexNode::margin(float h, float v) const noexcept { return margin(h, v, h, v); }
FlexNode FlexNode::margin(float l, float t, float r, float b) const noexcept {
    edges(YGNodeStyleSetMargin, node_, l, t, r, b);
    return *this;
}

FlexNode FlexNode::absolute(float l, float t, float r, float b) const noexcept {
    YGNodeStyleSetPositionType(node_, YGPositionTypeAbsolute);
    edges(YGNodeStyleSetPosition, node_, l, t, r, b);
    return *this;
}

FlexTree::FlexTree(float dpi) : config_(YGConfigNew()) {
    const float scale = dpi / 96.0f;
    if (!(scale > 0.0f) || !std::isfinite(scale)) throw std::invalid_argument("Invalid layout DPI");
    YGConfigSetPointScaleFactor(config_.get(), scale);
    root_.reset(YGNodeNewWithConfig(config_.get()));
}

void FlexTree::compute(float width, float height) {
    YGNodeCalculateLayout(root_.get(), width, height, YGDirectionLTR);
}

D2D1_RECT_F FlexTree::rect(NodeId id) const noexcept {
    double left = 0.0, top = 0.0;
    auto node = id.node_;
    for (; node && node != root_.get(); node = YGNodeGetOwner(node)) {
        left += YGNodeLayoutGetLeft(node);
        top += YGNodeLayoutGetTop(node);
    }
    if (!node) return {}; // Not part of this tree.
    const auto scale = YGConfigGetPointScaleFactor(config_.get());
    const auto snap = [scale](double value) { return YGRoundValueToPixelGrid(value, scale, false, false); };
    return {snap(left), snap(top), snap(left + YGNodeLayoutGetWidth(id.node_)),
            snap(top + YGNodeLayoutGetHeight(id.node_))};
}

} // namespace fp
