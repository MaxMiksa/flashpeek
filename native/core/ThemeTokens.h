#pragma once
#include <cstdint>
#include <d2d1.h>

namespace fp {

struct ThemePalette {
    D2D1_COLOR_F background;
    D2D1_COLOR_F foreground;
    D2D1_COLOR_F mutedForeground;
    D2D1_COLOR_F secondaryForeground;
    D2D1_COLOR_F border;
    D2D1_COLOR_F ring;
    D2D1_COLOR_F mediaMatte;
    D2D1_COLOR_F codePanel;
    D2D1_COLOR_F inlineCode;
    D2D1_COLOR_F glassTop;
    D2D1_COLOR_F glassBottom;
    D2D1_COLOR_F glassEdge;
    D2D1_COLOR_F hover;
    D2D1_COLOR_F pressed;
    D2D1_COLOR_F noticeSurface;
    D2D1_COLOR_F warningFg;
    D2D1_COLOR_F warningSurface;
    D2D1_COLOR_F warningBorder;
    D2D1_COLOR_F selected;
    D2D1_COLOR_F link;
    // Syntax highlight tokens (subtle, high contrast)
    D2D1_COLOR_F synKeyword;
    D2D1_COLOR_F synString;
    D2D1_COLOR_F synComment;
    D2D1_COLOR_F synNumber;
    D2D1_COLOR_F synType;
};

constexpr D2D1_COLOR_F rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) noexcept {
    return D2D1_COLOR_F{r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
}

inline ThemePalette lightPalette() noexcept {
    return {
        rgba(0xfa, 0xfa, 0xfa), // background
        rgba(0x1b, 0x1b, 0x1b), // foreground
        rgba(0x61, 0x61, 0x61), // mutedForeground
        rgba(0x46, 0x46, 0x46), // secondaryForeground
        rgba(0xc3, 0xc3, 0xc3), // border
        rgba(0x16, 0x54, 0x9e), // ring
        rgba(0xee, 0xee, 0xee), // mediaMatte
        rgba(0xef, 0xef, 0xef), // codePanel
        rgba(0xe7, 0xe7, 0xe7), // inlineCode
        rgba(0xff, 0xff, 0xff, 0xf5), // glassTop
        rgba(0xff, 0xff, 0xff, 0xd9), // glassBottom
        rgba(0x00, 0x00, 0x00, 0x24), // glassEdge
        rgba(0xed, 0xed, 0xed), // hover
        rgba(0xcf, 0xcf, 0xcf), // pressed
        rgba(0xee, 0xee, 0xee), // noticeSurface
        rgba(0x74, 0x43, 0x00), // warningFg
        rgba(0xff, 0xf3, 0xd9), // warningSurface
        rgba(0x96, 0x63, 0x0d), // warningBorder
        rgba(0xdc, 0xdc, 0xdc), // selected
        rgba(0x0f, 0x4c, 0x96), // link
        rgba(0x0f, 0x4c, 0x96), // synKeyword
        rgba(0x1a, 0x6b, 0x3c), // synString
        rgba(0x70, 0x70, 0x70), // synComment
        rgba(0x8a, 0x4b, 0x08), // synNumber
        rgba(0x5b, 0x3b, 0x8c), // synType
    };
}

inline ThemePalette darkPalette() noexcept {
    return {
        rgba(0x17, 0x17, 0x17), // background
        rgba(0xf4, 0xf4, 0xf4), // foreground
        rgba(0xab, 0xab, 0xab), // mutedForeground
        rgba(0xd2, 0xd2, 0xd2), // secondaryForeground
        rgba(0x42, 0x42, 0x42), // border
        rgba(0x8f, 0xbb, 0xff), // ring
        rgba(0x10, 0x10, 0x10), // mediaMatte
        rgba(0x20, 0x20, 0x20), // codePanel
        rgba(0x29, 0x29, 0x29), // inlineCode
        rgba(0x18, 0x18, 0x18, 0xf5), // glassTop
        rgba(0x18, 0x18, 0x18, 0xd9), // glassBottom
        rgba(0xff, 0xff, 0xff, 0x24), // glassEdge
        rgba(0x33, 0x33, 0x33), // hover
        rgba(0x4f, 0x4f, 0x4f), // pressed
        rgba(0x26, 0x26, 0x26), // noticeSurface
        rgba(0xff, 0xd5, 0x80), // warningFg
        rgba(0x34, 0x2b, 0x1d), // warningSurface
        rgba(0x9c, 0x80, 0x50), // warningBorder
        rgba(0x42, 0x42, 0x42), // selected
        rgba(0x8f, 0xbb, 0xff), // link
        rgba(0x8f, 0xbb, 0xff), // synKeyword
        rgba(0x88, 0xc9, 0x99), // synString
        rgba(0x8a, 0x8a, 0x8a), // synComment
        rgba(0xe5, 0xb5, 0x67), // synNumber
        rgba(0xc3, 0xa6, 0xff), // synType
    };
}

} // namespace fp
