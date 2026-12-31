// Purpose: Standalone multi-engine concurrent translator and OCR/in-place overlay GPUI window.
// Entry: TranslatorWindowView, open_translator(), AuxiliarySurfaceView impl for TranslatorWindow.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/translator.rs (N-05 WRITE_LOCK).
// Ownership: Owns draft text/glossary/image paths, CancelFlag, and caller-owned OCR job cleanup.
// Thread: UI-Thread GPUI render/events; Kernel.v1 IPC and Win32 directory watcher run off UI thread.
// Failure: Offline glossary default; never sends text online without consent; cleans up job dirs.

#[path = "translator_client.rs"]
pub mod client;
#[path = "translator_i18n.rs"]
pub(crate) mod i18n_local;

use std::cell::Cell;
use std::path::PathBuf;
use std::time::Duration;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    deferred, div, img, px, AnyElement, App, AppContext as _, ClipboardItem, Context, FocusHandle,
    Focusable, InteractiveElement, IntoElement, KeyDownEvent, ObjectFit, ParentElement, Render,
    SharedString, StatefulInteractiveElement as _, Styled as _, StyledImage as _, Window,
};

use crate::assets::coop_icon;
use crate::kernel_ipc::{KernelCommand, KernelIpcOutcome, KernelStatus};
use crate::primitives::{coop_button, coop_keycap_row, coop_switch, ButtonKind};
use crate::theme::{apply_gpui_theme, CoopThemeTokens};
use crate::typography::{tabular_num_features, CoopTypographyExt};
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};
use crate::win32_host::{apply_mica_to_own_window, build_auxiliary_window_options};

use client::{
    build_image_translate_payload, build_ocr_payload, build_text_translate_payload,
    cleanup_job_dir, is_online_engine, is_valid_local_image_path, job_dir_for, merge_lines_smart,
    next_job_id, open_region_language_settings, parse_glossary_lines, resolve_safe_overlay_path,
    set_own_window_title, CancelFlag, JobGeneration, JobWatcher, OcrTranslateResult,
    ALL_TRANSLATE_ENGINES, MAX_ENGINES_PER_REQUEST, OCR_TOOL_ID, TRANSLATE_TOOL_ID,
};
use i18n_local::{
    engine_display_name, format_status as format_tr_status, friendly_engine_error,
    lang_display_name, text as tr_text, window_title, TranslatorStatus, TranslatorText,
};

const TRANSLATOR_W: f32 = 900.0;
const TRANSLATOR_H: f32 = 640.0;
const SOURCE_LANGS: [&str; 11] = [
    "auto", "zh-CN", "zh-TW", "en", "ja", "ko", "ru", "es", "de", "fr", "ar",
];
const TARGET_LANGS: [&str; 10] = [
    "zh-CN", "zh-TW", "en", "ja", "ko", "ru", "es", "de", "fr", "ar",
];

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum LangMenu {
    Source,
    Target,
}

thread_local! {
    static OPENING_TRANSLATOR: Cell<bool> = const { Cell::new(false) };
}

