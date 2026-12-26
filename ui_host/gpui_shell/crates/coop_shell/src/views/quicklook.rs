// Purpose: Spacebar multi-format QuickLook GPUI preview window with virtualized content & IPC actions.
// Entry: QuickLookView, open_quicklook(), open_quicklook_for_path(), AuxiliarySurfaceView impl.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/quicklook.rs (N-04 WRITE_LOCK).
// Ownership: Owns current preview target, zoom/mode toggles, UniformListScrollHandle, and async loader.
// Thread: UI-Thread GPUI render/events; file reading & decoding execute on background threads.
// Failure: Missing/unreadable targets render structured error state; never fakes PhotoViewer/OCR ACK.

#[path = "quicklook_i18n.rs"]
mod i18n;
#[path = "quicklook_preview.rs"]
pub mod preview;

use std::cell::RefCell;
use std::ops::Range;
use std::path::PathBuf;
use std::sync::Arc;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, img, point, px, size, uniform_list, AnyElement, App, AppContext as _, Bounds, ClipboardItem, Context, Div,
    ElementId, FocusHandle, Focusable, InteractiveElement, IntoElement, KeyDownEvent, ObjectFit, ParentElement,
    Render, SharedString, StatefulInteractiveElement as _, Styled as _, StyledImage as _, UniformListScrollHandle,
    Window, WindowBounds, WindowOptions,
};

use crate::assets::coop_icon;
use crate::kernel_ipc::{KernelCommand, KernelIpcOutcome, KernelStatus};
use crate::primitives::{coop_button, coop_keycap_row, ButtonKind};
use crate::theme::{apply_gpui_theme, CoopThemeTokens};
use crate::typography::{
    cached_mono_font, fpx, tabular_num_features, CoopTypographyExt, LH_CAPTION, TYPE_CAPTION, WEIGHT_UI_REGULAR,
};
use crate::views::search::icons::{cursor_monitor_work_area, move_own_window_phys, reveal_path_in_explorer};
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};
use crate::win32_host::{apply_mica_to_own_window, build_auxiliary_window_options};

use i18n::QuickLookStatus;
use preview::{
    flatten_markdown_rows, format_byte_size, load_quicklook_document, MarkdownBlock, MarkdownDisplayRow, PreviewContent,
    QuickLookDocument,
};

pub const QUICKLOOK_WINDOW_TITLE: &str = "Co-op Tools · 空格极速预览";
const QL_WINDOW_W: f32 = 840.0;
const QL_WINDOW_H: f32 = 620.0;

pub fn compute_quicklook_bounds(work_x: f32, work_y: f32, work_w: f32, work_h: f32) -> (f32, f32, f32, f32) {
    let w = QL_WINDOW_W.min((work_w - 32.0).max(480.0));
    let h = QL_WINDOW_H.min((work_h - 32.0).max(340.0));
    let x = work_x + ((work_w - w) * 0.5).max(0.0).round();
    let y = work_y + ((work_h - h) * 0.5).max(0.0).round();
    (x, y, w, h)
}

fn build_quicklook_window_options(title: &str, show: bool, cx: &App) -> WindowOptions {
    let mut opts = build_auxiliary_window_options(title, QL_WINDOW_W, QL_WINDOW_H, show, cx);
    if let Some(wa) = cursor_monitor_work_area() {
        let (wx, wy, ww, wh) = wa.logical_work();
        let (x, y, w, h) = compute_quicklook_bounds(wx, wy, ww, wh);
        opts.window_bounds = Some(WindowBounds::Windowed(Bounds::new(
            point(px(x), px(y)),
            size(px(w), px(h)),
        )));
    }
    opts
}

fn recenter_quicklook_on_cursor_monitor(title: &str, window: &mut Window) {
    if let Some(wa) = cursor_monitor_work_area() {
        let (wx, wy, ww, wh) = wa.logical_work();
        let (x, y, w, h) = compute_quicklook_bounds(wx, wy, ww, wh);
        window.resize(size(px(w), px(h)));
        let _ = move_own_window_phys(title, (x * wa.scale).round() as i32, (y * wa.scale).round() as i32);
    }
}

fn ql_flex_virtual_list<R>(
    id: impl Into<ElementId>,
    item_count: usize,
    scroll_handle: &UniformListScrollHandle,
    tokens: &CoopThemeTokens,
    render_range: R,
) -> Div
where
    R: 'static + Fn(Range<usize>, &mut Window, &mut App) -> Vec<AnyElement>,
{
    div()
        .flex_1()
        .min_h_0()
        .w_full()
        .overflow_hidden()
        .rounded(px(tokens.radius_card))
        .bg(tokens.surface)
        .border_1()
        .border_color(tokens.line)
        .child(
            uniform_list(id, item_count, render_range)
                .track_scroll(scroll_handle)
                .h_full()
                .w_full(),
        )
}

struct PendingQuickLook {
    path: Option<PathBuf>,
    pending_show: Option<SharedShellContext>,
}

thread_local! {
    static OPENING_QUICKLOOK: RefCell<Option<PendingQuickLook>> = const { RefCell::new(None) };
}

// The window builder owns this guard. Dropping a failed/cancelled build releases the slot.
struct OpeningQuickLook;

impl OpeningQuickLook {
    fn begin(path: Option<PathBuf>) -> Option<Self> {
        OPENING_QUICKLOOK.with(|slot| {
            let mut slot = slot.borrow_mut();
            if let Some(pending) = slot.as_mut() {
                if path.is_some() {
                    pending.path = path;
                }
                return None;
            }
            *slot = Some(PendingQuickLook {
                path,
                pending_show: None,
            });
            Some(Self)
        })
    }

