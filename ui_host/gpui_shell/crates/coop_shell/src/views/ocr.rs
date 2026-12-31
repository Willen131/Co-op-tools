// Purpose: Translucent dual-pane OCR Workbench GPUI view with live scanline, box highlight, markdown & translation.
// Entry: OcrView, open_ocr(), AuxiliarySurfaceView impl for AuxiliarySurfaceKind::Ocr.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/ocr.rs (NU03).
// Ownership: Owns image path, editable OCR text/Markdown, highlighted block, async jobs, and outbound consent modal.
// Thread: UI-Thread GPUI render/events; Kernel.v1 IPC and directory watcher run off UI thread.
// Failure: Friendly empty state on no_text; offline lock fails closed; outbound translation defaults to cancel.

#[path = "ocr_i18n.rs"]
mod i18n_local;
#[path = "ocr_lease.rs"]
mod lease;
#[path = "ocr_model.rs"]
pub mod model;
#[path = "ocr_panels.rs"]
mod panels;
#[path = "ocr_scan_dispatch.rs"]
mod scan_dispatch;

use std::cell::RefCell;
use std::path::PathBuf;
use std::time::Duration;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, App, AppContext as _, ClipboardItem, Context, FocusHandle, Focusable, InteractiveElement, IntoElement,
    KeyDownEvent, ParentElement, PathPromptOptions, Render, StatefulInteractiveElement as _, Styled as _, Window,
};

use crate::kernel_ipc::{KernelCommand, KernelIpcOutcome, KernelStatus};
use crate::primitives::coop_keycap_row;
use crate::theme::apply_gpui_theme;
use crate::typography::CoopTypographyExt;
use crate::views::translator::client::{
    build_image_translate_payload, build_ocr_payload, build_text_translate_payload, cleanup_job_dir,
    cleanup_job_dir_after_read, is_online_engine, is_valid_local_image_path, job_dir_for, next_job_id,
    open_region_language_settings, parse_glossary_lines, resolve_safe_overlay_path,
    set_own_window_title, CancelFlag, JobWatcher, OcrTranslateResult, MAX_ENGINES_PER_REQUEST,
    OCR_TOOL_ID, TRANSLATE_TOOL_ID,
};
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};
use crate::win32_host::{apply_mica_to_own_window, build_auxiliary_window_options};

use i18n_local::{format_status, window_title, OcrStatus};
use model::{
    advance_scanline_phase, has_no_text_result, is_offline_locked, make_consent_preview, OcrInputField, OcrRightTab,
    PendingOutboundConsent, WorkbenchLayout, FOOTER_HEIGHT, PANE_GAP,
};

const OCR_WIN_W: f32 = 980.0;
const OCR_WIN_H: f32 = 650.0;

struct PendingOcrOpen {
    want_show: bool,
    ctx: Option<SharedShellContext>,
    path: Option<PathBuf>,
}

thread_local! {
    static OPENING_OCR: RefCell<Option<PendingOcrOpen>> = const { RefCell::new(None) };
}

struct OpeningOcrGuard;

impl OpeningOcrGuard {
    fn begin(ctx: &SharedShellContext, path: &Option<PathBuf>) -> Option<Self> {
        OPENING_OCR.with(|slot| {
            let mut slot = slot.borrow_mut();
            if let Some(pending) = slot.as_mut() {
                if !ctx.prewarming {
                    pending.want_show = true;
                    pending.ctx = Some(ctx.clone());
                    if path.is_some() || pending.path.is_none() {
                        pending.path = path.clone();
                    }
                }
                return None;
            }
            *slot = Some(PendingOcrOpen {
                want_show: false,
                ctx: None,
                path: None,
            });
            Some(Self)
        })
    }

    fn take_pending_real(&self) -> Option<PendingOcrOpen> {
        OPENING_OCR.with(|slot| {
            let mut slot = slot.borrow_mut();
            let pending = slot.as_mut()?;
            if !pending.want_show {
                return None;
            }
            Some(PendingOcrOpen {
                want_show: std::mem::take(&mut pending.want_show),
                ctx: pending.ctx.take(),
                path: pending.path.take(),
            })
        })
    }
}