struct TranslatorOpeningReset;
impl Drop for TranslatorOpeningReset {
    fn drop(&mut self) {
        OPENING_TRANSLATOR.with(|flag| flag.set(false));
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum TranslatorMode {
    Text,
    ImageOcr,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum TranslatorInputField {
    SourceText,
    Glossary,
    ImagePath,
}

use crate::views::clipboard::fields::{Edit, Field};
pub struct TranslatorWindowView {
    source_edit: Field,
    glossary_edit: Field,
    path_edit: Field,
    ctx: SharedShellContext,
    title: String,
    open_menu: Option<LangMenu>,
    mode: TranslatorMode,
    active_field: TranslatorInputField,
    source_text: String,
    glossary_text: String,
    image_path: String,
    source_lang: &'static str,
    target_lang: &'static str,
    ocr_engine: &'static str,
    ocr_tier: &'static str,
    enabled_engines: Vec<&'static str>,
    online_confirmed: bool,
    auto_copy: bool,
    busy: bool,
    job_gen: JobGeneration,
    active_tool_id: Option<u16>,
    active_cancel: Option<CancelFlag>,
    last_job_dir: Option<PathBuf>,
    last_result: Option<OcrTranslateResult>,
    overlay_image_path: Option<PathBuf>,
    focus_handle: FocusHandle,
    status: TranslatorStatus,
}

impl Drop for TranslatorWindowView {
    fn drop(&mut self) {
        self.job_gen.invalidate();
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

fn try_reuse_translator(ctx: &SharedShellContext, selection: Option<&str>, cx: &mut App) -> bool {
    let Some(handle) = AuxiliarySurfaceKind::TranslatorWindow.window(cx) else {
        return false;
    };
    handle
        .update(cx, |root, window, cx| {
            let Ok(root) = root.downcast::<gpui_kit::base::Root>() else {
                return false;
            };
            let Ok(view) = root.read(cx).view().clone().downcast::<TranslatorWindowView>() else {
                return false;
            };
            view.update(cx, |this, cx| {
                this.apply_context(ctx, cx);
                this.clear_compositions(window, cx);
                if let Some(value) = selection {
                    this.source_text = value.to_owned();
                    this.mode = TranslatorMode::Text;
                    this.source_edit.focus(window, cx);
                    this.maybe_auto_translate_selection(cx);
                    cx.notify();
                }
            });
            window.activate_window();
            true
        })
        .unwrap_or(false)
}

pub fn open_translator(ctx: SharedShellContext, cx: &mut App) {
    open_selection(ctx, None, cx)
}

pub fn open_selection(ctx: SharedShellContext, selection: Option<String>, cx: &mut App) {
    if try_reuse_translator(&ctx, selection.as_deref(), cx) {
        return;
    }
    if OPENING_TRANSLATOR.with(|flag| flag.replace(true)) {
        return;
    }

    let tokens = ctx.tokens();
    apply_gpui_theme(&tokens, cx);
    let title = window_title(&ctx.i18n);
    let opts = build_auxiliary_window_options(&title, TRANSLATOR_W, TRANSLATOR_H, true, cx);
    let task = gpui_kit::open_window(opts, cx, move |window, cx| {
        cx.new(|cx| {
            let mut view = TranslatorWindowView::new(ctx, window, cx);
            if let Some(value) = selection {
                view.source_text = value;
                view.mode = TranslatorMode::Text;
                view.maybe_auto_translate_selection(cx);
            }
            view
        })
    });
    cx.spawn(async move |cx| {
        let _reset = TranslatorOpeningReset;
        if let Err(err) = task.await {
            crate::trace(&format!("translator open_window failed: {err:?}"));
            eprintln!("translator open_window failed: {err:?}");
            let _ = cx.update(|cx| {
                if !is_main_visible() && cx.windows().len() <= 1 {
                    cx.quit();
                }
            });
        }
    })
    .detach();
}

impl TranslatorWindowView {
    pub fn new(ctx: SharedShellContext, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let tokens = ctx.tokens();
        let title = window_title(&ctx.i18n);
        let _ = apply_mica_to_own_window(&title, tokens.dark);
        let focus_handle = cx.focus_handle();
        let view = Self {
            path_edit: Field::new(
                &ctx.i18n,
                |i18n| tr_text(TranslatorText::ImagePathPlaceholder, i18n).into(),
                1,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.active_field = TranslatorInputField::ImagePath;
                    }
                    Edit::Changed(value) => {
                        this.image_path = value;
                    }
                    Edit::Submit => this.submit_image_job(false, _cx),
                },
            ),
            glossary_edit: Field::new(
                &ctx.i18n,
                |i18n| tr_text(TranslatorText::GlossaryPlaceholder, i18n).into(),
                3,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.active_field = TranslatorInputField::Glossary;
                    }
                    Edit::Changed(value) => {
                        this.glossary_text = value;
                    }
                    Edit::Submit => {}
                },
            ),
            source_edit: Field::new(
                &ctx.i18n,
                |i18n| tr_text(TranslatorText::SourcePlaceholder, i18n).into(),
                6,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.active_field = TranslatorInputField::SourceText;
                    }
                    Edit::Changed(value) => {
                        this.source_text = value;
                    }
                    Edit::Submit => {}
                },
            ),
            ctx,
            title,
            open_menu: None,
            mode: TranslatorMode::Text,
            active_field: TranslatorInputField::SourceText,
            source_text: String::new(),
            glossary_text: String::new(),
            image_path: String::new(),
            source_lang: "auto",
            target_lang: "zh-CN",
            ocr_engine: "auto",
            ocr_tier: "small",
            enabled_engines: vec!["glossary"],
            online_confirmed: false,
            auto_copy: false,
            busy: false,
            job_gen: JobGeneration::default(),
            active_tool_id: None,
            active_cancel: None,
            last_job_dir: None,
            last_result: None,
            overlay_image_path: None,
            focus_handle,
            status: TranslatorStatus::ReadyOffline,
        };
        view.source_edit.focus(window, cx);
        view
    }

    fn clear_compositions(&self, window: &mut Window, cx: &mut App) {
        self.source_edit.clear_composition(&self.source_text, window, cx);
        self.glossary_edit.clear_composition(&self.glossary_text, window, cx);
        self.path_edit.clear_composition(&self.image_path, window, cx);
    }

    fn set_status(&mut self, status: TranslatorStatus) {
        self.status = status;
    }

    fn is_offline_locked(&self) -> bool {
        let store = crate::settings_store::SettingsStore::from_data_dir(
            self.ctx.data_dir.clone(),
            true,
        );
        store.is_pure_offline_locked(&self.ctx.settings)
    }

    fn is_engine_enabled(&self, eng: &str) -> bool {
        self.enabled_engines.iter().any(|&e| e == eng)
    }

    fn clear_online_engines(&mut self) {
        self.enabled_engines.retain(|&e| !is_online_engine(e));
        if self.enabled_engines.is_empty() {
            self.enabled_engines.push("glossary");
        }
    }

    fn toggle_engine(&mut self, eng: &'static str, cx: &mut Context<Self>) {
        if is_online_engine(eng) && self.is_offline_locked() {
            self.clear_online_engines();
            self.online_confirmed = false;
            self.set_status(TranslatorStatus::OfflineLocked);
            cx.notify();
            return;
        }
        if let Some(pos) = self.enabled_engines.iter().position(|&e| e == eng) {
            self.enabled_engines.remove(pos);
        } else if self.enabled_engines.len() >= MAX_ENGINES_PER_REQUEST {
            self.set_status(TranslatorStatus::MaxEnginesSelected);
            cx.notify();
            return;
        } else {
            self.enabled_engines.push(eng);
        }
        cx.notify();
    }

    fn swap_languages(&mut self, cx: &mut Context<Self>) {
        if self.source_lang == "auto" {
            let prev_target = self.target_lang;
            self.source_lang = prev_target;
            self.target_lang = if prev_target.starts_with("zh") {
                "en"
            } else {
                "zh-CN"
            };
        } else {
            std::mem::swap(&mut self.source_lang, &mut self.target_lang);
        }
        self.open_menu = None;
        cx.notify();
    }

    fn maybe_auto_translate_selection(&mut self, cx: &mut Context<Self>) {
        if self.source_text.trim().is_empty() || self.busy {
            return;
        }
        let engines = self.selected_engines();
        let needs_online = engines.iter().any(|&e| is_online_engine(e));
        if !needs_online || (self.online_confirmed && !self.is_offline_locked()) {
            self.submit_text_translate(cx);
        } else {
            self.set_status(TranslatorStatus::NeedOnlineConsent);
        }
    }

    fn selected_engines(&self) -> Vec<&'static str> {
        let locked = self.is_offline_locked();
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

    fn cancel_active_job(&mut self, cx: &mut Context<Self>) {
        self.job_gen.invalidate();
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
        self.busy = false;
        self.set_status(TranslatorStatus::CancelRequested);
        cx.notify();
    }

    fn dispatch_async_job(&mut self, tool_id: u16, job_id: String, payload: String, cx: &mut Context<Self>) {
        if self.busy {
            self.set_status(TranslatorStatus::AlreadyBusy);
            cx.notify();
            return;
        }
        if let Some(prev) = self.last_job_dir.take() {
            cleanup_job_dir(&self.ctx.data_dir, &prev);
        }
        self.overlay_image_path = None;
        let cancel = match CancelFlag::new() {
            Ok(c) => c,
            Err(_) => {
                self.set_status(TranslatorStatus::WatchFailed);
                cx.notify();
                return;
            }
        };
        let watcher = match JobWatcher::subscribe(&self.ctx.data_dir, &job_id, cancel.clone()) {
            Ok(w) => w,
            Err(_) => {
                self.set_status(TranslatorStatus::WatchFailed);
                cx.notify();
                return;
            }
        };
        let job_dir = job_dir_for(&self.ctx.data_dir, &job_id);
        let data_dir = self.ctx.data_dir.clone();
        let generation = self.job_gen.begin();
        self.busy = true;
        self.active_tool_id = Some(tool_id);
        self.active_cancel = Some(cancel.clone());
        self.set_status(TranslatorStatus::Running);
        cx.notify();

        let ipc_req = self.ctx.ipc.submit(KernelCommand::Summon { tool_id, payload });
        cx.spawn(async move |this, cx| {
            let outcome = ipc_req.await;
            match outcome {
                KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => {
                    let awaited = cx
                        .background_executor()
                        .spawn(async move { watcher.wait_for_result(Duration::from_secs(30)) })
                        .await;
                    let mut updated = false;
                    let _ = this.update(cx, |this, cx| {
                        updated = true;
                        if !this.job_gen.is_current(generation) {
                            cleanup_job_dir(&data_dir, &job_dir);
                            return;
                        }
                        this.job_gen.invalidate();
                        this.busy = false;
                        this.active_tool_id = None;
                        this.active_cancel = None;
                        match awaited {
                            Ok(res) => {
                                let overlay = resolve_safe_overlay_path(&job_dir, &res.overlay);
                                let next_status = match res.status.as_str() {
                                    "ok" => {
                                        let eng = if res.selected.is_empty() {
                                            res.backend.clone()
                                        } else {
                                            res.selected.clone()
                                        };
                                        let mut copied = false;
                                        if this.auto_copy {
                                            let best = res
                                                .translations
                                                .iter()
                                                .find(|t| t.engine == res.selected && t.error.is_empty())
                                                .or_else(|| {
                                                    res.translations
                                                        .iter()
                                                        .find(|t| t.error.is_empty() && !t.lines.is_empty())
                                                })
                                                .map(|t| t.lines.join("\n"))
                                                .filter(|s| !s.trim().is_empty())
                                                .or_else(|| (!res.text.trim().is_empty()).then(|| res.text.clone()));
                                            if let Some(content) = best {
                                                cx.write_to_clipboard(ClipboardItem::new_string(content));
                                                copied = true;
                                            }
                                        }
                                        if copied {
                                            TranslatorStatus::CompletedAndCopied(eng)
                                        } else {
                                            TranslatorStatus::Completed(eng)
                                        }
                                    }
                                    "missing_language" => TranslatorStatus::MissingLanguage,
                                    "cancelled" => TranslatorStatus::Cancelled,
                                    _ => {
                                        let detail = res
                                            .translations
                                            .iter()
                                            .find(|t| !t.error.is_empty())
                                            .map(|t| t.error.clone())
                                            .filter(|e| !e.is_empty())
                                            .or_else(|| (!res.error.is_empty()).then(|| res.error.clone()));
                                        detail
                                            .map(TranslatorStatus::EngineError)
                                            .unwrap_or(TranslatorStatus::ActionFailed)
                                    }
                                };
                                this.overlay_image_path = overlay.clone();
                                if overlay.is_some() {
                                    this.last_job_dir = Some(job_dir.clone());
                                } else {
                                    cleanup_job_dir(&data_dir, &job_dir);
                                }
                                this.last_result = Some(res);
                                this.set_status(next_status);
                            }
                            Err(err) => {
                                cleanup_job_dir(&data_dir, &job_dir);
                                this.set_status(TranslatorStatus::from_io_error(&err));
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
                        if !this.job_gen.is_current(generation) {
                            return;
                        }
                        this.job_gen.invalidate();
                        this.busy = false;
                        this.active_tool_id = None;
                        this.active_cancel = None;
                        this.set_status(TranslatorStatus::from_kernel_status(status));
                        cx.notify();
                    });
                }
                KernelIpcOutcome::TransportError { .. } => {
                    cancel.cancel();
                    let _ = this.update(cx, |this, cx| {
                        if !this.job_gen.is_current(generation) {
                            return;
                        }
                        this.job_gen.invalidate();
                        this.busy = false;
                        this.active_tool_id = None;
                        this.active_cancel = None;
                        this.set_status(TranslatorStatus::ServiceOffline);
                        cx.notify();
                    });
                }
            }
        })
        .detach();
    }

    fn submit_text_translate(&mut self, cx: &mut Context<Self>) {
        if self.source_text.trim().is_empty() {
            self.set_status(TranslatorStatus::NeedSourceText);
            cx.notify();
            return;
        }
        let locked = self.is_offline_locked();
        if locked && self.enabled_engines.iter().any(|&e| is_online_engine(e)) {
            self.clear_online_engines();
            self.online_confirmed = false;
            self.set_status(TranslatorStatus::OfflineLocked);
            cx.notify();
            return;
        }
        let engines = self.selected_engines();
        let needs_online = engines.iter().any(|&e| is_online_engine(e));
        if needs_online && !self.online_confirmed {
            self.set_status(TranslatorStatus::NeedOnlineConsent);
            cx.notify();
            return;
        }
        let allow_online = needs_online && self.online_confirmed && !locked;
        let job_id = next_job_id("tr");
        let glossary = parse_glossary_lines(&self.glossary_text);
        let payload = build_text_translate_payload(
            &job_id,
            &self.source_text,
            self.source_lang,
            self.target_lang,
            &engines,
            &glossary,
            allow_online,
        );
        self.dispatch_async_job(TRANSLATE_TOOL_ID, job_id, payload, cx);
    }

    fn submit_image_job(&mut self, translate: bool, cx: &mut Context<Self>) {
        if !is_valid_local_image_path(&self.image_path) {
            self.set_status(TranslatorStatus::NeedImagePath);
            cx.notify();
            return;
        }
        if translate {
            let locked = self.is_offline_locked();
            if locked && self.enabled_engines.iter().any(|&e| is_online_engine(e)) {
                self.clear_online_engines();
                self.online_confirmed = false;
                self.set_status(TranslatorStatus::OfflineLocked);
                cx.notify();
                return;
            }
            let engines = self.selected_engines();
            let needs_online = engines.iter().any(|&e| is_online_engine(e));
            if needs_online && !self.online_confirmed {
                self.set_status(TranslatorStatus::NeedOnlineConsent);
                cx.notify();
                return;
            }
            let allow_online = needs_online && self.online_confirmed && !locked;
            let job_id = next_job_id("paint");
            let glossary = parse_glossary_lines(&self.glossary_text);
            let payload = build_image_translate_payload(
                &job_id,
                &self.image_path,
                self.source_lang,
                self.target_lang,
                self.ocr_engine,
                self.ocr_tier,
                &engines,
                &glossary,
                allow_online,
            );
            self.dispatch_async_job(TRANSLATE_TOOL_ID, job_id, payload, cx);
        } else {
            let job_id = next_job_id("ocr");
            let payload = build_ocr_payload(
                &job_id,
                &self.image_path,
                self.source_lang,
                self.ocr_engine,
                self.ocr_tier,
            );
            self.dispatch_async_job(OCR_TOOL_ID, job_id, payload, cx);
        }
    }

    fn handle_key_down(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        if self.source_edit.composing(cx) || self.glossary_edit.composing(cx) || self.path_edit.composing(cx) {
            return;
        }
        let key = ev.keystroke.key.as_str();
        if ev.keystroke.modifiers.control && key == "enter" {
            if !ev.is_held {
                match self.mode {
                    TranslatorMode::Text => self.submit_text_translate(cx),
                    TranslatorMode::ImageOcr => self.submit_image_job(true, cx),
                }
            }
            return;
        }
        match key {
            "escape" => {
                if self.open_menu.take().is_some() {
                    cx.notify();
                } else if self.busy {
                    self.cancel_active_job(cx);
                } else {
                    self.clear_compositions(window, cx);
                    window.remove_window();
                }
            }
            _ => {}
        }
    }
}

impl AuxiliarySurfaceView for TranslatorWindowView {
    fn surface_kind() -> AuxiliarySurfaceKind {
        AuxiliarySurfaceKind::TranslatorWindow
    }

    fn apply_context(&mut self, ctx: &SharedShellContext, cx: &mut Context<Self>) {
        self.ctx = ctx.clone();
        let next_title = window_title(&self.ctx.i18n);
        if next_title != self.title {
            let _ = set_own_window_title(&self.title, &next_title);
            self.title = next_title;
        }
        if self.is_offline_locked() {
            self.clear_online_engines();
            self.online_confirmed = false;
        }
        let tokens = self.ctx.tokens();
        apply_gpui_theme(&tokens, cx);
        let _ = apply_mica_to_own_window(&self.title, tokens.dark);
        cx.notify();
    }
}

impl Focusable for TranslatorWindowView {
    fn focus_handle(&self, _cx: &App) -> FocusHandle {
        self.focus_handle.clone()
    }
}

impl TranslatorWindowView {
    fn render_lang_menu(
        &self,
        menu: LangMenu,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let open = self.open_menu == Some(menu);
        let angle = if open { -90.0_f32 } else { 90.0_f32 };
        let (id, prefix, current, choices): (&str, TranslatorText, &str, &[&'static str]) =
            match menu {
                LangMenu::Source => ("tr-src-lang", TranslatorText::SourceLang, self.source_lang, &SOURCE_LANGS),
                LangMenu::Target => ("tr-dst-lang", TranslatorText::TargetLang, self.target_lang, &TARGET_LANGS),
            };
        let hover = tokens.hover;
        div()
            .relative()
            .flex_shrink_0()
            .child(
                div()
                    .id(id).flex().items_center().when(rtl, |d| d.flex_row_reverse())
                    .h(px(30.0)).px(px(8.0)).gap(px(5.0)).whitespace_nowrap().cursor_pointer()
                    .rounded(px(tokens.radius_control)).border_1()
                    .border_color(if open { tokens.text_2 } else { tokens.btn_b })
                    .bg(tokens.surface).hover(move |d| d.bg(hover))
                    .child(div().text_caption_regular().text_color(tokens.text_2).child(tr_text(prefix, i18n)))
                    .child(div().text_ui_regular().text_color(tokens.text).child(lang_display_name(current, i18n)))
                    .child(
                        coop_icon("act-chevron-right", 12.0)
                            .with_transformation(gpui_kit::Transformation::rotate(gpui_kit::Radians(angle.to_radians())))
                            .text_color(tokens.text_2),
                    )
                    .on_click(cx.listener(move |this, _, _, cx| {
                        this.open_menu = (!open).then_some(menu);
                        cx.stop_propagation();
                        cx.notify();
                    })),
            )
            .when(open, |trigger| {
                trigger.child(deferred(
                    div()
                        .id(SharedString::from(format!("{id}-popup")))
                        .absolute().top(px(35.0))
                        .when(rtl, |d| d.left_0()).when(!rtl, |d| d.right_0())
                        .w(px(156.0)).max_h(px(300.0)).overflow_y_scroll().occlude()
                        .flex().flex_col().p(px(4.0))
                        .rounded(px(tokens.radius_control)).border_1().border_color(tokens.line)
                        .shadow_md().bg(tokens.surface)
                        .children(choices.iter().copied().map(|code| {
                            let selected = current == code;
                            div()
                                .id(SharedString::from(format!("{id}-{code}")))
                                .flex().when(rtl, |d| d.flex_row_reverse())
                                .items_center().justify_between().h(px(30.0)).px(px(8.0))
                                .rounded(px(tokens.radius_control)).cursor_pointer()
                                .text_ui_regular().text_color(tokens.text)
                                .hover(move |d| d.bg(hover))
                                .child(lang_display_name(code, i18n))
                                .when(selected, |d| {
                                    d.bg(tokens.tile)
                                        .child(coop_icon("act-check", 14.0).text_color(tokens.text_2))
                                })
                                .on_click(cx.listener(move |this, _, _, cx| {
                                    match menu {
                                        LangMenu::Source => this.source_lang = code,
                                        LangMenu::Target => this.target_lang = code,
                                    }
                                    this.open_menu = None;
                                    cx.notify();
                                }))
                        })),
                ))
            })
    }

    fn render_header(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        div()
            .id("tr-header")
            .on_click(cx.listener(|this, _, _, cx| {
                if this.open_menu.take().is_some() {
                    cx.notify();
                }
            }))
            .flex().flex_row().items_center().justify_between()
            .w_full().h(px(44.0)).pl(px(14.)).gap(px(6.0)).flex_shrink_0()
            .bg(tokens.mica).border_b_1().border_color(tokens.line)
            .child(crate::primitives::coop_segmented_control(
                "tr-mode",
                &[tr_text(TranslatorText::ModeText, i18n), tr_text(TranslatorText::ModeImageOcr, i18n)],
                usize::from(self.mode == TranslatorMode::ImageOcr),
                tokens,
                cx.listener(|this, i: &usize, window, cx| {
                    this.open_menu = None;
                    if *i == 0 {
                        this.mode = TranslatorMode::Text;
                        this.source_edit.focus(window, cx);
                    } else {
                        this.mode = TranslatorMode::ImageOcr;
                        this.path_edit.focus(window, cx);
                    }
                    cx.notify();
                }),
            ))
            .child(div().flex_1().h_full().window_control_area(gpui_kit::WindowControlArea::Drag))
            .child(
                div()
                    .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                    .items_center().gap(px(4.0)).flex_shrink_0()
                    .child(self.render_lang_menu(LangMenu::Source, tokens, cx))
                    .child(
                        coop_button("tr-swap-lang", tr_text(TranslatorText::SwapLangs, i18n), Some("refresh-cw"), ButtonKind::Ghost, tokens)
                            .on_click(cx.listener(|this, _, _, cx| this.swap_languages(cx))),
                    )
                    .child(self.render_lang_menu(LangMenu::Target, tokens, cx)),
            )
            .child(
                crate::views::clipboard::fields::close_button("tr-close", tokens).on_click(cx.listener(
                    |this, _, window, cx| {
                        this.clear_compositions(window, cx);
                        if this.busy { this.cancel_active_job(cx); }
                        window.remove_window();
                    },
                )),
            )
    }

    fn render_engine_bar(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let locked = self.is_offline_locked();
        div()
            .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
            .flex_wrap().items_center().justify_between()
            .w_full().px(px(12.0)).py(px(8.0)).gap(px(8.0))
            .rounded(px(tokens.radius_card)).bg(tokens.surface).border_1().border_color(tokens.line)
            .child(
                div()
                    .flex().flex_row().when(rtl, |d| d.flex_row_reverse()).flex_wrap().items_center().gap(px(6.0))
                    .children(ALL_TRANSLATE_ENGINES.into_iter().map(|eng| {
                        let active = self.is_engine_enabled(eng) && (!locked || !is_online_engine(eng));
                        coop_button(
                            SharedString::from(format!("tr-eng-{eng}")),
                            engine_display_name(eng, i18n),
                            (eng == "glossary").then_some("shield"),
                            if active { ButtonKind::Secondary } else { ButtonKind::Ghost },
                            tokens,
                        )
                        .on_click(cx.listener(move |this, _, _, cx| this.toggle_engine(eng, cx)))
                    })),
            )
            .child(
                div()
                    .flex().flex_row().when(rtl, |d| d.flex_row_reverse()).flex_wrap().items_center().gap(px(8.0))
                    .child(div().text_caption_regular().text_color(tokens.text_2).child(tr_text(TranslatorText::AutoCopy, i18n)))
                    .child(
                        coop_switch("tr-auto-copy", self.auto_copy, false, tokens).on_click(
                            cx.listener(|this, _, _, cx| {
                                this.auto_copy = !this.auto_copy;
                                cx.notify();
                            }),
                        ),
                    )
                    .child(div().text_caption_regular().text_color(tokens.text_2).child(tr_text(TranslatorText::AllowOnline, i18n)))
                    .child(
                        coop_switch("tr-online-consent", self.online_confirmed && !locked, locked, tokens)
                            .on_click(cx.listener(|this, _, _, cx| {
                                if this.is_offline_locked() {
                                    this.online_confirmed = false;
                                    this.set_status(TranslatorStatus::OfflineLocked);
                                } else {
                                    this.online_confirmed = !this.online_confirmed;
                                }
                                cx.notify();
                            })),
                    )
                    .when(self.busy, |this| {
                        this.child(
                            coop_button("tr-cancel", i18n.tr("common.cancel", "Cancel"), Some("x"), ButtonKind::Secondary, tokens)
                                .on_click(cx.listener(|this, _, _, cx| this.cancel_active_job(cx))),
                        )
                    }),
            )
    }
}

impl TranslatorWindowView {
    fn render_input_pane(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let ocr_engines: [&'static str; 4] = ["auto", "directml", "cpu", "windows"];
        div()
            .flex()
            .flex_col()
            .w(px(360.0))
            .h_full()
            .gap(px(10.0))
            .when(self.mode == TranslatorMode::Text, |this| {
                this.child(
                    div()
                        .id("tr-source-box")
                        .flex()
                        .flex_col()
                        .flex_1()
                        .min_h(px(160.0))
                        .p(px(12.0))
                        .gap(px(6.0))
                        .rounded(px(tokens.radius_card))
                        .bg(tokens.surface)
                        .child(
                            div()
                                .w_full()
                                .text_caption_regular()
                                .text_color(tokens.text_3)
                                .when(rtl, |d| d.text_right())
                                .child(tr_text(TranslatorText::SourceHeader, i18n)),
                        )
                        .child(self.source_edit.element(tokens)),
                )
            })
            .when(self.mode == TranslatorMode::ImageOcr, |this| {
                this.child(
                    div()
                        .flex()
                        .flex_col()
                        .p(px(12.0))
                        .gap(px(8.0))
                        .rounded(px(tokens.radius_card))
                        .bg(tokens.surface)
                        .child(
                            div()
                                .id("tr-img-path")
                                .flex()
                                .items_center()
                                .w_full()
                                .h(px(34.0))
                                .px(px(8.0))
                                .rounded(px(tokens.radius_control))
                                .bg(tokens.bg)
                                .child(self.path_edit.element(tokens)),
                        )
                        .child(
                            div()
                                .flex()
                                .flex_row()
                                .when(rtl, |d| d.flex_row_reverse())
                                .flex_wrap()
                                .gap(px(4.0))
                                .children(ocr_engines.into_iter().map(|eng| {
                                    coop_button(
                                        SharedString::from(format!("tr-ocr-eng-{eng}")),
                                        engine_display_name(eng, i18n),
                                        None,
                                        if self.ocr_engine == eng {
                                            ButtonKind::Secondary
                                        } else {
                                            ButtonKind::Ghost
                                        },
                                        tokens,
                                    )
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        this.ocr_engine = eng;
                                        cx.notify();
                                    }))
                                })),
                        ),
                )
            })
            .child(
                div()
                    .id("tr-glossary-box")
                    .flex()
                    .flex_col()
                    .h(px(120.0))
                    .p(px(10.0))
                    .gap(px(4.0))
                    .rounded(px(tokens.radius_card))
                    .bg(tokens.surface)
                    .child(
                        div()
                            .w_full()
                            .text_caption_regular()
                            .text_color(tokens.text_3)
                            .when(rtl, |d| d.text_right())
                            .child(tr_text(TranslatorText::GlossaryHeader, i18n)),
                    )
                    .child(self.glossary_edit.element(tokens)),
            )
    }
}

impl TranslatorWindowView {
    fn render_result_pane(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> AnyElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let Some(res) = &self.last_result else {
            return div()
                .flex()
                .flex_col()
                .items_center()
                .justify_center()
                .flex_1()
                .h_full()
                .rounded(px(tokens.radius_card))
                .bg(tokens.surface)
                .border_1()
                .border_color(tokens.line)
                .gap(px(8.0))
                .child(coop_icon("languages", 24.0).text_color(tokens.text_3))
                .child(
                    div()
                        .text_ui_regular()
                        .text_color(tokens.text_2)
                        .child(if self.busy {
                            tr_text(TranslatorText::BusyResults, i18n)
                        } else {
                            tr_text(TranslatorText::EmptyResults, i18n)
                        }),
                )
                .into_any_element();
        };

        let missing_banner: Option<AnyElement> = if res.status == "missing_language" {
            let uri = res.settings.clone();
            Some(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .justify_between()
                    .w_full()
                    .p(px(10.0))
                    .gap(px(8.0))
                    .rounded(px(tokens.radius_control))
                    .bg(tokens.tile)
                    .border_1()
                    .border_color(tokens.text_2)
                    .child(
                        div()
                            .flex_1()
                            .text_caption_regular()
                            .text_color(tokens.text)
                            .when(rtl, |d| d.text_right())
                            .child(tr_text(TranslatorText::MissingLangBanner, i18n)),
                    )
                    .child(
                        coop_button(
                            "tr-open-lang-settings",
                            tr_text(TranslatorText::OpenLangSettings, i18n),
                            Some("settings"),
                            ButtonKind::Secondary,
                            tokens,
                        )
                        .on_click(cx.listener(move |this, _, _, cx| {
                            match open_region_language_settings(&uri) {
                                Ok(()) => this.set_status(TranslatorStatus::LangSettingsOpened),
                                Err(_) => this.set_status(TranslatorStatus::LangSettingsFailed),
                            }
                            cx.notify();
                        })),
                    )
                    .into_any_element(),
            )
        } else {
            None
        };

        let overlay_el: Option<AnyElement> = self.overlay_image_path.clone().map(|path| {
            div()
                .flex()
                .flex_col()
                .w_full()
                .p(px(10.0))
                .gap(px(6.0))
                .rounded(px(tokens.radius_card))
                .bg(tokens.surface)
                .border_1()
                .border_color(tokens.line)
                .child(
                    div()
                        .w_full()
                        .text_caption_regular()
                        .text_color(tokens.text_2)
                        .when(rtl, |d| d.text_right())
                        .child(tr_text(TranslatorText::OverlayPreviewTitle, i18n)),
                )
                .child(
                    img(path)
                        .object_fit(ObjectFit::Contain)
                        .w_full()
                        .h(px(210.0))
                        .rounded(px(tokens.radius_stage)),
                )
                .into_any_element()
        });

        let selected_engine = res.selected.clone();
        let cards: Vec<AnyElement> = res
            .translations
            .iter()
            .enumerate()
            .map(|(i, item)| {
                let is_selected = !selected_engine.is_empty() && selected_engine == item.engine;
                let joined = item.lines.join("\n");
                let copy_text = joined.clone();
                let eng_title = engine_display_name(&item.engine, i18n);
                div()
                    .flex()
                    .flex_col()
                    .w_full()
                    .p(px(12.0))
                    .gap(px(6.0))
                    .rounded(px(tokens.radius_card))
                    .bg(if is_selected { tokens.tile } else { tokens.surface })
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .justify_between()
                            .child(
                                div()
                                    .text_section_title()
                                    .text_color(tokens.text)
                                    .child(if is_selected {
                                        format!("{} · {}", eng_title, tr_text(TranslatorText::PreferredTag, i18n))
                                    } else {
                                        eng_title
                                    }),
                            )
                            .when(!joined.is_empty(), |this| {
                                this.child(
                                    coop_button(
                                        SharedString::from(format!("tr-copy-{i}")),
                                        i18n.tr("common.copy", "Copy"),
                                        Some("act-copy"),
                                        ButtonKind::Ghost,
                                        tokens,
                                    )
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        cx.write_to_clipboard(ClipboardItem::new_string(copy_text.clone()));
                                        this.set_status(TranslatorStatus::Copied);
                                        cx.notify();
                                    })),
                                )
                            }),
                    )
                    .child(
                        div()
                            .w_full()
                            .text_ui_regular()
                            .when(rtl, |d| d.text_right())
                            .text_color(if !item.error.is_empty() {
                                tokens.accent
                            } else {
                                tokens.text
                            })
                            .child(if !item.error.is_empty() {
                                friendly_engine_error(&item.error, i18n).to_string()
                            } else {
                                joined
                            }),
                    )
                    .into_any_element()
            })
            .collect();

        let ocr_block_el: Option<AnyElement> = if !res.markdown.is_empty() || !res.text.is_empty() {
            let body = if !res.markdown.is_empty() {
                res.markdown.clone()
            } else {
                res.text.clone()
            };
            let meta = format!(
                "OCR {} ({}x{}, {} {})",
                engine_display_name(&res.backend, i18n),
                res.width,
                res.height,
                res.blocks.len(),
                tr_text(TranslatorText::OcrBlocksUnit, i18n)
            );
            Some(
                div()
                    .flex()
                    .flex_col()
                    .w_full()
                    .p(px(12.0))
                    .gap(px(6.0))
                    .rounded(px(tokens.radius_card))
                    .bg(tokens.surface)
                    .border_1()
                    .border_color(tokens.line)
                    .child(
                        div()
                            .w_full()
                            .text_caption_regular()
                            .font_features(tabular_num_features())
                            .text_color(tokens.text_2)
                            .when(rtl, |d| d.text_right())
                            .child(meta),
                    )
                    .child(
                        div()
                            .w_full()
                            .text_ui_regular()
                            .text_color(tokens.text)
                            .when(rtl, |d| d.text_right())
                            .child(body),
                    )
                    .into_any_element(),
            )
        } else {
            None
        };

        div()
            .id("tr-results-scroll")
            .flex()
            .flex_col()
            .flex_1()
            .min_w_0()
            .h_full()
            .overflow_y_scroll()
            .gap(px(10.0))
            .when_some(missing_banner, |this, el| this.child(el))
            .when_some(overlay_el, |this, el| this.child(el))
            .children(cards)
            .when_some(ocr_block_el, |this, el| this.child(el))
            .into_any_element()
    }
}

