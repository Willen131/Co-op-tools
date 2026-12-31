// Purpose: Clipboard & TextExpander IPC protocol client, reply pipe reader, and Win32 NOACTIVATE helper.
// Entry: ClipboardEntry, ClipboardPageResponse, TextExpanderRule, read_clipboard_reply_pipe, apply_noactivate_style.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_client.rs (N-05 WRITE_LOCK).
// Ownership: Stateless request builders and bounded RAII reply pipe client; history stays in host.
// Thread: Reply pipe I/O runs on background threads only; never blocks UI thread or logs clipboard bodies.
// Failure: Returns io::Error / Result on pipe error or timeout; never replays commands or fakes items.

use std::collections::hash_map::RandomState;
use std::hash::{BuildHasher, Hasher};
use std::io::{self, Read};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};

pub const CLIPBOARD_REPLY_PIPE_PREFIX: &str = r"\\.\pipe\CoopTools.Clipboard.v1.";
pub const MAX_CLIPBOARD_REPLY_BYTES: usize = 1_048_576;
pub const CLIPBOARD_TOOL_ID: u16 = 20;
pub const TEXT_EXPANDER_TOOL_ID: u16 = 21;

static REQ_COUNTER: AtomicU64 = AtomicU64::new(1);

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ClipboardEntry {
    pub id: i64,
    #[serde(default)]
    pub kind: String,
    #[serde(default)]
    pub preview: String,
    #[serde(default)]
    pub name: String,
    #[serde(default)]
    pub pinned: bool,
    #[serde(default)]
    pub group: String,
    #[serde(default)]
    pub time: i64,
    #[serde(default)]
    pub width: u32,
    #[serde(default)]
    pub height: u32,
    #[serde(default, rename = "hasThumb")]
    pub has_thumb: bool,
    #[serde(default, rename = "fileCount")]
    pub file_count: u32,
    #[serde(default, rename = "parentDir")]
    pub parent_dir: String,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ClipboardDetailResponse {
    #[serde(default)]
    pub id: i64,
    #[serde(default)]
    pub kind: String,
    #[serde(default)]
    pub text: String,
    #[serde(default)]
    pub truncated: bool,
    #[serde(default)]
    pub width: u32,
    #[serde(default)]
    pub height: u32,
    #[serde(default, rename = "hasThumb")]
    pub has_thumb: bool,
    #[serde(default, rename = "thumbBase64")]
    pub thumb_base64: String,
    #[serde(default, rename = "previewBase64")]
    pub preview_base64: String,
    #[serde(default, rename = "firstFileName")]
    pub first_file_name: String,
    #[serde(default, rename = "fileCount")]
    pub file_count: u32,
    #[serde(default, rename = "parentDir")]
    pub parent_dir: String,
    #[serde(default)]
    pub paths: Vec<String>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ClipboardPageResponse {
    pub items: Vec<ClipboardEntry>,
    pub next: i64,
    pub queue: Vec<i64>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct TextExpanderRule {
    pub id: String,
    #[serde(default)]
    pub label: String,
    pub trigger: String,
    pub replacement: String,
    #[serde(default = "default_true")]
    pub enabled: bool,
    #[serde(default)]
    pub mode: i32,
    #[serde(default)]
    pub case_sensitive: bool,
    #[serde(default)]
    pub fullwidth_sensitive: bool,
    #[serde(default = "default_true")]
    pub keep_delimiter: bool,
}

fn default_true() -> bool {
    true
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct TextExpanderRulesResponse {
    pub items: Vec<TextExpanderRule>,
    pub macros: Vec<String>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct TextExpanderPreviewResponse {
    pub text: String,
    pub left: i64,
}

// Successful v1 frames omit "ok". An explicit failure always wins over any data fields.
pub(super) fn decode_reply<T: serde::de::DeserializeOwned>(bytes: &[u8]) -> io::Result<T> {
    #[derive(Deserialize)]
    struct Reply<T> {
        #[serde(default = "default_true")]
        ok: bool,
        #[serde(flatten)]
        data: T,
    }
    match serde_json::from_slice::<Reply<T>>(bytes) {
        Ok(reply) if reply.ok => Ok(reply.data),
        _ => Err(io::Error::new(io::ErrorKind::InvalidData, "invalid clipboard reply")),
    }
}

/// Generate a fresh 32-character lowercase hexadecimal request ID per contracts/clipboard.md.
pub fn next_request_hex32() -> String {
    let seq = REQ_COUNTER.fetch_add(1, Ordering::Relaxed);
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos() as u64)
        .unwrap_or(seq);
    let pid = std::process::id() as u64;
    let mut h1 = RandomState::new().build_hasher();
    h1.write_u64(seq);
    h1.write_u64(nanos);
    h1.write_u64(pid);
    let a = h1.finish();
    let mut h2 = RandomState::new().build_hasher();
    h2.write_u64(a.rotate_left(17) ^ seq);
    h2.write_u64(nanos.wrapping_mul(0x9E37_79B9_7F4A_7C15));
    let b = h2.finish();
    format!("{a:016x}{b:016x}")
}

/// Read the --host-pid launch argument when running under CoopTools.exe.
pub fn expected_host_pid() -> Option<u32> {
    let args: Vec<String> = std::env::args().collect();
    for (i, arg) in args.iter().enumerate() {
        if let Some(val) = arg.strip_prefix("--host-pid=") {
            return val.parse::<u32>().ok().filter(|n| *n > 0);
        }
        if arg == "--host-pid" {
            return args.get(i + 1).and_then(|v| v.parse::<u32>().ok()).filter(|n| *n > 0);
        }
    }
    None
}

pub(super) fn build_filtered_page_payload(
    cursor: i64, limit: u32, q: &str, filter: &str, request: &str,
) -> String {
    serde_json::json!({
        "op": "page",
        "cursor": cursor.max(0),
        "limit": limit.clamp(1, 100),
        "q": q,
        "filter": filter,
        "request": request,
    })
    .to_string()
}

pub fn build_item_op_payload(op: &str, id: i64) -> String {
    serde_json::json!({ "op": op, "id": id }).to_string()
}

pub fn build_detail_payload(id: i64, variant: &str, request: &str) -> String {
    serde_json::json!({
        "op": "detail",
        "id": id,
        "variant": variant,
        "request": request,
    })
    .to_string()
}

pub fn build_rename_payload(id: i64, name: &str) -> String {
    serde_json::json!({ "op": "rename", "id": id, "name": name }).to_string()
}

pub fn build_pin_payload(id: i64, pinned: bool) -> String {
    serde_json::json!({ "op": "pin", "id": id, "pinned": pinned }).to_string()
}

pub fn build_group_payload(id: i64, group: &str) -> String {
    serde_json::json!({ "op": "group", "id": id, "group": group }).to_string()
}

pub fn build_queue_payload(ids: &[i64]) -> String {
    serde_json::json!({ "op": "queue", "ids": ids }).to_string()
}

pub(super) const DELETE_BATCH: usize = 1000;

pub(super) fn sanitize_delete_ids(ids: &[i64]) -> Vec<i64> {
    let mut seen = std::collections::BTreeSet::new();
    let mut clean = Vec::with_capacity(ids.len().min(DELETE_BATCH));
    for &id in ids {
        if id > 0 && seen.insert(id) {
            clean.push(id);
            if clean.len() == DELETE_BATCH {
                break;
            }
        }
    }
    clean
}

pub fn build_delete_payload(ids: &[i64]) -> String {
    let clean = sanitize_delete_ids(ids);
    if clean.len() == 1 {
        serde_json::json!({ "op": "delete", "id": clean[0] }).to_string()
    } else {
        serde_json::json!({ "op": "delete", "ids": clean }).to_string()
    }
}

pub fn build_clear_payload(scope: &str, format: &str) -> String {
    serde_json::json!({
        "op": "clear",
        "scope": scope,
        "format": format,
    })
    .to_string()
}

pub fn build_rules_payload(request: &str) -> String {
    serde_json::json!({ "op": "rules", "request": request }).to_string()
}

pub fn build_save_rule_payload(rule: &TextExpanderRule) -> String {
    serde_json::json!({ "op": "save", "rule": rule }).to_string()
}

pub fn build_remove_rule_payload(id: &str) -> String {
    serde_json::json!({ "op": "remove", "id": id, "confirm": true }).to_string()
}

pub fn build_preview_payload(request: &str, replacement: &str, sample: &str) -> String {
    serde_json::json!({
        "op": "preview",
        "request": request,
        "replacement": replacement,
        "sample": sample,
    })
    .to_string()
}

pub fn read_length_prefixed_json<R: Read>(reader: &mut R) -> io::Result<Vec<u8>> {
    let mut len_buf = [0u8; 4];
    reader.read_exact(&mut len_buf)?;
    let len = u32::from_le_bytes(len_buf) as usize;
    if len == 0 || len > MAX_CLIPBOARD_REPLY_BYTES {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "clipboard reply frame size out of bounds",
        ));
    }
    let mut body = vec![0u8; len];
    reader.read_exact(&mut body)?;
    if body.contains(&0) {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "clipboard reply contains NUL byte",
        ));
    }
    Ok(body)
}

