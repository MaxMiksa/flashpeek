#include "PreviewLayout.h"
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <shellscalingapi.h>

#pragma comment(lib, "shcore.lib")

namespace fp::ui {
namespace {
struct OpeningArea { RECT work; UINT dpi; LONG maxW, maxH, borderW, borderH; };
OpeningArea openingArea(HWND anchor, UINT windowDpi, DWORD style, DWORD exStyle) {
    POINT cursor{};
    GetCursorPos(&cursor);
    const HMONITOR monitor = anchor ? MonitorFromWindow(anchor, MONITOR_DEFAULTTONEAREST)
                                    : MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info), {}, {}, 0};
    if (!GetMonitorInfoW(monitor, &info))
        info.rcWork = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    UINT dpi = windowDpi ? windowDpi : 96u, dpiY = dpi;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi, &dpiY);
    const RECT work = info.rcWork;
    const LONG maxW = (work.right - work.left) * 4 / 5;
    const LONG maxH = (work.bottom - work.top) * 4 / 5;
    RECT frame{};
    AdjustWindowRectExForDpi(&frame, style, FALSE, exStyle, dpi);
    const LONG borderW = frame.right - frame.left, borderH = frame.bottom - frame.top;
    return {work, dpi, maxW, maxH, borderW, borderH};
}
constexpr float imageWidth = 1050.0f, imageHeight = 780.0f;
} // namespace

SIZE PreviewLayout::imageTarget(HWND anchor, UINT windowDpi, DWORD style, DWORD exStyle) {
    const auto area = openingArea(anchor, windowDpi, style, exStyle);
    const auto scale = static_cast<float>(area.dpi) / 96.0f;
    return {std::clamp(std::min(area.maxW - area.borderW, std::lround(imageWidth * scale)), 1L, 2048L),
            std::clamp(std::min(area.maxH - area.borderH, std::lround(imageHeight * scale)), 1L, 2048L)};
}

RECT PreviewLayout::openingBounds(HWND anchor, const PreviewDocument& doc, UINT windowDpi,
                                  DWORD style, DWORD exStyle) {
    const auto [work, dpi, maxW, maxH, borderW, borderH] = openingArea(anchor, windowDpi, style, exStyle);
    const float scale = static_cast<float>(dpi) / 96.0f;
    const float availableW = static_cast<float>(std::max(1L, maxW - borderW)) / scale;
    const float availableH = static_cast<float>(std::max(1L, maxH - borderH)) / scale;
    float w = 432.0f, h = 240.0f;
    if (doc.kind == PreviewKind::Image) {
        if (doc.imageWidth && doc.imageHeight) {
            const float iw = static_cast<float>(doc.imageWidth), ih = static_cast<float>(doc.imageHeight);
            const float fit = std::min({1.0f, std::min(imageWidth, availableW) / iw,
                                       std::min(imageHeight, availableH) / ih});
            w = iw * fit;
            h = ih * fit;
        } else {
            w = 640.0f;
            h = 480.0f;
        }
    } else if (doc.kind == PreviewKind::Notebook || (doc.kind == PreviewKind::Office && doc.extension != L"xlsx")) {
        w = 850; h = 600;
    } else if (doc.kind == PreviewKind::Markdown) {
        w = 800; h = doc.textBody.size() < 800 ? 390.0f : 670.0f;
    } else if (doc.kind == PreviewKind::Table || doc.kind == PreviewKind::Folder ||
               doc.kind == PreviewKind::Archive || doc.kind == PreviewKind::Sqlite || doc.kind == PreviewKind::Office) {
        w = doc.kind == PreviewKind::Archive ? 770.0f : 740.0f; h = 500;
    } else if (doc.kind == PreviewKind::Pdf) {
        w = 810; h = 760;
    } else if (doc.kind == PreviewKind::Video) {
        w = 850; h = 535;
    } else if (doc.kind == PreviewKind::Audio) {
        w = 490; h = 225;
    } else if (doc.kind == PreviewKind::Graphviz) {
        w = 720; h = 410;
    } else if (doc.kind == PreviewKind::Text) {
        size_t longest = 0, length = 0;
        constexpr size_t sampleLimit = 65536;
        const auto sample = std::wstring_view(doc.textBody).substr(0, sampleLimit);
        for (const wchar_t c : sample) {
            if (c == L'\n') { longest = std::max(longest, length); length = 0; }
            else length += c >= 0x2e80 ? 2u : (c == L'\t' ? 4u : 1u);
        }
        longest = std::max(longest, length);
        // Extra lines require height or scrolling, not a wider surface when
        // the entire document has short lines.
        if (doc.lineNumbers || longest > 70)
            w = doc.lineNumbers ? 820.0f : 760.0f;
        else
            w = std::max(340.0f, 74.0f + 8.0f * static_cast<float>(longest));
        const auto columns = static_cast<size_t>(std::max(12.0f, (std::min(w, availableW) - 72.0f) / 8.0f));
        size_t rows = 1;
        length = 0;
        for (const wchar_t c : sample) {
            if (c == L'\n') { rows += 1 + length / columns; length = 0; }
            else length += c >= 0x2e80 ? 2u : (c == L'\t' ? 4u : 1u);
        }
        rows += length / columns;
        h = 58.0f + 21.0f * static_cast<float>(rows);
        // Start with about 30 visible rows rather than allocating a
        // near-fullscreen backbuffer for a file that will scroll either way.
        constexpr float readingHeight = 670.0f;
        if (sample.size() != doc.textBody.size() || doc.textPaging) h = readingHeight;
        else h = std::min(h, readingHeight);
        if (doc.editable && !doc.readOnly) h += 38.0f;
    }
    // The cap wins on work areas too small to accommodate the normal minimum.
    const LONG width = std::min(maxW, std::max<LONG>(MulDiv(280, static_cast<int>(dpi), 96),
        static_cast<LONG>(std::lround(w * scale)) + borderW));
    const LONG height = std::min(maxH, std::max<LONG>(MulDiv(200, static_cast<int>(dpi), 96),
        static_cast<LONG>(std::lround(h * scale)) + borderH));
    const LONG x = work.left + (work.right - work.left - width) / 2;
    const LONG y = work.top + (work.bottom - work.top - height) / 2;
    return {x, y, x + width, y + height};
}

RECT PreviewLayout::fullscreenBounds(HWND window) {
    MONITORINFO info{sizeof(info), {}, {}, 0};
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info);
    return info.rcMonitor;
}

std::wstring humanSize(uint64_t size, bool zh) {
    if (size < 1024) return std::to_wstring(size) + (zh ? L" 字节" : L" B");
    const wchar_t* units[]{L"KiB", L"MiB", L"GiB", L"TiB", L"PiB", L"EiB"};
    double value = static_cast<double>(size) / 1024.0;
    size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < ARRAYSIZE(units)) { value /= 1024.0; ++unit; }
    wchar_t label[48]{};
    swprintf_s(label, L"%.1f %s", value, units[unit]);
    return label;
}
}  // namespace fp::ui
