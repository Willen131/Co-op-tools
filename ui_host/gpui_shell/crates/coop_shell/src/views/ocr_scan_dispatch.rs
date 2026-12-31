// Purpose: Prepare the OCR result watcher without blocking the workbench's first paint.
// Entry: OcrView::dispatch_scan, after an image was accepted and scanning state published.
// Scope: Current OCR generation only; translation and application startup are not changed.
// Ownership: Pending watcher and cancellation handle are per job, never shared across images.
// Thread: Filesystem subscription and result wait off-thread; only the UI thread queues IPC.
// Failure: Superseded watches drop without dispatch; setup or transport failures close the job.

use super::{cleanup_job_dir_after_read, job_dir_for, lease, CancelFlag, Context, JobWatcher, KernelCommand,
    KernelIpcOutcome, KernelStatus, OcrRightTab, OcrStatus, OcrView, ScanGeneration, OCR_TOOL_ID};
use std::time::Duration;

#[derive(Clone, Copy)]
enum Admission { Obsolete, Hidden, Current }

impl ScanGeneration {
    fn pending_scan(&self, expected: u64, awaiting: bool, cancelled: bool, hidden: bool) -> Admission {
        if !self.job_is_current(expected) || !awaiting || cancelled {
            Admission::Obsolete
        } else if hidden {
            Admission::Hidden
        } else {
            Admission::Current
        }
    }
}

enum Prepared<W, R> { Obsolete, Hidden, Failed, Started(W, R) }

// Only a current, successfully subscribed job may be enqueued on the host's ordered IPC queue.
fn dispatch_if_ready<W, E, R>(admission: Admission, watcher: Result<W, E>, send: impl FnOnce() -> R) -> Prepared<W, R> {
    match admission {
        Admission::Obsolete => return Prepared::Obsolete,
        Admission::Hidden => return Prepared::Hidden,
        Admission::Current => {}
    }
    match watcher {
        Ok(w) => Prepared::Started(w, send()),
        Err(_) => Prepared::Failed,
    }
}

impl OcrView {
    pub(super) fn dispatch_scan(&mut self, job_id: String, payload: String, cancel: CancelFlag, cx: &mut Context<Self>) {
        let generation = self.scan_gen.job();
        let data_dir = self.ctx.data_dir.clone();
        let job_dir = job_dir_for(&data_dir, &job_id);
        let watch_root = data_dir.clone();
        let watch_cancel = cancel.clone();
        let subscription = cx.background_executor().spawn(async move {
            JobWatcher::subscribe(&watch_root, &job_id, watch_cancel)
        });
        let translate_snip = self.screenshot.is_some()
            && self.active_image_path.as_deref()
                .and_then(|p| p.file_name()).and_then(|s| s.to_str())
                .is_some_and(|s| s.starts_with("CoopTools-Snip-Translate-{"));
        cx.spawn(async move |this, cx| {
            let watcher = subscription.await;
            let launch = this.update(cx, |this, cx| {
                // A pending initial reveal is logically visible. Checking IsWindowVisible here
                // would drop a legitimate first launch; a standby hide is explicitly recorded.
                let awaiting = this.ocr_busy && !this.translate_busy && this.active_tool_id.is_none();
                let admission = this.scan_gen.pending_scan(generation, awaiting, cancel.is_cancelled(),
                    crate::standby::is_hidden(this.window_id, cx));
                match dispatch_if_ready(admission, watcher, || {
                    this.active_tool_id = Some(OCR_TOOL_ID);
                    this.ctx.ipc.submit(KernelCommand::Summon { tool_id: OCR_TOOL_ID, payload })
                }) {
                    Prepared::Started(w, req) => Some((w, req)),
                    Prepared::Obsolete => None,
                    Prepared::Hidden => {
                        this.prepare_close(cx);
                        None
                    }
                    Prepared::Failed => {
                        this.ocr_busy = false;
                        this.active_cancel = None;
                        this.scan_gen.invalidate();
                        this.status = OcrStatus::ActionFailed;
                        cx.notify();
                        None
                    }
                }
            });
            let Ok(Some((watcher, req))) = launch else { return };
            match req.await {
                KernelIpcOutcome::Ack {
                    status: KernelStatus::Ok,
                    ..
                } => {
                    let awaited = cx
                        .background_executor()
                        .spawn(async move { watcher.wait_for_result(Duration::from_secs(30)) })
                        .await;
                    let cleanup_data = data_dir.clone();
                    let cleanup_dir = job_dir.clone();
                    cx.background_executor()
                        .spawn(async move { cleanup_job_dir_after_read(&cleanup_data, &cleanup_dir); })
                        .detach();
                    let _ = this.update(cx, |this, cx| {
                        if !this.scan_gen.job_is_current(generation) {
                            return;
                        }
                        this.ocr_busy = false;
                        this.active_tool_id = None;
                        this.active_cancel = None;
                        this.scan_gen.invalidate();
                        match awaited {
                            Ok(res) => {
                                let translate = translate_snip && res.status == "ok" && !res.text.trim().is_empty();
                                this.apply_ocr_result(res);
                                if translate
                                    && this.screenshot.as_ref().is_some_and(lease::Screenshot::is_held)
                                    && this.active_image_path.as_deref()
                                        == Some(std::path::Path::new(this.image_path_input.trim()))
                                {
                                    this.right_tab = OcrRightTab::Translate;
                                    this.request_translation(true, cx);
                                }
                            }
                            Err(err) => this.status = OcrStatus::from_io_error(&err),
                        }
                        cx.notify();
                    });
                }
                KernelIpcOutcome::Ack { status, .. } => {
                    cancel.cancel();
                    let _ = this.update(cx, |this, cx| {
                        if !this.scan_gen.job_is_current(generation) {
                            return;
                        }
                        this.ocr_busy = false;
                        this.active_tool_id = None;
                        this.active_cancel = None;
                        this.scan_gen.invalidate();
                        this.status = OcrStatus::from_kernel_status(status);
                        cx.notify();
                    });
                }
                KernelIpcOutcome::TransportError { .. } => {
                    cancel.cancel();
                    let _ = this.update(cx, |this, cx| {
                        if !this.scan_gen.job_is_current(generation) {
                            return;
                        }
                        this.ocr_busy = false;
                        this.active_tool_id = None;
                        this.active_cancel = None;
                        this.scan_gen.invalidate();
                        this.status = OcrStatus::ServiceOffline;
                        cx.notify();
                    });
                }
            }
        }).detach();
    }
}

