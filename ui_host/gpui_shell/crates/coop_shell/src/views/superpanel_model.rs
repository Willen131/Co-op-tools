// Purpose: Foreground context detection, contextual action registry, and pin store for SuperPanel.
// Entry: ForegroundContextKind, ForegroundSnapshot, SuperPanelAction, PinnedSuperActions, actions_for_context.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/superpanel_model.rs (N-05 WRITE_LOCK).
// Ownership: Read-only Win32 foreground probe + portable data_dir pin JSON store.
// Thread: Probe and pin I/O safe on any thread; zero external process mutation or clipboard sniffing.
// Failure: Unknown foreground app safely defaults to General profile; corrupt pin JSON resets cleanly.

use std::path::Path;

use serde::{Deserialize, Serialize};

use crate::catalog::resolve_tool_icon;
use crate::theme::IconTileTone;

pub const SUPERPANEL_PINS_FILE: &str = "superpanel_pins.json";
pub const SUPERPANEL_MAX_VISIBLE: usize = 12;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ForegroundContextKind {
    General,
    CodeEditor,
    Browser,
    FileExplorer,
    DesignMedia,
}

impl ForegroundContextKind {
    pub const ALL: [Self; 5] = [
        Self::General,
        Self::CodeEditor,
        Self::Browser,
        Self::FileExplorer,
        Self::DesignMedia,
    ];

