// Purpose: Native Win32 COM IShellLinkW shortcuts, portable Startup toggle, and traceless cleanup.
// Entry: create_shortcut_file(), install_user_shortcuts(), set_portable_autostart(), run_traceless_cleanup().
// Scope: L5 ui_host/gpui_shell integration actions (zero registry writes, zero external scripts).
// Ownership: Stateless COM helpers with RAII release; never mutates OS state under SandboxOverride.
// Thread: Background worker threads only; never blocks GPUI UI render loop.
// Failure: Any COM/filesystem failure returns io::Error without leaking COM interface references.

use std::io;
use std::path::{Path, PathBuf};

pub const SHORTCUT_FILE_NAME: &str = "Co-op Tools.lnk";

pub fn resolve_host_executable() -> io::Result<PathBuf> {
    let exe = std::env::current_exe()?;
    if let Some(dir) = exe.parent() {
        let host = dir.join("CoopTools.exe");
        if host.is_file() {
            return Ok(host);
        }
    }
    Ok(exe)
}

#[cfg(windows)]
mod com_link {
    use super::*;
    use std::ffi::c_void;
    use std::os::windows::ffi::OsStringExt;
    use std::ptr::null_mut;

    #[repr(C)]
    pub(super) struct Guid {
        data1: u32,
        data2: u16,
        data3: u16,
        data4: [u8; 8],
    }

    const CLSID_SHELL_LINK: Guid = Guid {
        data1: 0x0002_1401, data2: 0x0000, data3: 0x0000,
        data4: [0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46],
    };
    const IID_ISHELL_LINK_W: Guid = Guid {
        data1: 0x0002_14F9, data2: 0x0000, data3: 0x0000,
        data4: [0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46],
    };
    const IID_IPERSIST_FILE: Guid = Guid {
        data1: 0x0000_010B, data2: 0x0000, data3: 0x0000,
        data4: [0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46],
    };
    pub const FOLDERID_DESKTOP: Guid = Guid {
        data1: 0xB4BF_CC3A, data2: 0xDB2C, data3: 0x424C,
        data4: [0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41],
    };
    pub const FOLDERID_PROGRAMS: Guid = Guid {
        data1: 0xA77F_5D77, data2: 0x2E2B, data3: 0x44C3,
        data4: [0xA6, 0xA2, 0xAB, 0xA6, 0x01, 0x05, 0x4A, 0x51],
    };
    pub const FOLDERID_STARTUP: Guid = Guid {
        data1: 0xB97D_20BB, data2: 0xF46A, data3: 0x4C97,
        data4: [0xBA, 0x10, 0x5E, 0x36, 0x08, 0x43, 0x08, 0x54],
    };

    const COINIT_APARTMENTTHREADED: u32 = 0x2;
    const CLSCTX_INPROC_SERVER: u32 = 0x1;

    #[link(name = "ole32")]
    extern "system" {
        fn CoInitializeEx(reserved: *mut c_void, coinit: u32) -> i32;
        fn CoUninitialize();
        fn CoCreateInstance(
            rclsid: *const Guid,
            outer: *mut c_void,
            clsctx: u32,
            riid: *const Guid,
            ppv: *mut *mut c_void,
        ) -> i32;
        fn CoTaskMemFree(pv: *mut c_void);
    }

    #[link(name = "shell32")]
    extern "system" {
        fn SHGetKnownFolderPath(
            rfid: *const Guid,
            flags: u32,
            token: *mut c_void,
            ppsz_path: *mut *mut u16,
        ) -> i32;
    }

    struct ComObj(*mut *const *const c_void);
    impl ComObj {
        unsafe fn slot(&self, idx: usize) -> *const c_void {
            *(*self.0).add(idx)
        }
    }
    impl Drop for ComObj {
        fn drop(&mut self) {
            if !self.0.is_null() {
                unsafe {
                    let release: unsafe extern "system" fn(*mut c_void) -> u32 =
                        std::mem::transmute(self.slot(2));
                    release(self.0 as *mut c_void);
                }
            }
        }
    }

    struct ComScope(bool);
    impl ComScope {
        fn enter() -> Self {
            let hr = unsafe { CoInitializeEx(null_mut(), COINIT_APARTMENTTHREADED) };
            Self(hr == 0 || hr == 1) // S_OK or S_FALSE must pair with CoUninitialize
        }
    }
    impl Drop for ComScope {
        fn drop(&mut self) {
            if self.0 {
                unsafe { CoUninitialize() };
            }
        }
    }

