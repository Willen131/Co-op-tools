// Purpose: GPUI Global bridge for central popup dismissal, group focus, and single-flight routing.
// Entry: install_window_observer, on_window_revealed, on_window_hidden, route_surface_show.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/focus_dismiss_gpui.rs.
// Ownership: Owns FocusDismissGlobal, WindowActivationRelay entities, and on-demand watcher handle.
// Thread: UI-Thread only; never performs nested App::update inside callbacks.
// Failure: Missing window/global degrades to safe no-op without panicking.

use std::any::TypeId;
use std::collections::HashMap;
use std::time::{Duration, Instant};

use gpui_kit::{App, AppContext as _, Entity, Global, Subscription, Window, WindowId};

use super::win32_watch::{
    live_foreground_hwnd, root_hwnd_at_point, window_rect, NoActivateWatcher, WatchEvent,
    WatchQueue,
};
use super::{
    dismiss_group_for, DismissGroup, DismissTracker, RouteDecision, SettleOutcome, SurfaceRouter,
    ACTIVATE_SETTLE_MS, GROUP_TRANSITION_GRACE_MS,
};
use crate::views::{AuxiliarySurfaceKind, SharedShellContext};

struct WindowActivationRelay {
    _sub: Subscription,
}

type PreDismissHook = std::rc::Rc<dyn Fn(&mut App) + 'static>;

struct FocusDismissGlobal {
    epoch: Instant,
    tracker: DismissTracker,
    router: SurfaceRouter,
    pending_ctx: HashMap<AuxiliarySurfaceKind, SharedShellContext>,
    relays: HashMap<WindowId, Entity<WindowActivationRelay>>,
    dismiss_hooks: HashMap<WindowId, PreDismissHook>,
    watcher: Option<NoActivateWatcher>,
    watch_queue: WatchQueue,
    watch_task_running: bool,
}

impl Default for FocusDismissGlobal {
    fn default() -> Self {
        Self {
            epoch: Instant::now(),
            tracker: DismissTracker::default(),
            router: SurfaceRouter::default(),
            pending_ctx: HashMap::new(),
            relays: HashMap::new(),
            dismiss_hooks: HashMap::new(),
            watcher: None,
            watch_queue: WatchQueue::default(),
            watch_task_running: false,
        }
    }
}

impl Global for FocusDismissGlobal {}

fn ensure_global(cx: &mut App) -> &mut FocusDismissGlobal {
    if !cx.has_global::<FocusDismissGlobal>() {
        cx.set_global(FocusDismissGlobal::default());
    }
    cx.global_mut::<FocusDismissGlobal>()
}

fn try_global_mut(cx: &mut App) -> Option<&mut FocusDismissGlobal> {
    if cx.has_global::<FocusDismissGlobal>() {
        Some(cx.global_mut::<FocusDismissGlobal>())
    } else {
        None
    }
}

fn now_ms(state: &FocusDismissGlobal) -> u64 {
    state.epoch.elapsed().as_millis() as u64
}

fn detect_surface_kind(window_id: WindowId, cx: &App) -> Option<AuxiliarySurfaceKind> {
    let handle = cx.windows().into_iter().find(|h| h.window_id() == window_id)?;
    let entity_type = handle
        .read::<gpui_kit::base::Root, _, _>(cx, |root, cx| root.read(cx).view().entity_type())
        .ok()?;
    let candidates = [
        (TypeId::of::<crate::views::search::OmniSearchView>(), AuxiliarySurfaceKind::OmniSearch),
        (TypeId::of::<crate::views::quicklook::QuickLookView>(), AuxiliarySurfaceKind::QuickLook),
        (TypeId::of::<crate::views::tray::TrayBentoView>(), AuxiliarySurfaceKind::TrayBento),
        (TypeId::of::<crate::views::superpanel::SuperPanelView>(), AuxiliarySurfaceKind::SuperPanel),
        (TypeId::of::<crate::views::clipboard::ClipboardDrawerView>(), AuxiliarySurfaceKind::ClipboardDrawer),
        (TypeId::of::<crate::views::ocr::OcrView>(), AuxiliarySurfaceKind::Ocr),
        (TypeId::of::<crate::views::todo::TodoWindowView>(), AuxiliarySurfaceKind::TodoWindow),
        (TypeId::of::<crate::views::translator::TranslatorWindowView>(), AuxiliarySurfaceKind::TranslatorWindow),
    ];
    candidates.into_iter().find_map(|(ty, kind)| (ty == entity_type).then_some(kind))
}

