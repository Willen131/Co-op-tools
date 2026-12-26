// Purpose: Event-driven Win32 outside-click (WH_MOUSE_LL) and foreground watcher for WS_EX_NOACTIVATE.
// Entry: NoActivateWatcher, WatchEvent, live_foreground_hwnd, window_rect, root_hwnd_at_point.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/focus_dismiss_win32.rs.
// Ownership: One blocking message loop per bridge. Hooks exist only while requested.
// Thread: Blocking Win32 message loop off UI thread; wakes GPUI async task via Waker (zero polling).
// Failure: Hook install failure degrades safely without panicking or spinning.

use std::collections::VecDeque;
use std::sync::{Arc, Mutex, OnceLock};
use std::task::{Poll, Waker};

use super::{PointI32, RectI32};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WatchEvent {
    MouseDown(PointI32),
    Foreground(isize),
}

#[derive(Default)]
struct WatchQueueInner {
    events: VecDeque<WatchEvent>,
    waker: Option<Waker>,
}

#[derive(Clone, Default)]
pub struct WatchQueue(Arc<Mutex<WatchQueueInner>>);

impl WatchQueue {
    pub fn push(&self, ev: WatchEvent) {
        let mut inner = self.0.lock().unwrap();
        if inner.events.len() >= 16 {
            inner.events.pop_front();
        }
        inner.events.push_back(ev);
        let waker = inner.waker.take();
        drop(inner);
        if let Some(waker) = waker {
            waker.wake();
        }
    }

    pub fn clear(&self) {
        self.0.lock().unwrap().events.clear();
    }

    pub async fn next(&self) -> WatchEvent {
        std::future::poll_fn(|cx| {
            let mut inner = self.0.lock().unwrap();
            if let Some(ev) = inner.events.pop_front() {
                return Poll::Ready(ev);
            }
            inner.waker = Some(cx.waker().clone());
            Poll::Pending
        })
        .await
    }
}

#[cfg(windows)]
mod win_hooks {
    use super::*;
    use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
    use windows::Win32::Foundation::{HWND, LPARAM, LRESULT, POINT, RECT, WPARAM};
    use windows::Win32::System::Threading::GetCurrentThreadId;
    use windows::Win32::UI::WindowsAndMessaging::{
        CallNextHookEx, GetAncestor, GetForegroundWindow, GetMessageW, GetWindowRect, IsWindow,
        PeekMessageW, PostThreadMessageW, SetWindowsHookExW, UnhookWindowsHookEx, WindowFromPoint,
        GA_ROOT, MSG, MSLLHOOKSTRUCT, PM_NOREMOVE, WH_MOUSE_LL, WM_LBUTTONDOWN, WM_MBUTTONDOWN,
        WM_NCLBUTTONDOWN, WM_NCRBUTTONDOWN, WM_QUIT, WM_RBUTTONDOWN, WM_XBUTTONDOWN,
    };

    const EVENT_SYSTEM_FOREGROUND: u32 = 0x0003;
    const WINEVENT_OUTOFCONTEXT: u32 = 0x0000;

    type WinEventProc = unsafe extern "system" fn(
        *mut core::ffi::c_void,
        u32,
        HWND,
        i32,
        i32,
        u32,
        u32,
    );

    #[link(name = "user32")]
    extern "system" {
        fn SetWinEventHook(
            event_min: u32,
            event_max: u32,
            hmod_win_event_proc: *mut core::ffi::c_void,
            pfn_win_event_proc: Option<WinEventProc>,
            id_process: u32,
            id_thread: u32,
            dw_flags: u32,
        ) -> *mut core::ffi::c_void;
        fn UnhookWinEvent(h_win_event_hook: *mut core::ffi::c_void) -> i32;
    }

    static ACTIVE_QUEUE: OnceLock<Mutex<Option<WatchQueue>>> = OnceLock::new();

