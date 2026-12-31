// Purpose: Render the clipboard drawer header, history toolbar, virtual list and status bar.
// Entry: ClipboardDrawerView::render_header, render_history_toolbar, render_history_tab, impl Render.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_render.rs (N-05 WRITE_LOCK).
// Ownership: Borrows ClipboardDrawerView state and delegates row and phrase rendering to panels.
// Thread: UI-Thread GPUI render pass and event callbacks. Requests run through the drawer helpers.
// Failure: Shows the current clipboard status or command feedback without logging clipboard data.

use super::*;

#[cfg(test)]
pub(super) const DRAWER_INNER_W_PX: f32 = DRAWER_W - 2.0;
pub(super) const DRAWER_BODY_PAD_PX: f32 = 12.0;
#[cfg(test)]
pub(super) const DRAWER_CONTENT_W_PX: f32 = DRAWER_INNER_W_PX - DRAWER_BODY_PAD_PX * 2.0;

pub(super) const HEADER_EDGE_PAD_PX: f32 = 10.0;
pub(super) const HEADER_MAIN_GAP_PX: f32 = 6.0;
pub(super) const HEADER_CONTROLS_GAP_PX: f32 = 4.0;
pub(super) const HEADER_ACTION_H_PX: f32 = 30.0;
pub(super) const HEADER_ACTION_PAD_X_PX: f32 = 7.0;
pub(super) const HEADER_ACTION_GAP_PX: f32 = 4.0;
pub(super) const HEADER_ACTION_ICON_PX: f32 = 14.0;
#[cfg(test)]
pub(super) const HEADER_ACTION_BORDER_PX: f32 = 1.0;
#[cfg(test)]
pub(super) const HEADER_CLOSE_RESERVE_PX: f32 = 46.0;

pub(super) const BATCH_BAR_PAD_X_PX: f32 = 10.0;
pub(super) const BATCH_BAR_PAD_Y_PX: f32 = 5.0;
pub(super) const BATCH_BAR_GAP_PX: f32 = 6.0;
#[cfg(test)]
pub(super) const BATCH_BAR_BORDER_PX: f32 = 1.0;
pub(super) const BATCH_ACTIONS_GAP_PX: f32 = 4.0;
pub(super) const BATCH_ACTION_PAD_X_PX: f32 = 6.0;
pub(super) const BATCH_DELETE_PAD_X_PX: f32 = 7.0;
pub(super) const BATCH_DELETE_ICON_PX: f32 = 12.0;
pub(super) const BATCH_DELETE_GAP_PX: f32 = 4.0;

pub(super) const TOOLBAR_GAP_PX: f32 = 6.0;
pub(super) const TOOLBAR_H_PX: f32 = 36.0;
pub(super) const TOOLBAR_MULTI_PAD_X_PX: f32 = 8.0;
pub(super) const TOOLBAR_MULTI_GAP_PX: f32 = 5.0;
pub(super) const TOOLBAR_MULTI_ICON_PX: f32 = 14.0;
#[cfg(test)]
pub(super) const TOOLBAR_MULTI_BORDER_PX: f32 = 1.0;
#[cfg(test)]
pub(super) const SEARCH_BOX_MIN_W_PX: f32 = 220.0;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) struct BatchBarState {
    pub selected_count: usize,
    pub show_hint: bool,
    pub can_select_all: bool,
    pub can_delete: bool,
}

pub(super) fn multi_select_button_enabled(
    in_multi_select: bool,
    has_entries: bool,
    clear_panel_open: bool,
    input_mode: InlineInputMode,
) -> bool {
    in_multi_select || (has_entries && !clear_panel_open && input_mode == InlineInputMode::Search)
}

pub(super) fn should_show_batch_bar(
    in_multi_select: bool,
    clear_panel_open: bool,
    input_mode: InlineInputMode,
) -> bool {
    in_multi_select && !clear_panel_open && input_mode == InlineInputMode::Search
}

pub(super) fn compute_batch_bar_state(selected_count: usize, loaded_count: usize) -> BatchBarState {
    BatchBarState {
        selected_count,
        show_hint: selected_count == 0,
        can_select_all: loaded_count > 0,
        can_delete: selected_count > 0,
    }
}

#[derive(Clone, Copy)]
enum HeaderActionTone {
    Ghost,
    Secondary,
    Accent,
}

fn render_header_action(
    id: &'static str,
    label: impl Into<SharedString>,
    icon_name: &'static str,
    tone: HeaderActionTone,
    rtl: bool,
    tokens: &CoopThemeTokens,
    acrylic: &AcrylicPalette,
) -> gpui_kit::Stateful<gpui_kit::Div> {
    let transparent = gpui_kit::hsla(0.0, 0.0, 0.0, 0.0);
    let (bg, border, fg, hover_bg) = match tone {
        HeaderActionTone::Ghost => (transparent, transparent, tokens.text_2, acrylic.hover),
        HeaderActionTone::Secondary => (tokens.surface, tokens.btn_b, tokens.text, tokens.hover),
        HeaderActionTone::Accent => (tokens.accent_soft, tokens.accent, tokens.accent, tokens.accent_soft),
    };
    let press_bg = tokens.press;
    let focus_border = tokens.text;
    div()
        .id(id)
        .tab_index(0)
        .cursor_pointer()
        .flex()
        .flex_row()
        .when(rtl, |r| r.flex_row_reverse())
        .items_center()
        .justify_center()
        .flex_shrink_0()
        .whitespace_nowrap()
        .h(px(HEADER_ACTION_H_PX))
        .px(px(HEADER_ACTION_PAD_X_PX))
        .gap(px(HEADER_ACTION_GAP_PX))
        .rounded(px(tokens.radius_control))
        .bg(bg)
        .border_1()
        .border_color(border)
        .focus_visible(move |s| s.border_color(focus_border))
        .hover(move |s| s.bg(hover_bg))
        .active(move |s| s.bg(press_bg))
        .text_caption_regular()
        .text_color(fg)
        .child(coop_icon(icon_name, HEADER_ACTION_ICON_PX).flex_shrink_0().text_color(fg))
        .child(div().flex_shrink_0().whitespace_nowrap().child(label.into()))
}

