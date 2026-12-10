#pragma once
#include "ChromeLayout.h"
#include "PreviewLayout.h"
#include "../core/ThemeTokens.h"
#include <array>

namespace fp::ui {
enum class Action {
    None, Previous, Next, Open, Locate, Fullscreen, Close, Edit, Save,
    Discard, Head, PrevPage, NextPage, Tail, StatusOpen, StatusLocate,
    Outline, MarkdownMode, SvgMode, PdfPrev, PdfNext, MediaPlay, MediaMute, MediaVolumeDown, MediaVolumeUp,
    CopyDraft, KeepDraft, ReloadSource, RetrySource,
    WindowPin, PdfThumbs, ImageZoomOut, ImageFit, ImageZoomIn, ImageRotate, ImageCopy, ImageInfo,
    PdfJump, PdfZoomOut, PdfZoomIn, PdfSearch, MediaPrevFrame, MediaNextFrame, MediaCopy, MediaSpeed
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

class TopOverlay;

class Buttons {
public:
    void clear() noexcept { count_ = 0; }
    void add(Button button) noexcept { if (count_ < items_.size()) items_[count_++] = button; }
    Action hit(D2D1_POINT_2F point) const noexcept;
    Action step(Action current, bool backwards) const noexcept;
    const Button* find(Action action) const noexcept;
    void draw(D2DContext& gfx, const ThemePalette& palette, Action hot, Action pressed, Action focus,
              const TopOverlay& overlay, float overlayAlpha) const;
private:
    std::array<Button, 32> items_{};
    size_t count_ = 0;
};

class TopOverlay {
public:
    explicit TopOverlay(const DesignTokens& tokens) noexcept : tokens_(tokens) {}
    ~TopOverlay() { releaseDevice(); }
    TopOverlay(const TopOverlay&) = delete;
    TopOverlay& operator=(const TopOverlay&) = delete;
    void releaseDevice() noexcept;
    void invalidateText() noexcept { measuredText_.reset(); }
    bool visible(float clientHeight, D2D1_POINT_2F pointer, bool inside, bool buttonsFocused) const noexcept;
    void arrange(D2DContext& gfx, Buttons& buttons, float width, const PreviewDocument& doc,
                 std::wstring_view size, bool fullscreen,
                 bool source = false, bool outlineAvailable = false, bool outlineVisible = false,
                 bool svgSource = false, bool windowPinned = false, bool pdfThumbs = false);
    void draw(D2DContext& gfx, const ThemePalette& palette, float width,
              const PreviewDocument& doc, float alpha = 1.0f) const;
    void drawTip(D2DContext& gfx, const ThemePalette& palette, float width, const Button& button,
                 float alpha = 1.0f) const;
    static bool isAction(Action action) noexcept;
    void readPreference() noexcept;
    void toggleAutoHide() noexcept;
private:
    friend class Buttons;
    void prepareFonts(D2DContext& gfx) noexcept;
    void measureText(D2DContext& gfx, const PreviewDocument& doc, std::wstring_view size) noexcept;
    void drawActionIcon(D2DContext& gfx, const Button& button, D2D1_COLOR_F ink) const;
    const DesignTokens& tokens_;
    bool alwaysShow_ = false;
    struct TextKey {
        float dpi, titleSize, metaSize;
        bool operator==(const TextKey&) const = default;
    };
    std::optional<TextKey> measuredText_;
    float brandWidth_ = 0, titleWidth_ = 0, metaWidth_ = 0;
    std::array<wchar_t, 80> meta_{};
    size_t metaLength_ = 0;
    HFONT brandFont_ = nullptr;
    std::array<HFONT, 2> actionFonts_{};
    int brandPixels_ = 0, customIconPixels_ = 0;
    bool sharedIconSize_ = false;
    LayoutCache<TopBarKey, TopBarLayout> layout_;
    const TopBarLayout* current_ = nullptr;
};
}  // namespace fp::ui
