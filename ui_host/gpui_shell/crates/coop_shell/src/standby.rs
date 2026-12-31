// Purpose: Keep host-owned GPUI windows resident without activating them.
// Entry: configure, prepare_window, install_close_handler, dismiss, reveal.
// Scope: Main window plus the search, clipboard and OCR workspaces.
// Ownership: GPUI owns the HWND. The shell only borrows it until window close.
// Thread: UI thread only. Resident windows hide synchronously on close.
// Failure: Missing handle permits normal close instead of trapping the user.

use crate::views::{AuxiliarySurfaceKind as Surface, SharedShellContext};
use crate::win32_host::own_window;
use gpui_kit::{App, Bounds, Global, Pixels, Window, WindowBounds, WindowId, WindowOptions};
use std::cell::RefCell;
use std::collections::HashMap;
use std::ffi::c_void;
use std::rc::Rc;
use std::sync::{Arc, Mutex};
use std::task::{Poll, Waker};
use windows::Win32::Foundation::HWND;
use windows::Win32::System::Threading::{
    CloseThreadpool, CreateThreadpool, PTP_POOL, SetThreadpoolThreadMaximum,
    SetThreadpoolThreadMinimum, TP_CALLBACK_ENVIRON_V3, TP_CALLBACK_PRIORITY_LOW,
};
use windows::Win32::UI::WindowsAndMessaging::{
    GetWindowThreadProcessId, IsIconic, IsWindowVisible, SetWindowPos, ShowWindow, SWP_NOACTIVATE,
    SWP_NOZORDER, SW_HIDE, SW_SHOW,
};

#[repr(C)]
struct FileTime {
    low: u32,
    high: u32,
}

type TpTimerCallback =
    unsafe extern "system" fn(instance: *mut c_void, context: *mut c_void, timer: *mut c_void);

#[link(name = "kernel32")]
extern "system" {
    fn CreateThreadpoolTimer(
        pfnti: TpTimerCallback,
        pv: *mut c_void,
        pcbe: *mut c_void,
    ) -> *mut c_void;
    fn SetThreadpoolTimer(
        pti: *mut c_void,
        pft_due_time: *const FileTime,
        ms_period: u32,
        ms_window_length: u32,
    );
    fn WaitForThreadpoolTimerCallbacks(pti: *mut c_void, f_cancel_pending_callbacks: i32);
    fn CloseThreadpoolTimer(pti: *mut c_void);
}

struct TrimSignal {
    state: Mutex<(u64, Option<Waker>)>,
}

impl TrimSignal {
    fn new() -> Arc<Self> {
        Arc::new(Self {
            state: Mutex::new((0, None)),
        })
    }

    fn epoch(&self) -> u64 {
        self.state.lock().unwrap_or_else(|e| e.into_inner()).0
    }

    fn wait_after(
        self: &Arc<Self>,
        seen: u64,
    ) -> impl std::future::Future<Output = u64> + 'static {
        let signal = Arc::clone(self);
        std::future::poll_fn(move |cx| {
            let mut guard = signal.state.lock().unwrap_or_else(|e| e.into_inner());
            if guard.0 != seen {
                return Poll::Ready(guard.0);
            }
            guard.1 = Some(cx.waker().clone());
            Poll::Pending
        })
    }
}

unsafe extern "system" fn trim_timer_callback(
    _instance: *mut c_void,
    context: *mut c_void,
    _timer: *mut c_void,
) {
    static ECO_ONCE: std::sync::Once = std::sync::Once::new();
    ECO_ONCE.call_once(crate::host_events::enable_current_thread_ecoqos);
    if context.is_null() {
        return;
    }
    let signal = &*(context as *const TrimSignal);
    let waker = {
        let mut guard = signal.state.lock().unwrap_or_else(|e| e.into_inner());
        guard.0 = guard.0.wrapping_add(1);
        guard.1.take()
    };
    if let Some(waker) = waker {
        waker.wake();
    }
}

#[derive(Clone, Copy)]
struct SendPool(PTP_POOL);
unsafe impl Send for SendPool {}
unsafe impl Sync for SendPool {}

fn standby_timer_pool() -> PTP_POOL {
    static POOL: std::sync::OnceLock<SendPool> = std::sync::OnceLock::new();
    POOL.get_or_init(|| unsafe {
        let Ok(pool) = CreateThreadpool(None) else {
            return SendPool(PTP_POOL::default());
        };
        SetThreadpoolThreadMaximum(pool, 1);
        if SetThreadpoolThreadMinimum(pool, 1).is_err() {
            CloseThreadpool(pool);
            return SendPool(PTP_POOL::default());
        }
        SendPool(pool)
    })
    .0
}

struct IdleTrimTimer {
    raw: *mut c_void,
    signal: Arc<TrimSignal>,
    signal_ptr: *const TrimSignal,
}

