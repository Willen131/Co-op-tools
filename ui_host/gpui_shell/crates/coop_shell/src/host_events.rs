// Purpose: Receive validated host events independently of the kernel worker.
// Entry: Events::start, Events::next.
// Scope: Local Events.v1 client and parent lifetime.
// Ownership: Process-lifetime workers, bounded view FIFO, terminal quit.
// Thread: Blocking reads and waits off UI, GPUI task woken on delivery.
// Failure: Reconnect with backoff, never retain a partial line across connections.

use std::io::{self, BufRead, BufReader, Read};
use std::sync::{Arc, Mutex};
use std::task::{Poll, Waker};
use std::thread;
use std::time::Duration;
use windows::Win32::Foundation::{CloseHandle, WAIT_OBJECT_0, WAIT_TIMEOUT};
use windows::Win32::System::Threading::{
    OpenProcess, WaitForSingleObject, INFINITE, PROCESS_SYNCHRONIZE,
};

// Opt-in portable diagnostics. Keep normal exit evidence separate from panic
// logs, which the stability runner counts as failures. No event payloads.
static LIFECYCLE_LOG: std::sync::OnceLock<std::path::PathBuf> = std::sync::OnceLock::new();

pub fn enable_lifecycle_trace(dir: &std::path::Path) {
    let path = dir.join(format!("gpui-lifecycle-{}.log", std::process::id()));
    let _ = LIFECYCLE_LOG.set(path);
}

pub fn lifecycle(event: &'static str) {
    if let Some(path) = LIFECYCLE_LOG.get() {
        lifecycle_line(path, format_args!("{event}"));
    }
}

fn lifecycle_line(path: &std::path::Path, fields: std::fmt::Arguments<'_>) {
    use std::io::Write;
    use std::time::{SystemTime, UNIX_EPOCH};
    if let Ok(mut log) = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(path)
    {
        let ms = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_millis();
        let _ = writeln!(log, "{ms} {fields}");
    }
}

// Preserve the native call result even on denial. Only an explicitly opted-in
// portable lifecycle trace takes a clock or writes a record; no I/O is inside
// the timed interval. The caller supplies a static label and a boolean that
// cannot encode HWND/PID, user input, title or application payload.
pub(crate) fn measure_focus<T>(
    event: &'static str,
    retry_ms: u64,
    call: impl FnOnce() -> T,
    status: impl FnOnce(&T) -> bool,
) -> T {
    let Some(path) = LIFECYCLE_LOG.get() else {
        return call();
    };
    let begin = std::time::Instant::now();
    let value = call();
    let elapsed_us = begin.elapsed().as_micros();
    let result = u8::from(status(&value));
    // For ShowWindow/SetFocus the reported boolean is their return indicator
    // (previous visibility/non-null prior focus), not verified activation.
    lifecycle_line(path, format_args!("{event} retry_ms={retry_ms} elapsed_us={elapsed_us} status={result}"));
    value
}

#[test]
fn disabled_focus_timing_preserves_the_call_and_result() {
    assert!(LIFECYCLE_LOG.get().is_none());
    let mut count = 0;
    let result = measure_focus("test-focus", 16, || { count += 1; 42 }, |_| {
        panic!("status must not be evaluated without a diagnostic trace")
    });
    assert_eq!((count, result), (1, 42));
}

#[derive(Debug, PartialEq, Eq)]
pub enum Event {
    Show(String),
    Ocr(std::path::PathBuf),
    QuickLook(std::path::PathBuf),
    Translation(String),
    Hotkeys {
        live: Option<String>,
        conflict: bool,
    },
    Trim,
    Quit,
}