    fn queue_real_show(ctx: SharedShellContext, path: Option<PathBuf>) {
        OPENING_QUICKLOOK.with(|slot| {
            if let Some(pending) = slot.borrow_mut().as_mut() {
                pending.pending_show = Some(ctx);
                if path.is_some() {
                    pending.path = path;
                }
            }
        });
    }

    fn take_path_current() -> Option<PathBuf> {
        OPENING_QUICKLOOK.with(|slot| slot.borrow_mut().as_mut()?.path.take())
    }

    #[cfg(test)]
    fn take_path(&self) -> Option<PathBuf> {
        Self::take_path_current()
    }

    fn take_pending_real(&self) -> Option<(SharedShellContext, Option<PathBuf>)> {
        OPENING_QUICKLOOK.with(|slot| {
            let mut slot = slot.borrow_mut();
            let pending = slot.as_mut()?;
            let ctx = pending.pending_show.take()?;
            Some((ctx, pending.path.take()))
        })
    }
}

impl Drop for OpeningQuickLook {
    fn drop(&mut self) {
        OPENING_QUICKLOOK.with(|slot| slot.borrow_mut().take());
    }
}

pub struct QuickLookView {
    ctx: SharedShellContext,
    window_title: String,
    target_path: Option<PathBuf>,
    dir_return_path: Option<PathBuf>,
    document: Option<QuickLookDocument>,
    load_gen: u64,
    loading: bool,
    raw_mode: bool,
    show_line_numbers: bool,
    zoom_percent: u32,
    scroll_handle: UniformListScrollHandle,
    focus_handle: FocusHandle,
    status: QuickLookStatus,
}

fn default_quicklook_path() -> Option<PathBuf> {
    if let Ok(env_p) = std::env::var("COOP_QUICKLOOK_PATH") {
        let p = PathBuf::from(env_p.trim());
        if !p.as_os_str().is_empty() {
            return Some(p);
        }
    }
    let args: Vec<String> = std::env::args().collect();
    for (idx, arg) in args.iter().enumerate() {
        if let Some(val) = arg.strip_prefix("--path=") {
            return Some(PathBuf::from(val));
        }
        if arg == "--path" {
            if let Some(next) = args.get(idx + 1) {
                return Some(PathBuf::from(next));
            }
        }
    }
    None
}

fn reuse_quicklook_for_path(ctx: &SharedShellContext, path: &PathBuf, cx: &mut App) -> bool {
    let Some(handle) = AuxiliarySurfaceKind::QuickLook.window(cx) else {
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
            let Ok(view) = root.read(cx).view().clone().downcast::<QuickLookView>() else {
                return false;
            };
            let target = path.clone();
            let title = view.read(cx).window_title.clone();
            recenter_quicklook_on_cursor_monitor(&title, window);
            view.update(cx, |this, cx| {
                this.apply_context(ctx, cx);
                this.dir_return_path = None;
                this.load_path(target, cx);
            });
            crate::views::reveal(window, cx, true);
            view.read(cx).focus_handle(cx).focus(window, cx);
            true
        })
        .unwrap_or(false)
}

pub fn open_quicklook(ctx: SharedShellContext, cx: &mut App) {
    request_quicklook(ctx, None, cx);
}

pub fn open_quicklook_for_path(ctx: SharedShellContext, path: PathBuf, cx: &mut App) {
    request_quicklook(ctx, Some(path), cx);
}

fn request_quicklook(ctx: SharedShellContext, path: Option<PathBuf>, cx: &mut App) {
    if !ctx.prewarming {
        crate::focus_dismiss::notify_group_transition(AuxiliarySurfaceKind::QuickLook, cx);
    }
    // Even the reuse scan reads every Root, including the borrowed search/tray window.
    // Defer on App so the request also survives the originating window closing.
    cx.defer(move |cx| open_quicklook_after_dispatch(ctx, path, cx));
}

fn open_quicklook_after_dispatch(ctx: SharedShellContext, path: Option<PathBuf>, cx: &mut App) {
    if ctx.prewarming && AuxiliarySurfaceKind::QuickLook.window(cx).is_some() {
        return;
    }
    let reused = match &path {
        Some(path) => reuse_quicklook_for_path(&ctx, path, cx),
        None => crate::views::activate::<QuickLookView>(&ctx, cx),
    };
    if reused {
        return;
    }
    let Some(opening) = OpeningQuickLook::begin(path.clone()) else {
        if !ctx.prewarming {
            OpeningQuickLook::queue_real_show(ctx, path);
        }
        return;
    };
    crate::focus_dismiss::begin_surface_opening(AuxiliarySurfaceKind::QuickLook, cx);
    let tokens = ctx.tokens();
    apply_gpui_theme(&tokens, cx);
    let title = i18n::window_title(&ctx.i18n);
    let mut opts = build_quicklook_window_options(&title, !ctx.prewarming, cx);
    crate::views::prepare_window(&ctx, &mut opts);
    let prewarming = ctx.prewarming;
    let task = gpui_kit::open_window(opts, cx, move |window, cx| {
        crate::views::install_close_handler(window, cx);
        // Consume the newest target before publishing the window. During prewarm, load nothing.
        let initial = if prewarming {
            None
        } else {
            OpeningQuickLook::take_path_current().or_else(default_quicklook_path)
        };
        cx.new(|cx| QuickLookView::new(ctx, initial, window, cx))
    });
    cx.spawn(async move |cx| {
        let _ = task.await;
        let pending = opening.take_pending_real();
        drop(opening);
        let _ = cx.update(|cx| {
            crate::focus_dismiss::end_surface_opening(AuxiliarySurfaceKind::QuickLook, cx);
            if let Some((next_ctx, next_path)) = pending {
                open_quicklook_after_dispatch(next_ctx, next_path, cx);
            }
        });
    })
    .detach();
}

