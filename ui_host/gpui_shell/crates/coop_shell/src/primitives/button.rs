// Purpose: Zero-glow 3D tactile buttons, monospace nowrap keycaps, and auto-sizing shortcut buttons.
// Entry: coop_button(), coop_keycap(), coop_shortcut_button(), measure_shortcut_button_min_width_px().
// Scope: Structurally prevents CJK label wrapping and long shortcut wrapping (e.g. Ctrl+Alt+Shift+C).
// Ownership: L5 ui_host/gpui_shell button and keycap primitives.
// Thread: UI-Thread GPUI render pass; measurement helpers are pure functions.
// Failure: Clamps all widths >= 0 and guarantees nowrap on every button and keycap.

use std::{rc::Rc, time::Instant};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    canvas, div, fill, hsla, point, px, size, AnyElement, App, Bounds, BoxShadow, Div, ElementId,
    InteractiveElement, IntoElement, ParentElement, SharedString, Stateful,
    StatefulInteractiveElement as _, Styled as _, Svg, Window,
};

use crate::assets::coop_icon;
use crate::theme::CoopThemeTokens;
use crate::typography::{
    cached_mono_font, fpx, tabular_num_features, LH_BODY, LH_KEYCAP, TYPE_BODY, TYPE_KEYCAP,
    WEIGHT_UI_REGULAR, WEIGHT_HEADING_SEMIBOLD,
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ButtonKind {
    Primary,
    Secondary,
    Ghost,
}

/// Estimate single-line text width in DIP (CJK wide glyph = 1.04em, Latin/RTL/Cyrillic = 0.58em).
pub fn estimate_single_line_width_px(text: &str, font_size_px: f32) -> f32 {
    let mut width = 0.0f32;
    for ch in text.chars() {
        let is_wide = matches!(
            ch as u32,
            0x2E80..=0x9FFF | 0xAC00..=0xD7AF | 0xF900..=0xFAFF | 0xFE30..=0xFE6F | 0xFF00..=0xFF60
        );
        if is_wide {
            width += font_size_px * 1.04;
        } else {
            width += font_size_px * 0.58;
        }
    }
    width.ceil()
}

/// Compute exact minimum width of an inline keycap sequence (no wrapping allowed).
pub fn measure_keycap_row_width_px(keys: &[&str]) -> f32 {
    if keys.is_empty() {
        return 0.0;
    }
    let gap = 4.0f32;
    let mut total = 0.0f32;
    for (idx, key) in keys.iter().enumerate() {
        if idx > 0 {
            total += gap;
        }
        let text_w = estimate_single_line_width_px(key, TYPE_KEYCAP);
        total += (text_w + 12.0).max(22.0);
    }
    total.ceil()
}

/// Compute non-wrapping minimum width for a button combining optional icon + label + shortcut keys.
pub fn measure_shortcut_button_min_width_px(
    label: &str,
    has_icon: bool,
    shortcut_keys: &[&str],
) -> f32 {
    let pad_x = 24.0f32; // 12px left + 12px right
    let icon_w = if has_icon { 15.0 + 6.0 } else { 0.0 };
    let label_w = estimate_single_line_width_px(label, TYPE_BODY);
    let keys_w = if shortcut_keys.is_empty() {
        0.0
    } else {
        8.0 + measure_keycap_row_width_px(shortcut_keys)
    };
    (pad_x + icon_w + label_w + keys_w).ceil()
}

/// Zero-glow tactile shadows: subtle bottom contact line + top bevel (strictly no colored glow).
fn button_tactile_shadows(kind: ButtonKind, tokens: &CoopThemeTokens) -> Vec<BoxShadow> {
    match kind {
        ButtonKind::Ghost => Vec::new(),
        ButtonKind::Primary => vec![
            BoxShadow {
                color: hsla(0.0, 0.0, 0.0, if tokens.dark { 0.24 } else { 0.12 }),
                offset: point(px(0.0), px(1.0)),
                blur_radius: px(1.5),
                spread_radius: px(0.0),
                inset: false,
            },
            BoxShadow {
                color: hsla(0.0, 0.0, 1.0, 0.18),
                offset: point(px(0.0), px(1.0)),
                blur_radius: px(0.0),
                spread_radius: px(0.0),
                inset: true,
            },
        ],
        ButtonKind::Secondary => vec![
            BoxShadow {
                color: hsla(0.0, 0.0, 0.0, if tokens.dark { 0.18 } else { 0.05 }),
                offset: point(px(0.0), px(1.0)),
                blur_radius: px(1.0),
                spread_radius: px(0.0),
                inset: false,
            },
            BoxShadow {
                color: tokens.hl,
                offset: point(px(0.0), px(1.0)),
                blur_radius: px(0.0),
                spread_radius: px(0.0),
                inset: true,
            },
            BoxShadow {
                color: tokens.btn_bt,
                offset: point(px(0.0), px(-1.0)),
                blur_radius: px(0.0),
                spread_radius: px(0.0),
                inset: true,
            },
        ],
    }
}

pub fn coop_keycap(label: impl Into<SharedString>, tokens: &CoopThemeTokens, on_primary: bool) -> Div {
    let text: SharedString = label.into();
    let (bg, border, fg) = if on_primary {
        (
            hsla(0.0, 0.0, 1.0, 0.18),
            hsla(0.0, 0.0, 1.0, 0.28),
            tokens.pri_fg,
        )
    } else {
        (tokens.tile, tokens.btn_b, tokens.text_2)
    };
    div()
        .flex()
        .items_center()
        .justify_center()
        .flex_shrink_0()
        .whitespace_nowrap()
        .h(px(20.0))
        .px(px(6.0))
        .rounded(px(tokens.radius_keycap))
        .bg(bg)
        .border_1()
        .border_color(border)
        .shadow(button_tactile_shadows(ButtonKind::Secondary, tokens))
        .when(text.is_ascii(), |d| d.font_family(cached_mono_font()))
        .font_features(tabular_num_features())
        .text_size(fpx(TYPE_KEYCAP))
        .line_height(fpx(LH_KEYCAP))
        .font_weight(WEIGHT_UI_REGULAR)
        .text_color(fg)
        .child(text)
}

pub fn coop_keycap_row(keys: &[&str], tokens: &CoopThemeTokens, on_primary: bool) -> Div {
    let mut row = div()
        .flex()
        .flex_row()
        .items_center()
        .flex_shrink_0()
        .whitespace_nowrap()
        .gap(px(4.0));
    for key in keys {
        row = row.child(coop_keycap(*key, tokens, on_primary));
    }
    row
}

/// Zero-glow tactile button with strict weight-400 label and single-line nowrap layout.
pub fn coop_button(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    icon_name: Option<&str>,
    kind: ButtonKind,
    tokens: &CoopThemeTokens,
) -> Stateful<Div> {
    coop_shortcut_button(id, label, icon_name, &[], kind, tokens)
}

/// Non-wrapping adaptive button supporting long CJK labels and long multi-key shortcuts
/// (e.g. "启动主工具" + Ctrl+Alt+Shift+C) without ever line-breaking or overflowing.
pub fn coop_shortcut_button(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    icon_name: Option<&str>,
    shortcut_keys: &[&str],
    kind: ButtonKind,
    tokens: &CoopThemeTokens,
) -> Stateful<Div> {
    coop_shortcut_button_with_icon(
        id, label, icon_name.map(|name| coop_icon(name, 15.0)), shortcut_keys, kind, tokens,
    )
}

pub(crate) fn coop_shortcut_button_with_icon(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    icon: Option<Svg>,
    shortcut_keys: &[&str],
    kind: ButtonKind,
    tokens: &CoopThemeTokens,
) -> Stateful<Div> {
    let label_str: SharedString = label.into();
    let min_w = measure_shortcut_button_min_width_px(
        label_str.as_ref(),
        icon.is_some(),
        shortcut_keys,
    );
    let on_primary = kind == ButtonKind::Primary;
    let (bg, bg_hover, bg_press, fg, border) = match kind {
        ButtonKind::Primary => (
            tokens.pri,
            tokens.pri_h,
            tokens.pri_p,
            tokens.pri_fg,
            tokens.pri,
        ),
        ButtonKind::Secondary => (
            tokens.surface,
            tokens.hover,
            tokens.press,
            tokens.text,
            tokens.btn_b,
        ),
        ButtonKind::Ghost => (
            hsla(0.0, 0.0, 0.0, 0.0),
            tokens.hover,
            tokens.press,
            tokens.text_2,
            hsla(0.0, 0.0, 0.0, 0.0),
        ),
    };
    let shadows = button_tactile_shadows(kind, tokens);
    let keys_el: Option<AnyElement> = if shortcut_keys.is_empty() {
        None
    } else {
        Some(coop_keycap_row(shortcut_keys, tokens, on_primary).into_any_element())
    };

    let mut btn = div()
        .id(id)
        .tab_index(0)
        .focus_visible(|s| s.border_color(tokens.text))
        .cursor_pointer()
        .flex()
        .flex_row()
        .items_center()
        .justify_center()
        .flex_shrink_0()
        .whitespace_nowrap()
        .h(px(32.0))
        .min_w(px(min_w))
        .px(px(12.0))
        .gap(px(8.0))
        .rounded(px(tokens.radius_control))
        .bg(bg)
        .border_1()
        .border_color(border)
        .text_color(fg)
        .text_size(fpx(TYPE_BODY))
        .line_height(fpx(LH_BODY))
        .font_weight(WEIGHT_UI_REGULAR)
        .hover(move |s| s.bg(bg_hover))
        .active(move |s| s.bg(bg_press));

    if !shadows.is_empty() {
        btn = btn.shadow(shadows);
    }
    if let Some(icon) = icon {
        btn = btn.child(icon.text_color(fg));
    }
    btn = btn.child(
        div()
            .flex_shrink_0()
            .whitespace_nowrap()
            .child(label_str),
    );
    if let Some(keys) = keys_el {
        btn = btn.child(keys);
    }
    btn
}

#[derive(Clone, Copy, PartialEq)]
struct Segment {
    left: f32,
    width: f32,
}

#[derive(Clone, Copy)]
struct Slide {
    from: Segment,
    to: Segment,
    start: Instant,
}

impl Slide {
    fn at(self, now: Instant) -> Segment {
        let t = (now.duration_since(self.start).as_secs_f32() / 0.24).min(1.0);
        // Ease out with a short, lightly overshooting return.
        let u = t - 1.0;
        let progress = 1.0 + u * u * (1.65 * u + 0.65);
        Segment {
            left: self.from.left + (self.to.left - self.from.left) * progress,
            width: self.from.width + (self.to.width - self.from.width) * progress,
        }
    }
}

/// A controlled segmented bar. An out-of-range index leaves the track empty.
/// Its thumb is painted behind the buttons, so it never captures input or focus.
pub fn coop_segmented_control(
    id: impl Into<ElementId>,
    labels: &[&str],
    selected: usize,
    tokens: &CoopThemeTokens,
    on_select: impl Fn(&usize, &mut Window, &mut App) + 'static,
) -> Stateful<Div> {
    segmented_with_padding(id, labels, selected, tokens, 12., on_select)
}

pub(crate) fn segmented_with_padding(
    id: impl Into<ElementId>,
    labels: &[&str],
    selected: usize,
    tokens: &CoopThemeTokens,
    padding: f32,
    on_select: impl Fn(&usize, &mut Window, &mut App) + 'static,
) -> Stateful<Div> {
    let mut left = 2.0;
    let mut target = None;
    let on_select = Rc::new(on_select);
    let mut buttons = Vec::with_capacity(labels.len());
    for (index, label) in labels.iter().enumerate() {
        let width = estimate_single_line_width_px(label, TYPE_BODY) + 2. * padding;
        let active = index == selected;
        if active {
            target = Some(Segment { left, width });
        }
        left += width;
        let select = on_select.clone();
        buttons.push(
            div()
                .id(("segment", index))
                .tab_index(0)
                .cursor_pointer()
                .flex()
                .items_center()
                .justify_center()
                .flex_shrink_0()
                .whitespace_nowrap()
                .w(px(width))
                .h(px(30.0))
                .rounded(px(tokens.radius_control))
                .text_size(fpx(TYPE_BODY))
                .line_height(fpx(LH_BODY))
                .font_weight(if active {
                    WEIGHT_HEADING_SEMIBOLD
                } else {
                    WEIGHT_UI_REGULAR
                })
                .text_color(if active { tokens.text } else { tokens.text_2 })
                .hover(|s| if active { s } else { s.bg(tokens.hover) })
                .active(|s| s.bg(tokens.press))
                .focus_visible(|s| s.border_1().border_color(tokens.text))
                .on_click(move |_, window, cx| select(&index, window, cx))
                .child(label.to_string()),
        );
    }
    let mut bar = div()
        .id(id)
        .relative()
        .flex()
        .flex_row()
        .flex_shrink_0()
        .rounded(px(tokens.radius_control + 2.0))
        .bg(tokens.tile)
        .p(px(2.0))
        .w(px(left + 2.0))
        .h(px(34.0));
    if let Some(to) = target {
        let radius = px(tokens.radius_control);
        let surface = tokens.surface;
        let rim = if tokens.dark { hsla(0., 0., 1., 0.10) } else { tokens.btn_b };
        let shadow = BoxShadow {
            color: hsla(0.0, 0.0, 0.0, if tokens.dark { 0.27 } else { 0.14 }),
            offset: point(px(0.0), px(1.0)),
            blur_radius: px(3.0),
            spread_radius: px(0.0),
            inset: false,
        };
        bar = bar.child(
            canvas(
                move |_, window, cx| {
                    let visible = window.is_visible()
                        && !crate::standby::is_hidden(window.window_handle().window_id(), cx);
                    window.with_global_id("segment-thumb".into(), |id, window| {
                        window.with_element_state(id, |previous: Option<Slide>, window| {
                            let now = Instant::now();
                            let mut slide = previous.unwrap_or(Slide { from: to, to, start: now });
                            if slide.to != to {
                                let from = if !visible
                                    || crate::win32_host::is_reduced_motion_enabled()
                                {
                                    to
                                } else {
                                    slide.at(now)
                                };
                                slide = Slide { from, to, start: now };
                            }
                            if !visible {
                                slide.from = slide.to;
                            }
                            let current = slide.at(now);
                            if visible
                                && slide.from != slide.to
                                && now.duration_since(slide.start).as_millis() < 240
                            {
                                window.request_animation_frame();
                            }
                            (current, slide)
                        })
                    })
                },
                move |bounds, thumb, window, _| {
                    let left = thumb.left.clamp(2.0, f32::from(bounds.size.width).max(4.0) - 2.0);
                    let width = thumb.width.min(f32::from(bounds.size.width) - left - 2.0);
                    if width <= 0.0 {
                        return;
                    }
                    let rect = Bounds::new(
                        bounds.origin + point(px(left), px(2.0)),
                        size(px(width), px(30.0)),
                    );
                    window.paint_drop_shadows(rect, radius.into(), &[shadow]);
                    window.paint_quad(
                        fill(rect, surface)
                            .corner_radii(radius)
                            .border_widths(px(1.0))
                            .border_color(rim),
                    );
                },
            )
            .absolute()
            .top(px(0.0))
            .left(px(0.0))
            .size_full(),
        );
    }
    bar.children(buttons)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::theme::{ColorSchemeMode, ThemeVariant};

    #[test]
    fn secondary_bevel_lights_the_top_and_darkens_the_bottom() {
        for variant in [ThemeVariant::Clay, ThemeVariant::Blue] {
            for dark in [false, true] {
                let tokens = CoopThemeTokens::resolve(variant, ColorSchemeMode::System, dark);
                let shadows = button_tactile_shadows(ButtonKind::Secondary, &tokens);
                let mut edges = shadows.iter().filter(|s| s.inset);
                let top = edges.next().unwrap();
                let bottom = edges.next().unwrap();
                assert_eq!((top.offset.y, top.color), (px(1.0), tokens.hl));
                assert_eq!((bottom.offset.y, bottom.color), (px(-1.0), tokens.btn_bt));
                assert_eq!(tokens.hl.a, if dark { 0.05 } else { 0.75 });
                assert!(edges.next().is_none());
            }
        }
    }

    #[test]
    fn segmented_thumb_changes_position_and_width_together() {
        let start = Instant::now();
        let slide = Slide {
            from: Segment { left: 2.0, width: 52.0 },
            to: Segment { left: 106.0, width: 79.0 },
            start,
        };
        let early = slide.at(start + std::time::Duration::from_millis(48));
        assert!(early.left > slide.from.left && early.left < slide.to.left);
        assert!(early.width > slide.from.width && early.width < slide.to.width);
        assert!(slide.at(start + std::time::Duration::from_millis(240)) == slide.to);
    }
}
