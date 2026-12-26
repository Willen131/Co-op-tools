// Purpose: Time-of-day dashboard with two live vector scenes.
// Entry: render_home_page.
// Scope: Home and three additional module shortcuts.
// Ownership: CoopShellView owns page state and application commands.
// Thread: GPUI UI thread only.
// Failure: The shell reports rejected configuration changes or failed host requests.
use std::time::Instant;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    canvas, div, fill, hsla, linear_color_stop, linear_gradient, point, px, relative, rgb, size,
    Bounds, BoxShadow, Context, Div, InteractiveElement, IntoElement, ParentElement, SharedString,
    StatefulInteractiveElement as _, Styled as _, Transformation, Window,
};

use crate::assets::coop_icon;
use crate::catalog::{ModulePageId, ShellRoute};
use crate::primitives::{
    coop_button, coop_clipped_list_container, coop_inset_divider_rtl, coop_keycap,
    coop_list_row_rtl, ButtonKind,
};
use crate::shell_view::CoopShellView;
use crate::theme::{CoopThemeTokens, IconTileTone};
use crate::typography::{cached_mono_font, tabular_num_features, CoopTypographyExt};
use crate::win32_host::current_local_hour;

pub const HERO_STAGE_HEIGHT_PX: f32 = 176.0;

#[derive(Default)]
pub(super) struct HeroMotion {
    started: Option<Instant>,
    from: f32,
    hovered: bool,
}

impl HeroMotion {
    // Pointer callbacks run with no rendered entity on GPUI's view stack.
    // Keep sampling pure, including when reversing a running animation.
    fn sample(&self, now: Instant, reduced: bool) -> (f32, bool) {
        if reduced {
            return (0., false);
        }
        let target = if self.hovered { 1. } else { 0. };
        let Some(started) = self.started else {
            return (target, false);
        };
        let t = now.saturating_duration_since(started).as_secs_f32() / 0.26;
        if t >= 1. || self.from == target {
            return (target, false);
        }
        let tail = t - 1.;
        let eased = 1. + tail * tail * (2.35 * tail + 1.35);
        (self.from + (target - self.from) * eased, true)
    }

    fn set_hovered(&mut self, hovered: bool, now: Instant, reduced: bool) -> bool {
        if self.hovered == hovered {
            return false;
        }
        self.from = self.sample(now, reduced).0;
        self.started = (!reduced).then_some(now);
        self.hovered = hovered;
        true
    }

    pub(crate) fn reset(&mut self) -> bool {
        let was_active = self.hovered || self.started.is_some() || self.from != 0.;
        self.started = None;
        self.from = 0.;
        self.hovered = false;
        was_active
    }
}

fn shadow(alpha: f32, y: f32, blur: f32) -> Vec<BoxShadow> {
    vec![BoxShadow {
        color: hsla(0., 0., 0., alpha),
        offset: point(px(0.), px(y)),
        blur_radius: px(blur),
        spread_radius: px(0.),
        inset: false,
    }]
}

fn stage(t: &CoopThemeTokens) -> Div {
    let dot = hsla(0., 0., if t.dark { 1. } else { 0. }, if t.dark { 0.14 } else { 0.13 });
    div()
        .relative()
        .w_full()
        .h(px(HERO_STAGE_HEIGHT_PX))
        .flex_shrink_0()
        .flex()
        .items_center()
        .justify_center()
        .overflow_hidden()
        .rounded(px(t.radius_stage))
        .bg(linear_gradient(
            160.,
            linear_color_stop(t.stage_start, 0.),
            linear_color_stop(t.stage_end, 1.),
        ))
        .child(
            canvas(
                |_, _, _| (),
                move |bounds, _, window, _| {
                    // Paint the grid in one layout node, independent of window width.
                    let mut y = bounds.top() + px(7.);
                    while y < bounds.bottom() {
                        let mut x = bounds.left() + px(7.);
                        while x < bounds.right() {
                            window.paint_quad(fill(
                                Bounds::new(point(x, y), size(px(1.5), px(1.5))),
                                dot,
                            ));
                            x += px(14.);
                        }
                        y += px(14.);
                    }
                },
            )
            .absolute()
            .inset_0()
            .size_full(),
        )
}

