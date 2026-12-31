// Purpose: Stable six-action clipboard row controls and independently positioned hints.
// Entry: render_hover_action_strip, compute_action_strip_layout.
// Scope: History row actions and localized layout budgets.
// Ownership: Buttons capture a weak drawer handle and validate the row before dispatch.
// Thread: GPUI render and event callbacks on the UI thread.
// Failure: Ignore stale actions and report command failures through the drawer.

use super::*;

fn set_row_action_hover(
    this: &mut ClipboardDrawerView,
    entry_id: i64,
    kind: RowActionKind,
    over: bool,
    cx: &mut Context<ClipboardDrawerView>,
) {
    if !this.can_act_on_row(entry_id) {
        return;
    }
    if this.pointer.update_action(entry_id, kind, over) {
        cx.notify();
    }
}

fn row_action_slot(
    id: SharedString,
    icon: &'static str,
    active: bool,
    hovered_action: Option<RowActionKind>,
    entry_id: i64,
    kind: RowActionKind,
    tokens: &CoopThemeTokens,
    hover_bg: Hsla,
    entity: gpui_kit::WeakEntity<ClipboardDrawerView>,
) -> gpui_kit::Stateful<gpui_kit::Div> {
    let is_hovered = hovered_action == Some(kind);
    let transparent = gpui_kit::hsla(0.0, 0.0, 0.0, 0.0);
    let (slot_bg, slot_hover, slot_border, icon_fg) = if active {
        (
            tokens.accent_soft,
            tokens.accent_soft,
            tokens.accent.opacity(0.28),
            tokens.accent,
        )
    } else if is_hovered {
        (hover_bg, hover_bg, transparent, tokens.text)
    } else {
        (transparent, hover_bg, transparent, tokens.text_2)
    };
    let press_bg = tokens.press;
    div()
        .id(id)
        .cursor_pointer()
        .flex()
        .items_center()
        .justify_center()
        .flex_shrink_0()
        .size(px(ACTION_SLOT_SIZE_PX))
        .rounded(px(tokens.radius_control))
        .bg(slot_bg)
        .border_1()
        .border_color(slot_border)
        .hover(move |s| s.bg(slot_hover))
        .active(move |s| s.bg(press_bg))
        .on_hover(move |over, _, cx| {
            let _ = entity.update(cx, |this, cx| {
                set_row_action_hover(this, entry_id, kind, *over, cx)
            });
        })
        .child(coop_icon(icon, 14.0).text_color(icon_fg))
}

const ROW_STRIP_HOST_W_PX: f32 = DRAWER_W - 2.0 - render::DRAWER_BODY_PAD_PX * 2.0 - 2.0;
const STRIP_EDGE_INSET_PX: f32 = 10.0;
const STRIP_BORDER_PX: f32 = 1.0;
const STRIP_PAD_X_PX: f32 = 4.0;
const STRIP_BTN_GAP_PX: f32 = 2.0;
const ACTION_SLOT_SIZE_PX: f32 = 26.0;
const PASTE_PAD_X_PX: f32 = 10.0;
const STRIP_HINT_GAP_PX: f32 = 6.0;
const HINT_PAD_X_PX: f32 = 8.0;
const STRIP_MAX_GLYPH_FACTOR: f32 = 1.10;

#[derive(Debug, Clone, Copy, PartialEq)]
struct ActionStripLayout {
    rtl: bool,
    strip_w: f32,
    paste_w: f32,
    dock_w: f32,
    hint_offset: f32,
    hint_max_w: f32,
    hint_text_max_w: f32,
    hint_w: Option<f32>,
}