impl Render for TranslatorWindowView {
    fn render(&mut self, _window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        self.source_edit.sync(&self.source_text, &self.ctx.i18n, _window, cx);
        self.glossary_edit.sync(&self.glossary_text, &self.ctx.i18n, _window, cx);
        self.path_edit.sync(&self.image_path, &self.ctx.i18n, _window, cx);
        let tokens = self.ctx.tokens();
        let rtl = self.ctx.i18n.is_rtl();
        div()
            .id("coop-translator-window")
            .relative()
            .track_focus(&self.focus_handle)
            .on_key_down(cx.listener(Self::handle_key_down))
            .flex()
            .flex_col()
            .size_full()
            .bg(tokens.acrylic)
            .text_color(tokens.text)
            .child(self.render_header(&tokens, cx))
            .child(
                div()
                    .flex()
                    .items_center()
                    .flex_wrap()
                    .gap(px(6.))
                    .px(px(12.))
                    .pt(px(8.))
                    .when(self.mode == TranslatorMode::Text, |d| {
                        d.child(
                            coop_button(
                                "tr-merge",
                                self.ctx.i18n.tr("coop.shell.mergeLines", "Merge lines"),
                                Some("act-text"),
                                ButtonKind::Secondary,
                                &tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.source_text = merge_lines_smart(&this.source_text);
                                cx.notify();
                            })),
                        )
                    })
                    .when(self.mode == TranslatorMode::ImageOcr, |d| {
                        d.child(
                            coop_button(
                                "tr-run-ocr",
                                tr_text(TranslatorText::RunOcr, &self.ctx.i18n),
                                Some("scan-text"),
                                ButtonKind::Secondary,
                                &tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| this.submit_image_job(false, cx))),
                        )
                    })
                    .when(self.last_result.is_some(), |d| {
                        d.child(
                            coop_button(
                                "tr-copy-all",
                                self.ctx.i18n.tr("coop.shell.copyAll", "Copy all"),
                                Some("act-copy"),
                                ButtonKind::Secondary,
                                &tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| {
                                if let Some(result) = &this.last_result {
                                    let all = result
                                        .translations
                                        .iter()
                                        .map(|t| t.lines.join("\n"))
                                        .collect::<Vec<_>>()
                                        .join("\n\n");
                                    let content = if all.is_empty() { result.text.clone() } else { all };
                                    if !content.is_empty() {
                                        cx.write_to_clipboard(ClipboardItem::new_string(content));
                                        this.set_status(TranslatorStatus::Copied);
                                        cx.notify();
                                    }
                                }
                            })),
                        )
                    })
                    .child(
                        coop_button(
                            "tr-translate",
                            if self.mode == TranslatorMode::Text {
                                tr_text(TranslatorText::RunTranslate, &self.ctx.i18n).to_owned()
                            } else {
                                self.ctx.i18n.tr("coop.shell.translateImage", tr_text(TranslatorText::RunOverlay, &self.ctx.i18n))
                            },
                            Some("languages"),
                            ButtonKind::Primary,
                            &tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| match this.mode {
                            TranslatorMode::Text => this.submit_text_translate(cx),
                            TranslatorMode::ImageOcr => this.submit_image_job(true, cx),
                        })),
                    ),
            )
            .child(
                div()
                    .flex().flex_col().flex_1().min_h_0().w_full().p(px(12.0)).gap(px(10.0))
                    .child(self.render_engine_bar(&tokens, cx))
                    .child(
                        div()
                            .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                            .flex_1().min_h_0().w_full().gap(px(12.0))
                            .child(self.render_input_pane(&tokens, cx))
                            .child(self.render_result_pane(&tokens, cx)),
                    ),
            )
            .child(
                div()
                    .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                    .items_center().justify_between().w_full().h(px(30.0))
                    .px(px(14.0)).gap(px(10.0)).bg(tokens.mica).border_t_1().border_color(tokens.line)
                    .child(
                        div()
                            .flex_1().min_w_0().truncate().text_caption_regular()
                            .when(rtl, |d| d.text_right())
                            .text_color(if self.status.is_ok() { tokens.text_2 } else { tokens.text })
                            .child(format_tr_status(&self.status, &self.ctx.i18n)),
                    )
                    .child(coop_keycap_row(&["Ctrl + Enter", "Esc"], &tokens, false)),
            )
            .when(self.open_menu.is_some(), |root| {
                root.child(
                    div()
                        .id("tr-menu-dismiss").absolute().inset_0().top(px(44.0)).occlude()
                        .on_mouse_down(gpui_kit::MouseButton::Left, cx.listener(|this, _, _, cx| {
                            this.open_menu = None;
                            cx.notify();
                        }))
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.open_menu = None;
                            cx.notify();
                        })),
                )
            })
    }
}
