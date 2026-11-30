#pragma once
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <cstring>
#include <cwchar>
#include "TrayMenuLayout.h"

namespace tray_menu {
template<class T> T entryPoint(HMODULE module, const char* name) {
    const auto address = module ? GetProcAddress(module, name) : nullptr;
    T function{};
    static_assert(sizeof(function) == sizeof(address));
    if (address) std::memcpy(&function, &address, sizeof(address));
    return function;
}

inline UINT windowDpi(HWND window) {
    static const auto getDpi = entryPoint<decltype(&GetDpiForWindow)>(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (const auto dpi = getDpi ? getDpi(window) : 0) return dpi;
    const auto screen = GetDC(nullptr);
    const int dpi = screen ? GetDeviceCaps(screen, LOGPIXELSX) : 0;
    if (screen) ReleaseDC(nullptr, screen);
    return dpi > 0 ? static_cast<UINT>(dpi) : 96;
}

inline Rect rect(const RECT& r) { return {r.left, r.top, r.right, r.bottom}; }

// Colors use DIB pixel order (0x00RRGGBB); GDI text and DWM take COLORREF instead.
using Color = std::uint32_t;
constexpr COLORREF colorRef(Color c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }
struct Palette { Color background, border, hover, pressed, text, muted, divider, active, check; bool dark; };
inline Palette systemPalette() {
    constexpr auto key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    DWORD light = 0, size = sizeof(light);
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) != ERROR_SUCCESS) {
        size = sizeof(light);
        if (RegGetValueW(HKEY_CURRENT_USER, key, L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) != ERROR_SUCCESS)
            light = 0;
    }
    return light ? Palette{0xf9f9fb, 0xdcdde2, 0xeceef2, 0xe2e4ea, 0x1a1b1e, 0x868890, 0xe5e6eb, 0x1b8a6b, 0x1a1b1e, false} :
        Palette{0x202124, 0x383a3f, 0x32343a, 0x3e4148, 0xf3f4f6, 0x8e9198, 0x32343a, 0x5fd3b3, 0xf3f4f6, true};
}

class Popup {
    const Rows& rows;
    const bool chinese;
    const Palette palette = systemPalette();
    HWND window{};
    HMODULE dwm{};
    HDC buffer{};
    HBITMAP bitmap{};
    HFONT font{};
    Color* pixels{};
    UINT dpi = 96;
    int width{}, height{};
    std::array<Rect, std::tuple_size_v<Rows>> items{};
    int hot = -1, pressed = -1;
    UINT pressButton{}, selected{};
    bool closed{}, tracking{}, mouseInput{}, nativeBorder{}, restoreFocus{}, firstFrameDrawn{};

    int px(int dip) const { return scale(dip, dpi); }

