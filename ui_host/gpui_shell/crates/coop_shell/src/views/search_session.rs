// Purpose: Pure cold-build requery scheduler, stale-result guard, and Space/arrow safety controller.
// Entry: ColdRequeryController, ColdTickAction, NavAndPreviewGuard, SpaceDecision.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/search_session.rs (M-01).
// Ownership: Deterministic state machines owned by OmniSearchView with zero I/O or OS hooks.
// Thread: UI-Thread state updates; headless unit-testable without GPUI window context.
// Failure: Stale results and held/bounced Space presses are rejected safely without panics.

use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use super::engine::{parse_query_mode, QueryMode, SearchCategory, SearchServiceStatus};

pub const COLD_REQUERY_INTERVAL: Duration = Duration::from_millis(1500);
pub const SAME_PATH_PREVIEW_COOLDOWN: Duration = Duration::from_millis(150);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ColdTickAction {
    Cancel,
    Stop,
    RequeryAndContinue,
    RequeryOnceAndStop,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ColdPollTicket {
    pub poll_id: u64,
    pub query_gen: u64,
    pub rev: u64,
    pub query: String,
    pub filter: Option<SearchCategory>,
}

#[derive(Debug, Default)]
pub struct ColdRequeryController {
    visible: bool,
    exited: bool,
    query_gen: u64,
    applied_gen: u64,
    applied_rev: u64,
    next_rev: u64,
    active_query: String,
    active_filter: Option<SearchCategory>,
    last_requery_at: Option<Instant>,
    active_poll_id: u64,
}

impl ColdRequeryController {
    pub fn new(visible: bool) -> Self {
        Self { visible, ..Self::default() }
    }
    pub fn is_visible(&self) -> bool { self.visible && !self.exited }
    pub fn query_gen(&self) -> u64 { self.query_gen }
    pub fn active_poll_id(&self) -> u64 { self.active_poll_id }

    pub fn on_show(&mut self) {
        if !self.exited { self.visible = true; }
    }

    pub fn on_hide(&mut self) {
        self.visible = false;
        self.active_poll_id += 1;
    }

    pub fn on_exit(&mut self) {
        self.exited = true;
        self.visible = false;
        self.active_poll_id += 1;
        self.query_gen += 1;
    }

    pub fn on_query_changed(&mut self, query: &str, filter: Option<SearchCategory>) -> u64 {
        self.query_gen += 1;
        self.active_poll_id += 1;
        self.next_rev = 1;
        self.applied_rev = 0;
        self.active_query.clear();
        self.active_query.push_str(query);
        self.active_filter = filter;
        self.last_requery_at = None;
        self.query_gen
    }

    pub fn query_uses_index(&self) -> bool {
        (!self.active_query.trim().is_empty() || self.active_filter.is_some())
            && matches!(parse_query_mode(&self.active_query), QueryMode::Omni | QueryMode::Content)
    }

    pub fn should_poll(&self, status: &SearchServiceStatus) -> bool {
        !self.exited && self.visible && status.is_indexing() && self.query_uses_index()
    }

    pub fn start_poll_cycle(&mut self, status: &SearchServiceStatus) -> Option<(u64, u64)> {
        if !self.should_poll(status) { return None; }
        self.active_poll_id += 1;
        Some((self.active_poll_id, self.query_gen))
    }

    pub fn next_delay(&self, now: Instant) -> Duration {
        match self.last_requery_at {
            Some(prev) => COLD_REQUERY_INTERVAL.saturating_sub(now.saturating_duration_since(prev)),
            None => COLD_REQUERY_INTERVAL,
        }
    }

    pub fn on_status_tick(
        &mut self,
        poll_id: u64,
        query_gen: u64,
        prev: &SearchServiceStatus,
        next: &SearchServiceStatus,
        now: Instant,
    ) -> (ColdTickAction, Option<ColdPollTicket>) {
        if self.exited || !self.visible || self.active_poll_id != poll_id
            || self.query_gen != query_gen || !self.query_uses_index()
        {
            return (ColdTickAction::Cancel, None);
        }
        let action = if next.is_indexing() {
            ColdTickAction::RequeryAndContinue
        } else if prev.is_indexing() && next.is_full_ready() {
            ColdTickAction::RequeryOnceAndStop
        } else {
            return (ColdTickAction::Stop, None);
        };
        self.next_rev += 1;
        self.last_requery_at = Some(now);
        let ticket = ColdPollTicket {
            poll_id,
            query_gen,
            rev: self.next_rev,
            query: self.active_query.clone(),
            filter: self.active_filter,
        };
        (action, Some(ticket))
    }

    pub fn accept_results(&mut self, query_gen: u64, rev: u64, query: &str, filter: Option<SearchCategory>) -> bool {
        if self.exited || !self.visible || query_gen != self.query_gen
            || query != self.active_query || filter != self.active_filter
        {
            return false;
        }
        if query_gen < self.applied_gen || (query_gen == self.applied_gen && rev < self.applied_rev) {
            return false;
        }
        self.applied_gen = query_gen;
        self.applied_rev = rev;
        true
    }
}

/// Keep only the latest edit in a native queue turn. The caller invalidates
/// stale work on every edit and settles outside the GPUI event dispatch.
/// Flushing/hiding closes a ticket; cancellation never marks results applied.
#[derive(Debug, Default)]
pub(super) struct FrameQueryBatch {
    ticket: u64,
    open: bool,
    pending: Option<u64>,
    applied: u64,
    applied_expanded: bool,
}

impl FrameQueryBatch {
    /// The same ticket spans all edits in an uninterrupted native turn.
    pub(super) fn enqueue(&mut self, seq: u64) -> u64 {
        self.pending = Some(seq);
        if !self.open {
            self.open = true;
            self.ticket = self.ticket.wrapping_add(1);
        }
        self.ticket
    }

    pub(super) fn take_frame(&mut self, ticket: u64) -> Option<u64> {
        if self.open && ticket == self.ticket {
            self.take_now()
        } else {
            None
        }
    }

    pub(super) fn take_now(&mut self) -> Option<u64> {
        self.open = false;
        self.pending.take()
    }

    pub(super) fn cancel(&mut self) {
        self.open = false;
        self.pending = None;
    }

    pub(super) fn is_pending(&self) -> bool {
        self.pending.is_some()
    }

    /// Mark only after the current local results really have been generated.
    /// Taking or cancelling a pending ticket is not equivalent to applying it.
    pub(super) fn mark_applied(&mut self, seq: u64, expanded: bool) {
        self.applied = seq;
        self.applied_expanded = expanded;
    }

    /// Input text paints as it arrives; result children must still match the last
    /// committed geometry until the authenticated native turn applies its local query.
    pub(super) fn presentation_expanded(&self, desired: bool) -> bool {
        if self.is_pending() { self.applied_expanded } else { desired }
    }

    pub(super) fn applied_generation(&self) -> u64 {
        self.applied
    }

    pub(super) fn results_current(&self, desired: u64) -> bool {
        self.applied == desired
    }
}

/// Actions rendered for an old query or a different row must not be applied
/// to the current list, especially process-specific port actions.
pub(super) fn rendered_row_matches(
    current_gen: u64,
    rendered_gen: u64,
    current: Option<&super::engine::SearchResultItem>,
    rendered: &super::engine::SearchResultItem,
) -> bool {
    current_gen == rendered_gen && current.is_some_and(|item| {
        item.id == rendered.id
            && item.action == rendered.action
            && item.path == rendered.path
            && item.protected == rendered.protected
    })
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SpaceDecision {
    InsertIntoQuery,
    SwallowOnly,
    Preview(PathBuf),
}

#[derive(Debug, Default)]
pub struct NavAndPreviewGuard {
    pub selected_index: usize,
    pub result_nav_active: bool,
    last_preview: Option<(PathBuf, Instant)>,
}

impl NavAndPreviewGuard {
    pub fn on_query_edited(&mut self) {
        self.result_nav_active = false;
        self.selected_index = 0;
    }

    pub fn on_caret_or_edit_key(&mut self) {
        self.result_nav_active = false;
    }

    pub fn on_activated(&mut self) {
        self.result_nav_active = false;
    }

    pub fn clamp_selection(&mut self, len: usize) {
        if len == 0 {
            self.selected_index = 0;
        } else {
            self.selected_index = self.selected_index.min(len - 1);
        }
    }

    pub fn step_selection(&mut self, delta: isize, len: usize, is_held: bool) -> Option<usize> {
        if len == 0 {
            self.selected_index = 0;
            return None;
        }
        let current = self.selected_index.min(len - 1);
        let next = (current as isize + delta).rem_euclid(len as isize) as usize;
        if is_held && next == current && self.result_nav_active {
            return None;
        }
        self.selected_index = next;
        self.result_nav_active = true;
        Some(next)
    }

    pub fn decide_space(
        &mut self,
        ctrl: bool,
        alt: bool,
        shift: bool,
        is_held: bool,
        selected_path: Option<&Path>,
        now: Instant,
    ) -> SpaceDecision {
        if alt || shift {
            return SpaceDecision::InsertIntoQuery;
        }
        let wants_preview = ctrl || self.result_nav_active;
        if !wants_preview {
            return SpaceDecision::InsertIntoQuery;
        }
        let Some(path) = selected_path else {
            return if ctrl { SpaceDecision::SwallowOnly } else { SpaceDecision::InsertIntoQuery };
        };
        if is_held {
            return SpaceDecision::SwallowOnly;
        }
        let raw = path.to_string_lossy();
        if raw.is_empty() || !path.is_absolute() || raw.contains('\0') {
            return SpaceDecision::SwallowOnly;
        }
        if self.last_preview.as_ref().is_some_and(|(prev, at)| {
            prev == path && now.saturating_duration_since(*at) < SAME_PATH_PREVIEW_COOLDOWN
        }) {
            return SpaceDecision::SwallowOnly;
        }
        let owned = path.to_path_buf();
        self.last_preview = Some((owned.clone(), now));
        SpaceDecision::Preview(owned)
    }
}
