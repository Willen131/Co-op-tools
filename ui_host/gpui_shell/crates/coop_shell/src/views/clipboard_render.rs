// Purpose: Render the clipboard drawer header, history toolbar, virtual list and status bar.
// Entry: ClipboardDrawerView::render_header, render_history_toolbar, render_history_tab, impl Render.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_render.rs (N-05 WRITE_LOCK).
// Ownership: Borrows ClipboardDrawerView state and delegates row and phrase rendering to panels.
// Thread: UI-Thread GPUI render pass and event callbacks. Requests run through the drawer helpers.
// Failure: Shows the current clipboard status or command feedback without logging clipboard data.

use super::*;

fn render_flex_virtual_list<R>(
    id: impl Into<gpui_kit::ElementId>,
    item_count: usize,
    scroll_handle: &UniformListScrollHandle,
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
            .when(!rtl, |d| d.pl(px(12.)))
            .when(rtl, |d| d.pr(px(12.)))
            .flex_shrink_0()
            .gap(px(6.0))
            .bg(acrylic.bar)
            .border_b_1()
            .border_color(acrylic.divider)
            .child(
                div()
                    .flex_1()
                    .min_w_0()
                    .h_full()
                    .flex()
                    .items_center()
                    .when(rtl, |d| d.justify_end().text_right())
                    .window_control_area(gpui_kit::WindowControlArea::Drag)
                    .text_ui_regular()
                    .text_color(tokens.text)
                    .child(if self.queue.is_empty() {
                        i18n.tr("tray.pillClipboard", "Clipboard")
                    } else {
                        format!("{}   Ctrl + V   Esc", format_queue_bar(self.queue.len(), i18n))
                    }),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .gap(px(6.0))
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
                        coop_button(
                            "clip-drawer-pin",
                            i18n.tr("clipboard.actionPin", "Pin"),
                            Some("tool-pin"),
                            if self.drawer_pinned {
                                ButtonKind::Secondary
                            } else {
                                ButtonKind::Ghost
                            },
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, window, cx| {
                            this.drawer_pinned = !this.drawer_pinned;
                            crate::views::set_surface_pinned(window.window_handle().window_id(), this.drawer_pinned, cx);
                            cx.notify();
                        })),
                    )
                    .child(
                        coop_button(
                            "clip-refresh",
                            i18n.tr("common.refresh", "Refresh"),
                            Some("refresh-cw"),
                            ButtonKind::Ghost,
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| match this.tab {
                            DrawerTab::History => this.fetch_page(0, false, cx),
                            DrawerTab::Phrases => this.fetch_rules(cx),
                        })),
                    )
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
                        this.select_tab(DrawerTab::History);
                        this.kind_filter = kind;
                        this.change_search(Duration::ZERO, cx);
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
        div().flex().flex_col().w_full().gap(px(8.0)).child(
            div()
                .id("clip-search-box")
                .flex()
                .flex_row()
                .when(rtl, |d| d.flex_row_reverse())
                .items_center()
                .justify_between()
                .w_full()
                .h(px(36.0))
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
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.query.clear();
                                this.change_search(Duration::ZERO, cx);
                            }))
                            .child(coop_icon("act-close", 12.0).text_color(tokens.text_2)),
                    )
                })
                .child(coop_keycap_row(&["Alt + V"], tokens, false)),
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
        let queue_bar: Option<AnyElement> = if !self.queue.is_empty() {
            let qlen = self.queue.len();
            Some(
                div()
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
                                .on_click(cx.listener(|this, _, _, cx| {
                                    this.input_mode = InlineInputMode::Search;
                                    this.inline_buffer.clear();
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
                                .on_click(cx.listener(|this, _, _, cx| this.commit_inline_input(cx))),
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
                tokens,
                move |range, _window, cx| {
                    let Some(view_entity) = entity.upgrade() else {
                        return Vec::new();
                    };
                    let view = view_entity.read(cx);
                    let mut needed = Vec::new();
                    let items: Vec<AnyElement> = range
                        .clone()
                        .filter_map(|idx| {
                            let entry = view.entries.get(idx)?;
                            let is_img = media::is_image_kind(&entry.kind);
                            let thumb = is_img
                                .then(|| view.media_cache.peek_thumb(entry.id))
                                .flatten();
                            let thumb_loading = is_img
                                && thumb.is_none()
                                && view.thumb_sched.is_in_flight(entry.id);
                            if is_img
                                && thumb.is_none()
                                && view.thumb_sched.is_supported()
                                && !view.thumb_sched.is_in_flight(entry.id)
                                && !view.thumb_sched.is_failed(entry.id)
                            {
                                needed.push((idx, entry.id));
                            }
                            let hovered_action = view
                                .hovered_action
                                .and_then(|(id, kind)| (id == entry.id).then_some(kind));
                            Some(panels::render_clipboard_row(
                                panels::RowRenderState {
                                    idx,
                                    entry,
                                    selected: idx == view.selected_idx,
                                    hovered: view.hovered_id == Some(entry.id),
                                    hovered_action,
                                    drag_dispatched: view.drag_dispatched,
                                    queue_pos: view.queue.iter().position(|&q| q == entry.id),
                                    thumb,
                                    thumb_loading,
                                },
                                &i18n_row,
                                &tokens_copy,
                                entity.clone(),
                            ))
                        })
                        .collect();
                    let range_changed = view.thumb_sched.visible_range() != range;
                    if range_changed || !needed.is_empty() {
                        let entity_defer = entity.clone();
                        cx.defer(move |cx| {
                            let _ = entity_defer.update(cx, |this, cx| {
                                this.on_visible_rows(range, needed, cx);
                            });
                        });
                    }
                    items
                },
            )
            .into_any_element()
        };

        let preview_bay = (count > 0)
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
            .when_some(queue_bar, |this, el| this.child(el))
            .when_some(inline_bar, |this, el| this.child(el))
            .child(list_body)
            .when(self.next_cursor > 0 && !self.loading, |this| {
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
        self.query_edit.sync(&self.query, _window, cx);
        self.inline_edit.sync(&self.inline_buffer, _window, cx);
        self.trigger_edit.sync(&self.draft_rule.trigger, _window, cx);
        self.label_edit.sync(&self.draft_rule.label, _window, cx);
        self.replacement_edit.sync(&self.draft_rule.replacement, _window, cx);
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
                    .p(px(12.0))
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
                    .px(px(12.0))
                    .gap(px(10.0))
                    .bg(acrylic.bar)
                    .border_t_1()
                    .border_color(acrylic.divider)
                    .child(if let Some(msg) = feedback {
                        div()
                            .flex()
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
                    .child(coop_keycap_row(&["↑↓", "Enter", "Esc"], &tokens, false)),
            )
    }
}
