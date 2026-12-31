// Purpose: Settle search edits at a real Windows message-pump input boundary.
// Entry: defer, before_message, dispatch_scope, after_message.
// Scope: The ordinary UI queue; no keyboard hooks, injected input or message removal.
// Ownership: At most one pending callback for the HWND of the normal text dispatch.
// Thread: UI thread only; settle outside the GPUI update and without a TLS borrow.
// Failure: Non-text, unrelated or empty queue boundaries settle immediately.
use raw_window_handle::{HasWindowHandle, RawWindowHandle};
use std::{cell::{Cell, RefCell}, rc::Rc};
use windows::Win32::{Foundation::HWND, UI::{Input::KeyboardAndMouse::*, WindowsAndMessaging::*}};

// Diagnostics are enabled only for the private WU02 result point. A bounded
// UI-thread buffer holds labels/generations (never input, HWNDs or raw keys).
// The writer is initialized before input and receives one batch after hide.
use std::{
    fs::OpenOptions, io::{BufWriter, Write}, os::windows::fs::OpenOptionsExt,
    path::Path, sync::{OnceLock, mpsc::{sync_channel, SyncSender}},
};
use windows::Win32::{
    Foundation::{GetLastError, SetLastError},
    Storage::FileSystem::FILE_FLAG_OPEN_REPARSE_POINT,
    System::Performance::{QueryPerformanceCounter, QueryPerformanceFrequency},
};

const TRACE_CAP: usize = 512;
const DIAGNOSTIC_CAP: usize = 48;
#[derive(Clone, Copy)]
struct TraceSample { qpc: i64, label: &'static str, generation: u64, height: i64 }
const EMPTY_SAMPLE: TraceSample = TraceSample { qpc: 0, label: "", generation: 0, height: 0 };
struct TraceBuffer { samples: [TraceSample; TRACE_CAP], count: usize }
impl TraceBuffer {
    const fn new() -> Self { Self { samples: [EMPTY_SAMPLE; TRACE_CAP], count: 0 } }
    fn push(&mut self, sample: TraceSample) {
        self.samples[self.count % TRACE_CAP] = sample;
        self.count = self.count.saturating_add(1);
    }
    fn write(&self, mut writer: impl Write, hz: i64) -> std::io::Result<()> {
        let overflow = self.count.saturating_sub(TRACE_CAP);
        writeln!(writer, "begin hz={hz} overflow={overflow}")?;
        for i in overflow..self.count {
            let s = self.samples[i % TRACE_CAP];
            writeln!(writer, "{} {} {} {}", s.qpc, s.label, s.generation, s.height)?;
        }
        writeln!(writer, "end")?;
        writer.flush()
    }
}
struct TraceState {
    owner: usize, started: bool, finished: bool, buffer: TraceBuffer,
    diagnostic_count: usize, first_draw: bool,
}
thread_local! {
    static TRACE: RefCell<TraceState> = const { RefCell::new(TraceState {
        owner: 0, started: false, finished: false, buffer: TraceBuffer::new(),
        diagnostic_count: 0, first_draw: false,
    }) };
}
static TRACE_OUT: OnceLock<SyncSender<Box<TraceBuffer>>> = OnceLock::new();

pub fn enable_private_search_probe(window: &impl HasWindowHandle, data_dir: &Path) {
    if std::env::var("COOP_WU02_SEARCH_PROBE").as_deref() != Ok("1") || TRACE_OUT.get().is_some() {
        return;
    }
    let Some(dir) = data_dir.parent() else { return; };
    if !crate::focus_trace::private_stage(dir) { return; }
    let Ok(handle) = window.window_handle() else { return; };
    let RawWindowHandle::Win32(handle) = handle.as_raw() else { return; };
    let owner = handle.hwnd.get() as usize;
    let mut hz = 0;
    if unsafe { QueryPerformanceFrequency(&mut hz) }.is_err() || hz <= 0 { return; }
    let Ok(file) = OpenOptions::new().write(true).create_new(true)
        .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0).open(dir.join("search-input.qpc")) else { return; };
    let (tx, rx) = sync_channel::<Box<TraceBuffer>>(1);
    if std::thread::Builder::new().name("coop-search-trace".into()).spawn(move || {
        if let Ok(buffer) = rx.recv() { let _ = buffer.write(BufWriter::new(file), hz); }
    }).is_err() { return; }
    if TRACE_OUT.set(tx).is_ok() { TRACE.with_borrow_mut(|t| t.owner = owner); }
}

fn record(owner: Option<usize>, start: bool, label: &'static str, generation: u64, height: i64) {
    if TRACE_OUT.get().is_none() { return; }
    TRACE.with_borrow_mut(|t| {
        if t.finished || t.owner == 0 || owner.is_some_and(|value| value != t.owner) { return; }
        t.started |= start;
        if !t.started { return; }
        let previous = unsafe { GetLastError() };
        let mut qpc = 0;
        let ok = unsafe { QueryPerformanceCounter(&mut qpc) }.is_ok();
        unsafe { SetLastError(previous); }
        if ok { t.buffer.push(TraceSample { qpc, label, generation, height }); }
    });
}

// Additional C17 categories are diagnosis only and cannot influence settling.
// The fixed budget keeps a lengthy unrelated pump from flooding the trace.
fn reserve_diagnostic(t: &mut TraceState, count: usize) -> bool {
    if t.finished || !t.started || t.owner == 0 || t.diagnostic_count + count > DIAGNOSTIC_CAP {
        return false;
    }
    t.diagnostic_count += count;
    true
}

