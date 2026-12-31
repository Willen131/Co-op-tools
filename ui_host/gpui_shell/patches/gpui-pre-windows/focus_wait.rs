// Purpose: Take one non-scoring own-thread WCT/stack sample inside first warm activation.
// Entry: enable after private stage validation; default_enter/ime_enter only inside a traced attempt.
// Scope: clay-light private warm shell; only active DefWindowProcW(WM_ACTIVATE), before nested IME.
// Ownership: Real self thread handle; reports only direct WCT class/status and allowlisted module RVAs.
// Thread: UI arms one worker without waiting; worker resumes before unwind or any file/loader work.
// Failure: Missing, late or canceled samples never supply evidence; no input, dumps or external inspection.
use super::focus_wait_unwind as walk;
use std::{
    ffi::OsStr,
    fs::OpenOptions,
    io::Write,
    os::windows::{
        ffi::OsStrExt,
        fs::OpenOptionsExt,
        io::{AsRawHandle, FromRawHandle, OwnedHandle},
    },
    path::{Path, PathBuf},
    sync::{
        OnceLock,
        atomic::{AtomicU8, Ordering::SeqCst},
        mpsc::{SyncSender, sync_channel},
    },
    time::Duration,
};
use windows::{
    Win32::{
        Foundation::{DUPLICATE_HANDLE_OPTIONS, DuplicateHandle, GetLastError, HANDLE, HWND},
        Storage::FileSystem::{FILE_FLAG_OPEN_REPARSE_POINT, MoveFileW},
        System::{
            Diagnostics::Debug::*,
            StationsAndDesktops::{GetThreadDesktop, GetUserObjectInformationW, UOI_NAME},
            Threading::*,
        },
        UI::WindowsAndMessaging::GetWindowThreadProcessId,
    },
    core::{BOOL, PCWSTR},
};

const IDLE: u8 = 0;
const ACTIVE: u8 = 1;
const CLOSED: u8 = 2;
static PHASE: AtomicU8 = AtomicU8::new(IDLE);
static OUT: OnceLock<SyncSender<Request>> = OnceLock::new();
struct Request {
    thread: OwnedHandle,
    tid: u32,
    low: usize,
    high: usize,
    activate: i64,
    enter: i64,
}
pub(crate) struct Scope;
impl Drop for Scope {
    fn drop(&mut self) {
        PHASE.store(CLOSED, SeqCst);
    }
}
pub(crate) fn ime_enter() {
    let _ = PHASE.compare_exchange(ACTIVE, CLOSED, SeqCst, SeqCst);
}
fn private_desktop_name(name: &[u16]) -> bool {
    let prefix = b"CoopSoak-{";
    name.len() == 47
        && prefix
            .iter()
            .enumerate()
            .all(|(i, b)| name[i] == u16::from(*b))
        && name[46] == u16::from(b'}')
        && name[10..46].iter().enumerate().all(|(i, &w)| {
            if matches!(i, 8 | 13 | 18 | 23) {
                w == u16::from(b'-')
            } else {
                u8::try_from(w).is_ok_and(|b| b.is_ascii_hexdigit())
            }
        })
}
fn on_private_desktop() -> bool {
    let Ok(h) = (unsafe { GetThreadDesktop(GetCurrentThreadId()) }) else {
        return false;
    };
    let mut buf = [0u16; 64];
    let mut used = 0;
    if unsafe {
        GetUserObjectInformationW(
            HANDLE(h.0),
            UOI_NAME,
            Some(buf.as_mut_ptr().cast()),
            size_of_val(&buf) as u32,
            Some(&mut used),
        )
    }
    .is_err()
        || used != 96
        || buf[47] != 0
    {
        return false;
    }
    private_desktop_name(&buf[..47])
}
pub(crate) fn enable(dir: &Path, hz: i64) {
    if std::env::var("COOP_WU02_WAIT_PROBE").as_deref() != Ok("1")
        || dir.parent().and_then(Path::file_name) != Some(OsStr::new("clay-light"))
        || !std::env::args_os().any(|a| a == "--warm-standby")
        || !std::env::args_os().any(|a| a == "--start-hidden")
        || !super::focus_trace::private_stage(dir)
        || !on_private_desktop()
        || hz <= 0
        || OUT.get().is_some()
    {
        return;
    }
    let dir = dir.to_path_buf();
    let (tx, rx) = sync_channel(1);
    if std::thread::Builder::new()
        .name("coop-private-wait".into())
        .spawn(move || {
            if let Ok(request) = rx.recv() {
                run(request, &dir, hz);
            }
        })
        .is_ok()
    {
        let _ = OUT.set(tx);
    }
}
pub(crate) fn default_enter(target: usize) -> Option<Scope> {
    let out = OUT.get()?;
    if PHASE.load(SeqCst) != IDLE || !on_private_desktop() {
        return None;
    }
    unsafe {
        let mut pid = 0;
        let tid = GetCurrentThreadId();
        if GetWindowThreadProcessId(HWND(target as _), Some(&mut pid)) != tid
            || pid != GetCurrentProcessId()
        {
            return None;
        }
        let proc = GetCurrentProcess();
        let mut thread = HANDLE::default();
        DuplicateHandle(
            proc,
            GetCurrentThread(),
            proc,
            &mut thread,
            (THREAD_QUERY_INFORMATION | THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME).0,
            false,
            DUPLICATE_HANDLE_OPTIONS(0),
        )
        .ok()?;
        let owned = OwnedHandle::from_raw_handle(thread.0);
        let (mut low, mut high) = (0, 0);
        GetCurrentThreadStackLimits(&mut low, &mut high);
        if low == 0
            || low >= high
            || GetProcessIdOfThread(thread) != pid
            || GetThreadId(thread) != tid
        {
            return None;
        }
        let (activate, enter) = super::focus_trace::wait_entries(target)?;
        if enter <= 0
            || PHASE
                .compare_exchange(IDLE, ACTIVE, SeqCst, SeqCst)
                .is_err()
        {
            return None;
        }
        let guard = Scope;
        out.try_send(Request {
            thread: owned,
            tid,
            low,
            high,
            activate,
            enter,
        })
        .ok()?;
        Some(guard)
    }
}
fn in_window(enter: i64, begin: i64, hz: i64) -> bool {
    let ms = (i128::from(begin) - i128::from(enter)) * 1000;
    hz > 0 && ms >= i128::from(hz) * 250 && ms <= i128::from(hz) * 400
}
fn tick() -> i64 {
    super::focus_trace::qpc_now()
}
fn active() -> bool {
    PHASE.load(SeqCst) == ACTIVE
}

