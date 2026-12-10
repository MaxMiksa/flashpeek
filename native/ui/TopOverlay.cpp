#include "TopOverlay.h"
#include <algorithm>
#include <cwchar>

#pragma comment(lib, "advapi32.lib")

namespace fp::ui {
namespace {
constexpr wchar_t settingsKey[] = L"Software\\FlashPeek\\NativePreview";
constexpr wchar_t pinKey[] = L"OverlayPinned";
constexpr wchar_t wordmark[] = L"FlashPeek";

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
                   const TopOverlay& overlay, float overlayAlpha) const {
    for (size_t i = 0; i < count_; ++i) {
        const auto& button = items_[i];
        const bool header = TopOverlay::isAction(button.action);
        const bool pillLabel = button.action == Action::ImageFit || button.action == Action::PdfJump ||
                               button.action == Action::MediaSpeed;
        if (header && overlayAlpha <= 0.0f) continue;
        const auto shape = button.bounds;
        D2DContext::ScopedAlpha fade(gfx, button.bounds, header ? overlayAlpha : 1.0f);
        const float radius = header ? gfx.tokens().radius.md : gfx.tokens().radius.sm;
        auto ink = !button.enabled ? palette.mutedForeground
            : button.action == Action::WindowPin && button.active ? palette.accent : palette.foreground;
        if (!button.glyph && !pillLabel && !button.active && button.enabled)
            gfx.rounded(shape, radius, nullptr, &palette.border);
        if (button.enabled) {
            if (button.action == Action::Close && button.action == hot) {
                const auto& close = button.action == pressed ? palette.closePressed : palette.closeHover;
                gfx.rounded(shape, radius, &close);
                ink = palette.onAccent;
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

bool TopOverlay::visible(float clientHeight, D2D1_POINT_2F pointer, bool inside, bool buttonsFocused) const noexcept {
    return alwaysShow_ || buttonsFocused || (inside && pointer.y >= 0.0f &&
           pointer.y <= std::max(tokens_.metrics.topBarHeight, clientHeight * 0.25f));
}

void TopOverlay::releaseDevice() noexcept {
    if (brandFont_) DeleteObject(brandFont_);
    brandFont_ = nullptr;
    for (auto& font : actionFonts_) {
        if (font) DeleteObject(font);
        font = nullptr;
    }
    brandPixels_ = customIconPixels_ = 0;
    current_ = nullptr;
    invalidateText();
}

void TopOverlay::prepareFonts(D2DContext& gfx) noexcept {
    const int brandPixels = gfx.px(tokens_.typography.uiTitleSize);
    if (brandPixels_ != brandPixels) {
        if (brandFont_) DeleteObject(brandFont_);
        brandFont_ = fontVariant(gfx.font(UiFont::Title), brandPixels, FW_BOLD);
        brandPixels_ = brandPixels;
    }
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

void TopOverlay::measureText(D2DContext& gfx, const PreviewDocument& doc, std::wstring_view size) noexcept {
    const TextKey key{gfx.dpi(), tokens_.typography.uiTitleSize, tokens_.typography.uiMetaSize};
    if (measuredText_ == key) return;
    measuredText_ = key;
    // humanSize uses a 48-character formatting buffer; leave room for selection counts as well.
    const int length = static_cast<int>(std::min<size_t>(size.size(), 48));
    const wchar_t* value = length ? size.data() : L"";
    int written = 0;
    if (doc.selectionCount > 1)
        written = swprintf_s(meta_.data(), meta_.size(), L" · %d / %d%ls%.*ls",
            doc.selectionPosition, doc.selectionCount, length ? L" · " : L"", length, value);
    else if (length)
        written = swprintf_s(meta_.data(), meta_.size(), L" · %.*ls", length, value);
    metaLength_ = written > 0 ? static_cast<size_t>(written) : 0;
    const auto titleFont = gfx.font(UiFont::Title);
    // One pixel of slack keeps the GDI labels from ellipsizing at fractional DPI.
    brandWidth_ = labelWidth(gfx, brandFont_ ? brandFont_ : titleFont, wordmark) + gfx.pixelDip();
    titleWidth_ = labelWidth(gfx, titleFont, doc.displayName) + gfx.pixelDip();
    metaWidth_ = metaLength_ ?
        labelWidth(gfx, gfx.font(UiFont::Meta), {meta_.data(), metaLength_}) + gfx.pixelDip() : 0;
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
                         std::wstring_view size, bool fullscreen, bool source, bool outlineAvailable,
                         bool outlineVisible, bool svgSource, bool windowPinned, bool pdfThumbs) {
    const bool nav = doc.selectionCount > 1;
    const bool markdown = doc.kind == PreviewKind::Markdown;
    const bool svg = doc.kind == PreviewKind::Image && doc.extension == L"svg";
    const bool pdf = doc.kind == PreviewKind::Pdf;
    const size_t count = (nav ? 7u : 5u) + (markdown || svg || pdf ? 1u : 0u) + (outlineAvailable ? 1u : 0u);
    const auto& m = tokens_.metrics;
    prepareFonts(gfx);
    measureText(gfx, doc, size);
    const TopBarKey key{width, m.topBarHeight, gfx.dpi(), m.topBarPadX, m.topBarControlsInset, tokens_.spacing.xs,
                        brandWidth_, titleWidth_, metaWidth_, count};
    current_ = &layout_.get(key, [&] { return arrangeTopBar(key); });
    size_t index = 0;
    const auto button = [&](Action action, const wchar_t* en, const wchar_t* zh, const wchar_t* glyph,
                            const wchar_t* fallback, bool enabled = true, bool active = false) {
        const auto rect = current_->buttons[index++];
        if (boxWidth(rect) >= 4 && boxHeight(rect) > 0)
            buttons.add({action, rect, fallback, doc.zh ? zh : en, glyph, enabled, active});
    };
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
                      const PreviewDocument& doc, float alpha) const {
    if (alpha <= 0.0f || !current_) return;
    const float height = tokens_.metrics.topBarHeight;
    D2DContext::ScopedAlpha fade(gfx, {0, 0, width, height}, alpha);
    // The gradient composites its edge only onto the bottom device-pixel row.
    gfx.gradient(width, height, palette.glassTop, palette.glassBottom, palette.glassEdge);
    const auto& layout = *current_;
    if (boxWidth(layout.badge) > 0) {
        gfx.rounded(layout.badge, tokens_.metrics.brandBadgeRadius, &palette.brandAccent, &palette.glassEdge);
        drawIconLabel(gfx, L"\uE945", L"⚡", layout.badge, palette.onAccent);
    }
    if (boxWidth(layout.brand) > 0 &&
        !drawWithFont(gfx, brandFont_, wordmark, layout.brand, palette.foreground, false))
        drawLabel(gfx, UiFont::Title, wordmark, layout.brand, palette.foreground);
    if (boxWidth(layout.divider) > 0) {
        auto ink = palette.mutedForeground;
        ink.a *= tokens_.elevation.glassDividerAlpha;
        gfx.rounded(layout.divider, 0, &ink);
    }
    drawLabel(gfx, UiFont::Title, doc.displayName, layout.title, palette.foreground);
    drawLabel(gfx, UiFont::Meta, {meta_.data(), metaLength_}, layout.meta, palette.mutedForeground);
}

void TopOverlay::drawTip(D2DContext& gfx, const ThemePalette& palette, float width, const Button& button,
                         float alpha) const {
    if (alpha <= 0.0f || width <= 12.0f || !*button.tip) return;
    const float extent = std::min(width - 12.0f, labelWidth(gfx, gfx.font(UiFont::Normal), button.tip) + 22.0f);
    const float center = (button.bounds.left + button.bounds.right) * 0.5f;
    const float left = std::clamp(center - extent * 0.5f, 6.0f, std::max(6.0f, width - extent - 6.0f));
    const float height = tokens_.metrics.topBarHeight;
    const D2D1_RECT_F rect{left, height + 6, left + extent, height + 34};
    D2DContext::ScopedAlpha fade(gfx, rect, alpha);
    gfx.rounded(rect, tokens_.radius.md, &palette.noticeSurface, &palette.border);
    drawLabel(gfx, UiFont::Normal, button.tip, {rect.left + 5, rect.top, rect.right - 5, rect.bottom},
              palette.foreground, true);
}

bool TopOverlay::isAction(Action action) noexcept {
    return (action >= Action::Previous && action <= Action::Close) ||
        action == Action::Outline || action == Action::MarkdownMode || action == Action::SvgMode ||
        action == Action::WindowPin || action == Action::PdfThumbs;
}

void TopOverlay::readPreference() noexcept {
    DWORD value = 0, bytes = sizeof(value);
    alwaysShow_ = RegGetValueW(HKEY_CURRENT_USER, settingsKey, pinKey, RRF_RT_REG_DWORD, nullptr,
                              &value, &bytes) == ERROR_SUCCESS && value != 0;
}

void TopOverlay::toggleAutoHide() noexcept {
    alwaysShow_ = !alwaysShow_;
    const DWORD value = alwaysShow_ ? 1u : 0u;
    RegSetKeyValueW(HKEY_CURRENT_USER, settingsKey, pinKey, REG_DWORD, &value, sizeof(value));
}
}  // namespace fp::ui
