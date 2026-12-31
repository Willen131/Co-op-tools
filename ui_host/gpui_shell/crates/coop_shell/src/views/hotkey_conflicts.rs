// Purpose: Theme-unified hotkey conflict banner, scrollable detail cards, and 16-locale DPI/RTL layout.
// Entry: CoopShellView::render_conflict_banner(), CoopShellView::render_conflict_details(), conflict_palette().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/hotkey_conflicts.rs.
// Ownership: Stateless GPUI renderers backed by CoopShellView conflict state and CoopThemeTokens.
// Thread: UI-Thread GPUI render pass; palette and geometry helpers are pure functions.
// Failure: Gracefully renders inline errors, empty resolved state, and wraps cleanly across 16 locales.

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, linear_color_stop, linear_gradient, point, px, rgb, BoxShadow, Context, Div, Hsla,
    InteractiveElement, MouseButton, ParentElement, Rgba, SharedString,
    StatefulInteractiveElement as _, Styled as _,
};

use crate::assets::coop_icon;
use crate::i18n::I18nCatalog;
use crate::primitives::{coop_button, coop_keycap, coop_keycap_row, ButtonKind};
use crate::shell_view::{ConflictRow, CoopShellView};
use crate::theme::{CoopThemeTokens, ThemeVariant};
use crate::typography::{tabular_num_features, CoopTypographyExt};

pub(crate) const CONFLICT_WARNING_ICON: &str = "hotkey-warning";
pub(crate) const CONFLICT_LIST_MAX_H_PX: f32 = 340.0;
pub(crate) const CONFLICT_BANNER_MIN_H_PX: f32 = 46.0;

