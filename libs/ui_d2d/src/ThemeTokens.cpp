// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: Exact static definitions of Clay/Blue x Light/Dark theme token palettes per design.md.
// Dependencies: ThemeTokens.h.
// Thread Affinity: Pure immutable static data; lock-free read on any thread.
// Ownership: Static duration storage; zero heap allocations.
// Invariants: All hex/alpha values match design.md §3.3; zero pure black #000000 dark backgrounds.

#include "coop/ui_d2d/ThemeTokens.h"

namespace coop::ui_d2d {
namespace {

constexpr TypographyTokens MakeTypography(float dividerInsetDip) noexcept {
    return TypographyTokens{
        .uiFontFamily = L"Segoe UI Variable Text",
        .displayFontFamily = L"Segoe UI Variable Display",
        .monoFontFamily = L"Cascadia Mono",
        .bodyWeight = 400,
        .controlWeight = 400,
        .pageTitleWeight = 600,
        .cardTitleWeight = 600,
        .sectionTitleWeight = 600,
        .keycapFontSize = 11.0f,
        .listDividerInsetDip = dividerInsetDip,
    };
}

constexpr CornerRadii kClayRadii{10.0f, 12.0f, 8.0f, 6.0f, 4.0f};
constexpr CornerRadii kBlueRadii{10.0f, 8.0f, 4.0f, 4.0f, 4.0f};

constexpr ThemeTokens kClayLight{
    .accent = ThemeAccent::Clay,
    .mode = ResolvedThemeMode::Light,
    .colors = {
        .mica = Rgba8(245, 243, 240, 0.80f),
        .bg = Rgba8(252, 251, 249, 0.93f),
        .surface = Rgba8(255, 255, 255, 1.0f),
        .hover = Rgba8(250, 249, 246, 1.0f),
        .press = Rgba8(243, 241, 237, 1.0f),
        .text = Rgba8(0x1A, 0x19, 0x17, 1.0f),
        .text2 = Rgba8(0x5E, 0x5B, 0x55, 1.0f),
        .text3 = Rgba8(0x76, 0x74, 0x6E, 1.0f),
        .line = Rgba8(26, 25, 23, 0.07f),
        .tile = Rgba8(0xF3, 0xF1, 0xEC, 1.0f),
        .accent = Rgba8(0xC9, 0x64, 0x42, 1.0f),
        .accentSoft = Rgba8(0xF6, 0xE7, 0xDF, 1.0f),
        .pri = Rgba8(0xC9, 0x64, 0x42, 1.0f),
        .priHover = Rgba8(0xD0, 0x6D, 0x4B, 1.0f),
        .priPress = Rgba8(0xB9, 0x59, 0x3A, 1.0f),
        .priText = Rgba8(255, 255, 255, 1.0f),
        .btnBorder = Rgba8(26, 25, 23, 0.09f),
        .btnBorderTop = Rgba8(26, 25, 23, 0.13f),
        .stageTop = Rgba8(0xF8, 0xF6, 0xF2, 1.0f),
        .stageBottom = Rgba8(0xF0, 0xEC, 0xE6, 1.0f),
        .stageDot = Rgba8(26, 25, 23, 0.09f),
        .switchKnobOn = Rgba8(255, 255, 255, 1.0f),
        .brandGradTop = Rgba8(0xD4, 0x70, 0x4D, 1.0f),
        .brandGradBottom = Rgba8(0xB9, 0x53, 0x32, 1.0f),
        .iconTiles = {
            {Rgba8(0xEE, 0xF2, 0xFB, 1.0f), Rgba8(0x3F, 0x67, 0xC6, 1.0f)},
            {Rgba8(0xED, 0xF6, 0xF0, 1.0f), Rgba8(0x3B, 0x85, 0x59, 1.0f)},
            {Rgba8(0xF7, 0xEF, 0xFA, 1.0f), Rgba8(0x8A, 0x4F, 0xA8, 1.0f)},
            {Rgba8(0xFB, 0xF3, 0xE6, 1.0f), Rgba8(0xB0, 0x7A, 0x22, 1.0f)},
        },
    },
    .radii = kClayRadii,
    .typography = MakeTypography(70.0f),
    .noise = {64u, 0.025f, false, true},
    .usesIconTileBackground = true,
    .listIconSizeDip = 19.0f,
};

constexpr ThemeTokens kClayDark{
    .accent = ThemeAccent::Clay,
    .mode = ResolvedThemeMode::Dark,
    .colors = {
        .mica = Rgba8(32, 31, 30, 0.80f),
        .bg = Rgba8(38, 37, 36, 0.92f),
        .surface = Rgba8(0x2E, 0x2D, 0x2B, 1.0f),
        .hover = Rgba8(0x34, 0x33, 0x31, 1.0f),
        .press = Rgba8(0x2A, 0x29, 0x28, 1.0f),
        .text = Rgba8(0xF2, 0xF0, 0xEA, 1.0f),
        .text2 = Rgba8(0xB4, 0xB0, 0xA9, 1.0f),
        .text3 = Rgba8(0x94, 0x8F, 0x86, 1.0f),
        .line = Rgba8(255, 255, 255, 0.06f),
        .tile = Rgba8(0x38, 0x37, 0x35, 1.0f),
        .accent = Rgba8(0xDB, 0x85, 0x66, 1.0f),
        .accentSoft = Rgba8(219, 133, 102, 0.13f),
        .pri = Rgba8(0xC4, 0x6A, 0x4A, 1.0f),
        .priHover = Rgba8(0xCD, 0x74, 0x54, 1.0f),
        .priPress = Rgba8(0xB2, 0x5E, 0x40, 1.0f),
        .priText = Rgba8(255, 255, 255, 1.0f),
        .btnBorder = Rgba8(255, 255, 255, 0.07f),
        .btnBorderTop = Rgba8(255, 255, 255, 0.035f),
        .stageTop = Rgba8(0x31, 0x30, 0x2E, 1.0f),
        .stageBottom = Rgba8(0x29, 0x28, 0x27, 1.0f),
        .stageDot = Rgba8(255, 255, 255, 0.09f),
        .switchKnobOn = Rgba8(255, 255, 255, 1.0f),
        .brandGradTop = Rgba8(0xD4, 0x70, 0x4D, 1.0f),
        .brandGradBottom = Rgba8(0xB9, 0x53, 0x32, 1.0f),
        .iconTiles = {
            {Rgba8(110, 150, 240, 0.14f), Rgba8(0x9D, 0xB8, 0xF5, 1.0f)},
            {Rgba8(90, 180, 120, 0.14f), Rgba8(0x8F, 0xD1, 0xA6, 1.0f)},
            {Rgba8(180, 120, 220, 0.14f), Rgba8(0xCF, 0xA6, 0xEA, 1.0f)},
            {Rgba8(220, 170, 80, 0.14f), Rgba8(0xE8, 0xC2, 0x7E, 1.0f)},
        },
    },
    .radii = kClayRadii,
    .typography = MakeTypography(70.0f),
    .noise = {64u, 0.030f, true, true},
    .usesIconTileBackground = true,
    .listIconSizeDip = 19.0f,
};

constexpr ThemeTokens kBlueLight{
    .accent = ThemeAccent::Blue,
    .mode = ResolvedThemeMode::Light,
    .colors = {
        .mica = Rgba8(243, 243, 243, 0.80f),
        .bg = Rgba8(250, 250, 250, 0.92f),
        .surface = Rgba8(255, 255, 255, 1.0f),
        .hover = Rgba8(0xF9, 0xF9, 0xF9, 1.0f),
        .press = Rgba8(0xF5, 0xF5, 0xF5, 1.0f),
        .text = Rgba8(0x1B, 0x1B, 0x1B, 1.0f),
        .text2 = Rgba8(0x5D, 0x5D, 0x5D, 1.0f),
        .text3 = Rgba8(0x70, 0x70, 0x70, 1.0f),
        .line = Rgba8(0, 0, 0, 0.07f),
        .tile = Rgba8(0xF3, 0xF3, 0xF3, 1.0f),
        .accent = Rgba8(0x00, 0x67, 0xC0, 1.0f),
        .accentSoft = Rgba8(0xE3, 0xEE, 0xF9, 1.0f),
        .pri = Rgba8(0x00, 0x67, 0xC0, 1.0f),
        .priHover = Rgba8(0x19, 0x75, 0xC5, 1.0f),
        .priPress = Rgba8(0x31, 0x83, 0xCA, 1.0f),
        .priText = Rgba8(255, 255, 255, 1.0f),
        .btnBorder = Rgba8(0, 0, 0, 0.09f),
        .btnBorderTop = Rgba8(0, 0, 0, 0.13f),
        .stageTop = Rgba8(0xF7, 0xF7, 0xF7, 1.0f),
        .stageBottom = Rgba8(0xEF, 0xEF, 0xEF, 1.0f),
        .stageDot = Rgba8(0, 0, 0, 0.08f),
        .switchKnobOn = Rgba8(255, 255, 255, 1.0f),
        .brandGradTop = Rgba8(0x2B, 0x8B, 0xE0, 1.0f),
        .brandGradBottom = Rgba8(0x00, 0x63, 0xB8, 1.0f),
        .iconTiles = {
            {Rgba8(0, 0, 0, 0.0f), Rgba8(0x1B, 0x1B, 0x1B, 1.0f)},
            {Rgba8(0, 0, 0, 0.0f), Rgba8(0x1B, 0x1B, 0x1B, 1.0f)},
            {Rgba8(0, 0, 0, 0.0f), Rgba8(0x1B, 0x1B, 0x1B, 1.0f)},
            {Rgba8(0, 0, 0, 0.0f), Rgba8(0x1B, 0x1B, 0x1B, 1.0f)},
        },
    },
    .radii = kBlueRadii,
    .typography = MakeTypography(58.0f),
    .noise = {64u, 0.0f, false, false},
    .usesIconTileBackground = false,
    .listIconSizeDip = 24.0f,
};

constexpr ThemeTokens kBlueDark{
    .accent = ThemeAccent::Blue,
    .mode = ResolvedThemeMode::Dark,
    .colors = {
        .mica = Rgba8(36, 36, 38, 0.80f),
        .bg = Rgba8(44, 44, 46, 0.90f),
        .surface = Rgba8(0x35, 0x35, 0x37, 1.0f),
        .hover = Rgba8(0x3B, 0x3B, 0x3D, 1.0f),
        .press = Rgba8(0x30, 0x30, 0x32, 1.0f),
        .text = Rgba8(255, 255, 255, 1.0f),
        .text2 = Rgba8(0xC9, 0xC9, 0xCC, 1.0f),
        .text3 = Rgba8(0x9E, 0x9E, 0x9E, 1.0f),
        .line = Rgba8(255, 255, 255, 0.065f),
        .tile = Rgba8(0x3E, 0x3E, 0x41, 1.0f),
        .accent = Rgba8(0x60, 0xB8, 0xF0, 1.0f),
        .accentSoft = Rgba8(96, 184, 240, 0.14f),
        .pri = Rgba8(0x2C, 0x83, 0xD2, 1.0f),
        .priHover = Rgba8(0x39, 0x90, 0xDC, 1.0f),
        .priPress = Rgba8(0x27, 0x75, 0xBD, 1.0f),
        .priText = Rgba8(255, 255, 255, 1.0f),
        .btnBorder = Rgba8(255, 255, 255, 0.08f),
        .btnBorderTop = Rgba8(255, 255, 255, 0.04f),
        .stageTop = Rgba8(0x38, 0x38, 0x3B, 1.0f),
        .stageBottom = Rgba8(0x2F, 0x2F, 0x31, 1.0f),
        .stageDot = Rgba8(255, 255, 255, 0.08f),
        .switchKnobOn = Rgba8(0x10, 0x14, 0x18, 1.0f),
        .brandGradTop = Rgba8(0x2B, 0x8B, 0xE0, 1.0f),
        .brandGradBottom = Rgba8(0x00, 0x63, 0xB8, 1.0f),
        .iconTiles = {
            {Rgba8(0, 0, 0, 0.0f), Rgba8(255, 255, 255, 1.0f)},
            {Rgba8(0, 0, 0, 0.0f), Rgba8(255, 255, 255, 1.0f)},
            {Rgba8(0, 0, 0, 0.0f), Rgba8(255, 255, 255, 1.0f)},
            {Rgba8(0, 0, 0, 0.0f), Rgba8(255, 255, 255, 1.0f)},
        },
    },
    .radii = kBlueRadii,
    .typography = MakeTypography(58.0f),
    .noise = {64u, 0.0f, true, false},
    .usesIconTileBackground = false,
    .listIconSizeDip = 24.0f,
};

} // namespace

const ThemeTokens& GetThemeTokens(ThemeAccent accent, ResolvedThemeMode mode) noexcept {
    if (accent == ThemeAccent::Blue) {
        return mode == ResolvedThemeMode::Dark ? kBlueDark : kBlueLight;
    }
    return mode == ResolvedThemeMode::Dark ? kClayDark : kClayLight;
}

const ThemeTokens& GetThemeTokens(
    ThemeAccent accent, ThemeMode mode, bool systemPrefersDark) noexcept {
    return GetThemeTokens(accent, ResolveThemeMode(mode, systemPrefersDark));
}

IconTileColors GetIconTileColors(const ThemeTokens& tokens, IconTileTone tone) noexcept {
    const auto idx = static_cast<size_t>(tone);
    return tokens.colors.iconTiles[idx < 4u ? idx : 0u];
}

} // namespace coop::ui_d2d