impl Drop for OpeningOcrGuard {
    fn drop(&mut self) {
        OPENING_OCR.with(|slot| slot.borrow_mut().take());
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum OcrMenu {
    Language,
    Engine,
    Tier,
}

struct PendingScan {
    job_id: String,
    payload: String,
    cancel: CancelFlag,
}

#[derive(Default)]
struct ScanGeneration { job: u64, animation: u64 }
impl ScanGeneration {
    fn restart_animation(&mut self) -> u64 { self.animation = self.animation.wrapping_add(1); self.animation }
    fn invalidate(&mut self) { self.job = self.job.wrapping_add(1); self.restart_animation(); }
    fn job(&self) -> u64 { self.job }
    fn job_is_current(&self, token: u64) -> bool { self.job == token }
    fn animation_is_current(&self, token: u64) -> bool { self.animation == token }
}

use crate::views::clipboard::fields::{Edit, Field};
pub struct OcrView {
    path_edit: Field,
    text_edit: Field,
    markdown_edit: Field,
    glossary_edit: Field,
    open_menu: Option<OcrMenu>,
    picker_generation: u64,
    window_id: gpui_kit::WindowId,
    ctx: SharedShellContext,
    title: String,
    image_path_input: String,
    active_image_path: Option<PathBuf>,
    screenshot: Option<lease::Screenshot>,
    recognized_text: String,
    markdown_text: String,
    glossary_text: String,
    ocr_lang: &'static str,
    ocr_engine: &'static str,
    ocr_tier: &'static str,
    target_lang: &'static str,
    enabled_engines: Vec<&'static str>,
    online_session_confirmed: bool,
    right_tab: OcrRightTab,
    active_field: OcrInputField,
    selected_block: Option<usize>,
    ocr_busy: bool,
    translate_busy: bool,
    scan_phase: f32,
    scan_gen: ScanGeneration,
    active_tool_id: Option<u16>,
    active_cancel: Option<CancelFlag>,
    last_job_dir: Option<PathBuf>,
    ocr_result: Option<OcrTranslateResult>,
    translate_result: Option<OcrTranslateResult>,
    overlay_image_path: Option<PathBuf>,
    no_text_empty: bool,
    pending_consent: Option<PendingOutboundConsent>,
    focus_handle: FocusHandle,
    _activation_sub: gpui_kit::Subscription,
    applied_backdrop_dark: Option<bool>,
    offline_locked_cached: bool,
    editors_pristine: bool,
    status: OcrStatus,
}

impl Drop for OcrView {
    fn drop(&mut self) {
        if let Some(cancel) = self.active_cancel.take() {
            cancel.cancel();
        }
        if let Some(tool_id) = self.active_tool_id.take() {
            let _ = self.ctx.ipc.submit(KernelCommand::Dismiss { tool_id });
        }
        if let Some(dir) = self.last_job_dir.take() {
            cleanup_job_dir(&self.ctx.data_dir, &dir);
        }
    }
}

fn reuse_ocr_window(ctx: &SharedShellContext, path: &Option<PathBuf>, cx: &mut App) -> bool {
    let Some(handle) = AuxiliarySurfaceKind::Ocr.window(cx) else {
        return false;
    };
    if ctx.prewarming {
        return true;
    }
    handle
        .update(cx, |root, window, cx| {
            let Ok(root) = root.downcast::<gpui_kit::base::Root>() else {
                return false;
            };
            let Ok(view) = root.read(cx).view().clone().downcast::<OcrView>() else {
                return false;
            };
            let target = path.clone();
            let pending_scan = view.update(cx, |this, cx| {
                this.apply_context(ctx, cx);
                this.activate_for_real_staged(target, window, cx)
            });
            crate::standby::reveal_after_frame(window, cx);
            if let Some(scan) = pending_scan {
                view.update(cx, |this, cx| {
                    this.dispatch_scan(scan.job_id, scan.payload, scan.cancel, cx);
                });
            }
            true
        })
        .unwrap_or(false)
}

pub fn open_ocr(ctx: SharedShellContext, path: Option<PathBuf>, cx: &mut App) {
    if reuse_ocr_window(&ctx, &path, cx) {
        return;
    }
    let Some(opening) = OpeningOcrGuard::begin(&ctx, &path) else {
        return;
    };
    let tokens = ctx.tokens();
    apply_gpui_theme(&tokens, cx);
    let title = window_title(&ctx.i18n);
    let mut opts = build_auxiliary_window_options(&title, OCR_WIN_W, OCR_WIN_H, !ctx.prewarming, cx);
    opts.window_min_size = Some(gpui_kit::size(px(model::MIN_WIDTH), px(model::MIN_HEIGHT)));
    crate::views::prepare_window(&ctx, &mut opts);

    let prewarming = ctx.prewarming;
    let initial_ctx = ctx.clone();
    let initial_path = path;
    let task = gpui_kit::open_window(opts, cx, move |window, cx| {
        crate::views::install_close_handler(window, cx);
        let view = cx.new(|cx| OcrView::new(initial_ctx, initial_path, prewarming, window, cx));
        // GPUI has one close callback. Keep standby's registered HWND and
        // route native close through the same dismissal as the title button.
        let weak = view.downgrade();
        window.on_window_should_close(cx, move |window, cx| {
            let _ = weak.update(cx, |this, cx| {
                this.clear_compositions(window, cx);
                this.prepare_close(cx);
            });
            if crate::standby::enabled(cx) {
                crate::views::dismiss(window, cx);
                false
            } else {
                true
            }
        });
        if let Some(pending) = opening.take_pending_real() {
            let next_ctx = pending.ctx;
            let next_path = pending.path;
            let pending_scan = view.update(cx, |this, cx| {
                if let Some(c) = &next_ctx {
                    this.apply_context(c, cx);
                }
                this.activate_for_real_staged(next_path, window, cx)
            });
            crate::standby::reveal_after_frame(window, cx);
            if let Some(scan) = pending_scan {
                view.update(cx, |this, cx| {
                    this.dispatch_scan(scan.job_id, scan.payload, scan.cancel, cx);
                });
            }
        }
        view
    });
    cx.spawn(async move |_cx| {
        if let Err(err) = task.await {
            crate::trace(&format!("ocr open_window failed: {err:?}"));
            eprintln!("ocr open_window failed: {err:?}");
        }
    })
    .detach();
}

impl OcrView {
    pub fn new(
        ctx: SharedShellContext,
        initial_path: Option<PathBuf>,
        prewarming: bool,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Self {
        let title = window_title(&ctx.i18n);
        let tokens = ctx.tokens();
        let applied_backdrop_dark = apply_mica_to_own_window(&title, tokens.dark).then_some(tokens.dark);
        let offline_locked_cached = is_offline_locked(&ctx.data_dir, &ctx.settings);
        let window_id = window.window_handle().window_id();
        let focus_handle = cx.focus_handle();
        let _activation_sub = cx.observe_window_activation(window, |this, window, cx| {
            if !window.is_window_active() {
                this.clear_compositions(window, cx);
                if this.open_menu.take().is_some() {
                    cx.notify();
                }
            } else if this.ocr_busy {
                this.start_scanline_loop(cx);
            }
        });
        let (text_edit, markdown_edit) = Self::result_editors(&ctx.i18n, window, cx);
        let mut view = Self {
            open_menu: None,
            picker_generation: 0,
            glossary_edit: Field::new(
                &ctx.i18n,
                |i18n| i18n_local::glossary_placeholder(i18n).into(),
                2,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.active_field = OcrInputField::Glossary;
                    }
                    Edit::Changed(value) => {
                        this.glossary_text = value;
                    }
                    Edit::Submit => {}
                },
            ),
            markdown_edit,
            text_edit,
            path_edit: Field::new(
                &ctx.i18n,
                |i18n| i18n_local::text(i18n_local::OcrText::PathPlaceholder, i18n).into(),
                1,
                window,
                cx,
                |this, event, window, cx| match event {
                    Edit::Focus => {
                        this.active_field = OcrInputField::ImagePath;
                    }
                    Edit::Changed(value) => {
                        this.image_path_input = value;
                        this.invalidate_pickers();
                    }
                    Edit::Submit => {
                        if this.pending_consent.is_none() && this.open_menu.is_none() {
                            this.start_ocr_scan(window, cx);
                        }
                    }
                },
            ),
            window_id,
            ctx,
            title,
            image_path_input: String::new(),
            active_image_path: None,
            screenshot: None,
            recognized_text: String::new(),
            markdown_text: String::new(),
            glossary_text: String::new(),
            ocr_lang: "auto",
            ocr_engine: "auto",
            ocr_tier: "small",
            target_lang: "zh-CN",
            enabled_engines: vec!["glossary"],
            online_session_confirmed: false,
            right_tab: OcrRightTab::Text,
            active_field: OcrInputField::ImagePath,
            selected_block: None,
            ocr_busy: false,
            translate_busy: false,
            scan_phase: 0.0,
            scan_gen: ScanGeneration::default(),
            active_tool_id: None,
            active_cancel: None,
            last_job_dir: None,
            ocr_result: None,
            translate_result: None,
            overlay_image_path: None,
            no_text_empty: false,
            pending_consent: None,
            focus_handle,
            _activation_sub,
            applied_backdrop_dark,
            offline_locked_cached,
            editors_pristine: true,
            status: OcrStatus::Ready,
        };
        if !prewarming {
            if let Some(scan) = view.activate_for_real_staged(initial_path, window, cx) {
                view.dispatch_scan(scan.job_id, scan.payload, scan.cancel, cx);
            }
        }
        view
    }

    pub(super) fn clear_compositions(&self, window: &mut Window, cx: &mut App) {
        self.path_edit.clear_composition(&self.image_path_input, window, cx);
        self.text_edit.clear_composition(&self.recognized_text, window, cx);
        self.markdown_edit.clear_composition(&self.markdown_text, window, cx);
        self.glossary_edit.clear_composition(&self.glossary_text, window, cx);
    }

    fn ensure_backdrop(&mut self) {
        let dark = self.ctx.tokens().dark;
        if self.applied_backdrop_dark != Some(dark) && apply_mica_to_own_window(&self.title, dark) {
            self.applied_backdrop_dark = Some(dark);
        }
    }

    fn activate_for_real_staged(
        &mut self,
        path: Option<PathBuf>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Option<PendingScan> {
        self.ensure_backdrop();
        self.clear_compositions(window, cx);
        self.focus_handle.focus(window, cx);
        self.invalidate_pickers();
        self.pending_consent = None;
        if let Some(p) = path {
            let s = p.to_string_lossy().to_string();
            if is_valid_local_image_path(&s) {
                self.image_path_input = s;
                return self.prepare_ocr_scan(window, cx);
            }
        }
        if self.ocr_busy {
            self.start_scanline_loop(cx);
        }
        cx.notify();
        None
    }
}

impl OcrView {
    fn release_screenshot(&mut self) {
        if self.screenshot.take().is_some() {
            if self.active_image_path.as_deref() == Some(std::path::Path::new(self.image_path_input.trim())) {
                self.image_path_input.clear();
            }
            self.active_image_path = None;
        }
    }

    fn invalidate_pickers(&mut self) {
        self.open_menu = None;
        self.picker_generation = self.picker_generation.wrapping_add(1);
    }

    fn choose_image(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.invalidate_pickers();
        let generation = self.picker_generation;
        let request = cx.prompt_for_paths(PathPromptOptions {
            files: true,
            directories: false,
            multiple: false,
            prompt: Some(i18n_local::text(i18n_local::OcrText::ChooseImage, &self.ctx.i18n).into()),
        });
        cx.spawn_in(window, async move |this, cx| {
            let response = request.await;
            let _ = this.update_in(cx, |this, window, cx| {
                // A hidden standby window may already have been reused for a screenshot.
                if this.picker_generation != generation || this.pending_consent.is_some() {
                    return;
                }
                let paths = match response {
                    Ok(Ok(Some(paths))) => paths,
                    Ok(Ok(None)) => return,
                    _ => {
                        this.status = OcrStatus::ActionFailed;
                        cx.notify();
                        return;
                    }
                };
                let Some(path) = paths.first() else { return };
                let Some(path) = path.to_str().filter(|p| is_valid_local_image_path(p)) else {
                    this.status = OcrStatus::NeedImagePath;
                    cx.notify();
                    return;
                };
                this.image_path_input = path.to_owned();
                this.start_ocr_scan(window, cx);
            });
        })
        .detach();
    }

    fn prepare_close(&mut self, cx: &mut Context<Self>) {
        self.invalidate_pickers();
        self.scan_gen.invalidate();
        if self.ocr_busy || self.translate_busy {
            self.cancel_active_job(cx);
        }
        self.pending_consent = None;
        self.online_session_confirmed = false;
        self.release_screenshot();
        cx.notify();
    }

    pub(super) fn offline_locked(&self) -> bool {
        is_offline_locked(&self.ctx.data_dir, &self.ctx.settings)
    }

    pub(super) fn is_engine_enabled(&self, eng: &str) -> bool {
        self.enabled_engines.iter().any(|&e| e == eng)
    }

    fn clear_online_engines(&mut self) {
        self.enabled_engines.retain(|&e| !is_online_engine(e));
        if self.enabled_engines.is_empty() {
            self.enabled_engines.push("glossary");
        }
    }

    pub(super) fn toggle_engine(&mut self, eng: &'static str, cx: &mut Context<Self>) {
        if is_online_engine(eng) && self.offline_locked() {
            self.clear_online_engines();
            self.online_session_confirmed = false;
            self.status = OcrStatus::OfflineLocked;
            cx.notify();
            return;
        }
        if let Some(pos) = self.enabled_engines.iter().position(|&e| e == eng) {
            self.enabled_engines.remove(pos);
        } else if self.enabled_engines.len() >= MAX_ENGINES_PER_REQUEST {
            self.status = OcrStatus::MaxEnginesSelected;
            cx.notify();
            return;
        } else {
            self.enabled_engines.push(eng);
        }
        cx.notify();
    }

    pub(super) fn selected_engines(&self) -> Vec<&'static str> {
        let locked = self.offline_locked();
        let mut out: Vec<&'static str> = self
            .enabled_engines
            .iter()
            .copied()
            .filter(|&e| !locked || !is_online_engine(e))
            .take(MAX_ENGINES_PER_REQUEST)
            .collect();
        if out.is_empty() {
            out.push("glossary");
        }
        out
    }

    fn window_is_hidden_or_minimized(&self, cx: &App) -> bool {
        if crate::standby::is_hidden(self.window_id, cx) {
            return true;
        }
        #[cfg(windows)]
        {
            use windows::Win32::UI::WindowsAndMessaging::{IsIconic, IsWindowVisible};
            if let Some(hwnd) = crate::standby::hwnd_of(self.window_id, cx)
                .or_else(|| crate::win32_host::own_window(&self.title))
            {
                return unsafe { !IsWindowVisible(hwnd).as_bool() || IsIconic(hwnd).as_bool() };
            }
        }
        false
    }

    pub(super) fn cancel_active_job(&mut self, cx: &mut Context<Self>) {
        if let Some(cancel) = self.active_cancel.take() {
            cancel.cancel();
        }
        if let Some(tool_id) = self.active_tool_id.take() {
            let req = self.ctx.ipc.submit(KernelCommand::Dismiss { tool_id });
            cx.background_executor()
                .spawn(async move {
                    let _ = req.await;
                })
                .detach();
        }
        self.ocr_busy = false;
        self.translate_busy = false;
        self.scan_gen.invalidate();
        self.status = OcrStatus::Cancelled;
        cx.notify();
    }

    fn start_scanline_loop(&mut self, cx: &mut Context<Self>) {
        let gen_id = self.scan_gen.restart_animation();
        if !self.ocr_busy || self.window_is_hidden_or_minimized(cx) {
            return;
        }
        let reduced = self.ctx.reduced_motion;
        if reduced {
            self.scan_phase = advance_scanline_phase(0.0, 0.0, true);
            return;
        }
        cx.spawn(async move |this, cx| loop {
            cx.background_executor().timer(Duration::from_millis(24)).await;
            let keep_going = this
                .update(cx, |this, cx| {
                    if !this.ocr_busy
                        || !this.scan_gen.animation_is_current(gen_id)
                        || this.window_is_hidden_or_minimized(cx)
                    {
                        return false;
                    }
                    this.scan_phase = advance_scanline_phase(this.scan_phase, 0.022, false);
                    cx.notify();
                    true
                })
                .unwrap_or(false);
            if !keep_going {
                break;
            }
        })
        .detach();
    }

    fn scan_blocked(&self) -> bool {
        model::scan_blocked(self.ocr_busy, self.active_image_path.as_deref(), &self.image_path_input)
    }

    pub(super) fn start_ocr_scan(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if let Some(scan) = self.prepare_ocr_scan(window, cx) {
            self.dispatch_scan(scan.job_id, scan.payload, scan.cancel, cx);
        }
    }

    fn prepare_ocr_scan(&mut self, window: &mut Window, cx: &mut Context<Self>) -> Option<PendingScan> {
        // Check before invalidating a picker, cancelling IPC or advancing scan_gen.
        if self.scan_blocked() {
            return None;
        }
        self.invalidate_pickers();
        let trimmed = self.image_path_input.trim().to_string();
        if !is_valid_local_image_path(&trimmed) {
            self.status = OcrStatus::NeedImagePath;
            cx.notify();
            return None;
        }
        if self.ocr_busy || self.translate_busy {
            self.cancel_active_job(cx);
        }
        // Fence old completions even if setting up this accepted request fails.
        self.scan_gen.invalidate();
        let path = PathBuf::from(&trimmed);
        if self.active_image_path.as_ref() != Some(&path) {
            // Transfer actual editor focus before dropping its handle; GPUI blurs
            // the window when its currently focused handle is released.
            if self.text_edit.is_focused(window, cx) || self.markdown_edit.is_focused(window, cx) {
                self.focus_handle.focus(window, cx);
            }
            self.screenshot = lease::borrow_screenshot(&path);
            self.active_image_path = Some(path);
            self.recognized_text.clear();
            self.markdown_text.clear();
            self.ocr_result = None;
            self.translate_result = None;
            self.overlay_image_path = None;
            // Field::sync preserves composition. Drop old editors and their subscriptions
            // so late edits and undo history cannot revive the previous document.
            if !self.editors_pristine {
                (self.text_edit, self.markdown_edit) = Self::result_editors(&self.ctx.i18n, window, cx);
                self.editors_pristine = true;
            }
        }
        self.no_text_empty = false;
        self.selected_block = None;
        self.pending_consent = None;

        let job_id = next_job_id("ocr");
        let payload = build_ocr_payload(&job_id, &trimmed, self.ocr_lang, self.ocr_engine, self.ocr_tier);
        let cancel = match CancelFlag::new() {
            Ok(c) => c,
            Err(_) => {
                self.status = OcrStatus::ActionFailed;
                cx.notify();
                return None;
            }
        };
        self.ocr_busy = true;
        self.scan_phase = 0.0;
        // There is no dispatched tool to dismiss while the watcher is being prepared.
        self.active_tool_id = None;
        self.active_cancel = Some(cancel.clone());
        self.status = OcrStatus::Scanning;
        self.start_scanline_loop(cx);
        cx.notify();
        Some(PendingScan { job_id, payload, cancel })
    }
}

impl OcrView {
    fn focus_result_editor(&mut self) {
        if self.right_tab == OcrRightTab::TableMarkdown && self.markdown_text.trim().is_empty() {
            self.right_tab = OcrRightTab::Text;
        }
        self.active_field = if self.right_tab == OcrRightTab::TableMarkdown {
            OcrInputField::MarkdownTable
        } else {
            OcrInputField::RecognizedText
        };
    }

