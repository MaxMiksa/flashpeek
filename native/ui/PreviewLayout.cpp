#include "PreviewLayout.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <shellscalingapi.h>

#pragma comment(lib, "shcore.lib")

namespace fp::ui {
namespace {
struct OpeningArea { RECT work; UINT dpi; LONG maxW, maxH, borderW, borderH; };
OpeningArea openingArea(HWND anchor, UINT windowDpi, DWORD style, DWORD exStyle) {
    POINT cursor{};
    if (!anchor) GetCursorPos(&cursor);
    const HMONITOR monitor = anchor ? MonitorFromWindow(anchor, MONITOR_DEFAULTTONEAREST)
                                    : MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info), {}, {}, 0};
    if (!GetMonitorInfoW(monitor, &info))
        info.rcWork = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    UINT dpi = windowDpi ? windowDpi : 96u, monitorDpi = 0, dpiY = 0;
    if (SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &monitorDpi, &dpiY)) && monitorDpi)
        dpi = monitorDpi;
    const RECT work = info.rcWork;
    const LONG maxW = (work.right - work.left) * 4 / 5;
    const LONG maxH = (work.bottom - work.top) * 4 / 5;
    RECT frame{};
    AdjustWindowRectExForDpi(&frame, style, FALSE, exStyle, dpi);
    const LONG borderW = frame.right - frame.left, borderH = frame.bottom - frame.top;
    return {work, dpi, maxW, maxH, borderW, borderH};
}
constexpr float topBar = 42.0f;
constexpr float imageWidth = 1050.0f, imageHeight = 780.0f;
constexpr float minWidth = 280.0f, minHeight = 200.0f;

float bounded(float value, float low, float high) {
    return std::clamp(value, std::min(low, high), high);
}

struct DipSize { float w, h; };
DipSize aspectSize(float ratio, float maxWidth, float maxHeight, float availableW, float availableH,
                   float rail = 0) {
    const float roomW = std::max(1.0f, availableW - rail);
    const float roomH = std::max(1.0f, availableH - topBar);
    // Scale the content, not the frame. On a small work area or with an extreme
    // aspect ratio the outer minimum may add padding, but never stretches content.
    const float cap = std::min({roomH, roomW / ratio, maxHeight, maxWidth / ratio});
    const float target = std::max((minWidth - rail) / ratio, minHeight - topBar);
    const float fit = std::min(std::max(cap, target), std::min(roomH, roomW / ratio));
    return {fit * ratio + rail, fit + topBar};
}

struct Lines {
    std::array<unsigned, 60> widths{};
    size_t count = 0, headings = 0, blocks = 0;
    unsigned longest = 0;
};

Lines sampleLines(std::wstring_view text, size_t bytes, size_t limit, bool markdown) {
    Lines out;
    text = text.substr(0, bytes / sizeof(wchar_t));
    size_t lineStart = 0;
    unsigned width = 0;
    bool inBlock = false;
    wchar_t fence = 0;
    const auto line = [&](size_t end) {
        out.widths[out.count++] = width;
        out.longest = std::max(out.longest, width);
        if (!markdown) return;
        auto prefix = text.substr(lineStart, std::min(end - lineStart, size_t{13}));
        for (unsigned i = 0; i < 3 && prefix.starts_with(L' '); ++i) prefix.remove_prefix(1);
        if (prefix.starts_with(L"```") || prefix.starts_with(L"~~~")) {
            if (!fence) fence = prefix.front();
            else if (fence == prefix.front()) fence = 0;
        } else if (!fence) {
            size_t marks = 0;
            while (marks < prefix.size() && prefix[marks] == L'#') ++marks;
            if (marks && marks <= 6 && marks < prefix.size() && (prefix[marks] == L' ' || prefix[marks] == L'\t'))
                ++out.headings;
            else if (inBlock && (prefix == L"---" || prefix == L"===")) ++out.headings;
        }
        if (width && !inBlock) ++out.blocks;
        inBlock = width != 0;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = text[i];
        if (c == L'\n') {
            line(i);
            if (out.count == limit) return out;
            lineStart = i + 1;
            width = 0;
        } else if (c != L'\r') {
            width += c >= 0x2e80 ? 2u : c == L'\t' ? 4u : 1u;
        }
    }
    line(text.size());
    return out;
}

