// Purpose: Time real nested Win32 focus work in the opt-in diagnostic point.
// Entry: enable_for_private_probe, attempt, call, message_span and span.
// Scope: One generation-validated, owned warm search HWND and original API calls.
// Ownership: Private stage only; no HWND, message arguments, input, text or foreign identifiers persisted.
// Thread: UI thread records bounded QPC samples; a separate writer flushes after the measured attempt.
// Failure: Missing, overflowed or incomplete traces are not evidence; no change to activation or accessibility.
use std::{
    cell::RefCell, fs::{self, OpenOptions}, io::{BufWriter, Read, Write}, marker::PhantomData,
    os::windows::{ffi::OsStrExt, fs::{MetadataExt, OpenOptionsExt}}, path::{Component, Path, PathBuf},
    rc::Rc, sync::{OnceLock, mpsc::{sync_channel, SyncSender}},
};
use raw_window_handle::{HasWindowHandle, RawWindowHandle};
use windows::{core::PCWSTR, Win32::{
    Foundation::{GetLastError, SetLastError, HWND, WIN32_ERROR},
    Storage::FileSystem::{FILE_ATTRIBUTE_REPARSE_POINT, FILE_FLAG_OPEN_REPARSE_POINT, MoveFileW},
    System::{Performance::{QueryPerformanceCounter, QueryPerformanceFrequency}, Threading::{GetCurrentProcessId, GetCurrentThreadId}},
    UI::{Input::{Ime::{HIMC, IACE_DEFAULT, ImmAssociateContextEx, ImmGetContext, ImmGetDefaultIMEWnd, ImmReleaseContext},
        KeyboardAndMouse::{GetActiveWindow, GetFocus}}, WindowsAndMessaging::*},
}};

