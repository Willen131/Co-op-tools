// Purpose: Bento Tray quick menu with Awake, Night Dimmer, Audio/Mic, Color Picker, and tool dock.
// Entry: TrayBentoView, open_tray(), TrayActionState, build_dev_inspector_command().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/tray.rs (N-04 WRITE_LOCK).
// Ownership: Owns tray toggle state and async KernelIpcClient dispatches; zero fake success.
// Thread: UI-Thread GPUI render/events; IPC runs on KernelIpcClient dedicated worker thread.
// Failure: Non-Ok ACK or offline pipe preserves previous toggle state and reports truthful status.

#[path = "tray_i18n.rs"]
mod i18n;

use std::time::{Duration, Instant};

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, hsla, px, App, AppContext as _, Context, FocusHandle, Focusable, InteractiveElement,
    IntoElement, KeyDownEvent, ParentElement, Render, SharedString,
    StatefulInteractiveElement as _, Styled as _, Window,
};

use crate::kernel_ipc::{KernelCommand, KernelIpcOutcome, KernelStatus};
use crate::primitives::{coop_button, coop_list_icon, coop_switch, ButtonKind};
use crate::theme::{apply_gpui_theme, ColorSchemeMode, CoopThemeTokens, IconTileTone, ThemeVariant};
use crate::typography::{tabular_num_features, CoopTypographyExt};
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};
use crate::win32_host::{
    apply_mica_to_own_window, build_cursor_anchored_window_options, private_working_set_mib,
    snap_own_window_to_tray_anchor,
};

use i18n::{TrayActionKind, TrayStatus};