    pub fn known_folder(id: &Guid) -> io::Result<PathBuf> {
        let mut raw: *mut u16 = null_mut();
        let hr = unsafe { SHGetKnownFolderPath(id, 0, null_mut(), &mut raw) };
        if hr < 0 || raw.is_null() {
            return Err(io::Error::other(format!("SHGetKnownFolderPath failed: 0x{:08X}", hr as u32)));
        }
        let mut len = 0usize;
        unsafe {
            while *raw.add(len) != 0 {
                len += 1;
            }
            let slice = std::slice::from_raw_parts(raw, len);
            let out = PathBuf::from(std::ffi::OsString::from_wide(slice));
            CoTaskMemFree(raw as *mut c_void);
            Ok(out)
        }
    }

    fn wide_z(s: &str) -> Vec<u16> {
        s.encode_utf16().chain([0]).collect()
    }

    pub fn create_shortcut_file(target: &Path, lnk_path: &Path, args: &str, desc: &str) -> io::Result<()> {
        if let Some(parent) = lnk_path.parent() {
            std::fs::create_dir_all(parent)?;
        }
        let _com = ComScope::enter();
        let mut raw_link: *mut c_void = null_mut();
        let hr = unsafe {
            CoCreateInstance(
                &CLSID_SHELL_LINK, null_mut(), CLSCTX_INPROC_SERVER, &IID_ISHELL_LINK_W, &mut raw_link,
            )
        };
        if hr < 0 || raw_link.is_null() {
            return Err(io::Error::other(format!("CoCreateInstance failed: 0x{:08X}", hr as u32)));
        }
        let link = ComObj(raw_link as *mut *const *const c_void);
        let target_w = wide_z(&target.to_string_lossy());
        let work_w = wide_z(&target.parent().unwrap_or(target).to_string_lossy());
        let args_w = wide_z(args);
        let desc_w = wide_z(desc);
        let lnk_w = wide_z(&lnk_path.to_string_lossy());

        unsafe {
            type SetStrFn = unsafe extern "system" fn(*mut c_void, *const u16) -> i32;
            type SetIconFn = unsafe extern "system" fn(*mut c_void, *const u16, i32) -> i32;
            type QiFn = unsafe extern "system" fn(*mut c_void, *const Guid, *mut *mut c_void) -> i32;
            type SaveFn = unsafe extern "system" fn(*mut c_void, *const u16, i32) -> i32;

            let set_path: SetStrFn = std::mem::transmute(link.slot(20));
            let set_work: SetStrFn = std::mem::transmute(link.slot(9));
            let set_args: SetStrFn = std::mem::transmute(link.slot(11));
            let set_desc: SetStrFn = std::mem::transmute(link.slot(7));
            let set_icon: SetIconFn = std::mem::transmute(link.slot(17));
            if set_path(raw_link, target_w.as_ptr()) < 0
                || set_work(raw_link, work_w.as_ptr()) < 0
                || set_args(raw_link, args_w.as_ptr()) < 0
                || set_desc(raw_link, desc_w.as_ptr()) < 0
                || set_icon(raw_link, target_w.as_ptr(), 0) < 0
            {
                return Err(io::Error::other("IShellLinkW property setup failed"));
            }
            let qi: QiFn = std::mem::transmute(link.slot(0));
            let mut raw_pf: *mut c_void = null_mut();
            if qi(raw_link, &IID_IPERSIST_FILE, &mut raw_pf) < 0 || raw_pf.is_null() {
                return Err(io::Error::other("QueryInterface(IPersistFile) failed"));
            }
            let pf = ComObj(raw_pf as *mut *const *const c_void);
            let save: SaveFn = std::mem::transmute(pf.slot(6));
            if save(raw_pf, lnk_w.as_ptr(), 1) < 0 {
                return Err(io::Error::other("IPersistFile::Save failed"));
            }
        }
        Ok(())
    }
}

pub fn create_shortcut_file(target: &Path, lnk_path: &Path, args: &str, desc: &str) -> io::Result<()> {
    #[cfg(windows)]
    { com_link::create_shortcut_file(target, lnk_path, args, desc) }
    #[cfg(not(windows))]
    { let _ = (target, lnk_path, args, desc); Err(io::Error::new(io::ErrorKind::Unsupported, "Windows only")) }
}

