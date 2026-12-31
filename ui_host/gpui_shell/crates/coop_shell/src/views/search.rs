// Purpose: Win11 minimalist Acrylic Omni Search view with real Input/IME, async HD icons, <10ms expand.
// Entry: OmniSearchView, open_search(), AuxiliarySurfaceView impl for AuxiliarySurfaceKind::OmniSearch.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/search.rs (NU02 WRITE_LOCK).
// Ownership: Owns InputState, 6-category order, async SHGetFileInfoW icon cache, and query generation.
// Thread: UI-Thread GPUI render/events; pipe, filesystem, IPHelper, and SHGetFileInfoW run off UI thread.
// Failure: Never blocks UI, never fakes IPC ACK, never terminates processes directly (delegates to #30).

#[path = "search_commands.rs"]
mod commands;
#[path = "search_engine.rs"]
pub mod engine;
#[path = "search_i18n.rs"]
mod i18n;
#[path = "search_icons.rs"]
pub mod icons;
#[path = "search_probe.rs"]
mod probe;
#[path = "search_render.rs"]
mod render;
#[path = "search_session.rs"]
pub mod session;

use std::cell::RefCell;
use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use gpui_kit::component::input::{InputEvent, InputState};
use gpui_kit::{
    point, px, size, App, AppContext as _, Bounds, ClipboardItem, Context, Entity, FocusHandle,
    Focusable, Image, KeyDownEvent, Pixels, ScrollStrategy, Subscription, Task, TitlebarOptions,
    UniformListScrollHandle, Window, WindowBackgroundAppearance, WindowBounds, WindowKind,
    WindowOptions,
};

#[cfg(windows)]
use gpui_windows::search_turn::{self, QueryTrace};
use crate::kernel_ipc::{KernelCommand, KernelIpcOutcome, KernelStatus};
use crate::theme::apply_gpui_theme;
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};

use engine::{
    build_fallback_snapshot, probe_search_service, resolve_fallback_roots,
    run_background_search_i18n, run_instant_local_search_i18n, CategoryOrder, FallbackIndexEntry,
    SearchAction, SearchCategory, SearchResultItem, SearchServiceStatus, SEARCH_PIPE_PATH,
};
use i18n::SearchStatus;
use icons::{
    cursor_monitor_work_area, icon_cache_key, load_file_icon_image,
    MonitorWorkArea, open_path_with_shell, own_window_monitor_work_area,
};
#[cfg(test)]
use render::{acrylic_caption, acrylic_palette};
use session::{ColdRequeryController, ColdTickAction, FrameQueryBatch, NavAndPreviewGuard, SpaceDecision};


pub const SEARCH_WINDOW_W: f32 = 680.0;
pub const SEARCH_COMPACT_H: f32 = 58.0;
pub const SEARCH_PIVOT_H: f32 = 30.0;
pub const SEARCH_ROW_H: f32 = 52.0;
pub const SEARCH_EMPTY_H: f32 = 72.0;
pub const SEARCH_STATUS_H: f32 = 28.0;
const SEARCH_MAX_VISIBLE_ROWS: usize = 7;
const MAX_ICON_CACHE_ENTRIES: usize = 256;
const MAX_INFLIGHT_ICON_LOADS: usize = 16;
const MAX_ICON_BATCH_PER_TICK: usize = 8;

/// Compute Win11 Spotlight/Run golden position (horizontally centered, ~22% from screen top).
#[cfg(test)]
pub fn golden_origin_px(display_x: f32, display_y: f32, display_w: f32, display_h: f32, win_w: f32) -> (f32, f32) {
    let x = display_x + ((display_w - win_w) * 0.5).max(0.0).round();
    let y = display_y + (display_h * 0.22).round().clamp(56.0, (display_h - 140.0).max(56.0));
    (x, y)
}

/// Compute work-area-safe origin (x, y), window height, and max visible rows.
/// Shifts `y` upward and converges max visible rows on high-DPI displays (e.g. 1080p @ 200%).
pub fn compute_search_placement(
    work_x: f32,
    work_y: f32,
    work_w: f32,
    work_h: f32,
    win_w: f32,
    expanded: bool,
    result_count: usize,
    has_status: bool,
) -> (f32, f32, f32, usize) {
    let margin = 14.0f32;
    let usable_h = (work_h - margin * 2.0).max(SEARCH_COMPACT_H);
    let max_rows = if !expanded {
        SEARCH_MAX_VISIBLE_ROWS
    } else {
        let status_h = if has_status { SEARCH_STATUS_H } else { 0.0 };
        let overhead = SEARCH_COMPACT_H + 1.0 + SEARCH_PIVOT_H + 8.0 + status_h;
        let avail = (usable_h - overhead).max(SEARCH_ROW_H);
        ((avail / SEARCH_ROW_H).floor() as usize).clamp(1, SEARCH_MAX_VISIBLE_ROWS)
    };
    let win_h = if !expanded {
        SEARCH_COMPACT_H
    } else {
        let body_h = if result_count == 0 {
            SEARCH_EMPTY_H
        } else {
            (result_count.min(max_rows) as f32) * SEARCH_ROW_H + 8.0
        };
        let status_h = if has_status { SEARCH_STATUS_H } else { 0.0 };
        (SEARCH_COMPACT_H + 1.0 + SEARCH_PIVOT_H + body_h + status_h).min(usable_h)
    };
    let x = (work_x + ((work_w - win_w) * 0.5).max(0.0).round())
        .clamp(work_x, (work_x + work_w - win_w).max(work_x));
    let golden_y = work_y + (work_h * 0.22).round().clamp(24.0, (work_h - 140.0).max(24.0));
    let max_y = (work_y + work_h - margin - win_h).max(work_y + margin);
    let y = golden_y.min(max_y).max(work_y + margin);
    (x, y, win_h, max_rows)
}

/// Compute compact (58px) vs expanded window height for exact content fit without blank space.
pub fn compute_search_window_height(
    expanded: bool,
    result_count: usize,
    has_status: bool,
) -> f32 {
    if !expanded {
        return SEARCH_COMPACT_H;
    }
    let body_h = if result_count == 0 {
        SEARCH_EMPTY_H
    } else {
        (result_count.min(SEARCH_MAX_VISIBLE_ROWS) as f32) * SEARCH_ROW_H + 8.0
    };
    let status_h = if has_status { SEARCH_STATUS_H } else { 0.0 };
    SEARCH_COMPACT_H + 1.0 + SEARCH_PIVOT_H + body_h + status_h
}