/// Connect to \\.\pipe\CoopTools.Clipboard.v1.<request> with SECURITY_IDENTIFICATION,
/// validate server PID against --host-pid when hosted, and read bounded UTF-8 JSON within 5s.
pub fn read_clipboard_reply_pipe(
    request: &str,
    expected_pid: Option<u32>,
    timeout: Duration,
) -> io::Result<Vec<u8>> {
    if request.len() != 32 || !request.bytes().all(|b| b.is_ascii_hexdigit()) {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "invalid 32-hex request id",
        ));
    }
    let path = format!("{CLIPBOARD_REPLY_PIPE_PREFIX}{request}");
    let file = crate::pipe::connect(&path, expected_pid, true)?;
    let mut timed = crate::pipe::TimedPipe(file, Instant::now() + timeout);
    read_length_prefixed_json(&mut timed)
}

#[cfg(windows)]
mod win_drawer {
    use windows::Win32::Foundation::{HANDLE, HWND};
    use windows::Win32::UI::WindowsAndMessaging::{
        GetWindowLongPtrW, IsWindowVisible, SetPropW, SetWindowLongPtrW, SetWindowPos, ShowWindow,
        GWL_EXSTYLE, HWND_TOPMOST, SWP_FRAMECHANGED, SWP_NOACTIVATE, SWP_NOMOVE, SWP_NOSIZE,
        SWP_NOZORDER, SWP_SHOWWINDOW, SW_SHOWNOACTIVATE, WS_EX_NOACTIVATE, WS_EX_TOPMOST,
    };

