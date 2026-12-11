#include "YogaLayout.h"
#include <algorithm>
#include <cmath>

namespace fp {

float LayoutPixels::snap(double dip) const noexcept {
    const double px = dip * scale_;
    const double floorPx = std::floor(px);
    const double fraction = px - floorPx;
    return static_cast<float>((floorPx + (fraction >= .5 || .5 - fraction < .0001 ? 1.0 : 0.0)) / scale_);
}

LayoutPixels::Origin LayoutPixels::at(Origin parent, float left, float top) const noexcept {
    return {parent.x + left, parent.y + top, parent.left + snap(left), parent.top + snap(top)};
}

D2D1_RECT_F LayoutPixels::rect(Origin origin, float width, float height) const noexcept {
    const float w = snap(origin.x + width) - snap(origin.x);
    const float h = snap(origin.y + height) - snap(origin.y);
    return {snap(origin.left), snap(origin.top), snap(origin.left + w), snap(origin.top + h)};
}

float fitStrip(std::span<StripItem> items, float available, float gap) noexcept {
    if (items.empty()) return std::max(0.0f, available);
    float used = 0, minimum = 0, weight = 0;
    for (auto& item : items) {
        const float leadingGap = &item == items.data() ? 0.0f : gap;
        item.width = std::max(item.minimum, item.ideal);
        used += item.width + leadingGap;
        minimum += item.minimum + leadingGap;
        if (item.width > item.minimum) weight += item.width;
    }
    float spare = available - used;
    if (spare >= 0) return spare;
    if (available <= minimum) {
        for (auto& item : items) item.width = item.minimum;
        return 0;
    }

    // A bound control keeps its minimum hit width; only the still-shrinkable
    // controls share the remaining deficit.
    bool constrained;
    do {
        constrained = false;
        for (auto& item : items) {
            if (item.width <= item.minimum || weight <= 0) continue;
            if (item.width + spare / weight * item.width < item.minimum) {
                spare += item.width - item.minimum;
                weight -= item.width;
                item.width = item.minimum;
                constrained = true;
            }
        }
    } while (constrained);
    const float ratio = weight > 0 ? std::min(0.0f, spare) / weight : 0.0f;
    for (auto& item : items) item.width = std::max(item.minimum, item.width + ratio * item.width);
    return 0;
}

} // namespace fp

#ifdef FLASHPEEK_LAYOUT_TESTS
#include <stdexcept>