    fn apply_ocr_result(&mut self, res: OcrTranslateResult) {
        if has_no_text_result(&res.status, &res.error, &res.text, res.blocks.len()) {
            self.no_text_empty = true;
            self.recognized_text.clear();
            self.markdown_text.clear();
            self.focus_result_editor();
            self.selected_block = None;
            self.ocr_result = Some(res);
            self.status = OcrStatus::NoTextFound;
            return;
        }
        match res.status.as_str() {
            "ok" => {
                self.no_text_empty = false;
                self.editors_pristine = false;
                self.recognized_text = res.text.clone();
                self.markdown_text = res.markdown.clone();
                self.selected_block = (!res.blocks.is_empty()).then_some(0);
                self.status = OcrStatus::Completed(res.backend.clone(), res.blocks.len());
                self.focus_result_editor();
                self.ocr_result = Some(res);
            }
            "missing_language" => {
                self.no_text_empty = false;
                self.ocr_result = Some(res);
                self.status = OcrStatus::MissingLanguage;
            }
            "cancelled" => {
                self.status = OcrStatus::Cancelled;
            }
            _ => {
                self.ocr_result = Some(res);
                self.status = OcrStatus::ActionFailed;
            }
        }
    }

    fn result_actions(&self) -> model::ResultActions {
        model::result_actions(
            &self.recognized_text,
            &self.markdown_text,
            &self.image_path_input,
            self.ocr_busy || self.translate_busy,
        )
    }

