// Purpose: Win32 DWM Mica, dark mode, reduced-motion, RAM, and DXGI/WARP probes.
// Entry: detect_system_dark_mode(), is_reduced_motion_enabled(), apply_mica_backdrop().
// Scope: Read-only OS queries, own-window icons and DWM backdrop attributes.
// Ownership: L5 ui_host/gpui_shell Win32 platform integration.
// Thread: UI-Thread / startup probe; never mutates registry, services, or external PIDs.
// Failure: Gracefully degrades to opaque backdrop / software WARP on unsupported hosts.

use gpui_kit::component::TitleBar;
use gpui_kit::{
    point, px, size, App, Bounds, WindowBackgroundAppearance, WindowBounds, WindowKind,
    WindowOptions,
};
use serde::Serialize;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ScreenRectPx {
    pub left: i32,
    pub top: i32,
    pub right: i32,
    pub bottom: i32,
}

/// Computes a clamped top-left origin in physical screen pixels near the cursor
/// or active taskbar edge, keeping the entire popup inside `work` across multi-monitor setups.
pub fn compute_anchored_origin_px(
    cursor: (i32, i32),
    work: ScreenRectPx,
    monitor: ScreenRectPx,
    width_px: i32,
    height_px: i32,
    margin_px: i32,
    taskbar_edge: bool,
) -> (i32, i32) {
    let w = width_px.max(1);
    let h = height_px.max(1);
    let m = margin_px.max(0);
    let min_x = work.left + m;
    let max_x = (work.right - w - m).max(work.left);
    let min_y = work.top + m;
    let max_y = (work.bottom - h - m).max(work.top);
    let clamp_x = |x: i32| x.clamp(min_x.min(max_x), max_x);
    let clamp_y = |y: i32| y.clamp(min_y.min(max_y), max_y);

    if taskbar_edge {
        let bottom_bar = monitor.bottom - work.bottom;
        let top_bar = work.top - monitor.top;
        let left_bar = work.left - monitor.left;
        let right_bar = monitor.right - work.right;
        if bottom_bar > 0 {
            return (clamp_x(cursor.0 - w / 2), clamp_y(work.bottom - h - m));
        }
        if top_bar > 0 {
            return (clamp_x(cursor.0 - w / 2), clamp_y(work.top + m));
        }
        if left_bar > 0 {
            return (clamp_x(work.left + m), clamp_y(cursor.1 - h / 2));
        }
        if right_bar > 0 {
            return (clamp_x(work.right - w - m), clamp_y(cursor.1 - h / 2));
        }
        let mid_y = work.top + (work.bottom - work.top) / 2;
        let y = if cursor.1 >= mid_y {
            cursor.1 - h - m
        } else {
            cursor.1 + m
        };
        return (clamp_x(cursor.0 - w / 2), clamp_y(y));
    }

    let x = if cursor.0 + m + w <= work.right {
        cursor.0 + m
    } else {
        cursor.0 - w - m
    };
    let y = if cursor.1 + m + h <= work.bottom {
        cursor.1 + m
    } else {
        cursor.1 - h - m
    };
    (clamp_x(x), clamp_y(y))
}