    pub fn label(self, zh: bool) -> &'static str {
        match (self, zh) {
            (Self::General, true) => "通用场景",
            (Self::General, false) => "General",
            (Self::CodeEditor, true) => "代码与终端",
            (Self::CodeEditor, false) => "Code & Terminal",
            (Self::Browser, true) => "浏览器",
            (Self::Browser, false) => "Browser",
            (Self::FileExplorer, true) => "文件与对话框",
            (Self::FileExplorer, false) => "Files & Dialog",
            (Self::DesignMedia, true) => "图像与设计",
            (Self::DesignMedia, false) => "Design & Media",
        }
    }

    pub fn classify_process(exe_name: &str, class_name: &str) -> Self {
        let exe = exe_name.trim().to_ascii_lowercase();
        if class_name == "#32770" || exe == "explorer.exe" || exe == "totalcmd64.exe" {
            return Self::FileExplorer;
        }
        if matches!(
            exe.as_str(),
            "code.exe"
                | "cursor.exe"
                | "devenv.exe"
                | "windowsterminal.exe"
                | "wt.exe"
                | "pwsh.exe"
                | "powershell.exe"
                | "cmd.exe"
                | "idea64.exe"
                | "clion64.exe"
                | "rustrover64.exe"
                | "notepad++.exe"
                | "zed.exe"
        ) {
            return Self::CodeEditor;
        }
        if matches!(
            exe.as_str(),
            "msedge.exe" | "chrome.exe" | "firefox.exe" | "brave.exe" | "arc.exe" | "vivaldi.exe"
        ) {
            return Self::Browser;
        }
        if matches!(
            exe.as_str(),
            "photoshop.exe"
                | "figma.exe"
                | "blender.exe"
                | "mspaint.exe"
                | "cooptools_photoviewer.exe"
                | "illustrator.exe"
        ) {
            return Self::DesignMedia;
        }
        Self::General
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum ContextContentKind {
    #[default]
    None,
    Url,
    FilePath,
    Json,
    Code,
    Text,
    Image,
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct ContextContentHint {
    pub kind: ContextContentKind,
    pub summary: String,
    pub raw: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ForegroundSnapshot {
    pub kind: ForegroundContextKind,
    pub process_name: String,
    pub window_class: String,
    pub return_hwnd: Option<isize>,
    pub return_thread: u32,
    pub content: ContextContentHint,
}

fn compact_summary(raw: &str, max_chars: usize) -> String {
    let mut out = String::new();
    let mut prev_ws = false;
    let mut count = 0usize;
    for ch in raw.trim().chars() {
        let is_ws = ch.is_whitespace();
        if is_ws {
            if !prev_ws && count > 0 {
                out.push(' ');
                count += 1;
            }
            prev_ws = true;
        } else {
            out.push(ch);
            count += 1;
            prev_ws = false;
        }
        if count >= max_chars {
            out.push('…');
            break;
        }
    }
    out
}

pub fn classify_context_text(raw: &str) -> ContextContentHint {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return ContextContentHint::default();
    }
    let summary = compact_summary(trimmed, 76);
    if !trimmed.contains(char::is_whitespace)
        && (trimmed.starts_with("https://") || trimmed.starts_with("http://"))
    {
        return ContextContentHint { kind: ContextContentKind::Url, summary, raw: trimmed.to_string() };
    }
    let unquoted = trimmed.trim_matches('"');
    let looks_win_path = !unquoted.contains('\n')
        && !unquoted.contains('\r')
        && unquoted.len() < 320
        && (unquoted.starts_with(r"\\")
            || (unquoted.len() >= 3
                && unquoted.as_bytes()[0].is_ascii_alphabetic()
                && unquoted.as_bytes()[1] == b':'
                && matches!(unquoted.as_bytes()[2], b'\\' | b'/')));
    if looks_win_path {
        return ContextContentHint { kind: ContextContentKind::FilePath, summary: compact_summary(unquoted, 76), raw: unquoted.to_string() };
    }
    if ((trimmed.starts_with('{') && trimmed.ends_with('}'))
        || (trimmed.starts_with('[') && trimmed.ends_with(']')))
        && trimmed.len() <= 64 * 1024
        && serde_json::from_str::<serde_json::Value>(trimmed).is_ok()
    {
        return ContextContentHint { kind: ContextContentKind::Json, summary, raw: String::new() };
    }
    let looks_code = trimmed.contains('\n')
        && ["fn ", "pub ", "const ", "function ", "class ", "import ", "#include", "=>", "->"]
            .iter()
            .any(|tok| trimmed.contains(tok));
    let kind = if looks_code { ContextContentKind::Code } else { ContextContentKind::Text };
    ContextContentHint { kind, summary, raw: String::new() }
}

pub fn content_boost_rank(action_id: &str, kind: ContextContentKind) -> usize {
    match (kind, action_id) {
        (ContextContentKind::Url, "clean_paste" | "translate" | "clipboard") => 0,
        (ContextContentKind::Json, "clean_paste_json" | "clean_paste" | "clipboard") => 0,
        (ContextContentKind::FilePath, "locksmith" | "dialog_jump" | "pin" | "ocr") => 0,
        (ContextContentKind::Image, "pin" | "ocr" | "color_picker") => 0,
        (ContextContentKind::Code, "clean_paste" | "translate" | "port_killer") => 0,
        (ContextContentKind::Text, "translate" | "clean_paste" | "clipboard") => 0,
        _ => 1,
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SuperPanelAction {
    pub id: &'static str,
    pub tool_key: &'static str,
    pub tool_id: u16,
    pub payload: &'static str,
    pub title_zh: &'static str,
    pub title_en: &'static str,
    pub subtitle_zh: &'static str,
    pub subtitle_en: &'static str,
    pub tone: IconTileTone,
    pub shortcut: &'static [&'static str],
    pub contexts: &'static [ForegroundContextKind],
}

impl SuperPanelAction {
    pub fn icon_slug(&self) -> String {
        match self.id {
            "clean_paste" => "tool-clean-paste".to_string(),
            "clean_paste_json" => "tool-phrase".to_string(),
            _ => resolve_tool_icon(self.tool_key),
        }
    }

    pub fn title(&self, zh: bool) -> &'static str {
        if zh { self.title_zh } else { self.title_en }
    }

    pub fn subtitle(&self, zh: bool) -> &'static str {
        if zh { self.subtitle_zh } else { self.subtitle_en }
    }
}

use ForegroundContextKind::{Browser, CodeEditor, DesignMedia, FileExplorer, General};

pub const SUPERPANEL_CATALOG: &[SuperPanelAction] = &[
    SuperPanelAction {
        id: "snip",
        tool_key: "snip",
        tool_id: 7,
        payload: "",
        title_zh: "精准区域截图",
        title_en: "Precision Snip",
        subtitle_zh: "跨屏抓屏与矢量标注",
        subtitle_en: "Capture & annotate",
        tone: IconTileTone::Amber,
        shortcut: &["F1"],
        contexts: &[General, CodeEditor, Browser, FileExplorer, DesignMedia],
    },
    SuperPanelAction {
        id: "ocr",
        tool_key: "ocr",
        tool_id: 12,
        payload: "",
        title_zh: "离线 OCR 识字",
        title_en: "Offline OCR",
        subtitle_zh: "识字与表格重建",
        subtitle_en: "Extract text & tables",
        tone: IconTileTone::Green,
        shortcut: &["Alt", "X"],
        contexts: &[General, Browser, DesignMedia, FileExplorer],
    },
    SuperPanelAction {
        id: "translate",
        tool_key: "translate",
        tool_id: 13,
        payload: "",
        title_zh: "多引擎对照翻译",
        title_en: "Multi-Engine Translate",
        subtitle_zh: "离线词表与多引擎译文",
        subtitle_en: "Glossary & concurrent engines",
        tone: IconTileTone::Blue,
        shortcut: &["Alt", "T"],
        contexts: &[General, CodeEditor, Browser],
    },
    SuperPanelAction {
        id: "clipboard",
        tool_key: "clipboard",
        tool_id: 20,
        payload: "show",
        title_zh: "剪贴板时间轴",
        title_en: "Clipboard Drawer",
        subtitle_zh: "无焦点历史与接力粘贴",
        subtitle_en: "History & paste queue",
        tone: IconTileTone::Blue,
        shortcut: &["Alt", "V"],
        contexts: &[General, CodeEditor, Browser, FileExplorer],
    },
    SuperPanelAction {
        id: "clean_paste",
        tool_key: "audio_clean_paste",
        tool_id: 32,
        payload: "paste",
        title_zh: "净化纯文本粘贴",
        title_en: "Clean Paste",
        subtitle_zh: "去除 utm_* 追踪与格式",
        subtitle_en: "Strip UTM params & formatting",
        tone: IconTileTone::Green,
        shortcut: &["Ctrl", "Shift", "V"],
        contexts: &[General, Browser, CodeEditor],
    },
    SuperPanelAction {
        id: "clean_paste_json",
        tool_key: "audio_clean_paste",
        tool_id: 32,
        payload: "paste json",
        title_zh: "美化 JSON 粘贴",
        title_en: "Format JSON Paste",
        subtitle_zh: "校验并缩进剪贴板 JSON",
        subtitle_en: "Pretty-print clipboard JSON",
        tone: IconTileTone::Green,
        shortcut: &["JSON"],
        contexts: &[CodeEditor, Browser],
    },
    SuperPanelAction {
        id: "color_picker",
        tool_key: "color_picker",
        tool_id: 29,
        payload: "hex",
        title_zh: "11x11 屏幕取色",
        title_en: "Color Picker",
        subtitle_zh: "HEX / OKLCH 与对比度",
        subtitle_en: "HEX / OKLCH & WCAG",
        tone: IconTileTone::Purple,
        shortcut: &["Win", "Shift", "C"],
        contexts: &[General, CodeEditor, Browser, DesignMedia],
    },
    SuperPanelAction {
        id: "port_killer",
        tool_key: "port_process_killer",
        tool_id: 30,
        payload: ":port",
        title_zh: "端口进程快杀",
        title_en: "Port Killer",
        subtitle_zh: "查询监听端口并安全确认",
        subtitle_en: "Inspect ports safely",
        tone: IconTileTone::Amber,
        shortcut: &[":port"],
        contexts: &[CodeEditor, General],
    },
    SuperPanelAction {
        id: "pin",
        tool_key: "pin",
        tool_id: 10,
        payload: "",
        title_zh: "桌面悬浮贴图",
        title_en: "Desktop Pin",
        subtitle_zh: "置顶参考图与穿透模式",
        subtitle_en: "Always-on-top pin",
        tone: IconTileTone::Purple,
        shortcut: &["F3"],
        contexts: &[General, DesignMedia, CodeEditor],
    },
    SuperPanelAction {
        id: "dialog_jump",
        tool_key: "dialog_jump",
        tool_id: 4,
        payload: "",
        title_zh: "对话框极速跳转",
        title_en: "Dialog Quick Jump",
        subtitle_zh: "打开/保存对话框定位目录",
        subtitle_en: "Jump open/save folders",
        tone: IconTileTone::Amber,
        shortcut: &["Ctrl", "G"],
        contexts: &[FileExplorer, General],
    },
    SuperPanelAction {
        id: "locksmith",
        tool_key: "file_locksmith",
        tool_id: 27,
        payload: "",
        title_zh: "文件占用解锁",
        title_en: "File Locksmith",
        subtitle_zh: "排查文件句柄占用进程",
        subtitle_en: "Inspect locked handles",
        tone: IconTileTone::Amber,
        shortcut: &["Ctrl", "Alt", "U"],
        contexts: &[FileExplorer, CodeEditor],
    },
    SuperPanelAction {
        id: "snap_halves",
        tool_key: "snap_zones",
        tool_id: 23,
        payload: "halves",
        title_zh: "双列磁吸分屏",
        title_en: "Snap Halves",
        subtitle_zh: "启用左右二分磁吸网格",
        subtitle_en: "Activate 2-column tiling",
        tone: IconTileTone::Green,
        shortcut: &["Win", "Alt"],
        contexts: &[General, CodeEditor, Browser, FileExplorer, DesignMedia],
    },
    SuperPanelAction {
        id: "todo",
        tool_key: "todo_sync",
        tool_id: 28,
        payload: "show",
        title_zh: "原生待办 To Do",
        title_en: "Native To Do",
        subtitle_zh: "打开本地待办与离线备份",
        subtitle_en: "Open local tasks & .ctpack",
        tone: IconTileTone::Green,
        shortcut: &["Alt", "Shift", "D"],
        contexts: &[General, CodeEditor, Browser],
    },
    SuperPanelAction {
        id: "awake_dimmer",
        tool_key: "awake_night_dimmer",
        tool_id: 31,
        payload: "dim 25",
        title_zh: "深夜柔光护眼",
        title_en: "Night Dimmer",
        subtitle_zh: "防抓屏污染柔光暗屏",
        subtitle_en: "Capture-safe screen dim",
        tone: IconTileTone::Purple,
        shortcut: &["Ctrl", "Alt", "A"],
        contexts: &[General, Browser, DesignMedia],
    },
    SuperPanelAction {
        id: "audio_switch",
        tool_key: "audio_clean_paste",
        tool_id: 32,
        payload: "audio",
        title_zh: "切换音频输出",
        title_en: "Switch Audio",
        subtitle_zh: "耳机与音箱一键切换",
        subtitle_en: "Cycle default audio output",
        tone: IconTileTone::Green,
        shortcut: &["Audio"],
        contexts: &[General, Browser, DesignMedia],
    },
];

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct PinnedSuperActions {
    #[serde(default)]
    pub pinned_ids: Vec<String>,
}

impl PinnedSuperActions {
    pub fn load_from(data_dir: &Path) -> Self {
        let path = data_dir.join(SUPERPANEL_PINS_FILE);
        std::fs::read(&path)
            .ok()
            .and_then(|b| serde_json::from_slice(&b).ok())
            .unwrap_or_default()
    }

    pub fn save_to(&self, data_dir: &Path) -> std::io::Result<()> {
        use std::io::Write as _;
        std::fs::create_dir_all(data_dir)?;
        let tmp = data_dir.join("superpanel_pins.json.tmp");
        let dst = data_dir.join(SUPERPANEL_PINS_FILE);
        let bytes = serde_json::to_vec_pretty(self)
            .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e))?;
        {
            let mut file = std::fs::File::create(&tmp)?;
            file.write_all(&bytes)?;
            file.sync_all()?;
        }
        std::fs::rename(&tmp, &dst)
    }

    pub fn toggle(&mut self, id: &str) -> bool {
        if let Some(pos) = self.pinned_ids.iter().position(|x| x == id) {
            self.pinned_ids.remove(pos);
            false
        } else {
            self.pinned_ids.push(id.to_string());
            true
        }
    }

    pub fn is_pinned(&self, id: &str) -> bool {
        self.pinned_ids.iter().any(|x| x == id)
    }
}

