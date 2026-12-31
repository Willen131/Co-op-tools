// Purpose: Long-right-click contextual SuperPanel GPUI floating Bento launcher.
// Entry: SuperPanelView, open_superpanel(), AuxiliarySurfaceView impl for SuperPanel.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/superpanel.rs (N-05 WRITE_LOCK).
// Ownership: Owns foreground context snapshot, pin list, filter query, and async IPC dispatches.
// Thread: UI-Thread GPUI render/events; IPC runs on KernelIpcClient worker thread.
// Failure: Reports honest IPC errors; never fakes tool execution or mutates external processes.

#[path = "superpanel_i18n.rs"]
mod i18n_local;
#[path = "superpanel_model.rs"]
pub mod model;

use std::cell::RefCell;
use std::time::Duration;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, point, px, size, AnyElement, App, AppContext as _, Bounds, Context, FocusHandle, Focusable, Hsla,
    InteractiveElement, IntoElement, KeyDownEvent, ParentElement, Render, Rgba, SharedString,
    StatefulInteractiveElement as _, Styled as _, Window, WindowBounds, WindowOptions,
};

use crate::assets::coop_icon;
use crate::kernel_ipc::{KernelCommand, KernelIpcOutcome, KernelStatus};
use crate::primitives::{coop_button, coop_keycap_row, coop_list_icon, ButtonKind};
use crate::theme::{apply_gpui_theme, CoopThemeTokens};
use crate::typography::CoopTypographyExt;
use crate::views::search::icons::{cursor_monitor_work_area, move_own_window_phys};
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};
use crate::win32_host::build_auxiliary_window_options;

use i18n_local::{
    action_subtitle, action_title, clear_filter_label, content_kind_label, context_label, display_app_name,
    empty_search_label, format_status as format_sp_status, pinned_label, preview_file_label, search_placeholder,
    SuperPanelStatus,
};
use model::{
    actions_for_context, content_boost_rank, detect_foreground_context, restore_foreground_window,
    ContextContentKind, ForegroundContextKind, ForegroundSnapshot, PinnedSuperActions, SuperPanelAction,
    SUPERPANEL_CATALOG, SUPERPANEL_MAX_VISIBLE,
};

pub const SUPERPANEL_WINDOW_TITLE: &str = "Co-op Tools · 超级面板";
const SUPERPANEL_W: f32 = 600.0;
// Reserve five full rows above the fixed footer at fractional display scales.
const SUPERPANEL_H: f32 = 550.0;

/// Compute cursor-anchored popup origin & size inside `rcWork`, flipping left/up at edges.
pub fn compute_popup_anchor_rect(
    cursor_x: f32,
    cursor_y: f32,
    work_x: f32,
    work_y: f32,
    work_w: f32,
    work_h: f32,
    win_w: f32,
    win_h: f32,
) -> (f32, f32, f32, f32) {
    let pad = 8.0f32;
    let eff_w = win_w.min((work_w - pad * 2.0).max(320.0));
    let eff_h = win_h.min((work_h - pad * 2.0).max(300.0));
    let min_x = work_x + pad;
    let max_x = (work_x + work_w - pad - eff_w).max(min_x);
    let min_y = work_y + pad;
    let max_y = (work_y + work_h - pad - eff_h).max(min_y);

    let pref_x = cursor_x + 12.0;
    let raw_x = if pref_x + eff_w <= work_x + work_w - pad {
        pref_x
    } else {
        cursor_x - 12.0 - eff_w
    };
    let pref_y = cursor_y + 16.0;
    let raw_y = if pref_y + eff_h <= work_y + work_h - pad {
        pref_y
    } else {
        cursor_y - 16.0 - eff_h
    };
    (raw_x.clamp(min_x, max_x).round(), raw_y.clamp(min_y, max_y).round(), eff_w, eff_h)
}

fn build_superpanel_window_options(show: bool, cx: &App) -> WindowOptions {
    let mut opts = build_auxiliary_window_options(SUPERPANEL_WINDOW_TITLE, SUPERPANEL_W, SUPERPANEL_H, show, cx);
    if let Some(wa) = cursor_monitor_work_area() {
        let (wx, wy, ww, wh) = wa.logical_work();
        let cx_dip = wa.cursor_x_px as f32 / wa.scale.max(0.5);
        let cy_dip = wa.cursor_y_px as f32 / wa.scale.max(0.5);
        let (x, y, w, h) = compute_popup_anchor_rect(cx_dip, cy_dip, wx, wy, ww, wh, SUPERPANEL_W, SUPERPANEL_H);
        opts.window_bounds = Some(WindowBounds::Windowed(Bounds::new(
            point(px(x), px(y)),
            size(px(w), px(h)),
        )));
    }
    opts
}