pub const MAIN_WINDOW_TITLE: &str = "Co-op Tools";
pub const MAIN_WINDOW_WIDTH_DIP: f32 = 1120.0;
pub const MAIN_WINDOW_HEIGHT_DIP: f32 = 740.0;
pub const MAIN_WINDOW_MIN_WIDTH_DIP: f32 = 860.0;
pub const MAIN_WINDOW_MIN_HEIGHT_DIP: f32 = 580.0;

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ShellDiagnostics {
    pub app: &'static str,
    pub engine: &'static str,
    pub gpui_kit_version: &'static str,
    pub pid: u32,
    pub working_set_mb: f64,
    pub system_dark_mode: bool,
    pub reduced_motion: bool,
    pub win11_mica_supported: bool,
    pub warp_fallback_applied: bool,
    pub gpu_adapter: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WindowBackdropKind {
    Mica,
    Acrylic,
}

const DXGI_SOFT_FLAG: u32 = 2; // DXGI_ADAPTER_FLAG_SOFTWARE
const MS_BASIC_VENDOR_ID: u32 = 0x1414;
const MS_BASIC_DEVICE_ID: u32 = 0x008c;

fn is_software_adapter(vendor_id: u32, device_id: u32, flags: u32) -> bool {
    (flags & DXGI_SOFT_FLAG) != 0
        || (vendor_id == MS_BASIC_VENDOR_ID && device_id == MS_BASIC_DEVICE_ID)
}

fn select_gpu_adapter<I>(adapters: I) -> (String, bool)
where
    I: IntoIterator<Item = (String, u32, u32, u32)>,
{
    let mut first_hardware: Option<String> = None;
    let mut first_software: Option<String> = None;
    for (name, vendor_id, device_id, flags) in adapters {
        if is_software_adapter(vendor_id, device_id, flags) {
            if first_software.is_none() {
                first_software = Some(name);
            }
        } else if first_hardware.is_none() {
            first_hardware = Some(name);
        }
    }
    if let Some(hw) = first_hardware {
        (hw, false)
    } else {
        (
            first_software.unwrap_or_else(|| "Microsoft Basic Render Driver".to_string()),
            true,
        )
    }
}

#[cfg(windows)]
pub(crate) use win_impl::{monitor_info, MonitorFromPoint};

#[cfg(windows)]
mod win_impl {
    use std::ffi::c_void;
    use windows::core::PCWSTR;
    use windows::Win32::Foundation::{BOOL, HINSTANCE, HWND, LPARAM, LRESULT, POINT, RECT, WPARAM};
    use windows::Win32::Graphics::Dwm::{
        DwmSetWindowAttribute, DWMWA_USE_IMMERSIVE_DARK_MODE, DWMWINDOWATTRIBUTE,
    };
    use windows::Win32::Graphics::Dxgi::{
        CreateDXGIFactory1, DXGI_ERROR_NOT_FOUND, IDXGIFactory1,
    };
    use windows::Win32::System::ProcessStatus::{
        GetProcessMemoryInfo, PROCESS_MEMORY_COUNTERS, PROCESS_MEMORY_COUNTERS_EX2,
    };
    use windows::Win32::System::Registry::{RegGetValueW, HKEY_CURRENT_USER, RRF_RT_REG_DWORD};
    use windows::Win32::System::Threading::{GetCurrentProcess, GetCurrentProcessId};
    use windows::Win32::UI::HiDpi::{GetDpiForWindow, GetSystemMetricsForDpi};
    use windows::Win32::UI::Shell::{DefSubclassProc, RemoveWindowSubclass, SetWindowSubclass};
    use windows::Win32::UI::WindowsAndMessaging::{
        EnumWindows, GetCursorPos, GetWindowTextW, GetWindowThreadProcessId, SetWindowPos,
        LoadImageW, SendMessageW, SetClassLongPtrW, GCLP_HICON, GCLP_HICONSM, ICON_BIG,
        ICON_SMALL, IMAGE_ICON, LR_SHARED, SM_CXICON, SM_CXSMICON, SM_CYICON, SM_CYSMICON,
        WM_DPICHANGED, WM_NCDESTROY, WM_SETICON,
        SystemParametersInfoW, SPI_GETCLIENTAREAANIMATION, SWP_NOACTIVATE, SWP_NOZORDER,
        SYSTEM_PARAMETERS_INFO_UPDATE_FLAGS,
    };

    const DWMWA_TRANSITIONS_FORCEDISABLED: DWMWINDOWATTRIBUTE = DWMWINDOWATTRIBUTE(3);
    const DWMWA_USE_IMMERSIVE_DARK_MODE_BEFORE_20H1: DWMWINDOWATTRIBUTE = DWMWINDOWATTRIBUTE(19);
    const DWMWA_WINDOW_CORNER_PREFERENCE: DWMWINDOWATTRIBUTE = DWMWINDOWATTRIBUTE(33);
    const DWMWA_SYSTEMBACKDROP_TYPE: DWMWINDOWATTRIBUTE = DWMWINDOWATTRIBUTE(38);
    const DWMWCP_ROUND: u32 = 2;
    const DWMSBT_MAINWINDOW: u32 = 2;
    const DWMSBT_TRANSIENTWINDOW: u32 = 3;

    pub fn current_pid() -> u32 {
        unsafe { GetCurrentProcessId() }
    }

    /// Private resident pages of this GPUI process. PrivateUsage is committed
    /// memory, and WorkingSetSize includes shared pages, so neither is a fallback.
    pub fn private_working_set_bytes() -> Option<usize> {
        let mut counters = PROCESS_MEMORY_COUNTERS_EX2::default();
        let size = std::mem::size_of_val(&counters) as u32;
        counters.cb = size;
        // EX2 has the documented PROCESS_MEMORY_COUNTERS prefix. Pass its full
        // length and require a populated extension even on down-level systems.
        unsafe {
            GetProcessMemoryInfo(
                GetCurrentProcess(),
                std::ptr::addr_of_mut!(counters).cast(),
                size,
            )
            .ok()?;
        }
        (counters.PrivateWorkingSetSize > 0).then_some(counters.PrivateWorkingSetSize)
    }

    pub fn current_working_set_mb() -> f64 {
        let mut pmc = PROCESS_MEMORY_COUNTERS::default();
        let cb = std::mem::size_of::<PROCESS_MEMORY_COUNTERS>() as u32;
        let ok = unsafe { GetProcessMemoryInfo(GetCurrentProcess(), &mut pmc, cb).is_ok() };
        if ok {
            (pmc.WorkingSetSize as f64) / (1024.0 * 1024.0)
        } else {
            0.0
        }
    }

    /// Read-only query of HKCU Personalize\AppsUseLightTheme.
    pub fn detect_system_dark_mode() -> bool {
        let subkey: Vec<u16> =
            "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize\0"
                .encode_utf16()
                .collect();
        let value_name: Vec<u16> = "AppsUseLightTheme\0".encode_utf16().collect();
        let mut data: u32 = 1;
        let mut cb: u32 = std::mem::size_of::<u32>() as u32;
        let status = unsafe {
            RegGetValueW(
                HKEY_CURRENT_USER,
                PCWSTR(subkey.as_ptr()),
                PCWSTR(value_name.as_ptr()),
                RRF_RT_REG_DWORD,
                None,
                Some(&mut data as *mut u32 as *mut core::ffi::c_void),
                Some(&mut cb),
            )
        };
        status.is_ok() && data == 0
    }

    /// Query Windows SPI_GETCLIENTAREAANIMATION; returns true when user requests reduced motion.
    pub fn is_reduced_motion_enabled() -> bool {
        let mut animations_enabled: BOOL = BOOL(1);
        let ok = unsafe {
            SystemParametersInfoW(
                SPI_GETCLIENTAREAANIMATION,
                0,
                Some(&mut animations_enabled as *mut BOOL as *mut core::ffi::c_void),
                SYSTEM_PARAMETERS_INFO_UPDATE_FLAGS(0),
            )
            .is_ok()
        };
        ok && !animations_enabled.as_bool()
    }

    pub fn probe_gpu_and_configure_warp() -> (String, bool) {
        let mut adapters = Vec::new();
        if let Ok(factory) = unsafe { CreateDXGIFactory1::<IDXGIFactory1>() } {
            for index in 0..64u32 {
                match unsafe { factory.EnumAdapters1(index) } {
                    Ok(adapter) => {
                        if let Ok(desc) = unsafe { adapter.GetDesc1() } {
                            let end = desc
                                .Description
                                .iter()
                                .position(|&c| c == 0)
                                .unwrap_or(desc.Description.len());
                            let name = String::from_utf16_lossy(&desc.Description[..end]);
                            adapters.push((name, desc.VendorId, desc.DeviceId, desc.Flags));
                        }
                    }
                    Err(err) if err.code() == DXGI_ERROR_NOT_FOUND => break,
                    Err(_) => break,
                }
            }
        }
        let (adapter_name, use_warp) = super::select_gpu_adapter(adapters);
        let mut applied = false;
        if use_warp && std::env::var("GPUI_WINDOWS_USE_WARP").is_err() {
            std::env::set_var("GPUI_WINDOWS_USE_WARP", "1");
            applied = true;
        }
        (adapter_name, applied)
    }

    pub(super) fn own_window(title: &str) -> Option<HWND> {
        struct Ctx {
            pid: u32,
            target: Vec<u16>,
            found: Option<HWND>,
        }
        unsafe extern "system" fn enum_cb(hwnd: HWND, lparam: LPARAM) -> BOOL {
            let ctx = &mut *(lparam.0 as *mut Ctx);
            let mut wpid = 0u32;
            GetWindowThreadProcessId(hwnd, Some(&mut wpid));
            if wpid != ctx.pid {
                return BOOL(1);
            }
            let mut buf = [0u16; 256];
            let len = GetWindowTextW(hwnd, &mut buf);
            if len > 0 && buf[..len as usize] == ctx.target[..] {
                ctx.found = Some(hwnd);
                return BOOL(0);
            }
            BOOL(1)
        }
        let mut ctx = Ctx {
            pid: current_pid(),
            target: title.encode_utf16().collect(),
            found: None,
        };
        unsafe {
            let _ = EnumWindows(Some(enum_cb), LPARAM(&mut ctx as *mut Ctx as isize));
        }
        ctx.found
    }

    #[repr(C)]
    struct AccentPolicy {
        accent_state: u32,
        accent_flags: u32,
        gradient_color: u32,
        animation_id: u32,
    }

    #[repr(C)]
    struct WindowCompositionAttribData {
        attrib: u32,
        data: *mut core::ffi::c_void,
        size: usize,
    }

    type SetWindowCompositionAttributeFn =
        unsafe extern "system" fn(HWND, *mut WindowCompositionAttribData) -> BOOL;

    #[link(name = "kernel32")]
    extern "system" {
        fn GetModuleHandleW(module_name: *const u16) -> *mut core::ffi::c_void;
        fn GetProcAddress(
            module: *mut core::ffi::c_void,
            proc_name: *const u8,
        ) -> *mut core::ffi::c_void;
    }

    fn pack_abgr(r: u8, g: u8, b: u8, a: u8) -> u32 {
        ((a as u32) << 24) | ((b as u32) << 16) | ((g as u32) << 8) | (r as u32)
    }

    unsafe fn apply_dark_mode_attribute(hwnd: HWND, dark: bool) {
        let dark_val = BOOL(if dark { 1 } else { 0 });
        let ptr = &dark_val as *const BOOL as *const core::ffi::c_void;
        let size = std::mem::size_of::<BOOL>() as u32;
        if DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, ptr, size).is_err() {
            let _ = DwmSetWindowAttribute(
                hwnd,
                DWMWA_USE_IMMERSIVE_DARK_MODE_BEFORE_20H1,
                ptr,
                size,
            );
        }
    }

    unsafe fn apply_win10_accent(hwnd: HWND, kind: super::WindowBackdropKind, dark: bool) -> bool {
        use std::sync::OnceLock;
        static SET_WCA: OnceLock<Option<SetWindowCompositionAttributeFn>> = OnceLock::new();
        let Some(set_wca) = *SET_WCA.get_or_init(|| unsafe {
            let user32: [u16; 11] = [
                b'u' as u16, b's' as u16, b'e' as u16, b'r' as u16, b'3' as u16,
                b'2' as u16, b'.' as u16, b'd' as u16, b'l' as u16, b'l' as u16, 0,
            ];
            let module = GetModuleHandleW(user32.as_ptr());
            if module.is_null() {
                return None;
            }
            let proc = GetProcAddress(module, b"SetWindowCompositionAttribute\0".as_ptr());
            if proc.is_null() {
                None
            } else {
                Some(std::mem::transmute::<
                    *mut core::ffi::c_void,
                    SetWindowCompositionAttributeFn,
                >(proc))
            }
        }) else {
            return false;
        };
        const WCA_ACCENT_POLICY: u32 = 19;
        const ACCENT_ENABLE_BLURBEHIND: u32 = 3;
        const ACCENT_ENABLE_ACRYLICBLURBEHIND: u32 = 4;
        let mut policy = AccentPolicy {
            accent_state: match kind {
                super::WindowBackdropKind::Acrylic => ACCENT_ENABLE_ACRYLICBLURBEHIND,
                super::WindowBackdropKind::Mica => ACCENT_ENABLE_BLURBEHIND,
            },
            accent_flags: 2,
            gradient_color: if dark {
                pack_abgr(28, 28, 30, 194)
            } else {
                pack_abgr(246, 245, 242, 204)
            },
            animation_id: 0,
        };
        let call_wca = |p: &mut AccentPolicy| -> bool {
            let mut data = WindowCompositionAttribData {
                attrib: WCA_ACCENT_POLICY,
                data: (p as *mut AccentPolicy).cast(),
                size: std::mem::size_of::<AccentPolicy>(),
            };
            set_wca(hwnd, &mut data).as_bool()
        };
        if call_wca(&mut policy) {
            return true;
        }
        if policy.accent_state != ACCENT_ENABLE_BLURBEHIND {
            policy.accent_state = ACCENT_ENABLE_BLURBEHIND;
            return call_wca(&mut policy);
        }
        false
    }

    #[repr(C)]
    pub(crate) struct MonitorInfo {
        cb_size: u32,
        rc_monitor: RECT,
        pub(crate) rc_work: RECT,
        dw_flags: u32,
    }

    #[link(name = "user32")]
    extern "system" {
        pub(crate) fn MonitorFromPoint(pt: POINT, flags: u32) -> *mut c_void;
        fn GetMonitorInfoW(hmonitor: *mut c_void, lpmi: *mut MonitorInfo) -> BOOL;
    }

    fn monitor_scale_factor(hmon: *mut c_void) -> f32 {
        type GetDpiForMonitorFn = unsafe extern "system" fn(*mut c_void, u32, *mut u32, *mut u32) -> i32;
        type GetDpiForSystemFn = unsafe extern "system" fn() -> u32;
        unsafe {
            let shcore: [u16; 11] = [
                b's' as u16, b'h' as u16, b'c' as u16, b'o' as u16, b'r' as u16,
                b'e' as u16, b'.' as u16, b'd' as u16, b'l' as u16, b'l' as u16, 0,
            ];
            let m = GetModuleHandleW(shcore.as_ptr());
            if !m.is_null() {
                let p = GetProcAddress(m, b"GetDpiForMonitor\0".as_ptr());
                if !p.is_null() {
                    let f: GetDpiForMonitorFn = std::mem::transmute(p);
                    let (mut dx, mut dy) = (96u32, 96u32);
                    if f(hmon, 0, &mut dx, &mut dy) == 0 && dx >= 48 {
                        return (dx as f32 / 96.0).clamp(0.5, 4.0);
                    }
                }
            }
            let user32: [u16; 11] = [
                b'u' as u16, b's' as u16, b'e' as u16, b'r' as u16, b'3' as u16,
                b'2' as u16, b'.' as u16, b'd' as u16, b'l' as u16, b'l' as u16, 0,
            ];
            let u = GetModuleHandleW(user32.as_ptr());
            if !u.is_null() {
                let p = GetProcAddress(u, b"GetDpiForSystem\0".as_ptr());
                if !p.is_null() {
                    let f: GetDpiForSystemFn = std::mem::transmute(p);
                    let dpi = f();
                    if dpi >= 48 {
                        return (dpi as f32 / 96.0).clamp(0.5, 4.0);
                    }
                }
            }
        }
        1.0
    }

    pub(crate) fn monitor_info(hmon: *mut c_void) -> Option<MonitorInfo> {
        if hmon.is_null() {
            return None;
        }
        let mut info = MonitorInfo {
            cb_size: std::mem::size_of::<MonitorInfo>() as u32,
            rc_monitor: RECT::default(),
            rc_work: RECT::default(),
            dw_flags: 0,
        };
        if !unsafe { GetMonitorInfoW(hmon, &mut info) }.as_bool() {
            return None;
        }
        Some(info)
    }

    pub fn cursor_monitor_context(
    ) -> Option<((i32, i32), super::ScreenRectPx, super::ScreenRectPx, f32)> {
        let mut pt = POINT::default();
        unsafe { GetCursorPos(&mut pt).ok()? };
        const MONITOR_DEFAULTTONEAREST: u32 = 2;
        let hmon = unsafe { MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST) };
        let info = monitor_info(hmon)?;
        let work = super::ScreenRectPx {
            left: info.rc_work.left,
            top: info.rc_work.top,
            right: info.rc_work.right,
            bottom: info.rc_work.bottom,
        };
        let monitor = super::ScreenRectPx {
            left: info.rc_monitor.left,
            top: info.rc_monitor.top,
            right: info.rc_monitor.right,
            bottom: info.rc_monitor.bottom,
        };
        Some(((pt.x, pt.y), work, monitor, monitor_scale_factor(hmon)))
    }

    pub fn snap_own_window_to_tray_anchor(title: &str, width_dip: f32, height_dip: f32) -> bool {
        let Some(hwnd) = own_window(title) else {
            return false;
        };
        let Some((cursor, work, monitor, scale)) = cursor_monitor_context() else {
            return false;
        };
        let margin_px = (12.0 * scale).round() as i32;
        let max_w = (work.right - work.left - 2 * margin_px).max(240);
        let max_h = (work.bottom - work.top - 2 * margin_px).max(240);
        let w_px = ((width_dip * scale).round() as i32).min(max_w);
        let h_px = ((height_dip * scale).round() as i32).min(max_h);
        let (x, y) = super::compute_anchored_origin_px(
            cursor, work, monitor, w_px, h_px, margin_px, true,
        );
        unsafe { SetWindowPos(hwnd, None, x, y, w_px, h_px, SWP_NOACTIVATE | SWP_NOZORDER).is_ok() }
    }

    fn apply_brand_icon_to_hwnd(hwnd: HWND) {
        unsafe {
            let module = HINSTANCE(GetModuleHandleW(std::ptr::null()));
            let dpi = GetDpiForWindow(hwnd);
            if module.is_invalid() || dpi == 0 {
                return;
            }
            // GPUI shares a class across monitors. Each HWND also needs its own DPI pair.
            for (kind, slot, cx, cy) in [
                (ICON_BIG, GCLP_HICON, SM_CXICON, SM_CYICON),
                (ICON_SMALL, GCLP_HICONSM, SM_CXSMICON, SM_CYSMICON),
            ] {
                let w = GetSystemMetricsForDpi(cx, dpi);
                let h = GetSystemMetricsForDpi(cy, dpi);
                if let Ok(icon) = LoadImageW(module, PCWSTR(101 as _), IMAGE_ICON, w, h, LR_SHARED) {
                    // USER32 owns shared resource handles for the module lifetime.
                    let value = icon.0 as isize;
                    SetClassLongPtrW(hwnd, slot, value);
                    SendMessageW(hwnd, WM_SETICON, WPARAM(kind as usize), LPARAM(value));
                }
            }
        }
    }

    unsafe extern "system" fn icon_subclass(
        hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM, id: usize, _: usize,
    ) -> LRESULT {
        match msg {
            WM_DPICHANGED => apply_brand_icon_to_hwnd(hwnd),
            WM_NCDESTROY => {
                let _ = RemoveWindowSubclass(hwnd, Some(icon_subclass), id);
            }
            _ => {}
        }
        DefSubclassProc(hwnd, msg, wp, lp)
    }

    #[test]
    fn shell_window_binds_both_shared_brand_icons() {
        use windows::core::w;
        use windows::Win32::UI::WindowsAndMessaging::{
            CreateWindowExW, DefWindowProcW, DestroyWindow, GetClassLongPtrW, LoadIconW,
            RegisterClassW, UnregisterClassW, WM_GETICON, WNDCLASSW, WS_POPUP,
        };
        unsafe extern "system" fn proc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
            DefWindowProcW(hwnd, msg, wp, lp)
        }
        unsafe {
            let module = HINSTANCE(GetModuleHandleW(std::ptr::null()));
            let icon = LoadIconW(module, PCWSTR(101 as _)).expect("shell resource 101");
            assert!(!icon.is_invalid());
            let name = w!("CoopTools.Shell.IconTest");
            let wc = WNDCLASSW {
                hInstance: module,
                lpfnWndProc: Some(proc),
                lpszClassName: name,
                ..Default::default()
            };
            assert_ne!(RegisterClassW(&wc), 0);
            let hwnd = CreateWindowExW(
                Default::default(), name, name, WS_POPUP, 0, 0, 64, 64, None, None, module, None,
            ).unwrap();
            // Icon binding must work even when DWM refuses a backdrop.
            for dark in [false, true] {
                apply_backdrop_to_own_window("CoopTools.Shell.IconTest", dark,
                    super::WindowBackdropKind::Mica, false);
                let dpi = GetDpiForWindow(hwnd);
                for (kind, slot, cx, cy) in [
                    (ICON_BIG, GCLP_HICON, SM_CXICON, SM_CYICON),
                    (ICON_SMALL, GCLP_HICONSM, SM_CXSMICON, SM_CYSMICON),
                ] {
                    let expected = LoadImageW(module, PCWSTR(101 as _), IMAGE_ICON,
                        GetSystemMetricsForDpi(cx, dpi), GetSystemMetricsForDpi(cy, dpi), LR_SHARED)
                        .unwrap();
                    let actual = SendMessageW(hwnd, WM_GETICON, WPARAM(kind as usize), LPARAM(0));
                    assert_ne!(actual.0, 0);
                    assert_eq!(actual.0, expected.0 as isize);
                    assert_eq!(GetClassLongPtrW(hwnd, slot), actual.0 as usize);
                }
            }
            DestroyWindow(hwnd).unwrap();
            UnregisterClassW(name, module).unwrap();
        }
    }

    pub fn apply_backdrop_to_own_window(
        title: &str,
        dark: bool,
        kind: super::WindowBackdropKind,
        rounded: bool,
    ) -> bool {
        let Some(hwnd) = own_window(title) else {
            return false;
        };
        apply_brand_icon_to_hwnd(hwnd);
        // The same callback/id replaces any previous registration on theme changes.
        unsafe { let _ = SetWindowSubclass(hwnd, Some(icon_subclass), 101, 0); }
        let backdrop_val = match kind {
            super::WindowBackdropKind::Mica => DWMSBT_MAINWINDOW,
            super::WindowBackdropKind::Acrylic => DWMSBT_TRANSIENTWINDOW,
        };
        unsafe {
            let disable_transitions: u32 = 1;
            let _ = DwmSetWindowAttribute(
                hwnd,
                DWMWA_TRANSITIONS_FORCEDISABLED,
                &disable_transitions as *const u32 as *const core::ffi::c_void,
                std::mem::size_of::<u32>() as u32,
            );
            apply_dark_mode_attribute(hwnd, dark);
            if rounded {
                let corner_val = DWMWCP_ROUND;
                let _ = DwmSetWindowAttribute(
                    hwnd,
                    DWMWA_WINDOW_CORNER_PREFERENCE,
                    &corner_val as *const u32 as *const core::ffi::c_void,
                    std::mem::size_of::<u32>() as u32,
                );
            }
            if DwmSetWindowAttribute(
                hwnd,
                DWMWA_SYSTEMBACKDROP_TYPE,
                &backdrop_val as *const u32 as *const core::ffi::c_void,
                std::mem::size_of::<u32>() as u32,
            )
            .is_ok()
            {
                return true;
            }
            apply_win10_accent(hwnd, kind, dark)
        }
    }
}

