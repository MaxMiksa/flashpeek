#pragma once
#include <windows.h>

namespace preview_launch {
struct ForegroundIntent {
    HWND source;
    HWND entered{};
    bool abandoned{};

    void observe(HWND window, bool belongsToRequest) {
        if (!window || window == entered || (!entered && window == source)) return;
        if (!entered && belongsToRequest) entered = window;
        else abandoned = true;
    }

    bool permits(HWND foreground, HWND target) const {
        if (abandoned) return false;
        return entered ? entered == target && foreground == target : foreground == source;
    }
};

// One readiness handoff. Keep Z-order separate from activation so the temporary
// topmost pulse cannot itself steal focus. Always unwind it if the user switches.
template <class Window>
void raiseReadyWindow(Window& window) {
    if (!window.allowed()) return;
    const bool topmost = window.topmost();
    constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE;
    if (window.position(HWND_TOPMOST, flags) && !topmost) window.position(HWND_NOTOPMOST, flags);
    if (!window.allowed()) return;
    if (!window.foreground() && !window.activate() && window.allowed()) window.activateFromSource();
    // Being on top (or even being the foreground window) doesn't prove
    // that Windows is routing keys to this window.
    if (window.allowed() && window.foreground() && !window.hasKeyboardFocus()) window.focusActiveWindow();
}
}