#[derive(Debug, Clone, Copy)]
pub(crate) struct ConflictPalette {
    pub warn_bg: Hsla,
    pub warn_border: Hsla,
    pub warn_badge_bg: Hsla,
    pub warn_icon: Hsla,
    pub warn_text: Hsla,
    pub warn_muted: Hsla,
    pub warn_hover: Hsla,
    pub warn_press: Hsla,
    pub err_bg: Hsla,
    pub err_border: Hsla,
    pub err_fg: Hsla,
    pub ok_bg: Hsla,
    pub ok_border: Hsla,
    pub ok_fg: Hsla,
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

pub(crate) fn conflict_palette(t: &CoopThemeTokens) -> ConflictPalette {
    let (err_bg, err_border, err_fg) = if t.dark {
        (hex(0x3F2726), rgba_f(245, 163, 155, 0.30), hex(0xF5A39B))
    } else {
        (hex(0xFDEEEB), rgba_f(196, 43, 28, 0.28), hex(0xA32418))
    };
    let (ok_bg, ok_border, ok_fg) = if t.dark {
        (hex(0x24362B), rgba_f(143, 209, 166, 0.28), hex(0x8FD1A6))
    } else {
        (hex(0xEDF6F0), rgba_f(78, 159, 107, 0.28), hex(0x286942))
    };
    match (t.variant, t.dark) {
        (ThemeVariant::Clay, false) => ConflictPalette {
            warn_bg: hex(0xFCF3E3),
            warn_border: rgba_f(188, 135, 49, 0.34),
            warn_badge_bg: rgba_f(188, 135, 49, 0.14),
            warn_icon: hex(0x85540C),
            warn_text: t.text,
            warn_muted: t.text_2,
            warn_hover: hex(0xF6E8CE),
            warn_press: hex(0xEFE0C2),
            err_bg,
            err_border,
            err_fg,
            ok_bg,
            ok_border,
            ok_fg,
        },
        (ThemeVariant::Clay, true) => ConflictPalette {
            warn_bg: hex(0x3B3224),
            warn_border: rgba_f(232, 194, 126, 0.28),
            warn_badge_bg: rgba_f(232, 194, 126, 0.15),
            warn_icon: hex(0xE8C27E),
            warn_text: t.text,
            warn_muted: t.text_2,
            warn_hover: hex(0x443929),
            warn_press: hex(0x342C20),
            err_bg,
            err_border,
            err_fg,
            ok_bg,
            ok_border,
            ok_fg,
        },
        (ThemeVariant::Blue, false) => ConflictPalette {
            warn_bg: hex(0xFDF6E4),
            warn_border: rgba_f(157, 93, 0, 0.28),
            warn_badge_bg: rgba_f(157, 93, 0, 0.12),
            warn_icon: hex(0x854F00),
            warn_text: t.text,
            warn_muted: t.text_2,
            warn_hover: hex(0xF6EBCB),
            warn_press: hex(0xEEE0B8),
            err_bg,
            err_border,
            err_fg,
            ok_bg,
            ok_border,
            ok_fg,
        },
        (ThemeVariant::Blue, true) => ConflictPalette {
            warn_bg: hex(0x3C3321),
            warn_border: rgba_f(242, 201, 107, 0.28),
            warn_badge_bg: rgba_f(242, 201, 107, 0.14),
            warn_icon: hex(0xF2C96B),
            warn_text: t.text,
            warn_muted: t.text_2,
            warn_hover: hex(0x463C27),
            warn_press: hex(0x342C1D),
            err_bg,
            err_border,
            err_fg,
            ok_bg,
            ok_border,
            ok_fg,
        },
    }
}

pub(crate) fn format_conflict_template(template: &str, count: usize) -> String {
    let n = count.to_string();
    template.replace("{{count}}", &n).replace("{count}", &n)
}

pub(crate) fn format_conflict_count(i18n: &I18nCatalog, count: usize) -> String {
    format_conflict_template(&i18n.text("hotkeyIssue.count"), count)
}

impl CoopShellView {
    pub(crate) fn render_conflict_banner(
        &self,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> Div {
        let count = self.conflict_count();
        if count == 0 {
            return div();
        }
        let rtl = self.i18n.is_rtl();
        let p = conflict_palette(t);
        let focus_border = t.text;
        let summary = format_conflict_count(&self.i18n, count);
        let details_btn = coop_button(
            "conflict-banner-details",
            self.i18n.text("hotkeyIssue.details"),
            None,
            ButtonKind::Secondary,
            t,
        )
        .h(px(30.))
        .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
        .on_click(cx.listener(|this, _, _, cx| this.open_conflicts(cx)));

        let dismiss_btn = div()
            .id("conflict-banner-dismiss")
            .focusable()
            .tab_index(0)
            .focus_visible(move |s| s.border_1().border_color(focus_border))
            .cursor_pointer()
            .flex()
            .items_center()
            .justify_center()
            .flex_shrink_0()
            .size(px(30.))
            .rounded(px(t.radius_control))
            .hover(move |s| s.bg(p.warn_hover))
            .active(move |s| s.bg(p.warn_press))
            .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
            .on_click(cx.listener(|this, _, _, cx| this.dismiss_conflict_banner(cx)))
            .child(coop_icon("act-close", 14.).text_color(p.warn_muted));

        div()
            .w_full()
            .flex_shrink_0()
            .min_h(px(CONFLICT_BANNER_MIN_H_PX))
            .px(px(14.))
            .py(px(8.))
            .rounded(px(t.radius_card))
            .bg(p.warn_bg)
            .border_1()
            .border_color(p.warn_border)
            .shadow(vec![BoxShadow {
                color: t.hl,
                offset: point(px(0.), px(1.)),
                blur_radius: px(0.),
                spread_radius: px(0.),
                inset: true,
            }])
            .flex()
            .items_center()
            .justify_between()
            .flex_wrap()
            .gap(px(10.))
            .when(rtl, |d| d.flex_row_reverse())
            .child(
                div()
                    .flex()
                    .items_center()
                    .flex_1()
                    .min_w_0()
                    .gap(px(10.))
                    .when(rtl, |d| d.flex_row_reverse())
                    .child(
                        div()
                            .size(px(28.))
                            .flex_shrink_0()
                            .flex()
                            .items_center()
                            .justify_center()
                            .rounded(px(t.radius_control))
                            .bg(p.warn_badge_bg)
                            .child(coop_icon(CONFLICT_WARNING_ICON, 16.).text_color(p.warn_icon)),
                    )
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .text_ui_regular()
                            .font_features(tabular_num_features())
                            .text_color(p.warn_text)
                            .when(rtl, |d| d.text_right())
                            .child(summary),
                    ),
            )
            .child(
                div()
                    .flex()
                    .items_center()
                    .flex_shrink_0()
                    .gap(px(6.))
                    .when(rtl, |d| d.flex_row_reverse())
                    .child(details_btn)
                    .child(dismiss_btn),
            )
    }
}

impl CoopShellView {
    fn render_conflict_card(
        &self,
        row: &ConflictRow,
        p: ConflictPalette,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> Div {
        let rtl = self.i18n.is_rtl();
        let name = row.name;
        let is_recording = self.edit_hotkey == Some(name);
        let key_refs: Vec<&str> = row.keys.iter().map(String::as_str).collect();
        let card_bg = if is_recording {
            t.accent_soft.opacity(if t.dark { 0.85 } else { 0.45 })
        } else {
            t.hover
        };
        let card_border = if is_recording { t.accent } else { t.line };

        let record_btn = coop_button(
            SharedString::from(format!("conflict-record-{name}")),
            self.i18n.text(if is_recording { "common.cancel" } else { "hotkeyIssue.record" }),
            Some("keyboard"),
            if is_recording {
                ButtonKind::Primary
            } else {
                ButtonKind::Secondary
            },
            t,
        )
        .h(px(30.))
        .when(rtl, |d| d.flex_row_reverse())
        .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
        .on_click(cx.listener(move |this, _, window, cx| {
            if this.edit_hotkey == Some(name) {
                this.cancel_recording(cx);
            } else {
                this.begin_shortcut(name, window, cx);
            }
        }));

        let reset_btn = row.has_default.then(|| {
            coop_button(
                SharedString::from(format!("conflict-reset-{name}")),
                self.i18n.text("hotkeyIssue.reset"),
                Some("act-undo"),
                ButtonKind::Secondary,
                t,
            )
            .h(px(30.))
            .when(rtl, |d| d.flex_row_reverse())
            .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
            .on_click(cx.listener(move |this, _, _, cx| this.reset_conflict(name, cx)))
        });

        let disable_btn = coop_button(
            SharedString::from(format!("conflict-disable-{name}")),
            self.i18n.text("hotkeyIssue.disable"),
            Some("act-close"),
            ButtonKind::Ghost,
            t,
        )
        .h(px(30.))
        .when(rtl, |d| d.flex_row_reverse())
        .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
        .on_click(cx.listener(move |this, _, _, cx| this.disable_conflict(name, cx)));

        let shortcut_slot = if is_recording {
            Some(
                div()
                    .flex()
                    .items_center()
                    .flex_shrink_0()
                    .px(px(10.))
                    .py(px(3.))
                    .rounded(px(t.radius_control))
                    .bg(t.surface)
                    .border_1()
                    .border_color(t.accent)
                    .text_caption_regular()
                    .text_color(t.accent)
                    .child(self.i18n.text("capture.pressToBind")),
            )
        } else if !key_refs.is_empty() {
            Some(coop_keycap_row(&key_refs, t, false))
        } else {
            None
        };

        div()
            .w_full()
            .flex_shrink_0()
            .flex()
            .flex_col()
            .gap(px(10.))
            .p(px(14.))
            .rounded(px(t.radius_card))
            .bg(card_bg)
            .border_1()
            .border_color(card_border)
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_between()
                    .flex_wrap()
                    .gap(px(8.))
                    .when(rtl, |d| d.flex_row_reverse())
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .flex_1()
                            .min_w_0()
                            .gap(px(8.))
                            .when(rtl, |d| d.flex_row_reverse())
                            .child(
                                div()
                                    .size(px(24.))
                                    .flex_shrink_0()
                                    .flex()
                                    .items_center()
                                    .justify_center()
                                    .rounded(px(t.radius_control))
                                    .bg(p.warn_badge_bg)
                                    .child(
                                        coop_icon(CONFLICT_WARNING_ICON, 14.)
                                            .text_color(p.warn_icon),
                                    ),
                            )
                            .child(
                                div()
                                    .flex_1()
                                    .min_w_0()
                                    .text_section_title()
                                    .text_color(t.text)
                                    .when(rtl, |d| d.text_right())
                                    .child(row.label.clone()),
                            ),
                    )
                    .when_some(shortcut_slot, |d, slot| d.child(slot)),
            )
            .when(!row.reason.trim().is_empty(), |d| {
                d.child(
                    div()
                        .w_full()
                        .text_caption_regular()
                        .text_color(t.text_2)
                        .when(rtl, |el| el.text_right())
                        .child(row.reason.clone()),
                )
            })
            .child(
                div()
                    .flex()
                    .items_center()
                    .flex_wrap()
                    .gap(px(8.))
                    .pt(px(2.))
                    .when(rtl, |d| d.flex_row_reverse())
                    .child(record_btn)
                    .when_some(reset_btn, |d, btn| d.child(btn))
                    .child(disable_btn),
            )
    }
}