    pub(super) fn request_translation(&mut self, overlay_image: bool, cx: &mut Context<Self>) {
        let actions = self.result_actions();
        if self.ocr_busy || self.translate_busy {
            self.status = OcrStatus::HostBusy;
            cx.notify();
            return;
        }
        if overlay_image && !actions.translate_image {
            self.status = OcrStatus::NeedImagePath;
            cx.notify();
            return;
        }
        if !overlay_image && !actions.translate_text {
            self.status = OcrStatus::NeedText;
            cx.notify();
            return;
        }
        self.right_tab = OcrRightTab::Translate;
        let locked = self.offline_locked();
        let wants_online = self.enabled_engines.iter().any(|&e| is_online_engine(e));
        if locked && wants_online {
            self.clear_online_engines();
            self.online_session_confirmed = false;
            self.status = OcrStatus::OfflineLocked;
            cx.notify();
            return;
        }
        let engines = self.selected_engines();
        if engines.iter().any(|&e| is_online_engine(e)) {
            if self.online_session_confirmed {
                self.dispatch_translation(&engines, true, overlay_image, cx);
                return;
            }
            let preview_src = if overlay_image {
                self.image_path_input.as_str()
            } else {
                self.recognized_text.as_str()
            };
            self.pending_consent = Some(PendingOutboundConsent {
                engines,
                target_lang: self.target_lang,
                preview: make_consent_preview(preview_src, 180),
                overlay_image,
            });
            cx.notify();
            return;
        }
        self.dispatch_translation(&engines, false, overlay_image, cx);
    }