impl IdleTrimTimer {
    fn new() -> Option<Self> {
        let signal = TrimSignal::new();
        let signal_ptr = Arc::into_raw(Arc::clone(&signal));
        let pool = standby_timer_pool();
        let environ = TP_CALLBACK_ENVIRON_V3 {
            Version: 3,
            Pool: pool,
            CallbackPriority: TP_CALLBACK_PRIORITY_LOW,
            Size: std::mem::size_of::<TP_CALLBACK_ENVIRON_V3>() as u32,
            ..Default::default()
        };
        let pcbe = if pool == PTP_POOL::default() {
            std::ptr::null_mut()
        } else {
            (&environ as *const TP_CALLBACK_ENVIRON_V3) as *mut c_void
        };
        let raw = unsafe {
            CreateThreadpoolTimer(
                trim_timer_callback,
                signal_ptr as *mut c_void,
                pcbe,
            )
        };
        if raw.is_null() {
            unsafe { drop(Arc::from_raw(signal_ptr)) };
            return None;
        }
        Some(Self { raw, signal, signal_ptr })
    }

    fn arm(&self, delay: std::time::Duration) {
        let ticks = (delay.as_nanos() / 100).clamp(1, i64::MAX as u128) as i64;
        let rel = (-ticks) as u64;
        let due = FileTime { low: rel as u32, high: (rel >> 32) as u32 };
        // Allow 250 ms Windows timer coalescing for non-urgent idle memory trims.
        unsafe { SetThreadpoolTimer(self.raw, &due, 0, 250) };
    }

    fn disarm(&self) {
        unsafe { SetThreadpoolTimer(self.raw, std::ptr::null(), 0, 0) };
    }

    fn signal(&self) -> Arc<TrimSignal> {
        Arc::clone(&self.signal)
    }
}

impl Drop for IdleTrimTimer {
    fn drop(&mut self) {
        unsafe {
            SetThreadpoolTimer(self.raw, std::ptr::null(), 0, 0);
            WaitForThreadpoolTimerCallbacks(self.raw, 1);
            CloseThreadpoolTimer(self.raw);
            drop(Arc::from_raw(self.signal_ptr));
        }
    }
}

#[derive(Default)]
struct Standby {
    hosted: bool,
    enabled: bool,
    sweep_queued: bool,
    trim_due: Option<std::time::Instant>,
    trim_armed: bool,
    trim_timer: Option<IdleTrimTimer>,
    events: Option<crate::host_events::Events>,
    windows: HashMap<WindowId, Resident>,
}
impl Global for Standby {}

pub fn bind_events(events: Option<crate::host_events::Events>, cx: &mut App) {
    cx.global_mut::<Standby>().events = events;
}

fn reclaim_process_heaps() -> bool {
    #[repr(C)]
    struct HeapOptimizeResourcesInfo {
        version: u32,
        flags: u32,
    }
    #[link(name = "kernel32")]
    extern "system" {
        fn GetProcessHeap() -> *mut c_void;
        fn HeapSetInformation(
            heap_handle: *mut c_void,
            heap_information_class: i32,
            heap_information: *mut c_void,
            heap_information_length: usize,
        ) -> i32;
    }
    const HEAP_OPTIMIZE_RESOURCES: i32 = 3;
    const CURRENT_VERSION: u32 = 1;
    let mut info = HeapOptimizeResourcesInfo {
        version: CURRENT_VERSION,
        flags: 0,
    };
    unsafe {
        if HeapSetInformation(
            std::ptr::null_mut(),
            HEAP_OPTIMIZE_RESOURCES,
            &mut info as *mut HeapOptimizeResourcesInfo as *mut c_void,
            std::mem::size_of::<HeapOptimizeResourcesInfo>(),
        ) != 0
        {
            return true;
        }
        let heap = GetProcessHeap();
        !heap.is_null()
            && HeapSetInformation(
                heap,
                HEAP_OPTIMIZE_RESOURCES,
                &mut info as *mut HeapOptimizeResourcesInfo as *mut c_void,
                std::mem::size_of::<HeapOptimizeResourcesInfo>(),
            ) != 0
    }
}

impl Standby {
    fn activity(&mut self) {
        self.trim_due = None;
        if let Some(timer) = &self.trim_timer {
            timer.disarm();
        }
        if let Some(events) = &self.events {
            events.set_trimmed_hidden(false);
        } else {
            let _ = crate::host_events::set_process_standby_ecoqos(false);
        }
    }

    fn trim(&mut self) {
        if !self.enabled || self.windows.is_empty() || !self.windows.values().all(|r| r.hidden) {
            return;
        }
        let _ = reclaim_process_heaps();
        if crate::win32_shell_ops::trim_working_set() && self.windows.values().all(|r| r.hidden) {
            self.trim_due = None;
            if let Some(events) = &self.events {
                let _ = events.try_enter_trimmed_hidden();
            } else {
                let _ = crate::host_events::set_process_standby_ecoqos(true);
            }
        }
    }
}

pub fn trim_from_host(cx: &mut App) {
    // Repeated host idle notifications must not bypass or extend the quiet period.
    if cx.global::<Standby>().trim_due.is_none() { schedule_trim(cx); }
}

pub fn note_request(cx: &mut App) {
    cx.global_mut::<Standby>().activity();
    // Requests such as shortcut updates need not reveal a window.
    schedule_trim(cx);
}

#[derive(Clone, Copy)]
struct Resident {
    return_to: Option<(HWND, u32)>,
    hwnd: Option<HWND>,
    home: bool,
    hidden: bool,
    initial_placement: bool,
    visibility_gen: u64,
}

impl Resident {
    fn may_auto_dismiss(self) -> bool {
        !self.home
    }