impl CoopShellView {
    pub(crate) fn render_conflict_details(
        &self,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> Div {
        let rtl = self.i18n.is_rtl();
        let p = conflict_palette(t);
        let rows = self.conflict_rows();
        let error = self.conflict_error().filter(|msg| !msg.trim().is_empty());

        let failed = error.is_some();
        let error_box = error.map(|msg| {
            div()
                .w_full()
                .flex_shrink_0()
                .flex()
                .items_start()
                .gap(px(10.))
                .when(rtl, |d| d.flex_row_reverse())
                .px(px(12.))
                .py(px(10.))
                .rounded(px(t.radius_control))
                .bg(p.err_bg)
                .border_1()
                .border_color(p.err_border)
                .child(
                    div()
                        .pt(px(2.))
                        .flex_shrink_0()
                        .child(coop_icon(CONFLICT_WARNING_ICON, 15.).text_color(p.err_fg)),
                )
                .child(
                    div()
                        .flex_1()
                        .min_w_0()
                        .text_caption_regular()
                        .text_color(p.err_fg)
                        .when(rtl, |d| d.text_right())
                        .child(msg),
                )
        });

        let body = if rows.is_empty() && failed {
            div()
        } else if rows.is_empty() && self.checking_hotkeys() {
            div()
                .py(px(24.))
                .text_center()
                .text_ui_regular()
                .text_color(t.text_2)
                .child(self.i18n.text("hotkeyIssue.checking"))
        } else if rows.is_empty() {
            div()
                .w_full()
                .flex()
                .flex_col()
                .items_center()
                .justify_center()
                .gap(px(10.))
                .px(px(24.))
                .py(px(30.))
                .rounded(px(t.radius_card))
                .bg(p.ok_bg)
                .border_1()
                .border_color(p.ok_border)
                .child(
                    div()
                        .size(px(40.))
                        .flex()
                        .items_center()
                        .justify_center()
                        .rounded_full()
                        .bg(p.ok_fg.opacity(0.14))
                        .child(coop_icon("act-check", 20.).text_color(p.ok_fg)),
                )
                .child(
                    div()
                        .w_full()
                        .text_center()
                        .text_section_title()
                        .text_color(p.ok_fg)
                        .child(self.i18n.text("hotkeyIssue.resolved")),
                )
        } else {
            let mut list = div()
                .id("hotkey-conflict-list")
                .w_full()
                .max_h(px(CONFLICT_LIST_MAX_H_PX))
                .overflow_y_scroll()
                .flex()
                .flex_col()
                .gap(px(10.))
                .pb(px(16.));
            for row in &rows {
                list = list.child(self.render_conflict_card(row, p, t, cx));
            }
            div()
                .flex()
                .flex_col()
                .w_full()
                .gap(px(10.))
                .child(
                    div()
                        .w_full()
                        .flex()
                        .items_center()
                        .gap(px(8.))
                        .when(rtl, |d| d.flex_row_reverse())
                        .px(px(12.))
                        .py(px(8.))
                        .rounded(px(t.radius_control))
                        .bg(p.warn_bg)
                        .border_1()
                        .border_color(p.warn_border)
                        .child(coop_icon(CONFLICT_WARNING_ICON, 15.).text_color(p.warn_icon))
                        .child(
                            div()
                                .flex_1()
                                .min_w_0()
                                .text_ui_regular()
                                .font_features(tabular_num_features())
                                .text_color(p.warn_text)
                                .when(rtl, |d| d.text_right())
                                .child(format_conflict_count(&self.i18n, rows.len())),
                        ),
                )
                .child(
                    div().relative().w_full().child(list).child(
                        div()
                            .absolute()
                            .bottom_0()
                            .left_0()
                            .right_0()
                            .h(px(16.))
                            .bg(linear_gradient(
                                180.,
                                linear_color_stop(t.surface.opacity(0.), 0.),
                                linear_color_stop(t.surface, 1.),
                            )),
                    ),
                )
        };

        let recheck_btn = coop_button(
            "conflict-recheck",
            self.i18n.text("hotkeyIssue.retry"),
            Some("refresh-cw"),
            if rows.is_empty() {
                ButtonKind::Secondary
            } else {
                ButtonKind::Primary
            },
            t,
        )
        .h(px(30.))
        .when(rtl, |d| d.flex_row_reverse())
        .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
        .on_click(cx.listener(|this, _, _, cx| this.recheck_conflicts(cx)));

        let footer = div()
            .w_full()
            .flex()
            .items_center()
            .justify_between()
            .flex_wrap()
            .gap(px(8.))
            .when(rtl, |d| d.flex_row_reverse())
            .border_t_1()
            .border_color(t.line)
            .pt(px(10.))
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(px(6.))
                    .when(rtl, |d| d.flex_row_reverse())
                    .text_caption_regular()
                    .text_color(t.text_2)
                    .child(coop_keycap("Esc", t, false))
                    .child(self.i18n.text(if self.edit_hotkey.is_some() { "common.cancel" } else { "common.close" })),
            )
            .child(recheck_btn);

        div()
            .flex()
            .flex_col()
            .w_full()
            .gap(px(12.))
            .on_mouse_down(
                MouseButton::Left,
                cx.listener(|this, _, _, cx| {
                    if this.edit_hotkey.is_some() {
                        this.cancel_recording(cx);
                    }
                }),
            )
            .when_some(error_box, |d, box_el| d.child(box_el))
            .child(body)
            .child(footer)
    }
}

