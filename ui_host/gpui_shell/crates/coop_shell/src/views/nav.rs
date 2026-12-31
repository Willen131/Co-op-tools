// Purpose: Main shell caption, grouped navigation, module status and search overlay.
// Entry: render_titlebar, render_sidebar and render_command_palette.
// Scope: The GPUI main window and both layout directions.
// Ownership: CoopShellView owns the input state, selection and navigation animation.
// Thread: UI thread. Windows handles caption hits and snap layouts.
// Failure: Report hotkey conflicts, IPC errors and unavailable memory samples in the sidebar.

use super::hotkey_conflicts::{conflict_palette, CONFLICT_WARNING_ICON};
use crate::assets::coop_icon;
use crate::catalog::{NAV_ITEMS, TOOL_CATALOG};
use crate::primitives::{brand_icon_sized, coop_keycap, coop_keycap_row};
use crate::shell_view::{
    CoopShellView, NAV_GROUP_HEIGHT_PX, NAV_ROW_GAP_PX, NAV_ROW_HEIGHT_PX, SIDEBAR_WIDTH_PX,
    TITLEBAR_HEIGHT_PX,
};
use crate::theme::CoopThemeTokens;
use crate::typography::{tabular_num_features, CoopTypographyExt};
use gpui_kit::component::{input::Input, Icon, IconName, Sizable as _};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, hsla, point, px, rgb, rgba, size, uniform_list, BoxShadow, Context, InteractiveElement,
    IntoElement, MouseButton, ParentElement, SharedString, StatefulInteractiveElement as _,
    Styled as _, Transformation, WindowControlArea,
};

impl CoopShellView {
    pub(crate) fn render_titlebar(
        &self,
        tokens: &CoopThemeTokens,
        maximized: bool,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let mut controls = div().flex().h_full().flex_shrink_0().when(rtl, |d| d.flex_row_reverse());
        for (id, area, icon) in [
            ("minimize", WindowControlArea::Min, IconName::WindowMinimize),
            (
                "maximize",
                WindowControlArea::Max,
                if maximized {
                    IconName::WindowRestore
                } else {
                    IconName::WindowMaximize
                },
            ),
            ("close", WindowControlArea::Close, IconName::WindowClose),
        ] {
            controls = controls.child(
                div()
                    .id(id)
                    .window_control_area(area)
                    .flex()
                    .items_center()
                    .justify_center()
                    .h_full()
                    .w(px(46.))
                    .text_color(tokens.text_2)
                    .hover(|s| {
                        if id == "close" {
                            s.bg(rgb(0xc42b1c)).text_color(rgb(0xffffff))
                        } else {
                            s.bg(tokens.hover)
                        }
                    })
                    .active(|s| {
                        if id == "close" {
                            s.bg(rgb(0xa92418)).text_color(rgb(0xffffff))
                        } else {
                            s.bg(tokens.press)
                        }
                    })
                    .child(Icon::new(icon).small()),
            );
        }
        let brand = div()
            .window_control_area(WindowControlArea::Drag)
            .flex()
            .items_center()
            .h_full()
            .flex_shrink_0()
            .w(px(SIDEBAR_WIDTH_PX))
            .px(px(18.))
            .gap(px(10.))
            .when(rtl, |d| d.flex_row_reverse())
            .child(brand_icon_sized(24.0))
            .child(
                div()
                    .text_ui_regular()
                    .text_size(px(12.5))
                    .text_color(tokens.text_2)
                    .truncate()
                    .child(self.i18n.tr("app.title", "Co-op Tools")),
            );
        let search = div()
            .id("titlebar-search-trigger")
            .focusable()
            .tab_index(0)
            .focus_visible(|s| s.border_color(tokens.text))
            .cursor_pointer()
            .flex()
            .items_center()
            .gap(px(8.))
            .when(rtl, |d| d.flex_row_reverse())
            .flex_1()
            .max_w(px(420.))
            .min_w(px(200.))
            .h(px(32.))
            .pl(px(10.))
            .pr(px(7.))
            .rounded(px(tokens.radius_control))
            .bg(tokens.surface)
            .border_1()
            .border_color(tokens.btn_b)
            .shadow(
                [(1., tokens.hl), (-1., tokens.btn_bt)]
                    .map(|(dy, color)| BoxShadow {
                        offset: point(px(0.), px(dy)),
                        color,
                        blur_radius: px(0.),
                        spread_radius: px(0.),
                        inset: true,
                    })
                    .to_vec(),
            )
            .hover(|s| s.bg(tokens.hover))
            .active(|s| s.bg(tokens.press))
            .on_click(cx.listener(|this, _, window, cx| this.open_palette(window, cx)))
            .child(coop_icon("nav-search", 14.).text_color(tokens.text_3))
            .child(
                div()
                    .flex_1()
                    .min_w_0()
                    .text_ui_regular()
                    .text_color(tokens.text_3)
                    .truncate()
                    .when(rtl, |d| d.text_right())
                    .child(self.i18n.text("coop.shell.toolSearch")),
            )
            .child(coop_keycap("Ctrl K", tokens, false).h(px(22.)));
        let drag = || {
            div()
                .flex_1()
                .min_w(px(28.))
                .h_full()
                .window_control_area(WindowControlArea::Drag)
        };
        div()
            .flex()
            .w_full()
            .flex_shrink_0()
            .h(px(TITLEBAR_HEIGHT_PX))
            .when(rtl, |d| d.flex_row_reverse())
            .child(
                div()
                    .flex()
                    .flex_1()
                    .min_w_0()
                    .h_full()
                    .items_center()
                    .when(rtl, |d| d.flex_row_reverse())
                    .child(brand)
                    .child(drag())
                    .child(search)
                    .child(drag()),
            )
            .child(controls)
    }