impl QuickLookView {
    pub fn new(ctx: SharedShellContext, initial: Option<PathBuf>, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let tokens = ctx.tokens();
        let prewarming = ctx.prewarming;
        let window_title = i18n::window_title(&ctx.i18n);
        let focus_handle = cx.focus_handle();
        if !prewarming {
            let _ = apply_mica_to_own_window(&window_title, tokens.dark);
            focus_handle.focus(window, cx);
        }

        let mut view = Self {
            ctx,
            window_title,
            target_path: None,
            dir_return_path: None,
            document: None,
            load_gen: 0,
            loading: false,
            raw_mode: false,
            show_line_numbers: true,
            zoom_percent: 100,
            scroll_handle: UniformListScrollHandle::new(),
            focus_handle,
            status: QuickLookStatus::Ready,
        };
        if !prewarming {
            if let Some(path) = initial {
                view.load_path(path, cx);
            }
        }
        view
    }

    fn set_status(&mut self, status: QuickLookStatus) {
        self.status = status;
    }

    pub fn load_path(&mut self, path: PathBuf, cx: &mut Context<Self>) {
        self.load_gen = self.load_gen.wrapping_add(1);
        let seq = self.load_gen;
        self.target_path = Some(path.clone());
        // Clear previous document immediately so switching paths never shows a stale title or actions.
        self.document = None;
        self.raw_mode = false;
        self.zoom_percent = 100;
        self.loading = true;
        let name = path
            .file_name()
            .and_then(|s| s.to_str())
            .map(ToOwned::to_owned)
            .unwrap_or_else(|| path.display().to_string());
        self.set_status(QuickLookStatus::Loading(name));
        cx.notify();

        let target = path.clone();
        cx.spawn(async move |this, cx| {
            let doc = cx
                .background_executor()
                .spawn(async move { load_quicklook_document(&target) })
                .await;
            let _ = this.update(cx, |this, cx| {
                if this.load_gen != seq {
                    return;
                }
                this.loading = false;
                let next_status = QuickLookStatus::Loaded {
                    badge: doc.format_badge.clone(),
                    size: format_byte_size(doc.byte_size),
                    path: doc.display_path.clone(),
                };
                this.document = Some(doc);
                this.set_status(next_status);
                cx.notify();
            });
        })
        .detach();
    }

    fn dispatch_tool(&mut self, tool_id: u16, payload: String, cx: &mut Context<Self>) {
        if tool_id == 26 && !std::path::Path::new(&payload).is_absolute() {
            self.set_status(QuickLookStatus::AbsolutePathRequired);
            cx.notify();
            return;
        }
        let req = self.ctx.ipc.submit(KernelCommand::Summon { tool_id, payload });
        self.set_status(QuickLookStatus::IpcPending);
        cx.notify();
        cx.spawn(async move |this, cx| {
            let outcome = req.await;
            let _ = this.update(cx, |this, cx| {
                let status = match outcome {
                    KernelIpcOutcome::Ack {
                        status: KernelStatus::Ok,
                        ..
                    } => QuickLookStatus::IpcAccepted,
                    KernelIpcOutcome::Ack {
                        status: KernelStatus::Unsupported | KernelStatus::NotRegistered,
                        ..
                    } => QuickLookStatus::IpcUnavailable,
                    KernelIpcOutcome::Ack { .. } => QuickLookStatus::IpcFailed,
                    KernelIpcOutcome::TransportError { .. } => QuickLookStatus::IpcOffline,
                };
                this.set_status(status);
                cx.notify();
            });
        })
        .detach();
    }

    fn parent_nav_target(&self) -> Option<PathBuf> {
        if let Some(back) = &self.dir_return_path {
            return Some(back.clone());
        }
        let doc = self.document.as_ref()?;
        if matches!(doc.content, PreviewContent::Directory { .. }) {
            return doc.path.parent().map(std::path::Path::to_path_buf);
        }
        None
    }

    fn navigate_to_parent(&mut self, cx: &mut Context<Self>) {
        if let Some(target) = self.parent_nav_target() {
            self.dir_return_path = None;
            self.load_path(target, cx);
        }
    }

    fn open_directory_child(&mut self, child: PathBuf, is_dir: bool, cx: &mut Context<Self>) {
        if !is_dir {
            self.dir_return_path = self.document.as_ref().map(|d| d.path.clone());
        } else {
            self.dir_return_path = None;
        }
        self.load_path(child, cx);
    }

    fn locate_current_path(&mut self, cx: &mut Context<Self>) {
        let Some(path) = self.document.as_ref().map(|d| d.path.clone()) else {
            return;
        };
        match reveal_path_in_explorer(&path) {
            Ok(()) => self.set_status(QuickLookStatus::RevealedInExplorer),
            Err(_) => self.set_status(QuickLookStatus::LocateFailed),
        }
        cx.notify();
    }

    fn adjust_zoom(&mut self, delta: i32, cx: &mut Context<Self>) {
        self.zoom_percent = (self.zoom_percent as i32 + delta).clamp(50, 250) as u32;
        self.set_status(QuickLookStatus::Zoom(self.zoom_percent));
        cx.notify();
    }