fn diagnostic(label: &'static str) {
    if TRACE_OUT.get().is_some() &&
        TRACE.with_borrow_mut(|t| reserve_diagnostic(t, 1)) {
        record(None, false, label, 0, 0);
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum BoundaryClass { ExactWake, ExactFrame, Other }

fn classify_boundary(msg: &MSG, platform: usize, validation: usize, tracked: bool) -> BoundaryClass {
    // Do not even retain a raw message number or a handle. The platform
    // HWND/token and the frame target's existing registration are comparisons.
    if target(msg) == 0 || validation == 0 || msg.wParam.0 != validation || msg.lParam.0 != 0 {
        return BoundaryClass::Other;
    }
    if target(msg) == platform && msg.message == crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD {
        BoundaryClass::ExactWake
    } else if tracked && target(msg) != platform && msg.message == crate::WM_GPUI_FRAME_READY {
        BoundaryClass::ExactFrame
    } else {
        BoundaryClass::Other
    }
}

fn diagnose_boundary(owner: usize, msg: &MSG, command_modified: bool,
                     platform: HWND, validation: usize, frame: bool) {
    if TRACE_OUT.get().is_none() || continues(owner, msg, command_modified) { return; }
    let label = match classify_boundary(msg, platform.0 as usize, validation, frame) {
        BoundaryClass::ExactWake => "boundary-exact-wake",
        BoundaryClass::ExactFrame => "boundary-exact-frame",
        BoundaryClass::Other => "boundary-other",
    };
    diagnostic(label);
}

pub(crate) struct WakeTrace { active: bool, work: bool, nested: bool }
impl WakeTrace {
    pub(crate) fn work(&mut self) { self.work = true; }
    pub(crate) fn nested(&mut self) { self.nested = true; }
}
impl Drop for WakeTrace {
    fn drop(&mut self) {
        if self.active {
            let label = if self.nested { "wake-nested-pump" }
                else if self.work { "wake-work" } else { "wake-empty" };
            record(None, false, label, 0, 0);
        }
    }
}
pub(crate) fn trace_wake() -> WakeTrace {
    let active = TRACE_OUT.get().is_some() &&
        TRACE.with_borrow_mut(|t| reserve_diagnostic(t, 2));
    if active { record(None, false, "wake-begin", 0, 0); }
    WakeTrace { active, work: false, nested: false }
}

pub(crate) fn trace_frame_ready(hwnd: HWND, visible: bool) {
    if TRACE_OUT.get().is_none() { return; }
    let owner = TRACE.with_borrow(|t| t.owner == hwnd.0 as usize);
    diagnostic(match (owner, visible) {
        (true, true) => "frame-target-draw-attempt",
        (true, false) => "frame-target-no-render",
        (false, true) => "frame-owned-draw-attempt",
        (false, false) => "frame-owned-no-render",
    });
}

pub(crate) struct DrawTrace(bool);
impl Drop for DrawTrace {
    fn drop(&mut self) {
        if self.0 { record(None, false, "target-draw-end", 0, 0); }
    }
}
pub(crate) fn trace_first_draw(hwnd: HWND) -> DrawTrace {
    let active = TRACE_OUT.get().is_some() && TRACE.with_borrow_mut(|t| {
        if t.owner != hwnd.0 as usize || t.first_draw || !reserve_diagnostic(t, 2) { return false; }
        t.first_draw = true;
        true
    });
    if active { record(None, false, "target-draw-begin", 0, 0); }
    DrawTrace(active)
}

/// Labels are fixed and the generation is the existing query monotonic counter.
pub enum QueryTrace { Edit, Query, Applied, Height, MoveBegin, MoveEnd }
pub fn trace_query(event: QueryTrace, generation: u64, height: i64) {
    let (start, label) = match event {
        QueryTrace::Edit => (true, "edit"),
        QueryTrace::Query => (false, "query"),
        QueryTrace::Applied => (false, "applied"),
        QueryTrace::Height => (false, "height-request"),
        QueryTrace::MoveBegin => (false, "origin-move-begin"),
        QueryTrace::MoveEnd => (false, "origin-move-end"),
    };
    record(None, start, label, generation, height);
}

pub(crate) fn trace_native_resize(hwnd: HWND, begin: bool) {
    record(Some(hwnd.0 as usize), false,
        if begin { "native-resize-begin" } else { "native-resize-end" }, 0, 0);
}

pub fn finish_private_search_probe() {
    let Some(out) = TRACE_OUT.get() else { return; };
    record(None, false, "dismiss", 0, 0);
    let batch = TRACE.with_borrow_mut(|t| {
        if t.finished || !t.started { return None; }
        t.finished = true;
        Some(Box::new(std::mem::replace(&mut t.buffer, TraceBuffer::new())))
    });
    if let Some(buffer) = batch { let _ = out.try_send(buffer); }
}

type Commit = Box<dyn FnOnce()>;
struct Pending { target: usize, revision: u64, commit: Commit, wakes: u8 }
const MAX_BRIDGED_WAKES: u8 = 32;

// An optional placement is consumed synchronously by the GPUI resize call,
// then placed when the App update releases its borrow. Never borrow App in WM_SIZE.
// Stored on the native window instance, never in an HWND-keyed registry.
// A previous foreground runnable cannot overwrite a newer synchronous size.
#[derive(Default)]
pub(crate) struct PlacementRevision(Cell<u64>);
impl PlacementRevision {
    pub(crate) fn issue(&self) -> u64 {
        let next = self.0.get().checked_add(1).expect("search placement revision exhausted");
        self.0.set(next);
        next
    }
    pub(crate) fn is_current(&self, revision: u64) -> bool {
        self.0.get() == revision
    }
}

#[derive(Clone)]
pub(crate) struct SearchPlacement {
    pub(crate) x: i32, pub(crate) y: i32, pub(crate) target_scale: f32,
    pub(crate) initial_guard: Option<Rc<dyn Fn() -> bool>>,
}
thread_local! {
    static PLACEMENT: RefCell<Option<(usize, SearchPlacement)>> = const { RefCell::new(None) };
}
struct RestorePlacement(Option<(usize, SearchPlacement)>);
impl Drop for RestorePlacement {
    fn drop(&mut self) { PLACEMENT.set(self.0.take()); }
}
pub(crate) fn search_placement(hwnd: HWND) -> Option<SearchPlacement> {
    PLACEMENT.with_borrow(|slot| slot.as_ref().filter(|(owner, _)| *owner == hwnd.0 as usize)
        .map(|(_, p)| p.clone()))
}
// Resolve only the HWND borrowed from this GPUI Window on this UI thread.
// Never cache the raw value or enumerate desktop windows by localized caption.
fn verified_search_owner(observed: (u32, u32), expected: (u32, u32)) -> bool {
    observed.0 != 0 && observed.1 != 0 && observed == expected
}

pub fn with_search_hwnd<T>(window: &impl HasWindowHandle, f: impl FnOnce(isize) -> T) -> Option<T> {
    use windows::Win32::System::Threading::GetCurrentThreadId;
    let handle = window.window_handle().ok()?;
    let RawWindowHandle::Win32(handle) = handle.as_raw() else { return None; };
    let raw = handle.hwnd.get();
    let mut pid = 0;
    let tid = unsafe { GetWindowThreadProcessId(HWND(raw as _), Some(&mut pid)) };
    verified_search_owner((pid, tid), (std::process::id(), unsafe { GetCurrentThreadId() }))
        .then(|| f(raw))
}

pub fn place_search(window: &mut gpui::Window, x: i32, y: i32, target_scale: f32,
                    size: gpui::Size<gpui::Pixels>, initial_guard: Option<Rc<dyn Fn() -> bool>>) {
    if let Some(id) = HasWindowHandle::window_handle(window).ok().and_then(|handle| match handle.as_raw() {
        RawWindowHandle::Win32(handle) => Some(handle.hwnd.get() as usize),
        _ => None,
    }) {
        let p = SearchPlacement { x, y, target_scale, initial_guard };
        let _scope = RestorePlacement(PLACEMENT.replace(Some((id, p))));
        window.resize(size);
    } else {
        window.resize(size);
    }
}

#[derive(Clone, Copy)]
struct MessageContext { depth: usize, owner: usize, message: u32 }
impl MessageContext {
    const NONE: Self = Self { depth: 0, owner: 0, message: 0 };
}

thread_local! {
    static TEXT_TARGET: Cell<usize> = const { Cell::new(0) };
    static MESSAGE: Cell<MessageContext> = const { Cell::new(MessageContext::NONE) };
    static REVISION: Cell<u64> = const { Cell::new(0) };
    static PENDING: RefCell<Option<Pending>> = const { RefCell::new(None) };
}

fn target(msg: &MSG) -> usize { msg.hwnd.0 as usize }

fn printable_unit(unit: usize) -> bool {
    matches!(unit, 0xD800..=0xDFFF)
        || u32::try_from(unit).ok().and_then(char::from_u32)
            .is_some_and(|c| unit <= 0xFFFF && !c.is_control())
}

fn character_key(key: usize) -> bool {
    // Space has its own search preview command. Never classify it as a
    // continuation keydown; a real printable WM_CHAR still qualifies.
    key == VK_PACKET.0 as usize
        || matches!(key, 0x30..=0x39 | 0x41..=0x5A | 0x60..=0x6F | 0xBA..=0xC0 | 0xDB..=0xDF | 0xE2)
}

fn modified() -> bool {
    [VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN]
        .into_iter().any(|key| unsafe { GetKeyState(i32::from(key.0)) < 0 })
}

fn text_dispatch(msg: &MSG, command_modified: bool) -> bool {
    !command_modified && target(msg) != 0 && msg.message == WM_CHAR
        && msg.lParam.0 & (1 << 29) == 0 && printable_unit(msg.wParam.0)
}

fn continues(owner: usize, msg: &MSG, command_modified: bool) -> bool {
    owner != 0 && target(msg) == owner && !command_modified && msg.lParam.0 & (1 << 29) == 0
        && (text_dispatch(msg, false)
            || matches!(msg.message, WM_KEYDOWN | WM_KEYUP) && character_key(msg.wParam.0))
}

fn pending_target() -> Option<usize> {
    PENDING.with_borrow(|p| p.as_ref().map(|p| p.target))
}

fn settle() {
    // Update GPUI only after dropping the TLS borrow. The callback can
    // synchronously query or update the native window.
    if let Some(pending) = PENDING.with_borrow_mut(Option::take) {
        record(Some(pending.target), false, "settle-commit", 0, 0);
        with_result_placement(pending.target, pending.commit);
    }
}

// An update can synchronously request more than one height. Stage its last
// native operation until the App/window update is back on the outer pump.
// A nested, foreign or hidden resize must never steal another HWND's slot.
struct ResultPlacement { owner: usize, apply: Option<Commit> }
thread_local! {
    static RESULT_PLACEMENT: RefCell<Option<ResultPlacement>> = const { RefCell::new(None) };
}
struct RestoreResult(Option<ResultPlacement>);
impl Drop for RestoreResult {
    fn drop(&mut self) { RESULT_PLACEMENT.set(self.0.take()); }
}
fn with_result_placement(owner: usize, update: impl FnOnce()) {
    let scope = RestoreResult(RESULT_PLACEMENT.replace(Some(ResultPlacement { owner, apply: None })));
    update();
    let apply = RESULT_PLACEMENT.with_borrow_mut(|slot| slot.as_mut().and_then(|p| p.apply.take()));
    // Restore the enclosing state before user32 can re-enter the WndProc.
    drop(scope);
    if let Some(apply) = apply { apply(); }
}
pub(crate) fn capture_result_placement<F: FnOnce() + 'static>(hwnd: HWND, apply: F) -> Result<(), F> {
    RESULT_PLACEMENT.with_borrow_mut(|slot| {
        if let Some(p) = slot.as_mut().filter(|p| p.owner == hwnd.0 as usize) {
            p.apply = Some(Box::new(apply));
            Ok(())
        } else { Err(apply) }
    })
}

fn settle_at_boundary(next: Option<&MSG>, command_modified: bool) {
    if TRACE_OUT.get().is_some() {
        if let Some(owner) = pending_target() {
            let reason = match next {
                None => "settle-queue-empty",
                Some(msg) if target(msg) != owner => "settle-other-window",
                Some(msg) if command_modified || msg.lParam.0 & (1 << 29) != 0 => "settle-modified",
                Some(msg) if continues(owner, msg, false) && msg.message == WM_CHAR => "continue-text",
                Some(msg) if continues(owner, msg, false) => "continue-key-edge",
                Some(_) => "settle-nontext",
            };
            record(Some(owner), false, reason, 0, 0);
        }
    }
    if pending_target().is_some_and(|owner|
        next.is_none_or(|msg| !continues(owner, msg, command_modified))) {
        settle();
    }
}

// Only the query ticket may cross an authenticated platform wake. The wake
// itself remains in the ordinary pump and every runnable is executed normally.
// A filtered peek may deliver synchronous sent messages; hold no borrow and
// recheck the target, modifiers and focus after the last peek.
fn owner_continuation_ready(owner: usize) -> bool {
    let hwnd = HWND(owner as _);
    unsafe {
        GetFocus() == hwnd && GetForegroundWindow() == hwnd && IsWindowVisible(hwnd).as_bool()
            && !IsIconic(hwnd).as_bool() && !modified() && GetKeyState(i32::from(VK_SHIFT.0)) >= 0
    }
}

// The dispatcher can run focus/visibility work. A stale owner HWND in the
// next queued character does not keep a bridged ticket valid.
fn settle_if_bridged_owner_invalid(valid: impl FnOnce(usize) -> bool) -> bool {
    let owner = PENDING.with_borrow(|p| p.as_ref().filter(|p| p.wakes > 0).map(|p| p.target));
    if let Some(owner) = owner.filter(|&owner| !valid(owner)) {
        record(Some(owner), false, "settle-wake-owner-changed", 0, 0);
        settle();
        return true;
    }
    false
}

fn registered_frame(msg: &MSG, validation: usize, tracked: impl FnOnce(HWND) -> bool) -> bool {
    msg.message == crate::WM_GPUI_FRAME_READY && msg.wParam.0 == validation
        && validation != 0 && msg.lParam.0 == 0 && tracked(msg.hwnd)
}

fn bridge_head(owner: usize, head: &MSG, platform: usize, validation: usize, tracked: bool) -> bool {
    match classify_boundary(head, platform, validation, tracked) {
        BoundaryClass::ExactWake => true,
        BoundaryClass::ExactFrame => target(head) == owner,
        BoundaryClass::Other => false,
    }
}

fn wake_has_continuation(owner: usize) -> bool {
    if !owner_continuation_ready(owner) {
        record(Some(owner), false, "bridge-reject-before-context", 0, 0);
        return false;
    }
    // HWND-unfiltered keyboard range: the next keyboard message in the
    // thread must itself belong to the focused owner. Never hop over a key
    // belonging to someone else, and never remove, dispatch or reorder it.
    let mut key = MSG::default();
    if !unsafe { PeekMessageW(&mut key, None, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE | PM_NOYIELD) }.as_bool() {
        record(Some(owner), false, "bridge-reject-no-key", 0, 0);
        return false;
    }
    if !continues(owner, &key, false) {
        record(Some(owner), false, "bridge-reject-key-class", 0, 0);
        return false;
    }
    let valid = owner_continuation_ready(owner);
    if !valid { record(Some(owner), false, "bridge-reject-after-context", 0, 0); }
    valid
}

// These fixed rejection labels are diagnostics only: never record an HWND or raw key.
fn bridge_ticket(owner: usize, pending: Option<(usize, u64, u8)>) -> Result<u64, &'static str> {
    match pending {
        None => Err("bridge-reject-no-ticket"),
        Some((target, _, _)) if owner != target => Err("bridge-reject-owner"),
        Some((_, _, wakes)) if wakes >= MAX_BRIDGED_WAKES => Err("bridge-reject-cap"),
        Some((_, revision, _)) => Ok(revision),
    }
}