pub(crate) fn own_window(title: &str) -> Option<windows::Win32::Foundation::HWND> {
    win_impl::own_window(title)
}

pub fn current_pid() -> u32 {
    #[cfg(windows)]
    {
        win_impl::current_pid()
    }
    #[cfg(not(windows))]
    {
        std::process::id()
    }
}

pub fn private_working_set_mib() -> Option<f64> {
    #[cfg(windows)]
    {
        win_impl::private_working_set_bytes().map(|bytes| bytes as f64 / 1_048_576.0)
    }
    #[cfg(not(windows))]
    {
        None
    }
}

pub fn current_working_set_mb() -> f64 {
    #[cfg(windows)]
    {
        win_impl::current_working_set_mb()
    }
    #[cfg(not(windows))]
    {
        0.0
    }
}

pub fn detect_system_dark_mode() -> bool {
    #[cfg(windows)]
    {
        win_impl::detect_system_dark_mode()
    }
    #[cfg(not(windows))]
    {
        false
    }
}

pub fn is_reduced_motion_enabled() -> bool {
    #[cfg(windows)]
    {
        win_impl::is_reduced_motion_enabled()
    }
    #[cfg(not(windows))]
    {
        false
    }
}

pub fn probe_gpu_and_configure_warp() -> (String, bool) {
    #[cfg(windows)]
    {
        win_impl::probe_gpu_and_configure_warp()
    }
    #[cfg(not(windows))]
    {
        ("Software".to_string(), false)
    }
}