pub(super) fn capture_scene(t: &CoopThemeTokens, lift: f32, pin: String, ocr: String) -> Div {
    let white = rgb(0xffffff);
    let mut selection = div()
        .absolute()
        .top(px(6. - lift * 3.))
        .bottom(px(8. + lift * 3.))
        .left(px(11. + lift * 2.))
        .right(px(18. - lift * 2.))
        .border(px(1.5))
        .border_color(t.accent)
        .bg(if t.dark { t.accent_soft } else { t.accent_soft.opacity(0.46) })
        .child(
            div()
                .absolute()
                .left(px(-1.5))
                .top(px(-19.))
                .bg(t.pri)
                .rounded_t(px(4.))
                .px(px(5.))
                .h(px(18.))
                .flex()
                .items_center()
                .font_family(cached_mono_font())
                .font_features(tabular_num_features())
                .text_size(px(10.))
                .text_color(white)
                .child("1280 × 720"),
        );
    for (left, top) in [(true, true), (false, true), (true, false), (false, false)] {
        selection = selection.child(
            div()
                .absolute()
                .size(px(8.))
                .rounded(px(3.))
                .bg(white)
                .border(px(1.5))
                .border_color(t.accent)
                .when(left, |d| d.left(px(-5.)))
                .when(!left, |d| d.right(px(-5.)))
                .when(top, |d| d.top(px(-5.)))
                .when(!top, |d| d.bottom(px(-5.))),
        );
    }
    div()
        .relative()
        .w(relative(0.70))
        .max_w(px(360.))
        .h(px(100.))
        .child(
            div()
                .absolute()
                .inset_0()
                .top(px(1. + lift))
                .rounded(px(t.radius_control))
                .bg(t.surface)
                .shadow(shadow(0.08, 1., 4.))
                .flex()
                .flex_col()
                .p(px(12.))
                .gap(px(8.))
                .children(
                    [0.3, 0.7, 0.55, 0.82]
                        .into_iter()
                        .map(|w| {
                            div()
                                .w(relative(w))
                                .h(px(4.))
                                .rounded(px(2.))
                                .bg(t.text_3.opacity(if t.dark { 0.32 } else { 0.37 }))
                        }),
                ),
        )
        .child(selection)
        .child(
            div()
                .absolute()
                .right(px(-7. - lift * 5.))
                .bottom(px(-10. + lift * 6.))
                .flex()
                .items_center()
                .gap(px(8.))
                .h(px(28.))
                .px(px(9.))
                .rounded(px(t.radius_control))
                .text_size(px(10.))
                .text_color(white)
                .bg(rgb(0x232220))
                .shadow(shadow(0.24, 6., 14.))
                .child(coop_icon("act-rect", 12.).text_color(white))
                .child(coop_icon("act-arrow", 12.).text_color(white))
                .child(ocr)
                .child(pin)
                .child(
                    div()
                        .size(px(15.))
                        .flex()
                        .items_center()
                        .justify_center()
                        .rounded(px(4.))
                        .bg(t.pri)
                        .child(coop_icon("act-check", 11.).text_color(white)),
                ),
        )
}

