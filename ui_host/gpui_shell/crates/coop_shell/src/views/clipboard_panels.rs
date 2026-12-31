// Purpose: Clipboard row card and embedded TextExpander phrase editor sub-panels.
// Entry: render_clipboard_row(), ClipboardDrawerView::render_phrases_tab().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_panels.rs (N-05 WRITE_LOCK).
// Ownership: Submodule of clipboard.rs sharing ClipboardDrawerView UI state.
// Thread: UI-Thread GPUI render pass; dispatches commands through ClipboardDrawerView helpers.
// Failure: Pure UI builders; all backend mutations report real ACK outcomes via parent view.

use gpui_kit::{img, ObjectFit, RenderImage, StyledImage as _};

use super::*;
use crate::typography::{cached_mono_font, WEIGHT_UI_REGULAR};

pub(super) const CLIPBOARD_ROW_H: f32 = 72.0;
pub(super) const ROW_PAD_Y: f32 = 6.0;
pub(super) const TEXT_LINE_H: f32 = 18.0;
pub(super) const TEXT_META_GAP: f32 = 2.0;
pub(super) const HOVER_TOP: f32 = 4.0;
pub(super) const HOVER_H: f32 = 32.0;

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) struct TextRowModel {
    pub body: String,
    pub kind_badge: String,
    pub is_rich: bool,
    pub stamp: String,
    pub remark: String,
    pub group: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) struct ImageRowModel {
    pub custom_name: String,
    pub dim_badge: String,
    pub stamp: String,
    pub group: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) struct FilesRowModel {
    pub leaf: String,
    pub extra_count: Option<String>,
    pub remark: String,
    pub stamp: String,
    pub parent_dir: String,
    pub group: String,
}

pub(super) fn build_text_row_model(
    entry: &ClipboardEntry,
    i18n: &crate::i18n::I18nCatalog,
) -> TextRowModel {
    let kind_text = kind_label(&entry.kind, i18n);
    let cleaned = media::clean_body_preview(&entry.preview);
    let remark = entry.name.trim().to_string();
    let body = if !cleaned.is_empty() {
        cleaned
    } else if !remark.is_empty() {
        remark.clone()
    } else {
        kind_text.clone()
    };
    let is_rich = matches!(entry.kind.as_str(), "html" | "rtf");
    let kind_badge = if is_rich {
        entry.kind.to_ascii_uppercase()
    } else {
        kind_text
    };
    TextRowModel {
        body,
        kind_badge,
        is_rich,
        stamp: time_clear::format_exact_local_time(entry.time, false),
        remark,
        group: entry.group.trim().to_string(),
    }
}

pub(super) fn build_image_row_model(entry: &ClipboardEntry) -> ImageRowModel {
    let fmt = entry.kind.to_ascii_uppercase();
    let dim_badge = if entry.width > 0 && entry.height > 0 {
        format!("{} × {} · {fmt}", entry.width, entry.height)
    } else {
        fmt
    };
    ImageRowModel {
        custom_name: entry.name.trim().to_string(),
        dim_badge,
        stamp: time_clear::format_exact_local_time(entry.time, false),
        group: entry.group.trim().to_string(),
    }
}

pub(super) fn build_files_row_model(
    entry: &ClipboardEntry,
    i18n: &crate::i18n::I18nCatalog,
) -> FilesRowModel {
    let (raw_leaf, parent_dir, count) = media::split_file_summary(entry);
    let (leaf, extra_count) = if raw_leaf.is_empty() {
        (kind_label(&entry.kind, i18n), None)
    } else {
        let extra = (count > 1)
            .then(|| format_files_summary("", count, i18n).trim().to_string())
            .filter(|s| !s.is_empty());
        (raw_leaf, extra)
    };
    FilesRowModel {
        leaf,
        extra_count,
        remark: entry.name.trim().to_string(),
        stamp: time_clear::format_exact_local_time(entry.time, false),
        parent_dir,
        group: entry.group.trim().to_string(),
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) enum RowActionKind {
    Paste,
    Pin,
    Queue,
    Rename,
    Group,
    Delete,
}

pub(super) const ROW_CHECKBOX_SIZE_PX: f32 = 16.0;
pub(super) const ROW_CHECKBOX_ICON_PX: f32 = 11.0;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) struct RowDisplayState {
    pub show_checkbox: bool,
    pub checkbox_checked: bool,
    pub show_keyboard_indicator: bool,
    pub show_actions: bool,
    pub show_trailing_meta: bool,
}

pub(super) fn should_show_row_actions(
    hovered: bool,
    drag_active: bool,
    multi_select_mode: bool,
) -> bool {
    hovered && !drag_active && !multi_select_mode
}