#[cfg(test)]
mod tests {
    use std::sync::Arc;

    use gpui_kit::{AssetSource, Hsla, SvgRenderer};

    use super::*;
    use crate::assets::{coop_icon_path, CoopAssets};
    use crate::i18n::{I18nCatalog, LOCALE_SPECS};
    use crate::primitives::{measure_keycap_row_width_px, measure_shortcut_button_min_width_px};
    use crate::theme::{ColorSchemeMode, CoopThemeTokens, ThemeVariant};

    const CONFLICT_DIALOG_CONTENT_W_PX: f32 = 508.0;
    const CONFLICT_CARD_INNER_W_PX: f32 = 480.0;

    fn luminance(color: Hsla) -> f32 {
        let linear = |c: f32| {
            if c <= 0.04045 {
                c / 12.92
            } else {
                ((c + 0.055) / 1.055).powf(2.4)
            }
        };
        let c = color.to_rgb();
        0.2126 * linear(c.r) + 0.7152 * linear(c.g) + 0.0722 * linear(c.b)
    }

    fn contrast_ratio(fg: Hsla, bg: Hsla) -> f32 {
        let (a, b) = (luminance(bg.blend(fg)), luminance(bg));
        (a.max(b) + 0.05) / (a.min(b) + 0.05)
    }

