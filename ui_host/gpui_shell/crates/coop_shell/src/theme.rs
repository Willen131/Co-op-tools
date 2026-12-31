// Purpose: Orthogonal Clay/Blue x Light/Dark/System theme token system.
// Entry: CoopThemeTokens::resolve(), apply_gpui_theme().
// Scope: L5 ui_host/gpui_shell visual palette and radii SSOT.
// Ownership: Theme state and gpui-kit Theme bridge.
// Thread: Pure token structs are Send+Sync; apply_gpui_theme runs on UI-Thread.
// Failure: Unknown string IDs safely default to Clay / Light.

use gpui_kit::component::input::CursorBlink;
use gpui_kit::component::theme::{Theme, ThemeMode};
use gpui_kit::{hsla, rgb, App, Hsla, Rgba};
use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ThemeVariant {
    Clay,
    Blue,
}

impl ThemeVariant {
    pub fn from_id(id: &str) -> Self {
        match id.trim().to_ascii_lowercase().as_str() {
            "blue" | "fluent" | "native" => Self::Blue,
            _ => Self::Clay,
        }
    }

    pub fn id(self) -> &'static str {
        match self {
            Self::Clay => "clay",
            Self::Blue => "blue",
        }
    }

    pub fn i18n_key(self) -> &'static str {
        match self {
            Self::Clay => "coop.theme.clay",
            Self::Blue => "coop.theme.blue",
        }
    }

    pub fn localized_label(self, i18n: &crate::i18n::I18nCatalog) -> String {
        i18n.text(self.i18n_key())
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Clay => "陶土暖橙",
            Self::Blue => "微软原生蓝",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ColorSchemeMode {
    Light,
    Dark,
    System,
}

impl ColorSchemeMode {
    pub fn from_id(id: &str) -> Self {
        match id.trim().to_ascii_lowercase().as_str() {
            "dark" => Self::Dark,
            "system" | "auto" => Self::System,
            _ => Self::Light,
        }
    }

    pub fn id(self) -> &'static str {
        match self {
            Self::Light => "light",
            Self::Dark => "dark",
            Self::System => "system",
        }
    }

    pub fn i18n_key(self) -> &'static str {
        match self {
            Self::Light => "coop.theme.light",
            Self::Dark => "coop.theme.dark",
            Self::System => "coop.theme.system",
        }
    }

    pub fn localized_label(self, i18n: &crate::i18n::I18nCatalog) -> String {
        i18n.text(self.i18n_key())
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Light => "浅色",
            Self::Dark => "深色",
            Self::System => "跟随系统",
        }
    }

    pub fn resolve_dark(self, system_dark: bool) -> bool {
        match self {
            Self::Light => false,
            Self::Dark => true,
            Self::System => system_dark,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum IconTileTone {
    Blue,
    Green,
    Purple,
    Amber,
}

#[derive(Debug, Clone, Copy)]
pub struct IconTileColors {
    pub bg: Hsla,
    pub fg: Hsla,
}

#[derive(Debug, Clone, Copy)]
pub struct CoopThemeTokens {
    pub variant: ThemeVariant,
    pub dark: bool,
    pub mica: Hsla,
    pub acrylic: Hsla,
    pub nav_active: Hsla,
    pub hl: Hsla,
    pub bg: Hsla,
    pub surface: Hsla,
    pub hover: Hsla,
    pub press: Hsla,
    pub text: Hsla,
    pub text_2: Hsla,
    pub text_3: Hsla,
    pub line: Hsla,
    pub tile: Hsla,
    pub accent: Hsla,
    pub accent_soft: Hsla,
    pub pri: Hsla,
    pub pri_h: Hsla,
    pub pri_p: Hsla,
    pub pri_fg: Hsla,
    pub btn_b: Hsla,
    pub btn_bt: Hsla,
    pub stage_start: Hsla,
    pub stage_end: Hsla,
    pub switch_on_thumb: Hsla,
    pub switch_off_track: Hsla,
    pub radius_window: f32,
    pub radius_card: f32,
    pub radius_stage: f32,
    pub radius_control: f32,
    pub radius_keycap: f32,
    pub list_divider_inset: f32,
    pub use_colored_icon_tiles: bool,
}

fn rgba_f(r: u8, g: u8, b: u8, a: f32) -> Hsla {
    Rgba {
        r: (r as f32) / 255.0,
        g: (g as f32) / 255.0,
        b: (b as f32) / 255.0,
        a,
    }
    .into()
}

fn hex(v: u32) -> Hsla {
    rgb(v).into()
}

impl CoopThemeTokens {
    pub fn resolve(variant: ThemeVariant, mode: ColorSchemeMode, system_dark: bool) -> Self {
        let dark = mode.resolve_dark(system_dark);
        match (variant, dark) {
            (ThemeVariant::Clay, false) => Self {
                variant,
                dark: false,
                mica: rgba_f(245, 243, 240, 0.80),
                acrylic: rgba_f(252, 250, 247, 0.84),
                nav_active: rgba_f(0, 0, 0, 0.05),
                hl: rgba_f(255, 255, 255, 0.75),
                bg: rgba_f(252, 251, 249, 0.93),
                surface: hex(0xFFFFFF),
                hover: hex(0xFAF9F6),
                press: hex(0xF3F1ED),
                text: hex(0x1A1917),
                text_2: hex(0x5E5B55),
                text_3: hex(0x9C988F),
                line: rgba_f(26, 25, 23, 0.07),
                tile: hex(0xF3F1EC),
                accent: hex(0xC96442),
                accent_soft: hex(0xF6E7DF),
                pri: hex(0xC96442),
                pri_h: hex(0xD06D4B),
                pri_p: hex(0xB9593A),
                pri_fg: hex(0xFFFFFF),
                btn_b: rgba_f(26, 25, 23, 0.09),
                btn_bt: rgba_f(26, 25, 23, 0.13),
                stage_start: hex(0xF8F6F2),
                stage_end: hex(0xF0ECE6),
                switch_on_thumb: hex(0xFFFFFF),
                switch_off_track: hsla(0.0, 0.0, 0.0, 0.0),
                radius_window: 10.0,
                radius_card: 12.0,
                radius_stage: 8.0,
                radius_control: 6.0,
                radius_keycap: 4.0,
                list_divider_inset: 70.0,
                use_colored_icon_tiles: true,
            },
            (ThemeVariant::Clay, true) => Self {
                variant,
                dark: true,
                mica: rgba_f(32, 31, 30, 0.80),
                acrylic: rgba_f(38, 37, 35, 0.82),
                nav_active: rgba_f(255, 255, 255, 0.06),
                hl: rgba_f(255, 255, 255, 0.05),
                bg: rgba_f(38, 37, 36, 0.92),
                surface: hex(0x2E2D2B),
                hover: hex(0x343331),
                press: hex(0x2A2928),
                text: hex(0xF2F0EA),
                text_2: hex(0xB4B0A9),
                text_3: hex(0x7D7A73),
                line: rgba_f(255, 255, 255, 0.06),
                tile: hex(0x383735),
                accent: hex(0xDB8566),
                accent_soft: rgba_f(219, 133, 102, 0.13),
                pri: hex(0xC46A4A),
                pri_h: hex(0xCD7454),
                pri_p: hex(0xB25E40),
                pri_fg: hex(0xFFFFFF),
                btn_b: rgba_f(255, 255, 255, 0.07),
                btn_bt: rgba_f(255, 255, 255, 0.035),
                stage_start: hex(0x31302E),
                stage_end: hex(0x292827),
                switch_on_thumb: hex(0xFFFFFF),
                switch_off_track: hsla(0.0, 0.0, 0.0, 0.0),
                radius_window: 10.0,
                radius_card: 12.0,
                radius_stage: 8.0,
                radius_control: 6.0,
                radius_keycap: 4.0,
                list_divider_inset: 70.0,
                use_colored_icon_tiles: true,
            },
            (ThemeVariant::Blue, false) => Self {
                variant,
                dark: false,
                mica: rgba_f(243, 243, 243, 0.80),
                acrylic: rgba_f(246, 246, 246, 0.84),
                nav_active: rgba_f(0, 0, 0, 0.05),
                hl: rgba_f(255, 255, 255, 0.75),
                bg: rgba_f(250, 250, 250, 0.92),
                surface: hex(0xFFFFFF),
                hover: hex(0xF9F9F9),
                press: hex(0xF5F5F5),
                text: hex(0x1B1B1B),
                text_2: hex(0x5D5D5D),
                text_3: hex(0x8D8D8D),
                line: rgba_f(0, 0, 0, 0.07),
                tile: hex(0xF3F3F3),
                accent: hex(0x0067C0),
                accent_soft: hex(0xE3EEF9),
                pri: hex(0x0067C0),
                pri_h: hex(0x1975C5),
                pri_p: hex(0x3183CA),
                pri_fg: hex(0xFFFFFF),
                btn_b: rgba_f(0, 0, 0, 0.09),
                btn_bt: rgba_f(0, 0, 0, 0.13),
                stage_start: hex(0xF7F7F7),
                stage_end: hex(0xEFEFEF),
                switch_on_thumb: hex(0xFFFFFF),
                switch_off_track: hsla(0.0, 0.0, 0.0, 0.0),
                radius_window: 10.0,
                radius_card: 8.0,
                radius_stage: 4.0,
                radius_control: 4.0,
                radius_keycap: 4.0,
                list_divider_inset: 58.0,
                use_colored_icon_tiles: false,
            },
            (ThemeVariant::Blue, true) => Self {
                variant,
                dark: true,
                mica: rgba_f(36, 36, 38, 0.80),
                acrylic: rgba_f(36, 36, 38, 0.82),
                nav_active: rgba_f(255, 255, 255, 0.06),
                hl: rgba_f(255, 255, 255, 0.05),
                bg: rgba_f(44, 44, 46, 0.90),
                surface: hex(0x353537),
                hover: hex(0x3B3B3D),
                press: hex(0x303032),
                text: hex(0xFFFFFF),
                text_2: hex(0xC9C9CC),
                text_3: hex(0x8F8F93),
                line: rgba_f(255, 255, 255, 0.065),
                tile: hex(0x3E3E41),
                accent: hex(0x60B8F0),
                accent_soft: rgba_f(96, 184, 240, 0.14),
                pri: hex(0x2C83D2),
                pri_h: hex(0x3990DC),
                pri_p: hex(0x2775BD),
                pri_fg: hex(0xFFFFFF),
                btn_b: rgba_f(255, 255, 255, 0.08),
                btn_bt: rgba_f(255, 255, 255, 0.04),
                stage_start: hex(0x38383B),
                stage_end: hex(0x2F2F31),
                switch_on_thumb: hex(0x101418),
                switch_off_track: hsla(0.0, 0.0, 0.0, 0.0),
                radius_window: 10.0,
                radius_card: 8.0,
                radius_stage: 4.0,
                radius_control: 4.0,
                radius_keycap: 4.0,
                list_divider_inset: 58.0,
                use_colored_icon_tiles: false,
            },
        }
    }
}

impl CoopThemeTokens {
    pub fn icon_tile_colors(&self, tone: IconTileTone) -> IconTileColors {
        if !self.use_colored_icon_tiles {
            return IconTileColors {
                bg: hsla(0.0, 0.0, 0.0, 0.0),
                fg: self.text,
            };
        }
        match (tone, self.dark) {
            (IconTileTone::Blue, false) => IconTileColors {
                bg: hex(0xEEF2FB),
                fg: hex(0x3F67C6),
            },
            (IconTileTone::Blue, true) => IconTileColors {
                bg: rgba_f(110, 150, 240, 0.14),
                fg: hex(0x9DB8F5),
            },
            (IconTileTone::Green, false) => IconTileColors {
                bg: hex(0xEDF6F0),
                fg: hex(0x3B8559),
            },
            (IconTileTone::Green, true) => IconTileColors {
                bg: rgba_f(90, 180, 120, 0.14),
                fg: hex(0x8FD1A6),
            },
            (IconTileTone::Purple, false) => IconTileColors {
                bg: hex(0xF7EFFA),
                fg: hex(0x8A4FA8),
            },
            (IconTileTone::Purple, true) => IconTileColors {
                bg: rgba_f(180, 120, 220, 0.14),
                fg: hex(0xCFA6EA),
            },
            (IconTileTone::Amber, false) => IconTileColors {
                bg: hex(0xFBF3E6),
                fg: hex(0xB07A22),
            },
            (IconTileTone::Amber, true) => IconTileColors {
                bg: rgba_f(220, 170, 80, 0.14),
                fg: hex(0xE8C27E),
            },
        }
    }

    pub fn status_green(&self) -> Hsla {
        hex(0x4E9F6B)
    }
}

pub fn apply_gpui_theme(tokens: &CoopThemeTokens, cx: &mut App) {
    let mode = if tokens.dark {
        ThemeMode::Dark
    } else {
        ThemeMode::Light
    };
    if !cx.has_global::<Theme>() || cx.global::<Theme>().mode != mode {
        Theme::change(mode, None, cx);
    }
    let ui_font = crate::typography::resolve_ui_font_family(cx);
    let mono_font = crate::typography::resolve_mono_font_family(cx);
    let _ = crate::typography::resolve_display_font_family(cx);

    Theme::update(cx, |theme| {
        theme.mode = mode;
        theme.font_family = ui_font.into();
        theme.mono_font_family = mono_font.into();
        theme.colors.background = hsla(0.0, 0.0, 0.0, 0.0);
        theme.colors.foreground = tokens.text;
        theme.colors.muted_foreground = tokens.text_2;
        theme.colors.popover = tokens.surface;
        theme.colors.popover_foreground = tokens.text;
        theme.colors.primary = tokens.pri;
        theme.colors.primary_hover = tokens.pri_h;
        theme.colors.primary_active = tokens.pri_p;
        theme.colors.primary_foreground = tokens.pri_fg;
        theme.colors.button = tokens.surface;
        theme.colors.button_hover = tokens.hover;
        theme.colors.button_active = tokens.press;
        theme.colors.button_foreground = tokens.text;
        theme.colors.button_primary = tokens.pri;
        theme.colors.button_primary_hover = tokens.pri_h;
        theme.colors.button_primary_active = tokens.pri_p;
        theme.colors.button_primary_foreground = tokens.pri_fg;
        theme.colors.sidebar = tokens.mica;
        theme.colors.sidebar_foreground = tokens.text;
        theme.colors.sidebar_border = tokens.line;
        theme.colors.title_bar = tokens.mica;
        theme.colors.title_bar_border = tokens.line;
        theme.colors.border = tokens.line;
        theme.colors.ring = tokens.accent;
        theme.colors.caret = tokens.accent;
        theme.cursor_blink = CursorBlink::steady();
    });
}

#[cfg(test)]
mod cursor_blink_tests {
    use super::*;

    #[test]
    fn steady_cursor_blink_disables_periodic_timer() {
        let policy = CursorBlink::steady();
        assert!(policy.is_steady());
        assert_eq!(policy.interval(), None);
        assert_eq!(policy.idle_timeout(), None);
    }
}
