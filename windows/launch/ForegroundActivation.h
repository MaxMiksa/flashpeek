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

// Make the window visible before touching focus. Activating it while hidden
// can briefly enter the viewer and bounce back to the source, which looks
// just like the user leaving the preview to the foreground watcher.
template <class Window>
void raiseReadyWindow(Window& window) {
    if (!window.allowed()) return;
    const bool topmost = window.topmost();
    constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    const bool raised = window.position(HWND_TOPMOST, flags | SWP_SHOWWINDOW);
    if (window.visible()) focusReadyWindow(window);
    // Unwind our temporary level even if the user switches or hides the window.
    if (raised && !topmost) window.position(HWND_NOTOPMOST, flags);
}

// The first show can race native painting and fail to take keyboard focus.
// Retry at the paint acknowledgement, but only under the original intent.
template <class Window>
void finishReadyWindow(Window& window, bool revealed) {
    if (revealed) focusReadyWindow(window);
    else raiseReadyWindow(window);
}
}
