// Purpose: Acrylic palette, category drag chip, and GPUI render passes for OmniSearchView.
// Entry: OmniSearchView::render_input_bar, render_pivot_strip, render_results_list, impl Render.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/search_render.rs (split from search.rs).
// Ownership: Rendering and rendered-row actions borrowing OmniSearchView state; owns DragCategoryChip only.
// Thread: UI-Thread GPUI rendering and user actions; rendering itself has no blocking I/O or OS queries.
// Failure: Missing icon entries fall back to built-in SVG icons without panicking.

use std::sync::Arc;

use gpui_kit::component::input::Input;
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, hsla, img, px, uniform_list, AnyElement, AppContext as _, ClipboardItem, Context, HighlightStyle, Hsla, InteractiveElement,
    IntoElement, MouseButton, ObjectFit, ParentElement, Render, Rgba, SharedString, StatefulInteractiveElement as _,
    Styled as _, StyledImage as _, StyledText, Window,
};

use crate::assets::coop_icon;
use crate::primitives::coop_keycap;
use crate::theme::CoopThemeTokens;
use crate::typography::{tabular_num_features, CoopTypographyExt};

use super::engine::{SearchAction, SearchCategory, SearchResultItem};
use super::i18n;
use super::i18n::SearchStatus;
use super::icons::{clean_extended_path, icon_cache_key, reveal_path_in_explorer};
use super::session::rendered_row_matches;
use super::{
    IconCacheEntry, OmniSearchView, SEARCH_COMPACT_H, SEARCH_EMPTY_H, SEARCH_PIVOT_H,
    SEARCH_ROW_H, SEARCH_STATUS_H,
};

#[derive(Clone, Copy)]
pub(super) struct AcrylicPalette {
    pub(super) border: Hsla,
    pub(super) divider: Hsla,
    pub(super) hover: Hsla,
    pub(super) selected: Hsla,
}

fn rgba_u8(r: u8, g: u8, b: u8, a: f32) -> Hsla {
    Rgba {
        r: (r as f32) / 255.0,
        g: (g as f32) / 255.0,
        b: (b as f32) / 255.0,
        a,
    }
    .into()
}

pub(super) fn acrylic_palette(dark: bool) -> AcrylicPalette {
    if dark {
        AcrylicPalette {
            border: rgba_u8(255, 255, 255, 0.11),
            divider: rgba_u8(255, 255, 255, 0.08),
            hover: rgba_u8(255, 255, 255, 0.08),
            selected: rgba_u8(255, 255, 255, 0.10),
        }
    } else {
        AcrylicPalette {
            border: rgba_u8(0, 0, 0, 0.09),
            divider: rgba_u8(0, 0, 0, 0.07),
            hover: rgba_u8(0, 0, 0, 0.04),
            selected: rgba_u8(0, 0, 0, 0.06),
        }
    }
}

// Acrylic can sit over a black or white desktop. Keep captions opaque even on selected rows.
pub(super) fn acrylic_caption(tokens: &CoopThemeTokens, tone: Hsla) -> Hsla {
    tone.blend(tokens.text.opacity(if tokens.dark { 0.90 } else { 0.68 }))
}

#[derive(Debug, Clone, Copy)]
struct DraggedCategory(SearchCategory);

struct DragCategoryChip {
    label: SharedString,
    tokens: CoopThemeTokens,
}

impl Render for DragCategoryChip {
    fn render(&mut self, _window: &mut Window, _cx: &mut Context<Self>) -> impl IntoElement {
        div()
            .flex()
            .items_center()
            .px(px(10.0))
            .h(px(24.0))
            .rounded(px(self.tokens.radius_control))
            .bg(self.tokens.tile)
            .border_1()
            .border_color(self.tokens.text_2)
            .text_caption_regular()
            .text_color(self.tokens.text)
            .child(self.label.clone())
    }
}

impl OmniSearchView {
    fn rendered_generation(&self) -> u64 {
        self.frame_queries.applied_generation()
    }