fn compute_action_strip_layout(
    paste_label: &str,
    hint_label: Option<&str>,
    rtl: bool,
    row_w: f32,
    dpi_scale: f32,
    glyph_factor: f32,
) -> ActionStripLayout {
    use crate::{
        primitives::button::estimate_single_line_width_px,
        typography::{TYPE_BODY, TYPE_CAPTION},
    };
    let paste_text_w =
        (estimate_single_line_width_px(paste_label, TYPE_BODY) * STRIP_MAX_GLYPH_FACTOR).ceil()
            + 2.0;
    let paste_w = (paste_text_w + (PASTE_PAD_X_PX + STRIP_BORDER_PX) * 2.0).max(52.0);
    let dock_w = (STRIP_BORDER_PX + STRIP_PAD_X_PX) * 2.0
        + paste_w
        + ACTION_SLOT_SIZE_PX * 5.0
        + STRIP_BTN_GAP_PX * 5.0;
    let hint_offset = dock_w + STRIP_HINT_GAP_PX;
    let hint_max_w =
        ((row_w - STRIP_EDGE_INSET_PX * 2.0).max(dock_w) - hint_offset).clamp(0.0, 168.0);
    let hint_chrome = (HINT_PAD_X_PX + STRIP_BORDER_PX) * 2.0;
    let (hint_text_max_w, can_show_hint) =
        ((hint_max_w - hint_chrome).max(0.0), hint_max_w >= 40.0);
    let strip_w = if can_show_hint {
        hint_offset + hint_max_w
    } else {
        dock_w
    };
    let hint_w = hint_label
        .filter(|s| can_show_hint && !s.trim().is_empty())
        .map(|text| {
            let scale = dpi_scale.max(1.0);
            let text_dip =
                (estimate_single_line_width_px(text, TYPE_CAPTION) * glyph_factor * scale).ceil()
                    / scale;
            (text_dip + (hint_chrome * scale).ceil() / scale).min(hint_max_w)
        });
    ActionStripLayout {
        rtl,
        strip_w,
        paste_w,
        dock_w,
        hint_offset,
        hint_max_w,
        hint_text_max_w,
        hint_w,
    }
}

fn begin_inline_row_edit(
    this: &mut ClipboardDrawerView,
    entry_id: i64,
    mode: InlineInputMode,
    current: String,
    window: &mut Window,
    cx: &mut Context<ClipboardDrawerView>,
) {
    if !this.can_act_on_row(entry_id) {
        return;
    }
    this.reset_pointer();
    (this.input_mode, this.inline_buffer) = (mode, current);
    client::activate_editor(CLIPBOARD_WINDOW_TITLE, window, cx);
    this.inline_edit.focus(window, cx);
    cx.notify();
}