pub fn apply_backdrop_to_own_window(
    title: &str,
    dark: bool,
    kind: WindowBackdropKind,
    rounded: bool,
) -> bool {
    #[cfg(windows)]
    {
        win_impl::apply_backdrop_to_own_window(title, dark, kind, rounded)
    }
    #[cfg(not(windows))]
    {
        let _ = (title, dark, kind, rounded);
        false
    }
}

pub fn apply_mica_to_own_window(title: &str, dark: bool) -> bool {
    let kind = if title == MAIN_WINDOW_TITLE {
        WindowBackdropKind::Mica
    } else {
        WindowBackdropKind::Acrylic
    };
    apply_backdrop_to_own_window(title, dark, kind, false)
}

pub fn apply_acrylic_to_own_window(title: &str, dark: bool) -> bool {
    apply_backdrop_to_own_window(title, dark, WindowBackdropKind::Acrylic, true)
}

pub fn collect_diagnostics(gpu_adapter: String, warp_fallback_applied: bool) -> ShellDiagnostics {
    ShellDiagnostics {
        app: "Co-op Tools",
        engine: "GPUI + gpui-kit",
        gpui_kit_version: "0.13.0",
        pid: current_pid(),
        working_set_mb: (current_working_set_mb() * 10.0).round() / 10.0,
        system_dark_mode: detect_system_dark_mode(),
        reduced_motion: is_reduced_motion_enabled(),
        win11_mica_supported: cfg!(windows),
        warp_fallback_applied,
        gpu_adapter,
    }
}

