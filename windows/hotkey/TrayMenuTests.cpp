#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <cstdio>
#include "GestureDispatch.h"
#include "TrayMenuLayout.h"

using namespace tray_menu;

namespace {
bool equal(Rect a, Rect b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

bool placement() {
    constexpr Rect screen{0, 0, 1920, 1080}, work{0, 0, 1920, 1040};
    constexpr Rect second{-1600, -900, 0, 0}, secondWork{-1560, -900, 0, 0};
    struct Case { const char* name; Point anchor; Rect monitor, work; unsigned dpi; Rect expected; };
    const Case cases[] = {
        {"top half", {500, 100}, screen, work, 96, {500, 104, 720, 292}},
        {"bottom half", {500, 800}, screen, work, 96, {500, 608, 720, 796}},
        {"left/top edge", {0, 0}, screen, work, 96, {0, 4, 220, 192}},
        {"right edge", {1919, 10}, screen, work, 96, {1699, 14, 1919, 202}},
        {"bottom taskbar", {400, 1079}, screen, work, 96, {400, 852, 620, 1040}},
        {"top taskbar", {400, 2}, screen, {0, 40, 1920, 1080}, 96, {400, 40, 620, 228}},
        {"right taskbar", {1919, 200}, screen, {0, 0, 1880, 1080}, 96, {1660, 204, 1880, 392}},
        {"negative display, left taskbar", {-1599, -899}, second, secondWork, 144, {-1560, -893, -1230, -611}},
        {"negative display, bottom right", {-1, -1}, second, secondWork, 192, {-441, -385, -1, -9}},
        {"oversized menu", {8, 20}, {0, 0, 120, 100}, {0, 0, 120, 90}, 192, {0, 0, 120, 90}},
    };
    for (const auto& test : cases) {
        const auto actual = place(test.anchor, test.monitor, test.work, scale(220, test.dpi), scale(188, test.dpi), test.dpi);
        if (!equal(actual, test.expected)) {
            std::fprintf(stderr, "%s: unexpected rect {%d,%d,%d,%d}\n", test.name, actual.left, actual.top, actual.right, actual.bottom);
            return false;
        }
    }
    return true;
}

bool navigation() {
    constexpr Rows rows{{{0, L"status"}, {}, {1, L"startup", true, true}, {2, L"font", true},
        {3, L"update", false}, {}, {4, L"exit", true}}};
    constexpr Rows none{};
    return navigate(rows, -1, Direction::Down) == 2 && navigate(rows, -1, Direction::Up) == 6 &&
        navigate(rows, 2, Direction::Down) == 3 && navigate(rows, 3, Direction::Down) == 6 &&
        navigate(rows, 6, Direction::Up) == 3 && navigate(rows, 6, Direction::Down) == 2 &&
        navigate(rows, 2, Direction::Up) == 6 && navigate(rows, 6, Direction::Home) == 2 &&
        navigate(rows, 2, Direction::End) == 6 && navigate(none, -1, Direction::Down) == -1;
}

bool firstRelease() {
    using Dispatch = hotkey::Delivery;
    hotkey::Gesture gesture;
    Dispatch delivery;
    LONG sequence = 0;
    int captures = 0;
    const auto accept = [&] { ++captures; return true; };
    const auto release = [&] { sequence += 2; };
    if (!gesture.down(VK_SPACE, accept) || delivery.next(sequence, 0, false) != Dispatch::None ||
        !gesture.down(VK_SPACE, accept) || captures != 1 || sequence != 0) return false;
    // No time or worker startup between down and up. The ticket stays pending
    // whether the process is not started, still loading or exiting during wake.
    if (!gesture.up(VK_SPACE, release) || sequence != 2 ||
        delivery.next(sequence, 0, false) != Dispatch::Start ||
        delivery.next(sequence, 0, true) != Dispatch::Wake ||
        delivery.next(sequence, 0, false) != Dispatch::Start ||
        delivery.next(sequence, sequence, false) != Dispatch::None ||
        gesture.up(VK_SPACE, release)) return false;
    // A rejected down (e.g. rename/search/dialog) must not become a capture
    // on a repeat, even when focus now points back at a file list.
    if (gesture.down(VK_SPACE, [] { return false; }) || gesture.down(VK_SPACE, accept) ||
        gesture.up(VK_SPACE, release) || !gesture.down(VK_SPACE, accept) ||
        !gesture.up(VK_SPACE, [] {}) || sequence != 2 || captures != 2) return false;
    // In-progress writes cannot wake a broker. Two failed starts restore
    // this ticket once, not a superseded or acknowledged gesture.
    return delivery.next(3, 2, false) == Dispatch::None &&
        delivery.next(4, 2, true) == Dispatch::Wake &&
        delivery.next(4, 2, false) == Dispatch::Start &&
        delivery.next(4, 2, false) == Dispatch::Start &&
        delivery.next(4, 2, false) == Dispatch::Restore &&
        delivery.next(4, 4, false) == Dispatch::None;
}
}

int main() {
    static_assert(scale(13, 96) == 13 && scale(13, 120) == 16 && scale(13, 144) == 20 &&
        scale(220, 192) == 440 && scale(4, 120) == 5 && scale(-13, 144) == -20);
    if (!placement()) return 1;
    if (!navigation()) { std::fputs("Tray menu navigation failed.\n", stderr); return 1; }
    std::puts("Tray menu DPI, work-area placement and keyboard navigation tests passed.");
    if (!firstRelease()) { std::fputs("Hotkey release/dispatch failed.\n", stderr); return 1; }
    std::puts("Hotkey immediate release, repeat rejection and cold host retry tests passed.");
}