fn class(ty: WCT_OBJECT_TYPE) -> &'static str {
    match ty.0 {
        1 => "CriticalSection",
        2 => "SendMessage",
        3 => "Mutex",
        4 => "ALPC",
        5 => "COM",
        6 => "ThreadWait",
        7 => "ProcessWait",
        8 => "Thread",
        9 => "COMActivation",
        11 => "SocketIO",
        12 => "SmbIO",
        _ => "unknown",
    }
}
fn status(st: WCT_OBJECT_STATUS) -> &'static str {
    match st.0 {
        1 => "NoAccess",
        2 => "Running",
        3 => "Blocked",
        4 => "PidOnly",
        5 => "PidOnlyRpcss",
        6 => "Owned",
        7 => "NotOwned",
        8 => "Abandoned",
        9 => "Unknown",
        10 => "Error",
        _ => "unknown",
    }
}
struct Wct {
    ok: bool,
    error: u32,
    cycle: bool,
    nodes: Vec<(&'static str, &'static str)>,
}
fn local_chain(tid: u32) -> Wct {
    let mut w = Wct {
        ok: false,
        error: 0,
        cycle: false,
        nodes: vec![],
    };
    unsafe {
        let h = OpenThreadWaitChainSession(OPEN_THREAD_WAIT_CHAIN_SESSION_FLAGS(0), None);
        if h.is_null() {
            w.error = GetLastError().0;
            return w;
        }
        let mut n = WCT_MAX_NODE_COUNT;
        let mut nodes = [WAITCHAIN_NODE_INFO::default(); WCT_MAX_NODE_COUNT as usize];
        let mut cycle = BOOL(0);
        // No external CS/RPC/COM traversal, no client callbacks, no querying lock names.
        let result = GetThreadWaitChain(
            h,
            None,
            WAIT_CHAIN_THREAD_OPTIONS(0),
            tid,
            &mut n,
            nodes.as_mut_ptr(),
            &mut cycle,
        );
        CloseThreadWaitChainSession(h);
        if let Err(e) = result {
            w.error = e.code().0 as u32 & 0xffff;
            return w;
        }
        if n == 0
            || n as usize > nodes.len()
            || nodes[0].ObjectType != WctThreadType
            || nodes[0].Anonymous.ThreadObject.ProcessId != GetCurrentProcessId()
            || nodes[0].Anonymous.ThreadObject.ThreadId != tid
        {
            w.error = 13;
            return w;
        }
        w.ok = true;
        // Full WCT result, not a claim that the two retained nodes form a cycle.
        w.cycle = cycle.as_bool();
        w.nodes.push(("Thread", status(nodes[0].ObjectStatus)));
        if n >= 2 && nodes[1].ObjectType != WctThreadType {
            w.nodes
                .push((class(nodes[1].ObjectType), status(nodes[1].ObjectStatus)));
        }
    }
    w
}

