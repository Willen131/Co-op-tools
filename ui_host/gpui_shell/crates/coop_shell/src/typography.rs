// Purpose: Typography ramp, strict 400/600 weight policy, and DirectWrite font resolution.
// Entry: TYPE_*, WEIGHT_*, tabular_num_features(), resolve_ui_font_family().
// Scope: L5 ui_host/gpui_shell text styling and monospace keycap tokens.
// Ownership: Single source of truth for shell fonts and numeric alignment.
// Thread: Pure constants + cached OnceLock font resolution (Send+Sync).
// Failure: Falls back cleanly to Microsoft YaHei UI / Consolas when Variable fonts absent.

use std::sync::{Arc, OnceLock};

use gpui_kit::{px, App, FontFeatures, FontWeight, Pixels, Styled};

pub const TYPE_KEYCAP: f32 = 11.0;
pub const TYPE_CAPTION: f32 = 12.0;
pub const TYPE_BODY: f32 = 13.0;
pub const TYPE_SECTION: f32 = 14.0;
pub const TYPE_CARD_TITLE: f32 = 15.0;
pub const TYPE_PAGE_TITLE: f32 = 28.0;

pub const LH_KEYCAP: f32 = 14.0;
pub const LH_CAPTION: f32 = 17.0;
pub const LH_BODY: f32 = 19.0;
pub const LH_SECTION: f32 = 20.0;
pub const LH_CARD_TITLE: f32 = 22.0;
pub const LH_PAGE_TITLE: f32 = 36.0;

/// Design law: buttons, nav items, list row titles, and toolbar text MUST use weight 400.
pub const WEIGHT_UI_REGULAR: FontWeight = FontWeight::NORMAL;
/// Design law: ONLY 28px page titles, 15px card titles, and 14px section titles use 600.
pub const WEIGHT_HEADING_SEMIBOLD: FontWeight = FontWeight::SEMIBOLD;

pub const UI_FONT_CANDIDATES: &[&str] = &[
    "Segoe UI Variable Display",
    "Segoe UI Variable Text",
    "Segoe UI",
    "Microsoft YaHei UI",
];

pub const DISPLAY_FONT_CANDIDATES: &[&str] = UI_FONT_CANDIDATES;

pub const MONO_FONT_CANDIDATES: &[&str] = &[
    "Cascadia Mono",
    "Segoe UI Mono",
    "Consolas",
];

struct FontFamilies {
    ui: &'static str,
    display: &'static str,
    mono: &'static str,
}

static FAMILIES: OnceLock<FontFamilies> = OnceLock::new();

fn select_families(available: &[String]) -> FontFamilies {
    let pick = |candidates: &[&'static str], fallback: &'static str| {
        candidates
            .iter()
            .copied()
            .find(|candidate| available.iter().any(|name| name.eq_ignore_ascii_case(candidate)))
            .unwrap_or(fallback)
    };
    FontFamilies {
        ui: pick(UI_FONT_CANDIDATES, "Segoe UI"),
        display: pick(DISPLAY_FONT_CANDIDATES, "Segoe UI"),
        mono: pick(MONO_FONT_CANDIDATES, "Consolas"),
    }
}

fn families(cx: &App) -> &'static FontFamilies {
    // GPUI enumerates both DirectWrite collections and sorts on every call.
    FAMILIES.get_or_init(|| select_families(&cx.text_system().all_font_names()))
}