    fn accept_rendered_action(
        &mut self,
        generation: u64,
        index: usize,
        row: &SearchResultItem,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        self.flush_input_query(window, cx)
            && rendered_row_matches(self.rendered_generation(), generation, self.results.get(index), row)
    }

    pub(in crate::views) fn copy_item_path(&mut self, item: &SearchResultItem, window: &mut Window, cx: &mut Context<Self>) -> bool {
        let text = if let Some(path) = &item.path {
            Some(clean_extended_path(path))
        } else if let SearchAction::OpenUrl(url) = &item.action {
            Some(url.clone())
        } else {
            None
        };
        let Some(text) = text else { return false; };
        cx.write_to_clipboard(ClipboardItem::new_string(text));
        self.status = SearchStatus::CopiedPath;
        self.sync_window_height(window);
        cx.notify();
        true
    }

    pub(in crate::views) fn locate_item_file(&mut self, item: &SearchResultItem, window: &mut Window, cx: &mut Context<Self>) -> bool {
        let Some(path) = item.path.as_ref() else { return false; };
        match reveal_path_in_explorer(path) {
            Ok(()) => {
                self.status = SearchStatus::RevealedInExplorer;
                self.dismiss_search(window, cx);
            }
            Err(_) => {
                self.status = SearchStatus::OpenFailed;
                self.sync_window_height(window);
                cx.notify();
            }
        }
        true
    }