pub const TRAY_WINDOW_TITLE: &str = "Co-op Tools · 托盘快捷菜单";
const TRAY_WINDOW_W: f32 = 440.0;
const TRAY_WINDOW_H: f32 = 600.0;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TrayToggleKind {
    Awake,
    NightDimmer,
    MicMute,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ToggleTruth {
    Unknown,
    On,
    Off,
}

impl ToggleTruth {
    pub fn as_option(self) -> Option<bool> {
        match self {
            Self::Unknown => None,
            Self::On => Some(true),
            Self::Off => Some(false),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TrayBentoState {
    pub awake_active: bool,
    pub awake_minutes: u32,
    pub dimmer_active: bool,
    pub dimmer_percent: u32,
    pub mic_muted: bool,
    pub awake_truth: ToggleTruth,
    pub dimmer_truth: ToggleTruth,
    pub mic_truth: ToggleTruth,
    pub pending_toggles: [bool; 3],
    pub pending_actions: [bool; 9],
    pub status_gen: [u64; 3],
    pub color_format: String,
    pub hotkeys_paused: bool,
}

impl TrayBentoState {
    fn normalize_color_format(raw: &str) -> String {
        match raw.to_ascii_lowercase().as_str() {
            "rgb" => "rgb",
            "oklch" => "oklch",
            "hsl" => "hsl",
            _ => "hex",
        }
        .to_string()
    }

    pub fn from_context(ctx: &SharedShellContext) -> Self {
        Self {
            awake_active: false,
            awake_minutes: ctx.settings.awake_minutes.clamp(1, 1440),
            dimmer_active: false,
            dimmer_percent: ctx.settings.dimmer_percent.clamp(5, 95),
            mic_muted: false,
            awake_truth: ToggleTruth::Unknown,
            dimmer_truth: ToggleTruth::Unknown,
            mic_truth: ToggleTruth::Unknown,
            pending_toggles: [false; 3],
            pending_actions: [false; 9],
            status_gen: [0; 3],
            color_format: Self::normalize_color_format(&ctx.settings.color_picker_format),
            hotkeys_paused: false,
        }
    }

    pub fn sync_from_settings(&mut self, settings: &crate::settings_store::SettingsSnapshot) {
        self.awake_minutes = settings.awake_minutes.clamp(1, 1440);
        self.dimmer_percent = settings.dimmer_percent.clamp(5, 95);
        self.color_format = Self::normalize_color_format(&settings.color_picker_format);
    }

    pub fn action_index(action: TrayActionKind) -> usize {
        match action {
            TrayActionKind::Awake => 0,
            TrayActionKind::NightDimmer => 1,
            TrayActionKind::MicMute => 2,
            TrayActionKind::AudioSwitch => 3,
            TrayActionKind::CleanPaste => 4,
            TrayActionKind::ColorPicker => 5,
            TrayActionKind::ThemeSync => 6,
            TrayActionKind::TrimMemory => 7,
            TrayActionKind::QuickTool => 8,
        }
    }

    pub fn is_action_pending(&self, action: TrayActionKind) -> bool {
        self.pending_actions[Self::action_index(action)]
    }

    pub fn begin_action(&mut self, action: TrayActionKind) -> bool {
        let idx = Self::action_index(action);
        if self.pending_actions[idx] {
            return false;
        }
        self.pending_actions[idx] = true;
        true
    }

    pub fn finish_action(&mut self, action: TrayActionKind) {
        self.pending_actions[Self::action_index(action)] = false;
    }

    pub fn toggle_index(kind: TrayToggleKind) -> usize {
        match kind {
            TrayToggleKind::Awake => 0,
            TrayToggleKind::NightDimmer => 1,
            TrayToggleKind::MicMute => 2,
        }
    }

    pub fn toggle_truth(&self, kind: TrayToggleKind) -> ToggleTruth {
        match kind {
            TrayToggleKind::Awake => self.awake_truth,
            TrayToggleKind::NightDimmer => self.dimmer_truth,
            TrayToggleKind::MicMute => self.mic_truth,
        }
    }

    pub fn is_toggle_pending(&self, kind: TrayToggleKind) -> bool {
        self.pending_toggles[Self::toggle_index(kind)]
    }

    pub fn begin_toggle(&mut self, kind: TrayToggleKind) -> bool {
        let idx = Self::toggle_index(kind);
        if self.pending_toggles[idx] {
            return false;
        }
        self.pending_toggles[idx] = true;
        // Advance generation so in-flight status queries started before this toggle are discarded.
        self.status_gen[idx] = self.status_gen[idx].wrapping_add(1);
        true
    }

    pub fn finish_toggle(&mut self, kind: TrayToggleKind) {
        self.pending_toggles[Self::toggle_index(kind)] = false;
    }

    pub fn begin_status_query(&mut self, kind: TrayToggleKind) -> u64 {
        let idx = Self::toggle_index(kind);
        self.status_gen[idx] = self.status_gen[idx].wrapping_add(1);
        self.status_gen[idx]
    }

    pub fn build_status_query_command(kind: TrayToggleKind) -> KernelCommand {
        match kind {
            TrayToggleKind::Awake => KernelCommand::Summon {
                tool_id: 31,
                payload: "status awake".to_string(),
            },
            TrayToggleKind::NightDimmer => KernelCommand::Summon {
                tool_id: 31,
                payload: "status dim".to_string(),
            },
            TrayToggleKind::MicMute => KernelCommand::Summon {
                tool_id: 32,
                payload: "status mic".to_string(),
            },
        }
    }

    /// Only status queries interpret Unsupported (5) as Off per ux-inspector.md.
    pub fn parse_status_outcome(outcome: &KernelIpcOutcome) -> ToggleTruth {
        match outcome {
            KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => ToggleTruth::On,
            KernelIpcOutcome::Ack { status: KernelStatus::Unsupported, .. } => ToggleTruth::Off,
            _ => ToggleTruth::Unknown,
        }
    }

    pub fn apply_status_outcome(
        &mut self,
        kind: TrayToggleKind,
        gen: u64,
        outcome: &KernelIpcOutcome,
    ) -> bool {
        let idx = Self::toggle_index(kind);
        if gen != self.status_gen[idx] {
            return false;
        }
        let truth = Self::parse_status_outcome(outcome);
        let active = truth == ToggleTruth::On;
        match kind {
            TrayToggleKind::Awake => {
                self.awake_truth = truth;
                self.awake_active = active;
            }
            TrayToggleKind::NightDimmer => {
                self.dimmer_truth = truth;
                self.dimmer_active = active;
            }
            TrayToggleKind::MicMute => {
                self.mic_truth = truth;
                self.mic_muted = active;
            }
        }
        true
    }

    pub fn build_awake_command(&self, enable: bool) -> KernelCommand {
        let mins = self.awake_minutes.clamp(1, 1440);
        KernelCommand::Summon {
            tool_id: 31,
            payload: if enable { format!("awake {mins}") } else { "sleep".to_string() },
        }
    }

    pub fn build_dimmer_command(&self, enable: bool) -> KernelCommand {
        let pct = self.dimmer_percent.clamp(0, 95);
        KernelCommand::Summon {
            tool_id: 31,
            payload: if enable { format!("dim {pct}") } else { "dim 0".to_string() },
        }
    }

    pub fn build_color_picker_command(&self) -> KernelCommand {
        KernelCommand::Summon {
            tool_id: 29,
            payload: self.color_format.clone(),
        }
    }

    pub fn build_audio_command(sub: &str) -> KernelCommand {
        KernelCommand::Summon {
            tool_id: 32,
            payload: sub.to_string(),
        }
    }

    pub fn build_theme_sync_payload(variant: ThemeVariant, mode: ColorSchemeMode) -> String {
        format!("theme {} {}", variant.id(), mode.id())
    }

    /// Commit toggle state ONLY when Kernel IPC returns genuine ACK Ok (no fake success).
    pub fn apply_toggle_outcome(
        &mut self,
        kind: TrayToggleKind,
        desired: bool,
        outcome: &KernelIpcOutcome,
    ) -> bool {
        if !matches!(outcome, KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. }) {
            return false;
        }
        match kind {
            TrayToggleKind::Awake => {
                self.awake_active = desired;
                self.awake_truth = if desired { ToggleTruth::On } else { ToggleTruth::Off };
            }
            TrayToggleKind::NightDimmer => {
                self.dimmer_active = desired;
                self.dimmer_truth = if desired { ToggleTruth::On } else { ToggleTruth::Off };
            }
            TrayToggleKind::MicMute => {
                self.mic_muted = desired;
                self.mic_truth = if desired { ToggleTruth::On } else { ToggleTruth::Off };
            }
        }
        true
    }
}

pub struct TrayBentoView {
    ctx: SharedShellContext,
    state: TrayBentoState,
    window_title: String,
    private_mib: Option<f64>,
    memory_sampled_at: Option<Instant>,
    status: TrayStatus,
    focus_handle: FocusHandle,
    _activation_sub: Option<gpui_kit::Subscription>,
}

struct PendingTrayOpen {
    pending_show: Option<SharedShellContext>,
}

thread_local! {
    static OPENING_TRAY: std::cell::RefCell<Option<PendingTrayOpen>> = const { std::cell::RefCell::new(None) };
}

struct OpeningTrayGuard;

impl OpeningTrayGuard {
    fn begin() -> Option<Self> {
        OPENING_TRAY.with(|slot| {
            let mut slot = slot.borrow_mut();
            if slot.is_some() {
                return None;
            }
            *slot = Some(PendingTrayOpen { pending_show: None });
            Some(Self)
        })
    }

    fn queue_pending_show(ctx: SharedShellContext) {
        OPENING_TRAY.with(|slot| {
            if let Some(pending) = slot.borrow_mut().as_mut() {
                pending.pending_show = Some(ctx);
            }
        });
    }

    fn take_pending_show(&self) -> Option<SharedShellContext> {
        OPENING_TRAY.with(|slot| slot.borrow_mut().as_mut()?.pending_show.take())
    }
}

impl Drop for OpeningTrayGuard {
    fn drop(&mut self) {
        OPENING_TRAY.with(|slot| slot.borrow_mut().take());
    }
}

pub fn open_tray(ctx: SharedShellContext, cx: &mut App) {
    cx.defer(move |cx| open_tray_after_dispatch(ctx, cx));
}

fn open_tray_after_dispatch(ctx: SharedShellContext, cx: &mut App) {
    if crate::views::activate::<TrayBentoView>(&ctx, cx) {
        return;
    }
    let Some(guard) = OpeningTrayGuard::begin() else {
        if !ctx.prewarming {
            OpeningTrayGuard::queue_pending_show(ctx);
        }
        return;
    };
    crate::focus_dismiss::begin_surface_opening(AuxiliarySurfaceKind::TrayBento, cx);
    let tokens = ctx.tokens();
    apply_gpui_theme(&tokens, cx);
    let title = i18n::window_title(&ctx.i18n);
    let mut opts = build_cursor_anchored_window_options(&title, TRAY_WINDOW_W, TRAY_WINDOW_H, !ctx.prewarming, cx);
    crate::views::prepare_window(&ctx, &mut opts);
    let task = gpui_kit::open_window(opts, cx, move |window, cx| {
        crate::views::install_close_handler(window, cx);
        cx.new(|cx| TrayBentoView::new(ctx, window, cx))
    });
    cx.spawn(async move |cx| {
        let _ = task.await;
        let pending = guard.take_pending_show();
        drop(guard);
        let _ = cx.update(|cx| {
            crate::focus_dismiss::end_surface_opening(AuxiliarySurfaceKind::TrayBento, cx);
            if let Some(next_ctx) = pending {
                open_tray_after_dispatch(next_ctx, cx);
            }
        });
    })
    .detach();
}

impl TrayBentoView {
    pub fn new(ctx: SharedShellContext, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let tokens = ctx.tokens();
        let window_title = i18n::window_title(&ctx.i18n);
        let _ = apply_mica_to_own_window(&window_title, tokens.dark);
        let focus_handle = cx.focus_handle();
        let state = TrayBentoState::from_context(&ctx);
        let prewarming = ctx.prewarming;
        if !prewarming {
            focus_handle.focus(window, cx);
        }
        let activation_sub = cx.observe_window_activation(window, |this, window, cx| {
            if window.is_window_active() && !this.ctx.prewarming {
                this.refresh_all_statuses(cx);
            }
        });
        let mut view = Self {
            ctx,
            state,
            window_title,
            private_mib: private_working_set_mib(),
            memory_sampled_at: Some(Instant::now()),
            status: TrayStatus::Ready,
            focus_handle,
            _activation_sub: Some(activation_sub),
        };
        if !prewarming {
            view.refresh_all_statuses(cx);
        }
        view
    }

    fn refresh_all_statuses(&mut self, cx: &mut Context<Self>) {
        self.refresh_status(TrayToggleKind::Awake, cx);
        self.refresh_status(TrayToggleKind::NightDimmer, cx);
        self.refresh_status(TrayToggleKind::MicMute, cx);
    }

    fn refresh_status(&mut self, kind: TrayToggleKind, cx: &mut Context<Self>) {
        let gen = self.state.begin_status_query(kind);
        let cmd = TrayBentoState::build_status_query_command(kind);
        let req = self.ctx.ipc.submit(cmd);
        cx.spawn(async move |this, cx| {
            let outcome = req.await;
            let _ = this.update(cx, |this, cx| {
                if this.state.apply_status_outcome(kind, gen, &outcome) {
                    cx.notify();
                }
            });
        })
        .detach();
    }

    fn dispatch_toggle(
        &mut self,
        action: TrayActionKind,
        kind: TrayToggleKind,
        cmd: KernelCommand,
        cx: &mut Context<Self>,
    ) {
        if !self.state.begin_toggle(kind) {
            return;
        }
        let req = self.ctx.ipc.submit(cmd);
        self.set_status(TrayStatus::Pending(action));
        cx.notify();
        cx.spawn(async move |this, cx| {
            let outcome = req.await;
            let _ = this.update(cx, |this, cx| {
                this.state.finish_toggle(kind);
                let next_status = match outcome {
                    KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => {
                        TrayStatus::Accepted(action)
                    }
                    KernelIpcOutcome::Ack {
                        status: KernelStatus::Unsupported | KernelStatus::NotRegistered,
                        ..
                    } => TrayStatus::Unavailable(action),
                    KernelIpcOutcome::Ack { .. } => TrayStatus::Failed(action),
                    KernelIpcOutcome::TransportError { .. } => TrayStatus::Offline(action),
                };
                this.set_status(next_status);
                // Re-query real host status instead of inverting cached state (ux-inspector.md).
                this.refresh_status(kind, cx);
                cx.notify();
            });
        })
        .detach();
    }

    fn sample_memory(&mut self) {
        self.private_mib = private_working_set_mib();
        self.memory_sampled_at = Some(Instant::now());
    }

    fn set_status(&mut self, status: TrayStatus) {
        self.status = status;
        self.sample_memory();
    }

    fn dispatch_command(
        &mut self,
        action: TrayActionKind,
        cmd: KernelCommand,
        pending_toggle: Option<(TrayToggleKind, bool)>,
        cx: &mut Context<Self>,
    ) {
        if !self.state.begin_action(action) {
            return;
        }
        let req = self.ctx.ipc.submit(cmd);
        self.set_status(TrayStatus::Pending(action));
        cx.notify();
        cx.spawn(async move |this, cx| {
            let outcome = req.await;
            let _ = this.update(cx, |this, cx| {
                this.state.finish_action(action);
                if let Some((kind, desired)) = pending_toggle {
                    let _ = this.state.apply_toggle_outcome(kind, desired, &outcome);
                }
                let next_status = match outcome {
                    KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => {
                        TrayStatus::Accepted(action)
                    }
                    KernelIpcOutcome::Ack {
                        status: KernelStatus::Unsupported | KernelStatus::NotRegistered,
                        ..
                    } => TrayStatus::Unavailable(action),
                    KernelIpcOutcome::Ack { .. } => TrayStatus::Failed(action),
                    KernelIpcOutcome::TransportError { .. } => TrayStatus::Offline(action),
                };
                this.set_status(next_status);
                cx.notify();
            });
        })
        .detach();
    }

    fn sync_overlay_theme(&mut self, variant: ThemeVariant, mode: ColorSchemeMode, cx: &mut Context<Self>) {
        self.ctx.variant = variant;
        self.ctx.color_mode = mode;
        self.ctx.system_dark = crate::win32_host::detect_system_dark_mode();
        self.ctx.settings.palette = variant;
        self.ctx.settings.appearance = mode;
        let tokens = self.ctx.tokens();
        apply_gpui_theme(&tokens, cx);
        let _ = apply_mica_to_own_window(&self.window_title, tokens.dark);
        let data_dir = self.ctx.data_dir.clone();
        let language = self.ctx.settings.language.clone();
        cx.defer(move |cx| sync_shell_theme(data_dir, variant, mode, language, cx));
        let payload = TrayBentoState::build_theme_sync_payload(variant, mode);
        self.dispatch_command(
            TrayActionKind::ThemeSync,
            KernelCommand::Summon { tool_id: 29, payload },
            None,
            cx,
        );
    }

    fn handle_key_down(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        if ev.keystroke.key.as_str() == "escape" {
            crate::views::dismiss(window, cx);
        }
    }
}

fn with_shell<T>(cx: &mut App, mut action: impl FnMut(
    &mut crate::shell_view::CoopShellView, &mut Window, &mut Context<crate::shell_view::CoopShellView>,
) -> T) -> Option<T> {
    cx.windows().into_iter().find_map(|handle| {
        handle.update(cx, |root, window, cx| {
            let root = root.downcast::<gpui_kit::base::Root>().ok()?;
            let view = root.read(cx).view().clone();
            let shell = view.downcast::<crate::shell_view::CoopShellView>().ok()?;
            Some(shell.update(cx, |this, cx| action(this, window, cx)))
        }).ok().flatten()
    })
}

fn sync_shell_theme(data_dir: std::path::PathBuf, variant: ThemeVariant, mode: ColorSchemeMode, language: String, cx: &mut App) {
    if let Some(ctx) = with_shell(cx, |this, _, cx| { this.set_appearance(variant, mode, cx); this.shared_context() }) {
        crate::views::settings::propagate_appearance_to_open_surfaces(ctx, cx);
    } else {
        cx.background_executor().spawn(async move {
            let _ = crate::settings_store::SettingsStore::from_data_dir(data_dir, true).save_appearance_only(variant, mode, &language);
        }).detach();
    }
}

fn sync_shell_color_format(
    data_dir: std::path::PathBuf,
    fmt: String,
    ipc: std::sync::Arc<crate::kernel_ipc::KernelIpcClient>,
    cx: &mut App,
) {
    if with_shell(cx, |this, _, cx| this.set_color_picker_format(&fmt, cx)).is_some() {
        return;
    }
    cx.background_executor()
        .spawn(async move {
            let store = crate::settings_store::SettingsStore::from_data_dir(data_dir, true);
            let mut snap = store.load();
            if store.save_edit(&mut snap, |s| s.color_picker_format = fmt).is_ok() {
                let _ = ipc.submit(KernelCommand::Summon {
                    tool_id: 6,
                    payload: "settings reload".to_string(),
                });
            }
        })
        .detach();
}

impl AuxiliarySurfaceView for TrayBentoView {
    fn surface_kind() -> AuxiliarySurfaceKind {
        AuxiliarySurfaceKind::TrayBento
    }

    fn apply_context(&mut self, ctx: &SharedShellContext, cx: &mut Context<Self>) {
        self.ctx = ctx.clone();
        self.state.sync_from_settings(&ctx.settings);
        let tokens = self.ctx.tokens();
        apply_gpui_theme(&tokens, cx);
        let _ = apply_mica_to_own_window(&self.window_title, tokens.dark);
        self.sample_memory();
        if !ctx.prewarming {
            let _ = snap_own_window_to_tray_anchor(&self.window_title, TRAY_WINDOW_W, TRAY_WINDOW_H);
            self.refresh_all_statuses(cx);
        }
        cx.notify();
    }
}

impl Focusable for TrayBentoView {
    fn focus_handle(&self, _cx: &App) -> FocusHandle {
        self.focus_handle.clone()
    }
}

impl TrayBentoView {
    fn render_option_chip(
        id: impl Into<SharedString>,
        label: impl Into<SharedString>,
        selected: bool,

        expand: bool,
        tokens: &CoopThemeTokens,
    ) -> gpui_kit::Stateful<gpui_kit::Div> {
        let (bg, hover_bg, press_bg, fg, border) = if selected {
            (tokens.tile, tokens.hover, tokens.press, tokens.text, tokens.btn_b)
        } else {
            (hsla(0.0, 0.0, 0.0, 0.0), tokens.hover, tokens.press, tokens.text_2, tokens.line)
        };
        div()
            .id(id.into())
            .cursor_pointer()
            .flex()
            .items_center()
            .justify_center()
            .when(expand, |el| el.flex_1().min_w_0())
            .when(!expand, |el| el.flex_shrink_0())
            .whitespace_nowrap()
            .h(px(26.0))
            .px(px(6.0))
            .rounded(px(tokens.radius_control))
            .bg(bg)
            .border_1()
            .border_color(border)
            .text_caption_regular()
            .font_features(tabular_num_features())
            .text_color(fg)
            .hover(move |s| s.bg(hover_bg))
            .active(move |s| s.bg(press_bg))
            .child(label.into())
    }

    fn render_awake_card(&self, tokens: &CoopThemeTokens, rtl: bool, cx: &mut Context<Self>) -> impl IntoElement {
        let active = self.state.awake_truth == ToggleTruth::On;
        let pending = self.state.is_toggle_pending(TrayToggleKind::Awake);
        let mins = self.state.awake_minutes;

        div()
            .flex().flex_col().flex_1().min_w_0().overflow_hidden().p(px(12.0)).gap(px(10.0))
            .rounded(px(tokens.radius_card)).bg(tokens.surface).border_1().border_color(tokens.line)
            .child(
                div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row())
                    .items_center().justify_between().gap(px(8.0))
                    .child(coop_list_icon("tool-awake-dimmer", IconTileTone::Blue, tokens))
                    .child(
                        coop_switch("tray-awake-sw", active, pending, tokens).on_click(cx.listener(
                            move |this, _, _, cx| {
                                if this.state.is_toggle_pending(TrayToggleKind::Awake) {
                                    return;
                                }
                                let next = this.state.awake_truth != ToggleTruth::On;
                                let cmd = this.state.build_awake_command(next);
                                this.dispatch_toggle(TrayActionKind::Awake, TrayToggleKind::Awake, cmd, cx);
                            },
                        )),
                    ),
            )
            .child(
                div().flex().flex_col().when(rtl, |el| el.items_end().text_right()).gap(px(2.0))
                    .child(div().max_w_full().truncate().text_section_title().text_color(tokens.text).child(i18n::awake_title(&self.ctx.i18n)))
                    .child(div().max_w_full().truncate().text_caption_regular().font_features(tabular_num_features()).text_color(tokens.text_2)
                        .child(i18n::awake_subtitle_state(&self.ctx.i18n, mins, self.state.awake_truth.as_option(), pending))),
            )
            .child(crate::primitives::button::segmented_with_padding(
                "tray-awake",
                &i18n::awake_preset_labels(&self.ctx.i18n),
                [30, 60, 120].iter().position(|&v| v == mins).unwrap_or(usize::MAX),
                tokens,
                7.0,
                cx.listener(|this, i: &usize, _, cx| {
                    let m = [30, 60, 120][*i];
                    if this.state.is_toggle_pending(TrayToggleKind::Awake) {
                        return;
                    }
                    this.state.awake_minutes = m;
                    let cmd = this.state.build_awake_command(true);
                    this.dispatch_toggle(TrayActionKind::Awake, TrayToggleKind::Awake, cmd, cx);
                }),
            ))
    }

    fn render_dimmer_card(&self, tokens: &CoopThemeTokens, rtl: bool, cx: &mut Context<Self>) -> impl IntoElement {
        let active = self.state.dimmer_truth == ToggleTruth::On;
        let pending = self.state.is_toggle_pending(TrayToggleKind::NightDimmer);
        let pct = self.state.dimmer_percent;

        div()
            .flex().flex_col().flex_1().min_w_0().overflow_hidden().p(px(12.0)).gap(px(10.0))
            .rounded(px(tokens.radius_card)).bg(tokens.surface).border_1().border_color(tokens.line)
            .child(
                div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row())
                    .items_center().justify_between().gap(px(8.0))
                    .child(coop_list_icon("act-theme-moon", IconTileTone::Amber, tokens))
                    .child(
                        coop_switch("tray-dimmer-sw", active, pending, tokens).on_click(cx.listener(
                            move |this, _, _, cx| {
                                if this.state.is_toggle_pending(TrayToggleKind::NightDimmer) {
                                    return;
                                }
                                let next = this.state.dimmer_truth != ToggleTruth::On;
                                let cmd = this.state.build_dimmer_command(next);
                                this.dispatch_toggle(TrayActionKind::NightDimmer, TrayToggleKind::NightDimmer, cmd, cx);
                            },
                        )),
                    ),
            )
            .child(
                div().flex().flex_col().when(rtl, |el| el.items_end().text_right()).gap(px(2.0))
                    .child(div().max_w_full().truncate().text_section_title().text_color(tokens.text).child(i18n::dimmer_title(&self.ctx.i18n)))
                    .child(div().max_w_full().truncate().text_caption_regular().font_features(tabular_num_features()).text_color(tokens.text_2)
                        .child(i18n::dimmer_subtitle_state(&self.ctx.i18n, pct, self.state.dimmer_truth.as_option(), pending))),
            )
            .child(crate::primitives::button::segmented_with_padding(
                "tray-dimmer",
                &["15%", "25%", "45%"],
                [15, 25, 45].iter().position(|&v| v == pct).unwrap_or(usize::MAX),
                tokens,
                7.0,
                cx.listener(|this, i: &usize, _, cx| {
                    let p = [15, 25, 45][*i];
                    if this.state.is_toggle_pending(TrayToggleKind::NightDimmer) {
                        return;
                    }
                    this.state.dimmer_percent = p;
                    let cmd = this.state.build_dimmer_command(true);
                    this.dispatch_toggle(TrayActionKind::NightDimmer, TrayToggleKind::NightDimmer, cmd, cx);
                }),
            ))
    }

    fn render_audio_card(&self, tokens: &CoopThemeTokens, rtl: bool, cx: &mut Context<Self>) -> impl IntoElement {
        let muted = self.state.mic_truth == ToggleTruth::On;
        let pending = self.state.is_toggle_pending(TrayToggleKind::MicMute);

        div()
            .flex().flex_col().flex_1().min_w_0().overflow_hidden().p(px(12.0)).gap(px(10.0))
            .rounded(px(tokens.radius_card)).bg(tokens.surface).border_1().border_color(tokens.line)
            .child(
                div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row())
                    .items_center().justify_between().gap(px(8.0))
                    .child(coop_list_icon("tool-audio-switch", IconTileTone::Green, tokens))
                    .child(
                        coop_switch("tray-mic-sw", muted, pending, tokens).on_click(cx.listener(
                            move |this, _, _, cx| {
                                if this.state.is_toggle_pending(TrayToggleKind::MicMute) {
                                    return;
                                }
                                this.dispatch_toggle(
                                    TrayActionKind::MicMute,
                                    TrayToggleKind::MicMute,
                                    TrayBentoState::build_audio_command("mic"),
                                    cx,
                                );
                            },
                        )),
                    ),
            )
            .child(
                div().flex().flex_col().when(rtl, |el| el.items_end().text_right()).gap(px(2.0))
                    .child(div().max_w_full().truncate().text_section_title().text_color(tokens.text).child(i18n::audio_title(&self.ctx.i18n)))
                    .child(div().max_w_full().truncate().text_caption_regular().text_color(tokens.text_2)
                        .child(i18n::audio_subtitle_state(&self.ctx.i18n, self.state.mic_truth.as_option(), pending))),
            )
            .child(
                div()
                    .flex()
                    .when(rtl, |el| el.flex_row_reverse())
                    .when(!rtl, |el| el.flex_row())
                    .items_center()
                    .w_full()
                    .gap(px(4.0))
                    .child(
                        Self::render_option_chip(
                            "tray-audio-next",
                            i18n::switch_output_short(&self.ctx.i18n),
                            true,
                            true,
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.dispatch_command(
                                TrayActionKind::AudioSwitch,
                                TrayBentoState::build_audio_command("next"),
                                None,
                                cx,
                            );
                        })),
                    )
                    .child(
                        Self::render_option_chip(
                            "tray-clean-paste",
                            i18n::clean_paste_short(&self.ctx.i18n),
                            false,
                            true,
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.dispatch_command(
                                TrayActionKind::CleanPaste,
                                TrayBentoState::build_audio_command("paste"),
                                None,
                                cx,
                            );
                        })),
                    ),
            )
    }

    fn render_color_card(&self, tokens: &CoopThemeTokens, rtl: bool, cx: &mut Context<Self>) -> impl IntoElement {
        let fmt = self.state.color_format.clone();

        div()
            .flex().flex_col().flex_1().min_w_0().overflow_hidden().p(px(12.0)).gap(px(10.0))
            .rounded(px(tokens.radius_card)).bg(tokens.surface).border_1().border_color(tokens.line)
            .child(
                div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row())
                    .items_center().justify_between().gap(px(8.0))
                    .child(coop_list_icon("tool-color-picker", IconTileTone::Purple, tokens))
                    .child(
                        coop_button("tray-pick-color", i18n::pick_color_short(&self.ctx.i18n), Some("tool-color-picker"), ButtonKind::Primary, tokens)
                            .on_click(cx.listener(|this, _, _, cx| {
                                let cmd = this.state.build_color_picker_command();
                                this.dispatch_command(TrayActionKind::ColorPicker, cmd, None, cx);
                            })),
                    ),
            )
            .child(
                div().flex().flex_col().when(rtl, |el| el.items_end().text_right()).gap(px(2.0))
                    .child(div().max_w_full().truncate().text_section_title().text_color(tokens.text).child(i18n::color_title(&self.ctx.i18n)))
                    .child(div().max_w_full().truncate().text_caption_regular().font_features(tabular_num_features()).text_color(tokens.text_2)
                        .child(i18n::color_subtitle(&self.ctx.i18n, &fmt))),
            )
            .child(
                div().flex().flex_row().items_center().w_full().gap(px(2.0)).p(px(2.0))
                    .rounded(px(tokens.radius_control + 1.0)).bg(tokens.tile)
                    .children(["hex", "rgb", "oklch", "hsl"].into_iter().map(|code| {
                        let sel = fmt == code;
                        let (hover_bg, press_bg) = (tokens.hover, tokens.press);
                        div()
                            .id(SharedString::from(format!("tray-fmt-{code}")))
                            .cursor_pointer().flex().items_center().justify_center()
                            .flex_1().min_w_0().whitespace_nowrap().h(px(24.0)).px(px(2.0))
                            .rounded(px(tokens.radius_control))
                            .text_size(px(10.5)).font_features(tabular_num_features())
                            .text_color(if sel { tokens.text } else { tokens.text_2 })
                            .when(sel, |d| d.bg(tokens.surface).border_1().border_color(tokens.btn_b))
                            .hover(move |s| if sel { s } else { s.bg(hover_bg) })
                            .active(move |s| s.bg(press_bg))
                            .child(code.to_ascii_uppercase())
                            .on_click(cx.listener(move |this, _, _, cx| {
                                this.state.color_format = code.to_string();
                                this.ctx.settings.color_picker_format = code.to_string();
                                let dir = this.ctx.data_dir.clone();
                                let ipc = this.ctx.ipc.clone();
                                let next = code.to_string();
                                cx.defer(move |cx| sync_shell_color_format(dir, next, ipc, cx));
                                cx.notify();
                            }))
                    })),
            )
    }
}

