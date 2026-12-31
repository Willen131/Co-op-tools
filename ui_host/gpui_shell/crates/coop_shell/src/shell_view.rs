// Purpose: Main 1120x740 GPUI shell view coordinating routes, 16 locales, IPC, and settings.
// Entry: CoopShellView::new(), new_with_config(), Render impl for CoopShellView.
// Scope: L5 ui_host/gpui_shell primary desktop shell window (N-03).
// Ownership: Owns theme, i18n, KernelIpcClient, SettingsStore, spring nav, sandbox, and palette.
// Thread: UI-Thread (GPUI Entity<CoopShellView>); schedules VSync frames only when spring active.
// Failure: Reports genuine IPC errors/offline status; never fakes success or mutates host OS state.

use std::path::PathBuf;
use std::sync::Arc;
use std::time::Instant;

use crate::assets::coop_icon;
use crate::catalog::TOOL_CATALOG;
use crate::primitives::{coop_button, coop_keycap, ButtonKind};
use crate::typography::CoopTypographyExt;
use crate::views::localized_tool_name;
use gpui_kit::component::input::{InputEvent, InputState};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, App, Context, FocusHandle, Focusable, InteractiveElement, IntoElement, KeyDownEvent,
    ParentElement, Render, ScrollStrategy, StatefulInteractiveElement as _, Styled as _,
    UniformListScrollHandle, Window,
};
use gpui_kit::{hsla, AppContext as _, ClipboardItem, Entity, MouseButton};

use crate::catalog::{find_tool_by_key, route_index, tools_for_module, ModulePageId, ShellRoute};
use crate::command_palette::{CommandPaletteState, PaletteAction};
use crate::i18n::I18nCatalog;
use crate::kernel_ipc::{KernelCommand, KernelIpcClient, KernelIpcOutcome};
use crate::settings_store::{
    AppearanceIntent, AppearanceQueue, SettingsEditError, SettingsSnapshot, SettingsStore,
};
use crate::spring::NavElasticIndicator;
use crate::theme::{apply_gpui_theme, ColorSchemeMode, CoopThemeTokens, ThemeVariant};
use crate::views::SharedShellContext;
#[path = "launch.rs"]
pub(crate) mod launch;
#[path = "hotkey_issues.rs"]
mod hotkey_issues;
pub(crate) use hotkey_issues::ConflictRow;
use hotkey_issues::HotkeyIssues;
use crate::win32_host::{
    apply_mica_to_own_window, detect_system_dark_mode, is_reduced_motion_enabled,
    private_working_set_mib, MAIN_WINDOW_TITLE,
};

pub(crate) const TITLEBAR_HEIGHT_PX: f32 = 48.0;
pub(crate) const SIDEBAR_WIDTH_PX: f32 = 248.0;
pub(crate) const NAV_ROW_HEIGHT_PX: f32 = 38.0;
pub(crate) const NAV_ROW_GAP_PX: f32 = 2.0;
pub(crate) const NAV_GROUP_HEIGHT_PX: f32 = 36.;
const NAV_INDICATOR_HEIGHT_PX: f32 = 16.0;

#[derive(Debug, Clone, Default)]
pub struct ShellLaunchConfig {
    pub variant: Option<ThemeVariant>,
    pub color_mode: Option<ColorSchemeMode>,
    pub language: Option<String>,
    pub initial_route: ShellRoute,
    pub portable_dir: Option<PathBuf>,
    pub data_dir: Option<PathBuf>,
    pub host_pid: Option<u32>,
    pub pipe_override: Option<String>,
}

impl Default for ShellRoute {
    fn default() -> Self {
        Self::Home
    }
}

fn handle_palette_shortcut(palette: &mut CommandPaletteState, ev: &KeyDownEvent) -> bool {
    if !ev.keystroke.modifiers.control || !ev.keystroke.key.eq_ignore_ascii_case("k") {
        return false;
    }
    // Consume repeats so they cannot enter the palette query as text.
    if ev.is_held {
        return true;
    }
    if palette.open {
        palette.close();
    } else {
        palette.open_fresh();
    }
    true
}

struct ShellStatus {
    ok: bool,
    key: &'static str,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum ShellDialog {
    Conflicts,
    Shortcuts,
    Guide(usize),
    Modules,
}