    fn retire(self, enabled: bool, visible: bool) -> bool {
        !enabled && self.may_auto_dismiss() && self.hidden && !visible
    }
}

// GPUI's Windows backend exposes neither get_title nor the HWND through gpui-kit.
// Match only titles supplied by our own constructors. Window::new and its build
// closure run synchronously together, even if several opens were queued.
#[derive(Clone, Copy)]
struct InitialWindow {
    native_hidden: bool,
    reserved: bool,
    bounds: Option<Bounds<Pixels>>,
}

impl InitialWindow {
    fn standby_hidden(self) -> bool {
        self.native_hidden && !self.reserved
    }
}

thread_local! {
    static EXPECTED: RefCell<HashMap<String, InitialWindow>> = RefCell::new(HashMap::new());
}

fn warm_targets(initial: Option<Surface>) -> impl Iterator<Item = Surface> {
    [Surface::OmniSearch, Surface::ClipboardDrawer, Surface::Ocr]
        .into_iter()
        .filter(move |kind| Some(*kind) != initial)
}

pub fn prewarm(mut shared: SharedShellContext, initial: Option<Surface>, cx: &mut App) {
    if !enabled(cx) || shared.settings.destroy_ui {
        return;
    }
    shared.prewarming = true;
    for kind in warm_targets(initial) {
        let ctx = shared.clone();
        App::defer(cx, move |cx| {
            if enabled(cx) && kind.window(cx).is_none() {
                kind.show(ctx, cx);
            }
        });
    }
}

pub fn configure(hosted: bool, enabled: bool, opts: &WindowOptions, cx: &mut App) {
    cx.set_global(Standby {
        hosted,
        enabled,
        trim_timer: (hosted && enabled).then(IdleTrimTimer::new).flatten(),
        ..Default::default()
    });
    expect_window(opts, false);
    cx.on_window_closed(|cx, id| {
        cx.global_mut::<Standby>().windows.remove(&id);
        crate::focus_dismiss::on_window_closed(id, cx);
    })
    .detach();
}

pub(crate) fn hwnd_of(id: WindowId, cx: &App) -> Option<HWND> {
    cx.try_global::<Standby>()
        .and_then(|s| s.windows.get(&id))
        .and_then(|r| r.hwnd)
        .filter(|&h| ours(h))
}

pub(crate) fn is_hidden(id: WindowId, cx: &App) -> bool {
    cx.try_global::<Standby>()
        .and_then(|s| s.windows.get(&id))
        .is_some_and(|r| r.hidden)
}

// A stale initial launch flag is insufficient evidence that the last
// auxiliary may take down the UI. Require a matching, hidden home window.
pub fn home_is_hidden(id: WindowId, cx: &App) -> bool {
    cx.try_global::<Standby>()
        .and_then(|s| s.windows.get(&id))
        .is_some_and(|r| {
            r.home && r.hidden && r.hwnd.filter(|&h| ours(h))
                .is_some_and(|hwnd| !unsafe { IsWindowVisible(hwnd) }.as_bool())
        })
}

pub fn enabled(cx: &App) -> bool {
    cx.try_global::<Standby>().is_some_and(|s| s.enabled)
}

pub fn set_enabled(enabled: bool, cx: &mut App) {
    if cx.try_global::<Standby>().is_some_and(|s| s.hosted) {
        let pool = cx.global_mut::<Standby>();
        pool.enabled = enabled;
        if !enabled {
            pool.activity();
            queue_sweep(cx);
        }
    }
}

fn queue_sweep(cx: &mut App) {
    let pool = cx.global_mut::<Standby>();
    if pool.enabled || !pool.hosted || pool.sweep_queued {
        return;
    }
    pool.sweep_queued = true;
    gpui_kit::App::defer(cx, move |cx| {
        cx.global_mut::<Standby>().sweep_queued = false;
        if enabled(cx) {
            return;
        }
        for handle in cx.windows() {
            let Some(&entry) = cx.global::<Standby>().windows.get(&handle.window_id()) else {
                continue;
            };
            if !entry.hidden || entry.home {
                continue;
            }
            let _ = handle.update(cx, |_, window, cx| {
                let visible = entry.hwnd.filter(|&h| ours(h)).map_or_else(
                    || window.is_visible(),
                    |h| unsafe { IsWindowVisible(h) }.as_bool(),
                );
                if entry.retire(enabled(cx), visible) {
                    window.remove_window();
                }
            });
        }
    });
}

fn expect_window(opts: &WindowOptions, reserved: bool) {
    if let Some(title) = opts.titlebar.as_ref().and_then(|bar| bar.title.as_ref()) {
        let bounds = match opts.window_bounds {
            Some(WindowBounds::Windowed(bounds)) => Some(bounds),
            _ => None,
        };
        EXPECTED.with_borrow_mut(|titles| {
            titles.insert(title.to_string(), InitialWindow {
                native_hidden: !opts.show,
                reserved,
                bounds,
            });
        });
    }
}

pub fn prepare_window(ctx: &SharedShellContext, opts: &mut WindowOptions) {
    if ctx.prewarming {
        opts.show = false;
        opts.focus = false;
    }
    // The clipboard drawer starts invisible until WS_EX_NOACTIVATE is set.
    // A real open is already in use even if its native ShowWindow is pending.
    expect_window(opts, !ctx.prewarming);
}