    fn mark_drawer(hwnd: HWND) {
        // The native host also checks the owning process before hiding this window.
        unsafe { let _ = SetPropW(hwnd, windows::core::w!("CoopTools.ClipboardDrawer"), HANDLE(hwnd.0)); }
    }

    pub fn allow_activation(title: &str, resident: Option<HWND>) {
        if let Some(hwnd) = resident.or_else(|| crate::win32_host::own_window(title)) {
            mark_drawer(hwnd);
            unsafe {
                let ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                if ex & WS_EX_NOACTIVATE.0 as isize != 0 {
                    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & !(WS_EX_NOACTIVATE.0 as isize));
                }
                // The resident drawer already has a placement. Reveal before
                // scheduling focus so a busy renderer cannot defer visibility.
                if resident.is_some() && !IsWindowVisible(hwnd).as_bool() {
                    let _ = ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                }
            }
        }
    }
    pub fn apply_noactivate_style(title: &str, placement: Option<[i32; 4]>) -> bool {
        let Some(hwnd) = crate::win32_host::own_window(title) else {
            return false;
        };
        mark_drawer(hwnd);
        unsafe {
            let ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            let want = (WS_EX_NOACTIVATE.0 as isize) | (WS_EX_TOPMOST.0 as isize);
            if (ex & want) != want {
                SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | want);
                let _ = SetWindowPos(
                    hwnd,
                    None,
                    0,
                    0,
                    0,
                    0,
                    SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED,
                );
            }
            if !IsWindowVisible(hwnd).as_bool() {
                if let Some([x, y, w, h]) = placement {
                    use windows::Win32::Foundation::RECT;
                    use windows::Win32::UI::WindowsAndMessaging::{GetClientRect, GetWindowRect};
                    let (mut client, mut outer) = (RECT::default(), RECT::default());
                    if GetClientRect(hwnd, &mut client).is_err() || GetWindowRect(hwnd, &mut outer).is_err() {
                        return false;
                    }
                    let extra_w = outer.right - outer.left - client.right;
                    let extra_h = outer.bottom - outer.top - client.bottom;
                    let _ = SetWindowPos(hwnd, HWND_TOPMOST, x - extra_w / 2, y - extra_h / 2,
                        w + extra_w, h + extra_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    return IsWindowVisible(hwnd).as_bool();
                }
                let _ = ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                let _ = SetWindowPos(
                    hwnd,
                    HWND_TOPMOST,
                    0,
                    0,
                    0,
                    0,
                    SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW,
                );
            }
        }
        true
    }

    pub fn is_main_window_visible() -> bool {
        crate::win32_host::own_window(crate::win32_host::MAIN_WINDOW_TITLE)
            .is_some_and(|hwnd| unsafe { IsWindowVisible(hwnd).as_bool() })
    }
}

