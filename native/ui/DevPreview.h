#pragma once
#include "D2DContext.h"
#include "../core/DesignTokens.h"
#include "../core/SourceWatcher.h"

namespace fp::ui {

inline constexpr UINT devTokensChangedMessage = WM_APP + 22;

#ifdef FLASHPEEK_ENABLE_DEV_PREVIEW
struct DevPreviewOptions {
    std::wstring tokenPath, mockupPath;
    unsigned opacity = 45;
    bool enabled() const noexcept { return !tokenPath.empty() || !mockupPath.empty(); }
};

class DevPreview {
public:
    explicit DevPreview(DevPreviewOptions options);
    void start(HWND window, DesignTokens& current);
    bool readTokens(DesignTokens& candidate) const;
    bool handleMockupKey(WPARAM key, bool repeated) noexcept;
    void draw(D2DContext& gfx, const ThemePalette& palette);

private:
    bool decodeMockup();
    void composite(D2DContext& gfx, D2D1_COLOR_F background);
    DevPreviewOptions options_;
    SourceWatcher tokenWatch_;
    std::vector<uint32_t> mockup_;
    std::vector<UINT> columns_;
    UINT imageWidth_ = 0, imageHeight_ = 0, fittedWidth_ = 0;
    bool started_ = false, show_ = true, split_ = false;
};

bool differentTypography(const DesignTokens& a, const DesignTokens& b) noexcept;

#else
// Keep PreviewWindow's shared call sites unchanged. Release has no preview
// state, resource loading, hotkeys, or drawing behind these no-op hooks.
struct DevPreviewOptions {
    constexpr bool enabled() const noexcept { return false; }
};

class DevPreview {
public:
    explicit DevPreview(DevPreviewOptions) noexcept {}
    constexpr void start(HWND, DesignTokens&) const noexcept {}
    constexpr bool readTokens(DesignTokens&) const noexcept { return false; }
    constexpr bool handleMockupKey(WPARAM, bool) const noexcept { return false; }
    constexpr void draw(D2DContext&, const ThemePalette&) const noexcept {}
};

inline constexpr bool differentTypography(const DesignTokens&, const DesignTokens&) noexcept { return false; }
#endif

} // namespace fp::ui