fn ours(hwnd: HWND) -> bool {
    let mut pid = 0;
    unsafe { GetWindowThreadProcessId(hwnd, Some(&mut pid)) };
    pid == std::process::id()
}

pub fn install_close_handler(window: &mut Window, cx: &mut App) {
    register_window(window, cx, false, false, None);
}

pub(crate) fn install_search_handler(window: &mut Window, cx: &mut App, scale: Option<f32>) {
    register_window(window, cx, false, true, scale);
}

pub fn install_home_handler(window: &mut Window, cx: &mut App) {
    register_window(window, cx, true, false, None);
}

fn register_window(window: &mut Window, cx: &mut App, home: bool, search: bool, target_scale: Option<f32>) {
    // GetWindowTextW can synchronously re-enter the window procedure. Release
    // the thread-local borrow first, and never bind an auxiliary to Home.
    let candidates = EXPECTED.with_borrow(|titles| {
        titles
            .keys()
            .filter(|title| (title.as_str() == crate::win32_host::MAIN_WINDOW_TITLE) == home)
            .cloned()
            .collect::<Vec<_>>()
    });
    let found = candidates.into_iter().find_map(|title| {
        let hwnd = own_window(&title)?;
        let initial = EXPECTED.with_borrow_mut(|titles| titles.remove(&title))?;
        Some((hwnd, initial))
    });
    if !cx.has_global::<Standby>() {
        return;
    }
    let initial_placement = found.map_or_else(|| !window.is_visible(), |(_, init)| init.native_hidden);
    let hidden = found.map_or(initial_placement, |(_, init)| init.standby_hidden());
    if !hidden { cx.global_mut::<Standby>().activity(); }
    let id = window.window_handle().window_id();
    cx.global_mut::<Standby>().windows.insert(
        id,
        Resident {
            return_to: None,
            hwnd: found.map(|(hwnd, _)| hwnd),
            home,
            hidden,
            initial_placement,
            visibility_gen: 0,
        },
    );
    if !home {
        crate::focus_dismiss::install_window_observer(window, cx);
    }
    if hidden && !home {
        queue_sweep(cx);
    }
    if hidden && enabled(cx) {
        schedule_trim(cx);
    }
    let Some((hwnd, InitialWindow { bounds, .. })) = found else {
        crate::trace("standby window lookup failed");
        return;
    };
    if initial_placement {
        // A hidden GPUI window is created at CW_USEDEFAULT. Size it before
        // first use, including the drawer which must never call activate().
        if let Some(bounds) = bounds {
            let scale = window.scale_factor();
            let device = move |p: Pixels| (f32::from(p) * scale).round() as i32;
            if search {
                // Use the scale from the same monitor selection as WindowOptions.
                let scale = target_scale.unwrap_or(scale);
                let device = |p: Pixels| (f32::from(p) * scale).round() as i32;
                let generation = cx.global::<Standby>().windows[&id].visibility_gen;
                let app = cx.to_async();
                // Preserve the original initial-placement guard at execution,
                // releasing the App borrow before any synchronous native resize.
                let current = Rc::new(move || app.update(|cx| {
                    cx.try_global::<Standby>().and_then(|s| s.windows.get(&id))
                        .is_some_and(|r| r.initial_placement && r.visibility_gen == generation)
                }));
                gpui_windows::search_turn::place_search(window, device(bounds.origin.x),
                    device(bounds.origin.y), scale, bounds.size, Some(current));
            } else {
                cx.spawn(async move |cx| {
                    let pending = cx.update(|cx| {
                        cx.global::<Standby>()
                            .windows
                            .get(&id)
                            .is_some_and(|r| r.initial_placement)
                    });
                    if pending && ours(hwnd) && !unsafe { IsWindowVisible(hwnd) }.as_bool() {
                        unsafe {
                            let _ = SetWindowPos(
                                hwnd,
                                None,
                                device(bounds.origin.x),
                                device(bounds.origin.y),
                                device(bounds.size.width),
                                device(bounds.size.height),
                                SWP_NOACTIVATE | SWP_NOZORDER,
                            );
                        }
                    }
                })
                .detach();
            }
        }
    }
    window.on_window_should_close(cx, |window, cx| !hide(window, cx));
}

