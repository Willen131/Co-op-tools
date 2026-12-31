// Purpose: Diagnose first real warm-focus IMM/TSF initialization, not change product IME.
// Entry: only the explicit private clay-light focus probe, after real gesture dispatch.
// Scope: owned UI STA and active disposable desktop. No foreign handles/content in evidence.
// Ownership: one attempt; a successful Activate is balanced by a same-thread Deactivate.
// Thread: keep the interface through the original synchronous Show/SetForegroundWindow/SetFocus.
// Failure: newline-delimited direct writes retain the last entered API if the guard stops the job.
use std::{
    ffi::{OsStr, c_void},
    fs::{File, OpenOptions},
    io::Write,
    marker::PhantomData,
    os::windows::fs::OpenOptionsExt,
    path::{Path, PathBuf},
    rc::Rc,
    sync::{OnceLock, atomic::{AtomicBool, Ordering}},
};
use windows::{
    core::{HRESULT, Interface, PCWSTR, s},
    Win32::{
        Foundation::{E_FAIL, FreeLibrary, GetLastError, HANDLE, HMODULE, HWND, SetLastError},
        Storage::FileSystem::FILE_FLAG_OPEN_REPARSE_POINT,
        System::{
            Com::{APTTYPE, APTTYPE_MAINSTA, APTTYPE_STA, APTTYPEQUALIFIER, CLSCTX_INPROC_SERVER,
                CoCreateInstance, CoGetApartmentType},
            LibraryLoader::{GetModuleHandleExW, GetProcAddress},
            StationsAndDesktops::{CloseDesktop, DESKTOP_CONTROL_FLAGS, DESKTOP_READOBJECTS,
                GetThreadDesktop, GetUserObjectInformationW, HDESK, OpenInputDesktop, UOI_NAME},
            SystemInformation::GetSystemDirectoryW,
            Threading::{GetCurrentProcessId, GetCurrentThreadId},
        },
        UI::{TextServices::{CLSID_TF_ThreadMgr, ITfThreadMgr, ITfThreadMgrEx, TF_TMF_ACTIVATED},
            WindowsAndMessaging::{GetWindowThreadProcessId, IsWindow}},
    },
};

const OK: HRESULT = HRESULT(0);
const MOD_NOT_FOUND: HRESULT = HRESULT(0x8007007e_u32 as i32);
struct Config { dir: PathBuf, hz: i64, tid: u32 }
static CONFIG: OnceLock<Config> = OnceLock::new();
static RAN: AtomicBool = AtomicBool::new(false);

fn private_name(name: &[u16]) -> bool {
    let prefix = b"CoopSoak-{";
    name.len() == 47
        && prefix.iter().enumerate().all(|(i, b)| name[i] == u16::from(*b))
        && name[46] == u16::from(b'}')
        && name[10..46].iter().enumerate().all(|(i, &w)| {
            if matches!(i, 8 | 13 | 18 | 23) { w == u16::from(b'-') }
            else { u8::try_from(w).is_ok_and(|b| b.is_ascii_hexdigit()) }
        })
}

fn desktop_name(h: HDESK) -> Option<[u16; 47]> {
    let mut buf = [0u16; 64];
    let mut used = 0;
    unsafe {
        GetUserObjectInformationW(HANDLE(h.0), UOI_NAME, Some(buf.as_mut_ptr().cast()),
            std::mem::size_of_val(&buf) as u32, Some(&mut used)).ok()?;
    }
    if used != 96 || buf[47] != 0 || !private_name(&buf[..47]) { return None; }
    buf[..47].try_into().ok()
}

fn active_private_desktop() -> bool {
    // Only compare desktop names transiently. Opened input desktop is released,
    // with no switch, hook, enumeration, or reading of its windows.
    unsafe {
        let Ok(thread) = GetThreadDesktop(GetCurrentThreadId()) else { return false };
        let Some(name) = desktop_name(thread) else { return false };
        let Ok(active) = OpenInputDesktop(DESKTOP_CONTROL_FLAGS(0), false, DESKTOP_READOBJECTS)
            else { return false };
        let same = desktop_name(active) == Some(name);
        CloseDesktop(active).is_ok() && same
    }
}

pub(crate) fn enable(dir: &Path, hz: i64) {
    if std::env::var("COOP_WU02_TSF_PROBE").as_deref() != Ok("1")
        || std::env::var_os("COOP_WU02_IME_PROBE").is_some()
        || dir.parent().and_then(Path::file_name) != Some(OsStr::new("clay-light"))
        || !std::env::args_os().any(|a| a == "--warm-standby")
        || !std::env::args_os().any(|a| a == "--start-hidden")
        || !super::focus_trace::private_stage(dir)
        || !active_private_desktop() || hz <= 0
    { return; }
    let _ = CONFIG.set(Config { dir: dir.to_path_buf(), hz,
        tid: unsafe { GetCurrentThreadId() } });
}