pub struct CoopShellView {
    home_window: gpui_kit::AnyWindowHandle,
    pub(crate) variant: ThemeVariant,
    pub(crate) color_mode: ColorSchemeMode,
    pub(crate) system_dark: bool,
    pub(crate) reduced_motion: bool,
    pub(crate) active_route: ShellRoute,
    pub(crate) nav_indicator: NavElasticIndicator,
    last_frame_at: Option<Instant>,
    spring_scheduled: bool,
    pub(crate) i18n: Arc<I18nCatalog>,
    pub(crate) ipc: Arc<KernelIpcClient>,
    pub(crate) store: SettingsStore,
    pub(crate) settings: SettingsSnapshot,
    issues: HotkeyIssues,
    hotkey_revision: u64,
    settings_revision: u64,
    hosted: bool,
    status: ShellStatus,
    private_mib: Option<f64>,
    memory_sampled_at: Option<Instant>,
    pub(crate) palette: CommandPaletteState,
    pub(crate) palette_scroll: UniformListScrollHandle,
    pub(crate) page_state: crate::views::PageState,
    pub(crate) palette_input: Entity<InputState>,
    palette_placeholder_lang: String,
    _palette_sub: gpui_kit::Subscription,
    dialog: Option<ShellDialog>,
    appearance_queue: AppearanceQueue,
    edge_state: std::rc::Rc<std::cell::Cell<(bool, Option<Instant>)>>,
    modifier_tap: Option<(&'static str, Instant)>,
    pub(crate) edit_hotkey: Option<&'static str>,
    pub(crate) keycast_reposition_active: bool,
    workspace_slot: Option<u8>,
    confirm_save: bool,
    pub(crate) workspace_launch_missing: bool,
    pub(crate) focus_handle: FocusHandle,
    _activation_sub: gpui_kit::Subscription,
}

impl CoopShellView {
    pub fn new(
        variant: ThemeVariant,
        color_mode: ColorSchemeMode,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Self {
        Self::new_with_config(
            ShellLaunchConfig {
                variant: Some(variant),
                color_mode: Some(color_mode),
                ..Default::default()
            },
            window,
            cx,
        )
    }

    pub fn new_with_config(
        cfg: ShellLaunchConfig,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Self {
        let store = match cfg.data_dir {
            Some(data_dir) => SettingsStore::from_data_dir(data_dir, cfg.portable_dir.is_some()),
            None => SettingsStore::detect(cfg.portable_dir.as_deref()),
        };
        let mut settings = store.load();
        if let Some(v) = cfg.variant {
            settings.palette = v;
        }
        if let Some(m) = cfg.color_mode {
            settings.appearance = m;
        }
        if let Some(lang) = cfg.language {
            settings.language = lang;
        }
        let published = store.publish_appearance(&settings).is_ok();
        let variant = settings.palette;
        let color_mode = settings.appearance;
        let i18n = Arc::new(I18nCatalog::load(&settings.language));
        let ipc = KernelIpcClient::for_host(cfg.pipe_override, cfg.host_pid);

        let system_dark = detect_system_dark_mode();
        let reduced_motion = is_reduced_motion_enabled();
        let tokens = CoopThemeTokens::resolve(variant, color_mode, system_dark);
        apply_gpui_theme(&tokens, cx);
        let _ = apply_mica_to_own_window(MAIN_WINDOW_TITLE, tokens.dark);

        let focus_handle = cx.focus_handle();
        if window.is_visible() {
            focus_handle.focus(window, cx);
        }
        let idx = route_index(cfg.initial_route);

        let palette = CommandPaletteState::localized(Arc::clone(&i18n));
        let palette_input = cx
            .new(|cx| InputState::new(window, cx).placeholder(i18n.text("coop.shell.toolSearch")));
        let _palette_sub = cx.subscribe_in(
            &palette_input,
            window,
            |this, state, event: &InputEvent, window, cx| {
                if matches!(event, InputEvent::Blur) {
                    crate::views::clipboard::fields::handle_input_blur(state, window, cx);
                    return;
                }
                if !this.palette.open {
                    return;
                }
                match event {
                    InputEvent::Change if !state.read(cx).is_composing() => {
                        let value = state.read(cx).value().to_string();
                        if value != this.palette.query {
                            this.palette.query = value;
                            this.palette.selected_index = 0;
                            this.palette.previous_index = 0;
                            this.palette_scroll.scroll_to_item(0, ScrollStrategy::Nearest);
                            cx.notify();
                        }
                    }
                    InputEvent::PressEnter { .. } if !state.read(cx).is_composing() => {
                        if let Some(action) = this.palette.selected_action() {
                            this.execute_palette_action(action, window, cx);
                        }
                    }
                    _ => {}
                }
            },
        );
        // Flushing on release covers closing the shell while a coalesced appearance save is queued.
        cx.on_release(|this, _| {
            this.appearance_queue.flush_blocking(&this.store);
        })
        .detach();
        let _activation_sub = cx.observe_window_activation(window, |this, window, cx| {
            if window.is_window_active() {
                if !this.page_state.keycast.is_dragging() {
                    this.store.apply_runtime_settings(&mut this.settings);
                    this.sync_issues(cx);
                }
                cx.notify();
            } else {
                this.finish_keycast_slider_drag(cx);
                let mut changed = this.settle_animations();
                this.modifier_tap = None;
                changed |= this.edit_hotkey.take().is_some();
                if this.palette.open {
                    this.close_palette(window, cx);
                    changed = true;
                }
                if this.workspace_slot.take().is_some() {
                    this.confirm_save = false;
                    changed = true;
                }
                if changed {
                    cx.notify();
                }
            }
        });
        let palette_placeholder_lang = i18n.code().to_string();
        Self {
            home_window: window.window_handle(),
            variant,
            color_mode,
            system_dark,
            reduced_motion,
            active_route: cfg.initial_route,
            nav_indicator: NavElasticIndicator::new(
                Self::nav_indicator_y_for_index(idx),
                NAV_INDICATOR_HEIGHT_PX,
            ),
            last_frame_at: None,
            spring_scheduled: false,
            i18n,
            ipc,
            store,
            issues: HotkeyIssues::from_settings(&settings),
            settings,
            hotkey_revision: 0,
            settings_revision: 0,
            hosted: cfg.host_pid.is_some(),
            status: ShellStatus {
                ok: published,
                key: if published { "coop.shell.ready" } else { "common.saveFailed" },
            },
            memory_sampled_at: None,
            private_mib: None,
            palette,
            palette_scroll: UniformListScrollHandle::new(),
            page_state: Default::default(),
            palette_placeholder_lang,
            palette_input,
            _palette_sub,
            dialog: None,
            appearance_queue: AppearanceQueue::default(),
            edge_state: std::rc::Rc::new(std::cell::Cell::new((false, None))),
            modifier_tap: None,
            edit_hotkey: None,
            keycast_reposition_active: false,
            workspace_slot: None,
            confirm_save: false,
            workspace_launch_missing: false,
            focus_handle,
            _activation_sub,
        }
    }
}

impl CoopShellView {
    fn nav_indicator_y_for_index(index: usize) -> f32 {
        (index as f32) * (NAV_ROW_HEIGHT_PX + NAV_ROW_GAP_PX)
            + if index > 0 {
                NAV_GROUP_HEIGHT_PX + NAV_ROW_GAP_PX
            } else {
                0.
            }
            + (NAV_ROW_HEIGHT_PX - NAV_INDICATOR_HEIGHT_PX) * 0.5
    }

    pub fn tokens(&self) -> CoopThemeTokens {
        CoopThemeTokens::resolve(self.variant, self.color_mode, self.system_dark)
    }

    pub fn shared_context(&self) -> SharedShellContext {
        SharedShellContext {
            prewarming: false,
            data_dir: self.store.data_dir.clone(),
            ipc: Arc::clone(&self.ipc),
            i18n: Arc::clone(&self.i18n),
            variant: self.variant,
            color_mode: self.color_mode,
            system_dark: self.system_dark,
            reduced_motion: self.reduced_motion,
            settings: self.settings.clone(),
        }
    }

    pub fn show_home(
        &mut self,
        unavailable: Option<&str>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if unavailable == Some("palette")
            && self.active_route == ShellRoute::Home
            && self.dialog.is_none()
            && self.workspace_slot.is_none()
        {
            return self.open_palette(window, cx);
        }
        self.palette.close();
        self.select_route(ShellRoute::Home, window, cx);
        self.focus_handle.focus(window, cx);
        match unavailable {
            Some("workspaces") => return self.launch_default("workspaces", cx),
            Some("luapicker") => return self.launch_default("lua_automation", cx),
            Some("photopicker") => return self.launch_default("photo_viewer", cx),
            Some("scanpicker") => return self.launch_default("file_locksmith", cx),
            Some("palette") => return self.open_palette(window, cx),
            _ => {}
        }
        if unavailable.is_some() {
            self.status_key(false, "coop.shell.unavailable");
        }
    }

    pub fn host_probe(&self) {
        let ipc = self.ipc.clone();
        std::thread::spawn(move || {
            crate::trace(&ipc.trim_memory(0).summary());
            crate::trace(&ipc.summon(6, "invalid").summary());
        });
    }

    pub(crate) fn storage_mode_label(&self) -> String {
        self.i18n.text(if self.store.mode.is_portable() {
            "general.portableModeActive"
        } else {
            "general.portableModeStandard"
        })
    }

    // Only sample on an existing render or an explicit refresh. Idle windows never
    // wake up for telemetry, and animation frames share the most recent sample.
    fn sample_memory(&mut self) {
        self.private_mib = private_working_set_mib();
        self.memory_sampled_at = Some(Instant::now());
    }

    pub(crate) fn private_memory_value(&self) -> String {
        if let Some(mib) = self.private_mib {
            format!("{:.1} MB", mib * 1.048576)
        } else {
            "—".into()
        }
    }

    fn status_key(&mut self, ok: bool, key: &'static str) {
        self.status = ShellStatus { ok, key };
    }

    pub(crate) fn status_display(&self) -> (bool, gpui_kit::Div) {
        (self.status.ok, div().child(self.i18n.text(self.status.key)))
    }

    pub(crate) fn is_tool_enabled(&self, key: &str) -> bool {
        self.settings.tool_enabled(key)
    }

    pub fn reload_hotkeys(&mut self, live: Option<&str>, _conflict: bool, cx: &mut Context<Self>) {
        if !self.page_state.keycast.is_dragging() {
            self.store.apply_runtime_settings(&mut self.settings);
        }
        let current = if let Some(json) = live {
            self.store.apply_hotkeys(&mut self.settings, json.as_bytes())
        } else {
            self.store.reload_hotkeys(&mut self.settings)
        };
        if current {
            self.hotkey_revision = self.hotkey_revision.wrapping_add(1);
            self.issues.checking = false;
            if self.issues.error == Some("coop.shell.unavailable") {
                self.issues.error = None;
            }
        }
        self.sync_issues(cx);
        cx.notify();
    }

    fn await_hotkey_publish(&mut self, cx: &mut Context<Self>) {
        self.settings.discard_superseded_shortcuts();
        self.issues.checking = self.hosted && self.dialog == Some(ShellDialog::Conflicts);
        self.hotkey_revision = self.hotkey_revision.wrapping_add(1);
        let revision = self.hotkey_revision;
        // Bounded fallback for a lost notification. Any newer save or host
        // confirmation supersedes this task, including an inline conflict.
        cx.spawn(async move |this, cx| {
            for delay in [150, 500, 1500] {
                cx.background_executor()
                    .timer(std::time::Duration::from_millis(delay))
                    .await;
                let active = this.update(cx, |this, cx| {
                    if this.hotkey_revision != revision {
                        return false;
                    }
                    let current = this.store.reload_hotkeys(&mut this.settings);
                    if current {
                        this.issues.checking = false;
                    } else if delay == 1500 && this.issues.checking {
                        this.issues.checking = false;
                        this.issues.error = Some("coop.shell.unavailable");
                    }
                    this.sync_issues(cx);
                    cx.notify();
                    !current
                });
                if !active.unwrap_or(false) {
                    break;
                }
            }
        })
        .detach();
    }

    fn sync_appearance(&mut self, cx: &mut Context<Self>) {
        self.system_dark = detect_system_dark_mode();
        self.reduced_motion = is_reduced_motion_enabled();
        let tokens = self.tokens();
        apply_gpui_theme(&tokens, cx);
        let _ = apply_mica_to_own_window(MAIN_WINDOW_TITLE, tokens.dark);
        cx.notify();
    }

    pub(crate) fn select_route(
        &mut self,
        route: ShellRoute,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.edit_hotkey = None;
        self.workspace_slot = None;
        self.dialog = None;
        self.page_state = Default::default();
        self.active_route = route;
        self.reduced_motion = is_reduced_motion_enabled();
        let target_y = Self::nav_indicator_y_for_index(route_index(route));
        self.nav_indicator.move_to(target_y, self.reduced_motion);
        self.ensure_spring_tick(window, cx);
        cx.notify();
    }

    fn enqueue_appearance_save(&mut self, cx: &mut Context<Self>) {
        let intent = AppearanceIntent {
            palette: self.variant,
            appearance: self.color_mode,
            language: self.settings.language.clone(),
        };
        if !self.appearance_queue.push(intent) {
            return;
        }
        let (queue, store, revision) = (
            self.appearance_queue.clone(),
            self.store.clone(),
            self.settings_revision,
        );
        cx.spawn(async move |this, cx| {
            let result = cx.background_executor().spawn(async move { queue.drain_blocking(&store) }).await;
            let _ = this.update(cx, |this, cx| {
                if let Err(err) = result {
                    crate::trace(&format!("appearance save failed: {err}"));
                    if this.settings_revision == revision {
                        this.status_key(false, "common.saveFailed");
                        cx.notify();
                    }
                } else if this.settings_revision == revision && this.status.key == "coop.shell.edited" {
                    this.status_key(true, "common.saved");
                    cx.notify();
                }
            });
        })
        .detach();
    }

    pub(crate) fn set_appearance(&mut self, variant: ThemeVariant, mode: ColorSchemeMode, cx: &mut Context<Self>) {
        if self.variant == variant && self.color_mode == mode {
            return;
        }
        self.variant = variant;
        self.color_mode = mode;
        self.settings.palette = variant;
        self.settings.appearance = mode;
        self.status_key(true, "coop.shell.edited");
        self.sync_appearance(cx);
        self.enqueue_appearance_save(cx);
    }

    pub(crate) fn set_variant(&mut self, variant: ThemeVariant, cx: &mut Context<Self>) {
        self.set_appearance(variant, self.color_mode, cx);
    }

    pub(crate) fn set_color_mode(&mut self, mode: ColorSchemeMode, cx: &mut Context<Self>) {
        self.set_appearance(self.variant, mode, cx);
    }

    pub(crate) fn set_language(&mut self, code: &str, cx: &mut Context<Self>) {
        let catalog = self.i18n.switch(code);
        self.settings.language = catalog.code().to_string();
        self.i18n = Arc::new(catalog);
        self.palette.set_i18n(Arc::clone(&self.i18n));
        self.status_key(true, "coop.shell.edited");
        self.enqueue_appearance_save(cx);
        cx.notify();
    }

    pub(crate) fn sync_restored_appearance(&mut self, cx: &mut Context<Self>) {
        let theme_changed = self.variant != self.settings.palette || self.color_mode != self.settings.appearance;
        self.variant = self.settings.palette;
        self.color_mode = self.settings.appearance;
        if self.i18n.code() != self.settings.language {
            let catalog = self.i18n.switch(&self.settings.language);
            self.settings.language = catalog.code().to_string();
            self.i18n = Arc::new(catalog);
            self.palette.i18n = Arc::clone(&self.i18n);
        }
        if theme_changed { self.sync_appearance(cx); } else { cx.notify(); }
    }

    pub(crate) fn toggle_tool(&mut self, tool_key: &'static str, cx: &mut Context<Self>) {
        let next = !self.is_tool_enabled(tool_key);
        self.persist_edit(cx, |settings| {
            settings.enabled_tools.insert(tool_key.to_string(), next);
        });
    }

    pub(crate) fn set_module_tools_enabled(
        &mut self,
        module: ModulePageId,
        enabled: bool,
        cx: &mut Context<Self>,
    ) {
        let tools = tools_for_module(module);
        self.persist_edit(cx, |settings| {
            for tool in &tools {
                settings.enabled_tools.insert(tool.key.to_string(), enabled);
            }
        });
    }
}

impl CoopShellView {
    pub(crate) fn record_ipc_outcome(&mut self, outcome: KernelIpcOutcome) {
        use crate::kernel_ipc::KernelStatus;
        let key = match &outcome {
            KernelIpcOutcome::Ack {
                status: KernelStatus::Ok,
                ..
            } => return,
            KernelIpcOutcome::Ack {
                status: KernelStatus::Unsupported | KernelStatus::NotRegistered,
                ..
            } => "coop.shell.unavailable",
            KernelIpcOutcome::Ack { .. } => "gpui.core_modals_0001",
            KernelIpcOutcome::TransportError { .. } => "coop.shell.offline",
        };
        self.status_key(false, key);
    }

    pub(crate) fn launch_default(&mut self, key: &'static str, cx: &mut Context<Self>) {
        self.summon_tool_by_key(key, "", cx);
    }

    pub(crate) fn summon_tool_by_key(
        &mut self,
        tool_key: &'static str,
        payload: &str,
        cx: &mut Context<Self>,
    ) {
        let Some(tool) = find_tool_by_key(tool_key) else {
            self.status_key(false, "coop.shell.unavailable");
            cx.notify();
            return;
        };
        let action = launch::route(
            tool.tool_id,
            payload,
            self.variant,
            self.color_mode,
            &self.settings.color_picker_format,
        );
        self.launch(action, cx);
    }

    pub(crate) fn dispatch_host_integration(&mut self, action: &str, cx: &mut Context<Self>) {
        if action == "serve" {
            self.summon_tool_by_key("file_search", "serve", cx);
            return;
        }
        if matches!(
            action,
            "shortcut desktop" | "shortcut start-menu" | "startup on" | "startup off" | "cleanup"
        ) {
            let payload = action.to_string();
            let req = self.ipc.submit(KernelCommand::Summon {
                tool_id: 6,
                payload: payload.clone(),
            });
            self.status_key(true, "coop.shell.ready");
            cx.notify();
            cx.spawn(async move |this, cx| {
                let outcome = req.await;
                let _ = this.update(cx, |this, cx| {
                    if outcome.is_ok() {
                        let action = payload.clone();
                        this.persist_edit(cx, |settings| match action.as_str() {
                            "shortcut desktop" | "shortcut start-menu" => {
                                settings.shortcut_created = true;
                            }
                            "startup on" => settings.auto_start_requested = true,
                            "startup off" => settings.auto_start_requested = false,
                            "cleanup" => {
                                settings.shortcut_created = false;
                                settings.auto_start_requested = false;
                            }
                            _ => {}
                        });
                    } else {
                        this.record_ipc_outcome(outcome);
                        cx.notify();
                    }
                });
            })
            .detach();
            return;
        }
        self.status_key(false, "coop.shell.unavailable");
        cx.notify();
    }

    fn request_settings_reload(&mut self, revision: u64, cx: &mut Context<Self>) {
        if self.hosted {
            let reload_req = self.ipc.submit(KernelCommand::Summon {
                tool_id: 6,
                payload: "settings reload".to_string(),
            });
            cx.spawn(async move |this, cx| {
                let outcome = reload_req.await;
                if !outcome.is_ok() {
                    let _ = this.update(cx, |this, cx| {
                        if this.settings_revision == revision {
                            this.record_ipc_outcome(outcome);
                            if this.dialog == Some(ShellDialog::Conflicts) {
                                this.issues.checking = false;
                                this.issues.error = Some(this.status.key);
                            }
                            cx.notify();
                        }
                    });
                }
            })
            .detach();
        }
    }

    pub(crate) fn persist_edit(
        &mut self,
        cx: &mut Context<Self>,
        edit: impl FnOnce(&mut SettingsSnapshot),
    ) -> bool {
        self.settings_revision = self.settings_revision.wrapping_add(1);
        let revision = self.settings_revision;
        let had_pending_appearance = self.appearance_queue.take_pending().is_some();
        let saved = match self.store.save_edit(&mut self.settings, edit) {
            Ok(bindings_changed) => {
                if bindings_changed {
                    self.await_hotkey_publish(cx);
                }
                self.sync_issues(cx);
                self.request_settings_reload(revision, cx);
                self.status_key(true, "common.saved");
                true
            }
            Err(SettingsEditError::HotkeyConflict) => {
                if had_pending_appearance {
                    self.enqueue_appearance_save(cx);
                }
                self.status_key(false, "hotkeyIssue.duplicate");
                false
            }
            Err(SettingsEditError::Save(error)) => {
                if had_pending_appearance {
                    self.enqueue_appearance_save(cx);
                }
                crate::trace(&format!("settings save failed: {error}"));
                self.settings.destroy_ui = self.store.data_dir.join("destroy_ui.flag").is_file();
                self.settings.pure_offline |= self.store.is_pure_offline_flag_set();
                self.status_key(false, "common.saveFailed");
                false
            }
        };
        if self.dialog == Some(ShellDialog::Conflicts) {
            self.issues.error = (!saved).then_some(self.status.key);
            if !saved {
                self.status_key(true, "coop.shell.ready");
            }
        }
        let was_warm = crate::standby::enabled(cx);
        crate::standby::set_enabled(!self.settings.destroy_ui, cx);
        if !was_warm && crate::standby::enabled(cx) {
            crate::standby::prewarm(self.shared_context(), None, cx);
        }
        cx.notify();
        saved
    }

    pub(crate) fn set_color_picker_format(&mut self, fmt: &str, cx: &mut Context<Self>) {
        let next = fmt.to_ascii_lowercase();
        self.persist_edit(cx, |settings| settings.color_picker_format = next);
    }

    pub(crate) fn adjust_awake_minutes(&mut self, delta: i32, cx: &mut Context<Self>) {
        let next = (self.settings.awake_minutes as i32 + delta).clamp(1, 1440) as u32;
        self.persist_edit(cx, |settings| settings.awake_minutes = next);
    }

    pub(crate) fn toggle_port_confirm_kill(&mut self, cx: &mut Context<Self>) {
        let next = !self.settings.port_confirm_kill;
        self.persist_edit(cx, |settings| settings.port_confirm_kill = next);
    }

    pub(crate) fn toggle_clean_paste_strip_utm(&mut self, cx: &mut Context<Self>) {
        let next = !self.settings.clean_paste_strip_utm;
        self.persist_edit(cx, |settings| settings.clean_paste_strip_utm = next);
    }

    pub(crate) fn begin_shortcut(
        &mut self,
        name: &'static str,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.modifier_tap = None;
        self.issues.error = None;
        self.edit_hotkey = Some(name);
        self.focus_handle.focus(window, cx);
        cx.notify();
    }

    fn capture_shortcut(&mut self, name: &'static str, ev: &KeyDownEvent, cx: &mut Context<Self>) {
        let key = ev.keystroke.key.as_str();
        let m = ev.keystroke.modifiers;
        let finished = match key {
            "escape" => {
                self.cancel_recording(cx);
                return;
            }
            "backspace" | "delete" => self.persist_edit(cx, |settings| {
                settings.set_shortcut(name, Vec::new());
            }),
            _ => {
                let mut keys: Vec<String> = [
                    (m.control, "Ctrl"),
                    (m.alt, "Alt"),
                    (m.shift, "Shift"),
                    (m.platform, "Win"),
                ]
                .into_iter()
                .filter(|(pressed, _)| *pressed)
                .map(|(_, s)| s.into())
                .collect();
                keys.push(match key {
                    "\\" => "Backslash".into(),
                    "\u{60}" => "Backtick".into(),
                    _ => key.to_ascii_uppercase(),
                });
                if let Ok((vk, _)) = crate::hotkeys::binding(name, &keys) {
                    keys.pop();
                    keys.push(crate::hotkeys::key_name(vk));
                    self.persist_edit(cx, |settings| {
                        settings.set_shortcut(name, keys);
                        settings.enabled_tools.insert(name.into(), true);
                    })
                } else {
                    if self.dialog == Some(ShellDialog::Conflicts) {
                        self.issues.error = Some("coop.shell.invalid");
                    } else {
                        self.status_key(false, "coop.shell.invalid");
                    }
                    false
                }
            }
        };
        self.edit_hotkey = (!finished).then_some(name);
        cx.notify();
    }
}

impl CoopShellView {
    pub(crate) fn execute_palette_action(
        &mut self,
        action: PaletteAction,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.close_palette(window, cx);
        match action {
            PaletteAction::CopyResult(answer) => {
                cx.write_to_clipboard(ClipboardItem::new_string(answer))
            }
            // Selecting the launcher inside the palette should lead to its
            // application and bookmark results instead of reopening the menu.
            PaletteAction::LaunchTool("launcher") => {
                self.show_surface(crate::views::AuxiliarySurfaceKind::OmniSearch, cx)
            }
            PaletteAction::LaunchTool(key) => self.launch_default(key, cx),
            PaletteAction::Navigate(route) => self.select_route(route, window, cx),
            PaletteAction::SetVariant(v) => {
                self.set_variant(v, cx);
                self.publish_palette_appearance(cx);
            }
            PaletteAction::SetColorMode(m) => {
                self.set_color_mode(m, cx);
                self.publish_palette_appearance(cx);
            }
        }
    }

    fn publish_palette_appearance(&self, cx: &mut Context<Self>) {
        let context = self.shared_context();
        App::defer(cx, move |cx| {
            crate::views::settings::propagate_appearance_to_open_surfaces(context, cx)
        });
    }

    pub(crate) fn open_palette(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.edit_hotkey = None;
        self.dialog = None;
        self.page_state.language_menu = false;
        self.palette.open_fresh();
        self.palette_scroll.scroll_to_item(0, ScrollStrategy::Nearest);
        let placeholder = (self.palette_placeholder_lang != self.i18n.code()).then(|| {
            self.palette_placeholder_lang = self.i18n.code().to_string();
            self.i18n.text("coop.shell.toolSearch")
        });
        self.palette_input.update(cx, |input, cx| {
            if let Some(placeholder) = placeholder {
                input.set_placeholder(placeholder, window, cx);
            }
            if !input.value().is_empty() {
                input.set_value("", window, cx);
            }
            input.focus(window, cx);
        });
        cx.notify();
        #[cfg(windows)]
        if let Some(hwnd) = crate::standby::hwnd_of(window.window_handle().window_id(), cx) {
            unsafe {
                let _ = windows::Win32::Graphics::Gdi::InvalidateRect(hwnd, None, false);
            }
        }
    }

    pub(crate) fn close_palette(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        crate::views::clipboard::fields::clear_input_composition(&self.palette_input, "", window, cx);
        self.palette.close();
        self.focus_handle.focus(window, cx);
        cx.notify();
    }

    pub(crate) fn settle_animations(&mut self) -> bool {
        let mut changed = self.reset_hero_motions();
        if self.nav_indicator.is_active() {
            self.nav_indicator.step(1.0, true);
            self.last_frame_at = None;
            changed = true;
        }
        let (was_edge, _) = self.edge_state.replace((false, None));
        changed || was_edge
    }

    fn ensure_spring_tick(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if !self.nav_indicator.is_active() {
            return;
        }
        if !window.is_visible()
            || crate::standby::is_hidden(window.window_handle().window_id(), cx)
        {
            self.nav_indicator.step(1.0, true);
            self.last_frame_at = None;
            return;
        }
        if self.spring_scheduled {
            return;
        }
        self.spring_scheduled = true;
        self.last_frame_at = Some(Instant::now());
        let entity = cx.entity().downgrade();
        window.on_next_frame(move |window, cx| {
            let _ = entity.update(cx, |this, cx| {
                this.spring_scheduled = false;
                if !window.is_visible()
                    || crate::standby::is_hidden(window.window_handle().window_id(), cx)
                {
                    this.nav_indicator.step(1.0, true);
                    this.last_frame_at = None;
                    return;
                }
                let dt = this.last_frame_at.map(|t| t.elapsed().as_secs_f32()).unwrap_or(1.0 / 120.0);
                this.last_frame_at = Some(Instant::now());
                let active = this.nav_indicator.step(dt, this.reduced_motion);
                cx.notify();
                if active { this.ensure_spring_tick(window, cx); } else { this.last_frame_at = None; }
            });
        });
    }

    fn handle_key_down(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        let key = ev.keystroke.key.as_str();
        if self.palette.open && self.palette_input.read(cx).is_composing() {
            return;
        }
        if let Some(name) = self.edit_hotkey {
            self.modifier_tap=None;
            self.capture_shortcut(name, ev, cx);
            cx.stop_propagation();
            return;
        }
        if self.workspace_slot.is_some() || self.dialog.is_some() {
            if key == "escape" {
                self.workspace_slot = None;
                self.confirm_save = false;
                self.dismiss_dialog(window, cx);
                cx.stop_propagation();
            } else if self.workspace_slot.is_some() {
                if let Ok(n @ 1..=9) = key.parse::<u8>() {
                    self.workspace_slot = Some(n);
                    self.confirm_save = false;
                    cx.notify();
                    cx.stop_propagation();
                }
            }
            return;
        }
        if self.page_state.language_menu && key == "escape" {
            self.page_state.language_menu = false;
            cx.notify();
            cx.stop_propagation();
            return;
        }
        let mods = ev.keystroke.modifiers;
        if !self.palette.open && mods.control && mods.shift && !mods.alt && !ev.is_held {
            match key {
                "k" => self.open_shortcuts(cx),
                "g" => self.open_guide(cx),
                "m" => self.open_modules(cx),
                "w" => self.launch(launch::Launch::Workspace, cx),
                _ => return,
            }
            cx.stop_propagation();
            return;
        }
        if handle_palette_shortcut(&mut self.palette, ev) {
            cx.stop_propagation();
            if !ev.is_held {
                if self.palette.open {
                    self.open_palette(window, cx);
                } else {
                    self.close_palette(window, cx);
                }
            }
            return;
        }
        if !self.palette.open {
            return;
        }
        match key {
            "escape" => self.close_palette(window, cx),
            "up" | "down" => {
                self.palette
                    .move_selection(if key == "up" { -1 } else { 1 });
                self.palette_scroll
                    .scroll_to_item(self.palette.selected_index, ScrollStrategy::Nearest);
                cx.notify();
            }
            "enter" if ev.is_held => {}
            _ => return,
        }
        cx.stop_propagation();
    }
}

impl CoopShellView {
    fn show_dialog(&mut self, dialog: ShellDialog, cx: &mut Context<Self>) {
        self.page_state.language_menu = false;
        self.edit_hotkey = None;
        self.dialog = Some(dialog);
        cx.notify();
    }

    pub(crate) fn open_shortcuts(&mut self, cx: &mut Context<Self>) {
        self.show_dialog(ShellDialog::Shortcuts, cx);
    }

    pub(crate) fn open_guide(&mut self, cx: &mut Context<Self>) {
        self.show_dialog(ShellDialog::Guide(0), cx);
    }

    pub(crate) fn open_modules(&mut self, cx: &mut Context<Self>) {
        self.show_dialog(ShellDialog::Modules, cx);
    }

    fn dismiss_dialog(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.stop_diagnosis();
        self.edit_hotkey = None;
        self.modifier_tap = None;
        self.dialog = None;
        self.focus_handle.focus(window, cx);
        cx.notify();
    }

    pub(crate) fn shortcut_label(&self, key: &str) -> String {
        if !self.is_tool_enabled(key) {
            return self.i18n.text("general.shortcutDisabled");
        }
        let actual = self.settings.shortcut_for(key);
        if !actual.is_empty() {
            return actual.join(" + ");
        }
        self.settings.intended_shortcut_for(key).join(" + ")
    }

    fn render_guide(&self, step: usize, t: &CoopThemeTokens, cx: &mut Context<Self>) -> gpui_kit::Div {
        let rtl = self.i18n.is_rtl();
        let Some(tool) = ["snip", "file_search", "clipboard"]
            .get(step)
            .and_then(|key| find_tool_by_key(key))
        else {
            return div().child(self.i18n.text("coop.shell.unavailable"));
        };
        let mut steps = div().flex().gap(px(8.)).when(rtl, |d| d.flex_row_reverse());
        for i in 0..3 {
            steps = steps.child(div().flex_1().h(px(4.)).rounded(px(2.)).bg(if i <= step { t.text_2 } else { t.tile }));
        }
        let next_text = if step == 2 { "coop.shell.done" } else { "coop.shell.next" };
        div()
            .flex().flex_col().gap(px(16.)).px(px(10.)).pb(px(8.))
            .child(steps)
            .child(
                div().flex().flex_col().gap(px(8.)).py(px(12.)).when(rtl, |d| d.text_right().items_end())
                    .child(
                        div().flex().items_center().gap(px(12.)).when(rtl, |d| d.flex_row_reverse())
                            .child(coop_icon(tool.fallback_icon_slug, 24.).text_color(t.text))
                            .child(div().text_card_title().child(localized_tool_name(tool, &self.i18n)))
                            .child(coop_keycap(self.shortcut_label(tool.key), t, false)),
                    )
                    .child(div().text_ui_regular().text_color(t.text_2).child(tool.description(&self.i18n))),
            )
            .child(
                div().flex().items_center().gap(px(8.)).when(rtl, |d| d.flex_row_reverse())
                    .child(
                        div().flex_1().text_caption_regular().text_color(t.text_2)
                            .font_family(crate::typography::cached_mono_font())
                            .font_features(crate::typography::tabular_num_features())
                            .child(format!("{} / 3", step + 1)),
                    )
                    .when(step == 0, |d| {
                        d.child(
                            coop_button("guide-skip", self.i18n.text("onboarding.skip"), None, ButtonKind::Ghost, t)
                                .on_click(cx.listener(|this, _, window, cx| this.dismiss_dialog(window, cx))),
                        )
                    })
                    .when(step > 0, |d| {
                        d.child(
                            coop_button("guide-previous", self.i18n.text("onboarding.prev"), None, ButtonKind::Secondary, t)
                                .on_click(cx.listener(move |this, _, _, cx| this.show_dialog(ShellDialog::Guide(step - 1), cx))),
                        )
                    })
                    .child(
                        coop_button("guide-next", self.i18n.text(next_text), None, ButtonKind::Primary, t)
                            .on_click(cx.listener(move |this, _, window, cx| {
                                if step == 2 { this.dismiss_dialog(window, cx); } else { this.show_dialog(ShellDialog::Guide(step + 1), cx); }
                            })),
                    ),
            )
    }

    fn render_shell_dialog(&self, dialog: ShellDialog, t: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let title = match dialog {
            ShellDialog::Conflicts => "hotkeyIssue.title",
            ShellDialog::Guide(_) => "coop.shell.guide",
            ShellDialog::Modules => "coop.shell.allTools",
            ShellDialog::Shortcuts => "coop.shell.shortcuts",
        };
        let body = match dialog {
            ShellDialog::Conflicts => self.render_conflict_details(t, cx).into_any_element(),
            ShellDialog::Guide(step) => self.render_guide(step, t, cx).into_any_element(),
            _ => self.render_tool_overview(dialog == ShellDialog::Modules, t, cx).into_any_element(),
        };
        let close = div()
            .id("dialog-close").focusable().tab_index(0).focus_visible(|s| s.bg(t.tile)).cursor_pointer()
            .flex().items_center().justify_center().size(px(34.)).rounded(px(t.radius_control))
            .hover(|s| s.bg(t.hover)).active(|s| s.bg(t.press))
            .on_click(cx.listener(|this, _, window, cx| this.dismiss_dialog(window, cx)))
            .child(coop_icon("act-close", 16.).text_color(t.text_2));
        div()
            .id("shell-dialog-scrim").absolute().inset_0().occlude()
            .flex().items_center().justify_center()
            .bg(hsla(0., 0., 0., if t.dark { 0.46 } else { 0.26 }))
            .on_mouse_down(MouseButton::Left, cx.listener(|this, _, window, cx| this.dismiss_dialog(window, cx)))
            .child(
                div()
                    .id("shell-dialog").occlude().tab_group()
                    .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                    .flex().flex_col().gap(px(12.))
                    .w(px(if matches!(dialog, ShellDialog::Guide(_)) { 440. } else { 540. }))
                    .p(px(16.)).bg(t.surface).rounded(px(t.radius_card)).shadow_lg().border_1().border_color(t.line)
                    .child(
                        div().flex().items_center().justify_between().when(rtl, |d| d.flex_row_reverse())
                            .child(div().px(px(10.)).text_card_title().child(if dialog == ShellDialog::Modules {
                                format!("{} · {}", self.i18n.text("nav.plugins"), TOOL_CATALOG.len())
                            } else {
                                self.i18n.text(title)
                            }))
                            .child(close),
                    )
                    .child(body),
            )
    }
}

// Paint only the two exposed edges when active and visible; throttle hover refreshes.
fn reveal_edge(
    tokens: &CoopThemeTokens,
    rtl: bool,
    edge_state: std::rc::Rc<std::cell::Cell<(bool, Option<Instant>)>>,
) -> impl IntoElement {
    use gpui_kit::{canvas, fill, point, size, Bounds, MouseMoveEvent};
    let tint = if tokens.dark { hsla(0., 0., 1., 0.24) } else { hsla(0., 0., 0., 0.12) };
    let corner = px(tokens.radius_card);
    canvas(
        |_, _, _| (),
        move |bounds, _, window, cx| {
            let active_win = window.is_window_active()
                && window.is_visible()
                && !crate::standby::is_hidden(window.window_handle().window_id(), cx);
            if !active_win {
                edge_state.set((false, None));
                return;
            }
            let mouse = window.mouse_position();
            let x = if rtl { bounds.right() - px(1.) } else { bounds.left() };
            let y = bounds.top();
            let near = move |p: gpui_kit::Point<gpui_kit::Pixels>| (p.x - x).abs() < px(140.) || (p.y - y).abs() < px(140.);
            let active_now = near(mouse);
            let (_, prev_at) = edge_state.get();
            edge_state.set((active_now, prev_at));
            let tracked = edge_state.clone();
            window.on_mouse_event(move |event: &MouseMoveEvent, phase, window, cx| {
                if !phase.bubble() { return; }
                let ok = window.is_window_active()
                    && window.is_visible()
                    && !crate::standby::is_hidden(window.window_handle().window_id(), cx);
                let (was_active, last_at) = tracked.get();
                if !ok {
                    if was_active { tracked.set((false, None)); }
                    return;
                }
                let next_active = near(event.position);
                if (!was_active && !next_active) || mouse == event.position {
                    tracked.set((next_active, last_at));
                    return;
                }
                let now = Instant::now();
                if next_active && was_active && last_at.is_some_and(|t| now.saturating_duration_since(t) < std::time::Duration::from_millis(16)) {
                    return;
                }
                tracked.set((next_active, Some(now)));
                window.refresh();
            });
            if !active_now { return; }
            for horizontal in [true, false] {
                let (center, perpendicular, start, end) = if horizontal {
                    (mouse.x, mouse.y - y, bounds.left() + corner, bounds.right() - corner)
                } else {
                    (mouse.y, mouse.x - x, bounds.top() + corner, bounds.bottom())
                };
                if perpendicular.abs() >= px(140.) { continue; }
                let mut at = (center - px(140.)).max(start);
                let stop = (center + px(140.)).min(end);
                while at < stop {
                    let span = (stop - at).min(px(4.));
                    let distance = f32::from(at - center).hypot(f32::from(perpendicular));
                    let opacity = (1. - distance / 140.).max(0.).powi(2);
                    let strip = if horizontal {
                        Bounds::new(point(at, y), size(span, px(1.)))
                    } else {
                        Bounds::new(point(x, at), size(px(1.), span))
                    };
                    window.paint_quad(fill(strip, tint.opacity(opacity)));
                    at += span;
                }
            }
        },
    )
    .absolute()
    .inset_0()
    .size_full()
}

impl Focusable for CoopShellView {
    fn focus_handle(&self, _cx: &App) -> FocusHandle {
        self.focus_handle.clone()
    }
}

impl Render for CoopShellView {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let tokens = self.tokens();
        let rtl = self.i18n.is_rtl();
        if self
            .memory_sampled_at
            .is_none_or(|last| last.elapsed() >= std::time::Duration::from_millis(250))
        {
            self.sample_memory();
        }
        let active_page = match self.active_route {
            ShellRoute::Home => self
                .render_home_page(&tokens, window, cx)
                .into_any_element(),
            ShellRoute::Module(m) => self
                .render_module_page(m, &tokens, window, cx)
                .into_any_element(),
            ShellRoute::Settings => self
                .render_settings_page(&tokens, window, cx)
                .into_any_element(),
        };

        let content_shell = div()
            .relative()
            .flex()
            .flex_col()
            .flex_1()
            .min_w_0()
            .h_full()
            .overflow_hidden()
            .when(!rtl, |el| {
                el.rounded_tl(px(tokens.radius_card)).border_l_1()
            })
            .when(rtl, |el| el.rounded_tr(px(tokens.radius_card)).border_r_1())
            .bg(tokens.bg)
            .border_t_1()
            .border_color(tokens.line)
            .when(self.has_hotkey_conflicts() && !self.issues.dismissed, |el| {
                el.child(self.render_conflict_banner(&tokens, cx).mb(px(12.)))
            })
            .when(self.active_route != ShellRoute::Settings, |el| {
                match self.status {
                    ShellStatus { key, ok: false } => el.child(
                        div()
                            .id("shell-action-error")
                            .cursor_pointer()
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.status_key(true, "coop.shell.ready");
                                cx.notify();
                            }))
                            .flex_shrink_0()
                            .px(px(28.))
                            .py(px(6.))
                            .bg(tokens.tile)
                            .text_color(tokens.text)
                            .child(self.i18n.text(key)),
                    ),
                    _ => el,
                }
            })
            .px(px(40.))
            .py(px(32.))
            .child(active_page)
            .child(reveal_edge(&tokens, rtl, self.edge_state.clone()));