    fn render_input_bar(&self, tokens: &CoopThemeTokens, _rtl: bool, cx: &mut Context<Self>) -> impl IntoElement {
        let icon_color = tokens.text_2;
        div()
            .flex()
            .items_center()
            .w_full()
            .h(px(SEARCH_COMPACT_H))
            .gap(px(12.0))
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_center()
                    .h(px(44.))
                    .w(px(44.))
                    .window_control_area(gpui_kit::WindowControlArea::Drag)
                    .child(coop_icon("tool-omni-search", 18.).text_color(icon_color)),
            )
            .child(
                div()
                    .flex_1()
                    .min_w_0()
                    .on_mouse_down(
                        MouseButton::Left,
                        cx.listener(|this, _, _, _| {
                            this.nav.on_caret_or_edit_key();
                        }),
                    )
                    .child(
                        Input::new(&self.input_state)
                            .appearance(false)
                            .bordered(false)
                            .focus_bordered(false)
                            .text_size(px(15.0))
                            .text_color(tokens.text),
                    ),
            )
            .when(!self.query.is_empty(), |el| {
                let clear_text = i18n::clear_input_label(&self.ctx.i18n);
                el.child(
                    div()
                        .id("search-clear-icon")
                        .tab_index(0)
                        .cursor_pointer()
                        .flex()
                        .items_center()
                        .justify_center()
                        .flex_shrink_0()
                        .whitespace_nowrap()
                        .h(px(24.0))
                        .px(px(8.0))
                        .gap(px(4.0))
                        .rounded(px(tokens.radius_control))
                        .bg(tokens.tile)
                        .text_caption_regular()
                        .text_color(tokens.text_2)
                        .focus_visible(|s| s.border_1().border_color(tokens.text_2))
                        .active(|s| s.bg(tokens.press))
                        .hover(|s| s.bg(acrylic_palette(tokens.dark).hover).text_color(tokens.text))
                        .on_click(cx.listener(|this, _, window, cx| {
                            this.clear_query(window, cx);
                        }))
                        .child(coop_icon("act-eraser", 13.0).text_color(tokens.text_2))
                        .child(clear_text),
                )
            })
            .child(
                crate::views::clipboard::fields::close_button("search-close", tokens)
                    .on_click(cx.listener(|this, _, window, cx| this.dismiss_search(window, cx))),
            )
    }

    fn render_pivot_strip(
        &self,
        tokens: &CoopThemeTokens,
        palette: AcrylicPalette,
        rtl: bool,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let mut row = div()
            .flex()
            .when(rtl, |el| el.flex_row_reverse())
            .when(!rtl, |el| el.flex_row())
            .items_center()
            .w_full()
            .h(px(SEARCH_PIVOT_H))
            .px(px(14.0))
            .gap(px(4.0))
            .overflow_hidden();

        for &cat in &self.category_order.order {
            let active = self.active_filter == Some(cat);
            let label = i18n::category_label(&self.ctx.i18n, cat);
            let chip_label = SharedString::from(label.clone());
            let drag_tokens = *tokens;
            let fg = if active {
                tokens.text
            } else {
                acrylic_caption(tokens, tokens.text_2)
            };
            let indicator = if active {
                tokens.accent
            } else {
                hsla(0.0, 0.0, 0.0, 0.0)
            };

            let tab = div()
                .id(SharedString::from(format!("search-cat-{}", cat.id())))
                .cursor_pointer()
                .flex()
                .flex_col()
                .items_center()
                .justify_center()
                .flex_shrink_0()
                .whitespace_nowrap()
                .h(px(26.0))
                .px(px(8.0))
                .gap(px(2.0))
                .rounded(px(tokens.radius_control))
                .text_caption_regular()
                .text_color(fg)
                .when(active, |d| d.font_weight(crate::typography::WEIGHT_HEADING_SEMIBOLD))
                .hover(move |s| s.bg(palette.hover).text_color(tokens.text))
                .on_click(cx.listener(move |this, _, window, cx| {
                    this.active_filter = if this.active_filter == Some(cat) {
                        None
                    } else {
                        Some(cat)
                    };
                    this.trigger_search(window, cx);
                }))
                .on_drag(DraggedCategory(cat), move |_, _, _, cx| {
                    cx.new(|_| DragCategoryChip {
                        label: chip_label.clone(),
                        tokens: drag_tokens,
                    })
                })
                .drag_over::<DraggedCategory>(move |s, _, _, _| s.bg(palette.selected))
                .on_drop(cx.listener(move |this, dragged: &DraggedCategory, _, cx| {
                    this.reorder_categories(dragged.0, cat, cx);
                }))
                .child(label)
                .child(div().w(px(12.0)).h(px(2.5)).rounded(px(2.0)).bg(indicator));
            row = row.child(tab);
        }
        row.child(
            div()
                .flex_1()
                .min_w_0()
                .flex()
                .when(rtl, |el| el.justify_start())
                .when(!rtl, |el| el.justify_end())
                .items_center()
                .child(
                    div()
                        .text_caption_regular()
                        .text_color(acrylic_caption(tokens, tokens.text_3))
                        .whitespace_nowrap()
                        .truncate()
                        .child("Ctrl+1–6 · Ctrl+Shift+C/O"),
                ),
        )
    }

    fn render_results_list(
        &self,
        tokens: &CoopThemeTokens,
        palette: AcrylicPalette,
        rtl: bool,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        if self.results.is_empty() {
            let msg = if self.searching {
                i18n::searching_empty(&self.ctx.i18n)
            } else {
                i18n::indexing_empty(&self.ctx.i18n, &self.service_status)
                    .unwrap_or_else(|| i18n::no_results_empty(&self.ctx.i18n))
            };
            return div()
                .flex()
                .items_center()
                .justify_center()
                .w_full()
                .h(px(SEARCH_EMPTY_H))
                .text_caption_regular()
                .text_color(acrylic_caption(tokens, tokens.text_2))
                .child(msg)
                .into_any_element();
        }

        let visible_h = (self.results.len().min(self.max_visible_rows) as f32) * SEARCH_ROW_H + 8.0;
        let items = Arc::clone(&self.results);
        let rendered_generation = self.rendered_generation();
        let catalog = Arc::clone(&self.ctx.i18n);
        let selected = self.nav.selected_index;
        let preview_key = if self.nav.result_nav_active {
            "Space"
        } else {
            "Ctrl + Space"
        };
        let row_tokens = *tokens;
        let caption = acrylic_caption(tokens, tokens.text_2);
        let protected_caption = acrylic_caption(tokens, tokens.text);
        let entity = cx.entity().downgrade();

        div()
            .w_full()
            .h(px(visible_h))
            .py(px(4.0))
            .overflow_hidden()
            .child(
                uniform_list("omni-search-virtual-list", items.len(), move |range, _window, cx| {
                    let mut rows = Vec::with_capacity(range.len());
                    let view = entity.upgrade();
                    for idx in range {
                        let Some(item) = items.get(idx) else { continue };
                        let is_sel = idx == selected;
                        let item_exec = item.clone();
                        let entity_exec = entity.clone();
                        let row_bg = if is_sel {
                            row_tokens.accent_soft
                        } else {
                            hsla(0.0, 0.0, 0.0, 0.0)
                        };
                        let pill_bg = if is_sel {
                            row_tokens.accent
                        } else {
                            hsla(0.0, 0.0, 0.0, 0.0)
                        };
                        let icon = item.system_icon.as_ref().and_then(|i| i.image()).or_else(|| {
                            let key = icon_cache_key(item.path.as_deref()?);
                            match view.as_ref()?.read(cx).icon_cache.get(&key) {
                                Some(IconCacheEntry::Ready { image, .. }) => Some(image.clone()),
                                _ => None,
                            }
                        });
                        let icon_el: AnyElement = match icon {
                            Some(arc_img) => img(arc_img)
                                .w(px(24.0))
                                .h(px(24.0))
                                .flex_shrink_0()
                                .object_fit(ObjectFit::Contain)
                                .into_any_element(),
                            None => div()
                                .flex()
                                .items_center()
                                .justify_center()
                                .flex_shrink_0()
                                .w(px(24.0))
                                .h(px(24.0))
                                .child(coop_icon(&item.icon, 20.0).text_color(if item.protected {
                                    row_tokens.text
                                } else {
                                    row_tokens.text_2
                                }))
                                .into_any_element(),
                        };

                        let trailing_hints = if is_sel {
                            let primary_label = match &item.action {
                                SearchAction::OpenPortKiller { protected: true, .. } => {
                                    i18n::action_hint(&catalog, "protected")
                                }
                                SearchAction::OpenPortKiller { protected: false, .. } => {
                                    i18n::action_hint(&catalog, "confirm")
                                }
                                SearchAction::CopyMathResult(_) => i18n::action_hint(&catalog, "copy"),
                                SearchAction::QuickLookFile(_) => i18n::action_hint(&catalog, "preview"),
                                SearchAction::OpenFile(_)
                                | SearchAction::OpenApp(_)
                                | SearchAction::OpenUrl(_)
                                | SearchAction::SystemCommand(_)
                                | SearchAction::SummonTool { .. } => i18n::action_hint(&catalog, "open"),
                            };
                            let has_preview = item.path.is_some();
                            let preview_text = i18n::preview_label(&catalog);
                            Some(
                                div()
                                    .flex()
                                    .when(rtl, |el| el.flex_row_reverse())
                                    .when(!rtl, |el| el.flex_row())
                                    .items_center()
                                    .flex_shrink_0()
                                    .gap(px(6.0))
                                    .when(!item.protected, |el| el.child(coop_keycap("Enter", &row_tokens, false)))
                                    .child(
                                        div()
                                            .text_caption_regular()
                                            .text_color(if item.protected { protected_caption } else { caption })
                                            .whitespace_nowrap()
                                            .child(primary_label),
                                    )
                                    .when(has_preview, |el| {
                                        let locate_target = entity.clone();
                                        let copy_target = entity.clone();
                                        let locate_item = item.clone();
                                        let copy_item = item.clone();
                                        let locate_text = i18n::locate_file_label(&catalog);
                                        el.child(coop_keycap(preview_key, &row_tokens, false))
                                            .child(
                                                div()
                                                    .text_caption_regular()
                                                    .text_color(caption)
                                                    .whitespace_nowrap()
                                                    .child(preview_text),
                                            )
                                            .child(
                                                div()
                                                    .id(SharedString::from(format!("omni-copy-{idx}")))
                                                    .cursor_pointer()
                                                    .flex()
                                                    .items_center()
                                                    .px(px(5.0))
                                                    .h(px(22.0))
                                                    .rounded(px(4.0))
                                                    .hover(move |s| s.bg(palette.hover))
                                                    .on_click(move |_, window, cx| {
                                                        cx.stop_propagation();
                                                        let target = copy_item.clone();
                                                        let _ = copy_target.update(cx, |this, cx| {
                                                            if this.accept_rendered_action(rendered_generation, idx, &target, window, cx) {
                                                                this.copy_item_path(&target, window, cx);
                                                            }
                                                        });
                                                    })
                                                    .child(coop_icon("act-copy", 12.0).text_color(caption)),
                                            )
                                            .child(
                                                div()
                                                    .id(SharedString::from(format!("omni-loc-{idx}")))
                                                    .cursor_pointer()
                                                    .flex()
                                                    .items_center()
                                                    .gap(px(3.0))
                                                    .px(px(5.0))
                                                    .h(px(22.0))
                                                    .rounded(px(4.0))
                                                    .text_caption_regular()
                                                    .text_color(caption)
                                                    .whitespace_nowrap()
                                                    .hover(move |s| s.bg(palette.hover))
                                                    .on_click(move |_, window, cx| {
                                                        cx.stop_propagation();
                                                        let target = locate_item.clone();
                                                        let _ = locate_target.update(cx, |this, cx| {
                                                            if this.accept_rendered_action(rendered_generation, idx, &target, window, cx) {
                                                                this.locate_item_file(&target, window, cx);
                                                            }
                                                        });
                                                    })
                                                    .child(coop_icon("tool-file-dialog", 12.0).text_color(caption))
                                                    .child(locate_text),
                                            )
                                    }),
                            )
                        } else {
                            None
                        };

                        let mut actions = Vec::new();
                        if let SearchAction::OpenPortKiller { pid, protected, .. } = &item.action {
                            for (force, label) in [
                                (false, i18n::port_close_label(&catalog)),
                                (true, i18n::port_force_end_label(&catalog)),
                            ] {
                                let Some(payload) = super::engine::close_payload(*pid, *protected, force) else {
                                    continue;
                                };
                                let target = entity.clone();
                                let port_item = item.clone();
                                actions.push(
                                    div()
                                        .id(SharedString::from(format!("port-{idx}-{force}")))
                                        .cursor_pointer()
                                        .px(px(7.))
                                        .py(px(4.))
                                        .rounded(px(4.))
                                        .text_caption_regular()
                                        .whitespace_nowrap()
                                        .flex_shrink_0()
                                        .text_color(if force { row_tokens.text } else { row_tokens.text_2 })
                                        .hover(move |s| s.bg(palette.hover))
                                        .child(label)
                                        .on_click(move |_, window, cx| {
                                            cx.stop_propagation();
                                            let _ = target.update(cx, |this, cx| {
                                                if this.accept_rendered_action(rendered_generation, idx, &port_item, window, cx) {
                                                    this.dispatch_ipc(
                                                        super::KernelCommand::Summon {
                                                            tool_id: 30,
                                                            payload: payload.clone(),
                                                        },
                                                        cx,
                                                    );
                                                }
                                            });
                                        }),
                                );
                            }
                        }
                        let subtitle =
                            StyledText::new(item.subtitle.clone()).with_highlights(item.highlight.clone().map(|r| {
                                (
                                    r,
                                    HighlightStyle {
                                        color: Some(row_tokens.text),
                                        ..Default::default()
                                    },
                                )
                            }));
                        let row = div()
                            .id(SharedString::from(format!("omni-row-{idx}")))
                            .cursor_pointer()
                            .flex()
                            .when(rtl, |el| el.flex_row_reverse())
                            .when(!rtl, |el| el.flex_row())
                            .items_center()
                            .justify_between()
                            .w_full()
                            .h(px(SEARCH_ROW_H))
                            .px(px(8.0))
                            .child(
                                div()
                                    .flex()
                                    .when(rtl, |el| el.flex_row_reverse())
                                    .when(!rtl, |el| el.flex_row())
                                    .items_center()
                                    .justify_between()
                                    .w_full()
                                    .h(px(SEARCH_ROW_H - 4.0))
                                    .px(px(10.0))
                                    .gap(px(10.0))
                                    .rounded(px(row_tokens.radius_control))
                                    .bg(row_bg)
                                    .hover(move |s| s.bg(palette.hover))
                                    .child(
                                        div()
                                            .flex()
                                            .when(rtl, |el| el.flex_row_reverse())
                                            .when(!rtl, |el| el.flex_row())
                                            .items_center()
                                            .flex_1()
                                            .min_w_0()
                                            .gap(px(10.0))
                                            .child(
                                                div()
                                                    .w(px(3.0))
                                                    .h(px(16.0))
                                                    .flex_shrink_0()
                                                    .rounded(px(2.0))
                                                    .bg(pill_bg),
                                            )
                                            .child(icon_el)
                                            .child(
                                                div()
                                                    .flex()
                                                    .flex_col()
                                                    .flex_1()
                                                    .min_w_0()
                                                    .when(rtl, |el| el.items_end().text_right())
                                                    .gap(px(1.0))
                                                    .child(
                                                        div()
                                                            .max_w_full()
                                                            .truncate()
                                                            .text_ui_regular()
                                                            .text_color(row_tokens.text)
                                                            .child(item.title.clone()),
                                                    )
                                                    .child(
                                                        div()
                                                            .max_w_full()
                                                            .truncate()
                                                            .text_caption_regular()
                                                            .font_features(tabular_num_features())
                                                            .text_color(caption)
                                                            .child(subtitle),
                                                    ),
                                            ),
                                    )
                                    .children(actions)
                                    .when_some(trailing_hints, |el, h| el.child(h)),
                            )
                            .on_click(move |_, window, cx| {
                                let target = item_exec.clone();
                                let _ = entity_exec.update(cx, |this, cx| {
                                    if this.accept_rendered_action(rendered_generation, idx, &target, window, cx) {
                                        this.nav.selected_index = idx;
                                        this.execute_item(&target, window, cx);
                                    }
                                });
                            });
                        rows.push(row.into_any_element());
                    }
                    rows
                })
                .track_scroll(&self.scroll_handle)
                .h_full()
                .w_full(),
            )
            .into_any_element()
    }
}