pub fn apply_acrylic_to_own_window(title: &str, dark: bool) -> bool {
    crate::win32_host::apply_acrylic_to_own_window(title, dark)
}

// A resident window's cached GPUI mouse position can predate its last hide.
pub(super) fn cursor_on_reveal(window: &gpui_kit::Window, cx: &gpui_kit::App) -> gpui_kit::Point<gpui_kit::Pixels> {
    #[cfg(windows)]
    if let Some(hwnd) = crate::standby::hwnd_of(window.window_handle().window_id(), cx)
        .or_else(|| crate::win32_host::own_window(super::CLIPBOARD_WINDOW_TITLE))
    {
        use windows::Win32::{Foundation::POINT, Graphics::Gdi::ScreenToClient, UI::WindowsAndMessaging::GetCursorPos};
        let mut pos = POINT::default();
        if unsafe { GetCursorPos(&mut pos).is_ok() && ScreenToClient(hwnd, &mut pos).as_bool() } {
            let scale = window.scale_factor();
            return gpui_kit::point(gpui_kit::px(pos.x as f32 / scale), gpui_kit::px(pos.y as f32 / scale));
        }
    }
    window.mouse_position()
}

// Placement starts without activation. Clear WS_EX_NOACTIVATE before
// focusing the search field so the drawer receives keys and IME input.
pub(super) fn activate_editor(title: &str, window: &mut gpui_kit::Window, cx: &mut gpui_kit::App) {
    #[cfg(windows)]
    win_drawer::allow_activation(title, crate::standby::hwnd_of(window.window_handle().window_id(), cx));
    crate::standby::reveal_search(window, cx);
}
pub fn apply_noactivate_style(title: &str) -> bool {
    show_new_drawer(title, None)
}

pub(super) fn show_new_drawer(title: &str, placement: Option<[i32; 4]>) -> bool {
    #[cfg(windows)]
    {
        win_drawer::apply_noactivate_style(title, placement)
    }
    #[cfg(not(windows))]
    {
        let _ = (title, placement);
        false
    }
}