pub fn current_local_hour() -> u32 {
    #[cfg(windows)]
    {
        use windows::Win32::System::SystemInformation::GetLocalTime;
        let st = unsafe { GetLocalTime() };
        st.wHour as u32
    }
    #[cfg(not(windows))]
    {
        10
    }
}

pub fn snap_own_window_to_tray_anchor(title: &str, width_dip: f32, height_dip: f32) -> bool {
    #[cfg(windows)]
    {
        win_impl::snap_own_window_to_tray_anchor(title, width_dip, height_dip)
    }
    #[cfg(not(windows))]
    {
        let _ = (title, width_dip, height_dip);
        false
    }
}

pub fn build_cursor_anchored_window_options(
    title: &str,
    width_dip: f32,
    height_dip: f32,
    show: bool,
    cx: &App,
) -> WindowOptions {
    let anchored_bounds = {
        #[cfg(windows)]
        {
            win_impl::cursor_monitor_context().map(|(cursor, work, monitor, scale)| {
                let margin_px = (12.0 * scale).round() as i32;
                let max_w = (work.right - work.left - 2 * margin_px).max(240);
                let max_h = (work.bottom - work.top - 2 * margin_px).max(240);
                let w_px = ((width_dip * scale).round() as i32).min(max_w);
                let h_px = ((height_dip * scale).round() as i32).min(max_h);
                let (x_px, y_px) = compute_anchored_origin_px(
                    cursor, work, monitor, w_px, h_px, margin_px, true,
                );
                Bounds::new(
                    point(px(x_px as f32 / scale), px(y_px as f32 / scale)),
                    size(px(w_px as f32 / scale), px(h_px as f32 / scale)),
                )
            })
        }
        #[cfg(not(windows))]
        {
            None
        }
    };
    let bounds = WindowBounds::Windowed(anchored_bounds.unwrap_or_else(|| {
        Bounds::centered(None, size(px(width_dip), px(height_dip)), cx)
    }));
    let mut titlebar = TitleBar::title_bar_options();
    titlebar.title = Some(title.to_string().into());
    titlebar.appears_transparent = true;
    WindowOptions {
        titlebar: Some(titlebar),
        window_bounds: Some(bounds),
        is_resizable: true,
        is_minimizable: false,
        is_movable: true,
        focus: show,
        show,
        kind: WindowKind::PopUp,
        window_background: WindowBackgroundAppearance::Blurred,
        ..TitleBar::window_options()
    }
}