// Enable thread-level EcoQoS only on background helper threads so foreground reveal stays snappy.
pub(crate) fn enable_current_thread_ecoqos() {
    use std::ffi::c_void;
    use std::sync::OnceLock;

    #[repr(C)]
    struct ThreadPowerThrottlingState {
        version: u32,
        control_mask: u32,
        state_mask: u32,
    }
    type SetThreadInformationFn =
        unsafe extern "system" fn(*mut c_void, i32, *mut c_void, u32) -> i32;

    #[link(name = "kernel32")]
    extern "system" {
        fn GetCurrentThread() -> *mut c_void;
        fn GetModuleHandleW(module_name: *const u16) -> *mut c_void;
        fn GetProcAddress(module: *mut c_void, proc_name: *const u8) -> *mut c_void;
    }

    static SET_THREAD_INFO: OnceLock<Option<SetThreadInformationFn>> = OnceLock::new();
    let Some(set_info) = *SET_THREAD_INFO.get_or_init(|| unsafe {
        let k32: [u16; 13] = [
            b'k' as u16, b'e' as u16, b'r' as u16, b'n' as u16, b'e' as u16, b'l' as u16,
            b'3' as u16, b'2' as u16, b'.' as u16, b'd' as u16, b'l' as u16, b'l' as u16, 0,
        ];
        let module = GetModuleHandleW(k32.as_ptr());
        if module.is_null() {
            return None;
        }
        let proc = GetProcAddress(module, b"SetThreadInformation\0".as_ptr());
        if proc.is_null() {
            None
        } else {
            Some(std::mem::transmute::<*mut c_void, SetThreadInformationFn>(proc))
        }
    }) else {
        return;
    };
    const THREAD_POWER_THROTTLING_CLASS: i32 = 3;
    const THREAD_POWER_THROTTLING_CURRENT_VERSION: u32 = 1;
    const THREAD_POWER_THROTTLING_EXECUTION_SPEED: u32 = 1;
    let mut state = ThreadPowerThrottlingState {
        version: THREAD_POWER_THROTTLING_CURRENT_VERSION,
        control_mask: THREAD_POWER_THROTTLING_EXECUTION_SPEED,
        state_mask: THREAD_POWER_THROTTLING_EXECUTION_SPEED,
    };
    unsafe {
        let _ = set_info(
            GetCurrentThread(),
            THREAD_POWER_THROTTLING_CLASS,
            &mut state as *mut ThreadPowerThrottlingState as *mut c_void,
            std::mem::size_of::<ThreadPowerThrottlingState>() as u32,
        );
    }
}

// Toggle process-level EcoQoS only while all warm standby windows are hidden and trimmed.
pub(crate) fn set_process_standby_ecoqos(enable: bool) -> bool {
    use std::ffi::c_void;
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::OnceLock;

    #[repr(C)]
    struct ProcessPowerThrottlingState {
        version: u32,
        control_mask: u32,
        state_mask: u32,
    }
    type SetProcessInformationFn =
        unsafe extern "system" fn(*mut c_void, i32, *mut c_void, u32) -> i32;

    #[link(name = "kernel32")]
    extern "system" {
        fn GetCurrentProcess() -> *mut c_void;
        fn GetModuleHandleW(module_name: *const u16) -> *mut c_void;
        fn GetProcAddress(module: *mut c_void, proc_name: *const u8) -> *mut c_void;
    }

    static ACTIVE: AtomicBool = AtomicBool::new(false);
    if !enable && !ACTIVE.load(Ordering::Acquire) {
        return true;
    }
    static LOCK: Mutex<()> = Mutex::new(());
    let _guard = LOCK.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    if ACTIVE.load(Ordering::Acquire) == enable {
        return true;
    }
    static SET_PROCESS_INFO: OnceLock<Option<SetProcessInformationFn>> = OnceLock::new();
    let Some(set_info) = *SET_PROCESS_INFO.get_or_init(|| unsafe {
        let k32: [u16; 13] = [
            b'k' as u16, b'e' as u16, b'r' as u16, b'n' as u16, b'e' as u16, b'l' as u16,
            b'3' as u16, b'2' as u16, b'.' as u16, b'd' as u16, b'l' as u16, b'l' as u16, 0,
        ];
        let module = GetModuleHandleW(k32.as_ptr());
        if module.is_null() {
            return None;
        }
        let proc = GetProcAddress(module, b"SetProcessInformation\0".as_ptr());
        if proc.is_null() {
            None
        } else {
            Some(std::mem::transmute::<*mut c_void, SetProcessInformationFn>(proc))
        }
    }) else {
        return false;
    };
    const PROCESS_POWER_THROTTLING_CLASS: i32 = 4;
    const CURRENT_VERSION: u32 = 1;
    const EXECUTION_SPEED: u32 = 0x1;
    const IGNORE_TIMER_RESOLUTION: u32 = 0x4;
    let apply = |control_mask: u32, state_mask: u32| -> bool {
        let mut state = ProcessPowerThrottlingState {
            version: CURRENT_VERSION,
            control_mask,
            state_mask,
        };
        unsafe {
            set_info(
                GetCurrentProcess(),
                PROCESS_POWER_THROTTLING_CLASS,
                &mut state as *mut ProcessPowerThrottlingState as *mut c_void,
                std::mem::size_of::<ProcessPowerThrottlingState>() as u32,
            ) != 0
        }
    };
    let ok = if enable {
        apply(EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION, EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION)
            || apply(EXECUTION_SPEED, EXECUTION_SPEED)
    } else {
        apply(0, 0)
    };
    if ok {
        ACTIVE.store(enable, Ordering::Release);
    } else if !enable {
        ACTIVE.store(false, Ordering::Release);
    }
    ok
}