fn apply_acrylic_backdrop_to_own_window(title: &str, dark: bool) -> bool {
    crate::win32_host::apply_acrylic_to_own_window(title, dark)
}

#[cfg(windows)]
fn is_own_window_visible(window: &Window) -> bool {
    use windows::Win32::UI::WindowsAndMessaging::IsWindowVisible;
    search_turn::with_search_hwnd(window, |raw| unsafe {
        IsWindowVisible(windows::Win32::Foundation::HWND(raw as _)).as_bool()
    }).unwrap_or(false)
}

#[cfg(not(windows))]
fn is_own_window_visible(_window: &Window) -> bool {
    true
}

fn build_search_window_options(title: &str, show: bool, cx: &App, work: Option<MonitorWorkArea>) -> WindowOptions {
    let bounds: Bounds<Pixels> = if let Some(wa) = work {
        let (wx, wy, ww, wh) = wa.logical_work();
        let (gx, gy, gh, _) = compute_search_placement(wx, wy, ww, wh, SEARCH_WINDOW_W, false, 0, false);
        Bounds::new(point(px(gx), px(gy)), size(px(SEARCH_WINDOW_W), px(gh)))
    } else if let Some(display) = cx.displays().into_iter().next().or_else(|| cx.primary_display()) {
        let b = display.bounds();
        let dx: f32 = b.origin.x.into();
        let dy: f32 = b.origin.y.into();
        let dw: f32 = b.size.width.into();
        let dh: f32 = b.size.height.into();
        let (gx, gy, gh, _) = compute_search_placement(dx, dy, dw, dh, SEARCH_WINDOW_W, false, 0, false);
        Bounds::new(point(px(gx), px(gy)), size(px(SEARCH_WINDOW_W), px(gh)))
    } else {
        Bounds::centered(None, size(px(SEARCH_WINDOW_W), px(SEARCH_COMPACT_H)), cx)
    };
    WindowOptions {
        titlebar: Some(TitlebarOptions {
            title: Some(title.to_string().into()),
            appears_transparent: true,
            ..Default::default()
        }),
        window_bounds: Some(WindowBounds::Windowed(bounds)),
        is_resizable: false,
        is_minimizable: false,
        is_movable: true,
        focus: show,
        show,
        kind: WindowKind::PopUp,
        window_background: WindowBackgroundAppearance::Blurred,
        ..Default::default()
    }
}

#[derive(Clone)]
enum IconCacheEntry {
    Pending { gen: u64 },
    Ready { image: Arc<Image>, last_used: u64 },
    Failed { last_used: u64 },
}

pub struct OmniSearchView {
    ctx: SharedShellContext,
    window_title: String,
    view_window: gpui_kit::AnyWindowHandle,
    input_state: Entity<InputState>,
    _input_sub: Subscription,
    query: String,
    frame_queries: FrameQueryBatch,
    category_order: CategoryOrder,
    active_filter: Option<SearchCategory>,
    service_status: SearchServiceStatus,
    fallback_snapshot: Arc<Vec<FallbackIndexEntry>>,
    index_bootstrapped: bool,
    silent_serve_sent: bool,
    results: Arc<Vec<SearchResultItem>>,
    nav: NavAndPreviewGuard,
    cold_requery: ColdRequeryController,
    cold_poll_task: Option<Task<()>>,
    scroll_handle: UniformListScrollHandle,
    focus_handle: FocusHandle,
    query_gen: Arc<AtomicU64>,
    pipe_path: String,
    fallback_roots: Vec<PathBuf>,
    order_store_dir: Option<PathBuf>,
    icon_cache: HashMap<String, IconCacheEntry>,
    icon_use_seq: u64,
    icon_gen: u64,
    inflight_icons: usize,
    status: SearchStatus,
    searching: bool,
    activation_layout_pending: bool,
    last_window_h: f32,
    max_visible_rows: usize,
}

impl Drop for OmniSearchView {
    fn drop(&mut self) {
        #[cfg(windows)] search_turn::finish_private_search_probe();
        self.cold_requery.on_exit();
        self.cold_poll_task = None;
        self.query_gen.fetch_add(1, Ordering::SeqCst);
    }
}

struct OpeningSearchSlot {
    pending_show: Option<SharedShellContext>,
}

thread_local! {
    static OPENING_SEARCH: RefCell<Option<OpeningSearchSlot>> = const { RefCell::new(None) };
}

struct OpeningSearchGuard;
impl OpeningSearchGuard {
    fn begin() -> Option<Self> {
        OPENING_SEARCH.with(|slot| {
            let mut slot = slot.borrow_mut();
            if slot.is_some() {
                return None;
            }
            *slot = Some(OpeningSearchSlot { pending_show: None });
            Some(Self)
        })
    }

    fn queue_pending_show(ctx: SharedShellContext) {
        OPENING_SEARCH.with(|slot| {
            if let Some(s) = slot.borrow_mut().as_mut() {
                s.pending_show = Some(ctx);
            }
        });
    }

    fn take_pending_show(&self) -> Option<SharedShellContext> {
        OPENING_SEARCH.with(|slot| slot.borrow_mut().as_mut()?.pending_show.take())
    }
}

impl Drop for OpeningSearchGuard {
    fn drop(&mut self) {
        OPENING_SEARCH.with(|slot| slot.borrow_mut().take());
    }
}

pub fn open_search(ctx: SharedShellContext, cx: &mut App) {
    crate::host_events::lifecycle(if ctx.prewarming { "search-warm" } else { "search-request" });
    if !ctx.prewarming {
        crate::focus_dismiss::notify_group_transition(AuxiliarySurfaceKind::OmniSearch, cx);
    }
    // Defer on App so reuse/open never collides with a borrowed tray or caller window.
    cx.defer(move |cx| open_search_after_dispatch(ctx, cx));
}

