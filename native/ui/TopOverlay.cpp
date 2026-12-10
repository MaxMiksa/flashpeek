#include "TopOverlay.h"
#include <algorithm>

#pragma comment(lib, "advapi32.lib")

namespace fp::ui {
namespace {
constexpr wchar_t settingsKey[] = L"Software\\FlashPeek\\NativePreview";
constexpr wchar_t pinKey[] = L"OverlayPinned";
constexpr float headerMargin = design_tokens::metrics.topBarControlsInset;
constexpr float groupGap = design_tokens::spacing.sm;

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
        const bool header = button.bounds.top == 0.0f && button.bounds.bottom == TopOverlay::height &&
                            TopOverlay::isAction(button.action);
        const bool pillLabel = button.action == Action::ImageFit || button.action == Action::PdfJump ||
                               button.action == Action::MediaSpeed;
        if (header && overlayAlpha <= 0.0f) continue;
        auto shape = button.bounds;
        if (header) {
            shape.left += 2;
            shape.right -= 2;
            shape.top += 7;
            shape.bottom -= 7;
        }
        D2DContext::ScopedAlpha fade(gfx, button.bounds, header ? overlayAlpha : 1.0f);
        const float radius = header ? design_tokens::radius.md : design_tokens::radius.sm;
        auto ink = !button.enabled ? palette.mutedForeground
            : button.action == Action::WindowPin && button.active ? palette.accent : palette.foreground;
        if (!button.glyph && !pillLabel && !button.active && button.enabled)
            gfx.rounded(shape, radius, nullptr, &palette.border);
        if (button.enabled) {
            if (button.action == Action::Close && button.action == hot) {
                const auto close = button.action == pressed ? rgba(0xa6, 0x18, 0x2d) : rgba(0xc4, 0x2b, 0x42);
                gfx.rounded(shape, radius, &close);
                ink = rgba(0xff, 0xff, 0xff);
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
           pointer.y <= std::max(height, clientHeight * 0.25f));
}

void TopOverlay::arrange(Buttons& buttons, float width, const PreviewDocument& doc, bool fullscreen,
                         bool source, bool outlineAvailable, bool outlineVisible, bool svgSource,
                         bool windowPinned, bool pdfThumbs) {
    const bool nav = doc.selectionCount > 1;
    const bool markdown = doc.kind == PreviewKind::Markdown;
    const bool svg = doc.kind == PreviewKind::Image && doc.extension == L"svg";
    const bool pdf = doc.kind == PreviewKind::Pdf;
    const bool fileControls = markdown || svg || pdf || outlineAvailable;
    const float count = (nav ? 8.0f : 6.0f) + (markdown || svg || pdf ? 1.0f : 0.0f) +
                        (outlineAvailable ? 1.0f : 0.0f);
    const float gaps = groupGap * (1.0f + (fileControls ? 1.0f : 0.0f) + (nav ? 1.0f : 0.0f));
    const float step = std::clamp((width - headerMargin - gaps - 60.0f) / count, 1.0f, 39.0f);
    controlsLeft_ = width - headerMargin - gaps - step * count;
    float x = controlsLeft_;
    separators_.fill(0.0f);
    size_t groups = 0;
    const auto divide = [&] {
        separators_[groups++] = x + groupGap * 0.5f;
        x += groupGap;
    };
    const auto button = [&](Action action, const wchar_t* en, const wchar_t* zh, const wchar_t* glyph,
                            const wchar_t* fallback, bool enabled = true, bool active = false) {
        if (step >= 4.0f)
            buttons.add({action, {x, 0.0f, x + step, height}, fallback, doc.zh ? zh : en, glyph, enabled, active});
        x += step;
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
    if (fileControls) divide();
    if (nav) {
        button(Action::Previous, L"Previous (Alt+←)", L"上一项 (Alt+←)", L"\uE72B", L"←");
        button(Action::Next, L"Next (Alt+→)", L"下一项 (Alt+→)", L"\uE72A", L"→");
        divide();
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
    divide();
    button(Action::Close, L"Close (Esc)", L"关闭 (Esc)", L"\uE8BB", L"×");
}

void TopOverlay::draw(D2DContext& gfx, const ThemePalette& palette, float width,
                      const PreviewDocument& doc, std::wstring_view size, float alpha) const {
    if (alpha <= 0.0f) return;
    D2DContext::ScopedAlpha fade(gfx, {0, 0, width, height}, alpha);
    gfx.gradient(width, height, palette.glassTop, palette.glassBottom, palette.glassEdge);
    for (const float x : separators_)
        if (x > 0.0f) divider(gfx, x, palette);

    float left = design_tokens::metrics.topBarPadX;
    const float right = controlsLeft_ - 6.0f;
    if (right - left >= 102.0f) {
        constexpr auto badge = rgba(0x0e, 0x67, 0xe7);
        constexpr auto white = rgba(0xff, 0xff, 0xff);
        const D2D1_RECT_F mark{left, 13.0f, left + 22.0f, 35.0f};
        gfx.rounded(mark, design_tokens::metrics.brandBadgeRadius, &badge, &palette.glassEdge);
        drawIconLabel(gfx, L"\uE945", L"⚡", mark, white);
        left += 30.0f;
        if (right - left >= 182.0f) {
            const float brandWidth = labelWidth(gfx, UiFont::Title, L"FlashPeek");
            drawLabel(gfx, UiFont::Title, L"FlashPeek", {left, 0, left + brandWidth + 2.0f, height}, palette.foreground);
            left += brandWidth + 14.0f;
        }
        divider(gfx, left, palette);
        left += 12.0f;
    }
    if (right <= left) return;
    std::wstring detail;
    if (doc.selectionCount > 1) {
        detail = std::to_wstring(doc.selectionPosition) + L" / " + std::to_wstring(doc.selectionCount);
        if (!size.empty()) detail += L" · ";
    }
    detail.append(size);
    const float detailWidth = labelWidth(gfx, UiFont::Meta, detail);
    if (!detail.empty() && right - left >= 154.0f + detailWidth) {
        const float titleWidth = labelWidth(gfx, UiFont::Title, doc.displayName);
        const float detailLeft = std::min(left + titleWidth + 16.0f, right - detailWidth - 2.0f);
        drawLabel(gfx, UiFont::Title, doc.displayName, {left, 0, detailLeft - 10.0f, height}, palette.foreground);
        drawLabel(gfx, UiFont::Meta, detail, {detailLeft, 0, right, height}, palette.secondaryForeground);
    } else if (!detail.empty() && right - left >= 58.0f) {
        drawLabel(gfx, UiFont::Title, doc.displayName, {left, 4, right, 27}, palette.foreground);
        drawLabel(gfx, UiFont::Meta, detail, {left, 24, right, 44}, palette.secondaryForeground);
    } else {
        drawLabel(gfx, UiFont::Title, doc.displayName, {left, 0, right, height}, palette.foreground);
    }
}

void TopOverlay::drawTip(D2DContext& gfx, const ThemePalette& palette, float width, const Button& button,
                         float alpha) const {
    if (alpha <= 0.0f || width <= 12.0f || !*button.tip) return;
    const float extent = std::min(width - 12.0f, labelWidth(gfx, UiFont::Normal, button.tip) + 22.0f);
    const float center = (button.bounds.left + button.bounds.right) * 0.5f;
    const float left = std::clamp(center - extent * 0.5f, 6.0f, std::max(6.0f, width - extent - 6.0f));
    const D2D1_RECT_F rect{left, height + 6, left + extent, height + 34};
    D2DContext::ScopedAlpha fade(gfx, rect, alpha);
    gfx.rounded(rect, 7, &palette.noticeSurface, &palette.border);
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
