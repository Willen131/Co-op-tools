// Purpose: Settings page covering orthogonal dual theme, 16 locales, privacy, integration and hotkeys.
// Entry: CoopShellView::render_settings_page().
// Scope: GPUI settings lists with live propagation to existing auxiliary windows.
// Ownership: N-03 views/settings.rs (paired with views/settings_sections.rs).
// Thread: UI-Thread GPUI render pass.
// Failure: Show save and host errors without disabling privacy controls.

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    anchored, deferred, div, point, px, App, Context, Div, InteractiveElement, IntoElement,
    MouseButton, ParentElement, SharedString, StatefulInteractiveElement as _, Styled as _, Window,
};

use crate::assets::coop_icon;
use crate::i18n::LOCALE_SPECS;
use crate::primitives::{
    coop_button, coop_clipped_list_container, coop_inset_divider_rtl, coop_list_icon,
    coop_segmented_control, ButtonKind,
};
use crate::settings_store::SettingsSnapshot;
use crate::shell_view::CoopShellView;
use crate::theme::IconTileTone;
use crate::theme::{ColorSchemeMode, CoopThemeTokens, ThemeVariant};
use crate::typography::CoopTypographyExt;
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};

fn sync_open_surface<V: AuxiliarySurfaceView>(
    ctx: &SharedShellContext,
    theme_only: bool,
    cx: &mut App,
) {
    let Some(handle) = V::surface_kind().window(cx) else {
        return;
    };
    if crate::standby::is_hidden(handle.window_id(), cx) {
        return;
    }
    let mut next_ctx = ctx.clone();
    next_ctx.prewarming = theme_only;
    let _ = handle.update(cx, |root, _window, cx| {
        if let Ok(root) = root.downcast::<gpui_kit::base::Root>() {
            if let Ok(view) = root.read(cx).view().clone().downcast::<V>() {
                view.update(cx, |view, cx| view.apply_context(&next_ctx, cx));
            }
        }
    });
}

pub(crate) fn propagate_appearance_to_open_surfaces(ctx: SharedShellContext, cx: &mut App) {
    sync_open_surface::<crate::views::tray::TrayBentoView>(&ctx, true, cx);
    sync_open_surface::<crate::views::todo::TodoWindowView>(&ctx, true, cx);
    sync_open_surface::<crate::views::clipboard::ClipboardDrawerView>(&ctx, true, cx);
    sync_open_surface::<crate::views::ocr::OcrView>(&ctx, false, cx);
    sync_open_surface::<crate::views::translator::TranslatorWindowView>(&ctx, false, cx);
    sync_open_surface::<crate::views::superpanel::SuperPanelView>(&ctx, false, cx);
    sync_open_surface::<crate::views::quicklook::QuickLookView>(&ctx, false, cx);
    sync_open_surface::<crate::views::search::OmniSearchView>(&ctx, false, cx);
    let _ = AuxiliarySurfaceKind::TrayBento;
}

impl CoopShellView {
    fn notify_open_surfaces(&self, cx: &mut Context<Self>) {
        let shared = self.shared_context();
        App::defer(cx, move |cx| {
            propagate_appearance_to_open_surfaces(shared, cx);
        });
    }