#[derive(Default)]
struct Pending {
    events: std::collections::VecDeque<Event>,
    quitting: bool,
    hotkeys: Option<Event>,
    trim: bool,
    trimmed_hidden: bool,
    waker: Option<Waker>,
}
#[derive(Clone, Default)]
pub struct Events(Arc<Mutex<Pending>>, Arc<std::sync::Condvar>);

impl Events {
    pub fn start(pid: u32, path: String) -> io::Result<Self> {
        // Keep the original process object open, including between pipe sessions.
        let parent =
            unsafe { OpenProcess(PROCESS_SYNCHRONIZE, false, pid) }.map_err(io::Error::other)?;
        if unsafe { WaitForSingleObject(parent, 0) } != WAIT_TIMEOUT {
            unsafe {
                let _ = CloseHandle(parent);
            }
            return Err(io::Error::other("host already exited"));
        }
        let parent = Arc::new(unsafe {
            use std::os::windows::io::{FromRawHandle, OwnedHandle};
            OwnedHandle::from_raw_handle(parent.0)
        });
        let events = Self::default();
        let watcher = events.clone();
        let watcher_parent = Arc::clone(&parent);
        thread::Builder::new()
            .name("host-lifetime".into())
            .spawn(move || {
                use std::os::windows::io::AsRawHandle;
                enable_current_thread_ecoqos();
                let status = unsafe {
                    WaitForSingleObject(
                        windows::Win32::Foundation::HANDLE(watcher_parent.as_raw_handle()),
                        INFINITE,
                    )
                };
                if status != WAIT_OBJECT_0 {
                    lifecycle("host-wait-failed");
                    return;
                }
                lifecycle("host-exited");
                watcher.push(Event::Quit);
                // Also cover a hung GPU initialization or dispatcher, without touching other processes.
                thread::sleep(Duration::from_secs(2));
                std::process::exit(0);
            })?;
        let reader = events.clone();
        let reader_parent = Arc::clone(&parent);
        thread::Builder::new()
            .name("host-events".into())
            .spawn(move || {
                use std::os::windows::io::AsRawHandle;
                enable_current_thread_ecoqos();
                let mut delay: u32 = 50;
                loop {
                    if reader.is_quitting() {
                        return;
                    }
                    match crate::pipe::connect(&path, Some(pid), false) {
                        Ok(file) => {
                            delay = 50;
                            if reader.read_lines(BufReader::new(file)).unwrap_or(false) {
                                return;
                            }
                        }
                        Err(e) if e.kind() == io::ErrorKind::PermissionDenied => {
                            lifecycle("event-pipe-rejected");
                            eprintln!("event pipe rejected: {e}");
                            crate::trace(&format!("event pipe rejected: {e}"));
                            std::process::exit(2);
                        }
                        Err(_) => {}
                    }
                    let wait = unsafe {
                        WaitForSingleObject(
                            windows::Win32::Foundation::HANDLE(reader_parent.as_raw_handle()),
                            delay,
                        )
                    };
                    if wait != WAIT_TIMEOUT || reader.is_quitting() {
                        return;
                    }
                    delay = (delay * 2).min(1000);
                }
            })?;
        Ok(events)
    }

    fn is_quitting(&self) -> bool {
        self.0
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .quitting
    }

    fn read_lines(&self, mut input: impl BufRead) -> io::Result<bool> {
        let mut line = String::new();
        loop {
            line.clear();
            if line.capacity() > 4096 {
                line.shrink_to(256);
            }
            (&mut input).take(131_072 + 10).read_line(&mut line)?;
            let Some(text) = line.strip_suffix('\n') else {
                return Ok(false);
            };
            if text == "quit" {
                lifecycle("host-requested-quit");
                self.push(Event::Quit);
                return Ok(true);
            }
            if text == "trim" {
                self.push(Event::Trim);
                continue;
            }
            if text == "hotkeys" {
                self.push(Event::Hotkeys {
                    live: None,
                    conflict: false,
                });
            } else if let Some(json) = text
                .strip_prefix("hotkeys live ")
                .or_else(|| text.strip_prefix("hotkeys conflict "))
            {
                self.push(Event::Hotkeys {
                    live: Some(json.to_owned()),
                    conflict: text.starts_with("hotkeys conflict "),
                });
            } else if let Some(hex) = text.strip_prefix("show translator ") {
                if hex.len() <= 32768 && hex.len() % 4 == 0 && hex.bytes().all(|b| b.is_ascii_hexdigit()) {
                    let units: Vec<u16> = (0..hex.len()).step_by(4)
                        .map(|i| u16::from_str_radix(&hex[i..i+4], 16).unwrap()).collect();
                    if let Ok(value) = String::from_utf16(&units) {
                        self.push(Event::Translation(value));
                    }
                }
            } else if let Some(path) = text.strip_prefix("show ocr ") {
                if valid_surface_path(path) {
                    self.push(Event::Ocr(path.into()));
                }
            } else if let Some(path) = text.strip_prefix("show quicklook ") {
                if valid_surface_path(path) {
                    self.push(Event::QuickLook(path.into()));
                }
            } else if let Some(name) = text.strip_prefix("show ") {
                if !name.is_empty() && name.bytes().all(|c| c.is_ascii_lowercase()) {
                    self.push(Event::Show(name.into()));
                }
            }
        }
    }

