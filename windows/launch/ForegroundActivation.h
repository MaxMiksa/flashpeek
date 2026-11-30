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

// Raise independently of focus permission. Keep the temporary level until
// after activation, then unwind it even if the user switches or hides the window.
template <class Window>
void raiseReadyWindow(Window& window) {
    if (!window.allowed()) return;
    const bool topmost = window.topmost();
    constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    const bool raised = window.position(HWND_TOPMOST, flags | SWP_SHOWWINDOW);
    focusReadyWindow(window);
    if (raised && !topmost) window.position(HWND_NOTOPMOST, flags);
}

// Prefer handing off input before showing. If Windows won't activate a hidden
// viewer, raise it without activation and retry once it's visible.
template <class Window>
void revealReadyWindow(Window& window) {
    focusReadyWindow(window);
    if (!window.allowed()) return;
    if (window.foreground() &&
        window.position(HWND_TOP, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE)) {
        focusReadyWindow(window);
        return;
    }
    raiseReadyWindow(window);
}
}