fn ensure_attached(window_id: WindowId, cx: &mut App) {
    let already = cx
        .try_global::<FocusDismissGlobal>()
        .is_some_and(|g| g.tracker.is_registered(window_id.as_u64()));
    let hwnd = crate::standby::hwnd_of(window_id, cx).map(|h| h.0 as isize);
    if already {
        if let Some(g) = try_global_mut(cx) {
            g.tracker.update_hwnd(window_id.as_u64(), hwnd);
        }
        return;
    }
    let Some(kind) = detect_surface_kind(window_id, cx) else {
        return;
    };
    let visible = !crate::standby::is_hidden(window_id, cx);
    let g = ensure_global(cx);
    let now = now_ms(g);
    g.tracker.register(window_id.as_u64(), kind, hwnd, visible, now);
    if visible && dismiss_group_for(kind) == Some(DismissGroup::Clipboard) {
        g.tracker
            .set_initial_foreground(DismissGroup::Clipboard, live_foreground_hwnd());
    }
    sync_noactivate_watcher(cx);
}

pub fn install_window_observer(window: &mut Window, cx: &mut App) {
    let id = window.window_handle().window_id();
    let relay = cx.new(|cx| {
        let _sub = cx.observe_window_activation(window, move |_this, window, cx| {
            let active = window.is_window_active();
            let win_id = window.window_handle().window_id();
            cx.defer(move |cx| handle_window_activation(win_id, active, cx));
        });
        WindowActivationRelay { _sub }
    });
    ensure_global(cx).relays.insert(id, relay);
    // Probe the root only after GPUI has restored the window to its slot.
    // A missing tracker entry is normal for Home, OCR and Todo. Never retry
    // the probe from reveal, pin or activation callbacks borrowing a window.
    App::defer(cx, move |cx| ensure_attached(id, cx));
}

pub fn on_window_revealed(window_id: WindowId, hwnd: Option<isize>, cx: &mut App) {
    let scheduled = {
        let g = ensure_global(cx);
        let now = now_ms(g);
        let raw_id = window_id.as_u64();
        if !g.tracker.is_registered(raw_id) {
            return;
        }
        g.tracker.update_hwnd(raw_id, hwnd);
        let scheduled = g.tracker.mark_visible(raw_id, true, now);
        if g.tracker.surface_group(raw_id) == Some(DismissGroup::Clipboard)
            && g.tracker.needs_noactivate_watcher()
        {
            g.tracker
                .set_initial_foreground(DismissGroup::Clipboard, live_foreground_hwnd());
        }
        scheduled
    };
    sync_noactivate_watcher(cx);
    if let Some((group, gen)) = scheduled {
        schedule_group_settle(group, gen, GROUP_TRANSITION_GRACE_MS, cx);
    }
}

pub fn on_window_hidden(window_id: WindowId, cx: &mut App) {
    let scheduled = if let Some(g) = try_global_mut(cx) {
        let now = now_ms(g);
        g.tracker.mark_visible(window_id.as_u64(), false, now)
    } else {
        None
    };
    sync_noactivate_watcher(cx);
    if let Some((group, gen)) = scheduled {
        schedule_group_settle(group, gen, ACTIVATE_SETTLE_MS, cx);
    }
}

pub fn on_window_closed(window_id: WindowId, cx: &mut App) {
    let scheduled = if let Some(g) = try_global_mut(cx) {
        let now = now_ms(g);
        let scheduled = g.tracker.unregister(window_id.as_u64(), now);
        g.relays.remove(&window_id);
        g.dismiss_hooks.remove(&window_id);
        scheduled
    } else {
        None
    };
    sync_noactivate_watcher(cx);
    if let Some((group, gen)) = scheduled {
        schedule_group_settle(group, gen, ACTIVATE_SETTLE_MS, cx);
    }
}