    pub(crate) fn request_pending(&self) -> bool {
        let slot = self.0.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        !slot.events.is_empty() || slot.hotkeys.is_some()
    }

    pub(crate) fn set_trimmed_hidden(&self, value: bool) {
        let mut slot = self.0.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        slot.trimmed_hidden = value;
        if value {
            slot.trim = false;
        } else {
            let _ = set_process_standby_ecoqos(false);
        }
    }

    pub(crate) fn try_enter_trimmed_hidden(&self) -> bool {
        let mut slot = self.0.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        if slot.quitting || !slot.events.is_empty() || slot.hotkeys.is_some() {
            return false;
        }
        slot.trimmed_hidden = true;
        slot.trim = false;
        let _ = set_process_standby_ecoqos(true);
        true
    }

    fn push(&self, event: Event) {
        let mut slot = self.0.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        if slot.quitting {
            return;
        }
        if matches!(event, Event::Hotkeys { .. }) {
            slot.hotkeys = Some(event);
        } else if event == Event::Trim {
            // A trim arriving after a capture must never displace its borrowed PNG.
            if slot.trimmed_hidden || slot.trim || !slot.events.is_empty() { return; }
            slot.trim = true;
        } else {
            slot.trim = false;
            if event == Event::Quit {
                slot.hotkeys = None;
                slot.quitting = true;
                slot.trimmed_hidden = false;
                let _ = set_process_standby_ecoqos(false);
                slot.events.clear();
                self.1.notify_all();
            } else {
                slot.trimmed_hidden = false;
                let _ = set_process_standby_ecoqos(false);
                while slot.events.len() == 64 && !slot.quitting {
                    slot = self.1.wait(slot).unwrap_or_else(std::sync::PoisonError::into_inner);
                }
                if slot.quitting { return; }
            }
            slot.events.push_back(event);
        }
        let waker = slot.waker.take();
        drop(slot);
        if let Some(waker) = waker {
            waker.wake()
        }
    }

    pub async fn next(&self) -> Event {
        std::future::poll_fn(|cx| {
            let mut slot = self.0.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
            if let Some(event) = slot.events.pop_front() {
                self.1.notify_one();
                return Poll::Ready(event);
            }
            if let Some(keys) = slot.hotkeys.take() {
                return Poll::Ready(keys);
            }
            if std::mem::take(&mut slot.trim) {
                return Poll::Ready(Event::Trim);
            }
            slot.waker = Some(cx.waker().clone());
            Poll::Pending
        })
        .await
    }

}