fn bridge_wake(owner: usize, msg: &MSG, platform: HWND, validation: usize,
               tracked: bool, removed: bool, has_continuation: impl FnOnce() -> bool) -> bool {
    if !bridge_head(owner, msg, platform.0 as usize, validation, tracked) { return false; }
    let revision = PENDING.with_borrow(|p| bridge_ticket(owner,
        p.as_ref().map(|p| (p.target, p.revision, p.wakes))));
    let revision = match revision {
        Ok(revision) => revision,
        Err(label) => { diagnostic(label); return false; }
    };
    if !has_continuation() { return false; }
    // Peek may dispatch synchronous sent messages, even under PM_NOREMOVE.
    // A different ticket for the same HWND must not inherit the lookahead.
    let accepted = PENDING.with_borrow_mut(|p| {
        let Some(p) = p.as_mut().filter(|p| p.target == owner && p.revision == revision
                && p.wakes < MAX_BRIDGED_WAKES) else { return false; };
        if removed { p.wakes += 1; }
        true
    });
    if !accepted { diagnostic("bridge-reject-replaced"); }
    accepted
}

// A dispatcher timeout runs an upstream nested paint/input pump that does not
// use before_message. Resolve the ordinary query before entering that pump.
pub(crate) fn settle_before_nested_pump() { settle(); }