    pub(crate) fn render_sidebar(
        &self,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let (ind_top, ind_h) = self.nav_indicator.geometry();
        // Position from the list origin so fractional DPI rounding of each gap
        // cannot accumulate and pull the last row away from its indicator.
        let step = NAV_ROW_HEIGHT_PX + NAV_ROW_GAP_PX;
        let group = NAV_GROUP_HEIGHT_PX + NAV_ROW_GAP_PX;
        let mut nav_list = div().relative().flex_shrink_0().w_full()
            .h(px(NAV_ITEMS.len() as f32 * step + NAV_GROUP_HEIGHT_PX));
        for (index, item) in NAV_ITEMS.iter().enumerate() {
            if index == 1 {
                nav_list = nav_list.child(
                    div()
                        .absolute().w_full().top(px(step))
                        .h(px(NAV_GROUP_HEIGHT_PX))
                        .flex_shrink_0()
                        .px(px(12.))
                        .pt(px(14.))
                        .pb(px(6.))
                        .text_caption_regular()
                        .line_height(px(16.))
                        .text_color(tokens.text_3)
                        .when(rtl, |d| d.text_right())
                        .child(self.i18n.text("coop.shell.features")),
                );
            }
            let route = item.route;
            let active = route == self.active_route;
            nav_list =
                nav_list.child(
                    div()
                        .id(SharedString::from(format!("nav-{}", route.id())))
                        .absolute().w_full()
                        .top(px(index as f32 * step + if index == 0 { 0. } else { group }))
                        .focusable()
                        .tab_index(0)
                        .focus_visible(|s| s.bg(tokens.tile))
                        .cursor_pointer()
                        .flex()
                        .items_center()
                        .flex_shrink_0()
                        .when(rtl, |el| el.flex_row_reverse())
                        .px(px(12.))
                        .gap(px(14.))
                        .h(px(NAV_ROW_HEIGHT_PX))
                        .rounded(px(tokens.radius_control))
                        .when(active, |d| d.bg(tokens.nav_active))
                        .hover(|s| {
                            if active {
                                s.bg(tokens.nav_active)
                            } else {
                                s.bg(tokens.hover)
                            }
                        })
                        .active(|s| s.bg(tokens.press))
                        .on_click(cx.listener(move |this, _, window, cx| {
                            this.select_route(route, window, cx)
                        }))
                        .child(coop_icon(item.icon, 17.).text_color(tokens.text))
                        .child(
                            div()
                                .min_w_0()
                                .text_ui_regular()
                                .text_size(px(14.))
                                .text_color(tokens.text)
                                .truncate()
                                .child(self.i18n.tr(item.i18n_key, item.label_zh)),
                        ),
                );
        }
        let indicator = div()
            .absolute()
            .when(rtl, |d| d.right_0())
            .when(!rtl, |d| d.left_0())
            .top(px(ind_top))
            .w(px(3.))
            .h(px(ind_h))
            .rounded(px(2.))
            .bg(tokens.accent);

        let count = TOOL_CATALOG
            .iter()
            .filter(|t| self.is_tool_enabled(t.key))
            .count();
        let conflict = self.has_hotkey_conflicts();
        let healthy = !conflict && !self.checking_hotkeys() && self.ipc.last_outcome().is_none_or(|o| o.is_ok());
        let status = if healthy {
            "coop.shell.healthy"
        } else if conflict {
            "coop.shell.conflict"
        } else if self.checking_hotkeys() {
            "hotkeyIssue.checking"
        } else {
            "coop.shell.offline"
        };
        let fraction = format!("{count}/{}", TOOL_CATALOG.len());
        let running = self.i18n.text("coop.shell.running");
        let memory = self.private_memory_value();
        let conflict_colors = conflict_palette(tokens);
        let (card_hover, card_press) = if conflict {
            (conflict_colors.warn_hover, conflict_colors.warn_press)
        } else {
            (tokens.hover, tokens.press)
        };
        let leading_badge = if conflict {
            div()
                .size(px(22.))
                .flex_shrink_0()
                .flex()
                .justify_center()
                .items_center()
                .rounded(px(tokens.radius_control))
                .bg(conflict_colors.warn_badge_bg)
                .child(coop_icon(CONFLICT_WARNING_ICON, 14.).text_color(conflict_colors.warn_icon))
        } else {
            div()
                .size(px(13.))
                .flex_shrink_0()
                .flex()
                .justify_center()
                .items_center()
                .rounded_full()
                .bg(if healthy {
                    rgba(0x4e9f6b2e)
                } else {
                    rgba(0xbc87312e)
                })
                .child(div().size(px(7.)).rounded_full().bg(rgb(if healthy {
                    0x4e9f6b
                } else {
                    0xbc8731
                })))
        };
        div()
            .flex()
            .flex_col()
            .flex_shrink_0()
            .w(px(SIDEBAR_WIDTH_PX))
            .h_full()
            .px(px(12.))
            .pt(px(5.))
            .pb(px(14.))
            .child(nav_list.child(indicator))
            .child(div().flex_1())
            .child(
                div()
                    .id("sidebar-memory-card")
                    .focusable()
                    .tab_index(0)
                    .focus_visible(|s| s.bg(tokens.tile))
                    .cursor_pointer()
                    .flex()
                    .items_center()
                    .gap(px(8.))
                    .w_full()
                    .when(rtl, |d| d.flex_row_reverse())
                    .px(px(10.))
                    .py(px(10.))
                    .rounded(px(tokens.radius_control))
                    .when(conflict, |d| {
                        d.bg(conflict_colors.warn_bg)
                            .border_1()
                            .border_color(conflict_colors.warn_border)
                    })
                    .hover(move |s| s.bg(card_hover).shadow_sm())
                    .active(move |s| s.bg(card_press))
                    .on_click(cx.listener(|this, _, _, cx| {
                        if this.has_hotkey_conflicts() {
                            this.open_conflicts(cx);
                        } else {
                            this.open_modules(cx);
                        }
                    }))
                    .child(leading_badge)
                    .child(
                        div()
                            .flex()
                            .flex_col()
                            .flex_1()
                            .min_w_0()
                            .when(rtl, |d| d.text_right())
                            .child(
                                div()
                                    .text_ui_regular()
                                    .text_color(if conflict {
                                        conflict_colors.warn_text
                                    } else {
                                        tokens.text
                                    })
                                    .truncate()
                                    .child(self.i18n.text(status)),
                            )
                            .child(
                                div()
                                    .text_caption_regular()
                                    .text_size(px(11.))
                                    .font_features(tabular_num_features())
                                    .text_color(if conflict {
                                        conflict_colors.warn_muted
                                    } else {
                                        tokens.text_2
                                    })
                                    .flex()
                                    .items_center()
                                    .gap(px(4.))
                                    .when(rtl, |d| d.flex_row_reverse())
                                    .child(div().flex_shrink_0().child(fraction))
                                    .child(div().min_w_0().truncate().child(running))
                                    .child(div().flex_shrink_0().child(if rtl {
                                        format!("{memory} ·")
                                    } else {
                                        format!("· {memory}")
                                    })),
                            ),
                    )
                    .child(
                        coop_icon("act-chevron-right", 13.)
                            .text_color(if conflict {
                                conflict_colors.warn_icon
                            } else {
                                tokens.text_3
                            })
                            .when(rtl, |icon| {
                                icon.with_transformation(Transformation::scale(size(-1., 1.)))
                            }),
                    ),
            )
    }

