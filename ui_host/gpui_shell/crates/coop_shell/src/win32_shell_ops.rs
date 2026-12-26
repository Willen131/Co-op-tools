// Purpose: Shared Win32 ShellExecuteExW (no-UI), working-set trim, and dual-format clipboard helpers.
// Entry: shell_execute_open_no_ui(), trim_working_set(), write_clipboard_text_and_html().
// Scope: L5 ui_host/gpui_shell Win32 platform helpers (zero message boxes, zero external scripts).
// Ownership: Stateless RAII Win32 wrappers with deterministic cleanup on every error path.
// Thread: Clipboard requires an active UI window. Working-set trim can run on any thread.
// Failure: Returns explicit Result/bool without spawning system error dialogs or panicking.

#[cfg(windows)]
mod win_ops {
    use std::ffi::c_void;
    use std::ptr::{null, null_mut};

    const SEE_MASK_NOASYNC: u32 = 0x0000_0100;
    const SEE_MASK_FLAG_NO_UI: u32 = 0x0000_0400;
    const SW_SHOWNORMAL: i32 = 1;
    const CF_UNICODETEXT: u32 = 13;
    const GMEM_MOVEABLE: u32 = 0x0002;

    #[repr(C)]
    struct ShellExecuteInfoW {
        cb_size: u32,
        f_mask: u32,
        hwnd: *mut c_void,
        lp_verb: *const u16,
        lp_file: *const u16,
        lp_parameters: *const u16,
        lp_directory: *const u16,
        n_show: i32,
        h_inst_app: *mut c_void,
        lp_id_list: *mut c_void,
        lp_class: *const u16,
        hkey_class: *mut c_void,
        dw_hot_key: u32,
        h_icon_or_monitor: *mut c_void,
        h_process: *mut c_void,
    }

    #[link(name = "shell32")]
    extern "system" {
        fn ShellExecuteExW(p_exec_info: *mut ShellExecuteInfoW) -> i32;
    }

    #[link(name = "kernel32")]
    extern "system" {
        fn GetCurrentProcess() -> *mut c_void;
        fn K32EmptyWorkingSet(h_process: *mut c_void) -> i32;
        fn SetProcessWorkingSetSize(h_process: *mut c_void, min_sz: usize, max_sz: usize) -> i32;
        fn GlobalAlloc(flags: u32, bytes: usize) -> *mut c_void;
        fn GlobalLock(hmem: *mut c_void) -> *mut c_void;
        fn GlobalUnlock(hmem: *mut c_void) -> i32;
        fn GlobalFree(hmem: *mut c_void) -> *mut c_void;
    }

    #[link(name = "user32")]
    extern "system" {
        fn GetActiveWindow() -> *mut c_void;
        fn OpenClipboard(hwnd_new_owner: *mut c_void) -> i32;
        fn EmptyClipboard() -> i32;
        fn SetClipboardData(u_format: u32, h_mem: *mut c_void) -> *mut c_void;
        fn CloseClipboard() -> i32;
        fn RegisterClipboardFormatW(lpsz_format: *const u16) -> u32;
    }

    pub fn shell_execute_open_no_ui(target: &str) -> Result<(), String> {
        if target.is_empty() || target.contains('\0') {
            return Err("invalid_target".to_string());
        }
        let verb: Vec<u16> = "open".encode_utf16().chain([0]).collect();
        let file: Vec<u16> = target.encode_utf16().chain([0]).collect();
        let mut info = ShellExecuteInfoW {
            cb_size: std::mem::size_of::<ShellExecuteInfoW>() as u32,
            f_mask: SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC,
            hwnd: null_mut(),
            lp_verb: verb.as_ptr(),
            lp_file: file.as_ptr(),
            lp_parameters: null(),
            lp_directory: null(),
            n_show: SW_SHOWNORMAL,
            h_inst_app: null_mut(),
            lp_id_list: null_mut(),
            lp_class: null(),
            hkey_class: null_mut(),
            dw_hot_key: 0,
            h_icon_or_monitor: null_mut(),
            h_process: null_mut(),
        };
        if unsafe { ShellExecuteExW(&mut info) } != 0 {
            Ok(())
        } else {
            Err("open_failed".to_string())
        }
    }

    pub fn trim_working_set() -> bool {
        unsafe {
            let proc = GetCurrentProcess();
            let a = K32EmptyWorkingSet(proc) != 0;
            let b = SetProcessWorkingSetSize(proc, usize::MAX, usize::MAX) != 0;
            a || b
        }
    }

    unsafe fn alloc_global_bytes(bytes: &[u8]) -> Option<*mut c_void> {
        let h = GlobalAlloc(GMEM_MOVEABLE, bytes.len());
        if h.is_null() {
            return None;
        }
        let dst = GlobalLock(h);
        if dst.is_null() {
            GlobalFree(h);
            return None;
        }
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), dst as *mut u8, bytes.len());
        GlobalUnlock(h);
        Some(h)
    }

    pub fn write_clipboard_text_and_html(plain_text: &str, cf_html_utf8: &str) -> bool {
        let wide: Vec<u16> = plain_text.encode_utf16().chain([0]).collect();
        let wide_bytes: Vec<u8> = wide.iter().flat_map(|u| u.to_le_bytes()).collect();
        let mut html_bytes = cf_html_utf8.as_bytes().to_vec();
        html_bytes.push(0);
        let fmt_name: Vec<u16> = "HTML Format".encode_utf16().chain([0]).collect();
        unsafe {
            let cf_html = RegisterClipboardFormatW(fmt_name.as_ptr());
            let owner = GetActiveWindow();
            if owner.is_null() || cf_html == 0 {
                return false;
            }
            let Some(txt) = alloc_global_bytes(&wide_bytes) else { return false };
            let Some(html) = alloc_global_bytes(&html_bytes) else {
                GlobalFree(txt);
                return false;
            };
            let opened = OpenClipboard(owner) != 0;
            let wrote_text = opened && EmptyClipboard() != 0
                && !SetClipboardData(CF_UNICODETEXT, txt).is_null();
            let wrote_html = wrote_text && !SetClipboardData(cf_html, html).is_null();
            if opened {
                CloseClipboard();
            }
            if !wrote_text { GlobalFree(txt); }
            if !wrote_html { GlobalFree(html); }
            wrote_html
        }
    }
}

pub fn shell_execute_open_no_ui(target: &str) -> Result<(), String> {
    #[cfg(windows)]
    { win_ops::shell_execute_open_no_ui(target) }
    #[cfg(not(windows))]
    { let _ = target; Err("unsupported".to_string()) }
}

pub fn trim_working_set() -> bool {
    #[cfg(windows)]
    { win_ops::trim_working_set() }
    #[cfg(not(windows))]
    { false }
}

pub fn write_clipboard_text_and_html(plain_text: &str, cf_html_utf8: &str) -> bool {
    #[cfg(windows)]
    { win_ops::write_clipboard_text_and_html(plain_text, cf_html_utf8) }
    #[cfg(not(windows))]
    { let _ = (plain_text, cf_html_utf8); false }
}