// Direct unbuffered writes to a new file. Each E is written before invoking
// the API, so a process kill can leave an unmatched entry, not a fake duration.
// QPC includes receipt write overhead; the physical timing is not modified.
struct Receipt { file: File, good: bool }
impl Receipt {
    fn open(config: &Config) -> Option<Self> {
        let file = OpenOptions::new().write(true).create_new(true)
            .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0)
            .open(config.dir.join("focus-tsf.qpc")).ok()?;
        let mut receipt = Self { file, good: true };
        let qpc = super::focus_trace::qpc_now();
        if qpc <= 0 || !receipt.line(&format!("begin hz={} qpc={qpc}\n", config.hz)) {
            return None;
        }
        Some(receipt)
    }
    fn line(&mut self, line: &str) -> bool {
        if self.good { self.good = self.file.write_all(line.as_bytes()).is_ok(); }
        self.good
    }
    fn edge(&mut self, edge: &str, label: &str, tail: &str) -> bool {
        let qpc = super::focus_trace::qpc_now();
        if qpc <= 0 { self.good = false; }
        self.line(&format!("{edge} {qpc} {label}{tail}\n"))
    }
    fn enter(&mut self, label: &str) -> bool { self.edge("E", label, "") }
    fn exit(&mut self, label: &str, status: &str, hr: HRESULT) -> bool {
        self.edge("X", label, &format!(" status={status} hr={:08x}", hr.0 as u32))
    }
    fn finish(&mut self) {
        let qpc = super::focus_trace::qpc_now();
        if qpc > 0 && self.line(&format!("end qpc={qpc}\n")) {
            let _ = self.file.sync_all();
        }
    }
}

// No initial DLL load: obtain a counted reference to the already-loaded
// System32 module by absolute path. Retain it until after dropping COM refs.
fn existing_msctf() -> Result<Option<HMODULE>, HRESULT> {
    let mut path = [0u16; 512];
    let count = unsafe { GetSystemDirectoryW(Some(&mut path)) } as usize;
    let leaf: Vec<u16> = "\\msctf.dll\0".encode_utf16().collect();
    if count == 0 || count + leaf.len() > path.len() { return Err(E_FAIL); }
    path[count..count + leaf.len()].copy_from_slice(&leaf);
    let mut module = HMODULE::default();
    match unsafe { GetModuleHandleExW(0, PCWSTR(path.as_ptr()), &mut module) } {
        Ok(()) if !module.is_invalid() => Ok(Some(module)),
        Ok(()) => Err(E_FAIL),
        Err(e) if e.code() == MOD_NOT_FOUND => Ok(None),
        Err(e) => Err(e.code()),
    }
}

#[must_use]
pub struct Guard {
    receipt: Receipt,
    tid: u32,
    module: Option<HMODULE>,
    mgr: Option<ITfThreadMgr>,
    activated: bool,
    _same_thread: PhantomData<Rc<()>>,
}

impl Guard {
    fn get(&mut self) -> (&'static str, HRESULT) {
        let module = match existing_msctf() {
            Ok(Some(module)) => module,
            Ok(None) => return ("not-loaded", OK),
            Err(hr) => return ("error", hr),
        };
        self.module = Some(module);
        // TF_GetThreadMgr has no public import library. The documented export
        // returns S_OK+NULL for no manager on the calling thread.
        let Some(proc) = (unsafe { GetProcAddress(module, s!("TF_GetThreadMgr")) }) else {
            return ("error", E_FAIL);
        };
        type Get = unsafe extern "system" fn(*mut *mut c_void) -> HRESULT;
        let get: Get = unsafe { std::mem::transmute(proc) };
        let mut ptr = std::ptr::null_mut();
        let hr = unsafe { get(&mut ptr) };
        if hr != OK { return ("error", hr); }
        if ptr.is_null() { return ("absent", OK); }
        self.mgr = Some(unsafe { ITfThreadMgr::from_raw(ptr) });
        ("present", OK)
    }

    fn flags(&self) -> (&'static str, HRESULT) {
        let Some(mgr) = self.mgr.as_ref() else { return ("error", E_FAIL) };
        match mgr.cast::<ITfThreadMgrEx>().and_then(|ex| unsafe { ex.GetActiveFlags() }) {
            Ok(bits) if bits & TF_TMF_ACTIVATED != 0 => ("active", OK),
            Ok(_) => ("inactive", OK),
            Err(e) => ("error", e.code()),
        }
    }