fn reposition_superpanel_to_cursor(window: &mut Window) {
    if let Some(wa) = cursor_monitor_work_area() {
        let (wx, wy, ww, wh) = wa.logical_work();
        let cx_dip = wa.cursor_x_px as f32 / wa.scale.max(0.5);
        let cy_dip = wa.cursor_y_px as f32 / wa.scale.max(0.5);
        let (x, y, w, h) = compute_popup_anchor_rect(cx_dip, cy_dip, wx, wy, ww, wh, SUPERPANEL_W, SUPERPANEL_H);
        window.resize(size(px(w), px(h)));
        let _ = move_own_window_phys(
            SUPERPANEL_WINDOW_TITLE,
            (x * wa.scale).round() as i32,
            (y * wa.scale).round() as i32,
        );
    }
}

#[derive(Clone, Copy)]
struct AcrylicPalette {
    bar: Hsla,
    border: Hsla,
    divider: Hsla,
    hover: Hsla,
    selected: Hsla,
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

fn acrylic_palette(dark: bool) -> AcrylicPalette {
    if dark {
        AcrylicPalette {
            bar: rgba_u8(28, 28, 30, 0.56),
            border: rgba_u8(255, 255, 255, 0.11),
            divider: rgba_u8(255, 255, 255, 0.08),
            hover: rgba_u8(255, 255, 255, 0.08),
            selected: rgba_u8(255, 255, 255, 0.10),
        }
    } else {
        AcrylicPalette {
            bar: rgba_u8(246, 245, 242, 0.62),
            border: rgba_u8(0, 0, 0, 0.09),
            divider: rgba_u8(0, 0, 0, 0.07),
            hover: rgba_u8(0, 0, 0, 0.04),
            selected: rgba_u8(0, 0, 0, 0.06),
        }
    }
}

fn apply_acrylic_backdrop(title: &str, dark: bool) -> bool {
    crate::win32_host::apply_acrylic_to_own_window(title, dark)
}

struct PendingSuperPanelOpen {
    pending: Option<(SharedShellContext, ForegroundSnapshot)>,
}

thread_local! {
    static OPENING_SUPERPANEL: RefCell<Option<PendingSuperPanelOpen>> = const { RefCell::new(None) };
}

struct SuperPanelOpeningReset;

impl SuperPanelOpeningReset {
    fn begin() -> Option<Self> {
        OPENING_SUPERPANEL.with(|slot| {
            let mut slot = slot.borrow_mut();
            if slot.is_some() {
                return None;
            }
            *slot = Some(PendingSuperPanelOpen { pending: None });
            Some(Self)
        })
    }

    fn queue(ctx: SharedShellContext, snapshot: ForegroundSnapshot) {
        OPENING_SUPERPANEL.with(|slot| {
            if let Some(p) = slot.borrow_mut().as_mut() {
                p.pending = Some((ctx, snapshot));
            }
        });
    }