fn hide(window: &Window, cx: &mut App) -> bool {
    if !enabled(cx) {
        return false;
    }
    let id = window.window_handle().window_id();
    let (hwnd, gen, return_to) = {
        let Some(entry) = cx.global_mut::<Standby>().windows.get_mut(&id) else {
            return false;
        };
        if entry.hidden {
            return true;
        }
        let Some(hwnd) = entry.hwnd.filter(|&h| ours(h)) else {
            return false;
        };
        entry.hidden = true;
        entry.visibility_gen = entry.visibility_gen.wrapping_add(1);
        if entry.home {
            crate::host_events::lifecycle("home-close-requested");
        }
        (hwnd, entry.visibility_gen, entry.return_to.take())
    };
    crate::focus_dismiss::on_window_hidden(id, cx);
    // WM_CLOSE is intercepted to keep auxiliary HWNDs resident. Hide the
    // native window before returning from that callback so a burst of queued
    // UI work cannot leave a dismissed surface visible or foregroundable.
    // The generation-checked task below still owns idle trimming and handles
    // settings changes that race this close.
    unsafe {
        use windows::Win32::UI::WindowsAndMessaging::{GetForegroundWindow, SetForegroundWindow};
        if GetForegroundWindow() == hwnd {
            if let Some((target, thread)) = return_to {
                if IsWindowVisible(target).as_bool() && GetWindowThreadProcessId(target, None) == thread {
                    let _ = SetForegroundWindow(target);
                }
            }
        }
        let _ = ShowWindow(hwnd, SW_HIDE);
    }
    cx.spawn(async move |cx| {
        let should_hide = cx.update(|cx| {
            if !cx
                .global::<Standby>()
                .windows
                .get(&id)
                .is_some_and(|r| r.hidden && r.visibility_gen == gen)
            {
                return false;
            }
            // A close queued under the previous policy must still close home
            // if the setting changed before the native hide ran.
            if !enabled(cx) {
                if let Some(handle) = cx.windows().into_iter().find(|h| h.window_id() == id) {
                    let _ = handle.update(cx, |_, window, _| window.remove_window());
                }
                return false;
            }
            true
        });
        if should_hide && ours(hwnd) {
            cx.update(|cx| {
                if let Some(handle) = cx.windows().into_iter().find(|h| h.window_id() == id) {
                    let _ = handle.update(cx, |root, _, cx| {
                        if let Ok(root) = root.downcast::<gpui_kit::base::Root>() {
                            if let Ok(shell) = root
                                .read(cx)
                                .view()
                                .clone()
                                .downcast::<crate::shell_view::CoopShellView>()
                            {
                                shell.update(cx, |this, _| {
                                    this.settle_animations();
                                });
                            }
                        }
                    });
                }
                schedule_trim(cx);
            });
        }
    })
    .detach();
    true
}

fn poll_trim_due(pool: &mut Standby) -> Option<std::time::Duration> {
    let due = pool.trim_due.filter(|_| {
        pool.enabled
            && !pool.windows.is_empty()
            && pool.windows.values().all(|r| r.hidden)
            && !pool
                .events
                .as_ref()
                .is_some_and(|events| events.request_pending())
    });
    if let Some(remaining) = due.and_then(|t| t.checked_duration_since(std::time::Instant::now())) {
        if !remaining.is_zero() {
            return Some(remaining);
        }
    }
    pool.trim_due = None;
    if due.is_some() {
        pool.trim();
    }
    None
}

fn schedule_trim(cx: &mut App) {
    let pool = cx.global_mut::<Standby>();
    if !pool.enabled || pool.windows.is_empty() || !pool.windows.values().all(|r| r.hidden) {
        return;
    }
    let delay = std::time::Duration::from_secs(60);
    pool.trim_due = Some(std::time::Instant::now() + delay);
    if pool.trim_timer.is_none() {
        pool.trim_timer = IdleTrimTimer::new();
    }
    let armed_signal = pool.trim_timer.as_ref().map(|timer| {
        let signal = timer.signal();
        let seen = signal.epoch();
        timer.arm(delay);
        (signal, seen)
    });
    if let Some((signal, mut seen)) = armed_signal {
        if std::mem::replace(&mut pool.trim_armed, true) {
            return;
        }
        cx.spawn(async move |cx| {
            loop {
                seen = signal.wait_after(seen).await;
                let keep = cx.update(|cx| {
                    if !cx.has_global::<Standby>() {
                        return false;
                    }
                    let pool = cx.global_mut::<Standby>();
                    if let Some(remaining) = poll_trim_due(pool) {
                        if let Some(timer) = &pool.trim_timer {
                            timer.arm(remaining);
                        }
                    }
                    true
                });
                if !keep {
                    break;
                }
            }
        })
        .detach();
        return;
    }
    if std::mem::replace(&mut pool.trim_armed, true) {
        return;
    }
    cx.spawn(async move |cx| {
        loop {
            let next = cx.update(|cx| {
                let pool = cx.global_mut::<Standby>();
                let wait = poll_trim_due(pool);
                if wait.is_none() {
                    pool.trim_armed = false;
                }
                wait
            });
            let Some(wait) = next else { break };
            cx.background_executor().timer(wait).await;
        }
    })
    .detach();
}

pub(crate) fn hide_immediate_hwnd(id: WindowId, cx: &mut App) -> Option<HWND> {
    if !enabled(cx) {
        return None;
    }
    let pool = cx.try_global::<Standby>()?;
    let entry = pool.windows.get(&id)?;
    if !entry.may_auto_dismiss() {
        return None;
    }
    let hwnd = entry.hwnd.filter(|&h| ours(h))?;
    if entry.hidden {
        return Some(hwnd);
    }
    let pool = cx.global_mut::<Standby>();
    if let Some(entry) = pool.windows.get_mut(&id) {
        entry.hidden = true;
        entry.visibility_gen = entry.visibility_gen.wrapping_add(1);
    }
    crate::focus_dismiss::on_window_hidden(id, cx);
    schedule_trim(cx);
    Some(hwnd)
}

pub(crate) fn native_hide(hwnds: &[HWND]) {
    for &hwnd in hwnds {
        if ours(hwnd) {
            unsafe {
                let _ = ShowWindow(hwnd, SW_HIDE);
            }
        }
    }
}