pub(super) fn render_hover_action_strip(
    entry: &ClipboardEntry,
    queue_pos: Option<usize>,
    hovered_action: Option<RowActionKind>,
    dpi_scale: f32,
    i18n: &crate::i18n::I18nCatalog,
    tokens: &CoopThemeTokens,
    entity: gpui_kit::WeakEntity<ClipboardDrawerView>,
) -> AnyElement {
    let (acrylic, entry_id, pinned) = (acrylic_palette(tokens.dark), entry.id, entry.pinned);
    let (hover_bg, entry_name, entry_group) =
        (acrylic.hover, entry.name.clone(), entry.group.clone());
    let paste_label = i18n.tr("clipboard.actionPaste", "Paste");
    let hint_label = hovered_action.map(|k| row_action_hint(k, pinned, queue_pos.is_some(), i18n));
    let layout = compute_action_strip_layout(
        &paste_label,
        hint_label.as_deref(),
        i18n.is_rtl(),
        ROW_STRIP_HOST_W_PX,
        dpi_scale,
        STRIP_MAX_GLYPH_FACTOR,
    );
    let (rtl, hint_text) = (layout.rtl, hint_label.zip(layout.hint_w));
    let (e_paste, e_paste_h, e_pin, e_queue, e_rename, e_group, e_delete) = (
        entity.clone(),
        entity.clone(),
        entity.clone(),
        entity.clone(),
        entity.clone(),
        entity.clone(),
        entity.clone(),
    );
    let slot = |prefix: &str, icon: &'static str, active: bool, kind: RowActionKind| {
        row_action_slot(
            SharedString::from(format!("{prefix}-{entry_id}")),
            icon,
            active,
            hovered_action,
            entry_id,
            kind,
            tokens,
            hover_bg,
            entity.clone(),
        )
    };
    let paste_slot = coop_button(
        SharedString::from(format!("clip-paste-{entry_id}")),
        paste_label,
        None,
        ButtonKind::Primary,
        tokens,
    )
    .flex_shrink_0()
    .px(px(PASTE_PAD_X_PX))
    .min_w(px(layout.paste_w))
    .w(px(layout.paste_w))
    .h(px(ACTION_SLOT_SIZE_PX))
    .on_hover(move |over, _, cx| {
        let _ = e_paste_h.update(cx, |this, cx| {
            set_row_action_hover(this, entry_id, RowActionKind::Paste, *over, cx)
        });
    })
    .on_click(move |_, _, cx| {
        let _ = e_paste.update(cx, |this, cx| {
            if !this.can_act_on_row(entry_id) {
                return;
            }
            this.dispatch_cmd(
                "Paste",
                KernelCommand::Summon {
                    tool_id: CLIPBOARD_TOOL_ID,
                    payload: build_item_op_payload("paste", entry_id),
                },
                false,
                cx,
            );
        });
    });

    // Keep the 6-button dock independently anchored so hint changes never move any button.
    div()
        .absolute()
        .top(px(HOVER_TOP))
        .h(px(HOVER_H))
        .w(px(layout.strip_w))
        .when(!rtl, |d| d.right(px(STRIP_EDGE_INSET_PX)))
        .when(rtl, |d| d.left(px(STRIP_EDGE_INSET_PX)))
        .when_some(hint_text, |wrap, (label, hint_w)| {
            wrap.child(
                div()
                    .absolute()
                    .top(px(0.0))
                    .h(px(HOVER_H))
                    .min_w(px(hint_w))
                    .max_w(px(layout.hint_max_w))
                    .overflow_hidden()
                    .when(!rtl, |d| d.right(px(layout.hint_offset)))
                    .when(rtl, |d| d.left(px(layout.hint_offset)))
                    .px(px(HINT_PAD_X_PX))
                    .flex()
                    .justify_center()
                    .items_center()
                    .rounded(px(tokens.radius_control))
                    .bg(tokens.surface)
                    .border_1()
                    .border_color(acrylic.border)
                    .shadow_sm()
                    .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                    .child(
                        div()
                            .min_w_0()
                            .max_w(px(layout.hint_text_max_w))
                            .truncate()
                            .when(rtl, |d| d.text_right())
                            .text_caption_regular()
                            .text_color(tokens.text_2)
                            .whitespace_nowrap()
                            .child(label),
                    ),
            )
        })
        .child(
            div()
                .absolute()
                .top(px(0.0))
                .h(px(HOVER_H))
                .w(px(layout.dock_w))
                .overflow_hidden()
                .when(!rtl, |d| d.right(px(0.0)))
                .when(rtl, |d| d.left(px(0.0)))
                .px(px(STRIP_PAD_X_PX))
                .flex()
                .flex_row()
                .when(rtl, |d| d.flex_row_reverse())
                .items_center()
                .gap(px(STRIP_BTN_GAP_PX))
                .rounded(px(tokens.radius_control))
                .bg(tokens.surface)
                .border_1()
                .border_color(acrylic.border)
                .shadow_sm()
                .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                .child(paste_slot)
                .child(
                    slot("clip-pin", "tool-pin", pinned, RowActionKind::Pin).on_click(
                        move |_, _, cx| {
                            let _ = e_pin.update(cx, |this, cx| {
                                if !this.can_act_on_row(entry_id) {
                                    return;
                                }
                                this.dispatch_cmd(
                                    "Pin",
                                    KernelCommand::Summon {
                                        tool_id: CLIPBOARD_TOOL_ID,
                                        payload: build_pin_payload(entry_id, !pinned),
                                    },
                                    true,
                                    cx,
                                );
                            });
                        },
                    ),
                )
                .child(
                    slot(
                        "clip-q",
                        "tool-paste-queue",
                        queue_pos.is_some(),
                        RowActionKind::Queue,
                    )
                    .on_click(move |_, _, cx| {
                        let _ = e_queue.update(cx, |this, cx| {
                            if this.can_act_on_row(entry_id) {
                                this.toggle_in_queue(entry_id, cx);
                            }
                        });
                    }),
                )
                .child(
                    slot("clip-rn", "act-text", false, RowActionKind::Rename).on_click(
                        move |_, window, cx| {
                            let current = entry_name.clone();
                            let _ = e_rename.update(cx, |this, cx| {
                                begin_inline_row_edit(
                                    this,
                                    entry_id,
                                    InlineInputMode::Rename(entry_id),
                                    current,
                                    window,
                                    cx,
                                )
                            });
                        },
                    ),
                )
                .child(
                    slot(
                        "clip-grp",
                        "tool-pin-groups",
                        !entry_group.trim().is_empty(),
                        RowActionKind::Group,
                    )
                    .on_click(move |_, window, cx| {
                        let current = entry_group.clone();
                        let _ = e_group.update(cx, |this, cx| {
                            begin_inline_row_edit(
                                this,
                                entry_id,
                                InlineInputMode::Group(entry_id),
                                current,
                                window,
                                cx,
                            )
                        });
                    }),
                )
                .child(
                    slot("clip-del", "trash-2", false, RowActionKind::Delete).on_click(
                        move |_, _, cx| {
                            let _ = e_delete.update(cx, |this, cx| {
                                if this.can_act_on_row(entry_id) {
                                    this.delete_single_entry(entry_id, cx);
                                }
                            });
                        },
                    ),
                ),
        )
        .into_any_element()
}

