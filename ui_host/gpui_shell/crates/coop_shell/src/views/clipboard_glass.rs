// Purpose: Clipboard drawer composition and translucent fallback.
// Entry: configure_window, drawer_tint.
// Scope: Clipboard window only.
// Ownership: GPUI owns the window and its accent policy.
// Thread: UI thread, no native calls or foreground changes.
// Failure: Retain a theme tint when DWM rejects the transient backdrop.

use gpui_kit::{Hsla, WindowBackgroundAppearance, WindowOptions};

pub(super) fn configure_window(opts: &mut WindowOptions) {
    // The native show must wait for the drawer's WS_EX_NOACTIVATE style.
    opts.show = false;
    opts.focus = false;
    // On Windows GPUI requests acrylic for Blurred and a transparent gradient
    // for Transparent. The separate DWM backdrop request may be unavailable.
    opts.window_background = WindowBackgroundAppearance::Blurred;
}

pub(super) fn should_reveal(prewarming: bool, pending_real: bool) -> bool {
    !prewarming || pending_real
}

pub(super) fn drawer_tint(mut tint: Hsla, backdrop_accepted: bool) -> Hsla {
    if !backdrop_accepted {
        tint.a = 0.94;
    }
    tint
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::theme::{ColorSchemeMode, CoopThemeTokens, ThemeVariant};
    use crate::views::clipboard::{acrylic_palette, rgba_u8};
    use gpui_kit::Rgba;

    #[test]
    fn cold_and_prewarm_both_create_hidden_unfocused_blurred_windows() {
        for show in [false, true] {
            let mut opts = WindowOptions { show, focus: true, ..Default::default() };
            configure_window(&mut opts);
            assert!(!opts.show);
            assert!(!opts.focus);
            assert_eq!(opts.window_background, WindowBackgroundAppearance::Blurred);
        }
    }

    #[test]
    fn cold_open_reveals_even_without_a_second_request() {
        assert!(should_reveal(false, false));
        assert!(should_reveal(false, true));
    }

    #[test]
    fn prewarm_stays_hidden_unless_a_real_request_arrived() {
        assert!(!should_reveal(true, false));
        assert!(should_reveal(true, true));
    }

    fn luminance(color: Rgba) -> f32 {
        fn linear(c: f32) -> f32 {
            if c <= 0.04045 { c / 12.92 } else { ((c + 0.055) / 1.055).powf(2.4) }
        }
        0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b)
    }

    #[test]
    fn secondary_text_on_bars_survives_unblurred_extremes_in_all_themes() {
        for variant in [ThemeVariant::Clay, ThemeVariant::Blue] {
            for mode in [ColorSchemeMode::Light, ColorSchemeMode::Dark] {
                let tokens = CoopThemeTokens::resolve(variant, mode, false);
                let palette = acrylic_palette(tokens.dark);
                let expected = match (variant, tokens.dark) {
                    (ThemeVariant::Clay, false) => rgba_u8(252, 250, 247, 0.84),
                    (ThemeVariant::Clay, true) => rgba_u8(38, 37, 35, 0.82),
                    (ThemeVariant::Blue, false) => rgba_u8(246, 246, 246, 0.84),
                    (ThemeVariant::Blue, true) => rgba_u8(36, 36, 38, 0.82),
                };
                assert_eq!(drawer_tint(tokens.acrylic, true), expected);
                assert_eq!(drawer_tint(tokens.acrylic, false), Hsla { a: 0.94, ..expected });
                // DWM accepting the attribute doesn't prove that blur is visible.
                let fg = luminance(tokens.text_2.to_rgb());
                for accepted in [true, false] {
                    let tint = drawer_tint(tokens.acrylic, accepted).to_rgb();
                    for v in [0, 255] {
                        let base = rgba_u8(v, v, v, 1.0).to_rgb().blend(tint);
                        let bar = base.blend(palette.bar.to_rgb());
                        for surface in [bar, bar.blend(palette.hover.to_rgb())] {
                            let bg = luminance(surface);
                            let ratio = (fg.max(bg) + 0.05) / (fg.min(bg) + 0.05);
                            assert!(ratio >= 4.5, "{variant:?} {mode:?} {accepted} {v} {ratio}");
                        }
                    }
                }
            }
        }
    }
}