pub fn set_surface_pinned(window_id: WindowId, pinned: bool, cx: &mut App) {
    let g = ensure_global(cx);
    let now = now_ms(g);
    g.tracker.set_pinned(window_id.as_u64(), pinned, now);
    if !pinned && g.tracker.needs_noactivate_watcher() {
        g.tracker
            .set_initial_foreground(DismissGroup::Clipboard, live_foreground_hwnd());
    }
    sync_noactivate_watcher(cx);
}

pub fn register_dismiss_hook(window_id: WindowId, hook: impl Fn(&mut App) + 'static, cx: &mut App) {
    ensure_global(cx)
        .dismiss_hooks
        .insert(window_id, std::rc::Rc::new(hook));
}

pub fn begin_surface_opening(kind: AuxiliarySurfaceKind, cx: &mut App) {
    let g = ensure_global(cx);
    let now = now_ms(g);
    g.tracker.begin_opening(kind, now);
}

pub fn end_surface_opening(kind: AuxiliarySurfaceKind, cx: &mut App) {
    let scheduled = {
        let g = ensure_global(cx);
        let now = now_ms(g);
        g.tracker.end_opening(kind, now)
    };
    if let Some((group, gen, delay_ms)) = scheduled {
        schedule_group_settle(group, gen, delay_ms, cx);
    }
}

pub fn notify_group_transition(kind: AuxiliarySurfaceKind, cx: &mut App) {
    let Some(group) = dismiss_group_for(kind) else {
        return;
    };
    let g = ensure_global(cx);
    let now = now_ms(g);
    g.tracker.note_group_transition(group, now);
}

pub fn dismiss_surface_group(group: DismissGroup, cx: &mut App) {
    let ids = cx
        .try_global::<FocusDismissGlobal>()
        .map(|g| g.tracker.visible_in_group(group))
        .unwrap_or_default();
    if !ids.is_empty() {
        App::defer(cx, move |cx| dismiss_windows(ids, cx));
    }
}

fn schedule_group_settle(group: DismissGroup, gen: u64, initial_delay_ms: u64, cx: &mut App) {
    cx.spawn(async move |cx| {
        let mut wait_ms = initial_delay_ms.max(1);
        for _ in 0..2 {
            cx.background_executor()
                .timer(Duration::from_millis(wait_ms))
                .await;
            let next_wait = cx.update(|cx| {
                let live_fg = live_foreground_hwnd();
                let gpui_active = cx.active_window().map(|h| h.window_id().as_u64());
                let outcome = if let Some(g) = try_global_mut(cx) {
                    let now = now_ms(g);
                    g.tracker
                        .evaluate_group_settle_outcome(group, gen, live_fg, gpui_active, now)
                } else {
                    SettleOutcome::NoAction
                };
                match outcome {
                    SettleOutcome::Dismiss(ids) => {
                        dismiss_windows(ids, cx);
                        None
                    }
                    SettleOutcome::RetryAfter(rem) => {
                        Some(rem.clamp(1, GROUP_TRANSITION_GRACE_MS))
                    }
                    SettleOutcome::WaitForOpen | SettleOutcome::NoAction => None,
                }
            });
            match next_wait {
                Some(ms) => wait_ms = ms,
                None => break,
            }
        }
    })
    .detach();
}

fn handle_window_activation(window_id: WindowId, active: bool, cx: &mut App) {
    let scheduled = {
        let g = ensure_global(cx);
        let now = now_ms(g);
        g.tracker.on_activation_changed(window_id.as_u64(), active, now)
    };
    if let Some((group, gen)) = scheduled {
        schedule_group_settle(group, gen, ACTIVATE_SETTLE_MS, cx);
    }
}