namespace fp {
FlexTree::FlexTree(float dpi) : pixels_(dpi) {
    if (!(dpi > 0) || !std::isfinite(dpi)) throw std::invalid_argument("Invalid layout DPI");
}

FlexNode FlexNode::child() const {
    if (tree_->count_ == FlexTree::capacity) throw std::length_error("Layout fixture is full");
    const auto index = tree_->count_++;
    tree_->nodes_[index].parent = index_;
    return {tree_, index};
}

FlexNode FlexNode::row() const noexcept { tree_->nodes_[index_].row = true; return *this; }
FlexNode FlexNode::column() const noexcept { tree_->nodes_[index_].row = false; return *this; }
FlexNode FlexNode::gap(float v) const noexcept { tree_->nodes_[index_].gap = v; return *this; }
FlexNode FlexNode::padding(float l, float t, float r, float b) const noexcept {
    tree_->nodes_[index_].pad = {l, t, r, b};
    return *this;
}
FlexNode FlexNode::margin(float h, float v) const noexcept {
    tree_->nodes_[index_].margin = {h, v, h, v};
    return *this;
}
FlexNode FlexNode::width(float v) const noexcept { tree_->nodes_[index_].size[0] = v; return *this; }
FlexNode FlexNode::height(float v) const noexcept { tree_->nodes_[index_].size[1] = v; return *this; }
FlexNode FlexNode::minWidth(float v) const noexcept { tree_->nodes_[index_].min[0] = v; return *this; }
FlexNode FlexNode::maxWidth(float v) const noexcept { tree_->nodes_[index_].max[0] = v; return *this; }
FlexNode FlexNode::minHeight(float v) const noexcept { tree_->nodes_[index_].min[1] = v; return *this; }
FlexNode FlexNode::maxHeight(float v) const noexcept { tree_->nodes_[index_].max[1] = v; return *this; }
FlexNode FlexNode::flexGrow(float v) const noexcept { tree_->nodes_[index_].grow = v; return *this; }
FlexNode FlexNode::flexShrink(float v) const noexcept { tree_->nodes_[index_].shrink = v; return *this; }
FlexNode FlexNode::alignItems(int) const noexcept { tree_->nodes_[index_].alignCenter = true; return *this; }
FlexNode FlexNode::justifyContent(int) const noexcept { tree_->nodes_[index_].justifyCenter = true; return *this; }
FlexNode FlexNode::wrap(bool v) const noexcept { tree_->nodes_[index_].wrap = v; return *this; }
FlexNode FlexNode::absolute(float l, float t, float r, float b) const noexcept {
    auto& n = tree_->nodes_[index_];
    n.absolute = true;
    n.inset = {l, t, r, b};
    return *this;
}

void FlexTree::compute(float width, float height) {
    const auto& root = nodes_[0];
    place(0, {root.margin.left, root.margin.top, 0, 0},
          {root.size[0] >= 0 ? root.size[0] : width, root.size[1] >= 0 ? root.size[1] : height});
}

void FlexTree::place(std::size_t index, LayoutPixels::Origin origin, std::array<float, 2> size) {
    auto& node = nodes_[index];
    node.rect = pixels_.rect(origin, size[0], size[1]);
    const std::size_t main = node.row ? 0 : 1, cross = 1 - main;
    const std::array lead{node.pad.left, node.pad.top}, tail{node.pad.right, node.pad.bottom};
    const float room = size[main] - lead[main] - tail[main];
    const float crossRoom = size[cross] - lead[cross] - tail[cross];
    struct Item {
        std::size_t index;
        std::array<float, 2> lead, tail, size;
    };
    std::array<Item, capacity> items{};
    std::size_t count = 0;
    for (std::size_t i = index + 1; i < count_; ++i) {
        const auto& child = nodes_[i];
        if (child.parent != index) continue;
        if (child.absolute) {
            const auto& in = child.inset;
            place(i, pixels_.at(origin, in.left, in.top),
                  {size[0] - in.left - in.right, size[1] - in.top - in.bottom});
            continue;
        }
        Item item{i, {child.margin.left, child.margin.top}, {child.margin.right, child.margin.bottom}, child.size};
        if (item.size[cross] < 0)
            item.size[cross] = node.wrap ? 0 : crossRoom - item.lead[cross] - item.tail[cross];
        for (std::size_t axis = 0; axis < 2; ++axis)
            item.size[axis] = std::clamp(item.size[axis], child.min[axis], child.max[axis]);
        items[count++] = item;
    }

    float crossPos = lead[cross];
    for (std::size_t first = 0; first < count;) {
        float used = 0, crossUsed = 0, margins = 0, grow = 0;
        std::size_t end = first;
        for (; end < count; ++end) {
            const auto& item = items[end];
            const float inset = item.lead[main] + item.tail[main] + (end == first ? 0 : node.gap);
            if (node.wrap && end != first && used + inset + item.size[main] > room) break;
            margins += inset;
            used += inset + item.size[main];
            crossUsed = std::max(crossUsed, item.size[cross] + item.lead[cross] + item.tail[cross]);
            grow += nodes_[item.index].grow;
        }

        if (used > room) {
            std::array<StripItem, capacity> strip{};
            for (std::size_t j = first; j < end; ++j) {
                const auto& child = nodes_[items[j].index];
                strip[j - first] = {items[j].size[main], child.shrink > 0 ? child.min[main] : items[j].size[main]};
            }
            fitStrip({strip.data(), end - first}, room - margins);
            for (std::size_t j = first; j < end; ++j) items[j].size[main] = strip[j - first].width;
        } else if (grow > 0) {
            float spare = room - used;
            for (std::size_t j = first; j < end && grow > 0; ++j) {
                auto& item = items[j];
                const auto& child = nodes_[item.index];
                const float extra = std::min(child.max[main] - item.size[main], spare * child.grow / grow);
                item.size[main] += extra;
                spare -= extra;
                grow -= child.grow;
            }
        }

        float pos = lead[main] + (node.justifyCenter ? std::max(0.0f, room - used) * .5f : 0.0f);
        for (std::size_t j = first; j < end; ++j) {
            const auto& item = items[j];
            auto p = item.lead;
            p[main] += pos;
            p[cross] += crossPos;
            if (node.alignCenter)
                p[cross] += (crossRoom - item.size[cross] - item.lead[cross] - item.tail[cross]) * .5f;
            place(item.index, pixels_.at(origin, p[0], p[1]), item.size);
            pos += item.lead[main] + item.size[main] + item.tail[main] + node.gap;
        }
        first = end;
        crossPos += crossUsed + node.gap;
    }
}

D2D1_RECT_F FlexTree::rect(NodeId id) const noexcept {
    return id.tree_ == this ? nodes_[id.index_].rect : D2D1_RECT_F{};
}
} // namespace fp
#endif
