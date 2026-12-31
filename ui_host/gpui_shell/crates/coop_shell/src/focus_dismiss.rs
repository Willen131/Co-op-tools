// Purpose: Central event-driven focus-loss/click-outside dismissal and single-flight surface routing.
// Entry: DismissGroup, DismissTracker, SurfaceRouter, plus GPUI/Win32 bridge helpers.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/focus_dismiss.rs (N-01 lifecycle).
// Ownership: Central coordinator for popup dismissal, Search+QuickLook group, and warm restore.
// Thread: UI-thread GPUI callbacks; one blocking worker installs hooks only for unpinned no-activate.
// Failure: Never spawns idle polling loops or nested GPUI App::update calls.

#[path = "focus_dismiss_gpui.rs"]
mod gpui_bridge;
#[path = "focus_dismiss_win32.rs"]
mod win32_watch;

use std::collections::HashMap;

use crate::views::AuxiliarySurfaceKind;

pub use gpui_bridge::{
    begin_surface_opening, dismiss_surface_group, end_surface_opening, install_window_observer,
    notify_group_transition, on_window_closed, on_window_hidden, on_window_revealed,
    register_dismiss_hook, route_surface_show, set_surface_pinned,
};

pub const ACTIVATE_SETTLE_MS: u64 = 10;
#[cfg(test)]
pub const DISMISS_BUDGET_MS: u64 = 20;
pub const GROUP_TRANSITION_GRACE_MS: u64 = 18;
pub const NOACTIVATE_REVEAL_GRACE_MS: u64 = 0;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum DismissGroup {
    SearchQuickLook,
    Tray,
    SuperPanel,
    Clipboard,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DismissTriggerMode {
    WindowActivation,
    NoActivateOutsideClick,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PointI32 {
    pub x: i32,
    pub y: i32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RectI32 {
    pub left: i32,
    pub top: i32,
    pub right: i32,
    pub bottom: i32,
}

impl RectI32 {
    pub fn contains(self, pt: PointI32) -> bool {
        pt.x >= self.left && pt.x < self.right && pt.y >= self.top && pt.y < self.bottom
    }
}

pub fn dismiss_group_for(kind: AuxiliarySurfaceKind) -> Option<DismissGroup> {
    match kind {
        AuxiliarySurfaceKind::OmniSearch | AuxiliarySurfaceKind::QuickLook => {
            Some(DismissGroup::SearchQuickLook)
        }
        AuxiliarySurfaceKind::TrayBento => Some(DismissGroup::Tray),
        AuxiliarySurfaceKind::SuperPanel => Some(DismissGroup::SuperPanel),
        AuxiliarySurfaceKind::ClipboardDrawer => Some(DismissGroup::Clipboard),
        AuxiliarySurfaceKind::Ocr
        | AuxiliarySurfaceKind::TodoWindow
        | AuxiliarySurfaceKind::TranslatorWindow => None,
    }
}

pub fn trigger_mode_for(group: DismissGroup) -> DismissTriggerMode {
    match group {
        DismissGroup::Clipboard => DismissTriggerMode::NoActivateOutsideClick,
        DismissGroup::SearchQuickLook | DismissGroup::Tray | DismissGroup::SuperPanel => {
            DismissTriggerMode::WindowActivation
        }
    }
}

pub fn needs_native_show_on_reveal(
    activate: bool,
    was_hidden: bool,
    initial_placement: bool,
    native_visible: bool,
    is_iconic: bool,
) -> bool {
    let _ = was_hidden;
    activate && !initial_placement && !native_visible && !is_iconic
}

#[derive(Debug, Clone)]
pub struct TrackedSurface {
    pub window_id: u64,
    pub kind: AuxiliarySurfaceKind,
    pub group: DismissGroup,
    pub mode: DismissTriggerMode,
    pub hwnd: Option<isize>,
    pub visible: bool,
    pub active: bool,
    pub pinned: bool,
    pub revealed_at_ms: u64,
    pub dismiss_in_flight: bool,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SettleOutcome {
    NoAction,
    WaitForOpen,
    RetryAfter(u64),
    Dismiss(Vec<u64>),
}

#[derive(Debug, Default, Clone)]
struct GroupState {
    opening_count: usize,
    transition_until_ms: u64,
    settle_gen: u64,
    pending_blur: bool,
    deactivated_window: Option<u64>,
    initial_foreground_hwnd: Option<isize>,
}

#[derive(Debug, Default)]
pub struct DismissTracker {
    surfaces: HashMap<u64, TrackedSurface>,
    groups: HashMap<DismissGroup, GroupState>,
}

impl DismissTracker {
    pub fn register(
        &mut self,
        window_id: u64,
        kind: AuxiliarySurfaceKind,
        hwnd: Option<isize>,
        visible: bool,
        now_ms: u64,
    ) {
        let Some(group) = dismiss_group_for(kind) else {
            return;
        };
        let mode = trigger_mode_for(group);
        let entry = self.surfaces.entry(window_id).or_insert(TrackedSurface {
            window_id,
            kind,
            group,
            mode,
            hwnd,
            visible,
            active: false,
            pinned: false,
            revealed_at_ms: if visible { now_ms } else { 0 },
            dismiss_in_flight: false,
        });
        entry.kind = kind;
        entry.group = group;
        entry.mode = mode;
        if hwnd.is_some() {
            entry.hwnd = hwnd;
        }
        entry.visible = visible;
        if visible {
            entry.revealed_at_ms = now_ms;
            entry.dismiss_in_flight = false;
        }
    }

    pub fn unregister(&mut self, window_id: u64, now_ms: u64) -> Option<(DismissGroup, u64)> {
        let removed = self.surfaces.remove(&window_id)?;
        if removed.visible {
            self.schedule_orphan_sibling_settle(removed.group, now_ms)
        } else {
            None
        }
    }

    pub fn surface_group(&self, window_id: u64) -> Option<DismissGroup> {
        self.surfaces.get(&window_id).map(|s| s.group)
    }

    pub fn update_hwnd(&mut self, window_id: u64, hwnd: Option<isize>) {
        if let (Some(h), Some(entry)) = (hwnd, self.surfaces.get_mut(&window_id)) {
            entry.hwnd = Some(h);
        }
    }

    pub fn is_registered(&self, window_id: u64) -> bool {
        self.surfaces.contains_key(&window_id)
    }

    fn schedule_orphan_sibling_settle(
        &mut self,
        group: DismissGroup,
        now_ms: u64,
    ) -> Option<(DismissGroup, u64)> {
        if trigger_mode_for(group) != DismissTriggerMode::WindowActivation {
            return None;
        }
        let mut has_visible_unpinned = false;
        let mut any_active = false;
        for s in self.surfaces.values() {
            if s.group == group && s.visible {
                if s.active {
                    any_active = true;
                }
                if !s.pinned && !s.dismiss_in_flight {
                    has_visible_unpinned = true;
                }
            }
        }
        if !has_visible_unpinned || any_active {
            return None;
        }
        let gs = self.groups.entry(group).or_default();
        gs.settle_gen = gs.settle_gen.wrapping_add(1);
        gs.transition_until_ms = gs
            .transition_until_ms
            .max(now_ms.saturating_add(ACTIVATE_SETTLE_MS));
        gs.pending_blur = true;
        gs.deactivated_window = None;
        Some((group, gs.settle_gen))
    }

    pub fn mark_visible(
        &mut self,
        window_id: u64,
        visible: bool,
        now_ms: u64,
    ) -> Option<(DismissGroup, u64)> {
        let Some(entry) = self.surfaces.get_mut(&window_id) else {
            return None;
        };
        let was_visible = entry.visible;
        let group = entry.group;
        let mode = entry.mode;
        entry.visible = visible;
        if visible {
            entry.revealed_at_ms = now_ms;
            entry.dismiss_in_flight = false;
            let gs = self.groups.entry(group).or_default();
            gs.settle_gen = gs.settle_gen.wrapping_add(1);
            gs.transition_until_ms = now_ms.saturating_add(GROUP_TRANSITION_GRACE_MS);
            if mode == DismissTriggerMode::WindowActivation
                && gs.pending_blur
                && gs.opening_count == 0
            {
                return Some((group, gs.settle_gen));
            }
            None
        } else {
            entry.active = false;
            entry.dismiss_in_flight = false;
            if was_visible {
                self.schedule_orphan_sibling_settle(group, now_ms)
            } else {
                None
            }
        }
    }

    pub fn set_pinned(&mut self, window_id: u64, pinned: bool, now_ms: u64) {
        if let Some(entry) = self.surfaces.get_mut(&window_id) {
            entry.pinned = pinned;
            if !pinned && entry.visible {
                entry.revealed_at_ms = now_ms;
            }
        }
    }

    pub fn set_initial_foreground(&mut self, group: DismissGroup, hwnd: Option<isize>) {
        self.groups.entry(group).or_default().initial_foreground_hwnd = hwnd;
    }

    pub fn begin_opening(&mut self, kind: AuxiliarySurfaceKind, now_ms: u64) {
        let Some(group) = dismiss_group_for(kind) else {
            return;
        };
        let gs = self.groups.entry(group).or_default();
        gs.opening_count = gs.opening_count.saturating_add(1);
        gs.transition_until_ms = now_ms.saturating_add(GROUP_TRANSITION_GRACE_MS);
    }

    pub fn end_opening(
        &mut self,
        kind: AuxiliarySurfaceKind,
        now_ms: u64,
    ) -> Option<(DismissGroup, u64, u64)> {
        let group = dismiss_group_for(kind)?;
        let gs = self.groups.entry(group).or_default();
        gs.opening_count = gs.opening_count.saturating_sub(1);
        gs.transition_until_ms = now_ms.saturating_add(ACTIVATE_SETTLE_MS);
        // Revealing a sibling can invalidate the blur timer before it reaches WaitForOpen.
        if gs.opening_count == 0 && gs.pending_blur {
            gs.settle_gen = gs.settle_gen.wrapping_add(1);
            return Some((group, gs.settle_gen, ACTIVATE_SETTLE_MS));
        }
        None
    }

    pub fn note_group_transition(&mut self, group: DismissGroup, now_ms: u64) {
        let gs = self.groups.entry(group).or_default();
        gs.settle_gen = gs.settle_gen.wrapping_add(1);
        gs.transition_until_ms = now_ms.saturating_add(GROUP_TRANSITION_GRACE_MS);
    }
}

impl DismissTracker {
    pub fn on_activation_changed(
        &mut self,
        window_id: u64,
        active: bool,
        now_ms: u64,
    ) -> Option<(DismissGroup, u64)> {
        let group = {
            let entry = self.surfaces.get(&window_id)?;
            if entry.mode != DismissTriggerMode::WindowActivation || !entry.visible || entry.pinned {
                return None;
            }
            entry.group
        };
        if active {
            for s in self.surfaces.values_mut() {
                s.active = s.window_id == window_id;
            }
        } else if let Some(entry) = self.surfaces.get_mut(&window_id) {
            entry.active = false;
        }
        let gs = self.groups.entry(group).or_default();
        gs.settle_gen = gs.settle_gen.wrapping_add(1);
        if active {
            gs.transition_until_ms = 0;
            gs.pending_blur = false;
            gs.deactivated_window = None;
            let _ = now_ms;
            None
        } else {
            gs.pending_blur = true;
            gs.deactivated_window = Some(window_id);
            Some((group, gs.settle_gen))
        }
    }

    pub fn evaluate_group_settle_outcome(
        &mut self,
        group: DismissGroup,
        gen: u64,
        live_foreground_hwnd: Option<isize>,
        gpui_active_window_id: Option<u64>,
        now_ms: u64,
    ) -> SettleOutcome {
        let deactivated = {
            let Some(gs) = self.groups.get_mut(&group) else {
                return SettleOutcome::NoAction;
            };
            if gs.settle_gen != gen {
                return SettleOutcome::NoAction;
            }
            if gs.opening_count > 0 {
                return SettleOutcome::WaitForOpen;
            }
            if now_ms < gs.transition_until_ms {
                return SettleOutcome::RetryAfter(gs.transition_until_ms - now_ms);
            }
            gs.pending_blur = false;
            gs.deactivated_window.take()
        };
        // GetActiveWindow and GetForegroundWindow can still name the HWND that sent
        // WA_INACTIVE. Only a sibling can rescue this generation. A real reactivation
        // already invalidates it in on_activation_changed.
        let any_active_in_group = self.surfaces.values().any(|s| {
            s.group == group
                && s.visible
                && deactivated != Some(s.window_id)
                && (gpui_active_window_id == Some(s.window_id)
                    || (live_foreground_hwnd.is_some() && s.hwnd == live_foreground_hwnd))
        });
        if any_active_in_group {
            return SettleOutcome::NoAction;
        }
        let mut to_dismiss = Vec::new();
        for s in self.surfaces.values_mut() {
            if s.group == group && s.visible && !s.pinned && !s.dismiss_in_flight {
                s.active = false;
                s.dismiss_in_flight = true;
                to_dismiss.push(s.window_id);
            }
        }
        if to_dismiss.is_empty() {
            SettleOutcome::NoAction
        } else {
            SettleOutcome::Dismiss(to_dismiss)
        }
    }

    #[cfg(test)]
    pub fn evaluate_group_settle(
        &mut self,
        group: DismissGroup,
        gen: u64,
        live_foreground_hwnd: Option<isize>,
        gpui_active_window_id: Option<u64>,
        now_ms: u64,
    ) -> Vec<u64> {
        match self.evaluate_group_settle_outcome(
            group,
            gen,
            live_foreground_hwnd,
            gpui_active_window_id,
            now_ms,
        ) {
            SettleOutcome::Dismiss(ids) => ids,
            _ => Vec::new(),
        }
    }

    pub fn evaluate_outside_click(
        &mut self,
        click_pt: PointI32,
        hit_root_hwnd: Option<isize>,
        rect_lookup: impl Fn(isize) -> Option<RectI32>,
        _now_ms: u64,
    ) -> Vec<u64> {
        let mut active_groups: std::collections::HashSet<DismissGroup> =
            std::collections::HashSet::new();
        let mut rescued_groups: std::collections::HashSet<DismissGroup> =
            std::collections::HashSet::new();
        for s in self.surfaces.values() {
            if !s.visible {
                continue;
            }
            active_groups.insert(s.group);
            let hit_self = hit_root_hwnd.is_some() && s.hwnd == hit_root_hwnd;
            let in_rect = s
                .hwnd
                .and_then(&rect_lookup)
                .is_some_and(|r| r.contains(click_pt));
            if hit_self || in_rect {
                rescued_groups.insert(s.group);
            }
        }
        let mut to_dismiss = Vec::new();
        for s in self.surfaces.values_mut() {
            if !s.visible || s.pinned || s.dismiss_in_flight {
                continue;
            }
            if active_groups.contains(&s.group) && !rescued_groups.contains(&s.group) {
                s.active = false;
                s.dismiss_in_flight = true;
                to_dismiss.push(s.window_id);
            }
        }
        to_dismiss
    }

    pub fn evaluate_foreground_switch(&mut self, new_fg_hwnd: isize, now_ms: u64) -> Vec<u64> {
        if new_fg_hwnd == 0 {
            return Vec::new();
        }
        let mut to_dismiss = Vec::new();
        for s in self.surfaces.values_mut() {
            if s.mode != DismissTriggerMode::NoActivateOutsideClick
                || !s.visible
                || s.pinned
                || s.dismiss_in_flight
            {
                continue;
            }
            if now_ms.saturating_sub(s.revealed_at_ms) < NOACTIVATE_REVEAL_GRACE_MS {
                continue;
            }
            let initial_fg = self
                .groups
                .get(&s.group)
                .and_then(|g| g.initial_foreground_hwnd);
            if s.hwnd == Some(new_fg_hwnd) || initial_fg == Some(new_fg_hwnd) {
                continue;
            }
            s.dismiss_in_flight = true;
            to_dismiss.push(s.window_id);
        }
        to_dismiss
    }

    pub fn needs_noactivate_watcher(&self) -> bool {
        self.surfaces.values().any(|s| s.visible && !s.pinned)
    }

    pub fn mark_dismissed(&mut self, window_id: u64) {
        if let Some(s) = self.surfaces.get_mut(&window_id) {
            s.visible = false;
            s.active = false;
            s.dismiss_in_flight = false;
        }
    }

    pub fn visible_in_group(&self, group: DismissGroup) -> Vec<u64> {
        self.surfaces
            .values()
            .filter(|s| s.group == group && s.visible && !s.pinned && !s.dismiss_in_flight)
            .map(|s| s.window_id)
            .collect()
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RouteDecision {
    DispatchNow,
    Coalesced,
}

#[derive(Debug, Default)]
struct RouteSlot {
    in_flight: bool,
    pending_prewarming: Option<bool>,
}

#[derive(Debug, Default)]
pub struct SurfaceRouter {
    slots: HashMap<AuxiliarySurfaceKind, RouteSlot>,
}

impl SurfaceRouter {
    pub fn request(&mut self, kind: AuxiliarySurfaceKind, prewarming: bool) -> RouteDecision {
        let slot = self.slots.entry(kind).or_default();
        if !slot.in_flight {
            slot.in_flight = true;
            slot.pending_prewarming = None;
            return RouteDecision::DispatchNow;
        }
        // Only a real show upgrades or schedules a trailing replay; duplicate prewarm is dropped.
        if !prewarming {
            slot.pending_prewarming = Some(false);
        }
        RouteDecision::Coalesced
    }

    pub fn finish(&mut self, kind: AuxiliarySurfaceKind) -> Option<bool> {
        let slot = self.slots.get_mut(&kind)?;
        if let Some(next_prewarming) = slot.pending_prewarming.take() {
            slot.in_flight = true;
            Some(next_prewarming)
        } else {
            slot.in_flight = false;
            None
        }
    }
}

#[cfg(test)]
#[path = "focus_dismiss_tests.rs"]
mod tests;