pub(super) fn compute_row_display_state(
    selected: bool,
    multi_select_mode: bool,
    multi_selected: bool,
    hovered: bool,
    drag_active: bool,
) -> RowDisplayState {
    let in_multi = multi_select_mode || multi_selected;
    let show_actions = should_show_row_actions(hovered, drag_active, in_multi);
    RowDisplayState {
        show_checkbox: in_multi,
        checkbox_checked: multi_selected,
        show_keyboard_indicator: selected,
        show_actions,
        show_trailing_meta: !show_actions,
    }
}

pub(super) struct RowRenderState<'a> {
    pub dpi_scale: f32,
    pub idx: usize,
    pub entry: &'a ClipboardEntry,
    pub selected: bool,
    pub multi_select_mode: bool,
    pub explicit_multi_select: bool,
    pub multi_selected: bool,
    pub hovered: bool,
    pub hovered_action: Option<RowActionKind>,
    pub drag_active: bool,
    pub queue_pos: Option<usize>,
    pub thumb: Option<Arc<RenderImage>>,
    pub thumb_loading: bool,
}

pub(super) fn render_clipboard_row(
    state: RowRenderState<'_>,
    i18n: &crate::i18n::I18nCatalog,
    tokens: &CoopThemeTokens,
    entity: gpui_kit::WeakEntity<ClipboardDrawerView>,
) -> AnyElement {
    let RowRenderState {
        dpi_scale,
        idx,
        entry,
        selected,
        multi_select_mode,
        explicit_multi_select,
        multi_selected,
        hovered,
        hovered_action,
        drag_active,
        queue_pos,
        thumb,
        thumb_loading,
    } = state;
    let rtl = i18n.is_rtl();
    let entry_id = entry.id;
    let acrylic = acrylic_palette(tokens.dark);
    let display = compute_row_display_state(
        selected,
        multi_select_mode,
        multi_selected,
        hovered,
        drag_active,
    );
    let bg = if display.checkbox_checked {
        tokens.accent_soft
    } else if display.show_keyboard_indicator {
        acrylic.selected
    } else {
        gpui_kit::hsla(0.0, 0.0, 0.0, 0.0)
    };
    let bottom_border = if display.show_checkbox && display.checkbox_checked && display.show_keyboard_indicator {
        tokens.accent.opacity(0.45)
    } else {
        acrylic.divider
    };
    let hover_bg = acrylic.hover;

    let (e_down, e_check) = (entity.clone(), entity.clone());
    let content: AnyElement = match entry.kind.as_str() {
        "png" | "dib" => render_image_row_content(entry, thumb, thumb_loading, i18n, tokens),
        "files" => render_files_row_content(entry, i18n, tokens),
        _ => render_text_row_content(entry, i18n, tokens),
    };
    let trailing_meta = render_trailing_meta(entry, queue_pos, i18n, tokens);

    div()
        .id(SharedString::from(format!("clip-row-{entry_id}-{idx}")))
        .relative()
        .flex()
        .flex_row()
        .when(rtl, |d| d.flex_row_reverse())
        .items_center()
        .justify_between()
        .w_full()
        .h(px(CLIPBOARD_ROW_H))
        .overflow_hidden()
        .px(px(12.0))
        .py(px(ROW_PAD_Y))
        .gap(px(10.0))
        .bg(bg)
        .border_b_1()
        .border_color(bottom_border)
        .when(explicit_multi_select, |d| d.cursor_pointer())
        // Keep the background and actions together when a child takes the hitbox.
        .when(display.show_actions, |d| d.bg(hover_bg))
        .when(display.show_checkbox && !display.checkbox_checked, |d| d.hover(move |s| s.bg(hover_bg)))
        .when(display.show_keyboard_indicator, |d| {
            d.child(
                div()
                    .absolute()
                    .when(!rtl, |b| b.left(px(0.0)))
                    .when(rtl, |b| b.right(px(0.0)))
                    .top_1_2()
                    .mt(px(-14.0))
                    .w(px(3.0))
                    .h(px(28.0))
                    .rounded(px(1.5))
                    .bg(tokens.accent),
            )
        })
        .on_mouse_down(MouseButton::Left, move |ev: &MouseDownEvent, _w, cx| {
            let (pos, mods) = (ev.position, ev.modifiers);
            let _ = e_down.update(cx, |this, cx| {
                this.handle_row_mouse_down(idx, entry_id, pos, mods, cx);
            });
        })
        .when(display.show_checkbox, |d| {
            let checked = display.checkbox_checked;
            let box_border = if checked || display.show_keyboard_indicator {
                tokens.accent
            } else {
                tokens.text_2
            };
            d.child(
                div()
                    .id(SharedString::from(format!("clip-check-{entry_id}-{idx}")))
                    .cursor_pointer()
                    .flex()
                    .items_center()
                    .justify_center()
                    .flex_shrink_0()
                    .size(px(ROW_CHECKBOX_SIZE_PX))
                    .rounded(px(tokens.radius_keycap))
                    .bg(if checked { tokens.accent } else { tokens.surface })
                    .border_1()
                    .border_color(box_border)
                    .on_mouse_down(MouseButton::Left, move |ev: &MouseDownEvent, _w, cx| {
                        cx.stop_propagation();
                        let pos = ev.position;
                        let mut mods = ev.modifiers;
                        let _ = e_check.update(cx, |this, cx| {
                            if !this.explicit_multi_select && !mods.shift {
                                mods.control = true;
                            }
                            this.handle_row_mouse_down(idx, entry_id, pos, mods, cx);
                        });
                    })
                    .when(checked, |el| {
                        el.child(coop_icon("check", ROW_CHECKBOX_ICON_PX).text_color(tokens.pri_fg))
                    }),
            )
        })
        .child(content)
        // Keep the text column at the same width when the actions cover a badge.
        .when_some(trailing_meta, |d, meta| {
            d.child(meta.when(!display.show_trailing_meta, |el| el.opacity(0.)))
        })
        .when(display.show_actions, |d| {
            d.child(render_hover_action_strip(
                entry,
                queue_pos,
                hovered_action,
                dpi_scale,
                i18n,
                tokens,
                entity,
            ))
        })
        .into_any_element()
}