    fn handle_key_down(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        let is_img = self.document.as_ref().is_some_and(QuickLookDocument::is_image);
        let can_raw = self
            .document
            .as_ref()
            .is_some_and(QuickLookDocument::supports_raw_toggle);
        match ev.keystroke.key.as_str() {
            "escape" | "space" => crate::views::dismiss(window, cx),
            "backspace" if self.parent_nav_target().is_some() => {
                cx.stop_propagation();
                self.navigate_to_parent(cx);
            }
            "+" | "=" if is_img => self.adjust_zoom(25, cx),
            "-" if is_img => self.adjust_zoom(-25, cx),
            "0" if is_img => {
                self.zoom_percent = 100;
                self.set_status(QuickLookStatus::Zoom(100));
                cx.notify();
            }
            "r" if can_raw => {
                self.raw_mode = !self.raw_mode;
                cx.notify();
            }
            "l" if !is_img && self.document.is_some() => {
                self.show_line_numbers = !self.show_line_numbers;
                cx.notify();
            }
            "c" if ev.keystroke.modifiers.control => {
                if let Some(doc) = &self.document {
                    cx.stop_propagation();
                    if let Some(prefix) = &doc.source_text {
                        if doc.byte_size > preview::MAX_TEXT_PREVIEW_BYTES as u64 {
                            let (path, size, prefix) = (doc.path.clone(), doc.byte_size, prefix.clone());
                            let seq = self.load_gen;
                            if matches!(self.status, QuickLookStatus::Loading(_)) {
                                return;
                            }
                            self.set_status(QuickLookStatus::Loading(doc.file_name.clone()));
                            cx.notify();
                            cx.spawn_in(window, async move |this, cx| {
                                let result = cx.background_executor().spawn(async move {
                                    preview::full_text(&path, size, &prefix)
                                }).await;
                                let _ = this.update_in(cx, |this, window, cx| {
                                    if this.load_gen != seq { return; }
                                    if !window.is_visible() || !window.is_window_active() {
                                        this.set_status(QuickLookStatus::Ready);
                                    } else if let Some(text) = result {
                                        cx.write_to_clipboard(ClipboardItem::new_string(text));
                                        this.set_status(QuickLookStatus::CopiedText);
                                    } else {
                                        this.set_status(QuickLookStatus::CopyFailed);
                                    }
                                    cx.notify();
                                });
                            }).detach();
                            return;
                        }
                    }
                    let (text, status) = match &doc.source_text {
                        Some(text) => (text, QuickLookStatus::CopiedText),
                        None => (&doc.display_path, QuickLookStatus::CopiedPath),
                    };
                    cx.write_to_clipboard(ClipboardItem::new_string(text.clone()));
                    self.set_status(status);
                    cx.notify();
                }
            }
            _ => {}
        }
    }
}

impl AuxiliarySurfaceView for QuickLookView {
    fn surface_kind() -> AuxiliarySurfaceKind {
        AuxiliarySurfaceKind::QuickLook
    }

    fn apply_context(&mut self, ctx: &SharedShellContext, cx: &mut Context<Self>) {
        self.ctx = ctx.clone();
        if ctx.prewarming {
            return;
        }
        let tokens = self.ctx.tokens();
        apply_gpui_theme(&tokens, cx);
        let _ = apply_mica_to_own_window(&self.window_title, tokens.dark);
        cx.notify();
    }
}

impl Focusable for QuickLookView {
    fn focus_handle(&self, _cx: &App) -> FocusHandle {
        self.focus_handle.clone()
    }
}