    pub(crate) fn render_settings_page(
        &self,
        t: &CoopThemeTokens,
        _window: &mut Window,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let count = preference_count(&self.settings, &SettingsSnapshot::default());
        let (ok, status) = self.status_display();
        let header = div()
            .flex()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .justify_between()
            .gap(px(12.))
            .min_h(px(36.))
            .flex_shrink_0()
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(px(8.))
                    .when(rtl, |d| d.flex_row_reverse())
                    .child(crate::primitives::brand_icon(t))
                    .child(div().text_page_title().text_color(t.text)
                        .child(self.i18n.text("coop.toolbar.settings"))),
            )
            .when(!ok, |d| {
                d.child(
                    div()
                        .text_caption_regular()
                        .text_color(t.text_2)
                        .child(status),
                )
            })
            .when(count > 0, |d| {
                d.child(
                    coop_button(
                        "settings-reset",
                        format!("{} ({count})", self.i18n.text("coop.shell.resetDefaults")),
                        Some("act-undo"),
                        ButtonKind::Secondary,
                        t,
                    )
                    .on_click(cx.listener(|this, _, _, cx| this.restore_preferences(cx))),
                )
            });
        let section = |title: &str| {
            div()
                .flex()
                .flex_col()
                .w_full()
                .flex_shrink_0()
                .gap(px(10.))
                .child(
                    div()
                        .text_section_title()
                        .text_color(t.text)
                        .when(rtl, |d| d.text_right())
                        .child(match (title, self.i18n.code()) {
                            ("nav.hotkeys", "zh") => "全局快捷键".to_owned(),
                            ("nav.hotkeys", "zh-TW") => "全域快速鍵".to_owned(),
                            ("nav.hotkeys", "en") => "Global shortcuts".to_owned(),
                            _ => self.i18n.text(title),
                        }),
                )
        };
        let privacy = coop_clipped_list_container(t)
            .child(self.render_settings_memory_mode_card(t, cx))
            .child(coop_inset_divider_rtl(t, rtl))
            .child(self.render_settings_pure_offline_card(t, cx))
            .child(self.render_settings_runtime_prefs_card(t, cx));
        div()
            .on_mouse_down(
                MouseButton::Left,
                cx.listener(|this, _, _, cx| {
                    if this.edit_hotkey.take().is_some() {
                        cx.notify();
                    }
                }),
            )
            .flex()
            .flex_col()
            .size_full()
            .gap(px(20.))
            .child(header)
            .child(
                div()
                    .id("settings-scroll-page")
                    .flex_1()
                    .min_h_0()
                    .min_w_0()
                    .overflow_y_scroll()
                    .child(
                        div()
                            .flex()
                            .flex_col()
                            .w_full()
                            .gap(px(26.))
                            .pb(px(24.))
                            .child(
                                section("coop.shell.appearance").child(self.appearance_list(t, cx)),
                            )
                            .child(section("coop.shell.privacy").child(privacy))
                            .child(
                                section("coop.shell.integration")
                                    .child(self.render_settings_integration_card(t, cx)),
                            )
                            .child(
                                section("nav.hotkeys")
                                    .child(self.render_settings_hotkeys_card(t, cx)),
                            ),
                    ),
            )
    }

    fn appearance_list(&self, t: &CoopThemeTokens, cx: &mut Context<Self>) -> Div {
        let rtl = self.i18n.is_rtl();
        let row = |key: &str, icon: &str, tone| {
            div()
                .flex()
                .when(rtl, |d| d.flex_row_reverse())
                .items_center()
                .justify_between()
                .w_full()
                .min_h(px(60.))
                .flex_wrap()
                .gap(px(8.))
                .px(px(18.))
                .py(px(10.))
                .child(
                    div()
                        .flex()
                        .when(rtl, |d| d.flex_row_reverse())
                        .gap(px(16.))
                        .items_center()
                        .child(coop_list_icon(icon, tone, t))
                        .child(div().text_ui_regular().child(self.i18n.text(key))),
                )
        };
        let variants = [ThemeVariant::Clay, ThemeVariant::Blue];
        let modes = [
            ColorSchemeMode::Light,
            ColorSchemeMode::Dark,
            ColorSchemeMode::System,
        ];
        let label = |name: &str| self.i18n.text(&format!("coop.theme.{name}"));
        let palette = coop_segmented_control(
            "settings-theme",
            &[&label("clay"), &label("blue")],
            variants
                .iter()
                .position(|v| *v == self.variant)
                .unwrap_or(0),
            t,
            cx.listener(move |this, index: &usize, _, cx| {
                if this.variant != variants[*index] {
                    this.set_variant(variants[*index], cx);
                    this.notify_open_surfaces(cx);
                }
            }),
        );
        let mode = coop_segmented_control(
            "settings-mode",
            &[&label("light"), &label("dark"), &label("system")],
            modes
                .iter()
                .position(|m| *m == self.color_mode)
                .unwrap_or(0),
            t,
            cx.listener(move |this, index: &usize, _, cx| {
                if this.color_mode != modes[*index] {
                    this.set_color_mode(modes[*index], cx);
                    this.notify_open_surfaces(cx);
                }
            }),
        );
        coop_clipped_list_container(t)
            .child(row("coop.shell.style", "nav-settings", IconTileTone::Purple).child(palette))
            .child(coop_inset_divider_rtl(t, rtl))
            .child(row("coop.shell.mode", "act-theme-sun", IconTileTone::Amber).child(mode))
            .child(coop_inset_divider_rtl(t, rtl))
            .child(
                row("general.language", "tool-translate", IconTileTone::Blue)
                    .child(self.language_picker(t, cx)),
            )
    }

    fn language_picker(&self, t: &CoopThemeTokens, cx: &mut Context<Self>) -> Div {
        let rtl = self.i18n.is_rtl();
        let open = self.page_state.language_menu;
        let trigger = coop_button(
            "settings-language",
            self.i18n.locale().native_name,
            None,
            ButtonKind::Secondary,
            t,
        )
        .min_w(px(164.))
        .justify_between()
        .child(
            coop_icon("act-chevron-right", 14.)
                .text_color(t.text_2)
                .with_transformation(gpui_kit::Transformation::rotate(gpui_kit::Radians(
                    if open {
                        -std::f32::consts::FRAC_PI_2
                    } else {
                        std::f32::consts::FRAC_PI_2
                    },
                ))),
        )
        .on_click(cx.listener(move |this, _, _, cx| {
            this.page_state.language_menu = !open;
            cx.notify();
        }));
        let picker = div().relative().child(trigger);
        if !open {
            return picker;
        }
        let mut menu = div()
            .id("settings-language-menu")
            .flex()
            .flex_col()
            .occlude()
            .w(px(164.))
            .h(px(264.))
            .overflow_y_scroll()
            .bg(t.surface)
            .rounded(px(t.radius_card))
            .shadow_lg()
            .p(px(4.))
            .on_mouse_down_out(cx.listener(|this, _, _, cx| {
                this.page_state.language_menu = false;
                cx.notify();
            }));
        let (hover, press, focus) = (t.hover, t.press, t.text_2);
        for spec in LOCALE_SPECS {
            let code = spec.code;
            let chosen = self.i18n.code() == code;
            menu = menu.child(
                div()
                    .id(SharedString::from(format!("lang-{code}")))
                    .flex_shrink_0()
                    .tab_index(0)
                    .cursor_pointer()
                    .flex()
                    .items_center()
                    .justify_between()
                    .when(rtl, |d| d.flex_row_reverse())
                    .h(px(32.))
                    .px(px(10.))
                    .rounded(px(t.radius_control))
                    .text_ui_regular()
                    .when(chosen, |d| {
                        d.bg(t.tile)
                            .child(coop_icon("act-check", 13.).text_color(t.text))
                    })
                    .hover(move |d| d.bg(hover))
                    .active(move |d| d.bg(press))
                    .focus_visible(move |d| d.border_1().border_color(focus))
                    .child(spec.native_name)
                    .on_click(cx.listener(move |this, _, _, cx| {
                        this.page_state.language_menu = false;
                        if !chosen {
                            this.set_language(code, cx);
                            this.notify_open_surfaces(cx);
                        }
                        cx.notify();
                    })),
            );
        }
        picker.child(
            deferred(
                anchored()
                    .snap_to_window()
                    .offset(point(px(0.), px(36.)))
                    .child(menu),
            )
            .priority(2),
        )
    }

    fn restore_preferences(&mut self, cx: &mut Context<Self>) {
        self.edit_hotkey = None;
        self.page_state.language_menu = false;
        if self.keycast_reposition_active {
            self.keycast_reposition_active = false;
            self.submit_keycast_payload("reposition off", false, cx);
        }
        let defaults = SettingsSnapshot::default();
        if self.persist_edit(cx, |s| reset_preferences(s, &defaults)) {
            self.sync_restored_appearance(cx);
            self.notify_open_surfaces(cx);
        }
    }
}