pub(super) fn search_scene(t: &CoopThemeTokens, lift: f32, zh: bool) -> Div {
    let (query, first, second, preview) = if zh {
        (
            "季度产品汇报.pdf",
            "2026_季度产品汇报终稿.pdf",
            "桌面主视觉原稿.psd",
            "空格预览",
        )
    } else {
        (
            "Quarterly report.pdf",
            "2026_Final report.pdf",
            "Desktop.psd",
            "Space",
        )
    };
    let file_name = |name: &'static str| div().min_w_0().flex_1().truncate().child(name);
    div()
        .relative()
        .w(relative(0.80))
        .max_w(px(400.))
        .h(px(98.))
        .top(px(-lift))
        .flex()
        .flex_col()
        .rounded(px(t.radius_control))
        .bg(t.surface)
        .shadow(shadow(if t.dark { 0.09 } else { 0.11 }, 6., 15.))
        .text_color(t.text)
        .text_size(px(10.5))
        .whitespace_nowrap()
        .child(
            div()
                .h(px(32.))
                .flex()
                .items_center()
                .gap(px(8.))
                .px(px(11.))
                .border_b_1()
                .border_color(t.line)
                .child(coop_icon("nav-search", 13.).text_color(t.accent))
                .child(file_name(query))
                .child(
                    div()
                        .font_family(cached_mono_font())
                        .font_features(tabular_num_features())
                        .text_color(t.text_3)
                        .child("3.8 ms"),
                ),
        )
        .child(
            div()
                .mx(px(5.))
                .mt(px(5.))
                .relative()
                .left(px(3. * lift))
                .h(px(27.))
                .px(px(9.))
                .rounded(px(4.))
                .flex()
                .items_center()
                .gap(px(6.))
                .bg(t.accent_soft)
                .child(div().w(px(3.)).h(px(12.)).rounded(px(2.)).bg(t.accent))
                .child(file_name(first))
                .child(
                    div()
                        .relative()
                        .left(px(-5. * lift))
                        .text_color(t.accent)
                        .child(preview),
                ),
        )
        .child(
            div()
                .flex()
                .items_center()
                .h(px(29.))
                .px(px(14.))
                .gap(px(6.))
                .text_color(t.text_2)
                .child(file_name(second))
                .child(div().text_color(t.text_3).child(r"D:\Design")),
        )
}

impl CoopShellView {
    pub(crate) fn reset_hero_motions(&mut self) -> bool {
        let mut changed = false;
        for hero in &mut self.page_state.heroes {
            changed |= hero.reset();
        }
        changed
    }

    fn home_keycap(&self, key: &str, tokens: &CoopThemeTokens) -> Div {
        let label = if key == "snap_zones" {
            match self.i18n.code() {
                "zh" => "Shift + 拖动窗口",
                "zh-TW" => "Shift + 拖動視窗",
                "ar" => "Shift + سحب النافذة",
                _ => "Shift + Drag",
            }
            .to_string()
        } else {
            let mut keys = self.settings.shortcut_for(key);
            if keys.is_empty() {
                keys = self.settings.intended_shortcut_for(key);
            }
            if !self.is_tool_enabled(key) || keys.is_empty() {
                self.i18n.text("general.shortcutDisabled")
            } else {
                keys.join(" + ")
            }
        };
        coop_keycap(label, tokens, false)
    }