impl QuickLookView {
    fn render_header(&self, tokens: &CoopThemeTokens, rtl: bool, cx: &mut Context<Self>) -> impl IntoElement {
        let (title, badge, meta_text, is_img, can_raw, abs_path) = match &self.document {
            Some(doc) => {
                let is_dir = matches!(doc.content, PreviewContent::Directory { .. });
                let count_text = i18n::line_count_label(&self.ctx.i18n, doc.line_count(), is_dir);
                let mut meta = if is_dir {
                    count_text
                } else if doc.is_image() || matches!(doc.content, PreviewContent::Error(_)) {
                    format_byte_size(doc.byte_size)
                } else {
                    format!("{} · {count_text}", format_byte_size(doc.byte_size))
                };
                if doc.is_truncated() {
                    meta = format!("{meta} · {}", i18n::truncated_label(&self.ctx.i18n));
                }
                (
                    doc.file_name.clone(),
                    doc.format_badge.clone(),
                    meta,
                    doc.is_image(),
                    doc.supports_raw_toggle(),
                    Some(doc.display_path.clone()),
                )
            }
            None if self.loading => {
                let pending_title = self
                    .target_path
                    .as_ref()
                    .and_then(|p| p.file_name().and_then(|s| s.to_str()).map(ToOwned::to_owned))
                    .unwrap_or_else(|| i18n::empty_header_title(&self.ctx.i18n));
                let pending_meta = self
                    .target_path
                    .as_ref()
                    .map(|p| p.display().to_string())
                    .unwrap_or_else(|| i18n::loading_body(&self.ctx.i18n));
                (
                    pending_title,
                    i18n::loading_badge(&self.ctx.i18n),
                    pending_meta,
                    false,
                    false,
                    None,
                )
            }
            None => (
                i18n::empty_header_title(&self.ctx.i18n),
                i18n::empty_header_badge(&self.ctx.i18n),
                i18n::empty_header_meta(&self.ctx.i18n),
                false,
                false,
                None,
            ),
        };

        let copy_path = abs_path.clone();
        let viewer_path = abs_path.clone();
        let pin_path = abs_path.clone();
        let ocr_path = abs_path.clone();
        let can_locate = abs_path.is_some();
        let has_parent_back = self.dir_return_path.is_some();

        div()
            .flex()
            .items_center()
            .justify_between()
            .w_full()
            .pl(px(14.))
            .h(px(44.))
            .flex_shrink_0()
            .gap(px(10.0))
            .border_b_1()
            .border_color(tokens.line)
            .child(
                div()
                    .h_full()
                    .window_control_area(gpui_kit::WindowControlArea::Drag)
                    .flex()
                    .when(rtl, |el| el.flex_row_reverse())
                    .when(!rtl, |el| el.flex_row())
                    .items_center()
                    .flex_1()
                    .min_w_0()
                    .gap(px(10.0))
                    .child(coop_icon("tool-quick-look", 18.).text_color(tokens.text_2))
                    .child(
                        div()
                            .flex()
                            .flex_col()
                            .flex_1()
                            .min_w_0()
                            .when(rtl, |el| el.items_end().text_right())
                            .gap(px(2.0))
                            .child(
                                div()
                                    .flex()
                                    .when(rtl, |el| el.flex_row_reverse())
                                    .when(!rtl, |el| el.flex_row())
                                    .items_center()
                                    .max_w_full()
                                    .gap(px(8.0))
                                    .child(
                                        div()
                                            .text_section_title()
                                            .text_color(tokens.text)
                                            .truncate()
                                            .child(title),
                                    )
                                    .child(
                                        div()
                                            .px(px(7.0))
                                            .py(px(1.0))
                                            .rounded(px(tokens.radius_keycap))
                                            .bg(tokens.tile)
                                            .text_caption_regular()
                                            .font_features(tabular_num_features())
                                            .text_color(tokens.text_2)
                                            .min_w_0()
                                            .truncate()
                                            .child(if meta_text.is_empty() {
                                                badge
                                            } else {
                                                format!("{badge} · {meta_text}")
                                            }),
                                    ),
                            ),
                    ),
            )
            .child(
                div()
                    .flex()
                    .when(rtl, |el| el.flex_row_reverse())
                    .when(!rtl, |el| el.flex_row())
                    .items_center()
                    .flex_shrink_0()
                    .gap(px(6.0))
                    .when(has_parent_back, |el| {
                        el.child(
                            coop_button(
                                "ql-back-parent",
                                i18n::parent_dir_button(&self.ctx.i18n),
                                Some("act-undo"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.navigate_to_parent(cx);
                            })),
                        )
                    })
                    .when(is_img && viewer_path.is_some(), |el| {
                        let p = viewer_path.clone().unwrap();
                        let p_pin = pin_path.clone().unwrap();
                        let p2 = ocr_path.clone().unwrap();
                        el.child(
                            coop_button(
                                "ql-open-viewer",
                                i18n::viewer_button(&self.ctx.i18n),
                                Some("tool-photo-viewer"),
                                ButtonKind::Primary,
                                tokens,
                            )
                            .on_click(cx.listener(move |this, _, _, cx| {
                                this.dispatch_tool(26, p.clone(), cx);
                            })),
                        )
                        .child(
                            coop_button(
                                "ql-pin-image",
                                i18n::pin_button(&self.ctx.i18n),
                                Some("tool-pin"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(move |this, _, _, cx| {
                                this.dispatch_tool(10, format!("file {p_pin}"), cx);
                            })),
                        )
                        .child(
                            coop_button(
                                "ql-ocr",
                                i18n::ocr_button(&self.ctx.i18n),
                                Some("tool-ocr"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(move |this, _, _, cx| {
                                this.dispatch_tool(12, p2.clone(), cx);
                            })),
                        )
                    })
                    .when(can_raw, |el| {
                        el.child(
                            coop_button(
                                "ql-raw-toggle",
                                i18n::raw_toggle_button(&self.ctx.i18n, self.raw_mode),
                                None,
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.raw_mode = !this.raw_mode;
                                cx.notify();
                            })),
                        )
                    })
                    .when(can_locate, |el| {
                        el.child(
                            coop_button(
                                "ql-locate-file",
                                i18n::locate_button(&self.ctx.i18n),
                                Some("tool-file-dialog"),
                                ButtonKind::Ghost,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.locate_current_path(cx);
                            })),
                        )
                    })
                    .when_some(copy_path, |el, p| {
                        el.child(
                            coop_button(
                                "ql-copy-path",
                                i18n::copy_path_button(&self.ctx.i18n),
                                Some("act-copy"),
                                ButtonKind::Ghost,
                                tokens,
                            )
                            .on_click(cx.listener(move |this, _, _, cx| {
                                cx.write_to_clipboard(ClipboardItem::new_string(p.clone()));
                                this.set_status(QuickLookStatus::CopiedPath);
                                cx.notify();
                            })),
                        )
                    }),
            )
            .child(
                crate::views::clipboard::fields::close_button("ql-close", tokens)
                    .on_click(cx.listener(|_, _, window, cx| crate::views::dismiss(window, cx))),
            )
    }

    fn render_empty_state(&self, icon: &str, msg: String, tokens: &CoopThemeTokens) -> AnyElement {
        div()
            .flex()
            .flex_col()
            .flex_1()
            .min_h_0()
            .items_center()
            .justify_center()
            .w_full()
            .px(px(24.0))
            .gap(px(10.0))
            .rounded(px(tokens.radius_card))
            .bg(tokens.surface)
            .border_1()
            .border_color(tokens.line)
            .child(coop_icon(icon, 28.0).text_color(tokens.text_3))
            .child(div().text_ui_regular().text_color(tokens.text_2).child(msg))
            .into_any_element()
    }

    fn render_lines_virtual(&self, lines: &[String], mono: bool, tokens: &CoopThemeTokens) -> AnyElement {
        if lines.is_empty() {
            return self.render_empty_state("tool-content-search", i18n::empty_file_title(&self.ctx.i18n), tokens);
        }
        let data = Arc::new(lines.to_vec());
        let show_ln = self.show_line_numbers;
        let row_tokens = *tokens;
        ql_flex_virtual_list(
            "ql-virtual-lines",
            data.len(),
            &self.scroll_handle,
            tokens,
            move |range, _, _| {
                range
                    .map(|idx| {
                        let text = data.get(idx).cloned().unwrap_or_default();
                        let mut line_div = div()
                            .flex_1()
                            .min_w_0()
                            .overflow_hidden()
                            .whitespace_nowrap()
                            .text_size(fpx(TYPE_CAPTION))
                            .line_height(fpx(LH_CAPTION))
                            .font_weight(WEIGHT_UI_REGULAR)
                            .text_color(row_tokens.text);
                        if mono {
                            line_div = line_div.font_family(cached_mono_font());
                        }
                        div()
                            .flex()
                            .flex_row()
                            .items_center()
                            .w_full()
                            .h(px(22.0))
                            .when(mono, |row| row.bg(row_tokens.hover))
                            .px(px(12.0))
                            .gap(px(10.0))
                            .when(show_ln, |el| {
                                el.child(
                                    div()
                                        .w(px(44.0))
                                        .flex_shrink_0()
                                        .font_family(cached_mono_font())
                                        .font_features(tabular_num_features())
                                        .text_caption_regular()
                                        .text_color(row_tokens.text_3)
                                        .child(format!("{:>4}", idx + 1)),
                                )
                            })
                            .child(line_div.child(text))
                            .into_any_element()
                    })
                    .collect()
            },
        )
        .into_any_element()
    }

    fn render_markdown_blocks(&self, blocks: &[MarkdownBlock], tokens: &CoopThemeTokens, rtl: bool) -> AnyElement {
        let rows = flatten_markdown_rows(blocks);
        if rows.is_empty() {
            return self.render_empty_state("tool-content-search", i18n::empty_file_title(&self.ctx.i18n), tokens);
        }
        let data = Arc::new(rows);
        let row_tokens = *tokens;
        ql_flex_virtual_list(
            "ql-md-blocks",
            data.len(),
            &self.scroll_handle,
            tokens,
            move |range, _, _| {
                range
                    .map(|idx| {
                        let inner = match data.get(idx) {
                            Some(MarkdownDisplayRow::Heading { level, text }) => {
                                let mut d = div()
                                    .truncate()
                                    .text_color(row_tokens.text)
                                    .when(rtl, |el| el.text_right());
                                d = match level {
                                    1 => d.text_card_title(),
                                    _ => d.text_section_title(),
                                };
                                d.child(text.clone())
                            }
                            Some(MarkdownDisplayRow::CodeHeader { lang }) => div()
                                .w_full()
                                .px(px(10.0))
                                .py(px(2.0))
                                .rounded_t(px(row_tokens.radius_control))
                                .bg(row_tokens.tile)
                                .font_family(cached_mono_font())
                                .text_caption_regular()
                                .text_color(row_tokens.text_3)
                                .truncate()
                                .child(format!("[{lang}]")),
                            Some(MarkdownDisplayRow::CodeLine(line)) => div()
                                .w_full()
                                .px(px(10.0))
                                .py(px(1.0))
                                .bg(row_tokens.tile)
                                .font_family(cached_mono_font())
                                .text_caption_regular()
                                .text_color(row_tokens.text)
                                .whitespace_nowrap()
                                .overflow_hidden()
                                .child(if line.is_empty() { " ".to_string() } else { line.clone() }),
                            Some(MarkdownDisplayRow::Bullet(t)) => div()
                                .when(rtl, |el| el.text_right())
                                .text_ui_regular()
                                .text_color(row_tokens.text)
                                .truncate()
                                .child(format!("• {t}")),
                            Some(MarkdownDisplayRow::Quote(t)) => div()
                                .when(rtl, |el| el.pr(px(10.0)).border_r_2().text_right())
                                .when(!rtl, |el| el.pl(px(10.0)).border_l_2())
                                .border_color(row_tokens.text_2)
                                .text_ui_regular()
                                .text_color(row_tokens.text_2)
                                .truncate()
                                .child(t.clone()),
                            Some(MarkdownDisplayRow::Divider) => div().w_full().h(px(1.0)).bg(row_tokens.line),
                            Some(MarkdownDisplayRow::Paragraph(t)) => div()
                                .when(rtl, |el| el.text_right())
                                .text_ui_regular()
                                .text_color(row_tokens.text)
                                .truncate()
                                .child(t.clone()),
                            None => div(),
                        };
                        div()
                            .flex()
                            .items_center()
                            .w_full()
                            .h(px(28.0))
                            .px(px(16.0))
                            .child(inner)
                            .into_any_element()
                    })
                    .collect()
            },
        )
        .into_any_element()
    }

    fn render_body(&self, tokens: &CoopThemeTokens, rtl: bool, cx: &mut Context<Self>) -> AnyElement {
        if self.loading {
            return div()
                .flex()
                .flex_1()
                .min_h_0()
                .items_center()
                .justify_center()
                .w_full()
                .rounded(px(tokens.radius_card))
                .bg(tokens.surface)
                .border_1()
                .border_color(tokens.line)
                .text_ui_regular()
                .text_color(tokens.text_2)
                .child(i18n::loading_body(&self.ctx.i18n))
                .into_any_element();
        }
        let Some(doc) = &self.document else {
            return div()
                .flex()
                .flex_col()
                .flex_1()
                .min_h_0()
                .items_center()
                .justify_center()
                .w_full()
                .px(px(24.0))
                .gap(px(10.0))
                .rounded(px(tokens.radius_card))
                .bg(tokens.surface)
                .border_1()
                .border_color(tokens.line)
                .child(coop_icon("tool-quick-look", 36.0).text_color(tokens.text_2))
                .child(
                    div()
                        .text_section_title()
                        .text_color(tokens.text)
                        .child(i18n::ready_title(&self.ctx.i18n)),
                )
                .child(
                    div()
                        .text_caption_regular()
                        .text_color(tokens.text_2)
                        .child(i18n::ready_subtitle(&self.ctx.i18n)),
                )
                .into_any_element();
        };
        match &doc.content {
            PreviewContent::Markdown { blocks, raw_lines, .. } => {
                if self.raw_mode {
                    self.render_lines_virtual(raw_lines, true, tokens)
                } else {
                    self.render_markdown_blocks(blocks, tokens, rtl)
                }
            }
            PreviewContent::Code { lines, .. } => self.render_lines_virtual(lines, true, tokens),
            PreviewContent::Json {
                pretty_lines,
                raw_lines,
                ..
            } => self.render_lines_virtual(if self.raw_mode { raw_lines } else { pretty_lines }, true, tokens),
            PreviewContent::Csv { headers, rows, .. } => {
                let mut lines = Vec::with_capacity(rows.len() + 1);
                lines.push(headers.join("  |  "));
                for r in rows {
                    lines.push(r.join("  |  "));
                }
                self.render_lines_virtual(&lines, true, tokens)
            }
            PreviewContent::BinaryHex { lines, .. } => self.render_lines_virtual(lines, true, tokens),
            PreviewContent::Image {
                path,
                inline_supported,
                ..
            } => {
                if !*inline_supported {
                    let p_view = doc.display_path.clone();
                    let p_pin = doc.display_path.clone();
                    let detail = format!("{} · {}", doc.format_badge, format_byte_size(doc.byte_size));
                    return div()
                        .flex()
                        .flex_col()
                        .flex_1()
                        .min_h_0()
                        .items_center()
                        .justify_center()
                        .w_full()
                        .px(px(28.0))
                        .gap(px(12.0))
                        .rounded(px(tokens.radius_card))
                        .bg(tokens.surface)
                        .border_1()
                        .border_color(tokens.line)
                        .child(coop_icon("tool-photo-viewer", 40.0).text_color(tokens.accent))
                        .child(
                            div()
                                .text_section_title()
                                .text_color(tokens.text)
                                .truncate()
                                .max_w_full()
                                .child(doc.file_name.clone()),
                        )
                        .child(
                            div()
                                .px(px(10.0))
                                .py(px(3.0))
                                .rounded(px(tokens.radius_control))
                                .bg(tokens.tile)
                                .text_caption_regular()
                                .font_features(tabular_num_features())
                                .text_color(tokens.text_2)
                                .child(detail),
                        )
                        .child(
                            div()
                                .text_caption_regular()
                                .text_color(tokens.text_2)
                                .child(i18n::viewer_card_hint(&self.ctx.i18n)),
                        )
                        .child(
                            div()
                                .flex()
                                .flex_row()
                                .when(rtl, |d| d.flex_row_reverse())
                                .items_center()
                                .gap(px(8.0))
                                .pt(px(4.0))
                                .child(
                                    coop_button(
                                        "ql-card-open-viewer",
                                        i18n::viewer_button(&self.ctx.i18n),
                                        Some("tool-photo-viewer"),
                                        ButtonKind::Primary,
                                        tokens,
                                    )
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        this.dispatch_tool(26, p_view.clone(), cx);
                                    })),
                                )
                                .child(
                                    coop_button(
                                        "ql-card-pin-image",
                                        i18n::pin_button(&self.ctx.i18n),
                                        Some("tool-pin"),
                                        ButtonKind::Secondary,
                                        tokens,
                                    )
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        this.dispatch_tool(10, format!("file {p_pin}"), cx);
                                    })),
                                ),
                        )
                        .into_any_element();
                }
                let scale = (self.zoom_percent as f32) / 100.0;
                let preview_img = if self.zoom_percent == 100 {
                    img(path.clone())
                        .max_w_full()
                        .max_h_full()
                        .object_fit(ObjectFit::Contain)
                } else {
                    img(path.clone())
                        .max_w(px(760.0 * scale))
                        .max_h(px(520.0 * scale))
                        .object_fit(ObjectFit::Contain)
                };
                div()
                    .flex()
                    .flex_1()
                    .min_h_0()
                    .items_center()
                    .justify_center()
                    .w_full()
                    .p(px(8.0))
                    .overflow_hidden()
                    .rounded(px(tokens.radius_card))
                    .bg(tokens.tile)
                    .border_1()
                    .border_color(tokens.line)
                    .child(preview_img)
                    .into_any_element()
            }
            PreviewContent::Directory { entries, .. } => {
                let has_parent = doc.path.parent().is_some();
                let breadcrumb = div()
                    .flex()
                    .when(rtl, |el| el.flex_row_reverse())
                    .when(!rtl, |el| el.flex_row())
                    .items_center()
                    .flex_shrink_0()
                    .w_full()
                    .gap(px(8.0))
                    .px(px(10.0))
                    .py(px(6.0))
                    .rounded(px(tokens.radius_control))
                    .bg(tokens.surface)
                    .border_1()
                    .border_color(tokens.line)
                    .when(has_parent, |el| {
                        el.child(
                            coop_button(
                                "ql-dir-up",
                                i18n::parent_dir_button(&self.ctx.i18n),
                                Some("act-undo"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.navigate_to_parent(cx);
                            })),
                        )
                    })
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .truncate()
                            .when(rtl, |el| el.text_right())
                            .text_caption_regular()
                            .text_color(tokens.text_2)
                            .child(doc.display_path.clone()),
                    );
                let body_el: AnyElement = if entries.is_empty() {
                    self.render_empty_state("tool-file-dialog", i18n::empty_dir_title(&self.ctx.i18n), tokens)
                } else {
                    let base = doc.path.clone();
                    let list = Arc::new(entries.clone());
                    let entity = cx.entity().downgrade();
                    let row_tokens = *tokens;
                    let dir_label = i18n::dir_badge(&self.ctx.i18n);
                    ql_flex_virtual_list(
                        "ql-dir-list",
                        list.len(),
                        &self.scroll_handle,
                        tokens,
                        move |range, _, _| {
                            range
                                .map(|idx| {
                                    let (name, is_dir, sz) = list.get(idx).cloned().unwrap_or_default();
                                    let child_path = base.join(&name);
                                    let ent = entity.clone();
                                    div()
                                        .id(SharedString::from(format!("ql-dir-{idx}")))
                                        .cursor_pointer()
                                        .flex()
                                        .when(rtl, |el| el.flex_row_reverse())
                                        .when(!rtl, |el| el.flex_row())
                                        .items_center()
                                        .justify_between()
                                        .gap(px(10.0))
                                        .w_full()
                                        .h(px(34.0))
                                        .px(px(14.0))
                                        .border_b_1()
                                        .border_color(row_tokens.line)
                                        .hover(move |s| s.bg(row_tokens.hover))
                                        .on_click(move |_, _, cx| {
                                            let p = child_path.clone();
                                            let _ = ent.update(cx, |this, cx| this.open_directory_child(p, is_dir, cx));
                                        })
                                        .child(
                                            div()
                                                .flex()
                                                .flex_1()
                                                .min_w_0()
                                                .when(rtl, |el| el.flex_row_reverse())
                                                .when(!rtl, |el| el.flex_row())
                                                .items_center()
                                                .gap(px(8.0))
                                                .child(
                                                    coop_icon(
                                                        if is_dir { "tool-file-dialog" } else { "tool-content-search" },
                                                        15.0,
                                                    )
                                                    .text_color(row_tokens.text),
                                                )
                                                .child(
                                                    div()
                                                        .flex_1()
                                                        .min_w_0()
                                                        .truncate()
                                                        .text_ui_regular()
                                                        .text_color(row_tokens.text)
                                                        .child(name),
                                                ),
                                        )
                                        .child(
                                            div()
                                                .flex_shrink_0()
                                                .text_caption_regular()
                                                .font_features(tabular_num_features())
                                                .text_color(row_tokens.text_3)
                                                .child(if is_dir { dir_label.clone() } else { format_byte_size(sz) }),
                                        )
                                        .into_any_element()
                                })
                                .collect()
                        },
                    )
                    .into_any_element()
                };
                div()
                    .flex()
                    .flex_col()
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .gap(px(8.0))
                    .child(breadcrumb)
                    .child(body_el)
                    .into_any_element()
            }
            PreviewContent::Error(err) => div()
                .flex()
                .flex_1()
                .min_h_0()
                .items_center()
                .justify_center()
                .w_full()
                .px(px(24.0))
                .rounded(px(tokens.radius_card))
                .bg(tokens.surface)
                .border_1()
                .border_color(tokens.line)
                .text_ui_regular()
                .text_color(tokens.text)
                .child(i18n::format_error(&self.ctx.i18n, err))
                .into_any_element(),
        }
    }
}