// Reset only in-app preferences. Module enablement, OS integration, and the explicit
// offline lock are independent choices and must not be changed by an appearance reset.
fn preference_count(s: &SettingsSnapshot, d: &SettingsSnapshot) -> usize {
    [
        s.palette != d.palette,
        s.appearance != d.appearance,
        s.language != d.language,
        s.destroy_ui != d.destroy_ui,
        s.color_picker_format != d.color_picker_format,
        s.awake_minutes != d.awake_minutes,
        s.dimmer_percent != d.dimmer_percent,
        s.port_confirm_kill != d.port_confirm_kill,
        s.clean_paste_strip_utm != d.clean_paste_strip_utm,
        s.keycast_position != d.keycast_position,
        (s.keycast_custom_x - d.keycast_custom_x).abs() > 0.05,
        (s.keycast_custom_y - d.keycast_custom_y).abs() > 0.05,
        s.keycast_font_size != d.keycast_font_size,
        s.keycast_opacity != d.keycast_opacity,
        s.keycast_filter_mode != d.keycast_filter_mode,
        s.keycast_duration != d.keycast_duration,
        s.keycast_merge_keys != d.keycast_merge_keys,
        s.keycast_merge_timeout != d.keycast_merge_timeout,
        s.keycast_bypass_fullscreen != d.keycast_bypass_fullscreen,
    ]
    .into_iter()
    .filter(|changed| *changed)
    .count()
        + crate::hotkeys::SECTIONS
            .iter()
            .filter(|&&key| {
                s.intended_shortcut_for(key) != d.intended_shortcut_for(key)
                    || (matches!(key, crate::hotkeys::AUDIO | crate::hotkeys::REVERSE)
                        && s.tool_enabled(key) != d.tool_enabled(key))
            })
            .count()
}