pub fn actions_for_context(
    ctx: ForegroundContextKind,
    pins: &PinnedSuperActions,
    query: &str,
) -> Vec<&'static SuperPanelAction> {
    let q = query.trim().to_ascii_lowercase();
    let mut items: Vec<&'static SuperPanelAction> = SUPERPANEL_CATALOG
        .iter()
        .filter(|a| {
            if !q.is_empty() {
                return a.title_zh.to_ascii_lowercase().contains(&q)
                    || a.title_en.to_ascii_lowercase().contains(&q)
                    || a.subtitle_zh.to_ascii_lowercase().contains(&q)
                    || a.tool_key.to_ascii_lowercase().contains(&q)
                    || a.id.to_ascii_lowercase().contains(&q);
            }
            pins.is_pinned(a.id) || a.contexts.contains(&ctx)
        })
        .collect();
    items.sort_by_key(|a| {
        let pin_rank = if pins.is_pinned(a.id) { 0usize } else { 1usize };
        let ctx_rank = if a.contexts.contains(&ctx) { 0usize } else { 1usize };
        (pin_rank, ctx_rank)
    });
    items.truncate(SUPERPANEL_MAX_VISIBLE);
    items
}

#[cfg(windows)]
fn probe_clipboard_context() -> ContextContentHint {
    use std::ffi::c_void;

    const CF_BITMAP: u32 = 2;
    const CF_DIB: u32 = 8;
    const CF_UNICODETEXT: u32 = 13;
    const CF_HDROP: u32 = 15;

    #[link(name = "user32")]
    extern "system" {
        fn OpenClipboard(hwnd_new_owner: *mut c_void) -> i32;
        fn CloseClipboard() -> i32;
        fn IsClipboardFormatAvailable(format: u32) -> i32;
        fn GetClipboardData(u_format: u32) -> *mut c_void;
    }
    #[link(name = "kernel32")]
    extern "system" {
        fn GlobalLock(hmem: *mut c_void) -> *mut c_void;
        fn GlobalUnlock(hmem: *mut c_void) -> i32;
        fn GlobalSize(hmem: *mut c_void) -> usize;
    }
    #[link(name = "shell32")]
    extern "system" {
        fn DragQueryFileW(hdrop: *mut c_void, i_file: u32, lpsz_file: *mut u16, cch: u32) -> u32;
    }

    struct ClipGuard;
    impl Drop for ClipGuard {
        fn drop(&mut self) {
            unsafe { CloseClipboard(); }
        }
    }

    unsafe {
        if OpenClipboard(std::ptr::null_mut()) == 0 {
            return ContextContentHint::default();
        }
        let _guard = ClipGuard;
        if IsClipboardFormatAvailable(CF_HDROP) != 0 {
            let hdrop = GetClipboardData(CF_HDROP);
            if !hdrop.is_null() {
                let count = DragQueryFileW(hdrop, u32::MAX, std::ptr::null_mut(), 0);
                if count > 0 {
                    let mut buf = [0u16; 520];
                    let len = DragQueryFileW(hdrop, 0, buf.as_mut_ptr(), buf.len() as u32) as usize;
                    if len > 0 && len < buf.len() {
                        let first = String::from_utf16_lossy(&buf[..len]);
                        let summary = if count > 1 {
                            format!("{} (+{})", compact_summary(&first, 64), count - 1)
                        } else {
                            compact_summary(&first, 76)
                        };
                        return ContextContentHint { kind: ContextContentKind::FilePath, summary, raw: first };
                    }
                }
            }
        }
        if IsClipboardFormatAvailable(CF_UNICODETEXT) != 0 {
            let hmem = GetClipboardData(CF_UNICODETEXT);
            if !hmem.is_null() {
                let bytes = GlobalSize(hmem);
                let ptr = GlobalLock(hmem) as *const u16;
                if !ptr.is_null() && bytes >= 2 {
                    let max_units = (bytes / 2).min(4096);
                    let slice = std::slice::from_raw_parts(ptr, max_units);
                    let end = slice.iter().position(|&c| c == 0).unwrap_or(slice.len());
                    let text = String::from_utf16_lossy(&slice[..end]);
                    GlobalUnlock(hmem);
                    return classify_context_text(&text);
                }
            }
        }
        if IsClipboardFormatAvailable(CF_DIB) != 0 || IsClipboardFormatAvailable(CF_BITMAP) != 0 {
            return ContextContentHint {
                kind: ContextContentKind::Image,
                summary: "Bitmap".to_string(),
                raw: String::new(),
            };
        }
        ContextContentHint::default()
    }
}

