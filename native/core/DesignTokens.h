#pragma once
#include "DesignTokensGenerated.h"
#include <string>
#include <string_view>

namespace fp {

struct DesignTokens {
    ThemePalette light;
    ThemePalette dark;
    TypographyTokens typography;
    SpacingTokens spacing;
    RadiusTokens radius;
    ElevationTokens elevation;
    MetricTokens metrics;
};

namespace design_tokens::detail {
inline constexpr DesignTokens compiledDefaults{
    light, dark, typography, spacing, radius, elevation, metrics};
}

inline constexpr const DesignTokens& defaultDesignTokens() noexcept { return design_tokens::detail::compiledDefaults; }

// UTF-8, with optional BOM. Colors are #RRGGBB or #RRGGBBAA. Only named
// token groups and fields are accepted. On failure, out is unchanged.
bool parseDesignTokensJson(std::string_view json, DesignTokens& out, std::wstring& error);
bool loadDesignTokensFile(const std::wstring& path, DesignTokens& out, std::wstring& error);

} // namespace fp
