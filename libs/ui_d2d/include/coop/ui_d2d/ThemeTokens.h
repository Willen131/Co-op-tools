#pragma once
// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: Orthogonal Clay/Blue x Light/Dark/System theme tokens, radii, typography, and noise specs.
// Dependencies: d2d1.h, C++20 STL only (zero L3/L4/L5 references).
// Thread Affinity: Pure immutable value types; safe to read on any thread.
// Ownership: Static constexpr / value-returned structs; zero heap allocation.
// Invariants: Primary button text is always #FFFFFF; body/control weight is strictly 400.

#include <d2d1.h>
#include <cstdint>
#include <string_view>

namespace coop::ui_d2d {

enum class ThemeAccent : uint8_t {
    Clay = 0, // Default warm terracotta paper x Win11 Mica
    Blue = 1, // Native Windows 11 Settings blue on neutral gray
};

enum class ThemeMode : uint8_t {
    Light = 0,
    Dark = 1,
    System = 2,
};

enum class ResolvedThemeMode : uint8_t {
    Light = 0,
    Dark = 1,
};

enum class IconTileTone : uint8_t {
    Blue = 0,
    Green = 1,
    Purple = 2,
    Amber = 3,
};

struct IconTileColors {
    D2D1_COLOR_F background;
    D2D1_COLOR_F foreground;
};

struct ThemePalette {
    D2D1_COLOR_F mica;
    D2D1_COLOR_F bg;
    D2D1_COLOR_F surface;
    D2D1_COLOR_F hover;
    D2D1_COLOR_F press;
    D2D1_COLOR_F text;
    D2D1_COLOR_F text2;
    D2D1_COLOR_F text3;
    D2D1_COLOR_F line;
    D2D1_COLOR_F tile;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F accentSoft;
    D2D1_COLOR_F pri;
    D2D1_COLOR_F priHover;
    D2D1_COLOR_F priPress;
    D2D1_COLOR_F priText;
    D2D1_COLOR_F btnBorder;
    D2D1_COLOR_F btnBorderTop;
    D2D1_COLOR_F stageTop;
    D2D1_COLOR_F stageBottom;
    D2D1_COLOR_F stageDot;
    D2D1_COLOR_F switchKnobOn;
    D2D1_COLOR_F brandGradTop;
    D2D1_COLOR_F brandGradBottom;
    IconTileColors iconTiles[4];
};

struct CornerRadii {
    float window;
    float card;
    float stage;
    float control;
    float keycap;
};

struct TypographyTokens {
    std::wstring_view uiFontFamily;
    std::wstring_view displayFontFamily;
    std::wstring_view monoFontFamily;
    uint16_t bodyWeight;         // 400
    uint16_t controlWeight;      // 400 (buttons, nav, list rows, toolbar)
    uint16_t pageTitleWeight;    // 600 (28px)
    uint16_t cardTitleWeight;    // 600 (15px)
    uint16_t sectionTitleWeight; // 600 (14px)
    float keycapFontSize;        // 11px
    float listDividerInsetDip;   // 70px Clay / 58px Blue
};

struct NoiseSpec {
    uint32_t tileSizePx; // 64
    float opacity;       // 0.025 Light / 0.030 Dark (Clay)
    bool useScreenBlend; // false = multiply (light), true = screen (dark)
    bool enabled;        // true for Clay, false for Blue
};

struct ThemeTokens {
    ThemeAccent accent;
    ResolvedThemeMode mode;
    ThemePalette colors;
    CornerRadii radii;
    TypographyTokens typography;
    NoiseSpec noise;
    bool usesIconTileBackground; // true for Clay, false for Blue
    float listIconSizeDip;       // 19px inside 36x36 tile (Clay) / 24px monochrome (Blue)
};

[[nodiscard]] constexpr ResolvedThemeMode ResolveThemeMode(
    ThemeMode requested, bool systemPrefersDark) noexcept {
    if (requested == ThemeMode::System) {
        return systemPrefersDark ? ResolvedThemeMode::Dark : ResolvedThemeMode::Light;
    }
    return requested == ThemeMode::Dark ? ResolvedThemeMode::Dark : ResolvedThemeMode::Light;
}

[[nodiscard]] constexpr D2D1_COLOR_F Rgba8(uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) noexcept {
    return D2D1_COLOR_F{
        static_cast<float>(r) / 255.0f,
        static_cast<float>(g) / 255.0f,
        static_cast<float>(b) / 255.0f,
        a,
    };
}

[[nodiscard]] const ThemeTokens& GetThemeTokens(ThemeAccent accent, ResolvedThemeMode mode) noexcept;
[[nodiscard]] const ThemeTokens& GetThemeTokens(
    ThemeAccent accent, ThemeMode mode, bool systemPrefersDark) noexcept;
[[nodiscard]] IconTileColors GetIconTileColors(
    const ThemeTokens& tokens, IconTileTone tone) noexcept;

} // namespace coop::ui_d2d