    fn render_featured_card(
        &self,
        idx: usize,
        t: &CoopThemeTokens,
        lift: f32,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let (module, key, title, description, scene) = if idx == 0 {
            (
                ModulePageId::Capture,
                "snip",
                "captureCard",
                "captureHint",
                capture_scene(
                    t,
                    lift,
                    self.i18n.text("coop.shell.pin"),
                    self.i18n.tr("coop.toolbar.ocr", "OCR"),
                ),
            )
        } else {
            (
                ModulePageId::Search,
                "file_search",
                "searchCard",
                "searchHint",
                search_scene(t, lift, self.i18n.code().starts_with("zh")),
            )
        };
        let hint = self.i18n.text(&format!("coop.shell.{description}"));
        let (press, focus, hover) = (t.press, t.text_2, t.btn_b);
        let card = div()
            .id(SharedString::from(format!("home-hero-{key}")))
            .focusable()
            .tab_index(0)
            .flex()
            .flex_col()
            .flex_1()
            .min_w_0()
            .cursor_pointer()
            .relative()
            .top(px(-3. * lift))
            .p(px(6.))
            .pb(px(16.))
            .gap(px(12.))
            .rounded(px(t.radius_card))
            .bg(t.surface)
            .border_1()
            .border_color(t.line)
            .when(lift > 0., |d| d.shadow(shadow(0.07 * lift, 4., 12.)))
            .hover(move |d| d.border_color(hover))
            .active(move |d| d.bg(press))
            .focus_visible(move |d| d.border_color(focus))
            .child(stage(t).child(scene))
            .child(
                div()
                    .flex()
                    .flex_col()
                    .gap(px(5.))
                    .px(px(10.))
                    .when(rtl, |d| d.text_right())
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .justify_between()
                            .gap(px(8.))
                            .when(rtl, |d| d.flex_row_reverse())
                            .child(
                                div()
                                    .min_w_0()
                                    .flex_1()
                                    .truncate()
                                    .text_card_title()
                                    .text_color(t.text)
                                    .child(self.i18n.text(&format!("coop.shell.{title}"))),
                            )
                            .child(self.home_keycap(key, t)),
                    )
                    .child(div().text_ui_regular().text_color(t.text_2).child(hint)),
            );
        // The lifted card must not move its own hover boundary under a
        // stationary pointer. Keep the original full-size hit area fixed.
        div()
            .id(SharedString::from(format!("home-hit-{key}")))
            .flex()
            .flex_1()
            .min_w_0()
            .cursor_pointer()
            .on_hover(cx.listener(move |this, hover: &bool, _, cx| {
                if this.page_state.heroes[idx]
                    .set_hovered(*hover, Instant::now(), this.reduced_motion)
                {
                    cx.notify();
                }
            }))
            .on_click(cx.listener(move |this, _, window, cx| {
                this.select_route(ShellRoute::Module(module), window, cx)
            }))
            .child(card)
    }

    pub(crate) fn render_home_page(
        &self,
        t: &CoopThemeTokens,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let row = || div().flex().when(rtl, |d| d.flex_row_reverse()).w_full();
        let header = row()
            .items_start()
            .justify_between()
            .gap(px(12.))
            .child(
                div()
                    .min_w_0()
                    .flex_1()
                    .flex()
                    .flex_col()
                    .gap(px(3.))
                    .when(rtl, |d| d.text_right())
                    .child(
                        div()
                            .text_page_title()
                            .text_color(t.text)
                            .child(self.i18n.greeting_for_hour(current_local_hour())),
                    )
                    .child(
                        div()
                            .text_ui_regular()
                            .text_color(t.text_2)
                            .child(self.i18n.text("coop.shell.standby")),
                    ),
            )
            .child(
                div()
                    .flex()
                    .when(rtl, |d| d.flex_row_reverse())
                    .gap(px(10.))
                    .flex_shrink_0()
                    .child(
                        coop_button(
                            "home-shortcuts",
                            self.i18n.text("coop.shell.shortcuts"),
                            None,
                            ButtonKind::Secondary,
                            t,
                        )
                        .on_click(cx.listener(|this, _, _, cx| this.open_shortcuts(cx))),
                    )
                    .child(
                        coop_button(
                            "home-guide",
                            self.i18n.text("coop.shell.guide"),
                            None,
                            ButtonKind::Primary,
                            t,
                        )
                        .on_click(cx.listener(|this, _, _, cx| this.open_guide(cx))),
                    ),
            );
        let visible = window.is_visible()
            && !crate::standby::is_hidden(window.window_handle().window_id(), cx);
        let now = Instant::now();
        let [capture, search] = self.page_state.heroes
            .each_ref()
            .map(|state| state.sample(now, self.reduced_motion || !visible));
        if visible && (capture.1 || search.1) {
            window.request_animation_frame();
        }
        let cards = row()
            .gap(px(16.))
            .mt(px(26.))
            .child(self.render_featured_card(0, t, capture.0, cx))
            .child(self.render_featured_card(1, t, search.0, cx));
        let more = row()
            .items_center()
            .justify_between()
            .mt(px(26.))
            .mb(px(6.))
            .child(
                div()
                    .text_section_title()
                    .text_color(t.text)
                    .child(self.i18n.text("coop.shell.moreTools")),
            )
            .child(
                coop_button(
                    "home-modules",
                    self.i18n.text("coop.shell.allTools"),
                    None,
                    ButtonKind::Ghost,
                    t,
                )
                .min_w(px(0.))
                .when(!rtl, |d| d.pr(px(2.)))
                .when(rtl, |d| d.pl(px(2.)))
                .on_click(cx.listener(|this, _, _, cx| this.open_modules(cx))),
            );
        let mut list = coop_clipped_list_container(t).flex_shrink_0();
        for (i, (module, key, prefix, icon, tone)) in [
            (
                ModulePageId::Translate,
                "ocr",
                "translate",
                "tool-translate",
                IconTileTone::Purple,
            ),
            (
                ModulePageId::Input,
                "clipboard",
                "input",
                "nav-input",
                IconTileTone::Green,
            ),
            (
                ModulePageId::Window,
                "snap_zones",
                "window",
                "nav-window",
                IconTileTone::Amber,
            ),
        ]
        .into_iter()
        .enumerate()
        {
            let trailing = div()
                .flex()
                .items_center()
                .gap(px(10.))
                .when(rtl, |d| d.flex_row_reverse())
                .child(self.home_keycap(key, t))
                .child(
                    coop_icon("act-chevron-right", 14.)
                        .text_color(t.text_3)
                        .when(rtl, |icon| {
                            icon.with_transformation(Transformation::scale(size(-1., 1.)))
                        }),
                );
            let focus = t.tile;
            list = list
                .when(i > 0, |d| d.child(coop_inset_divider_rtl(t, rtl)))
                .child(
                    coop_list_row_rtl(
                        SharedString::from(format!("home-{key}")),
                        icon,
                        tone,
                        self.i18n.text(&format!("coop.shell.{prefix}Card")),
                        self.i18n.text(&format!("coop.shell.{prefix}Hint")),
                        trailing.into_any_element(),
                        t,
                        rtl,
                    )
                    .cursor_pointer()
                    .focusable()
                    .tab_index(0)
                    .focus_visible(move |d| d.bg(focus))
                    .on_click(cx.listener(move |this, _, window, cx| {
                        this.select_route(ShellRoute::Module(module), window, cx)
                    })),
                );
        }
        div()
            .id("home-scroll-page")
            .size_full()
            .min_h_0()
            .min_w_0()
            .overflow_y_scroll()
            .child(
                div()
                    .flex()
                    .flex_col()
                    .flex_shrink_0()
                    .w_full()
                    .child(header)
                    .child(cards)
                    .child(more)
                    .child(list),
            )
    }
}