    fn take_pending(&self) -> Option<(SharedShellContext, ForegroundSnapshot)> {
        OPENING_SUPERPANEL.with(|slot| slot.borrow_mut().as_mut()?.pending.take())
    }
}

impl Drop for SuperPanelOpeningReset {
    fn drop(&mut self) {
        OPENING_SUPERPANEL.with(|slot| slot.borrow_mut().take());
    }
}

use crate::views::clipboard::fields::{Edit, Field};
pub struct SuperPanelView {
    query_edit: Field,
    ctx: SharedShellContext,
    foreground: ForegroundSnapshot,
    active_context: ForegroundContextKind,
    pins: PinnedSuperActions,
    query: String,
    selected_idx: usize,
    focus_handle: FocusHandle,
    status: SuperPanelStatus,
    action_rev: u64,
    feedback_text: Option<String>,
    feedback_rev: u64,
}

fn is_main_visible() -> bool {
    #[cfg(windows)]
    {
        use windows::Win32::UI::WindowsAndMessaging::IsWindowVisible;
        crate::win32_host::own_window(crate::win32_host::MAIN_WINDOW_TITLE)
            .is_some_and(|hwnd| unsafe { IsWindowVisible(hwnd).as_bool() })
    }
    #[cfg(not(windows))]
    {
        true
    }
}

fn try_reuse_superpanel(ctx: &SharedShellContext, snapshot: &ForegroundSnapshot, cx: &mut App) -> bool {
    let Some(handle) = AuxiliarySurfaceKind::SuperPanel.window(cx) else {
        return false;
    };
    let prewarming = ctx.prewarming;
    handle
        .update(cx, |root, window, cx| {
            let Ok(root) = root.downcast::<gpui_kit::base::Root>() else {
                return false;
            };
            let Ok(view) = root.read(cx).view().clone().downcast::<SuperPanelView>() else {
                return false;
            };
            view.update(cx, |this, cx| {
                this.refresh_foreground(snapshot.clone());
                this.query_edit.clear_composition("", window, cx);
                this.apply_context(ctx, cx);
                if !prewarming {
                    this.query_edit.focus(window, cx);
                }
            });
            if !prewarming {
                reposition_superpanel_to_cursor(window);
                crate::views::reveal(window, cx, true);
            }
            true
        })
        .unwrap_or(false)
}

pub fn open_superpanel(ctx: SharedShellContext, cx: &mut App) {
    // Capture foreground app BEFORE activating our own SuperPanel window.
    let snapshot = detect_foreground_context();
    cx.defer(move |cx| open_superpanel_after_dispatch(ctx, snapshot, cx));
}

fn open_superpanel_after_dispatch(ctx: SharedShellContext, snapshot: ForegroundSnapshot, cx: &mut App) {
    if try_reuse_superpanel(&ctx, &snapshot, cx) {
        return;
    }
    let Some(reset) = SuperPanelOpeningReset::begin() else {
        if !ctx.prewarming {
            SuperPanelOpeningReset::queue(ctx, snapshot);
        }
        return;
    };
    crate::focus_dismiss::begin_surface_opening(AuxiliarySurfaceKind::SuperPanel, cx);

    let tokens = ctx.tokens();
    apply_gpui_theme(&tokens, cx);
    let mut opts = build_superpanel_window_options(!ctx.prewarming, cx);

    crate::views::prepare_window(&ctx, &mut opts);
    let task = gpui_kit::open_window(opts, cx, move |window, cx| {
        crate::views::install_close_handler(window, cx);
        cx.new(|cx| SuperPanelView::new(ctx, snapshot, window, cx))
    });
    cx.spawn(async move |cx| {
        let result = task.await;
        let pending = reset.take_pending();
        drop(reset);
        if let Err(err) = result {
            crate::trace(&format!("superpanel open_window failed: {err:?}"));
            eprintln!("superpanel open_window failed: {err:?}");
            let _ = cx.update(|cx| {
                crate::focus_dismiss::end_surface_opening(AuxiliarySurfaceKind::SuperPanel, cx);
                if !is_main_visible() && cx.windows().len() <= 1 {
                    cx.quit();
                }
            });
            return;
        }
        let _ = cx.update(|cx| {
            crate::focus_dismiss::end_surface_opening(AuxiliarySurfaceKind::SuperPanel, cx);
            if let Some((next_ctx, next_snap)) = pending {
                open_superpanel_after_dispatch(next_ctx, next_snap, cx);
            }
        });
    })
    .detach();
}

impl SuperPanelView {
    pub fn new(
        ctx: SharedShellContext,
        foreground: ForegroundSnapshot,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Self {
        let tokens = ctx.tokens();
        let _ = apply_acrylic_backdrop(SUPERPANEL_WINDOW_TITLE, tokens.dark);
        let focus_handle = cx.focus_handle();
        let pins = PinnedSuperActions::load_from(&ctx.data_dir);
        let active_context = foreground.kind;
        let view = Self {
            query_edit: Field::new(
                &ctx.i18n,
                |i18n| search_placeholder(i18n).into(),
                1,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {}
                    Edit::Changed(value) => {
                        this.query = value;
                        this.selected_idx = 0;
                    }
                    Edit::Submit => {
                        if let Some(&act) = this.visible_actions().get(this.selected_idx) {
                            this.execute_action(act, _window, _cx);
                        }
                    }
                },
            ),
            ctx,
            foreground,
            active_context,
            pins,
            query: String::new(),
            selected_idx: 0,
            focus_handle,
            status: SuperPanelStatus::Context,
            action_rev: 0,
            feedback_text: None,
            feedback_rev: 0,
        };
        if !view.ctx.prewarming {
            view.query_edit.focus(window, cx);
        }
        view
    }

    fn set_status(&mut self, status: SuperPanelStatus) {
        self.status = status;
    }