pub(crate) fn before_message(msg: &MSG, platform: HWND, validation: usize, tracked: impl FnOnce(HWND) -> bool) {
    if settle_if_bridged_owner_invalid(owner_continuation_ready) { return; }
    if let Some(owner) = pending_target() {
        let command_modified = modified();
        let frame = registered_frame(msg, validation, tracked);
        diagnose_boundary(owner, msg, command_modified, platform, validation, frame);
        if !command_modified && bridge_wake(owner, msg, platform, validation, frame, true,
                || wake_has_continuation(owner)) {
            record(Some(owner), false, if frame { "continue-validated-frame" } else { "continue-validated-wake" }, 0, 0);
            return;
        }
        settle_at_boundary(Some(msg), command_modified);
    }
}

pub(crate) struct DispatchScope(usize);
impl Drop for DispatchScope {
    fn drop(&mut self) { TEXT_TARGET.with(|target| target.set(self.0)); }
}

pub(crate) fn dispatch_scope(msg: &MSG) -> DispatchScope {
    let owner = if text_dispatch(msg, modified()) { target(msg) } else { 0 };
    if owner != 0 { record(Some(owner), true, "dispatch-text", 0, 0); }
    DispatchScope(TEXT_TARGET.with(|target| target.replace(owner)))
}