impl Render for OmniSearchView {
    fn render(&mut self, _window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let tokens = self.ctx.tokens();
        let palette = acrylic_palette(tokens.dark);
        let rtl = self.ctx.i18n.is_rtl();
        let expanded = self.frame_queries.presentation_expanded(self.is_expanded());
        let status_opt = self.active_footer_status();

        div()
            .id("omni-search-root")
            .track_focus(&self.focus_handle)
            .capture_key_down(cx.listener(Self::handle_capture_key_down))
            .flex()
            .flex_col()
            .size_full()
            .overflow_hidden()
            .rounded(px(tokens.radius_window))
            .bg(tokens.acrylic)
            .border_1()
            .border_color(palette.border)
            .text_color(tokens.text)
            .child(self.render_input_bar(&tokens, rtl, cx))
            .when(expanded, |el| {
                el.child(div().w_full().h(px(1.0)).bg(palette.divider))
                    .child(self.render_pivot_strip(&tokens, palette, rtl, cx))
                    .child(self.render_results_list(&tokens, palette, rtl, cx))
                    .when_some(status_opt, |el, (ok, msg)| {
                        el.child(
                            div()
                                .flex()
                                .items_center()
                                .w_full()
                                .h(px(SEARCH_STATUS_H))
                                .px(px(16.0))
                                .border_t_1()
                                .border_color(palette.divider)
                                .when(rtl, |d| d.justify_end().text_right())
                                .text_caption_regular()
                                .text_color(acrylic_caption(&tokens, if ok { tokens.text_2 } else { tokens.text }))
                                .truncate()
                                .child(msg),
                        )
                    })
            })
    }
}