size_t visualRows(const Lines& lines, float width, float padding, float charWidth) {
    const auto columns = static_cast<unsigned>(std::max(12.0f, (width - padding) / charWidth));
    size_t rows = 0;
    for (size_t i = 0; i < lines.count; ++i)
        rows += 1 + (lines.widths[i] ? (lines.widths[i] - 1) / columns : 0);
    return rows;
}

struct TableSample {
    std::array<size_t, 12> chars{};
    size_t columns = 0, rows = 0;
    void cell(size_t col, size_t length) {
        if (col >= chars.size()) return;
        columns = std::max(columns, col + 1);
        chars[col] = std::max(chars[col], std::min(length, size_t{28}));
    }
    void row(std::span<const std::wstring> data) {
        for (size_t c = 0; c < std::min(data.size(), chars.size()); ++c) cell(c, data[c].size());
    }
};

TableSample delimitedSample(std::wstring_view text, wchar_t delimiter) {
    TableSample sample;
    const auto prefix = text.substr(0, 4096 / sizeof(wchar_t));
    if (prefix.empty()) return sample;
    size_t lines = 0, column = 0, chars = 0;
    bool quoted = false, fieldStart = true;
    for (size_t i = 0; i < prefix.size(); ++i) {
        const auto c = prefix[i];
        if (c == L'"' && (quoted || fieldStart)) {
            if (quoted && i + 1 < prefix.size() && prefix[i + 1] == L'"') { ++chars; ++i; }
            else quoted = !quoted;
            fieldStart = false;
        } else if (!quoted && (c == delimiter || c == L'\n')) {
            sample.cell(column, chars);
            chars = 0;
            fieldStart = true;
            if (c == L'\n') {
                column = 0;
                if (++lines == 21) break;
            } else {
                ++column;
            }
        } else if (c != L'\r') {
            ++chars;
            fieldStart = false;
        }
    }
    if (lines < 21 && (!fieldStart || column != 0)) {
        sample.cell(column, chars);
        ++lines;
    }
    sample.rows = lines ? lines - 1 : 0;
    return sample;
}

DipSize tableSize(const PreviewDocument& doc, const OpeningContent& content, float availableW, float availableH) {
    TableSample sample;
    if (!content.headers.empty() || !content.rows.empty()) {
        sample.row(content.headers);
        sample.rows = content.rows.size();
        for (const auto& row : content.rows.first(std::min(sample.rows, size_t{20}))) sample.row(row);
    } else if (doc.kind == PreviewKind::Table) {
        sample = delimitedSample(doc.textBody, doc.extension == L"tsv" ? L'\t' : L',');
    } else {
        // The opening path can run before a model is available. Don't reopen or
        // enumerate the source just for placement.
        sample.cell(0, std::max(doc.displayName.size(), size_t{16}));
        sample.cell(1, 12);
        sample.cell(2, 18);
        if (doc.kind == PreviewKind::Archive) sample.cell(3, 9);
        const bool tarGzip = doc.displayName.size() >= 7 &&
            _wcsicmp(doc.displayName.c_str() + doc.displayName.size() - 7, L".tar.gz") == 0;
        const bool singleMember = doc.kind == PreviewKind::Archive &&
            (doc.extension == L"bz2" || doc.extension == L"xz" || (doc.extension == L"gz" && !tarGzip));
        sample.rows = singleMember ? 1 : 12;
    }
    float width = 0;
    for (size_t c = 0; c < sample.columns; ++c)
        width += std::clamp(static_cast<float>(sample.chars[c]) * 8.5f + 24.0f, 72.0f, 260.0f);
    return {bounded(width, 520.0f, availableW),
            bounded(topBar + 34.0f + static_cast<float>(std::min(sample.rows, size_t{18})) * 30.0f + 16.0f,
                    260.0f, std::min(680.0f, availableH))};
}