fn render_text_row_content(
    entry: &ClipboardEntry,
    i18n: &crate::i18n::I18nCatalog,
    tokens: &CoopThemeTokens,
) -> AnyElement {
    let rtl = i18n.is_rtl();
    let TextRowModel { body, kind_badge, is_rich, stamp, remark, group } =
        build_text_row_model(entry, i18n);
    let kind_el: AnyElement = if is_rich {
        div().flex_shrink_0().px(px(5.0)).rounded(px(tokens.radius_keycap))
            .bg(tokens.accent_soft).text_caption_regular()
            .text_color(tokens.accent).whitespace_nowrap().child(kind_badge).into_any_element()
    } else {
        div().flex_shrink_0().text_caption_regular()
            .text_color(tokens.text_2).whitespace_nowrap().child(kind_badge).into_any_element()
    };
    div()
        .flex().flex_row().when(rtl, |d| d.flex_row_reverse()).items_center()
        .flex_1().min_w_0().overflow_hidden().gap(px(10.0))
        .child(crate::primitives::coop_list_icon("clipboard-list", IconTileTone::Blue, tokens))
        .child(
            div()
                .flex().flex_col().flex_1().min_w_0().overflow_hidden()
                .when(rtl, |d| d.items_end().text_right()).gap(px(TEXT_META_GAP))
                .child(
                    div()
                        .w_full().min_w_0().overflow_hidden().line_clamp(2).text_ellipsis()
                        .when(rtl, |d| d.text_right())
                        .text_size(px(13.0)).line_height(px(TEXT_LINE_H))
                        .font_weight(WEIGHT_UI_REGULAR).text_color(tokens.text).child(body),
                )
                .child(
                    div()
                        .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                        .items_center().w_full().min_w_0().overflow_hidden().gap(px(5.0))
                        .child(kind_el)
                        .when(!stamp.is_empty(), |row| {
                            row.child(
                                div().flex_shrink_0().text_caption_regular().text_color(tokens.text_2)
                                    .font_features(tabular_num_features()).whitespace_nowrap().child(stamp),
                            )
                        })
                        .when(!remark.is_empty(), |row| {
                            row.child(
                                div().min_w_0().max_w(px(120.0)).truncate().when(rtl, |d| d.text_right())
                                    .px(px(5.0)).rounded(px(tokens.radius_keycap)).bg(tokens.accent_soft)
                                    .text_caption_regular().text_color(tokens.accent).child(remark),
                            )
                        })
                        .when(!group.is_empty(), |row| {
                            row.child(
                                div().min_w_0().truncate().when(rtl, |d| d.text_right())
                                    .text_caption_regular().text_color(tokens.text_2).child(group),
                            )
                        }),
                ),
        )
        .into_any_element()
}