fn sync_noactivate_watcher(cx: &mut App) {
    let Some(g) = try_global_mut(cx) else {
        return;
    };
    let needed = g.tracker.needs_noactivate_watcher();
    if !needed {
        if let Some(watcher) = &g.watcher {
            watcher.set_queue(None);
        }
        g.watch_queue.clear();
        return;
    }
    if g.watcher.is_none() {
        g.watcher = NoActivateWatcher::new();
    }
    if let Some(watcher) = &g.watcher {
        watcher.set_queue(Some(g.watch_queue.clone()));
    }
    if g.watch_task_running {
        return;
    }
    g.watch_task_running = true;
    let queue = g.watch_queue.clone();
    cx.spawn(async move |cx| {
        loop {
            let ev = queue.next().await;
            let (immediate_hwnds, keep_going) = cx.update(|cx| {
                let ids = if let Some(g) = try_global_mut(cx) {
                    if g.tracker.needs_noactivate_watcher() {
                        let now = now_ms(g);
                        match ev {
                            WatchEvent::MouseDown(pt) => {
                                let hit = root_hwnd_at_point(pt);
                                g.tracker.evaluate_outside_click(pt, hit, window_rect, now)
                            }
                            WatchEvent::Foreground(fg) => {
                                g.tracker.evaluate_foreground_switch(fg, now)
                            }
                        }
                    } else {
                        Vec::new()
                    }
                } else {
                    Vec::new()
                };
                let immediate = if !ids.is_empty() {
                    dismiss_windows_immediate(ids, cx)
                } else {
                    Vec::new()
                };
                let keep = cx
                    .try_global::<FocusDismissGlobal>()
                    .is_some_and(|g| g.tracker.needs_noactivate_watcher());
                (immediate, keep)
            });
            if !immediate_hwnds.is_empty() {
                crate::standby::native_hide(&immediate_hwnds);
            }
            if !keep_going {
                let _ = cx.update(|cx| {
                    if let Some(g) = try_global_mut(cx) {
                        g.watch_task_running = false;
                    }
                });
                break;
            }
        }
    })
    .detach();
}

fn dismiss_windows_immediate(
    ids: Vec<u64>,
    cx: &mut App,
) -> Vec<windows::Win32::Foundation::HWND> {
    let mut immediate = Vec::new();
    for raw_id in ids {
        let wid = WindowId::from(raw_id);
        let hook = cx
            .try_global::<FocusDismissGlobal>()
            .and_then(|g| g.dismiss_hooks.get(&wid).cloned());
        if let Some(hook) = hook {
            hook(cx);
        }
        if let Some(g) = try_global_mut(cx) {
            g.tracker.mark_dismissed(raw_id);
        }
        if let Some(hwnd) = crate::standby::hide_immediate_hwnd(wid, cx) {
            immediate.push(hwnd);
        } else if let Some(handle) = cx.windows().into_iter().find(|h| h.window_id() == wid) {
            let _ = handle.update(cx, |_, window, cx| {
                crate::standby::dismiss(window, cx);
            });
        }
    }
    sync_noactivate_watcher(cx);
    immediate
}

fn dismiss_windows(ids: Vec<u64>, cx: &mut App) {
    for raw_id in ids {
        let wid = WindowId::from(raw_id);
        let hook = cx
            .try_global::<FocusDismissGlobal>()
            .and_then(|g| g.dismiss_hooks.get(&wid).cloned());
        if let Some(hook) = hook {
            hook(cx);
        }
        if let Some(g) = try_global_mut(cx) {
            g.tracker.mark_dismissed(raw_id);
        }
        if let Some(handle) = cx.windows().into_iter().find(|h| h.window_id() == wid) {
            let _ = handle.update(cx, |_, window, cx| {
                crate::standby::dismiss(window, cx);
            });
        }
    }
    sync_noactivate_watcher(cx);
}

pub fn route_surface_show(kind: AuxiliarySurfaceKind, ctx: SharedShellContext, cx: &mut App) {
    let decision = {
        let g = ensure_global(cx);
        let decision = g.router.request(kind, ctx.prewarming);
        if decision == RouteDecision::Coalesced && !ctx.prewarming {
            g.pending_ctx.insert(kind, ctx.clone());
        }
        decision
    };
    if decision == RouteDecision::Coalesced {
        return;
    }
    App::defer(cx, move |cx| dispatch_routed_surface(kind, ctx, cx));
}

fn dispatch_routed_surface(kind: AuxiliarySurfaceKind, ctx: SharedShellContext, cx: &mut App) {
    if !ctx.prewarming {
        notify_group_transition(kind, cx);
    }
    kind.open_direct(ctx, cx);
    App::defer(cx, move |cx| {
        let next = if let Some(g) = try_global_mut(cx) {
            let replay = g.router.finish(kind);
            if replay.is_some() {
                g.pending_ctx.remove(&kind)
            } else {
                g.pending_ctx.remove(&kind);
                None
            }
        } else {
            None
        };
        if let Some(next_ctx) = next {
            dispatch_routed_surface(kind, next_ctx, cx);
        }
    });
}