// This guard belongs to the real GPUI WndProc entry, not an input callback.
// A same-thread SendMessage or modal nested dispatch can otherwise inherit the
// top-level WM_CHAR hint even though InSendMessageEx reports ISMEX_NOSEND.
pub(crate) struct MessageScope(MessageContext);
impl Drop for MessageScope {
    fn drop(&mut self) { MESSAGE.with(|context| context.set(self.0)); }
}

pub(crate) fn message_scope(hwnd: HWND, message: u32) -> MessageScope {
    MESSAGE.with(|context| {
        let old = context.get();
        context.set(MessageContext {
            depth: old.depth.saturating_add(1), owner: hwnd.0 as usize, message,
        });
        MessageScope(old)
    })
}

fn direct_text(owner: usize) -> bool {
    owner != 0 && owner == TEXT_TARGET.get() && MESSAGE.with(|context| {
        let current = context.get();
        current.depth == 1 && current.owner == owner && current.message == WM_CHAR
    })
}

/// Replace only the callback for the exact currently dispatched own HWND.
/// The callback captures a generation ticket, not any queued input.
pub fn defer(window: &impl HasWindowHandle, commit: impl FnOnce() + 'static) -> bool {
    let Ok(handle) = window.window_handle() else { return false; };
    let RawWindowHandle::Win32(handle) = handle.as_raw() else { return false; };
    let owner = handle.hwnd.get() as usize;
    if !direct_text(owner) {
        if TRACE_OUT.get().is_some() {
            let reason = if TEXT_TARGET.get() == 0 { "defer-no-outer-text" } else {
                "defer-not-direct"
            };
            record(Some(owner), false, reason, 0, 0);
        }
        return false;
    }
    if unsafe { InSendMessageEx(None) } != ISMEX_NOSEND {
        record(Some(owner), false, "defer-sent", 0, 0);
        return false;
    }
    let accepted = register(owner, commit);
    record(Some(owner), false, if accepted { "defer-registered" } else { "defer-other-owner" }, 0, 0);
    accepted
}

fn register(owner: usize, commit: impl FnOnce() + 'static) -> bool {
    PENDING.with_borrow_mut(|pending| {
        if pending.as_ref().is_some_and(|p| p.target != owner) { return false; }
        let wakes = pending.as_ref().map_or(0, |p| p.wakes);
        let revision = REVISION.get().wrapping_add(1);
        REVISION.set(revision);
        *pending = Some(Pending { target: owner, revision, commit: Box::new(commit), wakes });
        true
    })
}

pub(crate) fn after_message(platform: HWND, validation: usize, tracked: impl FnOnce(HWND) -> bool) {
    if pending_target().is_none() { return; }
    let mut next = MSG::default();
    // Only here, well outside DispatchMessage/GPUI borrowing. Peek can
    // deliver synchronous sent messages. Do not filter or remove a message:
    // if Windows has a different next event it is a real batch boundary.
    let queued = unsafe { PeekMessageW(&mut next, None, 0, 0, PM_NOREMOVE | PM_NOYIELD) }.as_bool();
    if settle_if_bridged_owner_invalid(owner_continuation_ready) { return; }
    let command_modified = modified();
    let frame = queued && registered_frame(&next, validation, tracked);
    if queued && TRACE_OUT.get().is_some() {
        if let Some(owner) = pending_target() {
            diagnose_boundary(owner, &next, command_modified, platform, validation, frame);
        }
    }
    if queued && !command_modified && pending_target().is_some_and(|owner|
        bridge_wake(owner, &next, platform, validation, frame, false, || wake_has_continuation(owner))) {
        return;
    }
    settle_at_boundary(queued.then_some(&next), command_modified);
}

