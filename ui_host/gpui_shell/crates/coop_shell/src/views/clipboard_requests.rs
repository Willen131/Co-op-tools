// Purpose: Debounce clipboard searches and serialize history/rules reads.
// Entry: ClipboardDrawerView::fetch_page, fetch_rules, fetch_preview, dispatch_cmd.
// Scope: Clipboard drawer only.
// Ownership: One active list read and a single replaceable pending cursor per drawer.
// Thread: GPUI owns revisions and timers. Background executor drains acknowledged pipes.
// Failure: Only a current request may update data or report errors. No command retries.

use super::*;
use std::time::Instant;

const SEARCH_DELAY: Duration = Duration::from_millis(180);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) enum ToggleRollback {
    Monitor(bool),
    Expander(bool),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub(crate) struct HistoryCacheKey {
    pub(crate) sequence: u32,
    pub(crate) mutation_gen: u64,
    pub(crate) query: String,
    pub(crate) filter: KindFilter,
}

#[derive(Default)]
pub(crate) struct Requests {
    history_page: Option<HistoryCacheKey>,
    in_flight_history: Option<HistoryCacheKey>,
    local_mutation_gen: u64,
    revision: u64,
    list: u64,
    active: Option<u64>,
    pending: Option<(i64, Instant)>,
    timer_armed: bool,
    preview: u64,
    command: u64,
    pub(super) monitor_toggle_rev: u64,
    pub(super) expander_toggle_rev: u64,
    pub(super) feedback_rev: u64,
}

impl Requests {
    fn advance(&mut self) -> u64 {
        self.revision = self.revision.wrapping_add(1);
        self.revision
    }

    pub(crate) fn local_mutation_gen(&self) -> u64 {
        self.local_mutation_gen
    }

    pub(crate) fn note_local_mutation(&mut self) -> u64 {
        self.local_mutation_gen = self.local_mutation_gen.wrapping_add(1);
        self.history_page = None;
        self.local_mutation_gen
    }

    pub(crate) fn record_history_page(&mut self, key: HistoryCacheKey) {
        self.history_page = Some(key);
    }

    pub(crate) fn can_reuse_history(
        &self,
        key: &HistoryCacheKey,
        loading: bool,
        loaded_history: bool,
    ) -> bool {
        key.sequence != 0 && !loading && loaded_history && self.history_page.as_ref() == Some(key)
    }

    pub(crate) fn is_fetching_history(&self, key: &HistoryCacheKey, loading: bool) -> bool {
        key.sequence != 0
            && loading
            && self.active.is_some()
            && self.in_flight_history.as_ref() == Some(key)
    }

    pub(crate) fn cancel_pending_on_hide(&mut self) {
        self.pending = None;
        self.list = self.advance();
        self.in_flight_history = None;
    }

    #[cfg(test)]
    pub(crate) fn has_pending(&self) -> bool {
        self.pending.is_some()
    }

    pub(crate) fn schedule(&mut self, cursor: i64, due: Instant) {
        self.list = self.advance();
        self.pending = Some((cursor, due));
        self.preview = 0;
        self.command = 0;
    }

    // The reload belongs to the mutation that caused it. It must not invalidate a
    // newer preview or take over its status, including when the ACK arrived late.
    fn refresh_after_ack(&mut self, revision: u64, now: Instant) -> bool {
        if self.command != revision {
            return false;
        }
        self.list = revision;
        self.pending = Some((0, now));
        true
    }

    pub(crate) fn start(&mut self, now: Instant) -> Option<(u64, i64)> {
        let (cursor, due) = self.pending?;
        if self.active.is_some() || now < due {
            return None;
        }
        self.active = Some(self.list);
        self.pending = None;
        Some((self.list, cursor))
    }

    pub(crate) fn finish(&mut self, revision: u64) -> bool {
        if self.active != Some(revision) {
            return false;
        }
        self.active = None;
        self.in_flight_history = None;
        self.list == revision
    }

    fn complete_toggle(&mut self, revision: u64, rollback: Option<ToggleRollback>) -> bool {
        match rollback {
            Some(ToggleRollback::Monitor(_)) if self.monitor_toggle_rev == revision => {
                self.monitor_toggle_rev = 0;
                true
            }
            Some(ToggleRollback::Expander(_)) if self.expander_toggle_rev == revision => {
                self.expander_toggle_rev = 0;
                true
            }
            _ => false,
        }
    }
}

fn ack(outcome: KernelIpcOutcome) -> Result<(), ClipboardStatus> {
    match outcome {
        KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => Ok(()),
        KernelIpcOutcome::Ack { status, .. } => Err(ClipboardStatus::from_kernel_status(status)),
        KernelIpcOutcome::TransportError { .. } => Err(ClipboardStatus::ServiceOffline),
    }
}

pub(super) fn transfer_command(op: &str, id: i64, in_multi_select: bool) -> Option<KernelCommand> {
    (!in_multi_select).then(|| KernelCommand::Summon {
        tool_id: CLIPBOARD_TOOL_ID,
        payload: build_item_op_payload(op, id),
    })
}

fn delete_commands(ids: &[i64]) -> Vec<KernelCommand> {
    ids.chunks(client::DELETE_BATCH)
        .map(|chunk| KernelCommand::Summon {
            tool_id: CLIPBOARD_TOOL_ID,
            payload: build_delete_payload(chunk),
        })
        .collect()
}

enum ListReply {
    Page(ClipboardPageResponse),
    Rules(TextExpanderRulesResponse),
}

pub(super) fn replace_query(query: &mut String, input: String) -> bool {
    if input.len() > 512 {
        return false;
    }
    *query = input;
    true
}

fn hover_left_viewport(pointer: RowPointer, entries: &[ClipboardEntry], mut range: std::ops::Range<usize>) -> bool {
    let RowPointer::Hover(id, _) = pointer else { return false };
    !range.any(|idx| entries.get(idx).is_some_and(|item| item.id == id))
}

impl ClipboardDrawerView {
    pub(super) fn set_status(&mut self, status: ClipboardStatus) {
        self.requests.advance();
        self.status = status;
    }

    fn current_history_key(&self) -> HistoryCacheKey {
        HistoryCacheKey {
            sequence: unsafe { windows::Win32::System::DataExchange::GetClipboardSequenceNumber() },
            mutation_gen: self.requests.local_mutation_gen(),
            query: self.query.clone(),
            filter: self.kind_filter,
        }
    }

    pub(super) fn reopen_history(&mut self, cx: &mut Context<Self>) {
        // Reuse an unchanged first page across any hide/reopen gap without creating pipes.
        self.reset_history_interaction();
        self.clear_panel.open = false;
        let key = self.current_history_key();
        let loaded_history = matches!(self.status, ClipboardStatus::LoadedHistory(_));
        if self.requests.can_reuse_history(&key, self.loading, loaded_history) {
            self.scroll_handle = UniformListScrollHandle::new();
            self.thumb_sched.reset_for_list_reload();
            self.schedule_selected_detail(cx);
            cx.notify();
            return;
        }
        if self.requests.is_fetching_history(&key, self.loading) {
            cx.notify();
            return;
        }
        self.change_search(Duration::ZERO, cx);
    }

    pub(super) fn change_search(&mut self, delay: Duration, cx: &mut Context<Self>) {
        // Prevent an Enter or stale Load More from acting on the previous filter.
        self.entries.clear();
        self.reset_history_interaction();
        self.next_cursor = 0;
        self.preview_detail_rev = self.preview_detail_rev.wrapping_add(1);
        self.preview_detail_id = None;
        self.preview_loading = false;
        self.thumb_sched.reset_for_list_reload();
        self.scroll_handle = UniformListScrollHandle::new();
        self.schedule_list(0, delay, cx);
    }

    pub(super) fn debounce_search(&mut self, cx: &mut Context<Self>) {
        self.change_search(SEARCH_DELAY, cx);
    }

    pub(super) fn fetch_page(&mut self, cursor: i64, append: bool, cx: &mut Context<Self>) {
        if append && (self.loading || cursor <= 0 || cursor != self.next_cursor) {
            return;
        }
        self.schedule_list(cursor, Duration::ZERO, cx);
    }

    pub(super) fn fetch_rules(&mut self, cx: &mut Context<Self>) {
        self.schedule_list(0, Duration::ZERO, cx);
    }

    fn schedule_list(&mut self, cursor: i64, delay: Duration, cx: &mut Context<Self>) {
        self.requests.schedule(cursor, Instant::now() + delay);
        self.loading = true;
        self.status = ClipboardStatus::Connecting;
        self.pump_list(cx);
        cx.notify();
    }

    fn pump_list(&mut self, cx: &mut Context<Self>) {
        if crate::standby::is_hidden(self.window_id, cx) {
            self.requests.pending = None;
            self.loading = false;
            return;
        }
        let now = Instant::now();
        let Some((revision, cursor)) = self.requests.start(now) else {
            if let Some((_, due)) = self.requests.pending {
                if self.requests.active.is_none() && !self.requests.timer_armed {
                    self.requests.timer_armed = true;
                    cx.spawn(async move |this, cx| {
                        cx.background_executor().timer(due.saturating_duration_since(Instant::now())).await;
                        let _ = this.update(cx, |this, cx| {
                            this.requests.timer_armed = false;
                            this.pump_list(cx);
                        });
                    }).detach();
                }
            }
            return;
        };
        let tab = self.tab;
        let snapshot = (tab == DrawerTab::History && cursor == 0).then(|| self.current_history_key());
        self.requests.history_page = None;
        self.requests.in_flight_history = snapshot.clone();
        let req_id = next_request_hex32();
        let (tool_id, payload) = match tab {
            DrawerTab::History => (CLIPBOARD_TOOL_ID, build_filtered_page_payload(
                cursor, if cursor == 0 { 12 } else { 40 }, &self.query, self.kind_filter.wire(), &req_id,
            )),
            DrawerTab::Phrases => (TEXT_EXPANDER_TOOL_ID, build_rules_payload(&req_id)),
        };
        let req = self.ctx.ipc.submit(KernelCommand::Summon { tool_id, payload });
        cx.spawn(async move |this, cx| {
            // Drain an accepted reply even if superseded, releasing the host's limited pipe slots.
            let result = match ack(req.await) {
                Err(status) => Err(status),
                Ok(()) => cx.background_executor().spawn(async move {
                    read_clipboard_reply_pipe(&req_id, expected_host_pid(), Duration::from_secs(5))
                        .and_then(|bytes| match tab {
                            DrawerTab::History => client::decode_reply(&bytes).map(ListReply::Page),
                            DrawerTab::Phrases => client::decode_reply(&bytes).map(ListReply::Rules),
                        })
                        .map_err(|err| ClipboardStatus::from_io_error(&err))
                }).await,
            };
            let _ = this.update(cx, |this, cx| {
                if !this.requests.finish(revision) {
                    if !crate::standby::is_hidden(this.window_id, cx) {
                        this.pump_list(cx);
                    }
                    return;
                }
                this.loading = false;
                let status = match result {
                    Ok(ListReply::Page(page)) => {
                        if cursor == 0 {
                            if let Some(key) = snapshot {
                                this.requests.record_history_page(key);
                            }
                            this.reset_pointer();
                            this.entries = page.items;
                            this.thumb_sched.reset_for_list_reload();
                        } else {
                            this.entries.extend(page.items);
                        }
                        reconcile_selection_after_refresh(
                            &this.entries,
                            &mut this.selected_ids,
                            &mut this.selected_idx,
                            &mut this.selection_anchor,
                        );
                        this.next_cursor = page.next;
                        this.queue = page.queue;
                        if cursor == 0 && !crate::standby::is_hidden(this.window_id, cx) {
                            this.schedule_selected_detail(cx);
                        }
                        ClipboardStatus::LoadedHistory(this.entries.len())
                    }
                    Ok(ListReply::Rules(rules)) => {
                        this.rules = rules.items;
                        this.macros = rules.macros;
                        ClipboardStatus::LoadedRules(this.rules.len(), this.macros.len())
                    }
                    Err(status) => status,
                };
                if this.requests.revision == revision {
                    this.status = status;
                }
                if !crate::standby::is_hidden(this.window_id, cx) {
                    cx.notify();
                }
            });
        }).detach();
    }

    pub(super) fn on_visible_rows(
        &mut self,
        range: std::ops::Range<usize>,
        needed: Vec<(usize, i64)>,
        cx: &mut Context<Self>,
    ) {
        if crate::standby::is_hidden(self.window_id, cx) || self.tab != DrawerTab::History {
            return;
        }
        // Virtualized rows can disappear without receiving a hover-leave event.
        if hover_left_viewport(self.pointer, &self.entries, range.clone()) {
            self.reset_pointer();
            cx.notify();
        }
        self.thumb_sched.set_visible_range(range.clone());
        for idx in range {
            if let Some(entry) = self.entries.get(idx) {
                if media::is_image_kind(&entry.kind) {
                    self.media_cache.touch_thumb(entry.id);
                }
            }
        }
        let mut added = false;
        for (row_idx, id) in needed {
            let cached = self.media_cache.has_thumb(id);
            if self.thumb_sched.enqueue(row_idx, id, cached) {
                added = true;
            }
        }
        if added {
            self.pump_thumb_queue(cx);
        }
    }

    fn pump_thumb_queue(&mut self, cx: &mut Context<Self>) {
        if crate::standby::is_hidden(self.window_id, cx) || !self.thumb_sched.is_supported() {
            return;
        }
        while let Some((_row_idx, entry_id)) = self.thumb_sched.pop_next_runnable() {
            let session_gen = self.thumb_sched.session_gen();
            let req_id = next_request_hex32();
            let payload = build_detail_payload(entry_id, "thumb", &req_id);
            let svg_renderer = cx.svg_renderer();
            let req = self.ctx.ipc.submit(KernelCommand::Summon {
                tool_id: CLIPBOARD_TOOL_ID,
                payload,
            });
            cx.spawn(async move |this, cx| {
                enum ThumbOutcome {
                    Ready(Arc<gpui_kit::RenderImage>),
                    Unsupported,
                    Failed,
                }
                let outcome = match req.await {
                    KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => cx
                        .background_executor()
                        .spawn(async move {
                            let bytes = match read_clipboard_reply_pipe(
                                &req_id,
                                expected_host_pid(),
                                Duration::from_secs(5),
                            ) {
                                Ok(b) => b,
                                Err(_) => return ThumbOutcome::Failed,
                            };
                            let detail = match client::decode_reply::<ClipboardDetailResponse>(&bytes) {
                                Ok(d) if d.id > 0 => d,
                                _ => return ThumbOutcome::Failed,
                            };
                            let b64 = if !detail.thumb_base64.is_empty() {
                                detail.thumb_base64.as_str()
                            } else {
                                detail.preview_base64.as_str()
                            };
                            match media::decode_png_to_render_image(b64, svg_renderer) {
                                Some(img) => ThumbOutcome::Ready(img),
                                None => ThumbOutcome::Failed,
                            }
                        })
                        .await,
                    KernelIpcOutcome::Ack {
                        status: KernelStatus::Unsupported | KernelStatus::InvalidArgument,
                        ..
                    } => ThumbOutcome::Unsupported,
                    _ => ThumbOutcome::Failed,
                };
                let _ = this.update(cx, |this, cx| {
                    match outcome {
                        ThumbOutcome::Ready(img) => {
                            this.thumb_sched.finish_pipe(entry_id, true, session_gen);
                            if crate::standby::is_hidden(this.window_id, cx)
                                || this.thumb_sched.session_gen() != session_gen
                            {
                                let _ = cx.drop_image(img, None);
                            } else {
                                this.media_cache.insert_thumb(entry_id, img, cx);
                                cx.notify();
                            }
                        }
                        ThumbOutcome::Unsupported => {
                            this.thumb_sched.finish_pipe(entry_id, false, session_gen);
                            this.thumb_sched.mark_unsupported();
                            cx.notify();
                        }
                        ThumbOutcome::Failed => {
                            this.thumb_sched.finish_pipe(entry_id, false, session_gen);
                            cx.notify();
                        }
                    }
                    this.pump_thumb_queue(cx);
                });
            })
            .detach();
        }
    }

    pub(super) fn schedule_selected_detail(&mut self, cx: &mut Context<Self>) {
        self.preview_detail_rev = self.preview_detail_rev.wrapping_add(1);
        let rev = self.preview_detail_rev;
        if self.tab != DrawerTab::History
            || !self.preview_expanded
            || !self.thumb_sched.is_supported()
            || crate::standby::is_hidden(self.window_id, cx)
        {
            self.preview_loading = false;
            return;
        }
        let Some(entry) = self.entries.get(self.selected_idx) else {
            self.preview_detail_id = None;
            self.preview_loading = false;
            return;
        };
        let entry_id = entry.id;
        let is_img = media::is_image_kind(&entry.kind);
        let has_detail = self.media_cache.detail_for(entry_id).is_some();
        let has_hd = !is_img || self.media_cache.hd_preview_for(entry_id).is_some();
        self.preview_detail_id = Some(entry_id);
        if has_detail && has_hd {
            self.preview_loading = false;
            return;
        }
        self.preview_loading = true;
        cx.spawn(async move |this, cx| {
            cx.background_executor()
                .timer(Duration::from_millis(45))
                .await;
            let launched = this
                .update(cx, |this, cx| {
                    if this.preview_detail_rev != rev
                        || !this.preview_expanded
                        || crate::standby::is_hidden(this.window_id, cx)
                    {
                        return None;
                    }
                    let req_id = next_request_hex32();
                    let payload = build_detail_payload(entry_id, "preview", &req_id);
                    let svg_renderer = cx.svg_renderer();
                    let req = this.ctx.ipc.submit(KernelCommand::Summon {
                        tool_id: CLIPBOARD_TOOL_ID,
                        payload,
                    });
                    Some((req, req_id, svg_renderer))
                })
                .ok()
                .flatten();
            let Some((req, req_id, svg_renderer)) = launched else {
                return;
            };
            enum DetailOutcome {
                Ready(ClipboardDetailResponse, Option<Arc<gpui_kit::RenderImage>>),
                Unsupported,
                Failed,
            }
            let outcome = match req.await {
                KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => cx
                    .background_executor()
                    .spawn(async move {
                        let bytes = match read_clipboard_reply_pipe(
                            &req_id,
                            expected_host_pid(),
                            Duration::from_secs(5),
                        ) {
                            Ok(b) => b,
                            Err(_) => return DetailOutcome::Failed,
                        };
                        let detail = match client::decode_reply::<ClipboardDetailResponse>(&bytes) {
                            Ok(d) if d.id > 0 => d,
                            _ => return DetailOutcome::Failed,
                        };
                        let hd = if media::is_image_kind(&detail.kind) {
                            let b64 = if !detail.preview_base64.is_empty() {
                                detail.preview_base64.as_str()
                            } else {
                                detail.thumb_base64.as_str()
                            };
                            media::decode_png_to_render_image(b64, svg_renderer)
                        } else {
                            None
                        };
                        DetailOutcome::Ready(detail, hd)
                    })
                    .await,
                KernelIpcOutcome::Ack {
                    status: KernelStatus::Unsupported | KernelStatus::InvalidArgument,
                    ..
                } => DetailOutcome::Unsupported,
                _ => DetailOutcome::Failed,
            };
            let _ = this.update(cx, |this, cx| match outcome {
                DetailOutcome::Ready(detail, hd) => {
                    let stale = this.preview_detail_rev != rev
                        || crate::standby::is_hidden(this.window_id, cx);
                    if stale {
                        if let Some(img) = hd {
                            let _ = cx.drop_image(img, None);
                        }
                        return;
                    }
                    this.preview_loading = false;
                    this.media_cache.set_detail(entry_id, detail);
                    if let Some(img) = hd {
                        this.media_cache.set_hd_preview(entry_id, img, cx);
                    }
                    cx.notify();
                }
                DetailOutcome::Unsupported => {
                    this.thumb_sched.mark_unsupported();
                    if this.preview_detail_rev == rev {
                        this.preview_loading = false;
                        cx.notify();
                    }
                }
                DetailOutcome::Failed => {
                    if this.preview_detail_rev == rev {
                        this.preview_loading = false;
                        cx.notify();
                    }
                }
            });
        })
        .detach();
    }

    pub(super) fn invalidate_preview(&mut self) {
        self.requests.preview = 0;
        self.preview_text.clear();
        self.preview_left = 0;
    }

    pub(super) fn fetch_preview(&mut self, cx: &mut Context<Self>) {
        self.invalidate_preview();
        let revision = self.requests.advance();
        self.requests.preview = revision;
        let req_id = next_request_hex32();
        let payload = build_preview_payload(&req_id, &self.draft_rule.replacement, "SampleText");
        let req = self.ctx.ipc.submit(KernelCommand::Summon {
            tool_id: TEXT_EXPANDER_TOOL_ID, payload,
        });
        cx.spawn(async move |this, cx| {
            let result = match ack(req.await) {
                Err(status) => Err(status),
                Ok(()) => cx.background_executor().spawn(async move {
                    read_clipboard_reply_pipe(&req_id, expected_host_pid(), Duration::from_secs(5))
                        .and_then(|bytes| client::decode_reply::<TextExpanderPreviewResponse>(&bytes))
                        .map_err(|err| ClipboardStatus::from_io_error(&err))
                }).await,
            };
            let _ = this.update(cx, |this, cx| {
                if this.requests.preview != revision {
                    return;
                }
                let status = match result {
                    Ok(res) => {
                        this.preview_text = res.text;
                        this.preview_left = res.left;
                        ClipboardStatus::Completed
                    }
                    Err(status) => status,
                };
                if this.requests.revision == revision {
                    this.status = status;
                }
                cx.notify();
            });
        }).detach();
    }

    pub(super) fn show_feedback(&mut self, msg: String, cx: &mut Context<Self>) {
        self.requests.feedback_rev = self.requests.feedback_rev.wrapping_add(1);
        let rev = self.requests.feedback_rev;
        self.feedback_text = Some(msg);
        cx.notify();
        cx.spawn(async move |this, cx| {
            cx.background_executor()
                .timer(Duration::from_millis(1400))
                .await;
            let _ = this.update(cx, |this, cx| {
                if this.requests.feedback_rev == rev {
                    this.feedback_text = None;
                    cx.notify();
                }
            });
        })
        .detach();
    }

    pub(super) fn dispatch_cmd(
        &mut self,
        label: &'static str,
        cmd: KernelCommand,
        refresh_after: bool,
        cx: &mut Context<Self>,
    ) {
        self.dispatch_cmd_inner(label, vec![cmd], refresh_after, None, cx);
    }

    pub(super) fn paste_selected(&mut self, cx: &mut Context<Self>) {
        if !self.history_ready() || self.pointer.drag_active() {
            return;
        }
        let Some(entry) = self.entries.get(self.selected_idx) else { return };
        if let Some(cmd) = transfer_command("paste", entry.id, self.in_multi_select()) {
            self.dispatch_cmd("Paste", cmd, false, cx);
        }
    }

    pub(super) fn toggle_in_queue(&mut self, id: i64, cx: &mut Context<Self>) {
        if !self.history_ready() || self.in_multi_select() {
            return;
        }
        let mut next_q = self.queue.clone();
        if let Some(pos) = next_q.iter().position(|&x| x == id) {
            next_q.remove(pos);
        } else {
            next_q.push(id);
        }
        let payload = build_queue_payload(&next_q);
        self.dispatch_cmd(
            "PasteQueue",
            KernelCommand::Summon {
                tool_id: CLIPBOARD_TOOL_ID,
                payload,
            },
            true,
            cx,
        );
    }

    fn delete_entries(&mut self, ids: &[i64], cx: &mut Context<Self>) {
        if ids.is_empty() || ids.iter().any(|&id| id <= 0) {
            self.set_status(ClipboardStatus::InvalidRequest);
            cx.notify();
            return;
        }
        self.dispatch_cmd_inner("Delete", delete_commands(ids), true, None, cx);
    }

    pub(super) fn delete_single_entry(&mut self, id: i64, cx: &mut Context<Self>) {
        if self.history_ready() && !self.in_multi_select() {
            self.delete_entries(&[id], cx);
        }
    }

    pub(super) fn delete_selected(&mut self, cx: &mut Context<Self>) {
        if !self.history_ready() {
            return;
        }
        let targets = resolve_delete_targets(
            &self.entries, &self.selected_ids, self.selected_idx, self.explicit_multi_select,
        );
        if targets.is_empty() {
            return;
        }
        self.delete_entries(&targets, cx);
    }

    pub(super) fn dispatch_toggle_cmd(
        &mut self,
        label: &'static str,
        cmd: KernelCommand,
        rollback: ToggleRollback,
        cx: &mut Context<Self>,
    ) {
        self.dispatch_cmd_inner(label, vec![cmd], matches!(rollback, ToggleRollback::Monitor(_)), Some(rollback), cx);
    }

    fn invalidate_deleted_media(&mut self, revision: u64, cx: &mut Context<Self>) {
        self.trim_media_cache(cx);
        if self.requests.command == revision { return; }
        self.requests.note_local_mutation();
        // A search started between two batches may have seen only the first.
        if self.requests.command == 0 && self.tab == DrawerTab::History
            && !crate::standby::is_hidden(self.window_id, cx)
        {
            self.fetch_page(0, false, cx);
        }
    }

    fn dispatch_cmd_inner(
        &mut self,
        label: &'static str,
        commands: Vec<KernelCommand>,
        refresh_after: bool,
        rollback: Option<ToggleRollback>,
        cx: &mut Context<Self>,
    ) {
        let mut commands = commands.into_iter();
        let Some(first) = commands.next() else { return };
        let revision = self.requests.advance();
        self.requests.command = revision;
        match rollback {
            Some(ToggleRollback::Monitor(_)) => self.requests.monitor_toggle_rev = revision,
            Some(ToggleRollback::Expander(_)) => self.requests.expander_toggle_rev = revision,
            None => {}
        }
        if refresh_after {
            self.requests.note_local_mutation();
        }
        let ipc = self.ctx.ipc.clone();
        let req = ipc.submit(first);
        self.status = ClipboardStatus::Pending;
        cx.notify();
        cx.spawn(async move |this, cx| {
            let mut result = ack(req.await);
            let changed = result.is_ok() && refresh_after;
            // Acknowledged batches are already committed. Stop at the first failure,
            // refresh any committed changes and never replay an ambiguous request.
            for cmd in commands {
                if result.is_err() { break; }
                result = ack(ipc.submit(cmd).await);
            }
            let _ = this.update(cx, |this, cx| {
                if changed && matches!(label, "Delete" | "ClearHistory") {
                    this.invalidate_deleted_media(revision, cx);
                }
                let is_latest_toggle = this.requests.complete_toggle(revision, rollback);
                if is_latest_toggle && result.is_err() {
                    match rollback {
                        Some(ToggleRollback::Monitor(prev)) => this.monitoring_enabled = prev,
                        Some(ToggleRollback::Expander(prev)) => this.expander_enabled = prev,
                        None => {}
                    }
                }
                if this.requests.command != revision {
                    if is_latest_toggle {
                        if let Err(status) = result {
                            this.status = status;
                        }
                        cx.notify();
                    }
                    return;
                }
                if label == "DragPaste" && this.pointer == RowPointer::Dragging {
                    this.pointer.release_drag();
                }
                match &result {
                    Ok(()) => {
                        if matches!(label, "Delete" | "ClearHistory") {
                            this.selected_ids.clear();
                        }
                        if this.requests.revision == revision {
                            this.status = ClipboardStatus::Completed;
                        }
                        if let Some(msg) = feedback_for_label(label, &this.ctx.i18n) {
                            this.show_feedback(msg, cx);
                        }
                    }
                    Err(status) => {
                        if this.requests.revision == revision || is_latest_toggle {
                            this.status = *status;
                        }
                    }
                }
                if changed {
                    if let Err(status) = result {
                        // Keep the failure visible while reloading the already committed batches.
                        this.feedback_text = None;
                        this.set_status(status);
                    }
                    this.requests.note_local_mutation();
                    if this.requests.refresh_after_ack(revision, Instant::now()) {
                        if !crate::standby::is_hidden(this.window_id, cx) {
                            this.loading = true;
                            this.pump_list(cx);
                        } else {
                            this.requests.pending = None;
                        }
                    }
                }
                if !crate::standby::is_hidden(this.window_id, cx) {
                    cx.notify();
                }
            });
        }).detach();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn virtual_scroll_drops_offscreen_hover_without_cancelling_drag() {
        let entries = selection_tests::sample_entries(&[10, 20, 30]);
        let pointer = RowPointer::Hover(10, Some(panels::RowActionKind::Paste));
        assert!(!hover_left_viewport(pointer, &entries, 0..2));
        assert!(hover_left_viewport(pointer, &entries, 1..3));
        assert!(hover_left_viewport(pointer, &[], 0..0));
        assert!(!hover_left_viewport(RowPointer::Dragging, &entries, 1..3));
        assert!(!hover_left_viewport(RowPointer::Idle, &entries, 0..3));
    }

    #[test]
    fn explicit_empty_and_modifier_selections_block_single_transfers_and_own_shortcuts() {
        let empty = BTreeSet::new();
        let checked = BTreeSet::from([81]);
        for active in [multi_select_active(true, &empty), multi_select_active(false, &checked)] {
            assert!(allow_history_list_shortcut(DrawerTab::History, InlineInputMode::Search, "filter", active));
            assert_eq!(
                next_escape_action(false, false, InlineInputMode::Search, DrawerTab::History, active, true),
                EscapeAction::ExitMultiSelect,
            );
            assert!(transfer_command("paste", 81, active).is_none());
            assert!(transfer_command("drag", 81, active).is_none());
        }
        for op in ["paste", "drag"] {
            let cmd = transfer_command(op, 81, multi_select_active(false, &empty));
            let Some(KernelCommand::Summon { tool_id: 20, payload }) = cmd else { panic!("missing transfer") };
            let decoded = serde_json::from_str::<serde_json::Value>(&payload).unwrap();
            assert_eq!(decoded, serde_json::json!({ "op": op, "id": 81 }));
        }
    }

    #[test]
    fn checkbox_clicks_form_only_checked_delete_commands_even_after_last_uncheck() {
        let entries = selection_tests::sample_entries(&[10, 20, 30]);
        let mut ids = BTreeSet::new();
        let (mut idx, mut anchor) = (0, 0);
        let click = RowGesture::new(true, false, false);
        for (row, expected) in [
            (2, Some(serde_json::json!({"op": "delete", "id": 30}))),
            (1, Some(serde_json::json!({"op": "delete", "ids": [20, 30]}))),
            (2, Some(serde_json::json!({"op": "delete", "id": 20}))),
            (1, None),
        ] {
            apply_row_click(&entries, row, click, &mut ids, &mut idx, &mut anchor);
            let frames = delete_commands(&resolve_delete_targets(&entries, &ids, idx, true));
            let payload: Option<serde_json::Value> = match frames.as_slice() {
                [] => None,
                [KernelCommand::Summon { tool_id: 20, payload }] => Some(serde_json::from_str(payload).unwrap()),
                _ => panic!("unexpected delete command"),
            };
            assert_eq!(payload, expected);
        }
    }

    #[test]
    fn select_all_across_pages_preserves_every_id_in_bounded_frames() {
        assert!(delete_commands(&[]).is_empty());
        let ids: Vec<i64> = (1..=2001).collect();
        let selected = ids.iter().copied().collect();
        let targets = resolve_delete_targets(&[], &selected, 0, false);
        let frames = delete_commands(&targets);
        assert_eq!(frames.len(), 3);
        for (frame, expected) in frames.iter().zip(ids.chunks(1000)) {
            let KernelCommand::Summon { tool_id: 20, payload } = frame else { panic!("wrong clipboard command") };
            let body: serde_json::Value = serde_json::from_str(payload).unwrap();
            assert_eq!(body["op"], "delete");
            if expected.len() == 1 {
                assert_eq!(body["id"], expected[0]);
            } else {
                assert_eq!(body["ids"], serde_json::json!(expected));
            }
        }
    }

    #[test]
    fn burst_only_launches_last_search_after_quiet_period() {
        let mut requests = Requests::default();
        let start = Instant::now();
        for i in 0..5000 {
            let now = start + Duration::from_millis(i);
            requests.schedule(0, now + SEARCH_DELAY);
            assert!(requests.start(now).is_none());
        }
        let last = start + Duration::from_millis(4999);
        assert!(requests.start(last + SEARCH_DELAY - Duration::from_millis(1)).is_none());
        assert_eq!(requests.start(last + SEARCH_DELAY), Some((5000, 0)));
        assert!(requests.finish(5000));
        assert!(requests.start(last + SEARCH_DELAY).is_none());
    }

    #[test]
    fn slow_page_coalesces_and_stale_outcomes_cannot_finish_latest() {
        let now = Instant::now();
        for outcome in [
            KernelIpcOutcome::Ack { seq: 1, status: KernelStatus::Ok },
            KernelIpcOutcome::Ack { seq: 1, status: KernelStatus::Busy },
            KernelIpcOutcome::TransportError { seq: 1, pipe: String::new(), message: String::new() },
        ] {
            let mut requests = Requests::default();
            requests.schedule(78, now);
            let (old, _) = requests.start(now).unwrap();
            for i in (0..5000).rev() {
                requests.schedule(i, now);
                assert!(requests.start(now).is_none());
            }
            let result = ack(outcome);
            assert!(requests.finish(old).then_some(result).is_none());
            let (latest, cursor) = requests.start(now).unwrap();
            assert_eq!((latest, cursor), (5001, 0));
            assert!(!requests.finish(old));
            assert!(requests.finish(latest));
            assert!(requests.start(now).is_none());
        }
    }

    #[test]
    fn mutation_reload_keeps_new_preview_and_cannot_replace_new_search() {
        let mut requests = Requests::default();
        let now = Instant::now();
        let command = requests.advance();
        requests.command = command;
        let preview = requests.advance();
        requests.preview = preview;
        assert!(requests.refresh_after_ack(command, now));
        assert_eq!(requests.start(now), Some((command, 0)));
        assert_eq!((requests.preview, requests.revision), (preview, preview));
        requests.schedule(0, now + SEARCH_DELAY);
        assert_eq!(requests.preview, 0);
        assert!(!requests.refresh_after_ack(command, now));
        assert!(!requests.finish(command));
        assert!(requests.start(now).is_none());
    }

    #[test]
    fn utf8_limit_rejects_whole_input_without_splitting() {
        let mut query = "a".repeat(509);
        assert!(!replace_query(&mut query, "a".repeat(509) + "界x"));
        assert_eq!(query.len(), 509);
        assert!(replace_query(&mut query, "a".repeat(509) + "界"));
        assert!(!replace_query(&mut query, "a".repeat(513)));
        assert_eq!(query.len(), 512);
        assert_eq!(query.pop(), Some('界'));
    }

    #[test]
    fn superseded_toggle_clears_lock_and_requests_ui_refresh() {
        let mut requests = Requests::default();
        let now = Instant::now();
        let rev = requests.advance();
        requests.command = rev;
        requests.monitor_toggle_rev = rev;
        // A list search supersedes `command`, but the in-flight toggle must still unlock on completion.
        requests.schedule(0, now);
        assert_eq!(requests.command, 0);
        assert!(requests.complete_toggle(rev, Some(ToggleRollback::Monitor(false))));
        assert_eq!(requests.monitor_toggle_rev, 0);
        assert!(!requests.complete_toggle(rev, Some(ToggleRollback::Monitor(false))));
    }

    #[test]
    fn command_ack_maps_ipc_errors_and_guards_mutation_refresh() {
        assert_eq!(
            ack(KernelIpcOutcome::Ack { seq: 1, status: KernelStatus::Ok }),
            Ok(())
        );
        assert_eq!(
            ack(KernelIpcOutcome::Ack { seq: 2, status: KernelStatus::Busy }),
            Err(ClipboardStatus::HostBusy)
        );
        assert_eq!(
            ack(KernelIpcOutcome::Ack { seq: 3, status: KernelStatus::InvalidArgument }),
            Err(ClipboardStatus::InvalidRequest)
        );
        assert_eq!(
            ack(KernelIpcOutcome::Ack { seq: 4, status: KernelStatus::NotRegistered }),
            Err(ClipboardStatus::ModuleDisabled)
        );
        assert_eq!(
            ack(KernelIpcOutcome::Ack { seq: 5, status: KernelStatus::Unsupported }),
            Err(ClipboardStatus::Unsupported)
        );
        assert_eq!(
            ack(KernelIpcOutcome::TransportError {
                seq: 6,
                pipe: String::new(),
                message: "offline".into(),
            }),
            Err(ClipboardStatus::ServiceOffline)
        );

        let mut requests = Requests::default();
        let now = Instant::now();
        let gen0 = requests.local_mutation_gen();
        let rev = requests.advance();
        requests.command = rev;
        let gen1 = requests.note_local_mutation();
        assert_eq!(gen1, gen0 + 1);
        assert!(requests.refresh_after_ack(rev, now));
        assert_eq!(requests.start(now), Some((rev, 0)));
        assert!(requests.finish(rev));
        // A stale delete/clear ACK cannot trigger a refresh once a newer command arrived.
        let newer = requests.advance();
        requests.command = newer;
        assert!(!requests.refresh_after_ack(rev, now));
    }
}