    fn prepare(&mut self) {
        if !self.receipt.enter("Apartment") { return; }
        let (mut apt, mut qualifier) = (APTTYPE::default(), APTTYPEQUALIFIER::default());
        let (status, hr) = match unsafe { CoGetApartmentType(&mut apt, &mut qualifier) } {
            Ok(()) if apt == APTTYPE_STA || apt == APTTYPE_MAINSTA => ("sta", OK),
            Ok(()) => ("rejected", OK),
            Err(e) => ("error", e.code()),
        };
        if !self.receipt.exit("Apartment", status, hr) || status != "sta" { return; }

        if !self.receipt.enter("Get") { return; }
        let (status, hr) = self.get();
        if !self.receipt.exit("Get", status, hr) { return; }
        match status {
            "present" => {},
            "absent" | "not-loaded" => {
                if !self.receipt.enter("Create") { return; }
                let (status, hr) = match unsafe {
                    CoCreateInstance::<_, ITfThreadMgr>(&CLSID_TF_ThreadMgr, None, CLSCTX_INPROC_SERVER)
                } {
                    Ok(mgr) => { self.mgr = Some(mgr); ("ok", OK) },
                    Err(e) => ("error", e.code()),
                };
                if !self.receipt.exit("Create", status, hr) || status != "ok" { return; }
            },
            _ => return,
        }

        if !self.receipt.enter("FlagsBefore") { return; }
        let (status, hr) = self.flags();
        if !self.receipt.exit("FlagsBefore", status, hr) || status != "inactive" { return; }

        // Only a known inactive manager is activated. No flags, document
        // managers, IMM changes, synthetic focus or text are introduced.
        if !self.receipt.enter("Activate") { return; }
        let (status, hr) = match unsafe { self.mgr.as_ref().unwrap().Activate() } {
            Ok(_) => { self.activated = true; ("ok", OK) },
            Err(e) => ("error", e.code()),
        };
        if !self.receipt.exit("Activate", status, hr) || !self.activated { return; }

        if self.receipt.enter("FlagsAfter") {
            let (status, hr) = self.flags();
            self.receipt.exit("FlagsAfter", status, hr);
        }
    }
}

impl Drop for Guard {
    fn drop(&mut self) {
        // !Send and the lexical guard at the focus call site guarantee this
        // destructor runs in the same apartment, before GPUI teardown.
        debug_assert_eq!(self.tid, unsafe { GetCurrentThreadId() });
        let error = unsafe { GetLastError() };
        if self.activated {
            // Cleanup is mandatory even if writing a probe edge failed.
            self.receipt.enter("Deactivate");
            let (status, hr) = match unsafe { self.mgr.as_ref().unwrap().Deactivate() } {
                Ok(()) => ("ok", OK),
                Err(e) => ("error", e.code()),
            };
            self.receipt.exit("Deactivate", status, hr);
            self.activated = false;
        }
        self.receipt.enter("Release");
        drop(self.mgr.take());
        let freed = self.module.take().map_or(Ok(()), |m| unsafe { FreeLibrary(m) });
        match freed {
            Ok(()) => { self.receipt.exit("Release", "ok", OK); },
            Err(e) => { self.receipt.exit("Release", "error", e.code()); },
        }
        self.receipt.finish();
        unsafe { SetLastError(error) };
    }
}

pub(crate) fn run(target: usize) -> Option<Guard> {
    let config = CONFIG.get()?;
    if RAN.load(Ordering::Relaxed) || !active_private_desktop()
        || unsafe { GetCurrentThreadId() } != config.tid
        || !super::focus_trace::private_stage(&config.dir)
    { return None; }
    let hwnd = HWND(target as _);
    let mut pid = 0;
    if hwnd.0.is_null() || unsafe {
        !IsWindow(Some(hwnd)).as_bool()
            || GetWindowThreadProcessId(hwnd, Some(&mut pid)) != config.tid
            || pid != GetCurrentProcessId()
    } { return None; }
    if RAN.swap(true, Ordering::Relaxed) { return None; }
    let mut guard = Guard {
        receipt: Receipt::open(config)?,
        tid: config.tid, module: None, mgr: None, activated: false,
        _same_thread: PhantomData,
    };
    guard.prepare();
    Some(guard)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_named_private_runner_desktop_passes() {
        let valid = "CoopSoak-{3bd52efb-ff20-41b6-82d6-ec4bdadda163}".encode_utf16().collect::<Vec<_>>();
        assert!(private_name(&valid));
        for bad in ["Default", "Winlogon", "CoopSoak-{not-a-guid}",
            "CoopSoak-{3bd52efb-ff20-41b6-82d6-ec4bdadda16z}"] {
            assert!(!private_name(&bad.encode_utf16().collect::<Vec<_>>()));
        }
    }
}
