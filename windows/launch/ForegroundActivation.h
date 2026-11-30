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

template <class Window>
void focusReadyWindow(Window& window) {
    if (!window.allowed()) return;
    if (!window.foreground() && !window.activate() && window.allowed()) window.activateFromSource();
    // Being on top (or even being the foreground window) doesn't prove
    // that Windows is routing keys to this window.
    if (window.allowed() && window.foreground() && !window.hasKeyboardFocus()) window.focusActiveWindow();
}

// Fallback for already-visible previews. Keep the Z-order change separate
// from activation, and unwind it even if the user switches.
template <class Window>
void raiseReadyWindow(Window& window) {
    if (!window.allowed()) return;
    const bool topmost = window.topmost();
    constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE;
    if (window.position(HWND_TOPMOST, flags) && !topmost) window.position(HWND_NOTOPMOST, flags);
    focusReadyWindow(window);
}

// The caller owns a prepared but still hidden viewer. Transfer input before
// making it visible; if Windows denies focus, showing still must not steal it.
template <class Window>
void revealReadyWindow(Window& window) {
    focusReadyWindow(window);
    if (window.allowed()) window.position(HWND_TOP, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
}
}
