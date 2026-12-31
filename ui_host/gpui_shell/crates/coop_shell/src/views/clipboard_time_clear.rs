// Purpose: Local-timezone exact timestamp formatter and acrylic clear-history panel for Clipboard drawer.
// Entry: format_exact_local_time(), ClearDateScope, ClearFormatScope, ClearPanelState, render_clear_panel().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_time_clear.rs (W3 WRITE_LOCK).
// Ownership: Submodule of clipboard.rs (`mod time_clear`); zero external time crate dependencies.
// Thread: format_exact_local_time() is pure Win32 FFI safe on any thread; render_clear_panel() runs on UI-Thread.
// Failure: Non-positive, overflow, or Win32 conversion failures safely return an empty string without panicking.

use crate::i18n::I18nCatalog;
use super::*;

const CLOSE_SVG_NAME: &str = "x";

#[cfg(windows)]
mod win_time {
    const WIN_EPOCH_OFFSET_SECS: u64 = 11_644_473_600;
    const TICKS_PER_SEC: u64 = 10_000_000;

    #[repr(C)]
    #[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
    pub(super) struct WinFileTime {
        pub dw_low_date_time: u32,
        pub dw_high_date_time: u32,
    }

    #[repr(C)]
    #[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
    pub(super) struct WinSystemTime {
        pub w_year: u16,
        pub w_month: u16,
        pub w_day_of_week: u16,
        pub w_day: u16,
        pub w_hour: u16,
        pub w_minute: u16,
        pub w_second: u16,
        pub w_milliseconds: u16,
    }

    #[link(name = "kernel32")]
    extern "system" {
        fn FileTimeToSystemTime(ft: *const WinFileTime, st: *mut WinSystemTime) -> i32;
        fn SystemTimeToTzSpecificLocalTime(
            tz: *const std::ffi::c_void,
            utc: *const WinSystemTime,
            local: *mut WinSystemTime,
        ) -> i32;
    }

    pub(super) fn unix_secs_to_filetime(unix_secs: i64) -> Option<WinFileTime> {
        if unix_secs <= 0 {
            return None;
        }
        let ticks = (unix_secs as u64).checked_add(WIN_EPOCH_OFFSET_SECS)?.checked_mul(TICKS_PER_SEC)?;
        if ticks > i64::MAX as u64 {
            return None;
        }
        Some(WinFileTime { dw_low_date_time: ticks as u32, dw_high_date_time: (ticks >> 32) as u32 })
    }

    pub(super) fn filetime_to_utc(ft: WinFileTime) -> Option<WinSystemTime> {
        let mut utc = WinSystemTime::default();
        // SAFETY: Stack-allocated POD FILETIME and SYSTEMTIME passed by valid pointers.
        (unsafe { FileTimeToSystemTime(&ft, &mut utc) } != 0).then_some(utc)
    }

    pub(super) fn local_from_unix(unix_secs: i64) -> Option<WinSystemTime> {
        let utc = filetime_to_utc(unix_secs_to_filetime(unix_secs)?)?;
        let mut local = WinSystemTime::default();
        // SAFETY: Null timezone pointer applies Windows active local timezone and DST rules.
        (unsafe { SystemTimeToTzSpecificLocalTime(std::ptr::null(), &utc, &mut local) } != 0).then_some(local)
    }

    pub(super) fn format_st(st: WinSystemTime, with_seconds: bool) -> String {
        if with_seconds {
            format!("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", st.w_year, st.w_month, st.w_day, st.w_hour, st.w_minute, st.w_second)
        } else {
            format!("{:04}-{:02}-{:02} {:02}:{:02}", st.w_year, st.w_month, st.w_day, st.w_hour, st.w_minute)
        }
    }
}