    pub(super) fn confirm_pending_outbound(&mut self, cx: &mut Context<Self>) {
        let Some(pending) = self.pending_consent.take() else {
            return;
        };
        if self.ocr_busy || self.translate_busy {
            self.status = OcrStatus::HostBusy;
            cx.notify();
            return;
        }
        if self.offline_locked() {
            self.online_session_confirmed = false;
            self.status = OcrStatus::OfflineLocked;
            cx.notify();
            return;
        }
        self.online_session_confirmed = true;
        self.dispatch_translation(&pending.engines, true, pending.overlay_image, cx);
    }

    pub(super) fn cancel_pending_outbound(&mut self, cx: &mut Context<Self>) {
        if self.pending_consent.take().is_some() {
            self.status = OcrStatus::OutboundCancelled;
            cx.notify();
        }
    }

    fn dispatch_translation(
        &mut self,
        engines: &[&str],
        online_allowed: bool,
        overlay_image: bool,
        cx: &mut Context<Self>,
    ) {
        let online_final = online_allowed && !self.offline_locked();
        let glossary = parse_glossary_lines(&self.glossary_text);
        let job_id = next_job_id(if overlay_image { "ocrpaint" } else { "ocrtr" });
        let payload = if overlay_image {
            build_image_translate_payload(
                &job_id,
                &self.image_path_input,
                self.ocr_lang,
                self.target_lang,
                self.ocr_engine,
                self.ocr_tier,
                engines,
                &glossary,
                online_final,
            )
        } else {
            build_text_translate_payload(
                &job_id,
                &self.recognized_text,
                self.ocr_lang,
                self.target_lang,
                engines,
                &glossary,
                online_final,
            )
        };
        if let Some(prev) = self.last_job_dir.take() {
            cleanup_job_dir(&self.ctx.data_dir, &prev);
        }
        self.overlay_image_path = None;
        let cancel = match CancelFlag::new() {
            Ok(c) => c,
            Err(_) => {
                self.status = OcrStatus::ActionFailed;
                cx.notify();
                return;
            }
        };
        let watcher = match JobWatcher::subscribe(&self.ctx.data_dir, &job_id, cancel.clone()) {
            Ok(w) => w,
            Err(_) => {
                self.status = OcrStatus::ActionFailed;
                cx.notify();
                return;
            }
        };
        let job_dir = job_dir_for(&self.ctx.data_dir, &job_id);
        let data_dir = self.ctx.data_dir.clone();
        self.translate_busy = true;
        self.active_tool_id = Some(TRANSLATE_TOOL_ID);
        self.active_cancel = Some(cancel.clone());
        self.right_tab = OcrRightTab::Translate;
        self.status = OcrStatus::Translating;
        self.scan_gen.invalidate();
        let generation = self.scan_gen.job();
        cx.notify();

        let req = self.ctx.ipc.submit(KernelCommand::Summon {
            tool_id: TRANSLATE_TOOL_ID,
            payload,
        });
        cx.spawn(async move |this, cx| match req.await {
            KernelIpcOutcome::Ack {
                status: KernelStatus::Ok,
                ..
            } => {
                let awaited = cx
                    .background_executor()
                    .spawn(async move { watcher.wait_for_result(Duration::from_secs(30)) })
                    .await;
                let mut updated = false;
                let _ = this.update(cx, |this, cx| {
                    updated = true;
                    if !this.scan_gen.job_is_current(generation) {
                        cleanup_job_dir(&data_dir, &job_dir);
                        return;
                    }
                    this.translate_busy = false;
                    this.active_tool_id = None;
                    this.active_cancel = None;
                    this.scan_gen.invalidate();
                    match awaited {
                        Ok(res) => {
                            let overlay = resolve_safe_overlay_path(&job_dir, &res.overlay);
                            this.overlay_image_path = overlay.clone();
                            if overlay.is_some() {
                                this.last_job_dir = Some(job_dir.clone());
                            } else {
                                cleanup_job_dir(&data_dir, &job_dir);
                            }
                            this.status = match res.status.as_str() {
                                "ok" => OcrStatus::Translated(res.selected.clone()),
                                "missing_language" => OcrStatus::MissingLanguage,
                                "cancelled" => OcrStatus::Cancelled,
                                _ => res
                                    .translations
                                    .iter()
                                    .find(|t| !t.error.is_empty())
                                    .map(|t| t.error.clone())
                                    .or_else(|| (!res.error.is_empty()).then(|| res.error.clone()))
                                    .map(OcrStatus::EngineError)
                                    .unwrap_or(OcrStatus::ActionFailed),
                            };
                            this.translate_result = Some(res);
                        }
                        Err(err) => {
                            cleanup_job_dir(&data_dir, &job_dir);
                            this.status = OcrStatus::from_io_error(&err);
                        }
                    }
                    cx.notify();
                });
                if !updated {
                    cleanup_job_dir(&data_dir, &job_dir);
                }
            }
            KernelIpcOutcome::Ack { status, .. } => {
                cancel.cancel();
                let _ = this.update(cx, |this, cx| {
                    if !this.scan_gen.job_is_current(generation) {
                        return;
                    }
                    this.translate_busy = false;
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
                    this.translate_busy = false;
                    this.active_tool_id = None;
                    this.active_cancel = None;
                    this.scan_gen.invalidate();
                    this.status = OcrStatus::ServiceOffline;
                    cx.notify();
                });
            }
        })
        .detach();
    }
}

impl OcrView {
    fn select_region(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if self.ocr_busy || self.translate_busy || self.pending_consent.is_some() {
            self.status = OcrStatus::HostBusy;
            cx.notify();
            return;
        }
        self.invalidate_pickers();
        let generation = self.picker_generation;
        let ipc = self.ctx.ipc.clone();
        window.minimize_window();
        let request = ipc.submit(KernelCommand::Summon {
            tool_id: OCR_TOOL_ID,
            payload: "region".into(),
        });
        cx.spawn_in(window, async move |this, cx| {
            let mut outcome = request.await;
            if matches!(
                outcome,
                KernelIpcOutcome::Ack {
                    status: KernelStatus::Unsupported | KernelStatus::InvalidArgument,
                    ..
                }
            ) {
                // Older hosts expose OCR through the Snip action bar.
                outcome = ipc
                    .submit(KernelCommand::Summon {
                        tool_id: 7,
                        payload: String::new(),
                    })
                    .await;
            }
            if !outcome.is_ok() {
                let _ = this.update_in(cx, |this, window, cx| {
                    if generation != this.picker_generation {
                        return;
                    }
                    this.status = match outcome {
                        KernelIpcOutcome::Ack { status, .. } => OcrStatus::from_kernel_status(status),
                        _ => OcrStatus::ServiceOffline,
                    };
                    window.activate_window();
                    cx.notify();
                });
            }
        })
        .detach();
    }