#[cfg(test)]
mod tests {
    use super::{dispatch_if_ready, Prepared, ScanGeneration};

    #[test]
    fn stale_cancelled_or_replaced_watch_never_queues_or_fails_the_new_job() {
        let mut scan = ScanGeneration::default();
        let stale = scan.job();
        scan.invalidate();
        for (id, awaiting, cancelled) in [(stale, true, false), (scan.job(), true, true), (scan.job(), false, false)] {
            let admission = scan.pending_scan(id, awaiting, cancelled, false);
            assert!(matches!(dispatch_if_ready(admission, Ok::<_, ()>(23), || panic!("stale dispatch")), Prepared::Obsolete));
            assert!(matches!(dispatch_if_ready(admission, Err::<(), _>("late failure"), || panic!("stale error")), Prepared::Obsolete));
        }
    }

    #[test]
    fn hidden_current_request_closes_but_hidden_stale_request_leaves_replacement_alone() {
        let mut scan = ScanGeneration::default();
        let old = scan.job();
        scan.invalidate();
        let current = scan.pending_scan(scan.job(), true, false, true);
        assert!(matches!(dispatch_if_ready(current, Ok::<_, ()>(23), || panic!("hidden dispatch")), Prepared::Hidden));
        let stale = scan.pending_scan(old, true, false, true);
        assert!(matches!(dispatch_if_ready(stale, Ok::<_, ()>(23), || panic!("stale dispatch")), Prepared::Obsolete));
    }

    #[test]
    fn failed_subscription_never_queues_an_unobservable_job() {
        let scan = ScanGeneration::default();
        let ready = scan.pending_scan(scan.job(), true, false, false);
        let result = dispatch_if_ready(ready, Err::<(), _>("subscribe failed"), || panic!("missing watcher"));
        assert!(matches!(result, Prepared::Failed));
    }

    #[test]
    fn current_subscription_retains_the_watcher_and_exactly_one_reply() {
        let mut scan = ScanGeneration::default();
        let request = scan.job();
        scan.restart_animation(); // A focus/animation wake does not replace the OCR job.
        let ready = scan.pending_scan(request, true, false, false);
        let mut sends = 0;
        let result = dispatch_if_ready(ready, Ok::<_, ()>(23), || { sends += 1; 42 });
        assert!(matches!(result, Prepared::Started(23, 42)));
        assert_eq!(sends, 1);
    }
}