// Raw BOOL calls in the bounded suspension interval: unlike error wrappers these
// cannot allocate diagnostic strings, inspect COM state or acquire a Rust lock.
#[link(name = "kernel32")]
unsafe extern "system" {
    #[link_name = "GetThreadContext"]
    fn raw_context(t: HANDLE, c: *mut CONTEXT) -> BOOL;
    #[link_name = "ReadProcessMemory"]
    fn raw_read(
        p: HANDLE,
        src: *const core::ffi::c_void,
        dst: *mut core::ffi::c_void,
        len: usize,
        got: *mut usize,
    ) -> BOOL;
}
struct Suspension {
    thread: HANDLE,
    owned: bool,
}
impl Suspension {
    fn resume(&mut self) -> bool {
        if !self.owned {
            return false;
        }
        let count = unsafe { ResumeThread(self.thread) };
        if count != u32::MAX {
            self.owned = false;
        }
        count == 1
    }
}
impl Drop for Suspension {
    fn drop(&mut self) {
        if self.owned {
            let _ = unsafe { ResumeThread(self.thread) };
        }
    }
}
#[repr(align(16))]
struct Aligned(CONTEXT);
fn capture(req: &Request, hz: i64, after_resume: impl FnOnce(i64)) -> (Vec<(String, u64)>, bool, bool, bool, i64, i64) {
    let thread = HANDLE(req.thread.as_raw_handle());
    let mut context = Aligned(CONTEXT::default());
    context.0.ContextFlags = CONTEXT_FULL_AMD64;
    let mut stack = vec![0u8; 64 * 1024];
    let process = unsafe { GetCurrentProcess() };
    let stack_begin = tick();
    if !active()
        || !in_window(req.enter, stack_begin, hz)
        || unsafe {
            GetProcessIdOfThread(thread) != GetCurrentProcessId() || GetThreadId(thread) != req.tid
        }
    {
        return (vec![], false, false, false, stack_begin, tick());
    }
    let prev = unsafe { SuspendThread(thread) };
    if prev == u32::MAX {
        return (vec![], false, false, false, stack_begin, tick());
    }
    let mut hold = Suspension {
        thread,
        owned: true,
    };
    let mut read = 0usize;
    let ok = prev == 0 && active() && unsafe { raw_context(thread, &mut context.0).as_bool() } && {
        let sp = context.0.Rsp as usize;
        let len = req.high.saturating_sub(sp).min(stack.len());
        sp >= req.low
            && len >= 8
            && unsafe {
                raw_read(process, sp as _, stack.as_mut_ptr().cast(), len, &mut read).as_bool()
                    && read == len
            }
    };
    let mut resumed = hold.resume();
    if !resumed && hold.owned {
        resumed = hold.resume();
    }
    if !resumed {
        // Never over-resume someone else's count. If our immediate retry also
        // failed, the original bounded private supervisor must drain its Job.
        // Do not unwind Rust locals, allocate, publish, open DLLs or touch disk.
        loop {
            unsafe {
                Sleep(u32::MAX);
            }
        }
    }
    drop(hold);
    let end = tick();
    let phase = active() && in_window(req.enter, end, hz);
    let frames = if ok && resumed && phase {
        // WCT may take hundreds of milliseconds. Start it independently only
        // after a valid, resumed sample; do not block the original stack receipt.
        after_resume(end);
        walk::unwind(thread, &mut context.0, &stack[..read])
    } else {
        vec![]
    };
    for b in &mut stack[..read.min(64 * 1024)] {
        unsafe { std::ptr::write_volatile(b, 0) }
    }
    (frames, ok, resumed, phase, stack_begin, end)
}
#[derive(Clone, Copy)]
enum Proof { Stack, Wct }
fn publish(dir: &Path, proof: Proof, data: &str) {
    if data.len() > 8192 || !super::focus_trace::private_stage(dir) {
        return;
    }
    let (tmp, final_name) = match proof {
        Proof::Stack => ("focus-wait.qpc.tmp", "focus-wait.qpc"),
        Proof::Wct => ("focus-wct.qpc.tmp", "focus-wct.qpc"),
    };
    let path = dir.join(tmp);
    let out = dir.join(final_name);
    let Ok(mut f) = OpenOptions::new()
        .write(true)
        .create_new(true)
        .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0)
        .open(&path)
    else {
        return;
    };
    if f.write_all(data.as_bytes()).is_err() || f.sync_all().is_err() {
        return;
    }
    drop(f);
    fn wide(p: &PathBuf) -> Vec<u16> {
        p.as_os_str().encode_wide().chain(Some(0)).collect()
    }
    let (from, to) = (wide(&path), wide(&out));
    let _ = unsafe { MoveFileW(PCWSTR(from.as_ptr()), PCWSTR(to.as_ptr())) };
}
fn wct_envelope(enter: i64, resumed: i64, begin: i64, end: i64, hz: i64, still_active: bool) -> bool {
    in_window(enter, resumed, hz) && resumed <= begin && in_window(enter, begin, hz)
        && end >= begin && still_active
}
fn after_stack(req: &Request, dir: &Path, hz: i64, resumed: i64) {
    use std::fmt::Write as _;
    let handle = HANDLE(req.thread.as_raw_handle());
    // Retaining the owned thread handle until scoped worker join prevents reuse.
    if unsafe { GetProcessIdOfThread(handle) != GetCurrentProcessId() || GetThreadId(handle) != req.tid } {
        return;
    }
    let begin = tick();
    if resumed > begin || !in_window(req.enter, begin, hz) || !active() { return; }
    let w = local_chain(req.tid);
    let end = tick();
    // Single-shot epoch cannot re-arm: if it is closed the WCT OS answer
    // may still be recorded, but is never attributed to the activation wait.
    let phase = wct_envelope(req.enter, resumed, begin, end, hz, active());
    let mut s = format!("begin v=2 hz={hz} activate={} enter={}\nwct begin={begin} end={end} phase_ok={} ok={} error={} cycle={}\n",
        req.activate, req.enter, phase as u8, w.ok as u8, w.error, w.cycle as u8);
    for (i, (ty, st)) in w.nodes.iter().enumerate() { let _ = writeln!(s, "node {i} {ty} {st}"); }
    let _ = writeln!(s, "end valid={}", (w.ok && phase) as u8);
    publish(dir, Proof::Wct, &s);
}
fn run(req: Request, dir: &Path, hz: i64) {
    use std::fmt::Write as _;
    let delay = 300_000_000i128
        - (i128::from(tick()) - i128::from(req.enter)) * 1_000_000_000 / i128::from(hz);
    if delay > 0 { std::thread::sleep(Duration::from_nanos(delay.min(300_000_000) as u64)); }
    std::thread::scope(|scope| {
        let req = &req;
        let (frames, ok, resumed, phase, begin, end) = capture(req, hz, |stack_end| {
            // Both workers read only private owned state. No WCT worker, loader,
            // filesystem or DbgHelp work can begin before the UI thread was resumed.
            let _ = std::thread::Builder::new().name("coop-private-wct".into())
                .spawn_scoped(scope, move || after_stack(req, dir, hz, stack_end));
        });
        let valid = ok && resumed && phase && begin <= end
            && frames.iter().any(|(m, _)| m != "unknown");
        let mut s = format!("begin v=2 hz={hz} activate={} enter={}\nsample begin={begin} end={end} phase_ok={} context_ok={} resumed={}\n",
            req.activate, req.enter, phase as u8, ok as u8, resumed as u8);
        for (i, (m, rva)) in frames.iter().enumerate() { let _ = writeln!(s, "frame {i} {m} {rva:#x}"); }
        let _ = writeln!(s, "end valid={}", valid as u8);
        // Publish independently: no join, WCT-result dependency or phase recheck
        // that could discard a real, timely earlier stack as the window closes.
        publish(dir, Proof::Stack, &s);
    });
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_canonical_private_desktop_shape_arms() {
        let f = |s: &str| private_desktop_name(&s.encode_utf16().collect::<Vec<_>>());
        assert!(f("CoopSoak-{89ABCDEF-0123-4567-8ABC-0123456789AB}"));
        assert!(!f("Default"));
        assert!(!f("CoopSoak-{89ABCDEFG0123-4567-8ABC-0123456789AB}"));
        assert!(!f("CoopSoak-{89ABCDEF-0123-4567-8ABC-0123456789AB}extra"));
    }
    #[test]
    fn stall_window_is_inclusive_and_not_wall_clock() {
        assert!(in_window(1000, 1250, 1000));
        assert!(in_window(1000, 1400, 1000));
        assert!(!in_window(1000, 1249, 1000));
        assert!(!in_window(1000, 1401, 1000));
        assert!(!in_window(1000, 950, 1000));
        assert!(!in_window(1000, 1000, 0));
    }
    #[test]
    fn slow_wct_cannot_consume_the_stack_window_or_survive_epoch_close() {
        assert!(wct_envelope(1000,1300,1301,1540,1000,true));
        assert!(!wct_envelope(1000,1300,1301,1540,1000,false));
        assert!(!wct_envelope(1000,1300,1299,1540,1000,true));
        assert!(!wct_envelope(1000,1300,1401,1540,1000,true));
        assert!(!wct_envelope(1000,1300,1301,1299,1000,true));
    }
    #[test]
    fn wct_names_are_fixed_metadata_only() {
        assert_eq!(class(WctSendMessageType), "SendMessage");
        assert_eq!(class(WctAlpcType), "ALPC");
        assert_eq!(status(WctStatusBlocked), "Blocked");
        assert_eq!(class(WCT_OBJECT_TYPE(-5)), "unknown");
    }
}