    fn pin_translation(&mut self, cx: &mut Context<Self>) {
        let Some(path) = self.overlay_image_path.as_ref() else {
            return;
        };
        if !path.is_absolute()
            || path.file_name().and_then(|s| s.to_str()) != Some("translated.png")
            || path.parent() != self.last_job_dir.as_deref()
            || !path.is_file()
        {
            self.status = OcrStatus::ActionFailed;
            cx.notify();
            return;
        }
        let generation = self.scan_gen.job();
        let request = self.ctx.ipc.submit(KernelCommand::Summon {
            tool_id: 10,
            payload: format!("file {}", path.display()),
        });
        cx.spawn(async move |this, cx| {
            let result = request.await;
            let _ = this.update(cx, |this, cx| {
                if !this.scan_gen.job_is_current(generation) {
                    return;
                }
                this.status = if result.is_ok() {
                    OcrStatus::Pinned
                } else {
                    OcrStatus::ActionFailed
                };
                cx.notify();
            });
        })
        .detach();
    }

    fn copy_table(&mut self, cx: &mut Context<Self>) {
        let (plain, html) = model::table_clipboard(&self.markdown_text);
        self.status = if crate::win32_shell_ops::write_clipboard_text_and_html(&plain, &html) {
            OcrStatus::CopiedTable
        } else {
            OcrStatus::ActionFailed
        };
        cx.notify();
    }