// Private C18 diagnostic. Not linked into the final release after probe removal.
mod ime_product { include!(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../../tests/ime_probe/product.rs")); }
pub(crate) fn ime_api(handle: HWND, label: &'static str, status: i32) {
    ime_product::api(handle, label, status);
}
pub(crate) fn ime_can_read_result(handle: HWND) -> bool {
    ime_product::can_read_result(handle)
}
// A real completed message route, observed only by the separately scoped
// private compose recorder after its original dispatch/consume decision.
pub(crate) fn ime_observe_key_route(msg: &MSG, consumed: bool) {
    if !ime_product::route_bound(msg.hwnd) { return; }
    if let Some(category)=crate::platform::ime_keys::route_category(msg) {
        ime_product::record_key_route(msg.hwnd, category, consumed);
        if category=="processkey" {ime_product::doc_after_processkey(msg.hwnd);}
    }
}

// Called at the native WndProc boundary, before decoding/forwarding any message.
// Never expose WPARAM, payloads, text or handles; booleans refer only to GCS bits.
pub(crate) fn ime_raw_wndproc(h: HWND, msg: u32, flags: isize) {
    if !ime_product::route_bound(h) {return;}
    let (name,comp,result)=match msg {
        WM_IME_SETCONTEXT=>("setcontext",false,false), WM_IME_NOTIFY=>("notify",false,false),
        WM_IME_STARTCOMPOSITION=>("start",false,false), WM_IME_ENDCOMPOSITION=>("end",false,false),
        WM_IME_COMPOSITION=>("composition",flags & 8 != 0,flags & 0x800 != 0),
        WM_IME_CHAR=>("ime-char",false,false), WM_IME_REQUEST=>("request",false,false),
        WM_IME_KEYDOWN=>("ime-keydown",false,false), WM_IME_KEYUP=>("ime-keyup",false,false),
        WM_IME_CONTROL=>("control",false,false), WM_IME_COMPOSITIONFULL=>("full",false,false),
        WM_IME_SELECT=>("select",false,false), _=>return,
    };
    ime_product::raw(h,name,comp,result);
}

const CAP: usize = 512;
#[derive(Clone, Copy)]
struct Sample { qpc: i64, edge: &'static str, label: &'static str }
const EMPTY: Sample = Sample { qpc: 0, edge: "", label: "" };
struct Buffer { samples: [Sample; CAP], count: usize, retry_ms: u64 }
impl Buffer {
    const fn new() -> Self { Self { samples: [EMPTY; CAP], count: 0, retry_ms: 0 } }
    fn record(&mut self, qpc: i64, edge: &'static str, label: &'static str) {
        self.samples[self.count % CAP] = Sample { qpc, edge, label };
        self.count = self.count.saturating_add(1);
    }
    fn dropped(&self) -> usize { self.count.saturating_sub(CAP) }
    // Copy the actual entry ticks before an early guard exit can drop the ring.
    // Reject a wrapped, closed/ambiguous or already-IME-entered activation.
    #[cfg(target_arch = "x86_64")]
    fn activation_entries(&self) -> Option<(i64, i64)> {
        if self.dropped() != 0 { return None; }
        let rows = &self.samples[..self.count];
        let d = rows.last()?;
        if d.edge != "E" || d.label != "DefWindowProcW" { return None; }
        let i = rows.iter().rposition(|s| s.label == "WM_ACTIVATE.active")?;
        let a = rows[i];
        if a.edge != "E" || a.qpc <= 0 || a.qpc > d.qpc ||
            rows[i+1..].iter().any(|s| s.label == "WM_IME_SETCONTEXT" && s.edge == "E") { return None; }
        Some((a.qpc, d.qpc))
    }
    fn write(&self, w: &mut impl Write, hz: i64) -> std::io::Result<()> {
        writeln!(w, "begin hz={hz} retry_ms={} overflow={}", self.retry_ms, self.dropped())?;
        for i in self.dropped()..self.count {
            let s = self.samples[i % CAP];
            writeln!(w, "{} {} {}", s.edge, s.qpc, s.label)?;
        }
        writeln!(w, "end")?;
        w.flush()
    }
}
struct State { target: usize, data: Buffer }
thread_local! {
    static STATE: RefCell<State> = const { RefCell::new(State { target: 0, data: Buffer::new() }) };
}
static OUT: OnceLock<SyncSender<Box<Buffer>>> = OnceLock::new();

struct PreserveError(WIN32_ERROR);
impl PreserveError {
    fn new() -> Self { Self(unsafe { GetLastError() }) }
}
impl Drop for PreserveError { fn drop(&mut self) { unsafe { SetLastError(self.0) } } }

// All predicates are restricted to private fixture paths. No external input or
// application data is inspected. The diagnostic marker files contain only b"1".
fn stage_shape(dir: &Path) -> bool {
    if !dir.is_absolute() || dir.components().any(|c| matches!(c, Component::ParentDir)) {
        return false;
    }
    let mut parts = dir.ancestors().filter_map(Path::file_name);
    if parts.next().and_then(|s| s.to_str()) != Some("portable") { return false; }
    if !matches!(parts.next().and_then(|s| s.to_str()),
        Some("clay-light" | "clay-dark" | "blue-light" | "blue-dark")) { return false; }
    let Some(id) = parts.next().and_then(|s| s.to_str()) else { return false };
    id.len() == 36 && id.bytes().enumerate().all(|(i, c)| {
        if matches!(i, 8 | 13 | 18 | 23) { c == b'-' } else { c.is_ascii_hexdigit() }
    }) && parts.next().and_then(|s| s.to_str()) == Some("wu02")
        && parts.next().and_then(|s| s.to_str()) == Some(".build")
}
fn plain_dir(path: &Path) -> bool {
    fs::symlink_metadata(path).is_ok_and(|m|
        m.is_dir() && m.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT.0 == 0)
}
fn marker(path: &Path) -> bool {
    if !fs::symlink_metadata(path).is_ok_and(|m|
        m.is_file() && m.len() == 1 && m.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT.0 == 0) {
        return false;
    }
    let Ok(file) = OpenOptions::new().read(true)
        .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0).open(path) else { return false };
    let mut bytes = Vec::new();
    file.take(2).read_to_end(&mut bytes).is_ok() && bytes == b"1"
}
pub(crate) fn private_stage(dir: &Path) -> bool {
    if !stage_shape(dir) || !dir.ancestors().all(plain_dir) || !plain_dir(&dir.join("data")) {
        return false;
    }
    let Ok(exe) = std::env::current_exe() else { return false };
    if !exe.file_name().and_then(|s| s.to_str()).is_some_and(|s|
        s.eq_ignore_ascii_case("CoopTools_GpuiShell.exe")) { return false; }
    let (Some(parent), Ok(stage)) = (exe.parent(), dir.canonicalize()) else { return false };
    parent.canonicalize().is_ok_and(|location| location == stage)
        && marker(&dir.join("portable.flag"))
        && marker(&dir.join("data/pure_offline.flag"))
        && marker(&dir.join("data/search-fixture.flag"))
}

// Invoked after warm-host/portable launch validation, never from a window procedure.
pub fn enable_for_private_probe(dir: &Path) {
    if std::env::var("COOP_WU02_FOCUS_PROBE").as_deref() != Ok("1")
        || OUT.get().is_some() || !private_stage(dir) { return; }
    let mut hz = 0;
    if unsafe { QueryPerformanceFrequency(&mut hz) }.is_err() || hz <= 0 { return; }
    let Ok(file) = OpenOptions::new().write(true).create_new(true)
        .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0).open(dir.join("focus-activation.qpc")) else { return };
    let (tx, rx) = sync_channel::<Box<Buffer>>(3); // Exactly three production attempts at most per point.
    if std::thread::Builder::new().name("coop-focus-trace".into()).spawn(move || {
        let mut writer = BufWriter::new(file);
        while let Ok(batch) = rx.recv() {
            if batch.write(&mut writer, hz).is_err() { break; }
        }
    }).is_ok() && OUT.set(tx).is_ok() {
        #[cfg(target_arch = "x86_64")]
        crate::focus_wait::enable(dir, hz);
        #[cfg(target_arch = "x86_64")]
        crate::focus_tsf::enable(dir, hz);
        if let Ok(mode) = std::env::var("COOP_WU02_IME_PROBE") {
            if let Some(mode) = ImeMode::parse(&mode) {
                let _ = IME_PROBE.set(ImeProbe { dir: dir.to_path_buf(), mode, hz });
                if mode == ImeMode::Observe { ime_product::enable(dir, hz); }
            }
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum ImeMode { Observe, Associate }
impl ImeMode {
    fn parse(value: &str) -> Option<Self> {
        match value { "observe" => Some(Self::Observe), "associate" => Some(Self::Associate), _ => None }
    }
    fn label(self) -> &'static str {
        match self { Self::Observe => "observe", Self::Associate => "associate" }
    }
}
struct ImeProbe { dir: PathBuf, mode: ImeMode, hz: i64 }
static IME_PROBE: OnceLock<ImeProbe> = OnceLock::new();

pub fn private_ime_enabled() -> bool { IME_PROBE.get().is_some() }

// Called only while borrowing the actual home GPUI window. The HWND is
// returned transiently so no IMM call occurs inside the app/window borrow.
pub fn private_ime_target(window: &impl HasWindowHandle) -> Option<usize> {
    if !private_ime_enabled() { return None; }
    let handle = window.window_handle().ok()?;
    let RawWindowHandle::Win32(handle) = handle.as_raw() else { return None };
    Some(handle.hwnd.get() as usize)
}

pub(crate) fn qpc_now() -> i64 {
    let _error = PreserveError::new();
    let mut value = 0i64;
    if unsafe { QueryPerformanceCounter(&mut value) }.is_err() { return 0; }
    value
}

#[derive(Clone, Copy)]
struct ImeSample { label: &'static str, begin: i64, end: i64, status: bool }
const IME_EMPTY: ImeSample = ImeSample { label: "", begin: 0, end: 0, status: false };
struct ImeReceipt { begin: i64, samples: [ImeSample; 20], n: usize, overflow: bool }
impl ImeReceipt {
    fn new() -> Self {
        Self { begin: qpc_now(), samples: [IME_EMPTY; 20], n: 0, overflow: false }
    }
    fn timed<T>(&mut self, label: &'static str, run: impl FnOnce() -> T, ok: impl FnOnce(&T) -> bool) -> T {
        let begin = qpc_now();
        let value = run();
        let end = qpc_now();
        if self.n == self.samples.len() { self.overflow = true; }
        else {
            self.samples[self.n] = ImeSample { label, begin, end, status: ok(&value) };
            self.n += 1;
        }
        value
    }
    fn valid(&self, end: i64) -> bool {
        !self.overflow && self.begin > 0 && end >= self.begin &&
            self.samples[..self.n].iter().all(|s| s.begin >= self.begin && s.end >= s.begin && s.end <= end) &&
            self.samples[..self.n].windows(2).all(|pair| pair[0].end <= pair[1].begin)
    }
    fn encode(&self, config: &ImeProbe, end: i64, success: bool, restored: bool) -> Vec<u8> {
        let mut out = Vec::new();
        let _ = writeln!(out, "begin hz={} mode={} qpc={}", config.hz, config.mode.label(), self.begin);
        for s in &self.samples[..self.n] {
            let _ = writeln!(out, "api {} {} {} status={}", s.label, s.begin, s.end, u8::from(s.status));
        }
        let _ = writeln!(out, "end qpc={} success={} restored={}", end, u8::from(success), u8::from(restored));
        out
    }
}

fn owned_unfocused_hidden(hwnd: HWND) -> bool {
    if hwnd.0.is_null() { return false; }
    // Only ask about our exact target and this calling thread. The foreground
    // handle is compared to the target, never explored or persisted.
    unsafe {
        let mut pid = 0;
        IsWindow(Some(hwnd)).as_bool()
            && GetWindowThreadProcessId(hwnd, Some(&mut pid)) == GetCurrentThreadId()
            && pid == GetCurrentProcessId() && !IsWindowVisible(hwnd).as_bool()
            && GetActiveWindow().0.is_null() && GetFocus().0.is_null()
            && GetForegroundWindow() != hwnd
    }
}

// Probe only context presence. Release any retrieved handle immediately; do not
// inspect its mode, composition string, language, associated window or other data.
fn ime_presence(
    receipt: &mut ImeReceipt, hwnd: HWND, get: &'static str, release: &'static str,
) -> (bool, bool) {
    let context = receipt.timed(get, || unsafe { ImmGetContext(hwnd) }, |h| !h.is_invalid());
    if context.is_invalid() { return (false, context.0.is_null()); }
    let released = receipt.timed(release,
        || unsafe { ImmReleaseContext(hwnd, context).as_bool() }, |ok| *ok);
    (true, released)
}

fn publish_ime_receipt(config: &ImeProbe, bytes: &[u8]) -> bool {
    // Never replace any prior evidence. A partial receipt is visible only under
    // the private temporary leaf, and the point reader never waits for a file.
    if !private_stage(&config.dir) { return false; }
    let tmp = config.dir.join("ime-prewarm.qpc.tmp");
    let out = config.dir.join("ime-prewarm.qpc");
    let Ok(mut file) = OpenOptions::new().write(true).create_new(true)
        .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0).open(&tmp) else { return false };
    if file.write_all(bytes).is_err() || file.sync_all().is_err() { return false; }
    drop(file);
    let src: Vec<u16> = tmp.as_os_str().encode_wide().chain(std::iter::once(0)).collect();
    let dst: Vec<u16> = out.as_os_str().encode_wide().chain(std::iter::once(0)).collect();
    unsafe { MoveFileW(PCWSTR(src.as_ptr()), PCWSTR(dst.as_ptr())).is_ok() }
}

// Only the explicit warm-hidden point calls this, outside GPUI borrowing.
// A failure, particularly a failed restoration, makes the point fail closed.
pub fn run_private_ime_probe(target: Option<usize>) -> bool {
    let Some(config) = IME_PROBE.get() else { return false };
    let hwnd = HWND(target.unwrap_or(0) as _);
    let mut receipt = ImeReceipt::new();
    let safe = receipt.timed("OwnedHidden.before", || owned_unfocused_hidden(hwnd), |ok| *ok);
    let mut ok = false;
    let mut restored = false;
    if safe {
        let (original, original_ok) = ime_presence(&mut receipt, hwnd, "ImmGetContext.original", "ImmReleaseContext.original");
        if original_ok && !original && owned_unfocused_hidden(hwnd) {
            // No attempt is made to focus or activate this HWND. This is a
            // documented lookup of the calling thread's default IME window.
            let default = receipt.timed("ImmGetDefaultIMEWnd", || unsafe { ImmGetDefaultIMEWnd(hwnd) }, |h| !h.is_invalid());
            let (observed, observed_ok) = ime_presence(&mut receipt, hwnd, "ImmGetContext.observed", "ImmReleaseContext.observed");
            ok = !default.is_invalid() && observed_ok && !observed;
            if config.mode == ImeMode::Associate {
                if ok && owned_unfocused_hidden(hwnd) {
                    let attach = receipt.timed("ImmAssociateContextEx.default",
                        || unsafe { ImmAssociateContextEx(hwnd, HIMC::default(), IACE_DEFAULT).as_bool() }, |ok| *ok);
                    let (attached, release_ok) = ime_presence(&mut receipt, hwnd, "ImmGetContext.attached", "ImmReleaseContext.attached");
                    // Restore even if attaching reported failure (but never
                    // change a window which unexpectedly became active).
                    let reset = owned_unfocused_hidden(hwnd) && receipt.timed("ImmAssociateContextEx.restore",
                        || unsafe { ImmAssociateContextEx(hwnd, HIMC::default(), 0).as_bool() }, |ok| *ok);
                    ok = attach && attached && release_ok && reset;
                } else {
                    ok = false;
                }
            }
            if owned_unfocused_hidden(hwnd) {
                let (present, release_ok) = ime_presence(&mut receipt, hwnd, "ImmGetContext.restored", "ImmReleaseContext.restored");
                restored = !present && release_ok;
            }
        }
    }
    restored &= receipt.timed("OwnedHidden.after", || owned_unfocused_hidden(hwnd), |ok| *ok);
    let end = qpc_now();
    let success = ok && restored && receipt.valid(end);
    publish_ime_receipt(config, &receipt.encode(config, end, success, restored)) && success
}

#[must_use]
pub struct Attempt(PhantomData<Rc<()>>);
pub fn attempt(target: usize, retry_ms: u64) -> Option<Attempt> {
    if target == 0 || OUT.get().is_none() { return None; }
    ime_product::record_association(HWND(target as _));
    let _error = PreserveError::new();
    STATE.with(|cell| {
        let mut state = cell.borrow_mut();
        if state.target != 0 { return None; }
        state.data.count = 0;
        state.data.retry_ms = retry_ms;
        state.target = target;
        Some(Attempt(PhantomData))
    })
}
impl Drop for Attempt {
    fn drop(&mut self) {
        if let Some(out) = OUT.get() {
            let _error = PreserveError::new();
            STATE.with(|cell| {
                let mut state = cell.borrow_mut();
                state.target = 0;
                let batch = Box::new(std::mem::replace(&mut state.data, Buffer::new()));
                // Never wait for the diagnostic writer, including on error/unwind.
                let _ = out.try_send(batch);
            });
        }
    }
}
#[must_use]
pub(crate) struct Span { target: usize, label: &'static str, exit: &'static str }
#[cfg(target_arch = "x86_64")]
pub(crate) fn wait_entries(target: usize) -> Option<(i64, i64)> {
    STATE.with(|cell| {
        let s = cell.try_borrow().ok()?;
        if s.target != target { return None; }
        s.data.activation_entries()
    })
}
fn record(target: usize, edge: &'static str, label: &'static str) -> bool {
    if OUT.get().is_none() || target == 0 { return false; }
    let _error = PreserveError::new();
    STATE.with(|cell| {
        let mut state = cell.borrow_mut();
        if state.target != target { return false; }
        let mut tick = 0i64;
        // Zero marks a clock failure: the reader must reject it, never infer a duration.
        if unsafe { QueryPerformanceCounter(&mut tick) }.is_err() { tick = 0; }
        state.data.record(tick, edge, label);
        true
    })
}
pub(crate) fn span(target: usize, label: &'static str) -> Option<Span> {
    record(target, "E", label).then(|| Span { target, label, exit: "X" })
}
impl Drop for Span { fn drop(&mut self) { record(self.target, self.exit, self.label); } }

// The focus timing span still starts at the actual WndProc arrival. Separately
// retain only the real native focus/default-processing edges in the IME journal.
pub(crate) fn ime_native_before_default(handle: HWND, msg: u32, wp: usize) {
    if msg == WM_IME_SETCONTEXT && wp != 0 { ime_product::native_edge(handle, "native-setcontext"); }
    if msg == WM_SETFOCUS { ime_product::native_edge(handle, "native-setfocus"); }
}
pub(crate) fn message_span(target: usize, msg: u32, wp: usize) -> Option<Span> {
    if OUT.get().is_none() { return None; }
    if matches!(msg, WM_SHOWWINDOW | WM_WINDOWPOSCHANGED | WM_NCDESTROY) {
        ime_product::hidden_edge(HWND(target as _));
    }
    let tag = match msg {
        WM_NCACTIVATE => if wp == 0 { "WM_NCACTIVATE.off" } else { "WM_NCACTIVATE.on" },
        WM_ACTIVATE => if (wp & 0xffff) == 0 { "WM_ACTIVATE.inactive" } else { "WM_ACTIVATE.active" },
        WM_ACTIVATEAPP => if wp == 0 { "WM_ACTIVATEAPP.off" } else { "WM_ACTIVATEAPP.on" },
        WM_SETFOCUS => "WM_SETFOCUS", WM_KILLFOCUS => "WM_KILLFOCUS",
        WM_IME_SETCONTEXT => "WM_IME_SETCONTEXT", WM_GETOBJECT => "WM_GETOBJECT",
        WM_SHOWWINDOW => "WM_SHOWWINDOW", WM_SIZE => "WM_SIZE",
        WM_WINDOWPOSCHANGING => "WM_WINDOWPOSCHANGING", WM_WINDOWPOSCHANGED => "WM_WINDOWPOSCHANGED",
        WM_NCCALCSIZE => "WM_NCCALCSIZE", WM_NCPAINT => "WM_NCPAINT", WM_PAINT => "WM_PAINT",
        _ => "WM_other",
    };
    let timing = span(target, tag)?;
    #[cfg(target_arch = "x86_64")]
    if msg == WM_IME_SETCONTEXT { crate::focus_wait::ime_enter(); }
    Some(timing)
}

pub(crate) struct DefaultSpan {
    #[cfg(target_arch = "x86_64")]
    _active: Option<crate::focus_wait::Scope>,
    _trace: Span,
}

pub(crate) fn default_span(target: usize, msg: u32, wp: usize) -> Option<DefaultSpan> {
    let timing = span(target, "DefWindowProcW")?;
    let _error = PreserveError::new();
    #[cfg(target_arch = "x86_64")]
    let active = if msg == WM_ACTIVATE && (wp & 0xffff) != 0 {
        crate::focus_wait::default_enter(target)
    } else { None };
    Some(DefaultSpan {
        #[cfg(target_arch = "x86_64")]
        _active: active,
        _trace: timing,
    })
}

#[cfg(target_arch = "x86_64")]
pub use crate::focus_tsf::Guard as TsfProbeGuard;
#[cfg(target_arch = "x86_64")]
pub fn private_tsf_probe(target: usize, retry_ms: u64) -> Option<TsfProbeGuard> {
    if retry_ms != 0 || OUT.get().is_none() || !STATE.with(|cell|
        cell.try_borrow().is_ok_and(|state|
            state.target == target && state.data.retry_ms == 0 && target != 0)) {
        return None;
    }
    let _error = PreserveError::new();
    crate::focus_tsf::run(target)
}

pub enum Api { Show, Foreground, Keyboard }
pub fn call<T>(target: usize, api: Api, f: impl FnOnce() -> T, status: impl FnOnce(&T) -> bool) -> T {
    let label = match api { Api::Show => "ShowWindow", Api::Foreground => "SetForegroundWindow", Api::Keyboard => "SetFocus" };
    let Some(mut timing) = span(target, label) else { return f() };
    let value = f();
    timing.exit = if status(&value) { "X1" } else { "X0" };
    value
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    #[cfg(target_arch = "x86_64")]
    fn wait_entries_are_open_actual_ring_ticks() {
        let mut buf = Buffer::new();
        buf.record(1, "E", "WM_ACTIVATE.active");
        buf.record(2, "E", "DefWindowProcW");
        assert_eq!(buf.activation_entries(), Some((1, 2)));
        buf.record(3, "E", "WM_IME_SETCONTEXT");
        buf.record(4, "E", "DefWindowProcW");
        assert_eq!(buf.activation_entries(), None);
        buf.record(5, "X", "WM_ACTIVATE.active");
        buf.record(6, "E", "DefWindowProcW");
        assert_eq!(buf.activation_entries(), None);
    }
    #[test]
    fn ime_variant_and_receipt_are_fixed_and_ordered() {
        assert!(ImeMode::parse("observe").is_some_and(|m| m == ImeMode::Observe));
        assert!(ImeMode::parse("associate").is_some_and(|m| m == ImeMode::Associate));
        assert!(ImeMode::parse("anything").is_none());
        let mut receipt = ImeReceipt { begin: 100, samples: [IME_EMPTY; 20], n: 2, overflow: false };
        receipt.samples[0] = ImeSample { label: "OwnedHidden.before", begin: 101, end: 103, status: true };
        receipt.samples[1] = ImeSample { label: "ImmGetContext.original", begin: 104, end: 105, status: false };
        assert!(receipt.valid(106));
        let config = ImeProbe { dir: PathBuf::new(), hz: 10, mode: ImeMode::Observe };
        let text = String::from_utf8(receipt.encode(&config, 106, true, true)).unwrap();
        assert_eq!(text, "begin hz=10 mode=observe qpc=100\napi OwnedHidden.before 101 103 status=1\napi ImmGetContext.original 104 105 status=0\nend qpc=106 success=1 restored=1\n");
        receipt.samples[1].begin = 102;
        assert!(!receipt.valid(106));
        receipt.overflow = true;
        assert!(!receipt.valid(106));
    }
    #[test]
    fn only_wu02_warm_stage_shape_permitted() {
        let good = Path::new(r"F:\Co-op tools\.build\wu02\afa35d7a-979a-4eb2-ad8f-e0b0e1db23ec\clay-light\portable");
        assert!(stage_shape(good));
        let parent = good.parent().unwrap();
        assert!(!stage_shape(&parent.join("portable-cold")));
        assert!(!stage_shape(Path::new(r"F:\Co-op tools\portable")));
        assert!(!stage_shape(Path::new(r"F:\Co-op tools\.build\wu02\not-a-uuid\clay-light\portable")));
        assert!(!stage_shape(&parent.join("x").join("..").join("portable")));
    }
    #[test]
    fn last_error_guard_restores_original_error() {
        let _restore = PreserveError::new();
        unsafe { SetLastError(WIN32_ERROR(1234)); }
        {
            let _guard = PreserveError::new();
            unsafe { SetLastError(WIN32_ERROR(5678)); }
        }
        assert_eq!(unsafe { GetLastError() }, WIN32_ERROR(1234));
    }
    #[test]
    fn ring_preserves_latest_records_in_order_and_reports_loss() {
        let mut b = Buffer::new();
        for i in 0..(CAP + 2) { b.record(i as i64 + 1, "E", "WM_other"); }
        let mut result = Vec::new();
        b.write(&mut result, 10).unwrap();
        let text = String::from_utf8(result).unwrap();
        assert!(text.starts_with("begin hz=10 retry_ms=0 overflow=2\nE 3 WM_other\n"));
        assert!(text.ends_with(&format!("E {} WM_other\nend\n", CAP + 2)));
    }
}