pub(crate) fn discard() { PENDING.with_borrow_mut(|p| { p.take(); }); }

#[cfg(test)]
mod tests {
    use super::*;
    use windows::Win32::Foundation::{HWND, WPARAM};

    #[test]
    fn c22_search_window_identity_rejects_foreign_thread_process_and_failed_query() {
        let expected = (17, 42);
        for (pid, tid) in [(17, 41), (16, 42), (0, 42), (17, 0), (0, 0)] {
            assert!(!verified_search_owner((pid, tid), expected));
        }
        assert!(!verified_search_owner((0, 0), (0, 0)));
        assert!(verified_search_owner(expected, expected));
    }

    fn msg(owner: usize, message: u32, key: usize) -> MSG {
        MSG { hwnd: HWND(owner as _), message, wParam: WPARAM(key), ..Default::default() }
    }

    #[test]
    fn only_direct_window_proc_can_inherit_normal_character_dispatch() {
        // A pure scope test: neither the fake HWND nor the messages are sent
        // to the OS, and no input state is inspected.
        let owner = 37usize;
        let other = 44usize;
        let _outer = DispatchScope(TEXT_TARGET.with(|slot| slot.replace(owner)));
        assert!(!direct_text(owner), "outside actual WndProc");
        {
            let _actual = message_scope(HWND(owner as _), WM_CHAR);
            assert!(direct_text(owner));
            assert!(!direct_text(other));
            for (hwnd, message) in [(owner, WM_CHAR), (owner, WM_IME_COMPOSITION),
                                    (other, WM_CHAR)] {
                let _nested = message_scope(HWND(hwnd as _), message);
                assert!(!direct_text(owner), "nested procedure cannot inherit the hint");
                assert!(!direct_text(other));
            }
            assert!(direct_text(owner), "nesting restores outer direct scope");
        }
        let _unrelated = message_scope(HWND(owner as _), WM_KEYDOWN);
        assert!(!direct_text(owner), "different native message cannot inherit the hint");
    }

    #[test]
    fn diagnostic_classifies_exact_wake_and_frame_envelopes_only() {
        use BoundaryClass::*;
        use windows::Win32::Foundation::LPARAM;
        let platform = 33;
        let nonce = 4567;
        let wake = msg(platform, crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD, nonce);
        let frame = msg(44, crate::WM_GPUI_FRAME_READY, nonce);
        assert_eq!(classify_boundary(&wake, platform, nonce, false), ExactWake);
        assert_eq!(classify_boundary(&frame, platform, nonce, true), ExactFrame);
        assert_eq!(classify_boundary(&frame, platform, nonce, false), Other);
        assert_eq!(classify_boundary(&wake, platform, nonce+1, false), Other);
        assert_eq!(classify_boundary(&msg(44, wake.message, nonce), platform, nonce, true), Other);
        assert_eq!(classify_boundary(&msg(platform, frame.message, nonce), platform, nonce, true), Other);
        assert_eq!(classify_boundary(&msg(0, wake.message, nonce), platform, nonce, false), Other);
        assert_eq!(classify_boundary(&msg(platform, WM_COMMAND, nonce), platform, nonce, true), Other);
        let mut bad = msg(platform, crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD, nonce);
        bad.lParam = LPARAM(1);
        assert_eq!(classify_boundary(&bad, platform, nonce, false), Other);
        // Diagnostic recognition never makes either event a text continuation.
        assert!(!continues(44, &wake, false));
        assert!(!continues(44, &frame, false));
    }

    #[test]
    fn diagnostic_budget_and_scope_are_bounded() {
        let mut t = TraceState { owner: 77, started: false, finished: false,
            buffer: TraceBuffer::new(), diagnostic_count: 0, first_draw: false };
        assert!(!reserve_diagnostic(&mut t, 1));
        t.started = true;
        for _ in 0..DIAGNOSTIC_CAP/2 { assert!(reserve_diagnostic(&mut t, 2)); }
        assert!(!reserve_diagnostic(&mut t, 1));
        t.diagnostic_count = 0; t.finished = true;
        assert!(!reserve_diagnostic(&mut t, 1));
    }

    #[test]
    fn bridged_ticket_settles_when_dispatcher_changes_real_owner_context() {
        use std::rc::Rc;
        let platform = HWND(33 as _);
        let wake = msg(33, crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD, 4567);
        let char_msg = msg(7, WM_CHAR, b'x'.into());
        let committed = Rc::new(Cell::new(0));
        discard();
        let out = committed.clone();
        assert!(register(7, move || out.set(out.get() + 1)));
        assert!(!settle_if_bridged_owner_invalid(|_| panic!("unbridged ticket")));
        assert!(bridge_wake(7, &wake, platform, 4567, false, true, || true));
        assert!(!settle_if_bridged_owner_invalid(|owner| owner == 7));
        assert!(continues(7, &char_msg, false));
        assert_eq!(committed.get(), 0);
        // Simulate a runnable hiding/defocusing/modifying the target before the
        // next already queued character. Its stale HWND is not sufficient.
        assert!(settle_if_bridged_owner_invalid(|owner| { assert_eq!(owner, 7); false }));
        assert_eq!(committed.get(), 1);
        assert!(pending_target().is_none());
    }