    fn show_feedback(&mut self, msg: String, cx: &mut Context<Self>) {
        self.feedback_rev = self.feedback_rev.wrapping_add(1);
        let rev = self.feedback_rev;
        self.feedback_text = Some(msg);
        cx.notify();
        cx.spawn(async move |this, cx| {
            cx.background_executor().timer(Duration::from_millis(1400)).await;
            let _ = this.update(cx, |this, cx| {
                if this.feedback_rev == rev {
                    this.feedback_text = None;
                    cx.notify();
                }
            });
        })
        .detach();
    }

    pub fn refresh_foreground(&mut self, snapshot: ForegroundSnapshot) {
        self.action_rev = self.action_rev.wrapping_add(1);
        self.active_context = snapshot.kind;
        self.foreground = snapshot;
        self.query.clear();
        self.selected_idx = 0;
        self.status = SuperPanelStatus::Context;
    }

    fn visible_actions(&self) -> Vec<&'static SuperPanelAction> {
        let q = self.query.trim().to_lowercase();
        let content_kind = self.foreground.content.kind;
        if q.is_empty() {
            let mut items = actions_for_context(self.active_context, &self.pins, "");
            if content_kind != ContextContentKind::None {
                items.sort_by_key(|a| {
                    let pin_rank = if self.pins.is_pinned(a.id) { 0usize } else { 1usize };
                    let boost = content_boost_rank(a.id, content_kind);
                    let ctx_rank = if a.contexts.contains(&self.active_context) { 0usize } else { 1usize };
                    (pin_rank, boost, ctx_rank)
                });
            }
            return items;
        }
        let i18n = &self.ctx.i18n;
        let mut items: Vec<&'static SuperPanelAction> = SUPERPANEL_CATALOG
            .iter()
            .filter(|a| {
                a.title_zh.to_lowercase().contains(&q)
                    || a.title_en.to_lowercase().contains(&q)
                    || a.subtitle_zh.to_lowercase().contains(&q)
                    || a.subtitle_en.to_lowercase().contains(&q)
                    || action_title(a, i18n).to_lowercase().contains(&q)
                    || action_subtitle(a, i18n).to_lowercase().contains(&q)
                    || a.tool_key.to_lowercase().contains(&q)
                    || a.id.to_lowercase().contains(&q)
            })
            .collect();
        items.sort_by_key(|a| {
            let pin_rank = if self.pins.is_pinned(a.id) { 0usize } else { 1usize };
            let boost = content_boost_rank(a.id, content_kind);
            let ctx_rank = if a.contexts.contains(&self.active_context) { 0usize } else { 1usize };
            (pin_rank, boost, ctx_rank)
        });
        items.truncate(SUPERPANEL_MAX_VISIBLE);
        items
    }

    fn toggle_pin(&mut self, action_id: &'static str, cx: &mut Context<Self>) {
        let prev = self.pins.clone();
        let now_pinned = self.pins.toggle(action_id);
        match self.pins.save_to(&self.ctx.data_dir) {
            Ok(()) => {
                let st = if now_pinned {
                    SuperPanelStatus::Pinned
                } else {
                    SuperPanelStatus::Unpinned
                };
                self.set_status(st);
                let msg = format_sp_status(st, self.active_context, "", &self.ctx.i18n);
                self.show_feedback(msg, cx);
            }
            Err(_) => {
                self.pins = prev;
                self.set_status(SuperPanelStatus::PinSaveFailed);
                cx.notify();
            }
        }
    }

    fn execute_action(
        &mut self,
        action: &'static SuperPanelAction,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.action_rev = self.action_rev.wrapping_add(1);
        let rev = self.action_rev;
        let cmd = KernelCommand::Summon {
            tool_id: action.tool_id,
            payload: action.payload.to_string(),
        };
        let action_id = action.id;
        let opens_gpui_surface = matches!(action_id, "clipboard" | "todo" | "translate");
        let needs_settle = matches!(
            action_id,
            "clean_paste" | "clean_paste_json" | "snip" | "ocr" | "color_picker" | "pin" | "dialog_jump"
        );
        let return_hwnd = self.foreground.return_hwnd;
        let return_thread = self.foreground.return_thread;
        let ipc = std::sync::Arc::clone(&self.ctx.ipc);
        let shared = self.ctx.clone();

        self.set_status(SuperPanelStatus::Running(action_id));
        self.query_edit.clear_composition(&self.query, window, cx);
        // Hide SuperPanel immediately and return focus to the caller window BEFORE dispatching.
        crate::views::dismiss(window, cx);
        if !opens_gpui_surface {
            let _ = restore_foreground_window(return_hwnd, return_thread);
        }

        cx.spawn(async move |this, cx| {
            if needs_settle {
                cx.background_executor().timer(Duration::from_millis(45)).await;
                let _ = restore_foreground_window(return_hwnd, return_thread);
            }
            let outcome = ipc.submit(cmd).await;
            let _ = this.update(cx, |this, cx| {
                if this.action_rev != rev {
                    return;
                }
                match outcome {
                    KernelIpcOutcome::Ack {
                        status: KernelStatus::Ok,
                        ..
                    } => {
                        this.set_status(SuperPanelStatus::Launched(action_id));
                        match action_id {
                            "clipboard" => AuxiliarySurfaceKind::ClipboardDrawer.show(shared, cx),
                            "todo" => AuxiliarySurfaceKind::TodoWindow.show(shared, cx),
                            "translate" => AuxiliarySurfaceKind::TranslatorWindow.show(shared, cx),
                            _ => {}
                        }
                    }
                    KernelIpcOutcome::Ack { status, .. } => {
                        this.set_status(SuperPanelStatus::from_kernel_status(status));
                    }
                    KernelIpcOutcome::TransportError { .. } => {
                        this.set_status(SuperPanelStatus::ServiceOffline);
                    }
                }
                cx.notify();
            });
        })
        .detach();
    }

