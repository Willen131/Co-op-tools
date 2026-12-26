// Purpose: Async-friendly Win32 SHGetFileInfoW HD file/folder icon extractor & PNG encoder.
// Entry: icon_cache_key(), extract_file_icon_png(), load_file_icon_image().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/search_icons.rs (NU02 WRITE_LOCK).
// Ownership: Stateless read-only Shell/GDI icon extraction with RAII handle cleanup.
// Thread: Background worker threads only; never called synchronously on UI render pass.
// Failure: Any Win32/GDI failure returns None so caller falls back cleanly to SVG icons.

use std::path::Path;
use std::sync::Arc;

use gpui_kit::{Image, ImageFormat};

#[derive(Debug, Clone)]
pub struct WireIcon {
    uri: Arc<str>,
    image: Arc<std::sync::OnceLock<Option<Arc<Image>>>>,
}

impl PartialEq for WireIcon {
    fn eq(&self, other: &Self) -> bool {
        self.uri == other.uri
    }
}
impl Eq for WireIcon {}

impl WireIcon {
    pub fn new(uri: String) -> Option<Self> {
        let data = uri.strip_prefix("data:image/png;base64,")?;
        if data.len() > 96 * 1024 || !data.starts_with("iVBORw0KGgo") {
            return None;
        }
        Some(Self { uri: uri.into(), image: Default::default() })
    }