fn render_image_row_content(
    entry: &ClipboardEntry,
    thumb: Option<Arc<RenderImage>>,
    thumb_loading: bool,
    i18n: &crate::i18n::I18nCatalog,
    tokens: &CoopThemeTokens,
) -> AnyElement {
    let rtl = i18n.is_rtl();
    let acrylic = acrylic_palette(tokens.dark);
    let ImageRowModel { custom_name, dim_badge, stamp, group } = build_image_row_model(entry);

    let thumb_visual: AnyElement = if let Some(image) = thumb {
        img(image).size_full().object_fit(ObjectFit::Contain).into_any_element()
    } else if thumb_loading {
        div()
            .flex().flex_col().items_center().justify_center().size_full().gap(px(5.0)).px(px(10.0))
            .child(div().w(px(40.0)).h(px(6.0)).rounded(px(3.0)).bg(acrylic.border))
            .child(div().w(px(28.0)).h(px(5.0)).rounded(px(2.5)).bg(acrylic.divider))
            .into_any_element()
    } else {
        coop_icon("image", 18.0).text_color(tokens.text_3).into_any_element()
    };

    div()
        .flex().flex_row().when(rtl, |d| d.flex_row_reverse()).items_center()
        .flex_1().min_w_0().overflow_hidden().gap(px(10.0))
        .child(
            div()
                .flex().items_center().justify_center().flex_shrink_0()
                .w(px(72.0)).h(px(48.0)).overflow_hidden()
                .rounded(px(tokens.radius_control)).bg(tokens.tile)
                .border_1().border_color(acrylic.border).child(thumb_visual),
        )
        .child(
            div()
                .flex().flex_col().flex_1().min_w_0().overflow_hidden()
                .when(rtl, |d| d.items_end().text_right()).gap(px(4.0))
                .child(
                    div()
                        .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                        .items_center().w_full().min_w_0().overflow_hidden().gap(px(6.0))
                        .when(!custom_name.is_empty(), |row| {
                            row.child(
                                div().min_w_0().truncate().when(rtl, |d| d.text_right())
                                    .text_ui_regular().text_color(tokens.text).child(custom_name),
                            )
                        })
                        .child(
                            div()
                                .flex_shrink_0().px(px(6.0)).py(px(1.0))
                                .rounded(px(tokens.radius_keycap)).bg(tokens.tile)
                                .font_family(cached_mono_font()).font_features(tabular_num_features())
                                .text_caption_regular().text_color(tokens.text)
                                .whitespace_nowrap().child(dim_badge),
                        ),
                )
                .child(
                    div()
                        .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                        .items_center().w_full().min_w_0().gap(px(5.0)).overflow_hidden()
                        .text_caption_regular().text_color(tokens.text_2)
                        .when(!stamp.is_empty(), |row| {
                            row.child(
                                div().flex_shrink_0().whitespace_nowrap()
                                    .font_features(tabular_num_features()).child(stamp),
                            )
                        })
                        .when(!group.is_empty(), |row| {
                            row.child(
                                div().min_w_0().truncate().when(rtl, |d| d.text_right()).child(group),
                            )
                        }),
                ),
        )
        .into_any_element()
}

fn render_files_row_content(
    entry: &ClipboardEntry,
    i18n: &crate::i18n::I18nCatalog,
    tokens: &CoopThemeTokens,
) -> AnyElement {
    let rtl = i18n.is_rtl();
    let FilesRowModel { leaf, extra_count, remark, stamp, parent_dir, group } =
        build_files_row_model(entry, i18n);

    div()
        .flex().flex_row().when(rtl, |d| d.flex_row_reverse()).items_center()
        .flex_1().min_w_0().overflow_hidden().gap(px(10.0))
        .child(crate::primitives::coop_list_icon("folder-open", IconTileTone::Amber, tokens))
        .child(
            div()
                .flex().flex_col().flex_1().min_w_0().overflow_hidden()
                .when(rtl, |d| d.items_end().text_right()).gap(px(4.0))
                .child(
                    div()
                        .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                        .items_center().w_full().min_w_0().overflow_hidden().gap(px(6.0))
                        .child(
                            div().min_w_0().truncate().when(rtl, |d| d.text_right())
                                .text_ui_regular().text_color(tokens.text).child(leaf),
                        )
                        .when_some(extra_count, |row, extra| {
                            row.child(
                                div().flex_shrink_0().whitespace_nowrap()
                                    .font_features(tabular_num_features())
                                    .text_caption_regular().text_color(tokens.text_2).child(extra),
                            )
                        })
                        .when(!remark.is_empty(), |row| {
                            row.child(
                                div().min_w_0().max_w(px(110.0)).truncate().when(rtl, |d| d.text_right())
                                    .px(px(5.0)).rounded(px(tokens.radius_keycap)).bg(tokens.accent_soft)
                                    .text_caption_regular().text_color(tokens.accent).child(remark),
                            )
                        }),
                )
                .child(
                    div()
                        .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                        .items_center().w_full().min_w_0().overflow_hidden().gap(px(5.0))
                        .when(!stamp.is_empty(), |row| {
                            row.child(
                                div().flex_shrink_0().text_caption_regular().text_color(tokens.text_2)
                                    .font_features(tabular_num_features()).whitespace_nowrap().child(stamp),
                            )
                        })
                        .when(!parent_dir.is_empty(), |row| {
                            row.child(
                                div().min_w_0().truncate().when(rtl, |d| d.text_right())
                                    .text_caption_regular().text_color(tokens.text_2).child(parent_dir),
                            )
                        })
                        .when(!group.is_empty(), |row| {
                            row.child(
                                div().min_w_0().max_w(px(110.0)).truncate().when(rtl, |d| d.text_right())
                                    .text_caption_regular().text_color(tokens.text_2).child(group),
                            )
                        }),
                ),
        )
        .into_any_element()
}