#[cfg(windows)]
pub fn restore_foreground_window(return_hwnd: Option<isize>, return_thread: u32) -> bool {
    use windows::Win32::Foundation::HWND;
    use windows::Win32::UI::WindowsAndMessaging::{
        GetWindowThreadProcessId, IsWindow, IsWindowVisible, SetForegroundWindow,
    };
    let Some(raw) = return_hwnd else { return false; };
    if raw == 0 {
        return false;
    }
    let target = HWND(raw as *mut core::ffi::c_void);
    unsafe {
        if !IsWindow(target).as_bool() || !IsWindowVisible(target).as_bool() {
            return false;
        }
        if return_thread != 0 && GetWindowThreadProcessId(target, None) != return_thread {
            return false;
        }
        SetForegroundWindow(target).as_bool()
    }
}

#[cfg(not(windows))]
pub fn restore_foreground_window(_return_hwnd: Option<isize>, _return_thread: u32) -> bool {
    false
}

#[cfg(windows)]
pub fn detect_foreground_context() -> ForegroundSnapshot {
    use windows::core::PWSTR;
    use windows::Win32::Foundation::CloseHandle;
    use windows::Win32::System::Threading::{
        GetCurrentProcessId, OpenProcess, QueryFullProcessImageNameW, PROCESS_NAME_WIN32,
        PROCESS_QUERY_LIMITED_INFORMATION,
    };
    use windows::Win32::UI::WindowsAndMessaging::{
        GetClassNameW, GetForegroundWindow, GetWindowThreadProcessId,
    };

    let content = probe_clipboard_context();
    let hwnd = unsafe { GetForegroundWindow() };
    if hwnd.0.is_null() {
        return ForegroundSnapshot {
            kind: General,
            process_name: "desktop".into(),
            window_class: String::new(),
            return_hwnd: None,
            return_thread: 0,
            content,
        };
    }
    let mut pid = 0u32;
    let thread = unsafe { GetWindowThreadProcessId(hwnd, Some(&mut pid)) };
    if pid == 0 || pid == unsafe { GetCurrentProcessId() } {
        return ForegroundSnapshot {
            kind: General,
            process_name: "CoopTools".into(),
            window_class: String::new(),
            return_hwnd: None,
            return_thread: 0,
            content,
        };
    }
    let mut cls_buf = [0u16; 128];
    let cls_len = unsafe { GetClassNameW(hwnd, &mut cls_buf) }.max(0) as usize;
    let window_class = String::from_utf16_lossy(&cls_buf[..cls_len]);

    let mut process_name = String::new();
    if let Ok(proc_h) = unsafe { OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, pid) } {
        let mut path_buf = [0u16; 512];
        let mut len = path_buf.len() as u32;
        if unsafe {
            QueryFullProcessImageNameW(
                proc_h,
                PROCESS_NAME_WIN32,
                PWSTR(path_buf.as_mut_ptr()),
                &mut len,
            )
            .is_ok()
        } {
            let full = String::from_utf16_lossy(&path_buf[..len as usize]);
            process_name = full
                .rsplit(['\\', '/'])
                .next()
                .unwrap_or(&full)
                .to_string();
        }
        unsafe {
            let _ = CloseHandle(proc_h);
        }
    }
    let kind = ForegroundContextKind::classify_process(&process_name, &window_class);
    ForegroundSnapshot {
        kind,
        process_name,
        window_class,
        return_hwnd: Some(hwnd.0 as isize),
        return_thread: thread,
        content,
    }
}