pub fn is_main_window_visible() -> bool {
    #[cfg(windows)]
    {
        win_drawer::is_main_window_visible()
    }
    #[cfg(not(windows))]
    {
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn request_id_is_32_hex_and_unique() {
        let a = next_request_hex32();
        let b = next_request_hex32();
        assert_eq!(a.len(), 32);
        assert!(a.bytes().all(|c| c.is_ascii_hexdigit()));
        assert_ne!(a, b);
    }

    #[test]
    fn page_and_rule_payloads_match_contract() {
        let p = build_filtered_page_payload(0, 40, "rust", "image", "0123456789abcdef0123456789abcdef");
        let v: serde_json::Value = serde_json::from_str(&p).unwrap();
        assert_eq!(v["op"], "page");
        assert_eq!(v["limit"], 40);
        assert_eq!(v["q"], "rust");
        assert_eq!(v["filter"], "image");
        let rm = build_remove_rule_payload("sig");
        let rv: serde_json::Value = serde_json::from_str(&rm).unwrap();
        assert_eq!(rv["op"], "remove");
        assert_eq!(rv["confirm"], true);
    }

    #[test]
    fn errors_and_incomplete_frames_never_become_empty_successes() {
        for data in [
            r#"{"ok":false,"error":"read_failed"}"#,
            r#"{"ok":false,"items":[],"next":0,"queue":[],"macros":[],"text":"","left":0}"#,
            r#"{"ok":true}"#, "{}", "[]", "{",
        ] {
            assert!(decode_reply::<ClipboardPageResponse>(data.as_bytes()).is_err());
            assert!(decode_reply::<TextExpanderRulesResponse>(data.as_bytes()).is_err());
            assert!(decode_reply::<TextExpanderPreviewResponse>(data.as_bytes()).is_err());
        }
        assert!(decode_reply::<TextExpanderRulesResponse>(br#"{"items":[],"macros":[]}"#).is_ok());
        assert!(decode_reply::<TextExpanderPreviewResponse>(br#"{"text":"","left":0}"#).is_ok());
    }

    #[test]
    fn length_prefixed_frame_rejects_oversized_and_nul() {
        let mut bad_nul = Vec::new();
        bad_nul.extend_from_slice(&4u32.to_le_bytes());
        bad_nul.extend_from_slice(b"a\0bc");
        assert!(read_length_prefixed_json(&mut &bad_nul[..]).is_err());

        let ok_body = br#"{"items":[],"next":0,"queue":[]}"#;
        let mut frame = Vec::new();
        frame.extend_from_slice(&(ok_body.len() as u32).to_le_bytes());
        frame.extend_from_slice(ok_body);
        let decoded = read_length_prefixed_json(&mut &frame[..]).unwrap();
        let parsed: ClipboardPageResponse = decode_reply(&decoded).unwrap();
        assert!(parsed.items.is_empty());
    }

    #[test]
    fn extended_entry_and_detail_payload_match_contract_v3() {
        let legacy = br#"{"id":1,"kind":"text","preview":"hi","name":"","pinned":false,"group":"","time":100}"#;
        let legacy_entry: ClipboardEntry = serde_json::from_slice(legacy).unwrap();
        assert_eq!((legacy_entry.width, legacy_entry.height, legacy_entry.has_thumb), (0, 0, false));
        assert_eq!(legacy_entry.file_count, 0);
        assert!(legacy_entry.parent_dir.is_empty());

        let v3 = br#"{"id":12,"kind":"png","preview":"","name":"","pinned":true,"group":"shot","time":200,"width":1920,"height":1080,"hasThumb":true,"fileCount":0,"parentDir":""}"#;
        let img_entry: ClipboardEntry = serde_json::from_slice(v3).unwrap();
        assert_eq!((img_entry.width, img_entry.height, img_entry.has_thumb), (1920, 1080, true));

        let req = build_detail_payload(12, "thumb", "0123456789abcdef0123456789abcdef");
        let rv: serde_json::Value = serde_json::from_str(&req).unwrap();
        assert_eq!(rv["op"], "detail");
        assert_eq!(rv["id"], 12);
        assert_eq!(rv["variant"], "thumb");
        assert_eq!(rv["request"], "0123456789abcdef0123456789abcdef");

        let ok_img = br#"{"id":12,"kind":"png","width":1920,"height":1080,"hasThumb":true,"thumbBase64":"AAAA","previewBase64":"BBBB"}"#;
        let detail: ClipboardDetailResponse = decode_reply(ok_img).unwrap();
        assert_eq!((detail.id, detail.width, detail.height, detail.has_thumb), (12, 1920, 1080, true));
        assert_eq!((detail.thumb_base64.as_str(), detail.preview_base64.as_str()), ("AAAA", "BBBB"));

        let ok_files = br#"{"id":8,"kind":"files","firstFileName":"report.pdf","fileCount":3,"parentDir":"F:\\Docs","paths":["F:\\Docs\\report.pdf"],"truncated":false}"#;
        let fd: ClipboardDetailResponse = decode_reply(ok_files).unwrap();
        assert_eq!((fd.first_file_name.as_str(), fd.file_count, fd.paths.len()), ("report.pdf", 3, 1));

        assert!(decode_reply::<ClipboardDetailResponse>(br#"{"ok":false,"error":"not_found"}"#).is_err());
    }

    #[test]
    fn legacy_page_preserves_seven_fields_cursor_and_queue() {
        let json = r#"{"items":[{"id":17,"kind":"files","preview":"F:\\资料\\old.txt",
            "name":"旧记录","pinned":true,"group":"work","time":1700000001}],
            "next":4503599627370503,"queue":[17,9,17]}"#;
        let page: ClipboardPageResponse = decode_reply(json.as_bytes()).unwrap();
        assert_eq!(page.next, (1_i64 << 52) + 7);
        assert_eq!(page.queue, vec![17, 9, 17]);
        assert_eq!(page.items, vec![ClipboardEntry {
            id: 17,
            kind: "files".into(),
            preview: r"F:\资料\old.txt".into(),
            name: "旧记录".into(),
            pinned: true,
            group: "work".into(),
            time: 1700000001,
            width: 0,
            height: 0,
            has_thumb: false,
            file_count: 0,
            parent_dir: String::new(),
        }]);
    }

    #[test]
    fn extended_page_applies_metadata_only_to_its_own_row() {
        let page: ClipboardPageResponse = decode_reply(br#"{"items":[
            {"id":8,"kind":"dib","width":640,"height":608,"hasThumb":true},
            {"id":7,"kind":"files","fileCount":39,"parentDir":"F:\\Docs"},
            {"id":6,"kind":"png","hasThumb":false}
        ],"next":0,"queue":[]}"#).unwrap();
        assert_eq!(page.items.len(), 3);
        let image = &page.items[0];
        assert_eq!((image.width, image.height, image.has_thumb), (640, 608, true));
        assert_eq!(image.file_count, 0);
        let files = &page.items[1];
        assert_eq!((files.file_count, files.parent_dir.as_str()), (39, r"F:\Docs"));
        assert!(!files.has_thumb);
        let missing = &page.items[2];
        assert_eq!((missing.width, missing.height, missing.has_thumb), (0, 0, false));
        assert!(missing.parent_dir.is_empty());
    }

    #[test]
    fn detail_decodes_independent_image_fields_and_truncation() {
        for (json, thumb, preview) in [
            (r#"{"id":4,"kind":"dib","hasThumb":true,"thumbBase64":"AQ=="}"#, "AQ==", ""),
            (r#"{"id":4,"kind":"dib","hasThumb":true,"previewBase64":"Ag=="}"#, "", "Ag=="),
        ] {
            let detail: ClipboardDetailResponse = decode_reply(json.as_bytes()).unwrap();
            assert_eq!((detail.id, detail.kind.as_str(), detail.has_thumb), (4, "dib", true));
            assert_eq!(detail.thumb_base64, thumb);
            assert_eq!(detail.preview_base64, preview);
            assert!(detail.text.is_empty() && detail.paths.is_empty());
        }
        for kind in ["text", "html", "rtf"] {
            let json = serde_json::json!({"id":3,"kind":kind,"text":"摘要\n📝","truncated":true});
            let detail: ClipboardDetailResponse = decode_reply(json.to_string().as_bytes()).unwrap();
            assert_eq!((detail.kind.as_str(), detail.text.as_str()), (kind, "摘要\n📝"));
            assert!(detail.truncated && detail.preview_base64.is_empty());
        }
        let files: ClipboardDetailResponse = decode_reply(br#"{"id":5,"kind":"files",
            "firstFileName":"a","parentDir":"D:\\","fileCount":39,"truncated":true,
            "paths":["D:\\a","D:\\b"]}"#).unwrap();
        assert_eq!((files.file_count, files.parent_dir.as_str()), (39, "D:\\"));
        assert_eq!(files.paths, vec![r"D:\a", r"D:\b"]);
        assert!(files.truncated);
        assert!(decode_reply::<ClipboardDetailResponse>(
            br#"{"id":4,"ok":false,"error":"invalid_data","thumbBase64":"AQ=="}"#
        ).is_err());
    }

    #[test]
    fn delete_payload_formats_single_batch_dedup_invalid_and_cap() {
        let single: serde_json::Value = serde_json::from_str(&build_delete_payload(&[42])).unwrap();
        assert_eq!(single["op"], "delete");
        assert_eq!(single["id"], 42);
        assert!(single.get("ids").is_none());

        let dedup_single: serde_json::Value =
            serde_json::from_str(&build_delete_payload(&[0, -7, 42, 42])).unwrap();
        assert_eq!(dedup_single["op"], "delete");
        assert_eq!(dedup_single["id"], 42);
        assert!(dedup_single.get("ids").is_none());

        let multi: serde_json::Value =
            serde_json::from_str(&build_delete_payload(&[10, -1, 5, 10, 0, 8])).unwrap();
        assert_eq!(multi["op"], "delete");
        assert!(multi.get("id").is_none());
        assert_eq!(multi["ids"], serde_json::json!([10, 5, 8]));

        let empty: serde_json::Value = serde_json::from_str(&build_delete_payload(&[])).unwrap();
        assert_eq!(empty["op"], "delete");
        assert_eq!(empty["ids"], serde_json::json!([]));
        assert!(sanitize_delete_ids(&[0, -1, -99]).is_empty());

        let over: Vec<i64> = (1..=1250).collect();
        let capped: serde_json::Value = serde_json::from_str(&build_delete_payload(&over)).unwrap();
        let arr = capped["ids"].as_array().unwrap();
        assert_eq!(arr.len(), 1000);
        assert_eq!(arr.first().unwrap(), 1);
        assert_eq!(arr.last().unwrap(), 1000);
    }

    #[test]
    fn clear_payload_encodes_all_scopes_and_formats() {
        for scope in ["all", "1h", "today", "older_7d"] {
            for format in ["all", "text", "image", "files"] {
                let raw = build_clear_payload(scope, format);
                let v: serde_json::Value = serde_json::from_str(&raw).unwrap();
                assert_eq!(v["op"], "clear");
                assert_eq!(v["scope"], scope);
                assert_eq!(v["format"], format);
            }
        }
        let unknown: serde_json::Value =
            serde_json::from_str(&build_clear_payload("bad_scope", "bad_fmt")).unwrap();
        assert_eq!(unknown["op"], "clear");
        assert_eq!(unknown["scope"], "bad_scope");
        assert_eq!(unknown["format"], "bad_fmt");
    }
}