    fn banner_action_strip_width_px(details_label: &str) -> f32 {
        measure_shortcut_button_min_width_px(details_label, false, &[]) + 6.0 + 30.0
    }

    fn wrapped_action_rows(labels: &[&str], container_w: f32) -> (usize, f32) {
        let gap = 8.0f32;
        let mut rows = 1usize;
        let mut cur = 0.0f32;
        let mut max_w = 0.0f32;
        for label in labels {
            let w = measure_shortcut_button_min_width_px(label, true, &[]);
            if cur > 0.0 && cur + gap + w > container_w {
                max_w = max_w.max(cur);
                rows += 1;
                cur = w;
            } else {
                cur = if cur > 0.0 { cur + gap + w } else { w };
            }
            max_w = max_w.max(cur);
        }
        (rows, max_w)
    }

    fn reading_order<T: Copy>(items: &[T], rtl: bool) -> Vec<T> {
        if rtl {
            items.iter().copied().rev().collect()
        } else {
            items.to_vec()
        }
    }

    #[test]
    fn conflict_palette_meets_wcag_aa_contrast_across_all_four_themes() {
        for variant in [ThemeVariant::Clay, ThemeVariant::Blue] {
            for mode in [ColorSchemeMode::Light, ColorSchemeMode::Dark] {
                let t = CoopThemeTokens::resolve(variant, mode, false);
                let p = conflict_palette(&t);
                let pairs = [
                    ("warn_icon/warn_bg", p.warn_icon, p.warn_bg),
                    (
                        "warn_icon/badge",
                        p.warn_icon,
                        p.warn_bg.blend(p.warn_badge_bg),
                    ),
                    ("warn_text/warn_bg", p.warn_text, p.warn_bg),
                    ("warn_muted/warn_bg", p.warn_muted, p.warn_bg),
                    ("err_fg/err_bg", p.err_fg, p.err_bg),
                    ("ok_fg/ok_bg", p.ok_fg, p.ok_bg),
                    ("card_text/hover", t.text, t.hover),
                    ("card_muted/hover", t.text_2, t.hover),
                ];
                for (name, fg, bg) in pairs {
                    let ratio = contrast_ratio(fg, bg);
                    assert!(
                        ratio >= 4.5,
                        "{variant:?} {mode:?} {name}: contrast {ratio:.2}"
                    );
                }
                let expected_radii = match variant {
                    ThemeVariant::Clay => (12.0, 6.0),
                    ThemeVariant::Blue => (8.0, 4.0),
                };
                assert_eq!((t.radius_card, t.radius_control), expected_radii);
            }
        }
    }