pub fn dismiss(window: &mut Window, cx: &mut App) {
    let id = window.window_handle().window_id();
    if cx.try_global::<Standby>()
        .and_then(|pool| pool.windows.get(&id))
        .is_some_and(|entry| !entry.may_auto_dismiss())
    {
        return;
    }
    if !hide(window, cx) {
        crate::focus_dismiss::on_window_hidden(id, cx);
        window.remove_window();
    }
}

pub fn reveal(window: &mut Window, cx: &mut App, activate: bool) {
    let id = window.window_handle().window_id();
    let mut restore_info: Option<(HWND, bool, bool, u64)> = None;
    if cx.has_global::<Standby>() {
        cx.global_mut::<Standby>().activity();
        if let Some(entry) = cx.global_mut::<Standby>().windows.get_mut(&id) {
            let was_hidden = entry.hidden;
            let was_initial = entry.initial_placement;
            entry.hidden = false;
            entry.initial_placement = false;
            entry.visibility_gen = entry.visibility_gen.wrapping_add(1);
            if let Some(hwnd) = entry.hwnd.filter(|&h| ours(h)) {
                restore_info = Some((hwnd, was_hidden, was_initial, entry.visibility_gen));
            }
        }
    }
    crate::focus_dismiss::on_window_revealed(
        id,
        restore_info.map(|(h, _, _, _)| h.0 as isize),
        cx,
    );
    window.refresh();
    // The drawer's open_clipboard applies WS_EX_NOACTIVATE before showing it.
    // Never race that task with a second native show.
    if activate {
        // After SW_HIDE GPUI's initial_placement is already consumed, so activate()
        // alone would leave the HWND hidden. Un-hide first in FIFO executor order.
        if let Some((hwnd, was_hidden, was_initial, gen)) = restore_info {
            cx.spawn(async move |cx| {
                let current = cx.update(|cx| {
                    cx.try_global::<Standby>()
                        .and_then(|s| s.windows.get(&id))
                        .is_some_and(|r| !r.hidden && r.visibility_gen == gen)
                });
                if current && ours(hwnd) {
                    let native_visible = unsafe { IsWindowVisible(hwnd) }.as_bool();
                    let iconic = unsafe { IsIconic(hwnd) }.as_bool();
                    if crate::focus_dismiss::needs_native_show_on_reveal(
                        true,
                        was_hidden,
                        was_initial,
                        native_visible,
                        iconic,
                    ) {
                        unsafe {
                            let _ = ShowWindow(hwnd, SW_SHOW);
                        }
                    }
                }
            })
            .detach();
        }
        // GPUI consumes the hidden placement once and restores minimized windows.
        window.activate_window();
    }
}

// Show a hidden standby window non-activating first so WM_SHOWWINDOW's queued
// resize + first draw runs ahead of foreground activation in FIFO executor order.
pub fn reveal_after_frame(window: &mut Window, cx: &mut App) {
    use windows::Win32::UI::Input::KeyboardAndMouse::{GetFocus, SetFocus};
    use windows::Win32::UI::WindowsAndMessaging::{GetForegroundWindow, SetForegroundWindow};
    let id = window.window_handle().window_id();
    let Some(hwnd) = hwnd_of(id, cx).filter(|&h| ours(h)) else {
        return reveal(window, cx, true);
    };
    if unsafe { IsWindowVisible(hwnd) }.as_bool() {
        return reveal(window, cx, true);
    }
    reveal(window, cx, false);
    let Some(generation) = cx
        .try_global::<Standby>()
        .and_then(|s| s.windows.get(&id))
        .map(|r| r.visibility_gen)
    else {
        return;
    };
    unsafe {
        let _ = ShowWindow(hwnd, WARM_SEARCH_SHOW);
    }
    cx.spawn(async move |cx| {
        for attempt in [SearchFocusAttempt::Initial, SearchFocusAttempt::Prompt] {
            if attempt == SearchFocusAttempt::Prompt {
                yield_focus_runnable().await;
            }
            let current = cx.update(|cx| {
                cx.try_global::<Standby>()
                    .and_then(|s| s.windows.get(&id))
                    .is_some_and(|r| !r.hidden && r.hwnd == Some(hwnd) && r.visibility_gen == generation)
            });
            if !current || !ours(hwnd) {
                return;
            }
            unsafe {
                if !IsWindowVisible(hwnd).as_bool() {
                    let _ = ShowWindow(hwnd, SW_SHOW);
                }
                if GetForegroundWindow() != hwnd {
                    let _ = SetForegroundWindow(hwnd);
                }
                if GetForegroundWindow() == hwnd {
                    if GetFocus() != hwnd {
                        let _ = SetFocus(hwnd);
                    }
                    return;
                }
            }
        }
    })
    .detach();
}

// The warm search's native show command is separate from its explicit
// foreground/focus request.
const WARM_SEARCH_SHOW: windows::Win32::UI::WindowsAndMessaging::SHOW_WINDOW_CMD =
    windows::Win32::UI::WindowsAndMessaging::SW_SHOWNA;