fn render_trailing_meta(
    entry: &ClipboardEntry,
    queue_pos: Option<usize>,
    i18n: &crate::i18n::I18nCatalog,
    tokens: &CoopThemeTokens,
) -> Option<gpui_kit::Div> {
    if !entry.pinned && queue_pos.is_none() {
        return None;
    }
    let rtl = i18n.is_rtl();
    Some(
        div()
            .flex()
            .flex_row()
            .when(rtl, |d| d.flex_row_reverse())
            .flex_shrink_0()
            .items_center()
            .gap(px(4.0))
            .when(entry.pinned, |row| {
                row.child(coop_icon("tool-pin", 11.0).text_color(tokens.accent))
            })
            .when_some(queue_pos, |row, pos| {
                row.child(
                    div()
                        .px(px(5.0))
                        .rounded(px(tokens.radius_keycap))
                        .bg(tokens.accent_soft)
                        .text_caption_regular()
                        .text_color(tokens.accent)
                        .font_features(tabular_num_features())
                        .whitespace_nowrap()
                        .child(format!("#{}", pos + 1)),
                )
            }),
    )
}

pub(super) fn row_action_hint(
    kind: RowActionKind,
    pinned: bool,
    queued: bool,
    i18n: &crate::i18n::I18nCatalog,
) -> String {
    match kind {
        RowActionKind::Paste => i18n.tr("clipboard.actionPaste", "Paste"),
        RowActionKind::Pin => clip_text(
            if pinned {
                ClipText::ActionUnpin
            } else {
                ClipText::ActionPin
            },
            i18n,
        )
        .to_string(),
        RowActionKind::Queue => clip_text(
            if queued {
                ClipText::ActionQueueRemove
            } else {
                ClipText::ActionQueueAdd
            },
            i18n,
        )
        .to_string(),
        RowActionKind::Rename => clip_text(ClipText::ActionRename, i18n).to_string(),
        RowActionKind::Group => clip_text(ClipText::ActionGroup, i18n).to_string(),
        RowActionKind::Delete => clip_text(ClipText::ActionDelete, i18n).to_string(),
    }
}

#[path = "clipboard_actions.rs"]
mod actions;
use actions::render_hover_action_strip;