    bool makeFont(const wchar_t* face) {
        const auto next = CreateFontW(-px(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
        if (!next) return false;
        if (!SelectObject(buffer, next)) { DeleteObject(next); return false; }
        if (font) DeleteObject(font);
        font = next;
        return true;
    }

    int measureWidth() {
        if (chinese) {
            if (!makeFont(L"Microsoft YaHei UI")) return 0;
        } else {
            wchar_t face[LF_FACESIZE]{};
            if (!makeFont(L"Segoe UI Variable Text") || !GetTextFaceW(buffer, ARRAYSIZE(face), face) ||
                _wcsicmp(face, L"Segoe UI Variable Text")) makeFont(L"Segoe UI");
            if (!font) return 0;
        }
        int required = px(220);
        for (const auto& row : rows) {
            SIZE size{};
            if (row.text && GetTextExtentPoint32W(buffer, row.text, lstrlenW(row.text), &size))
                required = std::max(required, static_cast<int>(size.cx) + px(38) + px(16));
        }
        return required;
    }

    bool makeBuffer(Rect bounds, int nominalHeight) {
        const int frame = nativeBorder ? 2 : 0;
        width = bounds.width() - frame; height = bounds.height() - frame;
        if (width <= 0 || height <= 0) return false;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* data{};
        bitmap = CreateDIBSection(buffer, &info, DIB_RGB_COLORS, &data, nullptr, 0);
        if (!bitmap || !data || !SelectObject(buffer, bitmap)) return false;
        pixels = static_cast<Color*>(data);
        SetBkMode(buffer, TRANSPARENT);
        int y = 6;
        const auto fit = [&](int dip) { return MulDiv(px(dip), height, nominalHeight); };
        for (std::size_t i = 0; i < rows.size(); ++i) {
            items[i] = {px(4), fit(y), width - px(4), fit(y + rows[i].height())};
            y += rows[i].height();
        }
        return true;
    }

    Rect clip(Rect r) const {
        return {std::max(0, r.left), std::max(0, r.top), std::min(width, r.right), std::min(height, r.bottom)};
    }

    void fill(Rect r, Color c) {
        r = clip(r);
        if (r.width() > 0) for (int y = r.top; y < r.bottom; ++y)
            std::fill_n(pixels + y * width + r.left, r.width(), c);
    }

    template<class Inside> void smooth(Rect r, Color color, Inside inside) {
        r = clip(r);
        for (int y = r.top; y < r.bottom; ++y) for (int x = r.left; x < r.right; ++x) {
            unsigned covered = 0;
            for (int sy = 0; sy < 4; ++sy) for (int sx = 0; sx < 4; ++sx)
                covered += inside(x + (sx + 0.5f) * 0.25f, y + (sy + 0.5f) * 0.25f) ? 1u : 0u;
            if (!covered) continue;
            auto& base = pixels[y * width + x];
            if (covered == 16) { base = color; continue; }
            Color mixed = 0;
            for (int shift : {0, 8, 16})
                mixed |= ((((color >> shift) & 255) * covered + ((base >> shift) & 255) * (16 - covered) + 8) / 16) << shift;
            base = mixed;
        }
    }

    void rounded(Rect r, int radius, Color color) {
        radius = std::min({radius, r.width() / 2, r.height() / 2});
        if (radius <= 0) { fill(r, color); return; }
        fill({r.left + radius, r.top, r.right - radius, r.bottom}, color);
        fill({r.left, r.top + radius, r.left + radius, r.bottom - radius}, color);
        fill({r.right - radius, r.top + radius, r.right, r.bottom - radius}, color);
        for (bool right : {false, true}) for (bool bottom : {false, true}) {
            const int x = right ? r.right - radius : r.left, y = bottom ? r.bottom - radius : r.top;
            const int cx = right ? x : x + radius, cy = bottom ? y : y + radius;
            smooth({x, y, x + radius, y + radius}, color, [&](float sx, float sy) {
                const float dx = sx - cx, dy = sy - cy;
                return dx * dx + dy * dy <= static_cast<float>(radius * radius);
            });
        }
    }

    void check(int x, int y) {
        const float s = static_cast<float>(dpi) / 96.0f;
        const auto onStroke = [](float px, float py, float ax, float ay, float bx, float by) {
            const float dx = bx - ax, dy = by - ay;
            const float t = std::clamp(((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy), 0.f, 1.f);
            const float vx = ax + t * dx - px, vy = ay + t * dy - py;
            return vx * vx + vy * vy <= 0.9f * 0.9f;
        };
        smooth({x - px(8), y - px(7), x + px(8), y + px(7)}, palette.check, [&](float sx, float sy) {
            const float dx = (sx - x) / s, dy = (sy - y) / s;
            return onStroke(dx, dy, -5, 0, -1.5f, 3.5f) || onStroke(dx, dy, -1.5f, 3.5f, 5.5f, -3.5f);
        });
    }

    void paint(HWND hwnd) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        if (dc && pixels) {
            GdiFlush(); // Complete any queued GDI access before touching the DIB bits directly.
            if (nativeBorder) fill({0, 0, width, height}, palette.background);
            else {
                fill({0, 0, width, height}, palette.border);
                fill({1, 1, width - 1, height - 1}, palette.background);
            }
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const auto& row = rows[i];
                const auto& r = items[i];
                const int center = r.top + r.height() / 2;
                if (!row.text) fill({px(12), center, width - px(12), center + 1}, palette.divider);
                else {
                    if (hot == static_cast<int>(i)) rounded(r, px(6), pressed == hot ? palette.pressed : palette.hover);
                    const int x = px(21);
                    if (!row.command) {
                        const int radius = px(4);
                        rounded({x - radius, center - radius, x + radius, center + radius}, radius, palette.active);
                    } else if (row.checked) check(x, center);
                }
            }
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const auto& row = rows[i];
                if (!row.text) continue;
                RECT text{px(38), items[i].top, width - px(16), items[i].bottom};
                SetTextColor(buffer, colorRef(row.selectable() ? palette.text : palette.muted));
                DrawTextW(buffer, row.text, -1, &text, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            }
            const auto& r = paint.rcPaint;
            if (BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, buffer, r.left, r.top, SRCCOPY) &&
                r.left == 0 && r.top == 0 && r.right == width && r.bottom == height) firstFrameDrawn = true;
        }
        EndPaint(hwnd, &paint);
    }