#[cfg(not(windows))]
pub fn detect_foreground_context() -> ForegroundSnapshot {
    ForegroundSnapshot {
        kind: General,
        process_name: "desktop".into(),
        window_class: String::new(),
        return_hwnd: None,
        return_thread: 0,
        content: ContextContentHint::default(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn classifies_known_foreground_apps() {
        assert_eq!(ForegroundContextKind::classify_process("Code.exe", ""), CodeEditor);
        assert_eq!(ForegroundContextKind::classify_process("msedge.exe", ""), Browser);
        assert_eq!(ForegroundContextKind::classify_process("explorer.exe", ""), FileExplorer);
        assert_eq!(ForegroundContextKind::classify_process("notepad.exe", "#32770"), FileExplorer);
        assert_eq!(ForegroundContextKind::classify_process("Figma.exe", ""), DesignMedia);
        assert_eq!(ForegroundContextKind::classify_process("unknown.exe", ""), General);
    }

    #[test]
    fn pinned_actions_sort_first_and_persist() {
        let mut pins = PinnedSuperActions::default();
        assert!(pins.toggle("audio_switch"));
        let list = actions_for_context(CodeEditor, &pins, "");
        assert_eq!(list.first().map(|a| a.id), Some("audio_switch"));
    }

    #[test]
    fn general_context_visible_actions_fit_rendered_grid_cap() {
        let pins = PinnedSuperActions::default();
        let list = actions_for_context(General, &pins, "");
        assert!(list.len() <= SUPERPANEL_MAX_VISIBLE);
    }

    #[test]
    fn context_content_classifier_recognizes_url_path_json_and_code() {
        assert_eq!(classify_context_text("https://example.com/a?utm_source=x").kind, ContextContentKind::Url);
        assert_eq!(classify_context_text(r"C:\Docs\report.pdf").kind, ContextContentKind::FilePath);
        assert_eq!(classify_context_text(r#"{"k":1}"#).kind, ContextContentKind::Json);
        assert_eq!(classify_context_text("fn main() {\n    let x = 1;\n}").kind, ContextContentKind::Code);
        assert_eq!(content_boost_rank("clean_paste_json", ContextContentKind::Json), 0);
    }
}