    #[test]
    fn only_exact_platform_wake_and_exact_owner_frame_are_bridge_envelopes() {
        use windows::Win32::Foundation::LPARAM;
        let owner = 7;
        let platform = 33;
        let nonce = 4567;
        let wake = msg(platform, crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD, nonce);
        assert!(bridge_head(owner, &wake, platform, nonce, false));
        assert!(continues(owner, &msg(owner, WM_CHAR, b'x'.into()), false));
        let frame = msg(owner, crate::WM_GPUI_FRAME_READY, nonce);
        assert!(bridge_head(owner, &frame, platform, nonce, true));
        assert!(!bridge_head(owner, &frame, platform, nonce, false));
        assert!(!bridge_head(owner + 1, &frame, platform, nonce, true));
        assert!(!bridge_head(owner, &frame, platform, nonce + 1, true));
        let mut wrong = wake;
        wrong.lParam = LPARAM(1);
        assert!(!bridge_head(owner, &wrong, platform, nonce, true));
        for head in [msg(44, wake.message, nonce), msg(platform, wake.message, nonce + 1),
                     msg(owner, WM_PAINT, 0), msg(owner, WM_KEYDOWN, VK_RETURN.0.into()),
                     msg(44, WM_CHAR, b'x'.into())] {
            assert!(!bridge_head(owner, &head, platform, nonce, true));
        }
    }

    #[test]
    fn mixed_frame_and_wake_dispatches_keep_latest_ticket_and_settle_on_mouse() {
        let out = Rc::new(Cell::new(0));
        let platform = HWND(33 as _);
        discard();
        let mut dispatched = 0;
        for generation in 1..=9 {
            let out = out.clone();
            assert!(register(7, move || out.set(generation)));
            let wake = msg(33, crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD, 4567);
            let frame = msg(7, crate::WM_GPUI_FRAME_READY, 4567);
            for (m, tracked) in [(&wake, false), (&frame, true)] {
                assert!(bridge_wake(7, m, platform, 4567, tracked, true, || true));
                dispatched += 1; // normal dispatcher and rendering are untouched
            }
        }
        let mouse = msg(7, WM_LBUTTONDOWN, 0);
        assert!(!bridge_wake(7, &mouse, platform, 4567, true, true, || panic!("mouse barrier")));
        assert_eq!(out.get(), 0);
        settle_at_boundary(Some(&mouse), false);
        assert_eq!((dispatched, out.get()), (18, 9));
    }


    #[test]
    fn c27_search_bridge_rejections_distinguish_cap_owner_and_reentry_without_raw_data() {
        assert_eq!(bridge_ticket(7, None), Err("bridge-reject-no-ticket"));
        assert_eq!(bridge_ticket(7, Some((8, 4, 0))), Err("bridge-reject-owner"));
        assert_eq!(bridge_ticket(7, Some((7, 4, MAX_BRIDGED_WAKES))), Err("bridge-reject-cap"));
        assert_eq!(bridge_ticket(7, Some((7, 4, MAX_BRIDGED_WAKES - 1))), Ok(4));
        discard();
        assert!(register(7, || {}));
        let wake = msg(33, crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD, 4567);
        assert!(!bridge_wake(7, &wake, HWND(33 as _), 4567, false, true,
            || register(7, || {})), "same HWND does not authenticate a replacement revision");
        discard();
    }

    #[test]
    fn reentrant_peek_cannot_bridge_replaced_ticket() {
        let platform = HWND(33 as _);
        let wake = msg(33, crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD, 4567);
        discard();
        assert!(register(7, || {}));
        assert!(!bridge_wake(7, &wake, platform, 4567, false, true, || register(7, || {})));
        discard();
    }

    #[test]
    fn stale_queued_geometry_cannot_overwrite_latest_synchronous_resize() {
        let revisions = Rc::new(PlacementRevision::default());
        let other_window = PlacementRevision::default();
        let old = revisions.issue();
        let simulated_rect = Rc::new(Cell::new(82));
        let old_resize = {
            let revisions = revisions.clone();
            let rect = simulated_rect.clone();
            move || {
                if revisions.is_current(old) { rect.set(256); }
            }
        };
        with_result_placement(7, || {
            let latest = revisions.issue();
            let revisions = revisions.clone();
            let rect = simulated_rect.clone();
            assert!(capture_result_placement(HWND(7 as _), move || {
                assert!(revisions.is_current(latest));
                rect.set(585);
            }).is_ok());
        });
        assert_eq!(simulated_rect.get(), 585);
        old_resize();
        assert_eq!(simulated_rect.get(), 585);
        let cross_dpi = revisions.issue();
        assert!(revisions.is_current(cross_dpi));
        // WM_DPICHANGED may synchronously request layout under a new ticket.
        let nested = revisions.issue();
        assert!(!revisions.is_current(cross_dpi));
        assert!(revisions.is_current(nested));
        assert_eq!(other_window.issue(), 1);
        assert!(other_window.is_current(1));
        assert!(revisions.is_current(nested));
    }

    #[test]
    fn final_resize_is_synchronous_outside_app_borrow_and_target_local() {
        let events = Rc::new(RefCell::new(Vec::new()));
        with_result_placement(7, || {
            let mut held = events.borrow_mut(); // models App update borrow
            held.push(1);
            assert!(capture_result_placement(HWND(7 as _), || panic!("superseded")).is_ok());
            assert!(capture_result_placement(HWND(8 as _), || {}).is_err());
            let events = events.clone();
            assert!(capture_result_placement(HWND(7 as _), move || {
                assert!(capture_result_placement(HWND(7 as _), || {}).is_err());
                events.borrow_mut().push(3);
            }).is_ok());
            held.push(2);
        });
        assert_eq!(*events.borrow(), [1, 2, 3]);
    }

