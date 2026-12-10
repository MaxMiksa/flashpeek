#pragma once
#include "PreviewLayout.h"
#include "../core/ThemeTokens.h"
#include <array>

namespace fp::ui {
enum class Action {
    None, Previous, Next, Pin, Open, Locate, Fullscreen, Close, Edit, Save,
    Discard, Head, PrevPage, NextPage, Tail, StatusOpen, StatusLocate,
    Outline, MarkdownMode, SvgMode, PdfPrev, PdfNext, MediaPlay, MediaMute, MediaVolumeDown, MediaVolumeUp,
    CopyDraft, KeepDraft, ReloadSource, RetrySource
};

struct Button {
    Action action = Action::None;
    D2D1_RECT_F bounds{};
    const wchar_t* label = L"";
    const wchar_t* tip = L"";
    const wchar_t* glyph = nullptr;
    bool enabled = true;
    bool active = false;
};

class Buttons {
public:
    void clear() noexcept { count_ = 0; }
    void add(Button button) noexcept { if (count_ < items_.size()) items_[count_++] = button; }
    Action hit(D2D1_POINT_2F point) const noexcept;
    Action step(Action current, bool backwards) const noexcept;
    const Button* find(Action action) const noexcept;
    void draw(D2DContext& gfx, const ThemePalette& palette, Action hot, Action pressed, Action focus) const;
private:
    std::array<Button, 24> items_{};
    size_t count_ = 0;
};

class TopOverlay {
public:
    static constexpr float height = 44.0f;
    bool visible(float clientHeight, D2D1_POINT_2F pointer, bool inside, bool buttonsFocused) const noexcept;
    void arrange(Buttons& buttons, float width, const PreviewDocument& doc, bool fullscreen,
                 bool source = false, bool outlineAvailable = false, bool outlineVisible = false,
                 bool svgSource = false);
    void draw(D2DContext& gfx, const ThemePalette& palette, float width,
              const PreviewDocument& doc, std::wstring_view size) const;
    void drawTip(D2DContext& gfx, const ThemePalette& palette, float width, const Button& button) const;
    bool isAction(Action action) const noexcept;
    void readPreference() noexcept;
    void togglePin() noexcept;
private:
    bool pinned_ = false;
    float controlsLeft_ = 0.0f;
};
}  // namespace fp::ui
