#include "TopOverlay.h"
#include <algorithm>
#include <cmath>

namespace fp::ui {
namespace {
float labelWidth(D2DContext& gfx, HFONT font, std::wstring_view value) noexcept {
    if (value.empty()) return 0.0f;
    const auto previous = SelectObject(gfx.dc(), font ? font : GetStockObject(DEFAULT_GUI_FONT));
    SIZE measured{};
    GetTextExtentPoint32W(gfx.dc(), value.data(), static_cast<int>(value.size()), &measured);
    if (previous && previous != HGDI_ERROR) SelectObject(gfx.dc(), previous);
    return static_cast<float>(measured.cx) * gfx.pixelDip();
}

HFONT fontVariant(HFONT base, int pixels, LONG weight) noexcept {
    LOGFONTW style{};
    if (!base || !GetObjectW(base, static_cast<int>(sizeof(style)), &style)) return nullptr;
    style.lfHeight = -pixels;
    style.lfWeight = weight;
    return CreateFontIndirectW(&style);
}

bool drawWithFont(D2DContext& gfx, HFONT font, std::wstring_view label, D2D1_RECT_F bounds,
                  D2D1_COLOR_F ink, bool icon) noexcept {
    if (!font || label.empty() || boxWidth(bounds) <= 0 || boxHeight(bounds) <= 0) return false;
    const auto previous = SelectObject(gfx.dc(), font);
    if (!previous || previous == HGDI_ERROR) return false;
    WORD glyph = 0xffffu;
    const bool available = !icon ||
        (GetGlyphIndicesW(gfx.dc(), label.data(), 1, &glyph, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR &&
            glyph != 0xffffu);
    if (available) {
        auto rect = gfx.pixels(bounds);
        SetTextColor(gfx.dc(), rgb(ink));
        const UINT alignment = icon ? DT_CENTER : DT_LEFT;
        DrawTextW(gfx.dc(), label.data(), static_cast<int>(label.size()), &rect,
                  alignment | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectObject(gfx.dc(), previous);
    return available;
}
// Signed-distance rendering of preview-256.png: four rounded brackets,
// the eye silhouette, and the open pupil ring. No bitmap load or theme tint asset.
void drawLogo(D2DContext& gfx, D2D1_RECT_F box, D2D1_COLOR_F ink, D2D1_COLOR_F surface) noexcept {
    const auto rect = gfx.pixels(box);
    const auto extent = static_cast<float>(std::min(rect.right - rect.left, rect.bottom - rect.top));
    if (extent < 1) return;
    const auto fg = bgra(ink), bg = bgra(surface);
    auto* pixels = gfx.writablePixels();
    const auto right = std::min(rect.right, static_cast<LONG>(gfx.width()));
    const auto bottom = std::min(rect.bottom, static_cast<LONG>(gfx.bandBottom()));
    for (LONG y = std::max(static_cast<LONG>(gfx.bandTop()), rect.top); y < bottom; ++y) {
        for (LONG x = std::max(0L, rect.left); x < right; ++x) {
            const float u = std::abs((static_cast<float>(x - rect.left) + .5f) / extent - .5f);
            const float v = std::abs((static_cast<float>(y - rect.top) + .5f) / extent - .5f);
            // The straight segments meet a rounded elbow, reflected into all four quadrants.
            constexpr float edge = .417f, elbow = .24f, cap = .084f, stroke = .036f;
            const float h = std::hypot(u - std::clamp(u, cap, elbow), v - edge);
            const float w = std::hypot(u - edge, v - std::clamp(v, cap, elbow));
            const float arc = u >= elbow && v >= elbow ?
                std::abs(std::hypot(u - elbow, v - elbow) - (edge - elbow)) : 1.0f;
            const float bracket = std::min({h, w, arc}) - stroke;
            const float eye = (std::hypot(u / .297f, v / .211f) - 1.0f) * .211f;
            const float pupil = std::hypot(u, v);
            const float distance = std::min({bracket, std::max(eye, .110f - pupil), pupil - .055f});
            const auto alpha = static_cast<unsigned>(255 * std::clamp(.5f - distance * extent, 0.0f, 1.0f));
            if (!alpha) continue;
            uint32_t color = 0;
            for (const unsigned shift : {0u, 8u, 16u})
                color |= ((((fg >> shift) & 255u) * alpha + ((bg >> shift) & 255u) * (255u - alpha) +
                           127u) / 255u) << shift;
            pixels[static_cast<size_t>(y - gfx.bandTop()) * gfx.width() + x] = color;
        }
    }
}

}

Action Buttons::hit(D2D1_POINT_2F point) const noexcept {
    for (size_t i = 0; i < count_; ++i)
        if (items_[i].enabled && contains(items_[i].bounds, point)) return items_[i].action;
    return Action::None;
}

Action Buttons::step(Action current, bool backwards) const noexcept {
    if (!count_) return Action::None;
    size_t index = backwards ? 0 : count_ - 1;
    for (size_t i = 0; i < count_; ++i)
        if (items_[i].action == current) { index = i; break; }
    for (size_t i = 0; i < count_; ++i) {
        index = (index + (backwards ? count_ - 1 : 1)) % count_;
        if (items_[index].enabled) return items_[index].action;
    }
    return Action::None;
}

const Button* Buttons::find(Action action) const noexcept {
    for (size_t i = 0; i < count_; ++i)
        if (items_[i].action == action) return &items_[i];
    return nullptr;
}

void Buttons::draw(D2DContext& gfx, const ThemePalette& palette, Action hot, Action pressed, Action focus,
                   const TopOverlay& overlay) const {
    for (size_t i = 0; i < count_; ++i) {
        const auto& button = items_[i];
        if (!gfx.intersectsBand(button.bounds.top, button.bounds.bottom)) continue;
        const bool header = TopOverlay::isAction(button.action);
        const bool pillLabel = button.action == Action::ImageFit || button.action == Action::PdfJump ||
                               button.action == Action::MediaSpeed;
        const auto shape = button.bounds;
        const float radius = header ? gfx.tokens().radius.md : gfx.tokens().radius.sm;
        auto ink = !button.enabled ? palette.mutedForeground
            : button.action == Action::WindowPin && button.active ? palette.accent : palette.foreground;
        if (button.action == Action::MediaPlay) {
            const auto& fill = button.action == hot ? palette.secondaryForeground : palette.accent;
            const float circle = boxHeight(shape) * .5f;
            gfx.rounded(shape, circle, &fill);
            if (button.action == focus) gfx.rounded(shape, circle, nullptr, &palette.ring, 2);
            const float x = (shape.left + shape.right) * .5f, y = (shape.top + shape.bottom) * .5f;
            if (button.active) {
                for (const float offset : {-3.2f, 3.2f})
                    gfx.rounded({x + offset - 1.5f, y - 6, x + offset + 1.5f, y + 6}, 1, &palette.onAccent);
            } else {
                const POINT triangle[]{{gfx.px(x - 4.5f), gfx.px(y - 7)}, {gfx.px(x + 7), gfx.px(y)},
                                       {gfx.px(x - 4.5f), gfx.px(y + 7)}};
                const auto brush = SelectObject(gfx.dc(), GetStockObject(DC_BRUSH));
                const auto pen = SelectObject(gfx.dc(), GetStockObject(NULL_PEN));
                SetDCBrushColor(gfx.dc(), rgb(palette.onAccent));
                Polygon(gfx.dc(), triangle, ARRAYSIZE(triangle));
                SelectObject(gfx.dc(), pen);
                SelectObject(gfx.dc(), brush);
            }
            continue;
        }
        if (!button.glyph && !pillLabel && !button.active && button.enabled)
            gfx.rounded(shape, radius, nullptr, &palette.border);
        if (button.enabled) {
            if (button.action == Action::Close && button.action == hot) {
                const auto& close = button.action == pressed ? palette.closePressed : palette.closeHover;
                gfx.rounded(shape, radius, &close);
                ink = palette.foreground;
            } else if (button.action == pressed && button.action == hot) {
                gfx.rounded(shape, radius, &palette.pressed);
            } else if (button.action == hot || button.active) {
                gfx.rounded(shape, radius, button.active ? &palette.selected : &palette.hover,
                            header && button.active ? &palette.glassEdge : nullptr);
            }
            if (button.action == focus)
                gfx.rounded(shape, radius, nullptr, &palette.ring);
        }
        if (button.glyph && header) overlay.drawActionIcon(gfx, button, ink);
        else if (button.glyph) drawIconLabel(gfx, button.glyph, button.label, button.bounds, ink);
        else drawLabel(gfx, UiFont::Normal, button.label, button.bounds, ink, true);
    }
}

void TopOverlay::releaseDevice() noexcept {
    for (auto& font : actionFonts_) {
        if (font) DeleteObject(font);
        font = nullptr;
    }
    customIconPixels_ = 0;
    current_ = nullptr;
    std::wstring().swap(meta_);
    std::wstring().swap(summary_);
    std::wstring().swap(feedback_);
    invalidateText();
}

void TopOverlay::prepareFonts(D2DContext& gfx) noexcept {
    const int iconPixels = gfx.px(14.0f);
    sharedIconSize_ = iconPixels == gfx.px(tokens_.typography.uiIconSize);
    if (!sharedIconSize_ && iconPixels != customIconPixels_) {
        for (auto font : actionFonts_) if (font) DeleteObject(font);
        const auto preferred = gfx.font(UiFont::Icon);
        const auto legacy = gfx.font(UiFont::LegacyIcon);
        actionFonts_[0] = fontVariant(preferred, iconPixels, FW_NORMAL);
        actionFonts_[1] = legacy != preferred ? fontVariant(legacy, iconPixels, FW_NORMAL) : nullptr;
        customIconPixels_ = iconPixels;
    }
}

void TopOverlay::measureText(D2DContext& gfx, const PreviewDocument& doc, std::wstring_view size,
                             std::wstring_view summary, std::wstring_view feedback) {
    const TextKey key{gfx.dpi(), tokens_.typography.uiTitleSize, tokens_.typography.uiMetaSize};
    if (measuredText_ == key && summary_ == summary && feedback_ == feedback) return;
    summary_ = summary;
    feedback_ = feedback;
    meta_.clear();
    const auto append = [&](std::wstring_view value) {
        if (!value.empty()) { meta_ += L" · "; meta_ += value; }
    };
    if (doc.selectionCount > 1)
        append(std::to_wstring(doc.selectionPosition) + L" / " + std::to_wstring(doc.selectionCount));
    append(size);
    append(summary);
    append(feedback);
    // One pixel of slack keeps the GDI labels from ellipsizing at fractional DPI.
    titleWidth_ = labelWidth(gfx, gfx.font(UiFont::Title), doc.displayName) + gfx.pixelDip();
    metaWidth_ = meta_.empty() ? 0 : labelWidth(gfx, gfx.font(UiFont::Meta), meta_) + gfx.pixelDip();
    measuredText_ = key;
}

void TopOverlay::drawActionIcon(D2DContext& gfx, const Button& button, D2D1_COLOR_F ink) const {
    if (sharedIconSize_) {
        drawIconLabel(gfx, button.glyph, button.label, button.bounds, ink);
        return;
    }
    for (auto font : actionFonts_)
        if (drawWithFont(gfx, font, button.glyph, button.bounds, ink, true)) return;
    drawLabel(gfx, UiFont::Normal, button.label, button.bounds, ink, true);
}

void TopOverlay::arrange(D2DContext& gfx, Buttons& buttons, float width, const PreviewDocument& doc,
                         std::wstring_view size, std::wstring_view summary, EditState edit, bool fullscreen,
                         bool source, bool outlineAvailable,
                         bool outlineVisible, bool svgSource, bool windowPinned, bool pdfThumbs) {
    const bool nav = doc.selectionCount > 1;
    const bool markdown = doc.kind == PreviewKind::Markdown;
    const bool svg = doc.kind == PreviewKind::Image && doc.extension == L"svg";
    const bool pdf = doc.kind == PreviewKind::Pdf;
    const size_t count = (nav ? 7u : 5u) + (markdown || svg || pdf ? 1u : 0u) + (outlineAvailable ? 1u : 0u) +
        (edit.available && !markdown ? 1u : 0u) + (edit.editing ? 2u : 0u);
    const auto& m = tokens_.metrics;
    prepareFonts(gfx);
    measureText(gfx, doc, size, summary, edit.feedback);
    const TopBarKey key{width, std::min(m.topBarHeight, gfx.size().height), gfx.dpi(), m.topBarPadX, m.topBarControlsInset, tokens_.spacing.xs,
                        titleWidth_, metaWidth_, count};
    current_ = &layout_.get(key, [&] { return arrangeTopBar(key); });
    size_t index = 0;
    const auto button = [&](Action action, const wchar_t* en, const wchar_t* zh, const wchar_t* glyph,
                            const wchar_t* fallback, bool enabled = true, bool active = false) {
        const auto rect = current_->buttons[index++];
        if (boxWidth(rect) >= 4 && boxHeight(rect) > 0)
            buttons.add({action, rect, fallback, doc.zh ? zh : en, glyph, enabled, active});
    };
    if (edit.available && !markdown)
        button(Action::Edit, edit.editing ? L"Finish editing" : L"Edit text (Ctrl+E)",
               edit.editing ? L"完成编辑" : L"编辑文本 (Ctrl+E)", L"\uE70F", L"✎", true, edit.editing);
    if (edit.editing) {
        button(Action::Save, L"Save (Ctrl+S)", L"保存 (Ctrl+S)", L"\uE74E", L"✓", edit.canSave, edit.dirty);
        button(Action::Discard, L"Cancel editing", L"取消编辑", L"\uE711", L"×");
    }
    if (outlineAvailable) {
        button(Action::Outline, outlineVisible ? L"Hide outline" : L"Show outline",
               outlineVisible ? L"隐藏大纲" : L"显示大纲", L"\uE8FD", L"≡", true, outlineVisible);
    }
    if (markdown) {
        button(Action::MarkdownMode, source ? L"Preview Markdown" : doc.editable ? L"Edit source" : L"View source",
               source ? L"预览 Markdown" : doc.editable ? L"编辑源文本" : L"查看源文本",
               source ? L"\uE890" : L"\uE70F", L"¶", true, source);
    }
    if (svg) {
        button(Action::SvgMode, svgSource ? L"Preview SVG (Ctrl+E)" : L"View SVG source (Ctrl+E)",
            svgSource ? L"预览 SVG (Ctrl+E)" : L"查看 SVG 源码 (Ctrl+E)",
            svgSource ? L"\uE890" : L"\uE943", L"<>", true, svgSource);
    }
    if (pdf) {
        button(Action::PdfThumbs, pdfThumbs ? L"Hide thumbnails" : L"Show thumbnails",
               pdfThumbs ? L"隐藏缩略图" : L"显示缩略图", L"\uE8A9", L"▤", true, pdfThumbs);
    }
    if (nav) {
        button(Action::Previous, L"Previous (Alt+←)", L"上一项 (Alt+←)", L"\uE72B", L"←");
        button(Action::Next, L"Next (Alt+→)", L"下一项 (Alt+→)", L"\uE72A", L"→");
    }
    button(Action::WindowPin, windowPinned ? L"Unpin window (Ctrl+Shift+T)" : L"Keep on top (Ctrl+Shift+T)",
           windowPinned ? L"取消置顶 (Ctrl+Shift+T)" : L"窗口置顶 (Ctrl+Shift+T)",
           L"\uE840", L"↑", true, windowPinned);
    button(Action::Open, L"Open file", L"打开文件", L"\uE8A7", L"↗", doc.openable);
    button(Action::Locate, L"Show in Explorer", L"在资源管理器中显示", L"\uE838", L"◎", doc.locatable);
    button(Action::Fullscreen, fullscreen ? L"Exit fullscreen (Alt+Enter)" : L"Fullscreen (Alt+Enter)",
           fullscreen ? L"退出全屏 (Alt+Enter)" : L"全屏 (Alt+Enter)", fullscreen ? L"\uE73F" : L"\uE740", L"□");
    button(Action::Close, L"Close (Esc)", L"关闭 (Esc)", L"\uE8BB", L"×");
}

void TopOverlay::draw(D2DContext& gfx, const ThemePalette& palette, float width,
                      const PreviewDocument& doc) const {
    const float height = std::min(tokens_.metrics.topBarHeight, gfx.size().height);
    if (!gfx.intersectsBand(0, height)) return;
    auto surface = palette.glassTop;
    surface.a = 1.0f;
    gfx.fill({0, 0, width, height}, surface);
    gfx.fill({0, height - gfx.pixelDip(), width, height}, palette.glassEdge);
    if (!current_) return;
    const auto& layout = *current_;
    if (boxWidth(layout.logo) > 0) drawLogo(gfx, layout.logo, palette.foreground, surface);
    if (boxWidth(layout.divider) > 0) {
        auto ink = palette.mutedForeground;
        ink.a *= tokens_.elevation.glassDividerAlpha;
        gfx.rounded(layout.divider, 0, &ink);
    }
    drawLabel(gfx, UiFont::Title, doc.displayName, layout.title, palette.foreground);
    drawLabel(gfx, UiFont::Meta, meta_, layout.meta, palette.mutedForeground);
}

void TopOverlay::drawTip(D2DContext& gfx, const ThemePalette& palette, float width, const Button& button) const {
    if (width <= 12.0f || !*button.tip) return;
    const float extent = std::min(width - 12.0f, labelWidth(gfx, gfx.font(UiFont::Normal), button.tip) + 22.0f);
    const float center = (button.bounds.left + button.bounds.right) * 0.5f;
    const float left = std::clamp(center - extent * 0.5f, 6.0f, std::max(6.0f, width - extent - 6.0f));
    const float height = tokens_.metrics.topBarHeight;
    const D2D1_RECT_F rect{left, height + 6, left + extent, height + 34};
    gfx.rounded(rect, tokens_.radius.md, &palette.noticeSurface, &palette.border);
    drawLabel(gfx, UiFont::Normal, button.tip, {rect.left + 5, rect.top, rect.right - 5, rect.bottom},
              palette.foreground, true);
}

bool TopOverlay::isAction(Action action) noexcept {
    return (action >= Action::Previous && action <= Action::Close) ||
        action == Action::Outline || action == Action::MarkdownMode || action == Action::SvgMode ||
        action == Action::WindowPin || action == Action::PdfThumbs ||
        action == Action::Edit || action == Action::Save || action == Action::Discard;
}

}  // namespace fp::ui
