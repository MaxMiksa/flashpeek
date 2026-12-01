#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace tray_menu {
struct Point { int x, y; };
struct Rect {
    int left, top, right, bottom;
    constexpr int width() const { return right - left; }
    constexpr int height() const { return bottom - top; }
    constexpr bool contains(Point p) const { return p.x >= left && p.x < right && p.y >= top && p.y < bottom; }
};

constexpr int scale(int dip, unsigned dpi) {
    return static_cast<int>((static_cast<std::int64_t>(dip) * dpi + (dip < 0 ? -48 : 48)) / 96);
}

constexpr Rect place(Point point, Rect monitor, Rect work, int width, int height, unsigned dpi) {
    Rect bounds{std::max(monitor.left, work.left), std::max(monitor.top, work.top),
        std::min(monitor.right, work.right), std::min(monitor.bottom, work.bottom)};
    if (bounds.width() <= 0 || bounds.height() <= 0) bounds = monitor;
    width = std::clamp(width, 0, bounds.width());
    height = std::clamp(height, 0, bounds.height());
    const int gap = scale(4, dpi);
    const int x = point.x <= bounds.right - width ? point.x : point.x - width;
    const int y = point.y >= monitor.top + monitor.height() / 2 ? point.y - gap - height : point.y + gap;
    const int left = std::clamp(x, bounds.left, bounds.right - width);
    const int top = std::clamp(y, bounds.top, bounds.bottom - height);
    return {left, top, left + width, top + height};
}

enum class Direction { Up, Down, Home, End };

template<class Rows>
constexpr int navigate(const Rows& rows, int current, Direction direction) {
    const int count = static_cast<int>(rows.size());
    const int step = direction == Direction::Up || direction == Direction::End ? -1 : 1;
    if (current < 0 || direction == Direction::Home || direction == Direction::End)
        current = step > 0 ? count - 1 : 0;
    for (int i = 0; i < count; ++i) {
        current = (current + step + count) % count;
        if (rows[current].selectable()) return current;
    }
    return -1;
}

struct Row {
    unsigned command;
    const wchar_t* text;
    bool enabled = false, checked = false;
    constexpr bool selectable() const { return command != 0 && enabled; }
    constexpr int height() const { return !text ? 9 : command ? 32 : 30; }
};
using Rows = std::array<Row, 15>;
}
