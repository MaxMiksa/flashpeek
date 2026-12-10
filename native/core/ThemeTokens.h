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
    D2D1_COLOR_F rail;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F codeBorder;
    D2D1_COLOR_F pill;
    D2D1_COLOR_F pillEdge;
};

constexpr D2D1_COLOR_F rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) noexcept {
    return D2D1_COLOR_F{r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
}

inline ThemePalette lightPalette() noexcept {
    return {
        rgba(0xff, 0xff, 0xff), // background
        rgba(0x12, 0x18, 0x24), // foreground
        rgba(0x55, 0x62, 0x78), // mutedForeground
        rgba(0x42, 0x50, 0x69), // secondaryForeground
        rgba(0xca, 0xd3, 0xe3), // border
        rgba(0x05, 0x56, 0xcf), // ring
        rgba(0xec, 0xf0, 0xf7), // mediaMatte
        rgba(0xf6, 0xf8, 0xfa), // codePanel
        rgba(0xe7, 0xec, 0xf4), // inlineCode
        rgba(0xf3, 0xf6, 0xfa, 0xf6), // glassTop
        rgba(0xf3, 0xf6, 0xfa, 0xe8), // glassBottom
        rgba(0xd0, 0xd7, 0xe2, 0xc0), // glassEdge
        rgba(0xe3, 0xeb, 0xf9), // hover
        rgba(0xc5, 0xd8, 0xf5), // pressed
        rgba(0xf1, 0xf5, 0xfb), // noticeSurface
        rgba(0x74, 0x43, 0x00), // warningFg
        rgba(0xff, 0xf3, 0xd9), // warningSurface
        rgba(0x96, 0x63, 0x0d), // warningBorder
        rgba(0xe6, 0xf0, 0xfa), // selected
        rgba(0x0f, 0x4c, 0x96), // link
        rgba(0x0f, 0x4c, 0x96), // synKeyword
        rgba(0x1a, 0x6b, 0x3c), // synString
        rgba(0x70, 0x70, 0x70), // synComment
        rgba(0x8a, 0x4b, 0x08), // synNumber
        rgba(0x5b, 0x3b, 0x8c), // synType
        rgba(0xf3, 0xf6, 0xfa), // rail
        rgba(0x00, 0x67, 0xc0), // accent
        rgba(0xe4, 0xe8, 0xee), // codeBorder
        rgba(0xf9, 0xfb, 0xff, 0xed), // pill
        rgba(0xcb, 0xd7, 0xe9, 0xee), // pillEdge
    };
}

inline ThemePalette darkPalette() noexcept {
    return {
        rgba(0x18, 0x1a, 0x20), // background
        rgba(0xf3, 0xf6, 0xff), // foreground
        rgba(0xaf, 0xbb, 0xd1), // mutedForeground
        rgba(0xd2, 0xdc, 0xec), // secondaryForeground
        rgba(0x42, 0x4e, 0x65), // border
        rgba(0x82, 0xb5, 0xff), // ring
        rgba(0x11, 0x13, 0x18), // mediaMatte
        rgba(0x20, 0x27, 0x37), // codePanel
        rgba(0x2a, 0x33, 0x47), // inlineCode
        rgba(0x1c, 0x1f, 0x26, 0xef), // glassTop
        rgba(0x1c, 0x1f, 0x26, 0xdf), // glassBottom
        rgba(0xff, 0xff, 0xff, 0x26), // glassEdge
        rgba(0x31, 0x40, 0x5b), // hover
        rgba(0x46, 0x5c, 0x7c), // pressed
        rgba(0x25, 0x2e, 0x41), // noticeSurface
        rgba(0xff, 0xd5, 0x80), // warningFg
        rgba(0x34, 0x2b, 0x1d), // warningSurface
        rgba(0x9c, 0x80, 0x50), // warningBorder
        rgba(0x2c, 0x45, 0x69), // selected
        rgba(0x8f, 0xbb, 0xff), // link
        rgba(0x8f, 0xbb, 0xff), // synKeyword
        rgba(0x88, 0xc9, 0x99), // synString
        rgba(0x8a, 0x8a, 0x8a), // synComment
        rgba(0xe5, 0xb5, 0x67), // synNumber
        rgba(0xc3, 0xa6, 0xff), // synType
        rgba(0x1c, 0x1f, 0x26), // rail
        rgba(0x4c, 0xc2, 0xff), // accent
        rgba(0x39, 0x45, 0x5d), // codeBorder
        rgba(0x1e, 0x22, 0x2b, 0xe8), // pill
        rgba(0xff, 0xff, 0xff, 0x26), // pillEdge
    };
}

} // namespace fp