#[cfg(test)]
mod strip_tests {
    use super::*;
    use crate::i18n::{I18nCatalog, LOCALE_SPECS};
    use crate::primitives::button::estimate_single_line_width_px;
    use crate::theme::{ColorSchemeMode, ThemeVariant};
    use crate::typography::{LH_CAPTION, TYPE_BODY, TYPE_CAPTION};
    const DPI_PROFILES: [(f32, f32); 4] = [(1.0, 1.0), (1.25, 1.06), (1.5, 1.08), (2.0, 1.10)];

    impl ActionStripLayout {
        fn dock_rect(&self, row_w: f32) -> (f32, f32) {
            if self.rtl {
                (STRIP_EDGE_INSET_PX, STRIP_EDGE_INSET_PX + self.dock_w)
            } else {
                let r = row_w - STRIP_EDGE_INSET_PX;
                (r - self.dock_w, r)
            }
        }
        fn button_rects(&self, row_w: f32) -> [(f32, f32); 6] {
            let ((dl, dr), inner) = (self.dock_rect(row_w), STRIP_BORDER_PX + STRIP_PAD_X_PX);
            let widths = [
                self.paste_w,
                ACTION_SLOT_SIZE_PX,
                ACTION_SLOT_SIZE_PX,
                ACTION_SLOT_SIZE_PX,
                ACTION_SLOT_SIZE_PX,
                ACTION_SLOT_SIZE_PX,
            ];
            let (mut out, mut x) = (
                [(0.0, 0.0); 6],
                if self.rtl { dr - inner } else { dl + inner },
            );
            for (slot, w) in out.iter_mut().zip(widths) {
                *slot = if self.rtl { (x - w, x) } else { (x, x + w) };
                x += if self.rtl {
                    -(w + STRIP_BTN_GAP_PX)
                } else {
                    w + STRIP_BTN_GAP_PX
                };
            }
            out
        }
        fn hint_rect(&self, row_w: f32) -> Option<(f32, f32)> {
            let (w, (dl, dr)) = (self.hint_w?, self.dock_rect(row_w));
            Some(if self.rtl {
                (dr + STRIP_HINT_GAP_PX, dr + STRIP_HINT_GAP_PX + w)
            } else {
                (dl - STRIP_HINT_GAP_PX - w, dl - STRIP_HINT_GAP_PX)
            })
        }
    }

