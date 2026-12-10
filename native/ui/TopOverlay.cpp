#include "TopOverlay.h"
#include <algorithm>

#pragma comment(lib, "advapi32.lib")

namespace fp::ui {
namespace {
constexpr wchar_t settingsKey[] = L"Software\\FlashPeek\\NativePreview";
constexpr wchar_t pinKey[] = L"OverlayPinned";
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

void Buttons::draw(D2DContext& gfx, const ThemePalette& palette, Action hot, Action pressed, Action focus) const {
    for (size_t i = 0; i < count_; ++i) {
        const auto& button = items_[i];
        if (!button.glyph && !button.active && button.enabled)
            gfx.rounded(button.bounds, 5, nullptr, &palette.border);
        if (button.enabled) {
            if (button.action == pressed && button.action == hot)
                gfx.rounded(button.bounds, 5, &palette.pressed);
            else if (button.action == hot || button.active)
                gfx.rounded(button.bounds, 5, button.active ? &palette.selected : &palette.hover);
            if (button.action == focus)
                gfx.rounded(button.bounds, 5, nullptr, &palette.ring);
        }
        drawLabel(gfx, button.glyph ? UiFont::Icon : UiFont::Normal, button.glyph ? button.glyph : button.label,
                  button.bounds, button.enabled ? palette.foreground : palette.mutedForeground, true);
    }
}

bool TopOverlay::visible(float clientHeight, D2D1_POINT_2F pointer, bool inside, bool buttonsFocused) const noexcept {
    return pinned_ || buttonsFocused || (inside && pointer.y >= 0.0f &&
           pointer.y <= std::max(height, clientHeight * 0.25f));
}

void TopOverlay::arrange(Buttons& buttons, float width, const PreviewDocument& doc, bool fullscreen,
                         bool source, bool outlineAvailable, bool outlineVisible, bool svgSource) {
    const bool nav = doc.selectionCount > 1;
    const bool markdown = doc.kind == PreviewKind::Markdown;
    const bool svg = doc.kind == PreviewKind::Image && doc.extension == L"svg";
    const float count = (nav ? 7.0f : 5.0f) + (markdown || svg ? 1.0f : 0.0f) + (outlineAvailable ? 1.0f : 0.0f);
    const float step = std::clamp((width - 62.0f) / count, 23.0f, 36.0f);
    controlsLeft_ = width - 7.0f - step * count;
    float x = controlsLeft_;
    const auto button = [&](Action action, const wchar_t* en, const wchar_t* zh, const wchar_t* glyph,
                            const wchar_t* fallback, bool enabled = true, bool active = false) {
        buttons.add({action, {x + 2.0f, 6.0f, x + step - 2.0f, 38.0f}, fallback,
                     doc.zh ? zh : en, glyph, enabled, active});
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
    if (nav) {
        button(Action::Previous, L"Previous (Alt+←)", L"上一项 (Alt+←)", L"\uE76B", L"‹");
        button(Action::Next, L"Next (Alt+→)", L"下一项 (Alt+→)", L"\uE76C", L"›");
    }
    button(Action::Pin, pinned_ ? L"Unpin toolbar" : L"Pin toolbar", pinned_ ? L"取消固定工具栏" : L"固定工具栏",
           pinned_ ? L"\uE77A" : L"\uE718", L"Pin", true, pinned_);
    button(Action::Open, L"Open file", L"打开文件", L"\uE8A7", L"Open", doc.openable);
    button(Action::Locate, L"Show in Explorer", L"在资源管理器中显示", L"\uE838", L"Find", doc.locatable);
    button(Action::Fullscreen, fullscreen ? L"Exit fullscreen (Alt+Enter)" : L"Fullscreen (Alt+Enter)",
           fullscreen ? L"退出全屏 (Alt+Enter)" : L"全屏 (Alt+Enter)", fullscreen ? L"\uE73F" : L"\uE740", L"□");
    button(Action::Close, L"Close (Esc)", L"关闭 (Esc)", L"\uE711", L"×");
}

void TopOverlay::draw(D2DContext& gfx, const ThemePalette& palette, float width,
                      const PreviewDocument& doc, std::wstring_view size) const {
    gfx.gradient(width, height, palette.glassTop, palette.glassBottom, palette.glassEdge);
    const float right = controlsLeft_ - 5.0f;
    drawLabel(gfx, UiFont::Title, doc.displayName, {12, 2, right, 23}, palette.foreground);
    std::wstring detail;
    if (doc.selectionCount > 1) {
        detail = std::to_wstring(doc.selectionPosition) + L" / " + std::to_wstring(doc.selectionCount);
        detail += L" · ";
    }
    detail.append(size);
    drawLabel(gfx, UiFont::Meta, detail, {12, 22, right, 41}, palette.secondaryForeground);
}

void TopOverlay::drawTip(D2DContext& gfx, const ThemePalette& palette, float width, const Button& button) const {
    const float left = std::clamp(button.bounds.left - 55.0f, 6.0f, std::max(6.0f, width - 214.0f));
    const auto rect = D2D1::RectF(left, height + 5, std::min(left + 208, width - 6), height + 31);
    gfx.rounded(rect, 5, &palette.noticeSurface, &palette.border);
    drawLabel(gfx, UiFont::Normal, button.tip, rect, palette.foreground, true);
}

bool TopOverlay::isAction(Action action) const noexcept {
    return (action >= Action::Previous && action <= Action::Close) ||
        action == Action::Outline || action == Action::MarkdownMode || action == Action::SvgMode;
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