    int hit(Point point) const {
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].selectable() && items[i].contains(point)) return static_cast<int>(i);
        return -1;
    }

    void hover(int next) {
        if (hot == next) return;
        hot = next;
        InvalidateRect(window, nullptr, FALSE);
    }

    void choose(int index) {
        if (closed || index < 0 || !rows[index].selectable()) return;
        selected = rows[index].command;
        closed = true;
    }

    LRESULT handle(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        const Point point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        switch (message) {
        case WM_NCCALCSIZE:
            if (nativeBorder) {
                // A one-pixel non-client frame lets DWM draw the native border and round the window.
                auto& bounds = wParam ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam)->rgrc[0] : *reinterpret_cast<RECT*>(lParam);
                if (bounds.right - bounds.left > 2 && bounds.bottom - bounds.top > 2) InflateRect(&bounds, -1, -1);
            }
            return 0;
        case WM_NCPAINT: if (nativeBorder) return 0; break;
        case WM_NCACTIVATE:
            if (nativeBorder) return DefWindowProcW(hwnd, message, wParam, -1); // Change activation without repainting the frame.
            break;
        case WM_NCHITTEST: return HTCLIENT;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: paint(hwnd); return 0;
        case WM_ACTIVATE: if (LOWORD(wParam) == WA_INACTIVE) cancel(); break;
        case WM_CANCELMODE: case WM_CLOSE: case WM_DISPLAYCHANGE: case WM_DPICHANGED: case WM_DESTROY:
            cancel(); return 0;
        case WM_CAPTURECHANGED: if (reinterpret_cast<HWND>(lParam) != hwnd) cancel(); return 0;
        case WM_MOUSEMOVE:
            mouseInput = true;
            if (!tracking && Rect{0, 0, width, height}.contains(point)) {
                TRACKMOUSEEVENT leave{sizeof(leave), TME_LEAVE, hwnd, 0};
                tracking = !!TrackMouseEvent(&leave);
            }
            hover(hit(point));
            return 0;
        case WM_MOUSELEAVE:
            tracking = false;
            if (mouseInput) hover(-1);
            return 0;
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
            if (!Rect{0, 0, width, height}.contains(point)) { cancel(); return 0; }
            if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN) {
                mouseInput = true;
                pressButton = message;
                pressed = hit(point);
                hover(pressed);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP: case WM_RBUTTONUP: {
            const UINT button = message == WM_LBUTTONUP ? WM_LBUTTONDOWN : WM_RBUTTONDOWN;
            if (pressButton == button) {
                const int index = hit(point);
                if (index == pressed) choose(index);
                pressButton = 0;
                pressed = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_KEYDOWN:
            mouseInput = false;
            switch (wParam) {
            case VK_UP: hover(navigate(rows, hot, Direction::Up)); return 0;
            case VK_DOWN: hover(navigate(rows, hot, Direction::Down)); return 0;
            case VK_HOME: hover(navigate(rows, hot, Direction::Home)); return 0;
            case VK_END: hover(navigate(rows, hot, Direction::End)); return 0;
            case VK_RETURN: case VK_SPACE: choose(hot); return 0;
            case VK_ESCAPE: restoreFocus = true; cancel(); return 0;
            }
            break;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            const auto data = reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(data));
        }
        const auto self = reinterpret_cast<Popup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return self ? self->handle(hwnd, message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
    }

public:
    Popup(const Rows& rows, bool chinese) : rows(rows), chinese(chinese) {}
    ~Popup() {
        if (window && GetCapture() == window) ReleaseCapture();
        if (window) DestroyWindow(window);
        if (buffer) DeleteDC(buffer); // Deselects the bitmap and font before we free them.
        if (bitmap) DeleteObject(bitmap);
        if (font) DeleteObject(font);
        if (dwm) FreeLibrary(dwm);
    }
    Popup(const Popup&) = delete;
    Popup& operator=(const Popup&) = delete;

    void cancel() { closed = true; }
    bool cancelledWithEscape() const { return restoreFocus; }

    UINT show(HWND owner, POINT anchor, bool keyboard, HANDLE stop) noexcept {
        MONITORINFO monitor{sizeof(monitor)};
        if (!GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &monitor)) return 0;
        const auto screen = rect(monitor.rcMonitor);
        constexpr auto className = L"FlashPeek.Hotkey.Menu";
        const auto module = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.style = CS_DROPSHADOW;
        wc.lpfnWndProc = procedure;
        wc.hInstance = module;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = className;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
        window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, className, L"FlashPeek", WS_POPUP | WS_THICKFRAME,
            screen.left + screen.width() / 2, screen.top + screen.height() / 2, 1, 1, owner, nullptr, module, this);
        if (!window) return 0;
        dpi = windowDpi(window);
        buffer = CreateCompatibleDC(nullptr);
        if (!buffer) return 0;
        const int nominalWidth = measureWidth();
        int heightDip = 12;
        for (const auto& row : rows) heightDip += row.height();
        const int nominalHeight = px(heightDip);
        const auto bounds = place({anchor.x, anchor.y}, screen, rect(monitor.rcWork), nominalWidth, nominalHeight, dpi);
        if (!nominalWidth) return 0;

        dwm = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto set = entryPoint<decltype(&DwmSetWindowAttribute)>(dwm, "DwmSetWindowAttribute");
        bool cloaked = false;
        if (set) {
            constexpr BOOL enabled = TRUE;
            constexpr DWORD useImmersiveDarkMode = 20; // DWMWA_USE_IMMERSIVE_DARK_MODE on older SDKs.
            const BOOL dark = palette.dark ? TRUE : FALSE;
            constexpr auto corner = DWMWCP_ROUND;
            const auto border = colorRef(palette.border);
            set(window, DWMWA_TRANSITIONS_FORCEDISABLED, &enabled, sizeof(enabled));
            set(window, useImmersiveDarkMode, &dark, sizeof(dark));
            set(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
            nativeBorder = bounds.width() > 2 && bounds.height() > 2 &&
                SUCCEEDED(set(window, DWMWA_BORDER_COLOR, &border, sizeof(border)));
            cloaked = SUCCEEDED(set(window, DWMWA_CLOAK, &enabled, sizeof(enabled)));
        }
        if (!makeBuffer(bounds, nominalHeight)) return 0;
        if (keyboard) hot = navigate(rows, -1, Direction::Home);
        const auto cancelled = [&] { return closed || WaitForSingleObject(stop, 0) != WAIT_TIMEOUT; };
        if (cancelled() || !SetWindowPos(window, HWND_TOPMOST, bounds.left, bounds.top, bounds.width(), bounds.height(),
            SWP_NOACTIVATE | SWP_FRAMECHANGED) || cancelled()) return 0;

        SetForegroundWindow(owner);
        if (cancelled() || !SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
            SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE) || cancelled() || GetForegroundWindow() != window) return 0;
        // DWM can compose the cloaked window without exposing the unpainted surface.
        if (!RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW) ||
            !firstFrameDrawn || !GdiFlush() || cancelled()) return 0;
        if (cloaked) {
            constexpr BOOL disabled = FALSE;
            if (FAILED(set(window, DWMWA_CLOAK, &disabled, sizeof(disabled))) || cancelled()) return 0;
        }
        SetCapture(window);
        while (!closed && MsgWaitForMultipleObjectsEx(1, &stop, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 + 1) {
            MSG message{};
            if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) continue;
            if (message.message == WM_QUIT) { PostQuitMessage(static_cast<int>(message.wParam)); return 0; }
            DispatchMessageW(&message);
        }
        return WaitForSingleObject(stop, 0) == WAIT_TIMEOUT ? selected : 0;
    }
};
}