    fn handle_key_down(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        if self.query_edit.composing(cx) {
            return;
        }
        let key = ev.keystroke.key.as_str();
        let mods = &ev.keystroke.modifiers;
        let list = self.visible_actions();
        // Alt+1..9 always triggers quick-select regardless of search focus or filter text.
        if mods.alt && !mods.control && key.len() == 1 {
            if let Some(d) = key.chars().next().filter(|c| ('1'..='9').contains(c)) {
                let idx = (d as usize) - ('1' as usize);
                if let Some(&act) = list.get(idx) {
                    cx.stop_propagation();
                    self.execute_action(act, window, cx);
                    return;
                }
            }
        }
        // Empty-query 1..9 quick-select without modifiers.
        if !mods.alt && !mods.control && !mods.shift && self.query.is_empty() && key.len() == 1 {
            if let Some(d) = key.chars().next().filter(|c| ('1'..='9').contains(c)) {
                let idx = (d as usize) - ('1' as usize);
                if let Some(&act) = list.get(idx) {
                    cx.stop_propagation();
                    self.execute_action(act, window, cx);
                    return;
                }
            }
        }
        match key {
            "escape" => {
                cx.stop_propagation();
                if !self.query.is_empty() {
                    self.query.clear();
                    self.query_edit.clear_composition("", window, cx);
                    self.selected_idx = 0;
                    cx.notify();
                } else {
                    self.query_edit.clear_composition(&self.query, window, cx);
                    crate::views::dismiss(window, cx);
                }
            }
            "up" => {
                if !list.is_empty() {
                    cx.stop_propagation();
                    self.selected_idx = self.selected_idx.saturating_sub(1);
                    cx.notify();
                }
            }
            "down" => {
                if !list.is_empty() {
                    cx.stop_propagation();
                    self.selected_idx = (self.selected_idx + 1).min(list.len() - 1);
                    cx.notify();
                }
            }
            "left" if self.focus_handle.is_focused(window) => {
                if !list.is_empty() {
                    cx.stop_propagation();
                    self.selected_idx = self.selected_idx.saturating_sub(1);
                    cx.notify();
                }
            }
            "right" if self.focus_handle.is_focused(window) => {
                if !list.is_empty() {
                    cx.stop_propagation();
                    self.selected_idx = (self.selected_idx + 1).min(list.len() - 1);
                    cx.notify();
                }
            }
            "enter" if self.focus_handle.is_focused(window) => {
                if let Some(&action) = list.get(self.selected_idx) {
                    cx.stop_propagation();
                    self.execute_action(action, window, cx);
                }
            }
            _ => {}
        }
    }
}

impl AuxiliarySurfaceView for SuperPanelView {
    fn surface_kind() -> AuxiliarySurfaceKind {
        AuxiliarySurfaceKind::SuperPanel
    }

    fn apply_context(&mut self, ctx: &SharedShellContext, cx: &mut Context<Self>) {
        self.ctx = ctx.clone();
        self.pins = PinnedSuperActions::load_from(&ctx.data_dir);
        let tokens = self.ctx.tokens();
        apply_gpui_theme(&tokens, cx);
        let _ = apply_acrylic_backdrop(SUPERPANEL_WINDOW_TITLE, tokens.dark);
        cx.notify();
    }
}

impl Focusable for SuperPanelView {
    fn focus_handle(&self, _cx: &App) -> FocusHandle {
        self.focus_handle.clone()
    }
}