    fn export_csv(&mut self, cx: &mut Context<Self>) {
        let request = cx.prompt_for_new_path(&self.ctx.data_dir, Some("table.csv"));
        let markdown = self.markdown_text.clone();
        self.invalidate_pickers();
        let generation = self.picker_generation;
        cx.spawn(async move |this, cx| {
            let reply = request.await;
            if !this
                .update(cx, |this, _| this.picker_generation == generation)
                .unwrap_or(false)
            {
                return;
            }
            let status = match reply {
                Ok(Ok(None)) => return,
                Ok(Ok(Some(mut path))) => {
                    cx.background_executor()
                        .spawn(async move {
                            use std::io::Write;
                            let mut options = std::fs::File::options();
                            options.write(true);
                            if path.extension().is_none() {
                                path.set_extension("csv");
                                options.create_new(true);
                            } else if path.extension().is_some_and(|ext| ext.eq_ignore_ascii_case("csv")) {
                                options.create(true).truncate(true);
                            } else {
                                return OcrStatus::ActionFailed;
                            }
                            let csv = model::table_csv(&markdown);
                            match options.open(path).and_then(|mut f| f.write_all(csv.as_bytes())) {
                                Ok(()) => OcrStatus::CsvSaved,
                                Err(_) => OcrStatus::ActionFailed,
                            }
                        })
                        .await
                }
                _ => OcrStatus::ActionFailed,
            };
            let _ = this.update(cx, |this, cx| {
                if generation == this.picker_generation {
                    this.status = status;
                    cx.notify();
                }
            });
        })
        .detach();
    }

    pub(super) fn copy_active_text(&mut self, markdown: bool, cx: &mut Context<Self>) {
        let actions = self.result_actions();
        let (content, status, enabled) = if markdown {
            (&self.markdown_text, OcrStatus::CopiedMarkdown, actions.copy_markdown)
        } else {
            (&self.recognized_text, OcrStatus::CopiedText, actions.copy_text)
        };
        if !enabled {
            return;
        }
        cx.write_to_clipboard(ClipboardItem::new_string(content.clone()));
        self.status = status;
        cx.notify();
    }

    pub(super) fn open_lang_settings(&mut self, uri: &str, cx: &mut Context<Self>) {
        self.status = match open_region_language_settings(uri) {
            Ok(()) => OcrStatus::LangSettingsOpened,
            Err(_) => OcrStatus::LangSettingsFailed,
        };
        cx.notify();
    }

    fn handle_key_down(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        if self.path_edit.composing(cx)
            || self.text_edit.composing(cx)
            || self.markdown_edit.composing(cx)
            || self.glossary_edit.composing(cx)
        {
            return;
        }
        let key = ev.keystroke.key.as_str();
        if self.pending_consent.is_some() {
            if key == "escape" || key == "enter" {
                // Default action is Cancel for safety.
                self.cancel_pending_outbound(cx);
            }
            return;
        }
        if self.open_menu.take().is_some() {
            cx.notify();
            return;
        }
        if ev.is_held && key == "enter" && (ev.keystroke.modifiers.control || self.active_field == OcrInputField::ImagePath)
        {
            return;
        }
        if ev.keystroke.modifiers.control && key == "enter" {
            match self.right_tab {
                OcrRightTab::Translate => {
                    if self.result_actions().translate_text {
                        self.request_translation(false, cx);
                    }
                }
                _ => self.start_ocr_scan(window, cx),
            }
            return;
        }

        match key {
            "escape" => {
                if self.ocr_busy || self.translate_busy {
                    self.cancel_active_job(cx);
                } else {
                    self.clear_compositions(window, cx);
                    self.prepare_close(cx);
                    crate::views::dismiss(window, cx);
                }
            }
            _ => {}
        }
    }
}

impl AuxiliarySurfaceView for OcrView {
    fn surface_kind() -> AuxiliarySurfaceKind {
        AuxiliarySurfaceKind::Ocr
    }