pub fn init_shell_kit(cx: &mut App) {
    use gpui_kit::component::input::CursorBlink;
    use gpui_kit::component::{Theme, ThemeMode, ThemeRegistry};

    let fonts = families(cx);
    let mut theme = Theme::default();
    // Steady focused caret avoids 500 ms background timer wakeups in hidden
    // standby windows (e.g. prewarmed search input) and stabilizes UI captures.
    theme.cursor_blink = CursorBlink::steady();
    if fonts.mono == theme.mono_font_family.as_ref() {
        gpui_kit::init(cx);
        Theme::update(cx, |theme| {
            theme.cursor_blink = CursorBlink::steady();
        });
        return;
    }
    // Component 0.13 probes the default mono family against a deliberately
    // missing name. Each miss forces DirectWrite to refresh its collection.
    // Supply the actual installed shell family before that probe.
    theme.mono_font_family = fonts.mono.into();
    theme.font_family = fonts.ui.into();
    cx.set_global(theme);
    gpui_kit::init(cx);

    // Theme::change only attaches the registry defaults when creating the
    // global itself. Complete that step before any window can use the theme.
    let registry = ThemeRegistry::global(cx);
    let light = registry.default_light_theme().clone();
    let dark = registry.default_dark_theme().clone();
    let theme = Theme::global_mut(cx);
    theme.light_theme = light;
    theme.dark_theme = dark;
    theme.cursor_blink = CursorBlink::steady();
    Theme::change(ThemeMode::Light, None, cx);
}

pub fn resolve_ui_font_family(cx: &App) -> &'static str {
    families(cx).ui
}

pub fn resolve_display_font_family(cx: &App) -> &'static str {
    families(cx).display
}

pub fn resolve_mono_font_family(cx: &App) -> &'static str {
    families(cx).mono
}

pub fn cached_mono_font() -> &'static str {
    FAMILIES.get().map_or("Cascadia Mono", |fonts| fonts.mono)
}

pub fn cached_display_font() -> &'static str {
    FAMILIES
        .get()
        .map_or("Segoe UI Variable Display", |fonts| fonts.display)
}

#[test]
fn family_selection_preserves_priority_case_and_fallbacks() {
    let fonts = select_families(&[
        "Segoe UI".into(),
        "Consolas".into(),
        "segoe ui variable text".into(),
        "Segoe UI Variable Display".into(),
        "CASCADIA MONO".into(),
    ]);
    assert_eq!(fonts.ui, "Segoe UI Variable Display");
    assert_eq!(fonts.display, "Segoe UI Variable Display");
    assert_eq!(fonts.mono, "Cascadia Mono");
    let fallback = select_families(&[]);
    assert_eq!(fallback.ui, "Segoe UI");
    assert_eq!(fallback.display, "Segoe UI");
    assert_eq!(fallback.mono, "Consolas");
}

pub fn tabular_num_features() -> FontFeatures {
    static NUMBERS: OnceLock<FontFeatures> = OnceLock::new();
    NUMBERS
        .get_or_init(|| FontFeatures(Arc::new(vec![("tnum".to_string(), 1)])))
        .clone()
}

pub fn fpx(val: f32) -> Pixels {
    px(val)
}

pub trait CoopTypographyExt: Styled + Sized {
    fn text_page_title(self) -> Self {
        self.font_family(cached_display_font())
            .text_size(fpx(TYPE_PAGE_TITLE))
            .line_height(fpx(LH_PAGE_TITLE))
            .font_weight(WEIGHT_HEADING_SEMIBOLD)
    }

    fn text_card_title(self) -> Self {
        self.text_size(fpx(TYPE_CARD_TITLE))
            .line_height(fpx(LH_CARD_TITLE))
            .font_weight(WEIGHT_HEADING_SEMIBOLD)
    }

    fn text_section_title(self) -> Self {
        self.text_size(fpx(TYPE_SECTION))
            .line_height(fpx(LH_SECTION))
            .font_weight(WEIGHT_HEADING_SEMIBOLD)
    }

    fn text_ui_regular(self) -> Self {
        self.text_size(fpx(TYPE_BODY))
            .line_height(fpx(LH_BODY))
            .font_weight(WEIGHT_UI_REGULAR)
    }

    fn text_caption_regular(self) -> Self {
        self.text_size(fpx(TYPE_CAPTION))
            .line_height(fpx(LH_CAPTION))
            .font_weight(WEIGHT_UI_REGULAR)
    }
}

impl<T: Styled + Sized> CoopTypographyExt for T {}