#[test]
fn warm_search_show_does_not_implicitly_activate() {
    assert_eq!(WARM_SEARCH_SHOW, windows::Win32::UI::WindowsAndMessaging::SW_SHOWNA);
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum SearchFocusAttempt {
    Initial,
    Prompt,
    Backoff(u64),
}

const SEARCH_FOCUS_ATTEMPTS: [SearchFocusAttempt; 4] = [
    SearchFocusAttempt::Initial,
    SearchFocusAttempt::Prompt,
    SearchFocusAttempt::Backoff(16),
    SearchFocusAttempt::Backoff(32),
];

impl SearchFocusAttempt {
    // Only for the existing diagnostic format: MAX denotes a runnable yield,
    // not a timer duration. Keeping it distinct also prevents a second TSF probe.
    fn diagnostic_retry_ms(self) -> u64 {
        match self {
            Self::Initial => 0,
            Self::Prompt => u64::MAX,
            Self::Backoff(ms) => ms,
        }
    }
}

// Reschedule the current foreground task once. This unwinds its current
// poll but does not promise a separate Win32 GetMessage turn.
async fn yield_focus_runnable() {
    let mut yielded = false;
    std::future::poll_fn(move |cx| {
        if std::mem::replace(&mut yielded, true) {
            Poll::Ready(())
        } else {
            cx.waker().wake_by_ref();
            Poll::Pending
        }
    }).await;
}

#[test]
fn warm_search_retry_plan_has_one_prompt_and_preserves_fallbacks() {
    use SearchFocusAttempt::*;
    assert_eq!(SEARCH_FOCUS_ATTEMPTS, [Initial, Prompt, Backoff(16), Backoff(32)]);
    assert_eq!(SEARCH_FOCUS_ATTEMPTS.map(SearchFocusAttempt::diagnostic_retry_ms),
               [0, u64::MAX, 16, 32]);
}

#[test]
fn prompt_focus_retry_reschedules_exactly_once() {
    use std::future::Future;
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::task::{Context, Wake};
    struct CountWake(AtomicUsize);
    impl Wake for CountWake {
        fn wake(self: Arc<Self>) { self.wake_by_ref(); }
        fn wake_by_ref(self: &Arc<Self>) { self.0.fetch_add(1, Ordering::Relaxed); }
    }
    let count = Arc::new(CountWake(AtomicUsize::new(0)));
    let waker = Waker::from(Arc::clone(&count));
    let mut cx = Context::from_waker(&waker);
    let mut future = std::pin::pin!(yield_focus_runnable());
    assert!(future.as_mut().poll(&mut cx).is_pending());
    assert_eq!(count.0.load(Ordering::Relaxed), 1);
    assert!(future.as_mut().poll(&mut cx).is_ready());
    assert_eq!(count.0.load(Ordering::Relaxed), 1);
}

// The Windows backend synthesizes Alt during activate_window(), which can
// invalidate the host's foreground grant. A prewarmed search HWND already
// has its bounds. Show and focus it without dispatching another input event.
pub(crate) fn reveal_search(window: &mut Window, cx: &mut App) {
    use crate::host_events::measure_focus;
    use gpui_windows::focus_trace::{self, Api};
    use windows::Win32::UI::Input::KeyboardAndMouse::{GetFocus, SetFocus};
    use windows::Win32::UI::WindowsAndMessaging::{GetForegroundWindow, SetForegroundWindow};
    let id = window.window_handle().window_id();
    let previous = unsafe { GetForegroundWindow() };
    let Some(hwnd) = hwnd_of(id, cx) else {
        crate::host_events::lifecycle("search-fallback-no-hwnd");
        return reveal(window, cx, true);
    };
    if previous != hwnd && !previous.0.is_null() {
        let thread = unsafe { GetWindowThreadProcessId(previous, None) };
        if let Some(entry) = cx.global_mut::<Standby>().windows.get_mut(&id) {
            entry.return_to = (thread != 0).then_some((previous, thread));
        }
    }
    reveal(window, cx, false);
    let generation = cx.global::<Standby>().windows[&id].visibility_gen;
    cx.spawn(async move |cx| {
        crate::host_events::lifecycle("search-focus-task-enter");
        // The hook posts on Space-down. The previous foreground can still
        // be handling Alt-up when the warm window receives the show request.
        // A normal first SetForegroundWindow can return false while the native
        // foreground handoff completes. Give it one prompt asynchronous retry
        // before the original timer fallbacks, whose resolution is variable.
        for attempt in SEARCH_FOCUS_ATTEMPTS {
            match attempt {
                SearchFocusAttempt::Initial => (),
                SearchFocusAttempt::Prompt => {
                    yield_focus_runnable().await;
                    crate::host_events::lifecycle("search-focus-prompt-runnable");
                }
                SearchFocusAttempt::Backoff(ms) => {
                    cx.background_executor().timer(std::time::Duration::from_millis(ms)).await;
                }
            }
            let delay = attempt.diagnostic_retry_ms();
            let current = measure_focus("focus-current-generation", delay, || cx.update(|cx| {
                cx.try_global::<Standby>().and_then(|s| s.windows.get(&id)).is_some_and(|r| {
                    !r.hidden && r.hwnd == Some(hwnd) && r.visibility_gen == generation
                })
            }), |value| *value);
            if !current {
                crate::host_events::lifecycle("search-focus-stale-generation");
                return;
            }
            if !measure_focus("focus-own-window", delay, || ours(hwnd), |value| *value) {
                crate::host_events::lifecycle("search-focus-not-ours");
                return;
            }
            unsafe {
                let fg = measure_focus("focus-owner-check", delay, || GetForegroundWindow(),
                    |value| *value == previous || *value == hwnd || value.0.is_null());
                if fg != previous && fg != hwnd && !fg.0.is_null() {
                    crate::host_events::lifecycle("search-focus-foreground-replaced");
                    return;
                }
                let key = hwnd.0 as usize;
                let _activation = focus_trace::attempt(key, delay);
                // Test-only scoped TSF diagnostic; never overrides the original focus.
                #[cfg(target_arch = "x86_64")]
                let _tsf_probe = focus_trace::private_tsf_probe(key, delay);
                if !measure_focus("focus-visible-check", delay, || IsWindowVisible(hwnd).as_bool(),
                    |value| *value) {
                    if attempt != SearchFocusAttempt::Initial {
                        crate::host_events::lifecycle("search-focus-still-hidden");
                        return;
                    }
                    let _ = measure_focus("focus-show-window", delay, || {
                        focus_trace::call(key, Api::Show, || ShowWindow(hwnd, WARM_SEARCH_SHOW), |v| v.as_bool())
                    },
                        |value| value.as_bool());
                }
                if measure_focus("focus-before-foreground-check", delay, || GetForegroundWindow(),
                    |value| *value == hwnd) != hwnd
                    && !measure_focus("focus-set-foreground-window", delay,
                        || focus_trace::call(key, Api::Foreground, || SetForegroundWindow(hwnd).as_bool(), |v| *v),
                        |value| *value) {
                    crate::host_events::lifecycle("search-foreground-denied");
                }
                if measure_focus("focus-after-foreground-check", delay, || GetForegroundWindow(),
                    |value| *value == hwnd) == hwnd {
                    if measure_focus("focus-before-keyboard-check", delay, || GetFocus(),
                        |value| *value == hwnd) != hwnd {
                        let _ = measure_focus("focus-set-focus", delay, || {
                            focus_trace::call(key, Api::Keyboard, || SetFocus(hwnd), |v| v.is_ok())
                        }, |value| value.is_ok());
                    }
                    if measure_focus("focus-after-keyboard-check", delay, || GetFocus(),
                        |value| *value == hwnd) == hwnd {
                        crate::host_events::lifecycle("search-focused");
                        return;
                    }
                }
            }
        }
        crate::host_events::lifecycle("search-focus-denied");
    }).detach();
}

#[test]
fn cold_drawer_is_not_an_idle_window_while_waiting_for_native_show() {
    let cold = InitialWindow { native_hidden: true, reserved: true, bounds: None };
    assert!(!cold.standby_hidden());
    assert!(InitialWindow { reserved: false, ..cold }.standby_hidden());
}

#[test]
fn only_retire_hidden_auxiliaries_while_still_cold() {
    let mut entry = Resident {
        return_to: None,
        hwnd: None,
        home: false,
        hidden: true,
        initial_placement: true,
        visibility_gen: 0,
    };
    assert!(entry.retire(false, false));
    assert!(entry.may_auto_dismiss());
    assert!(!entry.retire(false, true));
    assert!(!entry.retire(true, false));
    entry.home = true;
    assert!(!entry.retire(false, false));
    assert!(!entry.may_auto_dismiss());
    entry.home = false;
    entry.hidden = false;
    assert!(!entry.retire(false, false)); // reveal queued, native HWND still hidden
}

#[test]
fn warm_targets_exclude_requested_surface_and_user_files() {
    assert_eq!(
        warm_targets(None).collect::<Vec<_>>(),
        [Surface::OmniSearch, Surface::ClipboardDrawer, Surface::Ocr]
    );
    assert_eq!(
        warm_targets(Some(Surface::ClipboardDrawer)).collect::<Vec<_>>(),
        [Surface::OmniSearch, Surface::Ocr]
    );
}

#[test]
fn reclaim_process_heaps_succeeds() {
    let transient = vec![0xA5u8; 512 * 1024];
    assert_eq!(transient[transient.len() - 1], 0xA5u8);
    drop(transient);
    assert!(reclaim_process_heaps());
}

#[test]
fn poll_trim_due_disarms_when_disabled_or_visible() {
    let mut pool = Standby {
        hosted: true,
        enabled: false,
        trim_due: Some(std::time::Instant::now() + std::time::Duration::from_secs(5)),
        ..Default::default()
    };
    let hidden_entry = Resident {
        return_to: None,
        hwnd: None,
        home: true,
        hidden: true,
        initial_placement: false,
        visibility_gen: 0,
    };
    pool.windows.insert(WindowId::from(1u64), hidden_entry);
    assert!(poll_trim_due(&mut pool).is_none());
    assert!(pool.trim_due.is_none());

    pool.enabled = true;
    pool.trim_due = Some(std::time::Instant::now() + std::time::Duration::from_secs(5));
    assert!(poll_trim_due(&mut pool).is_some());

    pool.windows.insert(WindowId::from(2u64), Resident { hidden: false, ..hidden_entry });
    assert!(poll_trim_due(&mut pool).is_none());
    assert!(pool.trim_due.is_none());
}