impl TrayBentoView {
    fn launch_quick_dock(&mut self, id: &str, tool_id: u16, payload: &str, cx: &mut Context<Self>) {
        let mut launch_ctx = self.ctx.clone();
        launch_ctx.prewarming = false;
        match id {
            "search" => AuxiliarySurfaceKind::OmniSearch.show(launch_ctx, cx),
            "ocr" => AuxiliarySurfaceKind::Ocr.show(launch_ctx, cx),
            "ql" => AuxiliarySurfaceKind::QuickLook.show(launch_ctx, cx),
            "snip" => {
                let themed = format!("{}.{}", self.ctx.variant.id(), self.ctx.color_mode.id());
                self.dispatch_command(
                    TrayActionKind::QuickTool,
                    KernelCommand::Summon { tool_id: 7, payload: themed },
                    None,
                    cx,
                );
            }
            "clip" => {
                if !self.state.begin_action(TrayActionKind::QuickTool) {
                    return;
                }
                let req = self.ctx.ipc.submit(KernelCommand::Summon {
                    tool_id: 20,
                    payload: "show".to_string(),
                });
                self.set_status(TrayStatus::Pending(TrayActionKind::QuickTool));
                cx.notify();
                cx.spawn(async move |this, cx| {
                    let outcome = req.await;
                    let _ = this.update(cx, |this, cx| {
                        this.state.finish_action(TrayActionKind::QuickTool);
                        let next_status = match outcome {
                            KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => {
                                AuxiliarySurfaceKind::ClipboardDrawer.show(launch_ctx, cx);
                                TrayStatus::Accepted(TrayActionKind::QuickTool)
                            }
                            KernelIpcOutcome::Ack {
                                status: KernelStatus::Unsupported | KernelStatus::NotRegistered,
                                ..
                            } => TrayStatus::Unavailable(TrayActionKind::QuickTool),
                            KernelIpcOutcome::Ack { .. } => TrayStatus::Failed(TrayActionKind::QuickTool),
                            KernelIpcOutcome::TransportError { .. } => TrayStatus::Offline(TrayActionKind::QuickTool),
                        };
                        this.set_status(next_status);
                        cx.notify();
                    });
                })
                .detach();
            }
            _ => {
                self.dispatch_command(
                    TrayActionKind::QuickTool,
                    KernelCommand::Summon { tool_id, payload: payload.to_string() },
                    None,
                    cx,
                );
            }
        }
    }