    fn active_queue() -> &'static Mutex<Option<WatchQueue>> {
        ACTIVE_QUEUE.get_or_init(|| Mutex::new(None))
    }

    unsafe extern "system" fn mouse_ll_proc(code: i32, wparam: WPARAM, lparam: LPARAM) -> LRESULT {
        if code >= 0 {
            let msg = wparam.0 as u32;
            if matches!(
                msg,
                WM_LBUTTONDOWN
                    | WM_RBUTTONDOWN
                    | WM_MBUTTONDOWN
                    | WM_XBUTTONDOWN
                    | WM_NCLBUTTONDOWN
                    | WM_NCRBUTTONDOWN
            ) && lparam.0 != 0
            {
                let pt = (*(lparam.0 as *const MSLLHOOKSTRUCT)).pt;
                if let Ok(slot) = active_queue().try_lock() {
                    if let Some(q) = slot.as_ref() {
                        q.push(WatchEvent::MouseDown(PointI32 { x: pt.x, y: pt.y }));
                    }
                }
            }
        }
        CallNextHookEx(None, code, wparam, lparam)
    }

    unsafe extern "system" fn fg_event_proc(
        _hook: *mut core::ffi::c_void,
        event: u32,
        hwnd: HWND,
        _id_object: i32,
        _id_child: i32,
        _id_thread: u32,
        _time: u32,
    ) {
        if event == EVENT_SYSTEM_FOREGROUND && !hwnd.0.is_null() {
            if let Ok(slot) = active_queue().try_lock() {
                if let Some(q) = slot.as_ref() {
                    q.push(WatchEvent::Foreground(hwnd.0 as isize));
                }
            }
        }
    }

    const SYNC_HOOKS: u32 = 0x8001;

    #[derive(Default)]
    struct Control {
        thread_id: AtomicU32,
        enabled: AtomicBool,
        quit: AtomicBool,
        #[cfg(test)]
        installed: AtomicBool,
    }

    pub struct NoActivateWatcher(Arc<Control>);

    fn prepare_message_loop(msg: &mut MSG) -> u32 {
        unsafe {
            // Create the queue before stop() can see the ID and post WM_QUIT.
            let _ = PeekMessageW(msg, HWND::default(), 0, 0, PM_NOREMOVE);
            GetCurrentThreadId()
        }
    }

    #[test]
    fn watcher_accepts_quit_before_hook_installation() {
        let (ready, tid) = std::sync::mpsc::channel();
        let (posted, wait) = std::sync::mpsc::channel();
        let worker = std::thread::spawn(move || {
            let mut msg = MSG::default();
            ready.send(prepare_message_loop(&mut msg)).unwrap();
            wait.recv().unwrap();
        });
        let tid = tid.recv().unwrap();
        let result = unsafe { PostThreadMessageW(tid, WM_QUIT, WPARAM(0), LPARAM(0)) };
        posted.send(()).unwrap();
        worker.join().unwrap();
        result.expect("watcher thread must accept WM_QUIT as soon as it publishes its ID");
    }

    impl NoActivateWatcher {
        pub fn new() -> Option<Self> {
            let control = Arc::new(Control::default());
            let worker = control.clone();
            std::thread::Builder::new()
                .name("noactivate-dismiss-watch".into())
                .spawn(move || unsafe {
                    let mut msg = MSG::default();
                    let tid = prepare_message_loop(&mut msg);
                    worker.thread_id.store(tid, Ordering::SeqCst);
                    let mut hooks = None;
                    loop {
                        let quit = worker.quit.load(Ordering::SeqCst);
                        if !quit && worker.enabled.load(Ordering::SeqCst) {
                            hooks.get_or_insert_with(|| {
                                let mouse = SetWindowsHookExW(WH_MOUSE_LL, Some(mouse_ll_proc), None, 0).ok();
                                let fg = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                                    core::ptr::null_mut(), Some(fg_event_proc), 0, 0, WINEVENT_OUTOFCONTEXT);
                                (mouse, fg)
                            });
                        } else if let Some((mouse, fg)) = hooks.take() {
                            if let Some(h) = mouse { let _ = UnhookWindowsHookEx(h); }
                            if !fg.is_null() { let _ = UnhookWinEvent(fg); }
                        }
                        #[cfg(test)]
                        worker.installed.store(hooks.is_some_and(|(mouse, fg)| mouse.is_some() && !fg.is_null()), Ordering::SeqCst);
                        if quit { break; }
                        if GetMessageW(&mut msg, HWND::default(), 0, 0).0 <= 0 {
                            worker.quit.store(true, Ordering::SeqCst);
                        }
                    }
                    worker.thread_id.store(0, Ordering::SeqCst);
                }).ok()?;
            Some(Self(control))
        }

        pub fn set_queue(&self, queue: Option<WatchQueue>) {
            let enabled = queue.is_some();
            *active_queue().lock().unwrap() = queue;
            if self.0.enabled.swap(enabled, Ordering::SeqCst) == enabled { return; }
            // Before the queue is ready, the first loop iteration observes the request.
            let tid = self.0.thread_id.load(Ordering::SeqCst);
            if tid != 0 {
                unsafe { let _ = PostThreadMessageW(tid, SYNC_HOOKS, WPARAM(0), LPARAM(0)); }
            }
        }
    }

    impl Drop for NoActivateWatcher {
        fn drop(&mut self) {
            self.set_queue(None);
            self.0.quit.store(true, Ordering::SeqCst);
            let tid = self.0.thread_id.load(Ordering::SeqCst);
            if tid != 0 {
                unsafe { let _ = PostThreadMessageW(tid, WM_QUIT, WPARAM(0), LPARAM(0)); }
            }
        }
    }

    #[test]
    fn watcher_reuses_worker_and_removes_hooks_on_hide() {
        let watcher = NoActivateWatcher::new().unwrap();
        let state = watcher.0.clone();
        let wait = |condition: &dyn Fn() -> bool| {
            let start = std::time::Instant::now();
            while !condition() {
                assert!(start.elapsed() < std::time::Duration::from_secs(2));
                std::thread::sleep(std::time::Duration::from_millis(1));
            }
        };
        wait(&|| state.thread_id.load(Ordering::SeqCst) != 0);
        let tid = state.thread_id.load(Ordering::SeqCst);
        for _ in 0..3 {
            watcher.set_queue(Some(WatchQueue::default()));
            wait(&|| state.installed.load(Ordering::SeqCst));
            watcher.set_queue(None);
            wait(&|| !state.installed.load(Ordering::SeqCst));
            assert_eq!(state.thread_id.load(Ordering::SeqCst), tid);
        }
        drop(watcher);
        wait(&|| state.thread_id.load(Ordering::SeqCst) == 0);
    }

    pub fn live_foreground_hwnd() -> Option<isize> {
        let hwnd = unsafe { GetForegroundWindow() };
        (!hwnd.0.is_null()).then_some(hwnd.0 as isize)
    }

    pub fn window_rect(hwnd_raw: isize) -> Option<RectI32> {
        let hwnd = HWND(hwnd_raw as *mut core::ffi::c_void);
        if hwnd.0.is_null() || !unsafe { IsWindow(hwnd).as_bool() } {
            return None;
        }
        let mut rect = RECT::default();
        unsafe { GetWindowRect(hwnd, &mut rect) }.ok()?;
        Some(RectI32 {
            left: rect.left,
            top: rect.top,
            right: rect.right,
            bottom: rect.bottom,
        })
    }

    pub fn root_hwnd_at_point(pt: PointI32) -> Option<isize> {
        let h = unsafe { WindowFromPoint(POINT { x: pt.x, y: pt.y }) };
        if h.0.is_null() {
            return None;
        }
        let root = unsafe { GetAncestor(h, GA_ROOT) };
        let chosen = if root.0.is_null() { h } else { root };
        (!chosen.0.is_null()).then_some(chosen.0 as isize)
    }
}

#[cfg(windows)]
pub use win_hooks::{live_foreground_hwnd, root_hwnd_at_point, window_rect, NoActivateWatcher};

#[cfg(not(windows))]
pub struct NoActivateWatcher;

#[cfg(not(windows))]
impl NoActivateWatcher {
    pub fn new() -> Option<Self> { None }
    pub fn set_queue(&self, _queue: Option<WatchQueue>) {}
}

#[cfg(not(windows))]
pub fn live_foreground_hwnd() -> Option<isize> { None }

#[cfg(not(windows))]
pub fn window_rect(_hwnd: isize) -> Option<RectI32> { None }

#[cfg(not(windows))]
pub fn root_hwnd_at_point(_pt: PointI32) -> Option<isize> { None }