pub fn build_auxiliary_window_options(
    title: &str,
    width_dip: f32,
    height_dip: f32,
    show: bool,
    cx: &App,
) -> WindowOptions {
    let bounds = WindowBounds::Windowed(Bounds::centered(
        None,
        size(px(width_dip), px(height_dip)),
        cx,
    ));
    let mut titlebar = TitleBar::title_bar_options();
    titlebar.title = Some(title.to_string().into());
    titlebar.appears_transparent = true;
    WindowOptions {
        titlebar: Some(titlebar),
        window_bounds: Some(bounds),
        is_resizable: true,
        is_minimizable: false,
        is_movable: true,
        focus: show,
        show,
        kind: WindowKind::PopUp,
        window_background: WindowBackgroundAppearance::Blurred,
        ..TitleBar::window_options()
    }
}

pub fn build_main_window_options(show: bool, cx: &App) -> WindowOptions {
    let bounds = WindowBounds::Windowed(Bounds::centered(
        None,
        size(px(MAIN_WINDOW_WIDTH_DIP), px(MAIN_WINDOW_HEIGHT_DIP)),
        cx,
    ));
    let mut titlebar = TitleBar::title_bar_options();
    titlebar.title = Some(MAIN_WINDOW_TITLE.into());
    WindowOptions {
        titlebar: Some(titlebar),
        window_bounds: Some(bounds),
        window_min_size: Some(size(
            px(MAIN_WINDOW_MIN_WIDTH_DIP),
            px(MAIN_WINDOW_MIN_HEIGHT_DIP),
        )),
        is_resizable: true,
        is_minimizable: true,
        is_movable: true,
        focus: show,
        show,
        kind: WindowKind::Normal,
        window_background: WindowBackgroundAppearance::MicaBackdrop,
        ..TitleBar::window_options()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn multi_gpu_prefers_any_hardware_adapter_over_localized_software_adapter() {
        #[cfg(windows)]
        assert_eq!(
            DXGI_SOFT_FLAG,
            windows::Win32::Graphics::Dxgi::DXGI_ADAPTER_FLAG_SOFTWARE.0 as u32
        );
        let adapters = vec![
            (
                "Microsoft 基本渲染驱动程序".to_string(),
                0x1414,
                0x008c,
                DXGI_SOFT_FLAG,
            ),
            ("NVIDIA GeForce RTX 4070".to_string(), 0x10de, 0x2786, 0),
        ];
        assert_eq!(
            select_gpu_adapter(adapters),
            ("NVIDIA GeForce RTX 4070".to_string(), false)
        );

        let soft_only = vec![
            ("Microsoft 基本渲染驱动程序".to_string(), 0x1414, 0x008c, 0),
            (
                "Software Fallback".to_string(),
                0x1234,
                0x5678,
                DXGI_SOFT_FLAG,
            ),
        ];
        assert_eq!(
            select_gpu_adapter(soft_only),
            ("Microsoft 基本渲染驱动程序".to_string(), true)
        );
        assert_eq!(
            select_gpu_adapter(std::iter::empty()),
            ("Microsoft Basic Render Driver".to_string(), true)
        );
    }

    #[test]
    fn cursor_anchored_origin_clamps_to_taskbar_and_work_area() {
        let mon = ScreenRectPx { left: 0, top: 0, right: 1920, bottom: 1080 };
        let bottom_work = ScreenRectPx { left: 0, top: 0, right: 1920, bottom: 1040 };
        let (x, y) = compute_anchored_origin_px((1880, 1060), bottom_work, mon, 440, 600, 12, true);
        assert_eq!((x, y), (1920 - 440 - 12, 1040 - 600 - 12));

        let top_work = ScreenRectPx { left: 0, top: 48, right: 1920, bottom: 1080 };
        let (tx, ty) = compute_anchored_origin_px((1880, 20), top_work, mon, 440, 600, 12, true);
        assert_eq!((tx, ty), (1920 - 440 - 12, 48 + 12));

        // Negative-coordinate secondary monitor on the left
        let sec_mon = ScreenRectPx { left: -1920, top: 0, right: 0, bottom: 1080 };
        let sec_work = ScreenRectPx { left: -1920, top: 0, right: 0, bottom: 1040 };
        let (sx, sy) = compute_anchored_origin_px((-40, 1050), sec_work, sec_mon, 440, 600, 12, true);
        assert!(sx >= -1920 + 12 && sx + 440 <= -12);
        assert_eq!(sy, 1040 - 600 - 12);
    }
}