    #[test]
    fn hover_strip_anchors_six_buttons_with_zero_jump_across_16_locales_and_dpis() {
        let kinds = [
            RowActionKind::Paste,
            RowActionKind::Pin,
            RowActionKind::Queue,
            RowActionKind::Rename,
            RowActionKind::Group,
            RowActionKind::Delete,
        ];
        let (row_w, long_hint) = (ROW_STRIP_HOST_W_PX, "W".repeat(80));
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let (rtl, paste) = (cat.is_rtl(), cat.tr("clipboard.actionPaste", "Paste"));
            assert_eq!(rtl, spec.code == "ar");
            for (dpi, gf) in DPI_PROFILES {
                let base = compute_action_strip_layout(&paste, None, rtl, row_w, dpi, gf);
                let (base_dock, base_btns) = (base.dock_rect(row_w), base.button_rects(row_w));
                assert!(
                    (estimate_single_line_width_px(&paste, TYPE_BODY) * gf * dpi).ceil() / dpi
                        <= base.paste_w - (PASTE_PAD_X_PX + STRIP_BORDER_PX) * 2.0
                );
                assert!(
                    base_dock.0 >= STRIP_EDGE_INSET_PX
                        && base_dock.1 <= row_w - STRIP_EDGE_INSET_PX
                        && base.hint_rect(row_w).is_none()
                );
                assert!(base_btns
                    .iter()
                    .all(|&(l, r)| l >= base_dock.0 && r <= base_dock.1));
                for w in base_btns.windows(2) {
                    assert!(
                        ((if rtl {
                            w[0].0 - w[1].1
                        } else {
                            w[1].0 - w[0].1
                        }) - STRIP_BTN_GAP_PX)
                            .abs()
                            < 0.01
                    );
                }
                let snap = |r: (f32, f32)| ((r.0 * dpi).round(), (r.1 * dpi).round());
                let verify = |hint: &str, full_fit: bool| {
                    let cur = compute_action_strip_layout(&paste, Some(hint), rtl, row_w, dpi, gf);
                    assert_eq!(
                        (cur.strip_w, cur.dock_w, cur.paste_w),
                        (base.strip_w, base.dock_w, base.paste_w)
                    );
                    assert_eq!(
                        (
                            cur.dock_rect(row_w),
                            cur.button_rects(row_w),
                            cur.button_rects(row_w).map(snap)
                        ),
                        (base_dock, base_btns, base_btns.map(snap))
                    );
                    let hr = cur.hint_rect(row_w).expect("hint must fit");
                    assert!(hr.0 >= STRIP_EDGE_INSET_PX && hr.1 <= row_w - STRIP_EDGE_INSET_PX);
                    assert!(
                        ((if rtl {
                            hr.0 - base_dock.1
                        } else {
                            base_dock.0 - hr.1
                        }) - STRIP_HINT_GAP_PX)
                            .abs()
                            < 0.01
                    );
                    if full_fit {
                        assert!(
                            (estimate_single_line_width_px(hint, TYPE_CAPTION) * gf * dpi).ceil()
                                / dpi
                                <= cur.hint_text_max_w,
                            "{} @{dpi}x: {hint}",
                            spec.code
                        );
                    }
                };
                for kind in kinds {
                    for (p, q) in [(false, false), (true, true)] {
                        verify(&row_action_hint(kind, p, q, &cat), true);
                    }
                }
                verify(&long_hint, false);
            }
        }
    }

    #[test]
    fn hover_strip_mirrors_rtl_clamps_narrow_rows_and_keeps_theme_and_vertical_clearance() {
        let row_w = ROW_STRIP_HOST_W_PX;
        let ltr = compute_action_strip_layout(
            "Paste",
            Some("Remove from queue"),
            false,
            row_w,
            1.5,
            1.08,
        );
        let rtl =
            compute_action_strip_layout("Paste", Some("Remove from queue"), true, row_w, 1.5, 1.08);
        let mirror = |a: (f32, f32), b: (f32, f32)| {
            (b.0 - (row_w - a.1)).abs() < 0.01 && (b.1 - (row_w - a.0)).abs() < 0.01
        };
        assert!(
            mirror(ltr.dock_rect(row_w), rtl.dock_rect(row_w))
                && mirror(ltr.hint_rect(row_w).unwrap(), rtl.hint_rect(row_w).unwrap())
        );
        for (lb, rb) in ltr
            .button_rects(row_w)
            .into_iter()
            .zip(rtl.button_rects(row_w))
        {
            assert!(mirror(lb, rb));
        }
        let narrow =
            compute_action_strip_layout("Paste", Some("Remove from queue"), false, 240.0, 1.0, 1.0);
        assert!(narrow.hint_rect(240.0).is_none() && narrow.strip_w == narrow.dock_w);
        let meta_top = (CLIPBOARD_ROW_H - 1.0 + TEXT_LINE_H + TEXT_META_GAP - LH_CAPTION) / 2.0;
        for (dpi, _) in DPI_PROFILES {
            assert!(((HOVER_TOP + HOVER_H) * dpi).ceil() <= (meta_top * dpi).floor());
        }
        for (variant, mode) in [
            (ThemeVariant::Clay, ColorSchemeMode::Light),
            (ThemeVariant::Clay, ColorSchemeMode::Dark),
            (ThemeVariant::Blue, ColorSchemeMode::Light),
            (ThemeVariant::Blue, ColorSchemeMode::Dark),
        ] {
            let t = CoopThemeTokens::resolve(variant, mode, false);
            assert!(
                t.radius_control > 0.0
                    && t.surface != t.accent
                    && acrylic_palette(t.dark).border != t.surface
            );
        }
    }
}