fn remove_if_exists(path: &Path) -> io::Result<()> {
    match std::fs::remove_file(path) {
        Ok(()) => Ok(()),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(e),
    }
}

pub fn install_user_shortcuts(sandbox: bool, data_dir: &Path) -> io::Result<bool> {
    let target = resolve_host_executable()?;
    if sandbox {
        let dir = data_dir.join("shortcuts");
        create_shortcut_file(&target, &dir.join(SHORTCUT_FILE_NAME), "", "Co-op Tools")?;
        return Ok(true);
    }
    #[cfg(windows)]
    {
        let desktop = com_link::known_folder(&com_link::FOLDERID_DESKTOP)?.join(SHORTCUT_FILE_NAME);
        let programs = com_link::known_folder(&com_link::FOLDERID_PROGRAMS)?.join(SHORTCUT_FILE_NAME);
        create_shortcut_file(&target, &desktop, "", "Co-op Tools")?;
        let _ = create_shortcut_file(&target, &programs, "", "Co-op Tools");
        Ok(true)
    }
    #[cfg(not(windows))]
    { Err(io::Error::new(io::ErrorKind::Unsupported, "Windows only")) }
}

pub fn set_portable_autostart(enabled: bool, sandbox: bool, data_dir: &Path) -> io::Result<bool> {
    let target = resolve_host_executable()?;
    let lnk = if sandbox {
        data_dir.join("startup").join(SHORTCUT_FILE_NAME)
    } else {
        #[cfg(windows)]
        { com_link::known_folder(&com_link::FOLDERID_STARTUP)?.join(SHORTCUT_FILE_NAME) }
        #[cfg(not(windows))]
        { return Err(io::Error::new(io::ErrorKind::Unsupported, "Windows only")); }
    };
    if enabled {
        create_shortcut_file(&target, &lnk, "--tray", "Co-op Tools")?;
    } else {
        remove_if_exists(&lnk)?;
    }
    Ok(enabled)
}

pub fn run_traceless_cleanup(sandbox: bool, data_dir: &Path) -> io::Result<()> {
    let _ = remove_if_exists(&data_dir.join("shortcuts").join(SHORTCUT_FILE_NAME));
    let _ = remove_if_exists(&data_dir.join("startup").join(SHORTCUT_FILE_NAME));
    #[cfg(windows)]
    if !sandbox {
        for fid in [
            &com_link::FOLDERID_DESKTOP,
            &com_link::FOLDERID_PROGRAMS,
            &com_link::FOLDERID_STARTUP,
        ] {
            if let Ok(dir) = com_link::known_folder(fid) {
                let _ = remove_if_exists(&dir.join(SHORTCUT_FILE_NAME));
            }
        }
    }
    for sub in ["ocr/jobs", "ocr/pinned", "crash"] {
        let p = data_dir.join(sub);
        if p.is_dir() {
            let _ = std::fs::remove_dir_all(&p);
        }
    }
    if let Ok(entries) = std::fs::read_dir(data_dir) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            if name.starts_with("gpui-") && name.ends_with(".log") {
                let _ = std::fs::remove_file(entry.path());
            }
        }
    }
    Ok(())
}

#[cfg(all(test, windows))]
#[test]
fn native_com_shell_link_creates_valid_lnk_and_cleanup_removes_it() {
    let base = crate::test_temp_dir()
        .join(format!("lnk-test-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&base);
    std::fs::create_dir_all(&base).unwrap();
    assert!(install_user_shortcuts(true, &base).unwrap());
    let lnk = base.join("shortcuts").join(SHORTCUT_FILE_NAME);
    let bytes = std::fs::read(&lnk).expect("lnk written");
    assert!(bytes.len() > 76 && &bytes[0..4] == b"\x4C\x00\x00\x00", "valid ShellLink header");
    assert!(set_portable_autostart(true, true, &base).unwrap());
    assert!(base.join("startup").join(SHORTCUT_FILE_NAME).is_file());
    run_traceless_cleanup(true, &base).unwrap();
    assert!(!lnk.exists());
    assert!(!base.join("startup").join(SHORTCUT_FILE_NAME).exists());
    let _ = std::fs::remove_dir_all(&base);
}