fn reuse_search_window(ctx: &SharedShellContext, cx: &mut App) -> bool {
    let Some(handle) = AuxiliarySurfaceKind::OmniSearch.window(cx) else {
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
            let Ok(view) = root.read(cx).view().clone().downcast::<OmniSearchView>() else {
                return false;
            };
            view.update(cx, |this, cx| this.on_activated(ctx, window, cx));
            crate::standby::reveal_search(window, cx);
            crate::host_events::lifecycle("search-revealed");
            true
        })
        .unwrap_or(false)
}

fn open_search_after_dispatch(ctx: SharedShellContext, cx: &mut App) {
    if reuse_search_window(&ctx, cx) {
        return;
    }
    let Some(guard) = OpeningSearchGuard::begin() else {
        if !ctx.prewarming {
            OpeningSearchGuard::queue_pending_show(ctx);
        }
        return;
    };
    let track_opening = !ctx.prewarming;
    if track_opening {
        crate::focus_dismiss::begin_surface_opening(AuxiliarySurfaceKind::OmniSearch, cx);
    }
    let tokens = ctx.tokens();
    apply_gpui_theme(&tokens, cx);
    let title = i18n::window_title(&ctx.i18n);
    let work = cursor_monitor_work_area();
    let initial_scale = work.map(|wa| wa.scale);
    let mut opts = build_search_window_options(&title, !ctx.prewarming, cx, work);
    crate::views::prepare_window(&ctx, &mut opts);
    let task = gpui_kit::open_window(opts, cx, move |window, cx| {
        crate::standby::install_search_handler(window, cx, initial_scale);
        let prewarming = ctx.prewarming;
        cx.new(|cx| OmniSearchView::new(ctx, prewarming, window, cx))
    });
    cx.spawn(async move |cx| {
        if let Ok((handle, view)) = task.await {
            crate::host_events::lifecycle("search-mounted");
            if track_opening {
                let _ = cx.update(|cx| handle.update(cx, |_, window, cx| {
                    view.read(cx).focus_handle(cx).focus(window, cx);
                    crate::standby::reveal_search(window, cx);
                }));
            }
        } else {
            crate::host_events::lifecycle("search-open-failed");
        }
        let pending = guard.take_pending_show();
        drop(guard);
        let _ = cx.update(|cx| {
            if track_opening {
                crate::focus_dismiss::end_surface_opening(AuxiliarySurfaceKind::OmniSearch, cx);
            }
            if let Some(next_ctx) = pending {
                open_search_after_dispatch(next_ctx, cx);
            }
        });
    })
    .detach();
}