fn reset_preferences(s: &mut SettingsSnapshot, d: &SettingsSnapshot) {
    s.palette = d.palette;
    s.appearance = d.appearance;
    s.language.clone_from(&d.language);
    s.destroy_ui = d.destroy_ui;
    s.color_picker_format.clone_from(&d.color_picker_format);
    s.awake_minutes = d.awake_minutes;
    s.dimmer_percent = d.dimmer_percent;
    s.port_confirm_kill = d.port_confirm_kill;
    s.clean_paste_strip_utm = d.clean_paste_strip_utm;
    s.keycast_position.clone_from(&d.keycast_position);
    s.keycast_custom_x = d.keycast_custom_x;
    s.keycast_custom_y = d.keycast_custom_y;
    s.keycast_font_size = d.keycast_font_size;
    s.keycast_opacity = d.keycast_opacity;
    s.keycast_filter_mode.clone_from(&d.keycast_filter_mode);
    s.keycast_duration = d.keycast_duration;
    s.keycast_merge_keys = d.keycast_merge_keys;
    s.keycast_merge_timeout = d.keycast_merge_timeout;
    s.keycast_bypass_fullscreen = d.keycast_bypass_fullscreen;
    for key in crate::hotkeys::SECTIONS {
        s.set_shortcut(key, d.intended_shortcut_for(key));
    }
    s.discard_superseded_shortcuts();
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn restoring_secondary_bindings_does_not_enable_parent_tools() {
        let defaults = SettingsSnapshot::default();
        let mut settings = defaults.clone();
        settings.enabled_tools.insert("dialog_jump".into(), false);
        settings.enabled_tools.insert(crate::hotkeys::REVERSE.into(), false);
        settings.set_shortcut(crate::hotkeys::AUDIO, Vec::new());
        assert_eq!(preference_count(&settings, &defaults), 2);
        reset_preferences(&mut settings, &defaults);
        assert_eq!(preference_count(&settings, &defaults), 0);
        assert!(settings.tool_enabled(crate::hotkeys::REVERSE));
        assert!(settings.shortcut_enabled(crate::hotkeys::AUDIO));
        assert!(!settings.shortcut_enabled(crate::hotkeys::REVERSE));
    }

    #[test]
    fn restoring_preferences_keeps_privacy_and_external_integration() {
        let defaults = SettingsSnapshot::default();
        let mut settings = defaults.clone();
        settings.pure_offline = true;
        settings.auto_start_requested = true;
        settings.palette = ThemeVariant::Blue;
        settings.keycast_position = "custom".into();
        settings.keycast_custom_x = 55.5;
        settings.keycast_custom_y = 22.0;
        settings.keycast_font_size = 44;
        settings.keycast_opacity = 65;
        settings.keycast_filter_mode = "all_keys".into();
        settings.keycast_duration = 5000;
        settings.keycast_merge_keys = false;
        settings.keycast_merge_timeout = 2400;
        settings.keycast_bypass_fullscreen = false;
        settings.set_shortcut("clipboard", vec!["Ctrl".into(), "Q".into()]);
        assert_eq!(preference_count(&settings, &defaults), 12);
        reset_preferences(&mut settings, &defaults);
        assert_eq!(preference_count(&settings, &defaults), 0);
        assert_eq!(settings.keycast_position, "top_left");
        assert_eq!((settings.keycast_custom_x, settings.keycast_custom_y), (4.0, 6.0));
        assert_eq!((settings.keycast_font_size, settings.keycast_opacity), (28, 86));
        assert_eq!(settings.keycast_filter_mode, "shortcuts_and_confirm");
        assert_eq!((settings.keycast_duration, settings.keycast_merge_timeout), (2500, 1200));
        assert!(settings.keycast_merge_keys && settings.keycast_bypass_fullscreen);
        assert!(settings.pure_offline && settings.auto_start_requested);
    }
}