    #[test]
    fn real_wake_dispatches_are_not_suppressed_when_nine_query_tickets_coalesce() {
        use std::rc::Rc;
        let platform = HWND(33 as _);
        let wake = msg(33, crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD, 4567);
        let out = Rc::new(RefCell::new(Vec::new()));
        let mut dispatched = 0;
        discard();
        for generation in 2..=10 {
            let out = out.clone();
            assert!(register(7, move || out.borrow_mut().push(generation)));
            let continuation = generation < 10;
            if bridge_wake(7, &wake, platform, 4567, false, false, || continuation) {
                assert!(bridge_wake(7, &wake, platform, 4567, false, true, || continuation));
            } else {
                settle_at_boundary(Some(&wake), false);
            }
            dispatched += 1; // the dispatcher owns the wake, never the query batcher
        }
        assert_eq!(dispatched, 9);
        assert_eq!(*out.borrow(), [10]);
        assert!(pending_target().is_none());
    }

    #[test]
    fn only_queued_verified_continuations_bridge_wakes_and_budget_survives_replacement() {
        let platform = HWND(33 as _);
        let wake = msg(33, crate::WM_GPUI_TASK_DISPATCHED_ON_MAIN_THREAD, 4567);
        let invalid = msg(34, wake.message, 4567);
        discard();
        assert!(register(7, || {}));
        assert!(!bridge_wake(7, &invalid, platform, 4567, false, true, || panic!("unauthenticated")));
        assert!(!bridge_wake(8, &wake, platform, 4567, false, true, || panic!("wrong owner")));
        assert!(!bridge_wake(7, &wake, platform, 4567, false, true, || false));
        for _ in 0..MAX_BRIDGED_WAKES {
            assert!(bridge_wake(7, &wake, platform, 4567, false, false, || true));
            assert!(bridge_wake(7, &wake, platform, 4567, false, true, || true));
            assert!(register(7, || {}));
        }
        assert!(!bridge_wake(7, &wake, platform, 4567, false, true, || panic!("bounded")));
        settle_before_nested_pump();
        assert!(pending_target().is_none());
    }

    #[test]
    fn contiguous_unicode_packets_and_text_edges_continue() {
        for ch in "wuxsample".chars() {
            assert!(continues(1, &msg(1, WM_KEYDOWN, VK_PACKET.0.into()), false));
            assert!(text_dispatch(&msg(1, WM_CHAR, ch as usize), false));
            assert!(continues(1, &msg(1, WM_CHAR, ch as usize), false));
            assert!(continues(1, &msg(1, WM_KEYUP, VK_PACKET.0.into()), false));
        }
        assert!(continues(1, &msg(1, WM_KEYDOWN, b'A'.into()), false));
        assert!(!text_dispatch(&msg(1, WM_KEYUP, VK_PACKET.0.into()), false));
        assert!(text_dispatch(&msg(1, WM_CHAR, 0xD83D), false));
    }

    #[test]
    fn nine_characters_settle_once_and_a_single_edit_never_waits_for_keyup() {
        use std::rc::Rc;
        let committed = Rc::new(RefCell::new(Vec::new()));
        for (i, ch) in "wuxsample".chars().enumerate() {
            let down = msg(1, WM_KEYDOWN, VK_PACKET.0.into());
            let character = msg(1, WM_CHAR, ch as usize);
            settle_at_boundary(Some(&down), false);
            settle_at_boundary(Some(&character), false);
            let out = committed.clone();
            assert!(register(1, move || out.borrow_mut().push(i + 1)));
            settle_at_boundary(Some(&msg(1, WM_KEYUP, VK_PACKET.0.into())), false);
            assert!(committed.borrow().is_empty());
        }
        settle_at_boundary(None, false);
        assert_eq!(*committed.borrow(), vec![9]);
        let out = committed.clone();
        assert!(register(1, move || out.borrow_mut().push(10)));
        settle_at_boundary(None, false);
        assert_eq!(*committed.borrow(), vec![9, 10], "no need to await key release");
        let out = committed.clone();
        assert!(register(1, move || out.borrow_mut().push(11)));
        assert!(!register(2, || panic!("must not replace another HWND's work")));
        settle_at_boundary(Some(&msg(2, WM_CHAR, b'a'.into())), false);
        assert_eq!(*committed.borrow(), vec![9, 10, 11]);
        assert!(pending_target().is_none());
    }

    #[test]
    fn next_message_boundaries_include_commands_foreign_windows_and_ime() {
        for (message, key) in [
            (WM_KEYDOWN, VK_RETURN.0.into()), (WM_KEYDOWN, VK_SPACE.0.into()),
            (WM_KEYUP, VK_CONTROL.0.into()), (WM_CHAR, 8), (WM_CHAR, 13),
            (WM_SYSKEYDOWN, b'A'.into()), (WM_IME_COMPOSITION, 0),
            (WM_KILLFOCUS, 0), (WM_LBUTTONDOWN, 0), (WM_QUIT, 0),
        ] {
            assert!(!continues(1, &msg(1, message, key), false));
        }
        assert!(!continues(1, &msg(2, WM_CHAR, b'a'.into()), false));
        assert!(!continues(1, &msg(1, WM_CHAR, b'a'.into()), true));
        assert!(!continues(1, &msg(0, WM_CHAR, b'a'.into()), false));
    }
}