    pub fn image(&self) -> Option<Arc<Image>> {
        use base64::Engine as _;
        self.image.get_or_init(|| {
            let data = self.uri.strip_prefix("data:image/png;base64,")?;
            let bytes = base64::engine::general_purpose::STANDARD.decode(data).ok()?;
            if !bytes.starts_with(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR")
                || !bytes.ends_with(b"\0\0\0\0IEND\xaeB\x60\x82") {
                return None;
            }
            for dim in bytes.get(16..24)?.chunks_exact(4) {
                if !(1..=512).contains(&u32::from_be_bytes(dim.try_into().ok()?)) {
                    return None;
                }
            }
            Some(Arc::new(Image::from_bytes(ImageFormat::Png, bytes)))
        }).clone()
    }
}

/// Compute a compact deduplication key for file/folder icons.
/// Executables, shortcuts, icon files, and folders keep per-path keys; regular
/// file types share an extension key so large result lists decode each type once.
pub fn icon_cache_key(path: &Path) -> String {
    let raw = path.to_string_lossy();
    let clean = raw
        .strip_prefix(r"\\?\UNC\")
        .map(|s| format!(r"\\{s}"))
        .or_else(|| raw.strip_prefix(r"\\?\").map(ToOwned::to_owned))
        .unwrap_or_else(|| raw.into_owned());
    let ext = path
        .extension()
        .and_then(|s| s.to_str())
        .map(|s| s.to_ascii_lowercase())
        .unwrap_or_default();
    if matches!(
        ext.as_str(),
        "exe" | "lnk" | "ico" | "url" | "cur" | "ani" | "scr" | "appref-ms" | ""
    ) {
        format!("path:{}", clean.to_ascii_lowercase())
    } else {
        format!("ext:.{ext}")
    }
}

fn crc32(data: &[u8]) -> u32 {
    let mut crc = 0xFFFF_FFFFu32;
    for &b in data {
        crc ^= b as u32;
        for _ in 0..8 {
            let mask = (crc & 1).wrapping_neg();
            crc = (crc >> 1) ^ (0xEDB8_8320 & mask);
        }
    }
    !crc
}

fn adler32(data: &[u8]) -> u32 {
    const MOD: u32 = 65521;
    let mut s1 = 1u32;
    let mut s2 = 0u32;
    for &b in data {
        s1 = (s1 + b as u32) % MOD;
        s2 = (s2 + s1) % MOD;
    }
    (s2 << 16) | s1
}

fn push_png_chunk(out: &mut Vec<u8>, tag: &[u8; 4], payload: &[u8]) {
    out.extend_from_slice(&(payload.len() as u32).to_be_bytes());
    let start = out.len();
    out.extend_from_slice(tag);
    out.extend_from_slice(payload);
    let checksum = crc32(&out[start..]);
    out.extend_from_slice(&checksum.to_be_bytes());
}

/// Encode straight 32-bit RGBA pixels into a valid uncompressed PNG (zero extra crates).
pub fn encode_rgba_png(width: u32, height: u32, rgba: &[u8]) -> Option<Vec<u8>> {
    let w = width as usize;
    let h = height as usize;
    if w == 0 || h == 0 || w > 512 || h > 512 || rgba.len() != w.checked_mul(h)?.checked_mul(4)? {
        return None;
    }
    let stride = w * 4;
    let mut raw = Vec::with_capacity(h * (stride + 1));
    for row in 0..h {
        raw.push(0u8); // PNG filter type 0 (None)
        let off = row * stride;
        raw.extend_from_slice(&rgba[off..off + stride]);
    }
    let mut zlib = Vec::with_capacity(raw.len() + (raw.len() / 65535 + 1) * 5 + 6);
    zlib.push(0x78);
    zlib.push(0x01);
    let mut pos = 0usize;
    while pos < raw.len() {
        let take = (raw.len() - pos).min(65535);
        let is_last = pos + take >= raw.len();
        zlib.push(if is_last { 0x01 } else { 0x00 });
        let len = take as u16;
        zlib.extend_from_slice(&len.to_le_bytes());
        zlib.extend_from_slice(&(!len).to_le_bytes());
        zlib.extend_from_slice(&raw[pos..pos + take]);
        pos += take;
    }
    zlib.extend_from_slice(&adler32(&raw).to_be_bytes());

    let mut png = Vec::with_capacity(zlib.len() + 64);
    png.extend_from_slice(b"\x89PNG\r\n\x1A\n");
    let mut ihdr = [0u8; 13];
    ihdr[0..4].copy_from_slice(&width.to_be_bytes());
    ihdr[4..8].copy_from_slice(&height.to_be_bytes());
    ihdr[8] = 8; // 8-bit depth
    ihdr[9] = 6; // RGBA color type
    push_png_chunk(&mut png, b"IHDR", &ihdr);
    push_png_chunk(&mut png, b"IDAT", &zlib);
    push_png_chunk(&mut png, b"IEND", &[]);
    Some(png)
}

#[cfg(windows)]
mod win_icon {
    use super::encode_rgba_png;
    use std::ffi::c_void;
    use std::path::Path;

    const SHGFI_ICON: u32 = 0x0000_0100;
    const SHGFI_LARGEICON: u32 = 0x0000_0000;
    const SHGFI_USEFILEATTRIBUTES: u32 = 0x0000_0010;
    const FILE_ATTRIBUTE_DIRECTORY: u32 = 0x0000_0010;
    const FILE_ATTRIBUTE_NORMAL: u32 = 0x0000_0080;
    const DIB_RGB_COLORS: u32 = 0;
    const BI_RGB: u32 = 0;

    #[repr(C)]
    struct ShFileInfoW {
        h_icon: *mut c_void,
        i_icon: i32,
        dw_attributes: u32,
        sz_display_name: [u16; 260],
        sz_type_name: [u16; 80],
    }

    #[repr(C)]
    struct IconInfo {
        f_icon: i32,
        x_hotspot: u32,
        y_hotspot: u32,
        hbm_mask: *mut c_void,
        hbm_color: *mut c_void,
    }

    #[repr(C)]
    struct Bitmap {
        bm_type: i32,
        bm_width: i32,
        bm_height: i32,
        bm_width_bytes: i32,
        bm_planes: u16,
        bm_bits_pixel: u16,
        bm_bits: *mut c_void,
    }

    #[repr(C)]
    struct BitmapInfoHeader {
        bi_size: u32,
        bi_width: i32,
        bi_height: i32,
        bi_planes: u16,
        bi_bit_count: u16,
        bi_compression: u32,
        bi_size_image: u32,
        bi_x_pels_per_meter: i32,
        bi_y_pels_per_meter: i32,
        bi_clr_used: u32,
        bi_clr_important: u32,
    }

    #[repr(C)]
    struct BitmapInfo {
        bmi_header: BitmapInfoHeader,
        bmi_colors: [u32; 1],
    }

    #[link(name = "shell32")]
    extern "system" {
        fn SHGetFileInfoW(
            psz_path: *const u16,
            dw_file_attributes: u32,
            psfi: *mut ShFileInfoW,
            cb_file_info: u32,
            u_flags: u32,
        ) -> usize;
    }

    #[link(name = "user32")]
    extern "system" {
        fn DestroyIcon(h_icon: *mut c_void) -> i32;
        fn GetIconInfo(h_icon: *mut c_void, piconinfo: *mut IconInfo) -> i32;
        fn GetDC(hwnd: *mut c_void) -> *mut c_void;
        fn ReleaseDC(hwnd: *mut c_void, hdc: *mut c_void) -> i32;
    }

    #[link(name = "gdi32")]
    extern "system" {
        fn GetObjectW(h: *mut c_void, c: i32, pv: *mut c_void) -> i32;
        fn GetDIBits(
            hdc: *mut c_void,
            hbm: *mut c_void,
            start: u32,
            c_lines: u32,
            lpv_bits: *mut c_void,
            lpbmi: *mut BitmapInfo,
            usage: u32,
        ) -> i32;
        fn DeleteObject(ho: *mut c_void) -> i32;
    }

    struct AutoIcon(*mut c_void);
    impl Drop for AutoIcon {
        fn drop(&mut self) {
            if !self.0.is_null() {
                unsafe { DestroyIcon(self.0); }
            }
        }
    }

    struct AutoGdiObj(*mut c_void);
    impl Drop for AutoGdiObj {
        fn drop(&mut self) {
            if !self.0.is_null() {
                unsafe { DeleteObject(self.0); }
            }
        }
    }

    struct AutoScreenDc(*mut c_void);
    impl Drop for AutoScreenDc {
        fn drop(&mut self) {
            if !self.0.is_null() {
                unsafe { ReleaseDC(std::ptr::null_mut(), self.0); }
            }
        }
    }

    fn clean_win_path(path: &Path) -> String {
        let raw = path.to_string_lossy();
        if let Some(unc) = raw.strip_prefix(r"\\?\UNC\") {
            format!(r"\\{unc}")
        } else if let Some(local) = raw.strip_prefix(r"\\?\") {
            local.to_string()
        } else {
            raw.into_owned()
        }
    }

    fn read_dib_bgra(hdc: *mut c_void, hbm: *mut c_void, w: u32, h: u32) -> Option<Vec<u8>> {
        let mut bmi = BitmapInfo {
            bmi_header: BitmapInfoHeader {
                bi_size: std::mem::size_of::<BitmapInfoHeader>() as u32,
                bi_width: w as i32,
                bi_height: -(h as i32), // top-down DIB
                bi_planes: 1,
                bi_bit_count: 32,
                bi_compression: BI_RGB,
                bi_size_image: 0,
                bi_x_pels_per_meter: 0,
                bi_y_pels_per_meter: 0,
                bi_clr_used: 0,
                bi_clr_important: 0,
            },
            bmi_colors: [0],
        };
        let mut buf = vec![0u8; (w as usize).checked_mul(h as usize)?.checked_mul(4)?];
        let lines = unsafe {
            GetDIBits(
                hdc,
                hbm,
                0,
                h,
                buf.as_mut_ptr() as *mut c_void,
                &mut bmi,
                DIB_RGB_COLORS,
            )
        };
        (lines > 0).then_some(buf)
    }

    pub fn extract_file_icon_png(path: &Path) -> Option<Vec<u8>> {
        let clean = clean_win_path(path);
        if clean.is_empty() || clean.contains('\0') {
            return None;
        }
        let wide: Vec<u16> = clean.encode_utf16().chain([0]).collect();
        let mut shfi: ShFileInfoW = unsafe { std::mem::zeroed() };
        let shfi_sz = std::mem::size_of::<ShFileInfoW>() as u32;

        let ok = unsafe {
            SHGetFileInfoW(wide.as_ptr(), 0, &mut shfi, shfi_sz, SHGFI_ICON | SHGFI_LARGEICON)
        };
        if ok == 0 || shfi.h_icon.is_null() {
            let attr = if path.is_dir() {
                FILE_ATTRIBUTE_DIRECTORY
            } else {
                FILE_ATTRIBUTE_NORMAL
            };
            let ok2 = unsafe {
                SHGetFileInfoW(
                    wide.as_ptr(),
                    attr,
                    &mut shfi,
                    shfi_sz,
                    SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES,
                )
            };
            if ok2 == 0 || shfi.h_icon.is_null() {
                return None;
            }
        }
        let _icon_guard = AutoIcon(shfi.h_icon);

        let mut info: IconInfo = unsafe { std::mem::zeroed() };
        if unsafe { GetIconInfo(shfi.h_icon, &mut info) } == 0 {
            return None;
        }
        let _color_guard = AutoGdiObj(info.hbm_color);
        let _mask_guard = AutoGdiObj(info.hbm_mask);
        if info.hbm_color.is_null() {
            return None;
        }

        let mut bm: Bitmap = unsafe { std::mem::zeroed() };
        let got = unsafe {
            GetObjectW(
                info.hbm_color,
                std::mem::size_of::<Bitmap>() as i32,
                &mut bm as *mut Bitmap as *mut c_void,
            )
        };
        if got == 0 || bm.bm_width <= 0 || bm.bm_height <= 0 {
            return None;
        }
        let w = (bm.bm_width as u32).min(256);
        let h = (bm.bm_height as u32).min(256);

        let hdc = unsafe { GetDC(std::ptr::null_mut()) };
        if hdc.is_null() {
            return None;
        }
        let _dc_guard = AutoScreenDc(hdc);

        let mut bgra = read_dib_bgra(hdc, info.hbm_color, w, h)?;
        let has_alpha = bgra.chunks_exact(4).any(|px| px[3] != 0);
        if !has_alpha && !info.hbm_mask.is_null() {
            if let Some(mask) = read_dib_bgra(hdc, info.hbm_mask, w, h) {
                for (px, mp) in bgra.chunks_exact_mut(4).zip(mask.chunks_exact(4)) {
                    px[3] = if mp[0] == 0 && mp[1] == 0 && mp[2] == 0 { 255 } else { 0 };
                }
            }
        }
        for px in bgra.chunks_exact_mut(4) {
            px.swap(0, 2); // BGRA -> RGBA
        }
        encode_rgba_png(w, h, &bgra)
    }
}

/// Extract a real Windows Shell HD icon (32x32/48x48) as PNG bytes via SHGetFileInfoW.
pub fn extract_file_icon_png(path: &Path) -> Option<Vec<u8>> {
    #[cfg(windows)]
    {
        win_icon::extract_file_icon_png(path)
    }
    #[cfg(not(windows))]
    {
        let _ = path;
        None
    }
}

/// Load a real file/folder icon ready for GPUI `img(...)` rendering.
pub fn load_file_icon_image(path: &Path) -> Option<Arc<Image>> {
    let png = extract_file_icon_png(path)?;
    Some(Arc::new(Image::from_bytes(ImageFormat::Png, png)))
}

/// Open an existing local file or folder via ShellExecuteExW(SEE_MASK_FLAG_NO_UI).
pub fn open_path_with_shell(path: &Path) -> Result<(), String> {
    let clean = clean_extended_path(path);
    if !Path::new(&clean).is_absolute() || clean.contains('\0') || !Path::new(&clean).exists() {
        return Err("missing_path".to_string());
    }
    crate::win32_shell_ops::shell_execute_open_no_ui(&clean)
}

pub fn clean_extended_path(path: &Path) -> String {
    let raw = path.to_string_lossy();
    raw.strip_prefix(r"\\?\UNC\")
        .map(|s| format!(r"\\{s}"))
        .or_else(|| raw.strip_prefix(r"\\?\").map(ToOwned::to_owned))
        .unwrap_or_else(|| raw.into_owned())
}

/// Reveal and select a local file or folder in Windows Explorer via SHOpenFolderAndSelectItems.
pub fn reveal_path_in_explorer(path: &Path) -> Result<(), String> {
    let clean = clean_extended_path(path);
    if !Path::new(&clean).is_absolute() || clean.contains('\0') || !Path::new(&clean).exists() {
        return Err("missing_path".to_string());
    }
    #[cfg(windows)]
    {
        win_shell_nav::reveal_in_explorer(&clean)
    }
    #[cfg(not(windows))]
    {
        let _ = clean;
        Err("unsupported".to_string())
    }
}

#[derive(Debug, Clone, Copy)]
pub struct MonitorWorkArea {
    pub work_x_px: i32,
    pub work_y_px: i32,
    pub work_w_px: i32,
    pub work_h_px: i32,
    pub cursor_x_px: i32,
    pub cursor_y_px: i32,
    pub scale: f32,
}

impl MonitorWorkArea {
    pub fn logical_work(&self) -> (f32, f32, f32, f32) {
        let s = self.scale.max(0.5);
        (
            self.work_x_px as f32 / s,
            self.work_y_px as f32 / s,
            self.work_w_px as f32 / s,
            self.work_h_px as f32 / s,
        )
    }
}

pub fn cursor_monitor_work_area() -> Option<MonitorWorkArea> {
    #[cfg(windows)]
    { win_shell_nav::cursor_monitor_work_area() }
    #[cfg(not(windows))]
    { None }
}

pub fn own_window_monitor_work_area(title: &str) -> Option<MonitorWorkArea> {
    #[cfg(windows)]
    { win_shell_nav::own_window_monitor_work_area(title) }
    #[cfg(not(windows))]
    { let _ = title; None }
}

pub fn move_own_window_phys(title: &str, x_px: i32, y_px: i32) -> bool {
    #[cfg(windows)]
    { win_shell_nav::move_own_window_phys(title, x_px, y_px) }
    #[cfg(not(windows))]
    { let _ = (title, x_px, y_px); false }
}

#[cfg(windows)]
mod win_shell_nav {
    use super::MonitorWorkArea;
    use std::ffi::c_void;
    use std::sync::OnceLock;
    use crate::win32_host::{monitor_info, MonitorFromPoint};
    use windows::Win32::Foundation::{HWND, POINT};
    use windows::Win32::UI::WindowsAndMessaging::{
        GetCursorPos, SetWindowPos, SWP_NOACTIVATE, SWP_NOSIZE, SWP_NOZORDER,
    };

    const MONITOR_DEFAULTTONEAREST: u32 = 2;
    const MDT_EFFECTIVE_DPI: u32 = 0;
    const COINIT_APARTMENTTHREADED: u32 = 0x2;

    type GetDpiForMonitorFn =
        unsafe extern "system" fn(*mut c_void, u32, *mut u32, *mut u32) -> i32;

    #[link(name = "user32")]
    extern "system" {
        fn MonitorFromWindow(hwnd: HWND, dw_flags: u32) -> *mut c_void;
        fn GetDpiForSystem() -> u32;
        fn GetDpiForWindow(hwnd: HWND) -> u32;
    }

    #[link(name = "kernel32")]
    extern "system" {
        fn GetModuleHandleW(name: *const u16) -> *mut c_void;
        fn GetProcAddress(module: *mut c_void, proc_name: *const u8) -> *mut c_void;
    }

    #[link(name = "shell32")]
    extern "system" {
        fn ILCreateFromPathW(psz_path: *const u16) -> *mut c_void;
        fn ILFree(pidl: *mut c_void);
        fn SHOpenFolderAndSelectItems(
            pidl_folder: *const c_void,
            cidl: u32,
            apidl: *const *const c_void,
            dw_flags: u32,
        ) -> i32;
    }

    #[link(name = "ole32")]
    extern "system" {
        fn CoInitializeEx(pv_reserved: *mut c_void, dw_coinit: u32) -> i32;
        fn CoUninitialize();
    }

    fn monitor_scale(hmon: *mut c_void, hwnd: Option<HWND>) -> f32 {
        static DPI_FN: OnceLock<Option<GetDpiForMonitorFn>> = OnceLock::new();
        let func = *DPI_FN.get_or_init(|| unsafe {
            let shcore: Vec<u16> = "shcore.dll\0".encode_utf16().collect();
            let module = GetModuleHandleW(shcore.as_ptr());
            if module.is_null() {
                return None;
            }
            let proc = GetProcAddress(module, b"GetDpiForMonitor\0".as_ptr());
            (!proc.is_null()).then(|| std::mem::transmute::<*mut c_void, GetDpiForMonitorFn>(proc))
        });
        if let Some(get_dpi) = func {
            let (mut dx, mut dy) = (96u32, 96u32);
            if unsafe { get_dpi(hmon, MDT_EFFECTIVE_DPI, &mut dx, &mut dy) } == 0 && dx >= 48 {
                return (dx as f32 / 96.0).clamp(0.75, 4.0);
            }
        }
        let dpi = hwnd
            .map(|h| unsafe { GetDpiForWindow(h) })
            .filter(|&d| d >= 48)
            .unwrap_or_else(|| unsafe { GetDpiForSystem() });
        (if dpi >= 48 { dpi as f32 / 96.0 } else { 1.0 }).clamp(0.75, 4.0)
    }

    fn info_for_monitor(hmon: *mut c_void, cursor: POINT, hwnd: Option<HWND>) -> Option<MonitorWorkArea> {
        let info = monitor_info(hmon)?;
        let w = (info.rc_work.right - info.rc_work.left).max(1);
        let h = (info.rc_work.bottom - info.rc_work.top).max(1);
        Some(MonitorWorkArea {
            work_x_px: info.rc_work.left,
            work_y_px: info.rc_work.top,
            work_w_px: w,
            work_h_px: h,
            cursor_x_px: cursor.x,
            cursor_y_px: cursor.y,
            scale: monitor_scale(hmon, hwnd),
        })
    }

    pub fn cursor_monitor_work_area() -> Option<MonitorWorkArea> {
        let mut pt = POINT::default();
        if unsafe { GetCursorPos(&mut pt) }.is_err() {
            return None;
        }
        let hmon = unsafe { MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST) };
        info_for_monitor(hmon, pt, None)
    }

    pub fn own_window_monitor_work_area(title: &str) -> Option<MonitorWorkArea> {
        let hwnd = crate::win32_host::own_window(title)?;
        let mut pt = POINT::default();
        let _ = unsafe { GetCursorPos(&mut pt) };
        let hmon = unsafe { MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) };
        info_for_monitor(hmon, pt, Some(hwnd))
    }

    pub fn move_own_window_phys(title: &str, x_px: i32, y_px: i32) -> bool {
        let Some(hwnd) = crate::win32_host::own_window(title) else {
            return false;
        };
        unsafe {
            SetWindowPos(hwnd, None, x_px, y_px, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE).is_ok()
        }
    }

    pub fn reveal_in_explorer(clean_path: &str) -> Result<(), String> {
        let wide: Vec<u16> = clean_path.encode_utf16().chain([0]).collect();
        unsafe {
            let hr_co = CoInitializeEx(std::ptr::null_mut(), COINIT_APARTMENTTHREADED);
            let need_uninit = hr_co == 0 || hr_co == 1;
            let pidl = ILCreateFromPathW(wide.as_ptr());
            let res = if pidl.is_null() {
                Err("invalid_pidl".to_string())
            } else {
                let hr = SHOpenFolderAndSelectItems(pidl, 0, std::ptr::null(), 0);
                ILFree(pidl);
                if hr >= 0 { Ok(()) } else { Err("explorer_failed".to_string()) }
            };
            if need_uninit {
                CoUninitialize();
            }
            res
        }
    }
}