impl OmniSearchView {
    pub fn new(
        ctx: SharedShellContext,
        prewarming: bool,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Self {
        #[cfg(windows)] search_turn::enable_private_search_probe(window, &ctx.data_dir);
        let tokens = ctx.tokens();
        let window_title = i18n::window_title(&ctx.i18n);
        let placeholder = i18n::placeholder(&ctx.i18n);
        let focus_handle = cx.focus_handle();
        let weak = cx.entity().downgrade();
        crate::focus_dismiss::register_dismiss_hook(
            window.window_handle().window_id(),
            move |cx| {
                let _ = weak.update(cx, |this, _| {
                    this.mark_hidden_and_cancel();
                });
            },
            cx,
        );

        let input_state = cx.new(|cx| InputState::new(window, cx).placeholder(placeholder));
        let input_sub = cx.subscribe_in(
            &input_state,
            window,
            |this, state, ev: &InputEvent, window, cx| match ev {
                InputEvent::Change => {
                    if state.read(cx).is_composing() {
                        return;
                    }
                    let next = state.read(cx).value().to_string();
                    if next != this.query {
                        this.query = next;
                        this.nav.on_query_edited();
                        this.status = SearchStatus::Idle;
                        this.queue_input_query(window, cx);
                    }
                }
                InputEvent::PressEnter { .. } => {
                    if state.read(cx).is_composing() {
                        return;
                    }
                    if !this.flush_input_query(window, cx) {
                        return;
                    }
                    if let Some(item) = this.results.get(this.nav.selected_index).cloned() {
                        this.execute_item(&item, window, cx);
                    }
                }
                InputEvent::Blur => {
                    crate::views::clipboard::fields::handle_input_blur(state, window, cx);
                }
                InputEvent::Focus => {}
            },
        );

        let order_dir = (!ctx.data_dir.as_os_str().is_empty()).then(|| ctx.data_dir.clone());
        let pipe_path = std::env::var("COOP_SEARCH_PIPE")
            .ok()
            .filter(|s| !s.trim().is_empty())
            .unwrap_or_else(|| SEARCH_PIPE_PATH.to_string());

        let mut view = Self {
            ctx,
            window_title,
            view_window: window.window_handle(),
            input_state,
            _input_sub: input_sub,
            query: String::new(),
            frame_queries: FrameQueryBatch::default(),
            category_order: CategoryOrder::default(),
            active_filter: None,
            service_status: SearchServiceStatus::OfflineNoService {
                reason: "probing".to_string(),
            },
            fallback_snapshot: Arc::new(Vec::new()),
            index_bootstrapped: false,
            silent_serve_sent: false,
            results: Arc::new(Vec::new()),
            nav: NavAndPreviewGuard::default(),
            cold_requery: ColdRequeryController::new(!prewarming),
            cold_poll_task: None,
            scroll_handle: UniformListScrollHandle::new(),
            focus_handle,
            query_gen: Arc::new(AtomicU64::new(0)),
            pipe_path,
            fallback_roots: Vec::new(),
            order_store_dir: order_dir,
            icon_cache: HashMap::new(),
            icon_use_seq: 0,
            icon_gen: 0,
            inflight_icons: 0,
            status: SearchStatus::Idle,
            searching: false,
            activation_layout_pending: false,
            last_window_h: SEARCH_COMPACT_H,
            max_visible_rows: SEARCH_MAX_VISIBLE_ROWS,
        };
        if prewarming {
            // GPUI's normal initial draw registers InputHandler only for the logically
            // focused field. Select its FocusId now, without native activation, selection
            // edits or an IMM association on the hidden standby window.
            let logical_input = view.focus_handle(cx);
            logical_input.focus(window, cx);
        } else {
            let _ = apply_acrylic_backdrop_to_own_window(&view.window_title, tokens.dark);
            view.focus_input(window, cx);
            view.ensure_index_bootstrapped(cx);
        }
        view
    }

    fn focus_input(&self, window: &mut Window, cx: &mut Context<Self>) {
        crate::views::clipboard::fields::clear_input_composition(&self.input_state, &self.query, window, cx);
        self.input_state.update(cx, |input, cx| {
            input.focus(window, cx);
            input.select_all(window, cx);
        });
    }

    fn is_window_currently_visible(&self, window: &Window) -> bool {
        if !self.cold_requery.is_visible() || !window.is_visible() {
            return false;
        }
        is_own_window_visible(window)
    }

    fn mark_hidden_and_cancel(&mut self) {
        #[cfg(windows)] search_turn::finish_private_search_probe();
        crate::host_events::lifecycle("search-hidden");
        self.frame_queries.cancel();
        self.cold_requery.on_hide();
        self.cold_poll_task = None;
        self.icon_gen = self.icon_gen.wrapping_add(1);
        self.query_gen.fetch_add(1, Ordering::SeqCst);
    }

    fn dismiss_search(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        crate::views::clipboard::fields::clear_input_composition(&self.input_state, &self.query, window, cx);
        self.mark_hidden_and_cancel();
        crate::views::dismiss(window, cx);
    }

    fn on_activated(&mut self, ctx: &SharedShellContext, window: &mut Window, cx: &mut Context<Self>) {
        // Query/layout during reveal must not target the old native monitor
        // before the queued atomic move has run.
        self.activation_layout_pending = true;
        self.ctx = ctx.clone();
        let tokens = self.ctx.tokens();
        apply_gpui_theme(&tokens, cx);
        let _ = apply_acrylic_backdrop_to_own_window(&self.window_title, tokens.dark);
        let placeholder = i18n::placeholder(&self.ctx.i18n);
        self.input_state.update(cx, |input, cx| {
            input.set_placeholder(placeholder, window, cx);
        });
        self.frame_queries.cancel();
        self.cold_requery.on_show();
        self.nav.on_activated();
        self.focus_input(window, cx);
        let already = self.index_bootstrapped;
        self.ensure_index_bootstrapped(cx);
        if already && !self.service_status.is_full_ready() {
            self.refresh_service_status(true, cx);
        }
        // A hidden deferred clear may have left older results in memory.
        // Rebuild (or clear) against the active generation on every reveal.
        self.trigger_search(window, cx);
        self.activation_layout_pending = false;
        self.reposition_to_cursor_monitor(window);
    }

    fn ensure_index_bootstrapped(&mut self, cx: &mut Context<Self>) {
        if self.index_bootstrapped {
            return;
        }
        self.index_bootstrapped = true;
        if let Some(dir) = self.order_store_dir.as_deref() {
            self.category_order = CategoryOrder::load_from(dir);
        }
        if self.fallback_roots.is_empty() {
            self.fallback_roots = resolve_fallback_roots(&self.ctx.data_dir);
        }
        self.refresh_service_status(true, cx);
        let roots = self.fallback_roots.clone();
        if !roots.is_empty() {
            cx.spawn(async move |this, cx| {
                let snap = cx
                    .background_executor()
                    .spawn(async move { Arc::new(build_fallback_snapshot(&roots, 2048)) })
                    .await;
                let _ = this.update(cx, |this, _| {
                    this.fallback_snapshot = snap;
                });
            })
            .detach();
        }
    }

    fn is_expanded(&self) -> bool {
        !self.query.trim().is_empty() || self.active_filter.is_some()
    }

    fn active_footer_status(&self) -> Option<(bool, String)> {
        if let Some(explicit) = i18n::format_status(&self.ctx.i18n, &self.status) {
            return Some(explicit);
        }
        if self.is_expanded() {
            return i18n::format_indexing_progress(&self.ctx.i18n, &self.service_status);
        }
        None
    }

    fn reposition_to_cursor_monitor(&mut self, window: &mut Window) {
        let Some(wa) = cursor_monitor_work_area() else {
            self.sync_window_height(window);
            return;
        };
        let (wx, wy, ww, wh) = wa.logical_work();
        let (x_dip, y_dip, target_h, max_rows) = compute_search_placement(
            wx,
            wy,
            ww,
            wh,
            SEARCH_WINDOW_W,
            self.is_expanded(),
            self.results.len(),
            self.active_footer_status().is_some(),
        );
        self.max_visible_rows = max_rows;
        self.last_window_h = target_h;
        Self::place_search(window, x_dip, y_dip, wa.scale, target_h);
    }

    fn place_search(window: &mut Window, x: f32, y: f32, scale: f32, h: f32) {
        let size = size(px(SEARCH_WINDOW_W), px(h));
        #[cfg(windows)]
        search_turn::place_search(window, (x * scale).round() as i32, (y * scale).round() as i32, scale, size, None);
        #[cfg(not(windows))] { let _ = (x, y, scale); window.resize(size); }
    }

    fn sync_window_height(&mut self, window: &mut Window) {
        if self.activation_layout_pending { return; }
        let expanded = self.is_expanded();
        let has_status = self.active_footer_status().is_some();
        if let Some(wa) = own_window_monitor_work_area(window).or_else(cursor_monitor_work_area) {
            let (wx, wy, ww, wh) = wa.logical_work();
            let (x_dip, y_dip, target, max_rows) = compute_search_placement(
                wx,
                wy,
                ww,
                wh,
                SEARCH_WINDOW_W,
                expanded,
                self.results.len(),
                has_status,
            );
            self.max_visible_rows = max_rows;
            if (target - self.last_window_h).abs() > 0.5 {
                self.last_window_h = target;
                #[cfg(windows)] search_turn::trace_query(QueryTrace::Height, self.frame_queries.applied_generation(), target.round() as i64);
                Self::place_search(window, x_dip, y_dip, wa.scale, target);
            }
            return;
        }
        self.max_visible_rows = SEARCH_MAX_VISIBLE_ROWS;
        let target = compute_search_window_height(expanded, self.results.len(), has_status);
        if (target - self.last_window_h).abs() > 0.5 {
            self.last_window_h = target;
            #[cfg(windows)] search_turn::trace_query(QueryTrace::Height, self.frame_queries.applied_generation(), target.round() as i64);
            window.resize(size(px(SEARCH_WINDOW_W), px(target)));
        }
    }

    fn next_icon_tick(&mut self) -> u64 {
        self.icon_use_seq = self.icon_use_seq.wrapping_add(1);
        self.icon_use_seq
    }

    fn evict_lru_icon(icon_cache: &mut HashMap<String, IconCacheEntry>) -> bool {
        let victim = icon_cache
            .iter()
            .filter_map(|(k, v)| match v {
                IconCacheEntry::Ready { last_used, .. } | IconCacheEntry::Failed { last_used } => {
                    Some((k, *last_used))
                }
                IconCacheEntry::Pending { .. } => None,
            })
            .min_by_key(|(_, ts)| *ts)
            .map(|(k, _)| k)
            .cloned();
        if let Some(key) = victim {
            icon_cache.remove(&key);
            true
        } else {
            false
        }
    }

    fn enqueue_missing_icons(&mut self, cx: &mut Context<Self>) {
        if self.inflight_icons >= MAX_INFLIGHT_ICON_LOADS {
            return;
        }
        let icon_gen = self.icon_gen;
        let mut batch: Vec<(String, PathBuf)> = Vec::new();
        let len = self.results.len();
        let focus = self.nav.selected_index.min(len.saturating_sub(1));
        let indices = (focus.saturating_sub(4)..(focus + 16).min(len)).chain(0..len.min(16));
        for idx in indices {
            let Some(path) = self
                .results
                .get(idx)
                .filter(|item| item.system_icon.is_none())
                .and_then(|item| item.path.as_ref())
            else {
                continue;
            };
            let key = icon_cache_key(path);
            if let Some(existing) = self.icon_cache.get_mut(&key) {
                let tick = self.icon_use_seq.wrapping_add(1);
                if let IconCacheEntry::Ready { last_used, .. } | IconCacheEntry::Failed { last_used } = existing {
                    self.icon_use_seq = tick;
                    *last_used = tick;
                }
                continue;
            }
            if self.inflight_icons + batch.len() >= MAX_INFLIGHT_ICON_LOADS {
                break;
            }
            let path = path.clone();
            while self.icon_cache.len() >= MAX_ICON_CACHE_ENTRIES && Self::evict_lru_icon(&mut self.icon_cache) {}
            if self.icon_cache.len() >= MAX_ICON_CACHE_ENTRIES {
                break;
            }
            self.icon_cache.insert(key.clone(), IconCacheEntry::Pending { gen: icon_gen });
            batch.push((key, path));
            if batch.len() >= MAX_ICON_BATCH_PER_TICK {
                break;
            }
        }
        if batch.is_empty() {
            return;
        }
        let batch_len = batch.len();
        self.inflight_icons += batch_len;
        let qgen_ref = Arc::clone(&self.query_gen);
        let expected_qgen = qgen_ref.load(Ordering::SeqCst);
        cx.spawn(async move |this, cx| {
            let loaded = cx
                .background_executor()
                .spawn(async move {
                    batch
                        .into_iter()
                        .map(|(k, p)| {
                            if qgen_ref.load(Ordering::SeqCst) != expected_qgen {
                                (k, None, true)
                            } else {
                                (k, load_file_icon_image(&p), false)
                            }
                        })
                        .collect::<Vec<_>>()
                })
                .await;
            let _ = this.update(cx, |this, cx| {
                this.inflight_icons = this.inflight_icons.saturating_sub(batch_len);
                let mut changed = false;
                for (key, img_opt, cancelled) in loaded {
                    if cancelled {
                        if matches!(this.icon_cache.get(&key), Some(IconCacheEntry::Pending { gen }) if *gen == icon_gen) {
                            this.icon_cache.remove(&key);
                        }
                        continue;
                    }
                    while !this.icon_cache.contains_key(&key)
                        && this.icon_cache.len() >= MAX_ICON_CACHE_ENTRIES
                        && Self::evict_lru_icon(&mut this.icon_cache)
                    {}
                    let tick = this.next_icon_tick();
                    let entry = match img_opt {
                        Some(image) => { changed = true; IconCacheEntry::Ready { image, last_used: tick } }
                        None => IconCacheEntry::Failed { last_used: tick },
                    };
                    this.icon_cache.insert(key, entry);
                }
                if changed { cx.notify(); }
            });
        })
        .detach();
    }

    fn apply_search_results(
        &mut self,
        results: Vec<SearchResultItem>,
        content_unavailable: bool,
        preserve_selection: bool,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let prev_sel = if preserve_selection && self.nav.result_nav_active {
            self.results.get(self.nav.selected_index).map(|it| (it.id.clone(), it.path.clone()))
        } else {
            None
        };
        self.searching = false;
        self.results = Arc::new(results);
        if let Some((prev_id, prev_path)) = prev_sel {
            if let Some(pos) = self.results.iter().position(|it| {
                (prev_path.is_some() && it.path == prev_path) || it.id == prev_id
            }) {
                self.nav.selected_index = pos;
            } else {
                self.nav.clamp_selection(self.results.len());
            }
        } else {
            self.nav.clamp_selection(self.results.len());
        }
        if content_unavailable {
            self.status = SearchStatus::ContentUnavailable;
        }
        self.enqueue_missing_icons(cx);
        self.sync_window_height(window);
        cx.notify();
    }

    fn ensure_cold_requery_scheduled(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if !self.is_window_currently_visible(window) {
            self.mark_hidden_and_cancel();
            return;
        }
        let Some((poll_id, query_gen)) = self.cold_requery.start_poll_cycle(&self.service_status) else {
            self.cold_poll_task = None;
            return;
        };
        self.cold_poll_task = Some(cx.spawn_in(window, async move |this, cx| {
            loop {
                let delay = this
                    .update_in(cx, |this, window, _| {
                        if !this.is_window_currently_visible(window) {
                            this.mark_hidden_and_cancel();
                            return None;
                        }
                        if this.cold_requery.active_poll_id() != poll_id
                            || this.cold_requery.query_gen() != query_gen
                        {
                            return None;
                        }
                        Some(this.cold_requery.next_delay(Instant::now()))
                    })
                    .ok()
                    .flatten();
                let Some(delay) = delay else { break };
                cx.background_executor().timer(delay).await;

                let prep = this
                    .update_in(cx, |this, window, _| {
                        if !this.is_window_currently_visible(window) {
                            this.mark_hidden_and_cancel();
                            return None;
                        }
                        if this.cold_requery.active_poll_id() != poll_id
                            || this.cold_requery.query_gen() != query_gen
                        {
                            return None;
                        }
                        Some((
                            this.pipe_path.clone(),
                            Arc::clone(&this.fallback_snapshot),
                            this.fallback_roots.clone(),
                            this.category_order.clone(),
                            Arc::clone(&this.ctx.i18n),
                        ))
                    })
                    .ok()
                    .flatten();
                let Some((pipe, snapshot, roots, order, catalog)) = prep else { break };

                let probe_pipe = pipe.clone();
                let next_status = cx
                    .background_executor()
                    .spawn(async move { probe_search_service(&probe_pipe) })
                    .await;

                let step = this
                    .update_in(cx, |this, window, cx| {
                        if !this.is_window_currently_visible(window) {
                            this.mark_hidden_and_cancel();
                            return None;
                        }
                        // Another edit/poll may have started while the pipe probe awaited.
                        // Its stale status must never paint or resize newer results.
                        if this.cold_requery.active_poll_id() != poll_id
                            || this.cold_requery.query_gen() != query_gen {
                            return None;
                        }
                        let (action, ticket) = this.cold_requery.on_status_tick(
                            poll_id,
                            query_gen,
                            &this.service_status,
                            &next_status,
                            Instant::now(),
                        );
                        this.apply_service_status(next_status, window, cx);
                        match (action, ticket) {
                            (ColdTickAction::RequeryAndContinue | ColdTickAction::RequeryOnceAndStop, Some(t)) => {
                                Some((action, t))
                            }
                            _ => None,
                        }
                    })
                    .ok()
                    .flatten();
                let Some((action, ticket)) = step else { break };

                let q = ticket.query.clone();
                let f = ticket.filter;
                let (results, content_unavail) = cx
                    .background_executor()
                    .spawn(async move {
                        run_background_search_i18n(&q, &pipe, &snapshot, &roots, &order, f, &catalog)
                    })
                    .await;

                let applied = this
                    .update_in(cx, |this, window, cx| {
                        if !this.is_window_currently_visible(window) {
                            this.mark_hidden_and_cancel();
                            return false;
                        }
                        if !this.cold_requery.accept_results(
                            ticket.query_gen,
                            ticket.rev,
                            &ticket.query,
                            ticket.filter,
                        ) {
                            return false;
                        }
                        this.apply_search_results(results, content_unavail, true, window, cx);
                        true
                    })
                    .unwrap_or(false);
                if !applied || action == ColdTickAction::RequeryOnceAndStop {
                    break;
                }
            }
        }));
    }

    fn invalidate_query(&mut self) -> u64 {
        self.cold_poll_task = None;
        let seq = self.cold_requery.on_query_changed(&self.query, self.active_filter);
        self.query_gen.store(seq, Ordering::SeqCst);
        seq
    }

    fn queue_input_query(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        // Every real edit invalidates old broker results and in-flight work,
        // even while the native queue is still delivering subsequent characters.
        let seq = self.invalidate_query();
        #[cfg(windows)]
        {
            search_turn::trace_query(QueryTrace::Edit, seq, 0);
            let ticket = self.frame_queries.enqueue(seq);
            let weak = cx.entity().downgrade();
            let mut owned_window = window.to_async(cx);
            if gpui_windows::search_turn::defer(window, move || {
                let _ = owned_window.update(|window, cx| {
                    let _ = weak.update(cx, |this, cx| {
                        if let Some(seq) = this.frame_queries.take_frame(ticket) {
                            this.run_pending_query(seq, window, cx);
                        }
                    });
                });
            }) {
                return;
            }
        }
        // Paste/IME, programmatic edits or dispatch outside the ordinary pump
        // remain immediate. No timer or frame delay is introduced for them.
        self.frame_queries.cancel();
        self.run_query(seq, window, cx);
    }

    fn run_pending_query(&mut self, seq: u64, window: &mut Window, cx: &mut Context<Self>) -> bool {
        if self.query_gen.load(Ordering::SeqCst) != seq || !self.is_window_currently_visible(window) {
            return false;
        }
        self.run_query(seq, window, cx);
        true
    }

    fn flush_input_query(&mut self, window: &mut Window, cx: &mut Context<Self>) -> bool {
        if let Some(seq) = self.frame_queries.take_now() {
            if !self.run_pending_query(seq, window, cx) {
                return false;
            }
        }
        // A failed or cancelled input-turn callback may have already taken the
        // ticket. Its old results must still be ineligible for all actions.
        self.frame_queries.results_current(self.query_gen.load(Ordering::SeqCst))
            && self.is_window_currently_visible(window)
    }

    fn trigger_search(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        // Filters, clearing and activation supersede any deferred input query.
        self.frame_queries.cancel();
        let seq = self.invalidate_query();
        self.run_query(seq, window, cx);
    }

    fn run_query(&mut self, seq: u64, window: &mut Window, cx: &mut Context<Self>) {
        #[cfg(windows)] search_turn::trace_query(QueryTrace::Query, seq, 0);
        if !self.is_expanded() {
            self.searching = false;
            self.results = Arc::new(Vec::new());
            self.frame_queries.mark_applied(seq, false);
            #[cfg(windows)] search_turn::trace_query(QueryTrace::Applied, seq, 0);
            self.nav.on_query_edited();
            self.sync_window_height(window);
            cx.notify();
            return;
        }
        self.ensure_index_bootstrapped(cx);

        // Stage 1 (<1ms): instant in-memory results for immediate window expansion.
        let instant = run_instant_local_search_i18n(
            &self.query,
            &self.fallback_snapshot,
            &self.category_order,
            self.active_filter,
            &self.ctx.i18n,
        );
        self.results = Arc::new(instant);
        self.frame_queries.mark_applied(seq, true);
        #[cfg(windows)] search_turn::trace_query(QueryTrace::Applied, seq, 0);
        self.nav.on_query_edited();
        self.searching = true;
        self.enqueue_missing_icons(cx);
        self.sync_window_height(window);
        cx.notify();

        // Stage 2 (background): full pipe/port/content query with stale generation discard.
        let gen_ref = Arc::clone(&self.query_gen);
        let query = self.query.clone();
        let query_check = query.clone();
        let pipe = self.pipe_path.clone();
        let snapshot = Arc::clone(&self.fallback_snapshot);
        let roots = self.fallback_roots.clone();
        let order = self.category_order.clone();
        let filter = self.active_filter;
        let catalog = Arc::clone(&self.ctx.i18n);
        let should_probe = !self.service_status.is_full_ready() && self.cold_requery.query_uses_index();

        cx.spawn_in(window, async move |this, cx| {
            // The broker serves one connection at a time. Suppress intermediate
            // prefixes before they acquire the pipe, not just after they finish.
            cx.background_executor().timer(Duration::from_millis(75)).await;
            if gen_ref.load(Ordering::SeqCst) != seq { return; }
            let current = Arc::clone(&gen_ref);
            let (results, content_unavailable, probed) = cx
                .background_executor()
                .spawn(async move {
                    if current.load(Ordering::SeqCst) != seq { return (Vec::new(), false, None); }
                    let (rows, unavail) = run_background_search_i18n(
                        &query, &pipe, &snapshot, &roots, &order, filter, &catalog,
                    );
                    let status = (should_probe && current.load(Ordering::SeqCst) == seq)
                        .then(|| probe_search_service(&pipe));
                    (rows, unavail, status)
                })
                .await;
            if gen_ref.load(Ordering::SeqCst) != seq {
                return;
            }
            let _ = this.update_in(cx, |this, window, cx| {
                if this.query_gen.load(Ordering::SeqCst) != seq || !this.is_window_currently_visible(window) {
                    return;
                }
                if let Some(status) = probed {
                    this.service_status = status;
                }
                if !this.cold_requery.accept_results(seq, 1, &query_check, filter) {
                    return;
                }
                this.apply_search_results(results, content_unavailable, false, window, cx);
                if this.service_status.is_indexing() {
                    this.ensure_cold_requery_scheduled(window, cx);
                }
            });
        })
        .detach();
    }

    fn reorder_categories(&mut self, from: SearchCategory, to: SearchCategory, cx: &mut Context<Self>) {
        if self.category_order.reorder(from, to) {
            if let Some(dir) = self.order_store_dir.as_deref() {
                let _ = self.category_order.save_to(dir);
            }
            self.status = SearchStatus::Reordered { from, to };
            Arc::make_mut(&mut self.results)
                .sort_by_key(|item| self.category_order.rank(item.category));
            cx.notify();
        }
    }

    fn dispatch_ipc(&mut self, cmd: KernelCommand, cx: &mut Context<Self>) {
        let req = self.ctx.ipc.submit(cmd);
        self.status = SearchStatus::IpcPending;
        cx.notify();
        cx.spawn(async move |this, cx| {
            let outcome = req.await;
            let _ = this.update(cx, |this, cx| {
                if this.status != SearchStatus::IpcPending {
                    return;
                }
                this.status = match outcome {
                    KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => SearchStatus::IpcAccepted,
                    KernelIpcOutcome::Ack {
                        status: KernelStatus::Unsupported | KernelStatus::NotRegistered,
                        ..
                    } => SearchStatus::IpcUnavailable,
                    KernelIpcOutcome::Ack { .. } => SearchStatus::IpcFailed,
                    KernelIpcOutcome::TransportError { .. } => SearchStatus::IpcOffline,
                };
                cx.notify();
            });
        })
        .detach();
    }

    fn offline_locked(&self) -> bool {
        crate::settings_store::SettingsStore::from_data_dir(self.ctx.data_dir.clone(), true)
            .is_pure_offline_locked(&self.ctx.settings)
    }

    fn finish_open(&mut self, result: Result<(), SearchStatus>, window: &mut Window, cx: &mut Context<Self>) {
        if let Err(reason) = result {
            self.status = reason;
            self.sync_window_height(window);
            cx.notify();
        } else {
            self.status = SearchStatus::Idle;
            self.dismiss_search(window, cx);
        }
    }

    fn execute_item(&mut self, item: &SearchResultItem, window: &mut Window, cx: &mut Context<Self>) {
        match &item.action {
            SearchAction::SummonTool { tool_id, payload } => {
                self.dispatch_ipc(
                    KernelCommand::Summon {
                        tool_id: *tool_id,
                        payload: payload.clone(),
                    },
                    cx,
                );
            }
            SearchAction::SystemCommand(id) => {
                let result = commands::open(id, self.offline_locked());
                self.finish_open(result, window, cx);
            }
            SearchAction::OpenUrl(url) => {
                let result = commands::open_bookmark(url, self.offline_locked());
                self.finish_open(result, window, cx);
            }
            SearchAction::OpenApp(target) => {
                let result = if engine::valid_apps_folder(target) {
                    crate::win32_shell_ops::shell_execute_open_no_ui(target)
                        .map_err(|_| SearchStatus::OpenFailed)
                } else {
                    Err(SearchStatus::OpenFailed)
                };
                self.finish_open(result, window, cx);
            }
            SearchAction::OpenFile(path) => {
                let result = open_path_with_shell(path).map_err(|_| SearchStatus::OpenFailed);
                self.finish_open(result, window, cx);
            }
            SearchAction::QuickLookFile(path) => {
                self.open_quicklook_target(path.clone(), window, cx);
            }
            SearchAction::OpenPortKiller { query, protected, .. } => {
                if *protected {
                    self.status = SearchStatus::ProtectedProcess;
                    self.sync_window_height(window);
                    cx.notify();
                    return;
                }
                self.dispatch_ipc(
                    KernelCommand::Summon {
                        tool_id: 30,
                        payload: query.clone(),
                    },
                    cx,
                );
            }
            SearchAction::CopyMathResult(ans) => {
                cx.write_to_clipboard(ClipboardItem::new_string(ans.clone()));
                self.status = SearchStatus::CopiedMath(ans.clone());
                self.sync_window_height(window);
                cx.notify();
            }
        }
    }

    fn open_quicklook_target(&mut self, path: PathBuf, window: &mut Window, cx: &mut Context<Self>) {
        let name = path
            .file_name()
            .and_then(|s| s.to_str())
            .map(ToOwned::to_owned)
            .unwrap_or_else(|| path.to_string_lossy().to_string());
        crate::views::quicklook::open_quicklook_for_path(self.ctx.clone(), path, cx);
        self.status = SearchStatus::QuickLookOpened(name);
        self.sync_window_height(window);
        cx.notify();
    }

    fn move_selection(&mut self, delta: isize, is_held: bool, cx: &mut Context<Self>) {
        let Some(next) = self.nav.step_selection(delta, self.results.len(), is_held) else {
            return;
        };
        self.scroll_handle.scroll_to_item(next, ScrollStrategy::Nearest);
        self.enqueue_missing_icons(cx);
        cx.notify();
    }

    fn clear_query(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.query.clear();
        self.active_filter = None;
        self.nav.on_query_edited();
        self.status = SearchStatus::Idle;
        self.input_state.update(cx, |input, cx| {
            input.set_value("", window, cx);
        });
        self.trigger_search(window, cx);
    }

    fn handle_capture_key_down(
        &mut self,
        ev: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self.input_state.read(cx).is_composing() {
            return;
        }
        let key = ev.keystroke.key.as_str();
        let mods = &ev.keystroke.modifiers;
        if ev.is_held && matches!(key, "escape" | "enter") {
            cx.stop_propagation();
            return;
        }
        if matches!(key, "enter" | "up" | "down" | "pageup" | "pagedown")
            || (key == "space" && !mods.alt && !mods.shift && (mods.control || self.nav.result_nav_active))
            || (mods.control && mods.shift && !mods.alt
                && (key.eq_ignore_ascii_case("c") || key.eq_ignore_ascii_case("o")))
        {
            if !self.flush_input_query(window, cx) {
                cx.stop_propagation();
                return;
            }
        }
        if mods.control && !mods.alt {
            if mods.shift && key.eq_ignore_ascii_case("c") {
                if let Some(item) = self.results.get(self.nav.selected_index).cloned() {
                    if self.copy_item_path(&item, window, cx) {
                        cx.stop_propagation();
                        return;
                    }
                }
            }
            if mods.shift && key.eq_ignore_ascii_case("o") {
                if let Some(item) = self.results.get(self.nav.selected_index).cloned() {
                    if self.locate_item_file(&item, window, cx) {
                        cx.stop_propagation();
                        return;
                    }
                }
            }
            if key == "a" && !mods.shift {
                self.focus_input(window, cx);
                cx.stop_propagation();
                return;
            }
            if !mods.shift {
                if let Some(digit) = key.chars().next().filter(|c| ('1'..='6').contains(c)) {
                    let idx = (digit as usize) - ('1' as usize);
                    if let Some(&cat) = self.category_order.order.get(idx) {
                        self.active_filter = if self.active_filter == Some(cat) { None } else { Some(cat) };
                        self.trigger_search(window, cx);
                        cx.stop_propagation();
                        return;
                    }
                }
            }
        }
        match key {
            "enter" if !mods.alt && !mods.control && !mods.shift => {
                cx.stop_propagation();
                if let Some(item) = self.results.get(self.nav.selected_index).cloned() {
                    self.execute_item(&item, window, cx);
                }
            }
            "escape" => {
                cx.stop_propagation();
                if self.is_expanded() {
                    self.clear_query(window, cx);
                } else {
                    self.dismiss_search(window, cx);
                }
            }
            "up" if !self.results.is_empty() => {
                cx.stop_propagation();
                self.move_selection(-1, ev.is_held, cx);
            }
            "down" if !self.results.is_empty() => {
                cx.stop_propagation();
                self.move_selection(1, ev.is_held, cx);
            }
            "pageup" if !self.results.is_empty() => {
                cx.stop_propagation();
                self.move_selection(-(self.max_visible_rows as isize), ev.is_held, cx);
            }
            "pagedown" if !self.results.is_empty() => {
                cx.stop_propagation();
                self.move_selection(self.max_visible_rows as isize, ev.is_held, cx);
            }
            "left" | "right" | "home" | "end" | "backspace" | "delete" => {
                self.nav.on_caret_or_edit_key();
            }
            "space" => {
                let selected_path = self
                    .results
                    .get(self.nav.selected_index)
                    .and_then(|i| i.path.as_deref());
                match self.nav.decide_space(
                    mods.control,
                    mods.alt,
                    mods.shift,
                    ev.is_held,
                    selected_path,
                    Instant::now(),
                ) {
                    SpaceDecision::InsertIntoQuery => {}
                    SpaceDecision::SwallowOnly => cx.stop_propagation(),
                    SpaceDecision::Preview(path) => {
                        cx.stop_propagation();
                        self.open_quicklook_target(path, window, cx);
                    }
                }
            }
            _ => {}
        }
    }
}

impl AuxiliarySurfaceView for OmniSearchView {
    fn surface_kind() -> AuxiliarySurfaceKind {
        AuxiliarySurfaceKind::OmniSearch
    }

    fn apply_context(&mut self, ctx: &SharedShellContext, cx: &mut Context<Self>) {
        self.ctx = ctx.clone();
        if ctx.prewarming {
            return;
        }
        let tokens = self.ctx.tokens();
        apply_gpui_theme(&tokens, cx);
        let _ = apply_acrylic_backdrop_to_own_window(&self.window_title, tokens.dark);
        self.ensure_index_bootstrapped(cx);
        cx.notify();
    }
}

impl Focusable for OmniSearchView {
    fn focus_handle(&self, cx: &App) -> FocusHandle {
        self.input_state.read(cx).focus_handle(cx)
    }
}

#[cfg(test)]
#[path = "search_tests.rs"]
mod tests;