impl Render for QuickLookView {
    fn render(&mut self, _window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let tokens = self.ctx.tokens();
        let rtl = self.ctx.i18n.is_rtl();
        let (status_ok, status_text) = match &self.status {
            QuickLookStatus::Loaded { path, .. } => (true, path.clone()),
            status => i18n::format_status(&self.ctx.i18n, status),
        };
        let effective_ok = status_ok
            && !matches!(
                self.document.as_ref().map(|d| &d.content),
                Some(PreviewContent::Error(_))
            );
        div()
            .id("quicklook-root")
            .track_focus(&self.focus_handle)
            .on_key_down(cx.listener(Self::handle_key_down))
            .flex()
            .flex_col()
            .size_full()
            .overflow_hidden()
            .bg(tokens.acrylic)
            .text_color(tokens.text)
            .child(self.render_header(&tokens, rtl, cx))
            .child(
                div()
                    .flex()
                    .flex_col()
                    .p(px(14.))
                    .gap(px(10.))
                    .flex_1()
                    .min_h_0()
                    .child(self.render_body(&tokens, rtl, cx))
                    .child(
                        div()
                            .flex()
                            .flex_shrink_0()
                            .when(rtl, |el| el.flex_row_reverse())
                            .when(!rtl, |el| el.flex_row())
                            .items_center()
                            .justify_between()
                            .w_full()
                            .gap(px(10.0))
                            .child(
                                div()
                                    .flex_1()
                                    .min_w_0()
                                    .truncate()
                                    .when(rtl, |el| el.text_right())
                                    .text_caption_regular()
                                    .text_color(if effective_ok { tokens.text_2 } else { tokens.text })
                                    .child(status_text),
                            )
                            .child(coop_keycap_row(&["Space", "Esc"], &tokens, false)),
                    ),
            )
    }
}

#[cfg(test)]
mod tests {
    use super::{compute_quicklook_bounds, OpeningQuickLook};
    use crate::views::AuxiliarySurfaceView;

    #[test]
    fn quicklook_single_builder_keeps_latest_explicit_path_and_resets_on_failure() {
        let first = OpeningQuickLook::begin(Some("alpha.md".into())).unwrap();
        assert!(OpeningQuickLook::begin(Some("beta.png".into())).is_none());
        assert!(OpeningQuickLook::begin(None).is_none());
        assert_eq!(first.take_path(), Some("beta.png".into()));
        assert_eq!(first.take_path(), None);
        drop(first);

        let cancelled = OpeningQuickLook::begin(Some("cancelled.md".into())).unwrap();
        drop(cancelled);
        let retry = OpeningQuickLook::begin(None).unwrap();
        assert_eq!(retry.take_path(), None);

        let (_, _, w, h) = compute_quicklook_bounds(0.0, 0.0, 960.0, 500.0);
        assert!(w <= 840.0 && h <= 468.0);
        assert_eq!(
            super::QuickLookView::surface_kind(),
            super::AuxiliarySurfaceKind::QuickLook
        );
        assert!(super::AuxiliarySurfaceKind::QuickLook.opener().is_some());
    }
}