pub(super) fn format_exact_local_time(unix_secs: i64, with_seconds: bool) -> String {
    #[cfg(windows)]
    {
        win_time::local_from_unix(unix_secs)
            .map(|st| win_time::format_st(st, with_seconds))
            .unwrap_or_default()
    }
    #[cfg(not(windows))]
    {
        let _ = (unix_secs, with_seconds);
        String::new()
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub(super) enum ClearDateScope { #[default] All, LastHour, Today, Older7d }

impl ClearDateScope {
    const ALL: [Self; 4] = [Self::All, Self::LastHour, Self::Today, Self::Older7d];

    pub(super) fn as_ipc_str(self) -> &'static str {
        match self {
            Self::All => "all",
            Self::LastHour => "1h",
            Self::Today => "today",
            Self::Older7d => "older_7d",
        }
    }

    fn label_key(self) -> ClipText {
        match self {
            Self::All => ClipText::ScopeAllTime,
            Self::LastHour => ClipText::ScopeLastHour,
            Self::Today => ClipText::ScopeToday,
            Self::Older7d => ClipText::ScopeOlder7d,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub(super) enum ClearFormatScope { #[default] All, Text, Image, Files }

impl ClearFormatScope {
    const ALL: [Self; 4] = [Self::All, Self::Text, Self::Image, Self::Files];

    pub(super) fn as_ipc_str(self) -> &'static str {
        match self {
            Self::All => "all",
            Self::Text => "text",
            Self::Image => "image",
            Self::Files => "files",
        }
    }

    fn label_key(self) -> ClipText {
        match self {
            Self::All => ClipText::FormatAll,
            Self::Text => ClipText::FormatTextOnly,
            Self::Image => ClipText::FormatImageOnly,
            Self::Files => ClipText::FormatFilesOnly,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub(super) struct ClearPanelState {
    pub open: bool,
    pub scope: ClearDateScope,
    pub format: ClearFormatScope,
}

impl ClipboardDrawerView {
    pub(super) fn set_clear_scope(&mut self, scope: ClearDateScope, cx: &mut Context<Self>) {
        if self.clear_panel.scope == scope { return; }
        self.clear_panel.scope = scope;
        cx.notify();
    }

    pub(super) fn set_clear_format(&mut self, format: ClearFormatScope, cx: &mut Context<Self>) {
        if self.clear_panel.format == format { return; }
        self.clear_panel.format = format;
        cx.notify();
    }
}

pub(super) const CLEAR_PANEL_PAD_PX: f32 = 12.0;
#[cfg(test)]
pub(super) const CLEAR_PANEL_BORDER_PX: f32 = 1.0;
pub(super) const CLEAR_PANEL_GAP_PX: f32 = 10.0;
pub(super) const CLEAR_CHIP_ROW_GAP_PX: f32 = 6.0;
pub(super) const CLEAR_CHIP_PAD_X_PX: f32 = 9.0;
pub(super) const CLEAR_CHIP_PAD_Y_PX: f32 = 4.0;
#[cfg(test)]
pub(super) const CLEAR_CHIP_BORDER_PX: f32 = 1.0;
pub(super) const CLEAR_ACTIONS_GAP_PX: f32 = 8.0;
pub(super) const CLEAR_ACTION_H_PX: f32 = 30.0;
pub(super) const CLEAR_ACTION_PAD_X_PX: f32 = 10.0;
pub(super) const CLEAR_ACTION_GAP_PX: f32 = 6.0;
pub(super) const CLEAR_ACTION_ICON_PX: f32 = 14.0;
#[cfg(test)]
pub(super) const CLEAR_ACTION_BORDER_PX: f32 = 1.0;

fn render_choice_chip(
    id: SharedString,
    label: &'static str,
    selected: bool,
    rtl: bool,
    tokens: &CoopThemeTokens,
    hover_bg: Hsla,
    idle_border: Hsla,
) -> gpui_kit::Stateful<gpui_kit::Div> {
    let focus_border = tokens.text;
    div()
        .id(id).tab_index(0).cursor_pointer().flex().items_center().justify_center()
        .flex_shrink_0().max_w_full().whitespace_nowrap()
        .px(px(CLEAR_CHIP_PAD_X_PX)).py(px(CLEAR_CHIP_PAD_Y_PX))
        .rounded_full().border_1().text_caption_regular()
        .when(rtl, |d| d.text_right())
        .focus_visible(move |s| s.border_color(focus_border))
        .when(selected, |d| d.bg(tokens.accent_soft).border_color(tokens.accent).text_color(tokens.accent))
        .when(!selected, |d| {
            d.bg(tokens.tile).border_color(idle_border).text_color(tokens.text_2).hover(move |s| s.bg(hover_bg))
        })
        .child(label)
}

fn render_panel_action(
    id: &'static str,
    label: &'static str,
    icon_name: &'static str,
    primary: bool,
    rtl: bool,
    tokens: &CoopThemeTokens,
    hover_bg: Hsla,
) -> gpui_kit::Stateful<gpui_kit::Div> {
    let transparent = gpui_kit::hsla(0.0, 0.0, 0.0, 0.0);
    let (bg, border, fg, hover, press) = if primary {
        (tokens.pri, tokens.pri, tokens.pri_fg, tokens.pri_h, tokens.pri_p)
    } else {
        (transparent, transparent, tokens.text_2, hover_bg, tokens.press)
    };
    let focus_border = tokens.text;
    div()
        .id(id).tab_index(0).cursor_pointer().flex().flex_row()
        .when(rtl, |d| d.flex_row_reverse())
        .items_center().justify_center().flex_shrink_0().max_w_full().whitespace_nowrap()
        .h(px(CLEAR_ACTION_H_PX)).px(px(CLEAR_ACTION_PAD_X_PX)).gap(px(CLEAR_ACTION_GAP_PX))
        .rounded(px(tokens.radius_control)).bg(bg).border_1().border_color(border)
        .focus_visible(move |s| s.border_color(focus_border))
        .hover(move |s| s.bg(hover)).active(move |s| s.bg(press))
        .text_ui_regular().text_color(fg)
        .child(coop_icon(icon_name, CLEAR_ACTION_ICON_PX).flex_shrink_0().text_color(fg))
        .child(div().flex_shrink_0().whitespace_nowrap().child(label))
}

pub(super) fn render_clear_panel(
    state: ClearPanelState,
    i18n: &I18nCatalog,
    tokens: &CoopThemeTokens,
    entity: gpui_kit::WeakEntity<ClipboardDrawerView>,
) -> AnyElement {
    if !state.open {
        return div().into_any_element();
    }
    let rtl = i18n.is_rtl();
    let acrylic = acrylic_palette(tokens.dark);
    let hover_bg = acrylic.hover;
    let focus_border = tokens.text;
    let (e_close, e_cancel, e_confirm) = (entity.clone(), entity.clone(), entity.clone());

    let scope_row = div()
        .flex().flex_row().flex_wrap().when(rtl, |d| d.flex_row_reverse())
        .items_center().justify_start().w_full().gap(px(CLEAR_CHIP_ROW_GAP_PX))
        .children(ClearDateScope::ALL.into_iter().map(|scope| {
            let e_scope = entity.clone();
            render_choice_chip(
                SharedString::from(format!("clip-clear-scope-{}", scope.as_ipc_str())),
                clip_text(scope.label_key(), i18n), state.scope == scope, rtl, tokens, hover_bg, acrylic.border,
            )
            .on_click(move |_, _, cx| {
                let _ = e_scope.update(cx, |this, cx| this.set_clear_scope(scope, cx));
            })
        }));

    let format_row = div()
        .flex().flex_row().flex_wrap().when(rtl, |d| d.flex_row_reverse())
        .items_center().justify_start().w_full().gap(px(CLEAR_CHIP_ROW_GAP_PX))
        .children(ClearFormatScope::ALL.into_iter().map(|format| {
            let e_fmt = entity.clone();
            render_choice_chip(
                SharedString::from(format!("clip-clear-fmt-{}", format.as_ipc_str())),
                clip_text(format.label_key(), i18n), state.format == format, rtl, tokens, hover_bg, acrylic.border,
            )
            .on_click(move |_, _, cx| {
                let _ = e_fmt.update(cx, |this, cx| this.set_clear_format(format, cx));
            })
        }));

    let header = div()
        .flex().flex_row().when(rtl, |d| d.flex_row_reverse()).items_center().justify_between().w_full().gap(px(8.0))
        .child(
            div().flex().flex_row().when(rtl, |d| d.flex_row_reverse()).items_center().flex_1().min_w_0().gap(px(7.0))
                .child(coop_icon("trash-2", 15.0).flex_shrink_0().text_color(tokens.accent))
                .child(
                    div().flex_1().min_w_0().truncate().whitespace_nowrap().text_section_title()
                        .when(rtl, |d| d.text_right()).text_color(tokens.text)
                        .child(clip_text(ClipText::ClearPanelTitle, i18n)),
                ),
        )
        .child(
            div().id("clip-clear-panel-close").tab_index(0).cursor_pointer().flex().items_center().justify_center()
                .flex_shrink_0().size(px(24.0)).rounded(px(tokens.radius_control))
                .border_1().border_color(gpui_kit::hsla(0.0, 0.0, 0.0, 0.0))
                .focus_visible(move |s| s.border_color(focus_border))
                .hover(move |s| s.bg(hover_bg))
                .on_click(move |_, window, cx| { let _ = e_close.update(cx, |this, cx| this.close_clear_panel(window, cx)); })
                .child(coop_icon(CLOSE_SVG_NAME, 13.0).flex_shrink_0().text_color(tokens.text_2)),
        );

    let keep_pinned = div()
        .flex().flex_row().when(rtl, |d| d.flex_row_reverse()).items_center().w_full()
        .px(px(8.0)).py(px(6.0)).gap(px(6.0)).rounded(px(tokens.radius_control))
        .bg(acrylic.bar).border_1().border_color(acrylic.divider)
        .child(coop_icon("shield", 13.0).flex_shrink_0().text_color(tokens.accent))
        .child(
            div().flex_1().min_w_0().text_caption_regular().when(rtl, |d| d.text_right())
                .text_color(tokens.text_2).child(clip_text(ClipText::ClearKeepPinnedHint, i18n)),
        );

    let actions = div()
        .flex().flex_row().flex_wrap().when(rtl, |d| d.flex_row_reverse())
        .items_center().justify_end().w_full().gap(px(CLEAR_ACTIONS_GAP_PX))
        .child(
            render_panel_action(
                "clip-clear-cancel", clip_text(ClipText::ClearCancelBtn, i18n), CLOSE_SVG_NAME, false, rtl, tokens, hover_bg,
            )
            .on_click(move |_, window, cx| { let _ = e_cancel.update(cx, |this, cx| this.close_clear_panel(window, cx)); }),
        )
        .child(
            render_panel_action(
                "clip-clear-confirm", clip_text(ClipText::ClearConfirmBtn, i18n), "trash-2", true, rtl, tokens, hover_bg,
            )
            .on_click(move |_, window, cx| { let _ = e_confirm.update(cx, |this, cx| this.confirm_clear_history(window, cx)); }),
        );

    div()
        .id("clip-clear-panel").flex().flex_col().flex_shrink_0().w_full()
        .p(px(CLEAR_PANEL_PAD_PX)).gap(px(CLEAR_PANEL_GAP_PX))
        .rounded(px(tokens.radius_card)).bg(tokens.surface).border_1().border_color(acrylic.border)
        .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
        .child(header).child(scope_row).child(format_row).child(keep_pinned).child(actions)
        .into_any_element()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn is_valid_timestamp_shape(text: &str, with_seconds: bool) -> bool {
        let b = text.as_bytes();
        let expected = if with_seconds { 19 } else { 16 };
        if b.len() != expected || b[4] != b'-' || b[7] != b'-' || b[10] != b' ' || b[13] != b':' {
            return false;
        }
        if with_seconds && b[16] != b':' {
            return false;
        }
        b.iter().enumerate().all(|(i, c)| matches!(i, 4 | 7 | 10 | 13 | 16) || c.is_ascii_digit())
    }

    #[test]
    fn format_exact_local_time_rejects_zero_negative_and_overflow_inputs() {
        for bad in [0, -1, -86_400, i64::MIN, i64::MAX, 1_000_000_000_000] {
            assert_eq!(format_exact_local_time(bad, false), "");
            assert_eq!(format_exact_local_time(bad, true), "");
        }
        #[cfg(windows)]
        {
            let invalid_ft = win_time::WinFileTime { dw_low_date_time: u32::MAX, dw_high_date_time: u32::MAX };
            assert!(win_time::filetime_to_utc(invalid_ft).is_none());
        }
    }

    #[test]
    fn format_exact_local_time_handles_leap_days_and_second_precision() {
        // 2024-02-29 10:05:09 UTC and 2000-02-29 11:22:33 UTC (century leap year).
        let (leap_2024, leap_2000) = (1_709_201_109_i64, 951_823_353_i64);
        #[cfg(windows)]
        {
            let u24 = win_time::filetime_to_utc(win_time::unix_secs_to_filetime(leap_2024).unwrap()).unwrap();
            assert_eq!((u24.w_year, u24.w_month, u24.w_day, u24.w_hour, u24.w_minute, u24.w_second), (2024, 2, 29, 10, 5, 9));
            let u00 = win_time::filetime_to_utc(win_time::unix_secs_to_filetime(leap_2000).unwrap()).unwrap();
            assert_eq!((u00.w_year, u00.w_month, u00.w_day, u00.w_hour, u00.w_minute, u00.w_second), (2000, 2, 29, 11, 22, 33));
            for (ts, sec_suffix) in [(leap_2024, ":09"), (leap_2000, ":33"), (1, ":01")] {
                let short = format_exact_local_time(ts, false);
                let full = format_exact_local_time(ts, true);
                assert!(is_valid_timestamp_shape(&short, false), "unexpected short format: {short}");
                assert!(is_valid_timestamp_shape(&full, true), "unexpected full format: {full}");
                assert!(full.starts_with(&short) && full.ends_with(sec_suffix));
                assert_eq!(full, win_time::format_st(win_time::local_from_unix(ts).unwrap(), true));
            }
        }
    }

    #[test]
    fn clear_scopes_map_exact_ipc_protocol_and_panel_defaults() {
        let state = ClearPanelState::default();
        assert_eq!(state, ClearPanelState { open: false, scope: ClearDateScope::All, format: ClearFormatScope::All });
        assert_eq!(ClearDateScope::ALL.map(ClearDateScope::as_ipc_str), ["all", "1h", "today", "older_7d"]);
        assert_eq!(ClearFormatScope::ALL.map(ClearFormatScope::as_ipc_str), ["all", "text", "image", "files"]);

        let active = ClearPanelState { open: true, scope: ClearDateScope::Older7d, format: ClearFormatScope::Image };
        assert!(active.open);
        assert_eq!((active.scope.as_ipc_str(), active.format.as_ipc_str()), ("older_7d", "image"));

        let ar = I18nCatalog::load("ar");
        assert!(ar.is_rtl());
        assert!(ClearDateScope::ALL.into_iter().all(|s| !clip_text(s.label_key(), &ar).is_empty()));
        assert!(ClearFormatScope::ALL.into_iter().all(|f| !clip_text(f.label_key(), &ar).is_empty()));
    }

    const DPI_PROFILES: [(f32, f32); 4] = [
        (1.00, 1.00), // 100% DPI
        (1.25, 1.06), // 125% DPI fractional hinting
        (1.50, 1.08), // 150% DPI fractional hinting
        (2.00, 1.10), // 200% DPI high-DPI glyph headroom
    ];

    fn snap_dip(val: f32, dpi_scale: f32) -> f32 {
        (val * dpi_scale).ceil() / dpi_scale
    }

    fn text_dip(label: &str, font_px: f32, dpi_scale: f32, glyph_factor: f32) -> f32 {
        let base = crate::primitives::button::estimate_single_line_width_px(label, font_px);
        snap_dip(base * glyph_factor, dpi_scale)
    }

    fn wrapped_rows(widths: &[f32], gap: f32, max_w: f32) -> usize {
        let mut rows = 1usize;
        let mut used = 0.0f32;
        for &w in widths {
            if used > 0.0 && used + gap + w > max_w {
                rows += 1;
                used = w;
            } else if used > 0.0 {
                used += gap + w;
            } else {
                used = w;
            }
        }
        rows
    }

    #[test]
    fn header_single_line_budget_preserves_title_and_close_across_16_locales_and_dpis() {
        use crate::i18n::LOCALE_SPECS;
        use crate::primitives::SWITCH_WIDTH_PX;
        use crate::typography::{TYPE_BODY, TYPE_CAPTION};
        use super::super::render::{
            DRAWER_INNER_W_PX, HEADER_ACTION_BORDER_PX, HEADER_ACTION_GAP_PX, HEADER_ACTION_ICON_PX,
            HEADER_ACTION_PAD_X_PX, HEADER_CLOSE_RESERVE_PX, HEADER_CONTROLS_GAP_PX,
            HEADER_EDGE_PAD_PX, HEADER_MAIN_GAP_PX,
        };

        let action_chrome = HEADER_ACTION_PAD_X_PX * 2.0
            + HEADER_ACTION_ICON_PX
            + HEADER_ACTION_GAP_PX
            + HEADER_ACTION_BORDER_PX * 2.0;
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let title = cat.tr("tray.pillClipboard", "");
            let pin = cat.tr("clipboard.actionPin", "");
            let refresh = cat.tr("common.refresh", "");
            let clear = clip_text(ClipText::ClearHistoryBtn, &cat);
            assert!(!title.is_empty() && !pin.is_empty() && !refresh.is_empty() && !clear.is_empty());
            for (dpi_scale, glyph_factor) in DPI_PROFILES {
                let pin_w = snap_dip(action_chrome, dpi_scale) + text_dip(&pin, TYPE_CAPTION, dpi_scale, glyph_factor);
                let ref_w = snap_dip(action_chrome, dpi_scale) + text_dip(&refresh, TYPE_CAPTION, dpi_scale, glyph_factor);
                let clr_w = snap_dip(action_chrome, dpi_scale) + text_dip(clear, TYPE_CAPTION, dpi_scale, glyph_factor);
                let controls_w = SWITCH_WIDTH_PX + pin_w + ref_w + clr_w + HEADER_CLOSE_RESERVE_PX
                    + HEADER_CONTROLS_GAP_PX * 4.0;
                let title_budget = DRAWER_INNER_W_PX - HEADER_EDGE_PAD_PX - HEADER_MAIN_GAP_PX - controls_w;
                let title_w = text_dip(&title, TYPE_BODY, dpi_scale, glyph_factor);
                assert!(
                    title_budget >= title_w && title_budget >= 120.0,
                    "header squeezed in {} @{:.0}%: controls={controls_w:.1}, budget={title_budget:.1}, title={title_w:.1}",
                    spec.code, dpi_scale * 100.0
                );
            }
        }
    }

    #[test]
    fn batch_bar_and_clear_panel_wrap_cleanly_across_16_locales_and_dpis() {
        use crate::i18n::LOCALE_SPECS;
        use crate::typography::{TYPE_BODY, TYPE_CAPTION};
        use super::super::render::{
            BATCH_ACTIONS_GAP_PX, BATCH_ACTION_PAD_X_PX, BATCH_BAR_BORDER_PX, BATCH_BAR_GAP_PX,
            BATCH_BAR_PAD_X_PX, BATCH_DELETE_GAP_PX, BATCH_DELETE_ICON_PX, BATCH_DELETE_PAD_X_PX,
            DRAWER_CONTENT_W_PX,
        };

        let batch_inner_w = DRAWER_CONTENT_W_PX - (BATCH_BAR_PAD_X_PX + BATCH_BAR_BORDER_PX) * 2.0;
        let panel_inner_w = DRAWER_CONTENT_W_PX - (CLEAR_PANEL_PAD_PX + CLEAR_PANEL_BORDER_PX) * 2.0;
        let chip_chrome = CLEAR_CHIP_PAD_X_PX * 2.0 + CLEAR_CHIP_BORDER_PX * 2.0;
        let panel_action_chrome = CLEAR_ACTION_PAD_X_PX * 2.0 + CLEAR_ACTION_ICON_PX
            + CLEAR_ACTION_GAP_PX + CLEAR_ACTION_BORDER_PX * 2.0;

        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let count_txt = clip_text(ClipText::BatchSelectedCount, &cat).replace("{}", "99");
            assert!(!count_txt.contains('{') && !count_txt.contains('}'));
            for (dpi_scale, glyph_factor) in DPI_PROFILES {
                let chip_chrome = snap_dip(chip_chrome, dpi_scale);
                let panel_action_chrome = snap_dip(panel_action_chrome, dpi_scale);
                let count_w = text_dip(&count_txt, TYPE_CAPTION, dpi_scale, glyph_factor);
                let sel_all_w = BATCH_ACTION_PAD_X_PX * 2.0
                    + text_dip(clip_text(ClipText::SelectAll, &cat), TYPE_CAPTION, dpi_scale, glyph_factor);
                let clr_sel_w = BATCH_ACTION_PAD_X_PX * 2.0
                    + text_dip(clip_text(ClipText::ClearSelection, &cat), TYPE_CAPTION, dpi_scale, glyph_factor);
                let del_w = BATCH_DELETE_PAD_X_PX * 2.0 + BATCH_DELETE_ICON_PX + BATCH_DELETE_GAP_PX
                    + text_dip(clip_text(ClipText::DeleteSelected, &cat), TYPE_CAPTION, dpi_scale, glyph_factor);
                let batch_acts_w = sel_all_w + clr_sel_w + del_w + BATCH_ACTIONS_GAP_PX * 2.0;
                assert!(count_w <= batch_inner_w && batch_acts_w <= batch_inner_w);
                assert!(wrapped_rows(&[count_w, batch_acts_w], BATCH_BAR_GAP_PX, batch_inner_w) <= 2);
                let exit_w = BATCH_ACTION_PAD_X_PX * 2.0
                    + text_dip(clip_text(ClipText::ExitMultiSelect, &cat), TYPE_CAPTION, dpi_scale, glyph_factor);
                let actions_w = sel_all_w + exit_w + del_w + BATCH_ACTIONS_GAP_PX * 2.0;
                let hint_w = text_dip(clip_text(ClipText::MultiSelectHint, &cat), TYPE_CAPTION, dpi_scale, glyph_factor);
                assert!(actions_w <= batch_inner_w && hint_w <= batch_inner_w,
                    "batch actions or hint overflow in {} at {dpi_scale}x", spec.code);
                for label_w in [hint_w, count_w] {
                    assert!(wrapped_rows(&[label_w, actions_w], BATCH_BAR_GAP_PX, batch_inner_w) <= 2);
                }

                let scope_ws: Vec<f32> = ClearDateScope::ALL.into_iter().map(|s| {
                    chip_chrome + text_dip(clip_text(s.label_key(), &cat), TYPE_CAPTION, dpi_scale, glyph_factor)
                }).collect();
                let fmt_ws: Vec<f32> = ClearFormatScope::ALL.into_iter().map(|f| {
                    chip_chrome + text_dip(clip_text(f.label_key(), &cat), TYPE_CAPTION, dpi_scale, glyph_factor)
                }).collect();
                assert!(scope_ws.iter().chain(fmt_ws.iter()).all(|&w| w <= panel_inner_w * 0.45));
                assert!(wrapped_rows(&scope_ws, CLEAR_CHIP_ROW_GAP_PX, panel_inner_w) <= 2);
                assert!(wrapped_rows(&fmt_ws, CLEAR_CHIP_ROW_GAP_PX, panel_inner_w) <= 2);

                let cancel_w = panel_action_chrome
                    + text_dip(clip_text(ClipText::ClearCancelBtn, &cat), TYPE_BODY, dpi_scale, glyph_factor);
                let confirm_w = panel_action_chrome
                    + text_dip(clip_text(ClipText::ClearConfirmBtn, &cat), TYPE_BODY, dpi_scale, glyph_factor);
                assert!(
                    cancel_w + CLEAR_ACTIONS_GAP_PX + confirm_w <= panel_inner_w,
                    "clear panel actions overflow in {} @{:.0}%", spec.code, dpi_scale * 100.0
                );
            }
        }
    }
}