impl ClipboardDrawerView {
    pub(super) fn render_phrases_tab(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = Arc::clone(&self.ctx.i18n);
        let rtl = i18n.is_rtl();
        let rules_count = self.rules.len();
        let confirm_id = self.confirm_remove_rule_id.clone();
        let tokens_copy = *tokens;
        let entity = cx.entity().downgrade();
        let i18n_row = Arc::clone(&i18n);

        let acrylic = acrylic_palette(tokens.dark);
        let exp_toggling = self.requests.expander_toggle_rev != 0;
        let list_area: AnyElement = if rules_count == 0 {
            div()
                .flex()
                .flex_col()
                .items_center()
                .justify_center()
                .w_full()
                .h(px(210.0))
                .rounded(px(tokens.radius_card))
                .bg(acrylic.bar)
                .gap(px(8.0))
                .child(coop_icon("tool-phrase", 22.0).text_color(tokens.text_3))
                .child(
                    div()
                        .text_ui_regular()
                        .text_color(tokens.text_2)
                        .child(clip_text(ClipText::EmptyPhrases, &i18n)),
                )
                .into_any_element()
        } else {
            coop_virtual_list_shell(
                "exp-rules-list",
                rules_count,
                210.0,
                &self.rules_scroll,
                tokens,
                move |range, _, cx| {
                    let Some(view) = entity.upgrade() else {
                        return Vec::new();
                    };
                    let rules = &view.read(cx).rules;
                    range
                        .filter_map(|idx| {
                            let rule = rules.get(idx)?;
                            Some(render_rule_row(
                                rule,
                                confirm_id.as_deref() == Some(rule.id.as_str()),
                                &i18n_row,
                                &tokens_copy,
                                entity.clone(),
                            ))
                        })
                        .collect()
                },
            )
            .into_any_element()
        };

        div()
            .flex()
            .flex_col()
            .flex_1()
            .min_h_0()
            .w_full()
            .gap(px(8.0))
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .justify_between()
                    .w_full()
                    .px(px(10.0))
                    .py(px(7.0))
                    .rounded(px(tokens.radius_control))
                    .bg(acrylic.bar)
                    .border_b_1()
                    .border_color(acrylic.divider)
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .gap(px(8.0))
                            .child(
                                div()
                                    .text_ui_regular()
                                    .text_color(tokens.text)
                                    .child(clip_text(ClipText::AutoExpand, &i18n)),
                            )
                            .child(
                                coop_switch("exp-toggle", self.expander_enabled, exp_toggling, tokens).on_click(
                                    cx.listener(|this, _, _, cx| {
                                        if this.requests.expander_toggle_rev != 0 {
                                            return;
                                        }
                                        let prev = this.expander_enabled;
                                        let next = !prev;
                                        this.expander_enabled = next;
                                        let op = if next { "start" } else { "stop" };
                                        this.dispatch_toggle_cmd(
                                            "TextExpander",
                                            KernelCommand::Summon {
                                                tool_id: TEXT_EXPANDER_TOOL_ID,
                                                payload: op.to_string(),
                                            },
                                            requests::ToggleRollback::Expander(prev),
                                            cx,
                                        );
                                    }),
                                ),
                            ),
                    )
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .gap(px(4.0))
                            .child(
                                coop_button(
                                    "exp-new-rule",
                                    clip_text(ClipText::NewRule, &i18n),
                                    Some("act-text"),
                                    ButtonKind::Ghost,
                                    tokens,
                                )
                                .on_click(cx.listener(|this, _, window, cx| {
                                    this.reset_draft_rule();
                                    this.trigger_edit.focus(window, cx);
                                    cx.notify();
                                })),
                            ),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_col()
                    .w_full()
                    .p(px(10.0))
                    .gap(px(6.0))
                    .rounded(px(tokens.radius_card))
                    .bg(acrylic.bar)
                    .border_b_1()
                    .border_color(acrylic.divider)
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .gap(px(6.0))
                            .child(
                                div()
                                    .flex_1()
                                    .min_w_0()
                                    .bg(tokens.surface)
                                    .border_1()
                                    .border_color(tokens.btn_b)
                                    .rounded(px(tokens.radius_control))
                                    .child(self.trigger_edit.element(tokens)),
                            )
                            .child(
                                div()
                                    .flex_1()
                                    .min_w_0()
                                    .bg(tokens.surface)
                                    .border_1()
                                    .border_color(tokens.btn_b)
                                    .rounded(px(tokens.radius_control))
                                    .child(self.label_edit.element(tokens)),
                            ),
                    )
                    .child(
                        div()
                            .h(px(88.))
                            .flex_shrink_0()
                            .bg(tokens.surface)
                            .border_1()
                            .border_color(tokens.btn_b)
                            .rounded(px(tokens.radius_control))
                            .child(self.replacement_edit.element(tokens)),
                    )
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .flex_wrap()
                            .items_center()
                            .gap(px(4.0))
                            .child(self.render_rule_flag(
                                "exp-opt-en",
                                clip_text(ClipText::RuleEnabled, &i18n),
                                self.draft_rule.enabled,
                                tokens,
                                cx.listener(|this, _, _, cx| {
                                    this.draft_rule.enabled = !this.draft_rule.enabled;
                                    cx.notify();
                                }),
                            ))
                            .child(self.render_rule_flag(
                                "exp-opt-mode",
                                if self.draft_rule.mode == 0 {
                                    clip_text(ClipText::ModeImmediate, &i18n)
                                } else {
                                    clip_text(ClipText::ModeDelimiter, &i18n)
                                },
                                self.draft_rule.mode == 1,
                                tokens,
                                cx.listener(|this, _, _, cx| {
                                    this.draft_rule.mode = if this.draft_rule.mode == 0 { 1 } else { 0 };
                                    cx.notify();
                                }),
                            ))
                            .child(self.render_rule_flag(
                                "exp-opt-keep",
                                clip_text(ClipText::KeepDelim, &i18n),
                                self.draft_rule.keep_delimiter,
                                tokens,
                                cx.listener(|this, _, _, cx| {
                                    this.draft_rule.keep_delimiter = !this.draft_rule.keep_delimiter;
                                    cx.notify();
                                }),
                            ))
                            .child(self.render_rule_flag(
                                "exp-opt-case",
                                clip_text(ClipText::CaseMatch, &i18n),
                                self.draft_rule.case_sensitive,
                                tokens,
                                cx.listener(|this, _, _, cx| {
                                    this.draft_rule.case_sensitive = !this.draft_rule.case_sensitive;
                                    cx.notify();
                                }),
                            ))
                            .child(self.render_rule_flag(
                                "exp-opt-width",
                                clip_text(ClipText::WidthMatch, &i18n),
                                self.draft_rule.fullwidth_sensitive,
                                tokens,
                                cx.listener(|this, _, _, cx| {
                                    this.draft_rule.fullwidth_sensitive = !this.draft_rule.fullwidth_sensitive;
                                    cx.notify();
                                }),
                            )),
                    )
                    .when(!self.macros.is_empty(), |this| {
                        this.child(
                            div()
                                .flex()
                                .flex_row()
                                .when(rtl, |d| d.flex_row_reverse())
                                .flex_wrap()
                                .gap(px(4.0))
                                .children(self.macros.iter().take(15).enumerate().map(|(i, m)| {
                                    let macro_val = m.clone();
                                    coop_button(
                                        SharedString::from(format!("exp-macro-{i}")),
                                        m.clone(),
                                        None,
                                        ButtonKind::Secondary,
                                        tokens,
                                    )
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        this.draft_rule.replacement.push_str(&macro_val);
                                        this.fetch_preview(cx);
                                        cx.notify();
                                    }))
                                })),
                        )
                    })
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .justify_between()
                            .gap(px(6.0))
                            .child(
                                div()
                                    .flex_1()
                                    .min_w_0()
                                    .truncate()
                                    .text_caption_regular()
                                    .when(rtl, |d| d.text_right())
                                    .text_color(tokens.text_2)
                                    .child(if self.preview_text.is_empty() {
                                        SharedString::from(clip_text(ClipText::PreviewPlaceholder, &i18n))
                                    } else {
                                        SharedString::from(self.preview_text.clone())
                                    }),
                            )
                            .child(
                                div()
                                    .flex()
                                    .flex_row()
                                    .when(rtl, |d| d.flex_row_reverse())
                                    .gap(px(6.0))
                                    .child(
                                        coop_button(
                                            "exp-preview",
                                            clip_text(ClipText::PreviewBtn, &i18n),
                                            Some("eye"),
                                            ButtonKind::Secondary,
                                            tokens,
                                        )
                                        .on_click(cx.listener(|this, _, _, cx| {
                                            this.fetch_preview(cx);
                                        })),
                                    )
                                    .child(
                                        coop_button(
                                            "exp-save",
                                            i18n.tr("textExpander.saveRuleBtn", "Save Rule"),
                                            Some("check"),
                                            ButtonKind::Primary,
                                            tokens,
                                        )
                                        .on_click(cx.listener(|this, _, _, cx| {
                                            if this.draft_rule.trigger.trim().is_empty() {
                                                this.set_status(ClipboardStatus::NeedTrigger);
                                                cx.notify();
                                                return;
                                            }
                                            if this.draft_rule.id.trim().is_empty() || this.draft_rule.id == "rule_new" {
                                                let tag = &next_request_hex32()[..8];
                                                this.draft_rule.id = format!("rule_{tag}");
                                            }
                                            let payload = build_save_rule_payload(&this.draft_rule);
                                            this.dispatch_cmd(
                                                "SaveRule",
                                                KernelCommand::Summon {
                                                    tool_id: TEXT_EXPANDER_TOOL_ID,
                                                    payload,
                                                },
                                                true,
                                                cx,
                                            );
                                        })),
                                    ),
                            ),
                    ),
            )
            .child(list_area)
    }

    fn render_rule_flag(
        &self,
        id: &'static str,
        label: &'static str,
        active: bool,
        tokens: &CoopThemeTokens,
        on_click: impl Fn(&gpui_kit::ClickEvent, &mut Window, &mut gpui_kit::App) + 'static,
    ) -> impl IntoElement {
        let hover = tokens.hover;
        let press = tokens.press;
        let focus = tokens.text_2;
        div()
            .id(id)
            .tab_index(0)
            .cursor_pointer()
            .flex()
            .items_center()
            .gap(px(5.))
            .whitespace_nowrap()
            .h(px(28.))
            .px(px(6.))
            .rounded(px(tokens.radius_control))
            .hover(move |s| s.bg(hover))
            .active(move |s| s.bg(press))
            .focus_visible(move |s| s.border_b_1().border_color(focus))
            .text_caption_regular()
            .text_color(if active { tokens.text } else { tokens.text_2 })
            .on_click(on_click)
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_center()
                    .size(px(16.))
                    .rounded(px(tokens.radius_keycap))
                    .bg(if active { tokens.text } else { tokens.surface })
                    .border_1()
                    .border_color(tokens.text_2)
                    .when(active, |el| el.child(coop_icon("check", 12.).text_color(tokens.surface))),
            )
            .child(label)
    }
}