#[cfg(test)]
mod tests {
    use super::{HeroMotion, Instant};
    use crate::catalog::{tools_for_module, ModulePageId, TOOL_CATALOG};

    #[test]
    fn hover_reversals_need_no_render_context_and_stop_requesting_frames() {
        use std::time::Duration;
        let mut motion = HeroMotion::default();
        let start = Instant::now();
        assert_eq!(motion.sample(start, false), (0., false));
        for i in 0..1000 {
            let now = start + Duration::from_millis(i * 10);
            let before = motion.sample(now, false).0;
            assert!(motion.set_hovered(i % 2 == 0, now, false));
            assert!(!motion.set_hovered(i % 2 == 0, now, false));
            let (after, active) = motion.sample(now, false);
            assert!(active && (after - before).abs() < 0.00001);
        }
        let idle = start + Duration::from_secs(11);
        assert_eq!(motion.sample(idle, false), (0., false));
        assert!(motion.set_hovered(true, idle, true));
        assert_eq!(motion.sample(idle, true), (0., false));
    }

    #[test]
    fn five_home_destinations_cover_all_tools_once() {
        let mut ids: Vec<_> = ModulePageId::all()
            .iter()
            .flat_map(|m| tools_for_module(*m))
            .map(|tool| tool.tool_id)
            .collect();
        ids.sort_unstable();
        assert_eq!(ModulePageId::all().len(), 5);
        assert_eq!(TOOL_CATALOG.len(), 32);
        assert_eq!(ids, (1..=32).collect::<Vec<_>>());
    }
}