pub fn valid_surface_path(path: &str) -> bool {
    std::path::Path::new(path).is_absolute()
        && !path.starts_with(r"\\.\")
        && !path.contains(['\r', '\n', '\0', '"'])
        && path.encode_utf16().count() <= 32767
}

#[test]
fn preview_retains_unicode_and_rejects_invalid_paths() {
    let events = Events::default();
    let input = "show quicklook F:\\季度 汇报.pdf\nshow quicklook relative\nshow quicklook C:\\bad\r\n";
    events.read_lines(input.as_bytes()).unwrap();
    assert_eq!(
        events.0.lock().unwrap().events.pop_front(),
        Some(Event::QuickLook(r"F:\季度 汇报.pdf".into()))
    );
}

#[test]
fn hidden_trim_is_suppressed_until_activity() {
    let events = Events::default();
    events.push(Event::Trim);
    events.set_trimmed_hidden(true);
    events.push(Event::Trim);
    assert!(!events.0.lock().unwrap().trim);
    events.set_trimmed_hidden(false);
    events.push(Event::Trim);
    assert!(events.0.lock().unwrap().trim);
}

#[test]
fn interactive_events_supersede_idle_trim_in_either_order() {
    let events = Events::default();
    events.read_lines(&b"trim\nhotkeys\n"[..]).unwrap();
    assert!(events.0.lock().unwrap().trim);
    events.read_lines(&b"show ocr C:\\test.png\ntrim\n"[..]).unwrap();
    let slot = events.0.lock().unwrap();
    assert!(!slot.trim);
    assert_eq!(slot.events.front(), Some(&Event::Ocr(r"C:\test.png".into())));
    assert!(slot.hotkeys.is_some());
}

#[test]
fn path_and_hotkeys_do_not_displace_each_other() {
    let events = Events::default();
    let path = format!("F:\\{}\\\u{622a}\u{56fe} A.png", "x".repeat(160));
    let input = format!("show ocr {path}\nhotkeys\nshow ocr bad\nshow ocr C:\\bad\r\n");
    assert!(!events.read_lines(input.as_bytes()).unwrap());
    let slot = events.0.lock().unwrap();
    assert_eq!(slot.events.front(), Some(&Event::Ocr(path.into())));
    assert_eq!(
        slot.hotkeys,
        Some(Event::Hotkeys {
            live: None,
            conflict: false
        })
    );
    assert!(!valid_surface_path(r"\\.\NUL"));
    assert!(!valid_surface_path("C:\\bad\nsecond"));
}

#[test]
fn live_shortcuts_replace_stale_snapshots_and_coalesce_with_shows() {
    let events = Events::default();
    let input = "hotkeys\nshow search\nhotkeys live {}\nhotkeys conflict {\"ocr\":[]}\n";
    assert!(!events.read_lines(input.as_bytes()).unwrap());
    let slot = events.0.lock().unwrap();
    assert_eq!(slot.events.front(), Some(&Event::Show("search".into())));
    assert_eq!(
        slot.hotkeys,
        Some(Event::Hotkeys {
            live: Some(r#"{"ocr":[]}"#.into()),
            conflict: true
        })
    );
}

#[test]
fn queues_complete_lines_in_order_and_quit_wins() {
    let events = Events::default();
    assert!(!events
        .read_lines(&b"show home\nshow clipboard\nshow search"[..])
        .unwrap());
    assert_eq!(
        events.0.lock().unwrap().events,
        [Event::Show("home".into()), Event::Show("clipboard".into())]
    );
    assert!(events.read_lines(&b"quit\nshow home\n"[..]).unwrap());
    events.push(Event::Show("search".into()));
    assert_eq!(events.0.lock().unwrap().events, [Event::Quit]);
}

#[test]
fn view_queue_preserves_all_host_slots() {
    let events = Events::default();
    for i in 0..64 { events.push(Event::Show(i.to_string())); }
    let mut slot = events.0.lock().unwrap();
    for i in 0..64 { assert_eq!(slot.events.pop_front(), Some(Event::Show(i.to_string()))); }
}

#[test]
fn conflict_detail_survives_coalescing_until_registration_recovers() {
    let events = Events::default();
    let report = r#"{"clipboard":[],"@conflict:clipboard":["Alt","V"]}"#;
    let input = format!("hotkeys live {{}}\nhotkeys conflict {report}\nshow home\n");
    events.read_lines(input.as_bytes()).unwrap();
    assert_eq!(events.0.lock().unwrap().hotkeys, Some(Event::Hotkeys {
        live: Some(report.to_owned()), conflict: true
    }));
    events.read_lines(&b"hotkeys\n"[..]).unwrap();
    assert_eq!(events.0.lock().unwrap().hotkeys, Some(Event::Hotkeys {
        live: None, conflict: false
    }));
}

#[test]
fn try_enter_trimmed_hidden_rejects_pending_events_and_recovers_qos() {
    let events = Events::default();
    events.push(Event::Show("search".into()));
    assert!(!events.try_enter_trimmed_hidden());
    let _ = events.0.lock().unwrap().events.pop_front();
    assert!(events.try_enter_trimmed_hidden());
    events.push(Event::Trim);
    assert!(!events.0.lock().unwrap().trim);
    events.push(Event::Show("home".into()));
    assert!(!events.0.lock().unwrap().trimmed_hidden);
    let _ = events.0.lock().unwrap().events.pop_front();
    events.push(Event::Quit);
    assert!(!events.try_enter_trimmed_hidden());
    assert!(set_process_standby_ecoqos(false));
}

#[test]
fn standby_ecoqos_toggles_idempotently() {
    for _ in 0..4 {
        assert!(set_process_standby_ecoqos(true));
        assert!(set_process_standby_ecoqos(true));
        assert!(set_process_standby_ecoqos(false));
        assert!(set_process_standby_ecoqos(false));
    }
}