fn render_flex_virtual_list<R>(
    id: impl Into<gpui_kit::ElementId>,
    item_count: usize,
    scroll_handle: &UniformListScrollHandle,
    drawer: gpui_kit::WeakEntity<ClipboardDrawerView>,
    tokens: &CoopThemeTokens,
    render_range: R,
) -> gpui_kit::Div
where
    R: 'static + Fn(std::ops::Range<usize>, &mut Window, &mut App) -> Vec<AnyElement>,
{
    div()
        .flex_1()
        .min_h_0()
        .w_full()
        .overflow_hidden()
        .rounded(px(tokens.radius_card))
        .bg(tokens.surface)
        .border_1()
        .border_color(tokens.line)
        .child(
            gpui_kit::uniform_list(id, item_count, render_range)
                .track_scroll(scroll_handle)
                .with_decoration(pointer::HistoryViewport(drawer))
                .h_full()
                .w_full(),
        )
}

impl ClipboardDrawerView {
    fn render_header(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let monitoring = self.monitoring_enabled;
        let toggling = self.requests.monitor_toggle_rev != 0;
        let acrylic = acrylic_palette(tokens.dark);

        div()
            .flex()
            .flex_row()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .justify_between()
            .w_full()
            .h(px(44.0))
            .overflow_hidden()
            .when(!rtl, |d| d.pl(px(HEADER_EDGE_PAD_PX)))
            .when(rtl, |d| d.pr(px(HEADER_EDGE_PAD_PX)))
            .flex_shrink_0()
            .gap(px(HEADER_MAIN_GAP_PX))
            .bg(acrylic.bar)
            .border_b_1()
            .border_color(acrylic.divider)
            .child(
                div()
                    .flex_1()
                    .min_w_0()
                    .h_full()
                    .overflow_hidden()
                    .flex()
                    .items_center()
                    .when(rtl, |d| d.justify_end())
                    .window_control_area(gpui_kit::WindowControlArea::Drag)
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .truncate()
                            .whitespace_nowrap()
                            .when(rtl, |d| d.text_right())
                            .text_ui_regular()
                            .text_color(tokens.text)
                            .child(if self.queue.is_empty() {
                                i18n.tr("tray.pillClipboard", "Clipboard")
                            } else {
                                format!("{}   Ctrl + V   Esc", format_queue_bar(self.queue.len(), i18n))
                            }),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .gap(px(HEADER_CONTROLS_GAP_PX))
                    .flex_shrink_0()
                    .child(
                        coop_switch("clip-monitor-switch", monitoring, toggling, tokens).on_click(cx.listener(
                            |this, _, _, cx| {
                                if this.requests.monitor_toggle_rev != 0 {
                                    return;
                                }
                                let prev = this.monitoring_enabled;
                                let next = !prev;
                                this.monitoring_enabled = next;
                                let op = if next { "start" } else { "stop" };
                                this.dispatch_toggle_cmd(
                                    if next { "MonitorStart" } else { "MonitorStop" },
                                    KernelCommand::Summon {
                                        tool_id: CLIPBOARD_TOOL_ID,
                                        payload: op.to_string(),
                                    },
                                    requests::ToggleRollback::Monitor(prev),
                                    cx,
                                );
                            },
                        )),
                    )
                    .child(
                        render_header_action(
                            "clip-drawer-pin",
                            i18n.tr("clipboard.actionPin", "Pin"),
                            "tool-pin",
                            if self.drawer_pinned {
                                HeaderActionTone::Secondary
                            } else {
                                HeaderActionTone::Ghost
                            },
                            rtl,
                            tokens,
                            &acrylic,
                        )
                        .on_click(cx.listener(|this, _, window, cx| {
                            this.drawer_pinned = !this.drawer_pinned;
                            crate::views::set_surface_pinned(window.window_handle().window_id(), this.drawer_pinned, cx);
                            cx.notify();
                        })),
                    )
                    .child(
                        render_header_action(
                            "clip-refresh",
                            i18n.tr("common.refresh", "Refresh"),
                            "refresh-cw",
                            HeaderActionTone::Ghost,
                            rtl,
                            tokens,
                            &acrylic,
                        )
                        .on_click(cx.listener(|this, _, _, cx| match this.tab {
                            DrawerTab::History => this.fetch_page(0, false, cx),
                            DrawerTab::Phrases => this.fetch_rules(cx),
                        })),
                    )
                    .when(self.tab == DrawerTab::History && !self.in_multi_select(), |d| {
                        let tone = if self.clear_panel.open {
                            HeaderActionTone::Accent
                        } else {
                            HeaderActionTone::Ghost
                        };
                        d.child(
                            render_header_action(
                                "clip-clear-toggle",
                                clip_text(ClipText::ClearHistoryBtn, i18n),
                                "trash-2",
                                tone,
                                rtl,
                                tokens,
                                &acrylic,
                            )
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.clear_panel.open = !this.clear_panel.open;
                                this.reset_pointer();
                                cx.notify();
                            })),
                        )
                    })
                    .child(
                        crate::views::clipboard::fields::close_button("clip-close", tokens).on_click(cx.listener(
                            |this, _, window, cx| {
                                this.dismiss_and_close(window, cx);
                            },
                        )),
                    ),
            )
    }

    fn render_filters(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let labels = [
            i18n.tr("clipboard.filterAll", "All"),
            i18n.tr("clipboard.filterText", "Text"),
            i18n.tr("clipboard.filterImage", "Images"),
            i18n.tr("clipboard.filterFiles", "Files"),
            i18n.tr("coop.shell.pinned", "Pinned"),
            i18n.tr("coop.shell.phrases", "Snippets"),
        ];
        let kinds = [
            KindFilter::All,
            KindFilter::Text,
            KindFilter::Image,
            KindFilter::Files,
            KindFilter::Pinned,
        ];
        let selected = if self.tab == DrawerTab::Phrases {
            5
        } else {
            kinds.iter().position(|&k| k == self.kind_filter).unwrap_or_default()
        };
        div()
            .id("clip-filters")
            .overflow_x_scroll()
            .flex_shrink_0()
            .px(px(12.))
            .pt(px(6.))
            .child(crate::primitives::coop_segmented_control(
                "clip-scope",
                &labels.each_ref().map(|s| s.as_str()),
                selected,
                tokens,
                cx.listener(move |this, i: &usize, window, cx| {
                    if let Some(&kind) = kinds.get(*i) {
                        let from_phrases = this.tab == DrawerTab::Phrases;
                        this.select_tab(DrawerTab::History);
                        this.kind_filter = kind;
                        this.change_search(Duration::ZERO, cx);
                        if from_phrases {
                            client::activate_editor(CLIPBOARD_WINDOW_TITLE, window, cx);
                            this.query_edit.focus(window, cx);
                        }
                    } else {
                        this.select_tab(DrawerTab::Phrases);
                        this.fetch_rules(cx);
                        client::activate_editor(CLIPBOARD_WINDOW_TITLE, window, cx);
                        this.trigger_edit.focus(window, cx);
                    }
                    cx.notify();
                }),
            ))
    }
    fn render_history_toolbar(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let acrylic = acrylic_palette(tokens.dark);
        let multi_active = self.explicit_multi_select;
        let multi_enabled = multi_select_button_enabled(
            multi_active,
            !self.entries.is_empty(),
            self.clear_panel.open,
            self.input_mode,
        );
        let (btn_bg, btn_border, btn_fg, btn_hover) = if multi_active {
            (tokens.accent_soft, tokens.accent, tokens.accent, tokens.accent_soft)
        } else if multi_enabled {
            (acrylic.bar, acrylic.border, tokens.text_2, acrylic.hover)
        } else {
            (acrylic.bar, acrylic.divider, tokens.text_3, acrylic.bar)
        };
        let press_bg = tokens.press;
        let focus_border = tokens.text;
        let multi_label = clip_text(ClipText::MultiSelect, i18n);

        let search_box = div()
            .id("clip-search-box")
            .flex()
            .flex_row()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .justify_between()
            .flex_1()
            .min_w_0()
            .h(px(TOOLBAR_H_PX))
            .px(px(10.0))
            .gap(px(8.0))
            .rounded(px(tokens.radius_control))
            .bg(acrylic.bar)
            .border_b_1()
            .border_color(if self.input_mode == InlineInputMode::Search {
                tokens.text
            } else {
                acrylic.divider
            })
            .on_mouse_down(
                MouseButton::Left,
                cx.listener(|this, _, window, cx| {
                    client::activate_editor(CLIPBOARD_WINDOW_TITLE, window, cx);
                    this.query_edit.focus(window, cx);
                }),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .gap(px(8.0))
                    .flex_1()
                    .min_w_0()
                    .child(coop_icon("nav-search", 15.0).text_color(tokens.text_2))
                    .child(div().flex_1().min_w_0().child(self.query_edit.element(tokens))),
            )
            .when(!self.query.is_empty(), |d| {
                d.child(
                    div()
                        .id("clip-query-clear")
                        .cursor_pointer()
                        .flex()
                        .items_center()
                        .justify_center()
                        .w(px(22.0))
                        .h(px(22.0))
                        .rounded(px(tokens.radius_control))
                        .hover(move |s| s.bg(acrylic.hover))
                        .on_click(cx.listener(|this, _, window, cx| {
                            this.query.clear();
                            this.query_edit.clear_composition("", window, cx);
                            this.change_search(Duration::ZERO, cx);
                            this.query_edit.focus(window, cx);
                        }))
                        .child(coop_icon("act-close", 12.0).text_color(tokens.text_2)),
                )
            })
            .child(coop_keycap_row(&["Alt + V"], tokens, false));

        let multi_btn = div()
            .id("clip-multi-select-toggle")
            .flex()
            .flex_row()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .justify_center()
            .flex_shrink_0()
            .whitespace_nowrap()
            .h(px(TOOLBAR_H_PX))
            .px(px(TOOLBAR_MULTI_PAD_X_PX))
            .gap(px(TOOLBAR_MULTI_GAP_PX))
            .rounded(px(tokens.radius_control))
            .bg(btn_bg)
            .border_1()
            .border_color(btn_border)
            .text_caption_regular()
            .text_color(btn_fg)
            .when(multi_enabled, |d| {
                d.tab_index(0)
                    .cursor_pointer()
                    .focus_visible(move |s| s.border_color(focus_border))
                    .hover(move |s| s.bg(btn_hover))
                    .active(move |s| s.bg(press_bg))
                    .on_click(cx.listener(|this, _, window, cx| {
                        if this.explicit_multi_select {
                            this.clear_selection(cx);
                        } else {
                            this.enter_multi_select(cx);
                        }
                        this.query_edit.focus(window, cx);
                    }))
            })
            .when(!multi_enabled, |d| d.opacity(0.6))
            .child(coop_icon("square-check", TOOLBAR_MULTI_ICON_PX).flex_shrink_0().text_color(btn_fg))
            .child(div().flex_shrink_0().whitespace_nowrap().child(multi_label));

        div()
            .flex()
            .flex_row()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .flex_shrink_0()
            .w_full()
            .gap(px(TOOLBAR_GAP_PX))
            .child(search_box)
            .child(multi_btn)
    }

    fn render_batch_bar(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> Option<AnyElement> {
        if !should_show_batch_bar(self.in_multi_select(), self.clear_panel.open, self.input_mode) {
            return None;
        }
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let acrylic = acrylic_palette(tokens.dark);
        let state = compute_batch_bar_state(self.selected_ids.len(), self.entries.len());
        let status_label = if state.show_hint {
            clip_text(ClipText::MultiSelectHint, i18n).to_string()
        } else {
            clip_text(ClipText::BatchSelectedCount, i18n)
                .replace("{}", &state.selected_count.to_string())
        };
        let hover_bg = acrylic.hover;
        let pri_h = tokens.pri_h;
        let pri_p = tokens.pri_p;
        let del_fg = if state.can_delete { tokens.pri_fg } else { tokens.text_3 };

        let select_all_btn = div()
            .id("clip-batch-select-all")
            .flex()
            .items_center()
            .flex_shrink_0()
            .whitespace_nowrap()
            .h(px(24.0))
            .px(px(BATCH_ACTION_PAD_X_PX))
            .rounded(px(tokens.radius_control))
            .text_caption_regular()
            .text_color(if state.can_select_all { tokens.text } else { tokens.text_3 })
            .when(state.can_select_all, |d| {
                d.tab_index(0)
                    .cursor_pointer()
                    .hover(move |s| s.bg(hover_bg))
                    .focus_visible(move |s| s.bg(hover_bg))
                    .on_click(cx.listener(|this, _, _, cx| this.select_all_loaded(cx)))
            })
            .when(!state.can_select_all, |d| d.opacity(0.6))
            .child(clip_text(ClipText::SelectAll, i18n));

        let exit_btn = div()
            .id("clip-batch-cancel")
            .tab_index(0)
            .cursor_pointer()
            .flex()
            .items_center()
            .flex_shrink_0()
            .whitespace_nowrap()
            .h(px(24.0))
            .px(px(BATCH_ACTION_PAD_X_PX))
            .rounded(px(tokens.radius_control))
            .hover(move |s| s.bg(hover_bg))
            .focus_visible(move |s| s.bg(hover_bg))
            .text_caption_regular()
            .text_color(tokens.text_2)
            .on_click(cx.listener(|this, _, window, cx| {
                this.clear_selection(cx);
                this.query_edit.focus(window, cx);
            }))
            .child(clip_text(if self.explicit_multi_select {
                ClipText::ExitMultiSelect
            } else {
                ClipText::ClearSelection
            }, i18n));

        let delete_btn = div()
            .id("clip-batch-delete")
            .flex()
            .flex_row()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .flex_shrink_0()
            .whitespace_nowrap()
            .h(px(24.0))
            .px(px(BATCH_DELETE_PAD_X_PX))
            .gap(px(BATCH_DELETE_GAP_PX))
            .rounded(px(tokens.radius_control))
            .text_caption_regular()
            .text_color(del_fg)
            .when(state.can_delete, |d| {
                d.tab_index(0)
                    .cursor_pointer()
                    .bg(tokens.pri)
                    .hover(move |s| s.bg(pri_h))
                    .active(move |s| s.bg(pri_p))
                    .focus_visible(move |s| s.bg(pri_h))
                    .on_click(cx.listener(|this, _, _, cx| this.delete_selected(cx)))
            })
            .when(!state.can_delete, |d| d.bg(tokens.tile).opacity(0.65))
            .child(coop_icon("trash-2", BATCH_DELETE_ICON_PX).flex_shrink_0().text_color(del_fg))
            .child(clip_text(ClipText::DeleteSelected, i18n));

        Some(
            div()
                .id("clip-batch-bar")
                .flex()
                .flex_row()
                .flex_wrap()
                .when(rtl, |d| d.flex_row_reverse())
                .items_center()
                .justify_between()
                .flex_shrink_0()
                .w_full()
                .px(px(BATCH_BAR_PAD_X_PX))
                .py(px(BATCH_BAR_PAD_Y_PX))
                .gap(px(BATCH_BAR_GAP_PX))
                .rounded(px(tokens.radius_control))
                .bg(tokens.accent_soft)
                .border_1()
                .border_color(acrylic.border)
                .child(
                    div()
                        .flex_shrink_0()
                        .max_w_full()
                        .truncate()
                        .whitespace_nowrap()
                        .text_caption_regular()
                        .text_color(if state.show_hint { tokens.text } else { tokens.accent })
                        .when(!state.show_hint, |d| d.font_features(tabular_num_features()))
                        .when(rtl, |d| d.text_right())
                        .child(status_label),
                )
                .child(
                    div()
                        .flex()
                        .flex_row()
                        .flex_wrap()
                        .when(rtl, |d| d.flex_row_reverse())
                        .items_center()
                        .justify_start()
                        .flex_shrink_0()
                        .max_w_full()
                        .gap(px(BATCH_ACTIONS_GAP_PX))
                        .child(select_all_btn)
                        .child(exit_btn)
                        .child(delete_btn),
                )
                .into_any_element(),
        )
    }

    fn render_history_tab(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = Arc::clone(&self.ctx.i18n);
        let rtl = i18n.is_rtl();
        let count = self.entries.len();
        let tokens_copy = *tokens;
        let entity = cx.entity().downgrade();
        let i18n_row = Arc::clone(&i18n);

        let acrylic = acrylic_palette(tokens.dark);
        let clear_panel_el: Option<AnyElement> = self.clear_panel.open.then(|| {
            time_clear::render_clear_panel(self.clear_panel, &i18n, tokens, entity.clone())
        });
        let batch_bar = self.render_batch_bar(tokens, cx);
        let queue_bar: Option<AnyElement> = if !self.queue.is_empty() && !self.clear_panel.open && !self.in_multi_select() {
            let qlen = self.queue.len();
            Some(
                div()
                    .flex_shrink_0()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .justify_between()
                    .w_full()
                    .px(px(12.0))
                    .py(px(7.0))
                    .gap(px(8.0))
                    .rounded(px(tokens.radius_control))
                    .bg(tokens.tile)
                    .border_1()
                    .border_color(acrylic.border)
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .flex_1()
                            .min_w_0()
                            .gap(px(8.0))
                            .child(
                                div()
                                    .flex_shrink_0()
                                    .w(px(12.0))
                                    .h(px(2.5))
                                    .rounded(px(1.25))
                                    .bg(tokens.accent),
                            )
                            .child(
                                div()
                                    .flex_1()
                                    .min_w_0()
                                    .truncate()
                                    .text_caption_regular()
                                    .text_color(tokens.text)
                                    .font_features(tabular_num_features())
                                    .when(rtl, |d| d.text_right())
                                    .child(format_queue_bar(qlen, &i18n)),
                            ),
                    )
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .gap(px(4.0))
                            .child(
                                coop_button(
                                    "clip-queue-next",
                                    clip_text(ClipText::PasteNext, &i18n),
                                    Some("tool-paste-queue"),
                                    ButtonKind::Secondary,
                                    tokens,
                                )
                                .on_click(cx.listener(|this, _, _, cx| {
                                    this.dispatch_cmd(
                                        "QueueNext",
                                        KernelCommand::Summon {
                                            tool_id: CLIPBOARD_TOOL_ID,
                                            payload: "next".to_string(),
                                        },
                                        true,
                                        cx,
                                    );
                                })),
                            )
                            .child(
                                coop_button(
                                    "clip-queue-clear",
                                    i18n.tr("clipboard.queueClearBtn", "Clear"),
                                    Some("x"),
                                    ButtonKind::Ghost,
                                    tokens,
                                )
                                .on_click(cx.listener(|this, _, _, cx| {
                                    let payload = build_queue_payload(&[]);
                                    this.dispatch_cmd(
                                        "QueueClear",
                                        KernelCommand::Summon {
                                            tool_id: CLIPBOARD_TOOL_ID,
                                            payload,
                                        },
                                        true,
                                        cx,
                                    );
                                })),
                            ),
                    )
                    .into_any_element(),
            )
        } else {
            None
        };

        let inline_bar: Option<AnyElement> = match self.input_mode {
            InlineInputMode::Rename(_) | InlineInputMode::Group(_) => Some(
                div()
                    .flex_shrink_0()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .justify_between()
                    .w_full()
                    .px(px(10.0))
                    .py(px(6.0))
                    .gap(px(8.0))
                    .rounded(px(tokens.radius_control))
                    .bg(tokens.surface)
                    .border_1()
                    .border_color(tokens.text_2)
                    .child(div().text_caption_regular().text_color(tokens.text_2).child(clip_text(
                        if matches!(self.input_mode, InlineInputMode::Rename(_)) {
                            ClipText::RenamePrompt
                        } else {
                            ClipText::GroupPrompt
                        }, &i18n)))
                    .child(div().flex_1().min_w_0().child(self.inline_edit.element(tokens)))
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .gap(px(4.0))
                            .child(
                                coop_button(
                                    "clip-inline-cancel",
                                    i18n.tr("common.cancel", "Cancel"),
                                    Some("x"),
                                    ButtonKind::Ghost,
                                    tokens,
                                )
                                .on_click(cx.listener(|this, _, window, cx| {
                                    this.input_mode = InlineInputMode::Search;
                                    this.inline_buffer.clear();
                                    this.inline_edit.clear_composition("", window, cx);
                                    this.query_edit.focus(window, cx);
                                    cx.notify();
                                })),
                            )
                            .child(
                                coop_button(
                                    "clip-inline-save",
                                    i18n.tr("common.save", "Save"),
                                    Some("check"),
                                    ButtonKind::Secondary,
                                    tokens,
                                )
                                .on_click(cx.listener(|this, _, window, cx| this.commit_inline_input(window, cx))),
                            ),
                    )
                    .into_any_element(),
            ),
            _ => None,
        };

        let has_filter = !self.query.trim().is_empty() || self.kind_filter != KindFilter::All;
        let list_body: AnyElement = if count == 0 {
            let empty_msg = if self.loading {
                i18n.tr("clipboard.loading", "Loading...")
            } else if !self.status.is_ok() {
                format_clip_status(self.status, &i18n)
            } else if has_filter {
                clip_text(ClipText::NoMatches, &i18n).to_string()
            } else if !self.monitoring_enabled {
                clip_text(ClipText::PausedHint, &i18n).to_string()
            } else {
                clip_text(ClipText::EmptyHistory, &i18n).to_string()
            };
            let action_btn: Option<AnyElement> = if self.loading {
                None
            } else if !self.status.is_ok() {
                Some(
                    coop_button(
                        "clip-empty-retry",
                        clip_text(ClipText::Retry, &i18n),
                        Some("refresh-cw"),
                        ButtonKind::Secondary,
                        tokens,
                    )
                    .on_click(cx.listener(|this, _, _, cx| this.fetch_page(0, false, cx)))
                    .into_any_element(),
                )
            } else if has_filter {
                Some(
                    coop_button(
                        "clip-empty-clear",
                        clip_text(ClipText::ClearFilter, &i18n),
                        Some("x"),
                        ButtonKind::Secondary,
                        tokens,
                    )
                    .on_click(cx.listener(|this, _, _, cx| {
                        this.query.clear();
                        this.kind_filter = KindFilter::All;
                        this.change_search(Duration::ZERO, cx);
                    }))
                    .into_any_element(),
                )
            } else if !self.monitoring_enabled {
                Some(
                    coop_button(
                        "clip-empty-resume",
                        clip_text(ClipText::EnableNow, &i18n),
                        Some("check"),
                        ButtonKind::Secondary,
                        tokens,
                    )
                    .on_click(cx.listener(|this, _, _, cx| {
                        if this.requests.monitor_toggle_rev != 0 {
                            return;
                        }
                        this.monitoring_enabled = true;
                        this.dispatch_toggle_cmd(
                            "MonitorStart",
                            KernelCommand::Summon {
                                tool_id: CLIPBOARD_TOOL_ID,
                                payload: "start".to_string(),
                            },
                            requests::ToggleRollback::Monitor(false),
                            cx,
                        );
                    }))
                    .into_any_element(),
                )
            } else {
                None
            };
            div()
                .flex()
                .flex_col()
                .flex_1()
                .min_h_0()
                .items_center()
                .justify_center()
                .w_full()
                .rounded(px(tokens.radius_card))
                .bg(acrylic.bar)
                .gap(px(10.0))
                .child(coop_icon("clipboard-list", 24.0).text_color(tokens.text_3))
                .child(div().text_ui_regular().text_color(tokens.text_2).child(empty_msg))
                .when_some(action_btn, |d, el| d.child(el))
                .into_any_element()
        } else {
            render_flex_virtual_list(
                "clip-virtual-list",
                count,
                &self.scroll_handle,
                entity.clone(),
                tokens,
                move |range, window, cx| {
                    let Some(view_entity) = entity.upgrade() else {
                        return Vec::new();
                    };
                    let view = view_entity.read(cx);
                    let multi_select_mode = view.in_multi_select();
                    let drag_active = view.pointer.drag_active();
                    let allow_hover = view.history_ready();
                    range
                        .filter_map(|idx| {
                            let entry = view.entries.get(idx)?;
                            let is_img = media::is_image_kind(&entry.kind);
                            let thumb = is_img
                                .then(|| view.media_cache.peek_thumb(entry.id))
                                .flatten();
                            let thumb_loading = is_img
                                && thumb.is_none()
                                && view.thumb_sched.is_in_flight(entry.id);
                            let hovered = allow_hover && view.pointer.hovered(entry.id);
                            let hovered_action = match view.pointer {
                                RowPointer::Hover(_, action) if hovered => action,
                                _ => None,
                            };
                            Some(panels::render_clipboard_row(
                                panels::RowRenderState {
                                    dpi_scale: window.scale_factor(),
                                    idx,
                                    entry,
                                    selected: idx == view.selected_idx,
                                    multi_select_mode,
                                    explicit_multi_select: view.explicit_multi_select,
                                    multi_selected: view.selected_ids.contains(&entry.id),
                                    hovered,
                                    hovered_action,
                                    drag_active,
                                    queue_pos: view.queue.iter().position(|&q| q == entry.id),
                                    thumb,
                                    thumb_loading,
                                },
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

        let preview_bay = (count > 0 && !self.clear_panel.open)
            .then(|| self.render_preview_bay(tokens, cx))
            .flatten();

        div()
            .flex()
            .flex_col()
            .flex_1()
            .min_h_0()
            .w_full()
            .gap(px(8.0))
            .child(self.render_history_toolbar(tokens, cx))
            .when_some(clear_panel_el, |this, el| this.child(el))
            .when_some(queue_bar, |this, el| this.child(el))
            .when_some(inline_bar, |this, el| this.child(el))
            .when_some(batch_bar, |this, el| this.child(el))
            .child(list_body)
            .when(self.next_cursor > 0 && !self.loading && !self.clear_panel.open, |this| {
                let cursor = self.next_cursor;
                this.child(
                    div().flex().justify_center().flex_shrink_0().w_full().child(
                        coop_button(
                            "clip-load-more",
                            clip_text(ClipText::LoadMore, &i18n),
                            Some("refresh-cw"),
                            ButtonKind::Secondary,
                            tokens,
                        )
                        .on_click(cx.listener(move |this, _, _, cx| {
                            this.fetch_page(cursor, true, cx);
                        })),
                    ),
                )
            })
            .when_some(preview_bay, |this, el| this.child(el))
    }
}

impl Render for ClipboardDrawerView {
    fn render(&mut self, _window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        // WM_MOUSELEAVE refreshes the GPUI window even without a final move.
        if crate::standby::is_hidden(self.window_id, cx) || !self.history_ready() || self.in_multi_select() {
            self.reset_pointer();
        } else if !_window.is_window_hovered() || _window.last_input_was_keyboard() {
            self.pointer.clear_hover();
        }
        self.query_edit.sync(&self.query, &self.ctx.i18n, _window, cx);
        self.inline_edit.sync(&self.inline_buffer, &self.ctx.i18n, _window, cx);
        self.trigger_edit.sync(&self.draft_rule.trigger, &self.ctx.i18n, _window, cx);
        self.label_edit.sync(&self.draft_rule.label, &self.ctx.i18n, _window, cx);
        self.replacement_edit.sync(&self.draft_rule.replacement, &self.ctx.i18n, _window, cx);
        let tokens = self.ctx.tokens();
        let acrylic = acrylic_palette(tokens.dark);
        let rtl = self.ctx.i18n.is_rtl();
        let status_ok = self.status.is_ok();
        let feedback = self.feedback_text.clone();
        let status_label = format_clip_status(self.status, &self.ctx.i18n);
        div()
            .id("coop-clipboard-drawer")
            .track_focus(&self.focus_handle)
            .capture_key_down(cx.listener(Self::capture_history))
            .on_key_down(cx.listener(Self::handle_key_down))
            .on_mouse_move(cx.listener(|this, ev: &MouseMoveEvent, _, cx| {
                this.handle_mouse_move(ev, cx);
            }))
            .on_mouse_up(
                MouseButton::Left,
                cx.listener(|this, ev: &MouseUpEvent, _, cx| {
                    this.handle_mouse_up(ev, cx);
                }),
            )
            .on_mouse_up_out(MouseButton::Left, cx.listener(|this, ev, _, cx| this.handle_mouse_up(ev, cx)))
            .flex()
            .flex_col()
            .size_full()
            .rounded(px(tokens.radius_window))
            .border_1()
            .border_color(acrylic.border)
            .bg(glass::drawer_tint(tokens.acrylic, self.backdrop_accepted))
            .text_color(tokens.text)
            .child(self.render_header(&tokens, cx))
            .child(self.render_filters(&tokens, cx))
            .child(
                div()
                    .flex()
                    .flex_col()
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .p(px(DRAWER_BODY_PAD_PX))
                    .when(self.tab == DrawerTab::History, |this| {
                        this.child(self.render_history_tab(&tokens, cx))
                    })
                    .when(self.tab == DrawerTab::Phrases, |this| {
                        this.child(self.render_phrases_tab(&tokens, cx))
                    }),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .justify_between()
                    .w_full()
                    .h(px(30.0))
                    .flex_shrink_0()
                    .px(px(12.0))
                    .gap(px(10.0))
                    .bg(acrylic.bar)
                    .border_t_1()
                    .border_color(acrylic.divider)
                    .child(if let Some(msg) = feedback {
                        div()
                            .flex()
                            .min_w_0()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .gap(px(6.0))
                            .px(px(8.0))
                            .h(px(20.0))
                            .rounded(px(10.0))
                            .bg(tokens.tile)
                            .child(div().w(px(6.0)).h(px(6.0)).rounded(px(3.0)).bg(tokens.status_green()))
                            .child(
                                div()
                                    .min_w_0()
                                    .truncate()
                                    .text_caption_regular()
                                    .text_color(tokens.text)
                                    .whitespace_nowrap()
                                    .child(msg),
                            )
                            .into_any_element()
                    } else {
                        div()
                            .flex_1()
                            .min_w_0()
                            .truncate()
                            .text_caption_regular()
                            .when(rtl, |d| d.text_right())
                            .text_color(if status_ok { tokens.text_2 } else { tokens.text })
                            .child(status_label)
                            .into_any_element()
                    })
                    .child(coop_keycap_row(
                        if self.in_multi_select() { &["Ctrl + A", "Delete", "Esc"] }
                        else { &["↑↓", "Enter", "Esc"] },
                        &tokens,
                        false,
                    )),
            )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use super::panels::{compute_row_display_state, should_show_row_actions, CLIPBOARD_ROW_H, ROW_CHECKBOX_SIZE_PX};
    use crate::assets::{coop_icon_path, CoopAssets};
    use crate::i18n::{I18nCatalog, LOCALE_SPECS};
    use crate::primitives::button::estimate_single_line_width_px;
    use crate::typography::TYPE_CAPTION;
    use gpui_kit::AssetSource as _;

    const DPI_PROFILES: [(f32, f32); 4] = [
        (1.00, 1.00),
        (1.25, 1.06),
        (1.50, 1.08),
        (2.00, 1.10),
    ];

    fn text_dip(label: &str, dpi_scale: f32, glyph_factor: f32) -> f32 {
        let base = estimate_single_line_width_px(label, TYPE_CAPTION) * glyph_factor;
        (base * dpi_scale).ceil() / dpi_scale
    }

    #[test]
    fn batch_bar_display_conditions_cover_zero_one_many_and_disable_zero_delete() {
        assert!(!should_show_batch_bar(false, false, InlineInputMode::Search));
        assert!(should_show_batch_bar(true, false, InlineInputMode::Search));
        assert!(!should_show_batch_bar(true, true, InlineInputMode::Search));
        assert!(!should_show_batch_bar(true, false, InlineInputMode::Rename(1)));
        assert!(!should_show_batch_bar(true, false, InlineInputMode::Group(1)));

        assert_eq!(
            compute_batch_bar_state(0, 5),
            BatchBarState { selected_count: 0, show_hint: true, can_select_all: true, can_delete: false }
        );
        assert_eq!(
            compute_batch_bar_state(0, 0),
            BatchBarState { selected_count: 0, show_hint: true, can_select_all: false, can_delete: false }
        );
        assert_eq!(
            compute_batch_bar_state(1, 5),
            BatchBarState { selected_count: 1, show_hint: false, can_select_all: true, can_delete: true }
        );
        assert_eq!(
            compute_batch_bar_state(3, 5),
            BatchBarState { selected_count: 3, show_hint: false, can_select_all: true, can_delete: true }
        );

        assert!(multi_select_button_enabled(false, true, false, InlineInputMode::Search));
        assert!(!multi_select_button_enabled(false, false, false, InlineInputMode::Search));
        assert!(!multi_select_button_enabled(false, true, true, InlineInputMode::Search));
        assert!(!multi_select_button_enabled(false, true, false, InlineInputMode::Rename(1)));
        assert!(multi_select_button_enabled(true, false, true, InlineInputMode::Search));
    }

    #[test]
    fn toolbar_multiselect_and_batch_bar_fit_16_locales_dpis_rtl_and_geometric_icons() {
        let btn_chrome = TOOLBAR_MULTI_PAD_X_PX * 2.0
            + TOOLBAR_MULTI_ICON_PX
            + TOOLBAR_MULTI_GAP_PX
            + TOOLBAR_MULTI_BORDER_PX * 2.0;
        let batch_inner_w = DRAWER_CONTENT_W_PX - (BATCH_BAR_PAD_X_PX + BATCH_BAR_BORDER_PX) * 2.0;

        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            assert_eq!(cat.is_rtl(), spec.code == "ar");
            let toggle = clip_text(ClipText::MultiSelect, &cat);
            let hint = clip_text(ClipText::MultiSelectHint, &cat);
            let exit = clip_text(ClipText::ExitMultiSelect, &cat);
            let sel_all = clip_text(ClipText::SelectAll, &cat);
            let del = clip_text(ClipText::DeleteSelected, &cat);
            let count_one = clip_text(ClipText::BatchSelectedCount, &cat).replace("{}", "1");
            assert!(!toggle.is_empty() && !hint.is_empty() && !exit.is_empty());

            for (dpi_scale, glyph_factor) in DPI_PROFILES {
                let toggle_w = (btn_chrome * dpi_scale).ceil() / dpi_scale
                    + text_dip(toggle, dpi_scale, glyph_factor);
                let search_budget = DRAWER_CONTENT_W_PX - TOOLBAR_GAP_PX - toggle_w;
                assert!(
                    search_budget >= SEARCH_BOX_MIN_W_PX,
                    "toolbar squeezed in {} @{:.0}%: toggle={toggle_w:.1}, search={search_budget:.1}",
                    spec.code, dpi_scale * 100.0
                );
                let acts_w = BATCH_ACTION_PAD_X_PX * 2.0 + text_dip(sel_all, dpi_scale, glyph_factor)
                    + BATCH_ACTION_PAD_X_PX * 2.0 + text_dip(exit, dpi_scale, glyph_factor)
                    + BATCH_DELETE_PAD_X_PX * 2.0 + BATCH_DELETE_ICON_PX + BATCH_DELETE_GAP_PX
                    + text_dip(del, dpi_scale, glyph_factor)
                    + BATCH_ACTIONS_GAP_PX * 2.0;
                assert!(text_dip(hint, dpi_scale, glyph_factor) <= batch_inner_w);
                assert!(text_dip(&count_one, dpi_scale, glyph_factor) <= batch_inner_w);
                assert!(acts_w <= batch_inner_w);
            }
        }

        let assets = CoopAssets::new();
        for icon in ["square-check", "trash-2", "check"] {
            let path = coop_icon_path(icon);
            let bytes = assets.load(path.as_ref()).unwrap().unwrap();
            let svg = std::str::from_utf8(&bytes).unwrap();
            assert!(!svg.to_ascii_lowercase().contains("<text"), "icon {icon} must be pure geometry");
        }
    }

    #[test]
    fn row_actions_require_real_hover_and_forbid_selected_drag_and_multiselect() {
        for selected in [false, true] {
            for multi_select_mode in [false, true] {
                for multi_selected in [false, true] {
                    for hovered in [false, true] {
                        for drag_active in [false, true] {
                            let state = compute_row_display_state(
                                selected,
                                multi_select_mode,
                                multi_selected,
                                hovered,
                                drag_active,
                            );
                            let in_multi = multi_select_mode || multi_selected;
                            let expect_actions = hovered && !drag_active && !in_multi;
                            assert_eq!(
                                state.show_actions, expect_actions,
                                "unexpected show_actions for selected={selected} multi={multi_select_mode} checked={multi_selected} hovered={hovered} drag={drag_active}"
                            );
                            assert_eq!(state.show_trailing_meta, !expect_actions);
                            assert_eq!(state.show_checkbox, in_multi);
                            assert_eq!(state.checkbox_checked, multi_selected);
                            assert_eq!(state.show_keyboard_indicator, selected);
                        }
                    }
                }
            }
        }

        // Keyboard selection alone never triggers row actions.
        assert!(!compute_row_display_state(true, false, false, false, false).show_actions);
        // Real mouse hover shows actions only when idle and outside multi-select.
        assert!(should_show_row_actions(true, false, false));
        // Dragging suppresses row actions even when hovered.
        assert!(!should_show_row_actions(true, true, false));
        // Multi-select mode (0/1/N checked) suppresses row actions even when hovered.
        assert!(!should_show_row_actions(true, false, true));
        // Keyboard focus indicator stays distinct from checked state in multi-select mode.
        let unchecked_focused = compute_row_display_state(true, true, false, true, false);
        assert!(unchecked_focused.show_checkbox && !unchecked_focused.checkbox_checked);
        assert!(unchecked_focused.show_keyboard_indicator && !unchecked_focused.show_actions);
        let checked_unfocused = compute_row_display_state(false, true, true, true, false);
        assert!(checked_unfocused.show_checkbox && checked_unfocused.checkbox_checked);
        assert!(!checked_unfocused.show_keyboard_indicator && !checked_unfocused.show_actions);
        let checked_focused = compute_row_display_state(true, true, true, true, false);
        assert!(checked_focused.show_checkbox && checked_focused.checkbox_checked);
        assert!(checked_focused.show_keyboard_indicator && !checked_focused.show_actions);
    }

    #[test]
    fn row_checkbox_preserves_content_budget_and_uses_pure_geometric_check_svg() {
        let row_inner_w = super::super::render::DRAWER_CONTENT_W_PX - 2.0 - 24.0;
        let checkbox_overhead = ROW_CHECKBOX_SIZE_PX + 10.0;
        assert!(row_inner_w - checkbox_overhead >= 480.0);
        assert_eq!(CLIPBOARD_ROW_H, 72.0);

        let assets = CoopAssets::new();
        let bytes = assets.load(coop_icon_path("check").as_ref()).unwrap().unwrap();
        let svg = std::str::from_utf8(&bytes).unwrap();
        assert!(svg.contains("<svg") && !svg.to_ascii_lowercase().contains("<text"));
    }
}