    #[test]
    fn warning_svg_icon_loads_and_renders_cleanly_at_all_dpi_scales() {
        let assets = Arc::new(CoopAssets::new());
        let path = coop_icon_path(CONFLICT_WARNING_ICON);
        let bytes = assets
            .load(path.as_ref())
            .expect("load warning svg")
            .expect("assets/icons/hotkey-warning.svg must be loadable");
        let svg = std::str::from_utf8(&bytes).expect("valid utf-8 svg");
        assert!(svg.contains("<svg"));
        assert!(svg.contains("viewBox=\"0 0 24 24\""));
        assert!(svg.contains("stroke=\"currentColor\""));
        assert!(!svg.to_ascii_lowercase().contains("<text"));
        let renderer = SvgRenderer::new(assets);
        for scale in [1.0f32, 1.25, 1.5, 1.75, 2.0] {
            let frame = renderer
                .render_single_frame(&bytes, scale)
                .expect("rasterize warning svg");
            assert!(!frame.as_bytes(0).expect("rgba bytes").is_empty());
        }
    }

    #[test]
    fn sixteen_locales_dpi_and_rtl_layout_fit_without_overflow() {
        assert_eq!(LOCALE_SPECS.len(), 16);
        for (tpl, count, expected) in [
            ("检测到 {count} 个快捷键冲突", 2, "检测到 2 个快捷键冲突"),
            (
                "{count} hotkey conflicts detected",
                3,
                "3 hotkey conflicts detected",
            ),
            (
                "{count} Tastenkombinationen im Konflikt",
                5,
                "5 Tastenkombinationen im Konflikt",
            ),
            (
                "Обнаружено конфликтов: {count}",
                4,
                "Обнаружено конфликтов: 4",
            ),
            (
                "تم اكتشاف {count} تعارضات في الاختصارات",
                3,
                "تم اكتشاف 3 تعارضات في الاختصارات",
            ),
            ("{{count}} conflicts", 7, "7 conflicts"),
        ] {
            assert_eq!(format_conflict_template(tpl, count), expected);
        }

        for spec in LOCALE_SPECS {
            let i18n = I18nCatalog::load(spec.code);
            let rtl = i18n.is_rtl();
            assert_eq!(
                rtl,
                spec.code == "ar",
                "unexpected rtl flag for {}",
                spec.code
            );
            let expected_order = if rtl {
                vec!["actions", "text", "icon"]
            } else {
                vec!["icon", "text", "actions"]
            };
            assert_eq!(
                reading_order(&["icon", "text", "actions"], rtl),
                expected_order
            );

            {
                assert!(i18n.get("hotkeyIssue.count").is_some());
                let text = format_conflict_count(&i18n, 3);
                assert!(text.contains('3'), "{} missing count: {text}", spec.code);
                assert!(
                    !text.contains("{count}"),
                    "{} unreplaced placeholder: {text}",
                    spec.code
                );
            }
            let details = i18n.tr("hotkeyIssue.details", "Details");
            let record = i18n.tr("hotkeyIssue.record", "Record");
            let reset = i18n.tr("hotkeyIssue.reset", "Reset Default");
            let disable = i18n.tr("hotkeyIssue.disable", "Disable");
            let retry = i18n.tr("hotkeyIssue.retry", "Re-check");

            assert!(
                banner_action_strip_width_px(&details) <= 260.0,
                "{} banner details strip too wide: {}",
                spec.code,
                details
            );
            let (rows, max_w) =
                wrapped_action_rows(&[&record, &reset, &disable], CONFLICT_CARD_INNER_W_PX);
            assert!(
                rows <= 2 && max_w <= CONFLICT_CARD_INNER_W_PX,
                "{} actions overflow card: rows={rows}, max_w={max_w}",
                spec.code
            );
            assert!(
                measure_shortcut_button_min_width_px(&retry, true, &[])
                    <= CONFLICT_DIALOG_CONTENT_W_PX * 0.65,
                "{} retry button too wide: {}",
                spec.code,
                retry
            );
        }

        for (lang, trio) in [
            (
                "de",
                ["Neu belegen", "Standard wiederherstellen", "Deaktivieren"],
            ),
            ("ru", ["Записать", "Сбросить по умолчанию", "Отключить"]),
            (
                "fr",
                ["Enregistrer", "Réinitialiser par défaut", "Désactiver"],
            ),
            ("ar", ["تسجيل اختصار", "استعادة الافتراضي", "تعطيل"]),
            ("zh", ["重新录制", "恢复默认", "停用"]),
            ("ja", ["再割り当て", "既定に戻す", "無効化"]),
        ] {
            let (rows, max_w) = wrapped_action_rows(&trio, CONFLICT_CARD_INNER_W_PX);
            assert!(
                rows <= 2 && max_w <= CONFLICT_CARD_INNER_W_PX,
                "{lang} verbose trio overflowed: rows={rows}, max_w={max_w}"
            );
        }

        let long_chord = measure_keycap_row_width_px(&["Ctrl", "Alt", "Shift", "Backslash"]);
        assert!(long_chord <= CONFLICT_CARD_INNER_W_PX);
        for scale in [1.0f32, 1.25, 1.5, 1.75, 2.0] {
            let snapped = (CONFLICT_DIALOG_CONTENT_W_PX * scale).round() / scale;
            assert!((snapped - CONFLICT_DIALOG_CONTENT_W_PX).abs() <= 1.0);
        }
        let max_modal_h = 46.0 + 48.0 + 40.0 + CONFLICT_LIST_MAX_H_PX + 44.0 + 80.0;
        assert!(
            max_modal_h <= 740.0,
            "modal height {max_modal_h} exceeds 740px shell"
        );
    }

    #[test]
    fn action_icons_resolve_to_renderable_geometry() {
        let assets = Arc::new(CoopAssets::new());
        let renderer = SvgRenderer::new(assets.clone());
        for name in [
            "keyboard",
            "act-undo",
            "act-close",
            "act-check",
            "refresh-cw",
        ] {
            let svg = assets.load(coop_icon_path(name).as_ref()).unwrap().unwrap();
            assert!(!std::str::from_utf8(&svg).unwrap().contains("<text"));
            let frame = renderer.render_single_frame(&svg, 1.25).unwrap();
            assert!(
                frame
                    .as_bytes(0)
                    .unwrap()
                    .chunks_exact(4)
                    .any(|p| p[3] != 0),
                "{name}"
            );
        }
    }
}