fn render_rule_row(
    rule: &TextExpanderRule,
    confirming: bool,
    i18n: &crate::i18n::I18nCatalog,
    tokens: &CoopThemeTokens,
    entity: gpui_kit::WeakEntity<ClipboardDrawerView>,
) -> AnyElement {
    let rtl = i18n.is_rtl();
    let rule_clone = rule.clone();
    let rule_id = rule.id.clone();
    let e_edit = entity.clone();
    let e_del = entity.clone();
    let e_cancel = entity;
    let acrylic = acrylic_palette(tokens.dark);
    let mode_text = if rule.mode == 0 {
        clip_text(ClipText::ModeImmediate, i18n)
    } else {
        clip_text(ClipText::ModeDelimiter, i18n)
    };
    let heading = if rule.label.trim().is_empty() {
        rule.trigger.clone()
    } else {
        format!("{} · {}", rule.trigger, rule.label)
    };
    div()
        .id(SharedString::from(format!("rule-row-{}", rule.id)))
        .flex()
        .flex_row()
        .when(rtl, |d| d.flex_row_reverse())
        .items_center()
        .justify_between()
        .w_full()
        .h(px(52.0))
        .px(px(12.0))
        .gap(px(8.0))
        .border_b_1()
        .border_color(acrylic.divider)
        .hover(move |s| s.bg(acrylic.hover))
        .child(
            div()
                .flex()
                .flex_col()
                .flex_1()
                .min_w_0()
                .when(rtl, |d| d.items_end().text_right())
                .child(
                    div()
                        .max_w_full()
                        .truncate()
                        .text_ui_regular()
                        .text_color(if rule.enabled { tokens.text } else { tokens.text_3 })
                        .child(heading),
                )
                .child(
                    div()
                        .max_w_full()
                        .truncate()
                        .text_caption_regular()
                        .text_color(tokens.text_2)
                        .child(format!("{mode_text} → {}", rule.replacement)),
                ),
        )
        .child(
            div()
                .flex()
                .flex_row()
                .when(rtl, |d| d.flex_row_reverse())
                .gap(px(4.0))
                .when(confirming, |d| {
                    let rule_id_c = rule.id.clone();
                    d.child(
                        coop_button(
                            SharedString::from(format!("rule-cancel-{rule_id_c}")),
                            i18n.tr("common.cancel", "Cancel"),
                            None,
                            ButtonKind::Ghost,
                            tokens,
                        )
                        .on_click(move |_, _, cx| {
                            let _ = e_cancel.update(cx, |this, cx| {
                                this.confirm_remove_rule_id = None;
                                cx.notify();
                            });
                        }),
                    )
                })
                .child(
                    coop_button(
                        SharedString::from(format!("rule-edit-{}", rule.id)),
                        i18n.tr("common.edit", "Edit"),
                        None,
                        ButtonKind::Secondary,
                        tokens,
                    )
                    .on_click(move |_, _, cx| {
                        let r = rule_clone.clone();
                        let _ = e_edit.update(cx, |this, cx| {
                            this.draft_rule = r;
                            this.input_mode = InlineInputMode::RuleTrigger;
                            this.fetch_preview(cx);
                            cx.notify();
                        });
                    }),
                )
                .child(
                    coop_button(
                        SharedString::from(format!("rule-del-{}", rule.id)),
                        if confirming {
                            i18n.tr("common.confirm", "Confirm")
                        } else {
                            i18n.tr("common.delete", "Delete")
                        },
                        None,
                        if confirming {
                            ButtonKind::Secondary
                        } else {
                            ButtonKind::Ghost
                        },
                        tokens,
                    )
                    .on_click(move |_, _, cx| {
                        let id = rule_id.clone();
                        let _ = e_del.update(cx, |this, cx| {
                            if this.confirm_remove_rule_id.as_deref() == Some(id.as_str()) {
                                this.confirm_remove_rule_id = None;
                                let payload = build_remove_rule_payload(&id);
                                this.dispatch_cmd(
                                    "RemoveRule",
                                    KernelCommand::Summon {
                                        tool_id: TEXT_EXPANDER_TOOL_ID,
                                        payload,
                                    },
                                    true,
                                    cx,
                                );
                            } else {
                                this.confirm_remove_rule_id = Some(id);
                                this.set_status(ClipboardStatus::ConfirmRemoveRule);
                                cx.notify();
                            }
                        });
                    }),
                ),
        )
        .into_any_element()
}
