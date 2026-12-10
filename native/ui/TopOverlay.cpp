#include "TopOverlay.h"
#include "../core/YogaLayout.h"
#include <algorithm>

#pragma comment(lib, "advapi32.lib")

namespace fp::ui {
namespace {
constexpr wchar_t settingsKey[] = L"Software\\FlashPeek\\NativePreview";
constexpr wchar_t pinKey[] = L"OverlayPinned";

float labelWidth(D2DContext& gfx, UiFont font, std::wstring_view value) {
    if (value.empty()) return 0.0f;
    gfx.selectFont(gfx.font(font));
    SIZE measured{};
    if (!GetTextExtentPoint32W(gfx.dc(), value.data(), static_cast<int>(value.size()), &measured)) return 0.0f;
    return static_cast<float>(measured.cx) * gfx.pixelDip();
}

void divider(D2DContext& gfx, float x, const ThemePalette& palette) {
    auto ink = palette.mutedForeground;
    ink.a *= design_tokens::elevation.glassDividerAlpha;
    gfx.rounded({x, 14, x + gfx.pixelDip(), 34}, 0, &ink);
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
                   float overlayAlpha) const {
    for (size_t i = 0; i < count_; ++i) {
        const auto& button = items_[i];
        const bool header = TopOverlay::isAction(button.action);
        const bool pillLabel = button.action == Action::ImageFit || button.action == Action::PdfJump ||
                               button.action == Action::MediaSpeed;
        if (header && overlayAlpha <= 0.0f) continue;
        auto shape = button.bounds;
        if (header) {
            shape.left += 2;
            shape.right -= 2;
            const float inset = std::min(gfx.tokens().spacing.sm, boxHeight(shape) * .25f);
            shape.top += inset;
            shape.bottom -= inset;
        }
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
        if (button.glyph) drawIconLabel(gfx, button.glyph, button.label, button.bounds, ink);
        else drawLabel(gfx, UiFont::Normal, button.label, button.bounds, ink, true);
    }
}

bool TopOverlay::visible(float clientHeight, D2D1_POINT_2F pointer, bool inside, bool buttonsFocused) const noexcept {
    return pinned_ || buttonsFocused || (inside && pointer.y >= 0.0f &&
           pointer.y <= std::max(tokens_.metrics.topBarHeight, clientHeight * 0.25f));
}

void TopOverlay::arrange(D2DContext& gfx, Buttons& buttons, float width, const PreviewDocument& doc,
                         std::wstring_view size, bool fullscreen, bool source, bool outlineAvailable,
                         bool outlineVisible, bool svgSource, bool windowPinned, bool pdfThumbs) {
    const bool nav = doc.selectionCount > 1;
    const bool markdown = doc.kind == PreviewKind::Markdown;
    const bool svg = doc.kind == PreviewKind::Image && doc.extension == L"svg";
    const bool pdf = doc.kind == PreviewKind::Pdf;
    const size_t count = (nav ? 8u : 6u) + (markdown || svg || pdf ? 1u : 0u) + (outlineAvailable ? 1u : 0u);
    const auto& m = tokens_.metrics;
    const Key key{width, m.topBarHeight, gfx.dpi(), m.topBarPadX, m.topBarControlsInset, tokens_.spacing.xxs,
                  count, !size.empty() || nav};
    current_ = &layout_.get(key, [&] {
        Layout laidOut{};
        if (width <= 0 || key.height <= 0) return laidOut;
        const float usable = width - std::min(key.padX, width * .1f) - std::min(key.rightPad, width * .1f);
        const float gap = std::min(key.gap, usable / static_cast<float>(count * 3));
        const float controlsWidth = std::min(38.0f * static_cast<float>(count) + gap * static_cast<float>(count - 1),
                                             usable - std::min(64.0f, usable * .20f));
        const float titleRoom = usable - controlsWidth - gap;
        const float titleGap = std::min(8.0f, gap + 4.0f);
        FlexTree tree(key.dpi);
        const auto root = tree.root().row().padding(std::min(key.padX, width * .1f), 0,
            std::min(key.rightPad, width * .1f), 0).gap(gap);
        const auto identity = root.child().row().flexGrow(1).minWidth(0).alignItems(YGAlignCenter).gap(titleGap);
        const auto badge = identity.child().width(titleRoom >= 54 ? 22.0f : 0.0f).height(std::min(key.height, 22.0f));
        // A zero-width optional item must not reserve a gap.
        if (titleRoom < 54) badge.absolute(0, 0, YGUndefined, YGUndefined);
        const auto brand = identity.child().width(titleRoom >= 270 ? 68.0f : 0.0f).height(key.height);
        if (titleRoom < 270) brand.absolute(0, 0, YGUndefined, YGUndefined);
        const auto title = identity.child().width(120).flexGrow(1).flexShrink(1).minWidth(0).height(key.height);
        const auto meta = identity.child().width(key.meta && titleRoom >= 160 ? 110.0f : 0.0f)
            .flexShrink(1).minWidth(0).height(key.height);
        if (!key.meta || titleRoom < 160) meta.absolute(0, 0, YGUndefined, YGUndefined);
        const auto strip = root.child().row().width(controlsWidth).gap(gap);
        std::array<std::optional<NodeId>, 10> ids;
        for (size_t i = 0; i < count; ++i)
            ids[i] = strip.child().width(0).flexGrow(1).minWidth(0).id();
        tree.compute(width, key.height);
        laidOut.badge = tree.rect(badge.id());
        laidOut.brand = tree.rect(brand.id());
        laidOut.title = tree.rect(title.id());
        laidOut.meta = tree.rect(meta.id());
        for (size_t i = 0; i < count; ++i) laidOut.buttons[i] = tree.rect(*ids[i]);
        return laidOut;
    });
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
    button(Action::Pin, pinned_ ? L"Unpin toolbar" : L"Pin toolbar", pinned_ ? L"取消固定工具栏" : L"固定工具栏",
           pinned_ ? L"\uE77A" : L"\uE718", pinned_ ? L"•" : L"○", true, pinned_);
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
                      const PreviewDocument& doc, std::wstring_view size, float alpha) const {
    if (alpha <= 0.0f || !current_) return;
    const float height = tokens_.metrics.topBarHeight;
    D2DContext::ScopedAlpha fade(gfx, {0, 0, width, height}, alpha);
    gfx.gradient(width, height, palette.glassTop, palette.glassBottom, palette.glassEdge);
    const auto& layout = *current_;
    if (boxWidth(layout.badge) > 0) {
        gfx.rounded(layout.badge, tokens_.metrics.brandBadgeRadius, &palette.brandAccent, &palette.glassEdge);
        drawIconLabel(gfx, L"\uE945", L"⚡", layout.badge, palette.onAccent);
    }
    if (boxWidth(layout.brand) > 0)
        drawLabel(gfx, UiFont::Title, L"FlashPeek", layout.brand, palette.foreground);
    drawLabel(gfx, UiFont::Title, doc.displayName, layout.title, palette.foreground);
    if (boxWidth(layout.meta) > 0) {
        std::wstring detail;
        if (doc.selectionCount > 1) {
            detail = std::to_wstring(doc.selectionPosition) + L" / " + std::to_wstring(doc.selectionCount);
            if (!size.empty()) detail += L" · ";
        }
        detail.append(size);
        drawLabel(gfx, UiFont::Meta, detail, layout.meta, palette.secondaryForeground);
    }
    if (boxWidth(layout.title) > 0 && boxWidth(layout.brand) > 0) {
        auto ink = palette.mutedForeground;
        ink.a *= tokens_.elevation.glassDividerAlpha;
        const float x = (layout.brand.right + layout.title.left) * .5f;
        gfx.fill({x, height * .3f, x + gfx.pixelDip(), height * .7f}, ink);
    }
}

void TopOverlay::drawTip(D2DContext& gfx, const ThemePalette& palette, float width, const Button& button,
                         float alpha) const {
    if (alpha <= 0.0f || width <= 12.0f || !*button.tip) return;
    const float extent = std::min(width - 12.0f, labelWidth(gfx, UiFont::Normal, button.tip) + 22.0f);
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
    pinned_ = RegGetValueW(HKEY_CURRENT_USER, settingsKey, pinKey, RRF_RT_REG_DWORD, nullptr,
                           &value, &bytes) == ERROR_SUCCESS && value != 0;
}

void TopOverlay::togglePin() noexcept {
    pinned_ = !pinned_;
    const DWORD value = pinned_ ? 1u : 0u;
    RegSetKeyValueW(HKEY_CURRENT_USER, settingsKey, pinKey, REG_DWORD, &value, sizeof(value));
}
}  // namespace fp::ui