impl SuperPanelView {
    fn render_action_card(
        &self,
        idx: usize,
        action: &'static SuperPanelAction,
        selected: bool,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let pinned = self.pins.is_pinned(action.id);
        let acrylic = acrylic_palette(tokens.dark);
        let hover_bg = acrylic.hover;
        let card_bg = if selected {
            acrylic.selected
        } else {
            gpui_kit::hsla(0.0, 0.0, 0.0, 0.0)
        };
        let slot_badge = (idx + 1).to_string();
        let pin_text = if pinned {
            pinned_label(i18n).to_string()
        } else {
            i18n.tr("clipboard.actionPin", "Pin")
        };

        div()
            .id(SharedString::from(format!("sp-card-{}", action.id)))
            .relative()
            .cursor_pointer()
            .flex()
            .flex_row()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .justify_between()
            .flex_1()
            .min_w_0()
            .px(px(12.0))
            .min_h(px(36.))
            .py(px(6.))
            .gap(px(8.0))
            .rounded(px(tokens.radius_card))
            .bg(card_bg)
            .hover(move |s| s.bg(hover_bg))
            .when(selected, |d| {
                d.child(
                    div()
                        .absolute()
                        .when(!rtl, |b| b.left(px(0.0)))
                        .when(rtl, |b| b.right(px(0.0)))
                        .top_1_2()
                        .mt(px(-6.0))
                        .w(px(2.5))
                        .h(px(12.0))
                        .rounded(px(1.25))
                        .bg(tokens.accent),
                )
            })
            .on_click(cx.listener(move |this, _, window, cx| {
                this.selected_idx = idx;
                this.execute_action(action, window, cx);
            }))
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .flex_1()
                    .min_w_0()
                    .gap(px(10.0))
                    .child(coop_list_icon(&action.icon_slug(), action.tone, tokens))
                    .child(
                        div()
                            .flex()
                            .flex_col()
                            .flex_1()
                            .min_w_0()
                            .when(rtl, |d| d.items_end().text_right())
                            .gap(px(2.0))
                            .child(
                                div()
                                    .max_w_full()
                                    .truncate()
                                    .text_ui_regular()
                                    .text_color(tokens.text)
                                    .child(action_title(action, i18n)),
                            )
                            .child(
                                div()
                                    .max_w_full()
                                    .truncate()
                                    .text_caption_regular()
                                    .text_color(tokens.text_2)
                                    .child(action_subtitle(action, i18n)),
                            ),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_col()
                    .when(!rtl, |d| d.items_end())
                    .when(rtl, |d| d.items_start())
                    .flex_shrink_0()
                    .gap(px(4.0))
                    .when(idx < 9, |d| d.child(crate::primitives::coop_keycap(slot_badge, tokens, false)))
                    .child(
                        div()
                            .id(SharedString::from(format!("sp-pin-{}", action.id)))
                            .cursor_pointer()
                            .flex()
                            .items_center()
                            .justify_center()
                            .whitespace_nowrap()
                            .h(px(36.))
                            .min_w(px(36.))
                            .px(px(7.0))
                            .rounded(px(tokens.radius_control))
                            .bg(if pinned {
                                tokens.tile
                            } else {
                                gpui_kit::hsla(0.0, 0.0, 0.0, 0.0)
                            })
                            .text_caption_regular()
                            .text_color(if pinned { tokens.text } else { tokens.text_2 })
                            .hover(move |s| s.bg(hover_bg))
                            .on_click(cx.listener(move |this, _, _, cx| {
                                cx.stop_propagation();
                                this.toggle_pin(action.id, cx);
                            }))
                            .child(pin_text),
                    ),
            )
    }
    fn render_context_strip(&self, tokens: &CoopThemeTokens, acrylic: AcrylicPalette, rtl: bool, cx: &mut Context<Self>) -> Option<AnyElement> {
        let hint = &self.foreground.content;
        if hint.kind == ContextContentKind::None || hint.summary.is_empty() {
            return None;
        }
        let icon_name = match hint.kind {
            ContextContentKind::Url => "tool-bookmarks",
            ContextContentKind::FilePath => "tool-file-dialog",
            ContextContentKind::Json => "tool-phrase",
            ContextContentKind::Code => "tool-content-search",
            ContextContentKind::Image => "tool-photo-viewer",
            ContextContentKind::Text | ContextContentKind::None => "tool-clipboard",
        };
        let badge = content_kind_label(hint.kind, &self.ctx.i18n);
        let file_preview_path = (hint.kind == ContextContentKind::FilePath && !hint.raw.is_empty())
            .then(|| std::path::PathBuf::from(&hint.raw))
            .filter(|p| p.exists());
        let preview_txt = preview_file_label(&self.ctx.i18n);
        Some(
            div()
                .flex()
                .flex_row()
                .when(rtl, |d| d.flex_row_reverse())
                .items_center()
                .justify_between()
                .flex_shrink_0()
                .w_full()
                .px(px(10.0))
                .py(px(5.0))
                .gap(px(8.0))
                .rounded(px(tokens.radius_control))
                .bg(acrylic.bar)
                .border_1()
                .border_color(acrylic.divider)
                .child(
                    div()
                        .flex()
                        .flex_row()
                        .when(rtl, |d| d.flex_row_reverse())
                        .items_center()
                        .flex_1()
                        .min_w_0()
                        .gap(px(6.0))
                        .child(coop_icon(icon_name, 13.0).text_color(tokens.accent))
                        .child(
                            div()
                                .flex_shrink_0()
                                .px(px(6.0))
                                .py(px(1.0))
                                .rounded(px(4.0))
                                .bg(tokens.tile)
                                .text_caption_regular()
                                .text_color(tokens.text)
                                .child(badge),
                        )
                        .child(
                            div()
                                .flex_1()
                                .min_w_0()
                                .truncate()
                                .when(rtl, |d| d.text_right())
                                .text_caption_regular()
                                .text_color(tokens.text_2)
                                .child(hint.summary.clone()),
                        ),
                )
                .when_some(file_preview_path, |d, p| {
                    d.child(
                        coop_button("sp-ctx-preview", preview_txt, Some("tool-quick-look"), ButtonKind::Ghost, tokens)
                            .on_click(cx.listener(move |this, _, window, cx| {
                                let shared = this.ctx.clone();
                                crate::views::dismiss(window, cx);
                                crate::views::quicklook::open_quicklook_for_path(shared, p.clone(), cx);
                            })),
                    )
                })
                .into_any_element(),
        )
    }
}