    pub(crate) fn render_tool_overview(
        &self,
        modules: bool,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        use crate::catalog::{tools_for_module, ModulePageId};
        use crate::primitives::coop_switch;
        use crate::views::localized_tool_name;
        use gpui_kit::{linear_color_stop, linear_gradient};
        let rtl = self.i18n.is_rtl();
        let mut list = div()
            .id(if modules {
                "module-toggles"
            } else {
                "all-shortcuts"
            })
            .max_h(px(394.))
            .pb(px(18.))
            .overflow_y_scroll();
        for module in ModulePageId::all() {
            let mut first = true;
            for tool in tools_for_module(*module) {
                let key = tool.key;
                let label = self.shortcut_label(key);
                if !modules && label.is_empty() {
                    continue;
                }
                if first {
                    list = list.child(
                        div()
                            .px(px(10.))
                            .pt(px(10.))
                            .pb(px(6.))
                            .text_caption_regular()
                            .text_color(t.text_2)
                            .when(rtl, |d| d.text_right())
                            .child(self.i18n.text(module.title_i18n_key())),
                    );
                }
                let row = div()
                    .flex()
                    .items_center()
                    .gap(px(12.))
                    .px(px(10.))
                    .h(px(44.))
                    .w_full()
                    .flex_shrink_0()
                    .when(rtl, |d| d.flex_row_reverse())
                    .when(!first, |d| d.border_t_1().border_color(t.line))
                    .child(coop_icon(tool.fallback_icon_slug, 18.).text_color(t.text_2))
                    .child(
                        div()
                            .min_w_0()
                            .flex_1()
                            .text_ui_regular()
                            .text_color(t.text)
                            .truncate()
                            .when(rtl, |d| d.text_right())
                            .child(localized_tool_name(tool, &self.i18n)),
                    )
                    .when(!label.is_empty() && (!modules || self.is_tool_enabled(key)), |d| {
                        d.child(coop_keycap(label, t, false))
                    });
                first = false;
                list = list.child(if modules {
                    row.child(
                        coop_switch(
                            SharedString::from(format!("module-{key}")),
                            self.is_tool_enabled(key),
                            false,
                            t,
                        )
                        .on_click(cx.listener(move |this, _, _, cx| this.toggle_tool(key, cx))),
                    )
                } else {
                    row
                });
            }
        }
        div()
            .flex()
            .flex_col()
            .child(
                div()
                    .relative()
                    .child(list)
                    .child(
                        div()
                            .absolute()
                            .bottom_0()
                            .w_full()
                            .h(px(18.))
                            .bg(linear_gradient(
                                180.,
                                linear_color_stop(t.surface.opacity(0.), 0.),
                                linear_color_stop(t.surface, 1.),
                            )),
                    ),
            )
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_end()
                    .when(rtl, |d| d.flex_row_reverse())
                    .gap(px(6.))
                    .px(px(10.))
                    .pt(px(8.))
                    .text_caption_regular()
                    .text_color(t.text_2)
                    .child(coop_keycap("Esc", t, false))
                    .child(self.i18n.text("common.close")),
            )
    }

    pub(crate) fn render_command_palette(
        &self,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        const ROW: f32 = 48.;
        const ROWS: usize = 8;
        let rtl = self.i18n.is_rtl();
        let entries = self.palette.entries_arc();
        let count = entries.len();
        let selected = self
            .palette
            .selected_index
            .min(entries.len().saturating_sub(1));
        let list_h = ROW * count.clamp(1, ROWS) as f32;
        let list = if entries.is_empty() {
            div()
                .h(px(list_h))
                .flex_shrink_0()
                .w_full()
                .px(px(12.))
                .py(px(16.))
                .text_ui_regular()
                .text_color(tokens.text_2)
                .child(self.i18n.text("plugins.noMatchSearch"))
        } else {
            let entity = cx.entity().downgrade();
            let row_tokens = *tokens;
            div()
                .h(px(list_h))
                .flex_shrink_0()
                .w_full()
                .overflow_hidden()
                .child(
                    uniform_list("palette-scroll-list", count, move |range, _window, cx| {
                        let mut rows = Vec::with_capacity(range.len());
                        for idx in range {
                            let Some(entry) = entries.get(idx) else { continue };
                            let action = entry.action.clone();
                            let entity_row = entity.clone();
                            let shortcut = match &entry.action {
                                crate::command_palette::PaletteAction::LaunchTool(key) => {
                                    let label = entity
                                        .upgrade()
                                        .map(|e| e.read(cx).shortcut_label(key))
                                        .unwrap_or_default();
                                    coop_keycap(label, &row_tokens, false)
                                }
                                _ => coop_keycap_row(entry.shortcut, &row_tokens, false),
                            };
                            let is_sel = idx == selected;
                            rows.push(
                                div()
                                    .id(SharedString::from(format!("pal-{}", entry.id)))
                                    .cursor_pointer()
                                    .flex()
                                    .items_center()
                                    .w_full()
                                    .h(px(ROW))
                                    .flex_shrink_0()
                                    .gap(px(12.))
                                    .px(px(12.))
                                    .rounded(px(row_tokens.radius_control))
                                    .when(rtl, |d| d.flex_row_reverse())
                                    .when(is_sel, |d| d.bg(row_tokens.accent_soft))
                                    .hover(move |s| if is_sel { s } else { s.bg(row_tokens.hover) })
                                    .active(move |s| s.bg(row_tokens.press))
                                    .on_click(move |_, window, cx| {
                                        let act = action.clone();
                                        let _ = entity_row.update(cx, |this, cx| {
                                            this.execute_palette_action(act, window, cx)
                                        });
                                    })
                                    .child(coop_icon(&entry.icon, 17.).text_color(row_tokens.text_2))
                                    .child(
                                        div()
                                            .flex()
                                            .flex_col()
                                            .min_w_0()
                                            .flex_1()
                                            .when(rtl, |d| d.text_right())
                                            .child(
                                                div()
                                                    .text_ui_regular()
                                                    .text_color(row_tokens.text)
                                                    .truncate()
                                                    .child(entry.title.clone()),
                                            )
                                            .child(
                                                div()
                                                    .text_caption_regular()
                                                    .text_color(row_tokens.text_2)
                                                    .truncate()
                                                    .child(entry.subtitle.clone()),
                                            ),
                                    )
                                    .child(shortcut)
                                    .into_any_element(),
                            );
                        }
                        rows
                    })
                    .track_scroll(&self.palette_scroll)
                    .size_full(),
                )
        };
        let mut help = div()
            .flex()
            .items_center()
            .when(rtl, |d| d.flex_row_reverse())
            .gap(px(14.))
            .border_t_1()
            .border_color(tokens.line)
            .px(px(12.))
            .pt(px(9.))
            .text_caption_regular()
            .text_color(tokens.text_2);
        // The localized help uses the same key–action pairs in all 16 languages.
        for pair in self.i18n.text("coop.shell.paletteHelp").split('·') {
            let item = div().flex().items_center().gap(px(6.)).when(rtl, |d| d.flex_row_reverse());
            help = help.child(if let Some((key, action)) = pair.trim().split_once(' ') {
                item.child(coop_keycap(key.to_owned(), tokens, false)).child(action.to_owned())
            } else {
                item.child(pair.trim().to_owned())
            });
        }
        if count > ROWS {
            help = help.child(div().flex_1()).child(
                div().font_features(tabular_num_features()).child(format!("{} / {count}", selected + 1)),
            );
        }
        div()
            .id("command-palette-backdrop")
            .absolute()
            .inset_0()
            .occlude()
            .flex()
            .items_start()
            .justify_center()
            .pt(px(72.))
            .bg(hsla(0., 0., 0., if tokens.dark { 0.44 } else { 0.19 }))
            .on_mouse_down(
                MouseButton::Left,
                cx.listener(|this, _, window, cx| this.close_palette(window, cx)),
            )
            .child(
                div()
                    .id("command-palette-card")
                    .occlude()
                    .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                    .flex()
                    .flex_col()
                    .w(px(600.))
                    .gap(px(8.))
                    .p(px(10.))
                    .rounded(px(tokens.radius_card))
                    .bg(tokens.surface)
                    .border_1()
                    .border_color(tokens.btn_b)
                    .shadow_lg()
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap(px(8.))
                            .px(px(12.))
                            .h(px(42.))
                            .when(rtl, |d| d.flex_row_reverse())
                            .border_b_1()
                            .border_color(tokens.line)
                            .child(coop_icon("nav-search", 17.).text_color(tokens.text_2))
                            .child(
                                div().flex_1().min_w_0().child(
                                    Input::new(&self.palette_input)
                                        .appearance(false)
                                        .bordered(false)
                                        .focus_bordered(false)
                                        .text_size(px(15.))
                                        .text_color(tokens.text),
                                ),
                            )
                            .when(!self.palette.query.is_empty(), |d| {
                                d.child(
                                    div()
                                        .id("palette-clear")
                                        .focusable()
                                        .tab_index(0)
                                        .focus_visible(|s| s.bg(tokens.tile))
                                        .flex()
                                        .items_center()
                                        .justify_center()
                                        .size(px(32.))
                                        .rounded(px(tokens.radius_control))
                                        .cursor_pointer()
                                        .hover(|s| s.bg(tokens.hover))
                                        .active(|s| s.bg(tokens.press))
                                        .on_click(cx.listener(|this, _, window, cx| {
                                            this.open_palette(window, cx);
                                        }))
                                        .child(coop_icon("act-close", 15.).text_color(tokens.text_2)),
                                )
                            }),
                    )
                    .child(list)
                    .child(help),
            )
    }
}