DipSize contentSize(const PreviewDocument& doc, const OpeningContent& content, float availableW, float availableH) {
    const auto ratio = [&](float fallback, uint32_t w = 0, uint32_t h = 0) {
        if (doc.imageWidth && doc.imageHeight) { w = doc.imageWidth; h = doc.imageHeight; }
        return w && h ? static_cast<float>(w) / static_cast<float>(h) : fallback;
    };
    switch (doc.kind) {
    case PreviewKind::Image:
        return doc.imageWidth && doc.imageHeight
            ? aspectSize(ratio(1.0f), std::min(imageWidth, static_cast<float>(doc.imageWidth)),
                         std::min(imageHeight, static_cast<float>(doc.imageHeight)), availableW, availableH)
            : aspectSize(4.0f / 3, 640, 480, availableW, availableH);
    case PreviewKind::Video:
        return aspectSize(ratio(16.0f / 9, doc.mediaWidth, doc.mediaHeight), 860, 484, availableW, availableH);
    case PreviewKind::Pdf:
        return aspectSize(ratio(0.707f), 900, 718, availableW, availableH,
            doc.pdfPageCount > 1 ? std::min(144.0f, availableW / 2) : 0.0f);
    case PreviewKind::Office:
        if (doc.extension == L"xlsx" || doc.extension == L"xls")
            return tableSize(doc, content, availableW, availableH);
        [[fallthrough]];
    case PreviewKind::Markdown:
    case PreviewKind::Notebook: {
        const auto sample = sampleLines(content.markdown.empty() ? std::wstring_view(doc.textBody) : content.markdown,
                                        4096, 40, true);
        const float rail = doc.kind == PreviewKind::Markdown && sample.headings >= 2 ? 228.0f : 0.0f;
        const float natural = std::max(600.0f, 96.0f + 8.0f * static_cast<float>(sample.longest)) + rail;
        const float width = std::min({natural, 960.0f, availableW});
        const auto rows = visualRows(sample, width - rail, 80, 8);
        const float height = topBar + 36.0f + static_cast<float>(rows * 20 + sample.blocks * 8 + sample.headings * 10);
        return {width, bounded(height, 360.0f, std::min(720.0f, availableH))};
    }
    case PreviewKind::Table:
    case PreviewKind::Folder:
    case PreviewKind::Archive:
    case PreviewKind::Sqlite:
        return tableSize(doc, content, availableW, availableH);
    case PreviewKind::Text:
    case PreviewKind::Graphviz: {
        const auto sample = sampleLines(doc.textBody, 8192, 60, false);
        const float natural = 74.0f + 8.0f * static_cast<float>(sample.longest);
        const float width = doc.lineNumbers || doc.kind == PreviewKind::Graphviz
            ? bounded(natural + 40.0f, 820.0f, std::min(920.0f, availableW))
            : bounded(natural, 340.0f, std::min(820.0f, availableW));
        const auto rows = visualRows(sample, width, doc.lineNumbers ? 112.0f : 72.0f, 8);
        return {width, bounded(topBar + 24.0f + static_cast<float>(rows) * 21.0f, 240.0f,
                               std::min(680.0f, availableH))};
    }
    case PreviewKind::Audio: return {560, 360};
    default: return {460, 260};
    }
}
} // namespace

SIZE PreviewLayout::imageTarget(HWND anchor, UINT windowDpi, DWORD style, DWORD exStyle) {
    const auto area = openingArea(anchor, windowDpi, style, exStyle);
    const auto scale = static_cast<float>(area.dpi) / 96.0f;
    return {std::clamp(std::min(area.maxW - area.borderW, std::lround(imageWidth * scale)), 1L, 2048L),
            std::clamp(std::min(area.maxH - area.borderH - std::lround(topBar * scale), std::lround(imageHeight * scale)), 1L, 2048L)};
}

RECT PreviewLayout::openingBounds(HWND anchor, const PreviewDocument& doc, UINT windowDpi,
                                  DWORD style, DWORD exStyle, OpeningContent content) {
    const auto [work, dpi, maxW, maxH, borderW, borderH] = openingArea(anchor, windowDpi, style, exStyle);
    const float scale = static_cast<float>(dpi) / 96.0f;
    const float availableW = static_cast<float>(std::max(1L, maxW - borderW)) / scale;
    const float availableH = static_cast<float>(std::max(1L, maxH - borderH)) / scale;
    const auto [w, h] = contentSize(doc, content, availableW, availableH);
    const LONG width = std::clamp(std::lround(std::clamp(w, std::min(minWidth, availableW), availableW) * scale) +
        borderW, 1L, std::max(1L, maxW));
    const LONG height = std::clamp(std::lround(std::clamp(h, std::min(minHeight, availableH), availableH) * scale) +
        borderH, 1L, std::max(1L, maxH));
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