    fn apply_context(&mut self, ctx: &SharedShellContext, cx: &mut Context<Self>) {
        let theme_changed = self.ctx.variant != ctx.variant
            || self.ctx.color_mode != ctx.color_mode
            || self.ctx.system_dark != ctx.system_dark;
        self.ctx = ctx.clone();
        let next_title = window_title(&self.ctx.i18n);
        if next_title != self.title {
            let _ = set_own_window_title(&self.title, &next_title);
            self.title = next_title;
        }
        self.offline_locked_cached = self.offline_locked();
        if self.offline_locked_cached {
            self.clear_online_engines();
            self.online_session_confirmed = false;
            self.pending_consent = None;
        }
        if theme_changed {
            let tokens = self.ctx.tokens();
            apply_gpui_theme(&tokens, cx);
        }
        if !ctx.prewarming {
            self.ensure_backdrop();
        }
        cx.notify();
    }
}

impl Focusable for OcrView {
    fn focus_handle(&self, _cx: &App) -> FocusHandle {
        self.focus_handle.clone()
    }
}

impl Render for OcrView {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        self.path_edit.sync(&self.image_path_input, &self.ctx.i18n, window, cx);
        match self.right_tab {
            OcrRightTab::Text => self.text_edit.sync(&self.recognized_text, &self.ctx.i18n, window, cx),
            OcrRightTab::TableMarkdown => self.markdown_edit.sync(&self.markdown_text, &self.ctx.i18n, window, cx),
            OcrRightTab::Translate => self.glossary_edit.sync(&self.glossary_text, &self.ctx.i18n, window, cx),
        }
        let viewport = window.viewport_size();
        let layout = WorkbenchLayout::new(viewport.width.into(), viewport.height.into());
        let tokens = self.ctx.tokens();
        let rtl = self.ctx.i18n.is_rtl();
        div()
            .id("coop-ocr-workbench")
            .relative()
            .track_focus(&self.focus_handle)
            .on_key_down(cx.listener(Self::handle_key_down))
            .flex()
            .flex_col()
            .size_full()
            .bg(tokens.acrylic)
            .text_color(tokens.text)
            .child(self.render_header(&tokens, layout.stacked, cx))
            .child(
                div()
                    .id("ocr-panes")
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .when(layout.stacked, |d| d.flex_col())
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .overflow_y_scroll()
                    .p(px(PANE_GAP))
                    .gap(px(PANE_GAP))
                    .child(self.render_left_canvas(&layout, &tokens, window, cx))
                    .child(self.render_right_pane(&layout, &tokens, cx)),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .justify_between()
                    .w_full()
                    .flex_shrink_0()
                    .h(px(FOOTER_HEIGHT))
                    .px(px(14.0))
                    .gap(px(10.0))
                    .bg(tokens.mica)
                    .border_t_1()
                    .border_color(tokens.line)
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .truncate()
                            .text_caption_regular()
                            .when(rtl, |d| d.text_right())
                            .text_color(if self.status.is_ok() {
                                tokens.text_2
                            } else {
                                tokens.accent
                            })
                            .when(!matches!(self.status, OcrStatus::Ready), |d| {
                                d.child(format_status(&self.status, &self.ctx.i18n))
                            }),
                    )
                    .child(coop_keycap_row(
                        if self.right_tab == OcrRightTab::Translate && !self.result_actions().translate_text {
                            &["Esc"]
                        } else {
                            &["Ctrl + Enter", "Esc"]
                        },
                        &tokens,
                        false,
                    )),
            )
            .when(self.open_menu.is_some(), |root| {
                root.child(
                    div()
                        .id("ocr-menu-dismiss")
                        .absolute()
                        .inset_0()
                        .top(px(model::HEADER_HEIGHT))
                        .occlude()
                        .on_mouse_down(
                            gpui_kit::MouseButton::Left,
                            cx.listener(|this, _, _, cx| {
                                this.open_menu = None;
                                cx.notify();
                            }),
                        )
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.open_menu = None;
                            cx.notify();
                        })),
                )
            })
            .when_some(self.pending_consent.clone(), |this, pending| {
                this.child(self.render_outbound_consent_modal(&pending, &tokens, cx))
            })
    }
}

#[test]
fn scan_generation_completion_survives_activation_animation_restart() {
    let mut g = ScanGeneration::default();
    g.invalidate();
    let animation = g.restart_animation();
    let job = g.job();
    assert_ne!(animation, g.restart_animation());
    assert!(!g.animation_is_current(animation));
    assert!(g.job_is_current(job));
}
#[test]
fn scan_generation_cancel_and_new_job_reject_old_completion() {
    let mut g = ScanGeneration::default();
    g.invalidate(); let old = g.job();
    g.invalidate(); assert!(!g.job_is_current(old));
    g.invalidate(); g.restart_animation(); assert!(!g.job_is_current(old));
    let previous = g.job(); g.invalidate(); assert!(!g.job_is_current(previous));
}