    fn render_quick_dock(&self, tokens: &CoopThemeTokens, rtl: bool, cx: &mut Context<Self>) -> impl IntoElement {
        let entries: &[(&str, &str, u16, &str)] = &[
            ("search", "tool-omni-search", 1, ""),
            ("snip", "tool-snip", 7, ""),
            ("ocr", "tool-ocr", 12, ""),
            ("clip", "tool-clipboard", 20, "show"),
            ("port", "tool-port-killer", 30, ":port"),
            ("ql", "tool-quick-look", 5, ""),
        ];

        let mut dock = div().flex().flex_col().w_full().gap(px(6.));
        for group in entries.chunks(3) {
            let mut row = div()
                .flex()
                .when(rtl, |el| el.flex_row_reverse())
                .when(!rtl, |el| el.flex_row())
                .w_full()
                .gap(px(6.));
            for &(id, icon, tool_id, payload) in group {
                let label = i18n::dock_label(&self.ctx.i18n, id);
                row = row.child(
                    coop_button(SharedString::from(format!("tray-dock-{id}")), label, Some(icon), ButtonKind::Secondary, tokens)
                        .flex_1()
                        .min_w_0()
                        .h(px(36.))
                        .px(px(6.))
                        .on_click(cx.listener(move |this, _, _, cx| {
                            this.launch_quick_dock(id, tool_id, payload, cx);
                        })),
                );
            }
            dock = dock.child(row);
        }
        dock
    }
}