        div()
            .id("coop-shell-root")
            .track_focus(&self.focus_handle)
            .on_mouse_move(cx.listener(|this, ev: &gpui_kit::MouseMoveEvent, _, cx| {
                this.update_keycast_slider_drag(ev, cx);
            }))
            .on_mouse_up(
                MouseButton::Left,
                cx.listener(|this, _, _, cx| this.finish_keycast_slider_drag(cx)),
            )
            .on_mouse_up_out(
                MouseButton::Left,
                cx.listener(|this, _, _, cx| this.finish_keycast_slider_drag(cx)),
            )
            .on_modifiers_changed(cx.listener(|this, ev: &gpui_kit::ModifiersChangedEvent, _, cx| {
                let Some(name) = this.edit_hotkey else { return; };
                let m = ev.modifiers;
                let label = match (m.control,m.alt,m.shift,m.platform) {
                    (true,false,false,false) => "Ctrl",
                    (false,true,false,false) => "Alt",
                    (false,false,true,false) => "Shift",
                    (false,false,false,true) => "Win",
                    (false,false,false,false) => return,
                    _ => { this.modifier_tap=None; return; }
                };
                if this.modifier_tap.is_some_and(|(last,at)| last==label && at.elapsed().as_millis()<=350) {
                    this.modifier_tap=None;
                    if this.persist_edit(cx, |s| {
                        s.set_shortcut(name,vec![label.into(),label.into()]);
                        s.enabled_tools.insert(name.into(),true);
                    }) { this.edit_hotkey=None; }
                } else { this.modifier_tap=Some((label,Instant::now())); }
            }))
            .capture_key_down(cx.listener(Self::handle_key_down))
            .relative()
            .flex()
            .flex_col()
            .size_full()
            .overflow_hidden()
            .bg(tokens.mica)
            .text_color(tokens.text)
            .child(self.render_titlebar(&tokens, window.is_maximized(), cx))
            .child(
                div()
                    .flex()
                    .when(rtl, |el| el.flex_row_reverse())
                    .when(!rtl, |el| el.flex_row())
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .child(self.render_sidebar(&tokens, cx))
                    .child(content_shell),
            )
            .child(crate::primitives::paper_grain(&tokens))
            .when_some(self.dialog, |el, dialog| {
                el.child(self.render_shell_dialog(dialog, &tokens, cx))
            })
            .when(self.palette.open, |el| {
                el.child(self.render_command_palette(&tokens, cx))
            })
            .when_some(self.workspace_slot, |el, slot| {
                el.child(self.workspace_picker(slot, &tokens, cx))
            })
    }
}

#[cfg(test)]
#[path = "shell_view_tests.rs"]
mod shell_view_tests;