impl Render for SuperPanelView {
    fn render(&mut self, _window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        self.query_edit.sync(&self.query, &self.ctx.i18n, _window, cx);
        let tokens = self.ctx.tokens();
        let acrylic = acrylic_palette(tokens.dark);
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let actions = self.visible_actions();

        let app_display = display_app_name(&self.foreground.process_name);
        let status_ok = self.status.is_ok();
        let feedback = self.feedback_text.clone();
        let status_label = format_sp_status(self.status, self.active_context, &self.foreground.process_name, i18n);
        let grid_body: AnyElement = if actions.is_empty() {
            div()
                .flex()
                .flex_col()
                .items_center()
                .justify_center()
                .flex_1()
                .w_full()
                .rounded(px(tokens.radius_card))
                .bg(acrylic.bar)
                .gap(px(10.0))
                .child(coop_icon("nav-search", 24.0).text_color(tokens.text_3))
                .child(
                    div()
                        .text_ui_regular()
                        .text_color(tokens.text_2)
                        .child(empty_search_label(i18n)),
                )
                .child(
                    coop_button(
                        "sp-empty-clear",
                        clear_filter_label(i18n),
                        Some("act-close"),
                        ButtonKind::Secondary,
                        &tokens,
                    )
                    .on_click(cx.listener(|this, _, _, cx| {
                        this.query.clear();
                        this.selected_idx = 0;
                        cx.notify();
                    })),
                )
                .into_any_element()
        } else {
            let shown: Vec<(usize, &'static SuperPanelAction)> = actions.into_iter().take(12).enumerate().collect();
            let mut rows = Vec::new();
            for pair in shown.chunks(2) {
                let mut row = div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .w_full()
                    .gap(px(8.0));
                for &(i, act) in pair {
                    row = row.child(self.render_action_card(i, act, i == self.selected_idx, &tokens, cx));
                }
                if pair.len() == 1 {
                    row = row.child(div().flex_1().min_w_0());
                }
                rows.push(row);
            }
            div()
                .id("sp-grid-scroll")
                .flex()
                .flex_col()
                .flex_1()
                .min_h_0()
                .overflow_y_scroll()
                .gap(px(6.0))
                .children(rows)
                .into_any_element()
        };

        let context_strip = self.render_context_strip(&tokens, acrylic, rtl, cx);
        div()
            .id("coop-superpanel-view")
            .track_focus(&self.focus_handle)
            .capture_key_down(cx.listener(Self::handle_key_down))
            .flex()
            .flex_col()
            .size_full()
            .rounded(px(tokens.radius_window))
            .border_1()
            .border_color(acrylic.border)
            .bg(tokens.acrylic)
            .text_color(tokens.text)
            .child(
                div()
                    .flex()
                    .flex_row()
                    .items_center()
                    .justify_between()
                    .w_full()
                    .h(px(44.0))
                    .pl(px(14.))
                    .flex_shrink_0()
                    .bg(acrylic.bar)
                    .border_b_1()
                    .border_color(acrylic.divider)
                    .child(
                        div()
                            .flex_1()
                            .h_full()
                            .window_control_area(gpui_kit::WindowControlArea::Drag)
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .gap(px(8.0))
                            .child(coop_icon("mouse-pointer", 16.0).text_color(tokens.text_2))
                            .child(
                                div()
                                    .text_section_title()
                                    .text_color(tokens.text)
                                    .child(i18n.tr("tray.openSuperPanel", "Super Panel")),
                            )
                            .when(!app_display.is_empty(), |d| {
                                d.child(
                                    div()
                                        .text_caption_regular()
                                        .text_color(tokens.text_2)
                                        .child(app_display),
                                )
                            }),
                    )
                    .child(
                        crate::views::clipboard::fields::close_button("sp-close", &tokens).on_click(cx.listener(
                            |this, _, window, cx| {
                                this.query_edit.clear_composition(&this.query, window, cx);
                                crate::views::dismiss(window, cx);
                            },
                        )),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_col()
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .p(px(12.0))
                    .gap(px(10.0))
                    .child(
                        div()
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
                            .border_color(acrylic.divider)
                            .child(
                                div()
                                    .flex()
                                    .flex_row()
                                    .when(rtl, |d| d.flex_row_reverse())
                                    .items_center()
                                    .gap(px(8.0))
                                    .flex_1()
                                    .min_w_0()
                                    .child(coop_icon("nav-search", 15.0).text_color(tokens.text_3))
                                    .child(div().flex_1().min_w_0().child(self.query_edit.element(&tokens))),
                            )
                            .child(coop_keycap_row(&["Alt+1–9", "Esc"], &tokens, false)),
                    )
                    .when_some(context_strip, |el, strip| el.child(strip))
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .flex_wrap()
                            .gap(px(4.0))
                            .children(ForegroundContextKind::ALL.into_iter().map(|kind| {
                                let active = self.active_context == kind;
                                div()
                                    .id(SharedString::from(format!("sp-ctx-{}", kind.label(false))))
                                    .cursor_pointer()
                                    .relative()
                                    .flex()
                                    .items_center()
                                    .whitespace_nowrap()
                                    .h(px(26.0))
                                    .px(px(9.0))
                                    .rounded(px(tokens.radius_control))
                                    .when(active, |d| d.bg(acrylic.selected))
                                    .hover(move |s| s.bg(acrylic.hover))
                                    .text_caption_regular()
                                    .text_color(if active { tokens.text } else { tokens.text_2 })
                                    .child(context_label(kind, i18n))
                                    .when(active, |d| {
                                        d.child(
                                            div()
                                                .absolute()
                                                .bottom(px(0.5))
                                                .left_1_2()
                                                .ml(px(-6.0))
                                                .w(px(12.0))
                                                .h(px(2.5))
                                                .rounded(px(1.25))
                                                .bg(tokens.text),
                                        )
                                    })
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        this.active_context = kind;
                                        this.selected_idx = 0;
                                        this.status = SuperPanelStatus::Context;
                                        cx.notify();
                                    }))
                            })),
                    )
                    .child(grid_body),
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
                    .px(px(14.0))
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
                    .child(coop_keycap_row(&["Enter", "Esc"], &tokens, false)),
            )
    }
}

#[cfg(test)]
mod tests {
    use super::compute_popup_anchor_rect;

    #[test]
    fn popup_anchor_flips_at_edges_and_clamps_in_high_dpi_work_area() {
        let (x, y, w, h) = compute_popup_anchor_rect(1850.0, 990.0, 0.0, 0.0, 1920.0, 1040.0, 600.0, 550.0);
        assert!(x + w <= 1920.0 && x >= 0.0);
        assert!(y + h <= 1040.0 && y >= 0.0);
        assert!(x < 1850.0 && y < 990.0);

        let (hx, hy, hw, hh) = compute_popup_anchor_rect(480.0, 420.0, 0.0, 0.0, 960.0, 500.0, 600.0, 550.0);
        assert!(hw <= 944.0 && hh <= 484.0);
        assert!(hx >= 8.0 && hy >= 8.0 && hy + hh <= 492.0);
    }
}