impl Render for TrayBentoView {
    fn render(&mut self, _window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let tokens = self.ctx.tokens();
        let rtl = self.ctx.i18n.is_rtl();
        if self
            .memory_sampled_at
            .is_none_or(|t| t.elapsed() >= Duration::from_millis(250))
        {
            self.sample_memory();
        }
        let next_variant = match self.ctx.variant {
            ThemeVariant::Clay => ThemeVariant::Blue,
            ThemeVariant::Blue => ThemeVariant::Clay,
        };
        let next_mode = if tokens.dark {
            ColorSchemeMode::Light
        } else {
            ColorSchemeMode::Dark
        };
        let (status_ok, status_text) = i18n::format_status(&self.ctx.i18n, self.status);
        let status_dot = if self.private_mib.is_some() {
            tokens.status_green()
        } else {
            tokens.accent
        };

        div()
            .id("tray-bento-root")
            .track_focus(&self.focus_handle)
            .on_key_down(cx.listener(Self::handle_key_down))
            .flex()
            .flex_col()
            .size_full()
            .overflow_hidden()
            .bg(tokens.acrylic)
            .text_color(tokens.text)
            .child(
                div()
                    .flex()
                    .items_center()
                    .w_full()
                    .h(px(44.))
                    .flex_shrink_0()
                    .pl(px(14.))
                    .child(
                        div()
                            .flex()
                            .when(rtl, |el| el.flex_row_reverse())
                            .when(!rtl, |el| el.flex_row())
                            .items_center()
                            .gap(px(8.0))
                            .flex_1()
                            .h_full()
                            .window_control_area(gpui_kit::WindowControlArea::Drag)
                            .child(crate::primitives::brand_icon(&tokens))
                            .child(div().text_section_title().text_color(tokens.text).child("Co-op Tools")),
                    )
                    .child(
                        coop_button("tray-launcher", i18n::launcher_label(&self.ctx.i18n), Some("tool-command-palette"), ButtonKind::Ghost, &tokens)
                            .on_click(cx.listener(|_, _, window, cx| {
                                crate::views::dismiss(window, cx);
                                cx.defer(|cx| {
                                    with_shell(cx, |this, window, cx| {
                                        this.open_palette(window, cx);
                                        crate::views::reveal(window, cx, true);
                                    });
                                });
                            })),
                    )
                    .child(
                        coop_button("tray-theme-toggle", i18n::theme_mode_toggle_label(&self.ctx.i18n, tokens.dark), Some(if tokens.dark { "sun" } else { "moon" }), ButtonKind::Ghost, &tokens)
                            .on_click(cx.listener(move |this, _, _, cx| this.sync_overlay_theme(this.ctx.variant, next_mode, cx))),
                    )
                    .child(
                        crate::views::clipboard::fields::close_button("tray-close", &tokens)
                            .on_click(cx.listener(|_, _, window, cx| crate::views::dismiss(window, cx))),
                    ),
            )
            .child(
                div().id("tray-bento-scroll").flex().flex_col().flex_1().min_h_0().overflow_y_scroll().p(px(12.)).gap(px(8.))
                    .child(
                        div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row()).w_full().gap(px(10.0))
                            .child(self.render_awake_card(&tokens, rtl, cx))
                            .child(self.render_dimmer_card(&tokens, rtl, cx)),
                    )
                    .child(
                        div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row()).w_full().gap(px(10.0))
                            .child(self.render_audio_card(&tokens, rtl, cx))
                            .child(self.render_color_card(&tokens, rtl, cx)),
                    )
                    .child(self.render_quick_dock(&tokens, rtl, cx))
                    .child(
                        div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row())
                            .items_center().justify_between().w_full().gap(px(6.0))
                            .child(
                                coop_button("tray-variant-toggle", i18n::theme_variant_toggle_label(&self.ctx.i18n, next_variant), Some("palette"), ButtonKind::Ghost, &tokens)
                                    .on_click(cx.listener(move |this, _, _, cx| this.sync_overlay_theme(next_variant, this.ctx.color_mode, cx))),
                            )
                            .child(
                                coop_button("tray-trim-mem", i18n::trim_ram_label(&self.ctx.i18n), Some("gauge"), ButtonKind::Secondary, &tokens)
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.dispatch_command(TrayActionKind::TrimMemory, KernelCommand::Trim { level: 1 }, None, cx);
                                    })),
                            ),
                    ),
            )
            .child(
                div().flex().flex_col().flex_shrink_0().w_full().border_t_1().border_color(tokens.line).px(px(12.)).py(px(8.)).gap(px(6.))
                    .child(
                        div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row()).items_center().justify_between().w_full().gap(px(6.))
                            .child(
                                coop_button("tray-open-home", i18n::open_main_label(&self.ctx.i18n), Some("nav-home"), ButtonKind::Secondary, &tokens)
                                    .flex_1().min_w_0().h(px(30.)).px(px(6.))
                                    .on_click(cx.listener(|_, _, window, cx| {
                                        crate::views::dismiss(window, cx);
                                        cx.defer(|cx| {
                                            with_shell(cx, |this, window, cx| {
                                                this.show_home(None, window, cx);
                                                crate::views::reveal(window, cx, true);
                                            });
                                        });
                                    })),
                            )
                            .child(
                                coop_button("tray-open-settings", i18n::open_settings_label(&self.ctx.i18n), Some("nav-settings"), ButtonKind::Secondary, &tokens)
                                    .flex_1().min_w_0().h(px(30.)).px(px(6.))
                                    .on_click(cx.listener(|_, _, window, cx| {
                                        crate::views::dismiss(window, cx);
                                        cx.defer(|cx| {
                                            with_shell(cx, |this, window, cx| {
                                                this.select_route(crate::catalog::ShellRoute::Settings, window, cx);
                                                crate::views::reveal(window, cx, true);
                                            });
                                        });
                                    })),
                            )
                            .child(
                                coop_button("tray-quit", i18n::quit_label(&self.ctx.i18n), Some("act-close"), ButtonKind::Ghost, &tokens)
                                    .h(px(30.)).px(px(8.))
                                    .on_click(cx.listener(|_, _, window, cx| {
                                        crate::views::dismiss(window, cx);
                                        cx.quit();
                                    })),
                            ),
                    )
                    .child(
                        div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row())
                            .items_center().justify_between().w_full().px(px(2.0)).gap(px(8.0))
                            .child(
                                div().flex_1().min_w_0().truncate().when(rtl, |el| el.text_right())
                                    .text_caption_regular().text_color(if status_ok { tokens.text_2 } else { tokens.accent })
                                    .child(status_text),
                            )
                            .child(
                                div().flex().when(rtl, |el| el.flex_row_reverse()).when(!rtl, |el| el.flex_row())
                                    .items_center().flex_shrink_0().gap(px(6.0)).px(px(8.0)).py(px(2.0))
                                    .rounded(px(tokens.radius_keycap)).bg(tokens.surface).border_1().border_color(tokens.line)
                                    .child(div().flex_shrink_0().size(px(7.0)).rounded(px(4.0)).bg(status_dot))
                                    .child(div().text_caption_regular().text_color(tokens.text_2).whitespace_nowrap().child(i18n::memory_label(&self.ctx.i18n)))
                                    .child(div().text_caption_regular().font_features(tabular_num_features()).text_color(tokens.text).whitespace_nowrap().child(i18n::memory_value(self.private_mib))),
                            ),
                    ),
            )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::I18nCatalog;
    use crate::kernel_ipc::KernelIpcClient;
    use crate::settings_store::SettingsSnapshot;
    use std::sync::Arc;

    #[test]
    fn tray_bento_commands_and_no_fake_success_state_machine() {
        let ctx = SharedShellContext {
            prewarming: false,
            data_dir: std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
                .ancestors()
                .find(|p| p.join("assets").is_dir())
                .map(|p| p.join(".build").join("n04").join("tray-test"))
                .unwrap_or_else(crate::test_temp_dir),
            ipc: KernelIpcClient::new(Some(r"\\.\pipe\CoopTools.NonExistent.TrayTest".into())),
            i18n: Arc::new(I18nCatalog::default()),
            variant: ThemeVariant::Clay,
            color_mode: ColorSchemeMode::Light,
            system_dark: false,
            reduced_motion: false,
            settings: SettingsSnapshot::default(),
        };
        let mut st = TrayBentoState::from_context(&ctx);
        assert_eq!(st.build_awake_command(true), KernelCommand::Summon { tool_id: 31, payload: "awake 60".into() });
        assert_eq!(st.build_awake_command(false), KernelCommand::Summon { tool_id: 31, payload: "sleep".into() });
        assert_eq!(st.build_dimmer_command(true), KernelCommand::Summon { tool_id: 31, payload: "dim 25".into() });
        assert_eq!(st.build_dimmer_command(false), KernelCommand::Summon { tool_id: 31, payload: "dim 0".into() });
        assert_eq!(st.build_color_picker_command(), KernelCommand::Summon { tool_id: 29, payload: "hex".into() });
        assert_eq!(TrayBentoState::build_audio_command("next"), KernelCommand::Summon { tool_id: 32, payload: "next".into() });
        assert_eq!(TrayBentoState::build_audio_command("mic"), KernelCommand::Summon { tool_id: 32, payload: "mic".into() });
        assert_eq!(TrayBentoState::build_audio_command("paste"), KernelCommand::Summon { tool_id: 32, payload: "paste".into() });
        assert_eq!(TrayBentoState::build_status_query_command(TrayToggleKind::Awake), KernelCommand::Summon { tool_id: 31, payload: "status awake".into() });
        assert_eq!(TrayBentoState::build_status_query_command(TrayToggleKind::NightDimmer), KernelCommand::Summon { tool_id: 31, payload: "status dim".into() });
        assert_eq!(TrayBentoState::build_status_query_command(TrayToggleKind::MicMute), KernelCommand::Summon { tool_id: 32, payload: "status mic".into() });
        assert_eq!(TrayBentoState::build_theme_sync_payload(ThemeVariant::Blue, ColorSchemeMode::Dark), "theme blue dark");

        // Status query parsing: only Ok=On, Unsupported=Off, all else Unknown.
        assert_eq!(st.awake_truth, ToggleTruth::Unknown);
        assert_eq!(TrayBentoState::parse_status_outcome(&KernelIpcOutcome::Ack { seq: 1, status: KernelStatus::Ok }), ToggleTruth::On);
        assert_eq!(TrayBentoState::parse_status_outcome(&KernelIpcOutcome::Ack { seq: 2, status: KernelStatus::Unsupported }), ToggleTruth::Off);
        assert_eq!(TrayBentoState::parse_status_outcome(&KernelIpcOutcome::Ack { seq: 3, status: KernelStatus::Failed }), ToggleTruth::Unknown);
        assert_eq!(TrayBentoState::parse_status_outcome(&KernelIpcOutcome::Ack { seq: 4, status: KernelStatus::Busy }), ToggleTruth::Unknown);
        assert_eq!(TrayBentoState::parse_status_outcome(&KernelIpcOutcome::Ack { seq: 5, status: KernelStatus::NotRegistered }), ToggleTruth::Unknown);

        // Stale status reply must be ignored; double-click blocked until finish_toggle.
        let g1 = st.begin_status_query(TrayToggleKind::Awake);
        let g2 = st.begin_status_query(TrayToggleKind::Awake);
        assert!(!st.apply_status_outcome(TrayToggleKind::Awake, g1, &KernelIpcOutcome::Ack { seq: 6, status: KernelStatus::Ok }));
        assert_eq!(st.awake_truth, ToggleTruth::Unknown);
        assert!(st.apply_status_outcome(TrayToggleKind::Awake, g2, &KernelIpcOutcome::Ack { seq: 7, status: KernelStatus::Unsupported }));
        assert_eq!(st.awake_truth, ToggleTruth::Off);
        assert!(st.begin_toggle(TrayToggleKind::MicMute));
        assert!(!st.begin_toggle(TrayToggleKind::MicMute));
        st.finish_toggle(TrayToggleKind::MicMute);
        assert!(st.begin_toggle(TrayToggleKind::MicMute));
        st.finish_toggle(TrayToggleKind::MicMute);

        // Offline pipe MUST NOT flip toggle state
        let offline = ctx.ipc.send_blocking(st.build_awake_command(true));
        assert_eq!(TrayBentoState::parse_status_outcome(&offline), ToggleTruth::Unknown);
        assert!(!st.apply_toggle_outcome(TrayToggleKind::Awake, true, &offline));
        assert!(!st.awake_active);

        // Non-Ok ACK MUST NOT flip toggle state
        let busy = KernelIpcOutcome::Ack { seq: 1, status: KernelStatus::Busy };
        assert!(!st.apply_toggle_outcome(TrayToggleKind::NightDimmer, true, &busy));
        assert!(!st.dimmer_active);

        // Only genuine Ack(Ok) commits toggle state
        let ok = KernelIpcOutcome::Ack { seq: 2, status: KernelStatus::Ok };
        assert!(st.apply_toggle_outcome(TrayToggleKind::Awake, true, &ok));
        assert!(st.awake_active);
        assert!(st.apply_toggle_outcome(TrayToggleKind::MicMute, true, &ok));
        assert!(st.mic_muted);
        assert_eq!(TrayBentoView::surface_kind(), AuxiliarySurfaceKind::TrayBento);
        assert!(AuxiliarySurfaceKind::TrayBento.opener().is_some());
    }

    #[test]
    fn tray_i18n_multilingual_and_private_working_set() {
        let has_cjk = |s: &str| s.chars().any(|c| ('\u{4E00}'..='\u{9FFF}').contains(&c));
        for code in ["en", "ar", "ja", "de"] {
            let cat = I18nCatalog::load(code);
            let (_, ready) = i18n::format_status(&cat, TrayStatus::Ready);
            assert!(!ready.contains("管道") && !ready.contains("ACK"));
            let variant = i18n::theme_variant_label(&cat, ThemeVariant::Blue);
            let mode = i18n::theme_mode_toggle_label(&cat, false);
            if code != "ja" {
                assert!(!has_cjk(&ready), "{code} ready leaked CJK: {ready}");
                assert!(!has_cjk(&variant), "{code} variant leaked CJK: {variant}");
                assert!(!has_cjk(&mode), "{code} mode leaked CJK: {mode}");
            }
            assert!(!has_cjk(&i18n::window_title(&cat)));
        }
        let ar = I18nCatalog::load("ar");
        assert!(ar.is_rtl());
        assert_ne!(i18n::awake_title(&ar), "Keep awake");
        assert_eq!(i18n::memory_value(Some(42.34)), "44.4 MB");
        assert_eq!(i18n::memory_value(None), "—");
    }

    #[test]
    fn tray_guards_action_reentrancy_and_syncs_theme_and_settings() {
        let src = include_str!("tray.rs");
        let code = src.split("#[cfg(test)]").next().unwrap_or(src);
        assert!(
            code.contains("begin_action("),
            "dispatch_command and quick dock must guard against 20x click reentrancy"
        );
        assert!(
            code.contains("sync_shell_theme("),
            "tray theme toggle must sync variant/mode back to CoopShellView"
        );
        assert!(
            code.contains("sync_from_settings("),
            "TrayBentoView::apply_context must sync awake/dimmer/color settings"
        );
        assert!(
            code.contains("detect_system_dark_mode()"),
            "tray theme sync must refresh system_dark"
        );
        // Preserve central GPUI focus-dismiss integration.
        assert!(code.contains("install_close_handler"));
        assert!(code.contains("prepare_window"));
        assert!(code.contains("begin_surface_opening"));
        assert!(code.contains("end_surface_opening"));
        assert!(code.contains("views::dismiss("));
    }

    #[test]
    fn tray_state_absorbs_20_rapid_clicks_and_syncs_settings() {
        let ctx = SharedShellContext {
            prewarming: false,
            data_dir: crate::test_temp_dir(),
            ipc: KernelIpcClient::new(Some(r"\\.\pipe\CoopTools.NonExistent.TrayBurst".into())),
            i18n: Arc::new(I18nCatalog::default()),
            variant: ThemeVariant::Clay,
            color_mode: ColorSchemeMode::Light,
            system_dark: false,
            reduced_motion: false,
            settings: SettingsSnapshot::default(),
        };
        let mut st = TrayBentoState::from_context(&ctx);
        for action in [
            TrayActionKind::AudioSwitch,
            TrayActionKind::CleanPaste,
            TrayActionKind::ColorPicker,
            TrayActionKind::ThemeSync,
            TrayActionKind::TrimMemory,
            TrayActionKind::QuickTool,
        ] {
            let accepted: usize = (0..20).filter(|_| st.begin_action(action)).count();
            assert_eq!(accepted, 1, "action {action:?} must be single-flight");
            assert!(st.is_action_pending(action));
            st.finish_action(action);
            assert!(!st.is_action_pending(action));
        }

        let mut updated = SettingsSnapshot::default();
        updated.awake_minutes = 120;
        updated.dimmer_percent = 40;
        updated.color_picker_format = "OKLCH".into();
        st.sync_from_settings(&updated);
        assert_eq!(st.awake_minutes, 120);
        assert_eq!(st.dimmer_percent, 40);
        assert_eq!(st.color_format, "oklch");
    }
}
