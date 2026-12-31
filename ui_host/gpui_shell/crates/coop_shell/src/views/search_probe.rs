// Purpose: Apply asynchronous search-index probes without relayout for unchanged presentation.
// Entry: OmniSearchView::refresh_service_status and apply_service_status.
// Scope: Search status presentation; never dispatch input or measure physical acceptance.
// Ownership: Resolve the window that created this view, never a title or the focused window.
// Thread: Probe the pipe off-thread; update state and layout on the owning GPUI thread.
// Failure: A closed window drops the reply; a pending input turn owns the next layout.
use super::{probe_search_service, Context, KernelCommand, KernelIpcOutcome,
    KernelStatus, OmniSearchView, SearchServiceStatus, SearchStatus, Window};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) enum ProbeImpact { None, Paint, Geometry }

/// Only UserIndexBuilding has progress text. All other probe states, including
/// "probing"/offline and ready, have no footer. Command feedback takes precedence.
pub(super) fn probe_impact(previous: &SearchServiceStatus, next: &SearchServiceStatus,
                           expanded: bool, explicit: bool, idle_empty: bool) -> ProbeImpact {
    if !expanded || previous == next { return ProbeImpact::None; }
    let before = previous.is_indexing();
    let after = next.is_indexing();
    if !explicit && before != after {
        ProbeImpact::Geometry
    } else if (!explicit && after) || (idle_empty && before != after) {
        ProbeImpact::Paint
    } else {
        ProbeImpact::None
    }
}

impl OmniSearchView {
    pub(super) fn refresh_service_status(&mut self, auto_serve: bool, cx: &mut Context<Self>) {
        let pipe = self.pipe_path.clone();
        let handle = self.view_window;
        cx.spawn(async move |this, cx| {
            let status = cx.background_executor().spawn(async move { probe_search_service(&pipe) }).await;
            let _ = cx.update(|cx| handle.update(cx, |_, window, cx| {
                let _ = this.update(cx, |this, cx| {
                    this.handle_status_probed(status, auto_serve, window, cx);
                });
            }));
        }).detach();
    }

    pub(super) fn apply_service_status(&mut self, status: SearchServiceStatus,
                                       window: &mut Window, cx: &mut Context<Self>) {
        let previous = std::mem::replace(&mut self.service_status, status);
        if self.frame_queries.is_pending() || !self.cold_requery.is_visible() { return; }
        let impact = probe_impact(&previous, &self.service_status, self.is_expanded(),
            self.status != SearchStatus::Idle, self.results.is_empty() && !self.searching);
        match impact {
            ProbeImpact::None => {}
            ProbeImpact::Paint => cx.notify(),
            ProbeImpact::Geometry => {
                self.sync_window_height(window);
                cx.notify();
            }
        }
    }

    fn handle_status_probed(&mut self, status: SearchServiceStatus, auto_serve: bool,
                            window: &mut Window, cx: &mut Context<Self>) {
        let offline = matches!(status, SearchServiceStatus::OfflineNoService { .. });
        self.apply_service_status(status, window, cx);
        if !self.frame_queries.is_pending() && self.cold_requery.is_visible()
            && self.service_status.is_indexing() && self.is_expanded() {
            self.ensure_cold_requery_scheduled(window, cx);
        }
        if offline && auto_serve && !self.silent_serve_sent {
            self.silent_serve_sent = true;
            let req = self.ctx.ipc.submit(KernelCommand::Summon {
                tool_id: 1, payload: "serve".to_string(),
            });
            cx.spawn(async move |this, cx| {
                if matches!(req.await, KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. }) {
                    let _ = this.update(cx, |this, cx| this.refresh_service_status(false, cx));
                }
            }).detach();
        }
    }
}
