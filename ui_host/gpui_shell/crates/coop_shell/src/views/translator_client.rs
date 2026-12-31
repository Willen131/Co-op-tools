// Purpose: OCR (12) and Translate (13) IPC payloads, directory-watch result reader, and settings URI guard.
// Entry: OcrTranslateResult, EngineTranslation, OcrBlock, JobWatcher, build_text_translate_payload, open_region_settings.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/translator_client.rs (N-05 WRITE_LOCK).
// Ownership: Owns RAII Win32 change-notification & cancel handles; cleans up caller-owned job folders.
// Thread: Directory change watcher runs on background threads only; zero UI blocking or network I/O here.
// Failure: Never infers success from intermediate files; rejects non-local paths and invalid settings URIs.

use std::collections::{BTreeMap, HashSet};
use std::collections::hash_map::RandomState;
use std::hash::{BuildHasher, Hasher};
use std::io;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};

pub const OCR_TOOL_ID: u16 = 12;
pub const TRANSLATE_TOOL_ID: u16 = 13;
pub const REGION_LANGUAGE_URI: &str = "ms-settings:regionlanguage";
pub const MAX_RESULT_JSON_BYTES: usize = 4 * 1024 * 1024;

static JOB_SEQ: AtomicU64 = AtomicU64::new(1);

#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
pub struct OcrBlock {
    #[serde(default)]
    pub text: String,
    #[serde(default)]
    pub x: f64,
    #[serde(default)]
    pub y: f64,
    #[serde(default)]
    pub width: f64,
    #[serde(default)]
    pub height: f64,
    #[serde(default)]
    pub confidence: f64,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct EngineTranslation {
    #[serde(default)]
    pub engine: String,
    #[serde(default)]
    pub lines: Vec<String>,
    #[serde(default)]
    pub error: String,
}

#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
pub struct OcrTranslateResult {
    #[serde(default)]
    pub status: String,
    #[serde(default)]
    pub error: String,
    #[serde(default)]
    pub hresult: Option<i64>,
    #[serde(default)]
    pub message: String,
    #[serde(default)]
    pub settings: String,
    #[serde(default)]
    pub backend: String,
    #[serde(default)]
    pub fallback: String,
    #[serde(default)]
    pub width: u32,
    #[serde(default)]
    pub height: u32,
    #[serde(default)]
    pub text: String,
    #[serde(default)]
    pub blocks: Vec<OcrBlock>,
    #[serde(default)]
    pub markdown: String,
    #[serde(default)]
    pub selected: String,
    #[serde(default)]
    pub overlay: String,
    #[serde(default)]
    pub translations: Vec<EngineTranslation>,
}

/// Generate a fresh unique job id matching [A-Za-z0-9_-]{1,64} per contracts/ocr.md.
pub fn next_job_id(prefix: &str) -> String {
    let seq = JOB_SEQ.fetch_add(1, Ordering::Relaxed);
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos() as u64)
        .unwrap_or(seq);
    let mut h = RandomState::new().build_hasher();
    h.write_u64(seq);
    h.write_u64(nanos);
    h.write_u32(std::process::id());
    let clean_prefix: String = prefix
        .chars()
        .filter(|c| c.is_ascii_alphanumeric() || *c == '_' || *c == '-')
        .take(16)
        .collect();
    let tag = if clean_prefix.is_empty() {
        "job".to_string()
    } else {
        clean_prefix
    };
    format!("{tag}_{seq}_{:08x}", h.finish() as u32)
}

pub fn job_dir_for(data_dir: &Path, job_id: &str) -> PathBuf {
    data_dir.join("ocr").join("jobs").join(format!("job-{job_id}"))
}

pub fn is_valid_local_image_path(path: &str) -> bool {
    let trimmed = path.trim();
    let bytes = trimmed.as_bytes();
    if bytes.len() < 4 || bytes.contains(&0) {
        return false;
    }
    if !bytes[0].is_ascii_alphabetic() || bytes[1] != b':' {
        return false;
    }
    if bytes[2] != b'\\' && bytes[2] != b'/' {
        return false;
    }
    if trimmed[2..].contains(':') {
        return false;
    }
    true
}

/// Parse user-entered glossary lines ("KEY=VALUE" or "KEY: VALUE") into a deterministic map.
pub fn parse_glossary_lines(raw: &str) -> BTreeMap<String, String> {
    let mut map = BTreeMap::new();
    for line in raw.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty() || trimmed.starts_with('#') {
            continue;
        }
        let split = trimmed
            .split_once('=')
            .or_else(|| trimmed.split_once(':'));
        if let Some((k, v)) = split {
            let key = k.trim();
            let val = v.trim();
            if !key.is_empty() && !val.is_empty() {
                map.insert(key.to_string(), val.to_string());
            }
        }
    }
    map
}

pub const ALL_TRANSLATE_ENGINES: [&str; 6] = [
    "glossary",
    "web",
    "index_translate",
    "google",
    "deepl",
    "openai",
];
pub const MAX_ENGINES_PER_REQUEST: usize = 4;

pub fn is_valid_engine(name: &str) -> bool {
    matches!(
        name,
        "glossary" | "web" | "index_translate" | "google" | "deepl" | "openai"
    )
}

pub fn is_online_engine(name: &str) -> bool {
    matches!(name, "web" | "index_translate" | "google" | "deepl" | "openai")
}

pub fn deduplicate_engines(raw: &[&str]) -> Vec<String> {
    let mut seen = HashSet::new();
    let mut out = Vec::new();
    for &name in raw {
        if is_valid_engine(name) && seen.insert(name) {
            out.push(name.to_string());
        }
    }
    if out.is_empty() {
        out.push("glossary".to_string());
    }
    out
}

fn is_cjk_no_space(ch: char) -> bool {
    matches!(
        ch as u32,
        0x3000..=0x303F
            | 0x3040..=0x309F
            | 0x30A0..=0x30FF
            | 0x31F0..=0x31FF
            | 0x3400..=0x4DBF
            | 0x4E00..=0x9FFF
            | 0xF900..=0xFAFF
            | 0xFF01..=0xFF60
            | 0xFFE0..=0xFFE6
    )
}

/// Join wrapped lines without inserting spaces between CJK glyphs and de-hyphenating Latin wraps.
pub fn merge_lines_smart(raw: &str) -> String {
    let mut out = String::with_capacity(raw.len());
    for line in raw.lines().map(str::trim).filter(|s| !s.is_empty()) {
        if out.is_empty() {
            out.push_str(line);
            continue;
        }
        let Some(next_ch) = line.chars().next() else {
            continue;
        };
        let mut rev = out.chars().rev();
        let prev_ch = rev.next().unwrap_or(' ');
        let before_prev = rev.next();
        if (prev_ch == '-' || prev_ch == '\u{00AD}')
            && before_prev.is_some_and(|c| c.is_ascii_alphabetic())
            && next_ch.is_ascii_lowercase()
        {
            out.pop();
        } else if !is_cjk_no_space(prev_ch) && !is_cjk_no_space(next_ch) {
            out.push(' ');
        }
        out.push_str(line);
    }
    out
}

pub fn build_text_translate_payload(
    job_id: &str,
    text: &str,
    source_lang: &str,
    target_lang: &str,
    engines: &[&str],
    glossary: &BTreeMap<String, String>,
    online_allowed: bool,
) -> String {
    let mut list = deduplicate_engines(engines);
    list.truncate(MAX_ENGINES_PER_REQUEST);
    let wants_online = online_allowed && list.iter().any(|e| is_online_engine(e));
    let mut obj = serde_json::json!({
        "id": job_id,
        "text": text,
        "language": source_lang,
        "target": target_lang,
        "engines": list,
        "online": wants_online,
    });
    if wants_online {
        obj["userConfirmedOutbound"] = serde_json::Value::Bool(true);
    }
    if !glossary.is_empty() {
        obj["glossary"] = serde_json::to_value(glossary).unwrap_or(serde_json::Value::Null);
    }
    obj.to_string()
}

pub fn build_ocr_payload(
    job_id: &str,
    image_path: &str,
    language: &str,
    engine: &str,
    tier: &str,
) -> String {
    serde_json::json!({
        "id": job_id,
        "image": image_path.trim().replace('\\', "/"),
        "language": language,
        "engine": engine,
        "tier": tier,
    })
    .to_string()
}

pub fn build_image_translate_payload(
    job_id: &str,
    image_path: &str,
    source_lang: &str,
    target_lang: &str,
    ocr_engine: &str,
    tier: &str,
    engines: &[&str],
    glossary: &BTreeMap<String, String>,
    online_allowed: bool,
) -> String {
    let mut list = deduplicate_engines(engines);
    list.truncate(MAX_ENGINES_PER_REQUEST);
    let wants_online = online_allowed && list.iter().any(|e| is_online_engine(e));
    let mut obj = serde_json::json!({
        "id": job_id,
        "image": image_path.trim().replace('\\', "/"),
        "language": source_lang,
        "target": target_lang,
        // The OCR host owns the selection's physical bounds. It dispatches
        // translated.png to Pin once and restores the original 1:1 rectangle.
        "pin": true,
        "engine": ocr_engine,
        "tier": tier,
        "engines": list,
        "online": wants_online,
    });
    if wants_online {
        obj["userConfirmedOutbound"] = serde_json::Value::Bool(true);
    }
    if !glossary.is_empty() {
        obj["glossary"] = serde_json::to_value(glossary).unwrap_or(serde_json::Value::Null);
    }
    obj.to_string()
}

/// Monotonic generation guard preventing cancelled or superseded async jobs from overwriting current UI state.
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub struct JobGeneration(u64);

impl JobGeneration {
    pub fn begin(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(1);
        self.0
    }

    pub fn invalidate(&mut self) {
        self.0 = self.0.wrapping_add(1);
    }

    pub fn is_current(&self, generation: u64) -> bool {
        self.0 == generation
    }
}

/// Resolve an overlay filename strictly inside `job_dir`, rejecting traversal or path separators.
pub fn resolve_safe_overlay_path(job_dir: &Path, overlay: &str) -> Option<PathBuf> {
    if overlay.is_empty()
        || overlay.contains(['/', '\\', ':', '\0'])
        || overlay == "."
        || overlay == ".."
    {
        return None;
    }
    let path = job_dir.join(overlay);
    path.is_file().then_some(path)
}

/// Remove caller-owned job directory safely (only under `<data_dir>/ocr/jobs/job-*`).
pub fn cleanup_job_dir(data_dir: &Path, job_dir: &Path) {
    let jobs_root = data_dir.join("ocr").join("jobs");
    if job_dir.parent() == Some(jobs_root.as_path()) {
        if let Some(name) = job_dir.file_name().and_then(|s| s.to_str()) {
            if name.starts_with("job-") {
                let _ = std::fs::remove_dir_all(job_dir);
            }
        }
    }
}

fn is_ordinary_entry(path: &Path, expect_dir: bool) -> bool {
    let Ok(meta) = std::fs::symlink_metadata(path) else {
        return false;
    };
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        const REPARSE_POINT: u32 = 0x0400;
        if (meta.file_attributes() & REPARSE_POINT) != 0 {
            return false;
        }
    }
    if expect_dir { meta.is_dir() } else { meta.is_file() }
}

fn is_uuid_segment(name: &str) -> bool {
    name.len() == 36
        && name.bytes().enumerate().all(|(i, b)| match i {
            8 | 13 | 18 | 23 => b == b'-',
            _ => b.is_ascii_hexdigit(),
        })
}

/// Strictly recognizes only an isolated WU02 fixture staging tree; always false in production.
pub fn is_wu02_isolated_fixture(data_dir: &Path) -> bool {
    let Some(data_name) = data_dir.file_name().and_then(|s| s.to_str()) else { return false; };
    let Some(portable) = data_dir.parent() else { return false; };
    let Some(palette) = portable.parent() else { return false; };
    let Some(run) = palette.parent() else { return false; };
    let Some(wu02) = run.parent() else { return false; };
    let Some(build) = wu02.parent() else { return false; };
    let palette_ok = matches!(
        palette.file_name().and_then(|s| s.to_str()),
        Some("clay-light" | "clay-dark" | "blue-light" | "blue-dark")
    );
    if data_name != "data"
        || portable.file_name().and_then(|s| s.to_str()) != Some("portable")
        || !palette_ok
        || !run.file_name().and_then(|s| s.to_str()).is_some_and(is_uuid_segment)
        || wu02.file_name().and_then(|s| s.to_str()) != Some("wu02")
        || build.file_name().and_then(|s| s.to_str()) != Some(".build")
    {
        return false;
    }
    [build, wu02, run, palette, portable, data_dir]
        .into_iter()
        .all(|dir| is_ordinary_entry(dir, true))
        && is_ordinary_entry(&portable.join("portable.flag"), false)
        && is_ordinary_entry(&data_dir.join("pure_offline.flag"), false)
        && is_ordinary_entry(&data_dir.join("search-fixture.flag"), false)
}

/// Remove a consumed job directory; in isolated WU02 fixtures only, wait event-driven (<=250ms)
/// while the read-only ResultWatch holds its zero-byte DELETE_ON_CLOSE latch.
pub fn cleanup_job_dir_after_read(data_dir: &Path, job_dir: &Path) {
    if is_wu02_isolated_fixture(data_dir) {
        let ocr_root = data_dir.join("ocr");
        let jobs_root = ocr_root.join("jobs");
        let latch = jobs_root.join(".result_watch.latch");
        if is_ordinary_entry(&ocr_root, true)
            && is_ordinary_entry(&jobs_root, true)
            && is_ordinary_entry(&latch, false)
        {
            #[cfg(windows)]
            win_watch::wait_until_file_gone(&jobs_root, &latch, Duration::from_millis(250));
            #[cfg(not(windows))]
            let _ = latch;
        }
    }
    cleanup_job_dir(data_dir, job_dir);
}

#[derive(Clone)]
pub struct CancelFlag {
    cancelled: Arc<AtomicBool>,
    #[cfg(windows)]
    event_raw: Arc<win_watch::CancelEvent>,
}

impl CancelFlag {
    pub fn new() -> io::Result<Self> {
        Ok(Self {
            cancelled: Arc::new(AtomicBool::new(false)),
            #[cfg(windows)]
            event_raw: Arc::new(win_watch::CancelEvent::new()?),
        })
    }

    pub fn cancel(&self) {
        self.cancelled.store(true, Ordering::SeqCst);
        #[cfg(windows)]
        self.event_raw.signal();
    }

    pub fn is_cancelled(&self) -> bool {
        self.cancelled.load(Ordering::SeqCst)
    }
}

#[cfg(windows)]
mod win_watch {
    use std::ffi::c_void;
    use std::io;
    use std::path::Path;
    use std::ptr::null_mut;
    use std::time::{Duration, Instant};

    type Handle = *mut c_void;
    const INVALID_HANDLE: Handle = (-1isize) as Handle;
    const FILE_NOTIFY_CHANGE_FILE_NAME: u32 = 0x0000_0001;
    const FILE_NOTIFY_CHANGE_DIR_NAME: u32 = 0x0000_0002;
    const FILE_NOTIFY_CHANGE_LAST_WRITE: u32 = 0x0000_0010;
    const WAIT_OBJECT_0: u32 = 0x0000_0000;
    const WAIT_TIMEOUT: u32 = 0x0000_0102;

    #[link(name = "kernel32")]
    extern "system" {
        fn CreateEventW(sa: *mut c_void, manual: i32, initial: i32, name: *const u16) -> Handle;
        fn SetEvent(h: Handle) -> i32;
        fn CloseHandle(h: Handle) -> i32;
        fn FindFirstChangeNotificationW(path: *const u16, watch_subtree: i32, filter: u32) -> Handle;
        fn FindNextChangeNotification(h: Handle) -> i32;
        fn FindCloseChangeNotification(h: Handle) -> i32;
        fn WaitForSingleObject(h: Handle, ms: u32) -> u32;
        fn WaitForMultipleObjects(count: u32, handles: *const Handle, wait_all: i32, ms: u32) -> u32;
    }

    pub struct CancelEvent(Handle);
    unsafe impl Send for CancelEvent {}
    unsafe impl Sync for CancelEvent {}

    impl CancelEvent {
        pub fn new() -> io::Result<Self> {
            let h = unsafe { CreateEventW(null_mut(), 1, 0, null_mut()) };
            if h.is_null() {
                return Err(io::Error::last_os_error());
            }
            Ok(Self(h))
        }
        pub fn signal(&self) {
            unsafe {
                let _ = SetEvent(self.0);
            }
        }
        pub fn raw(&self) -> Handle {
            self.0
        }
    }

    impl Drop for CancelEvent {
        fn drop(&mut self) {
            if !self.0.is_null() {
                unsafe { CloseHandle(self.0) };
                self.0 = null_mut();
            }
        }
    }

    pub struct DirWatchHandle(Handle);
    unsafe impl Send for DirWatchHandle {}

    impl DirWatchHandle {
        pub fn subscribe(dir: &Path) -> io::Result<Self> {
            std::fs::create_dir_all(dir)?;
            let wide: Vec<u16> = dir.as_os_str().to_string_lossy().encode_utf16().chain([0]).collect();
            let h = unsafe {
                FindFirstChangeNotificationW(
                    wide.as_ptr(),
                    1,
                    FILE_NOTIFY_CHANGE_FILE_NAME
                        | FILE_NOTIFY_CHANGE_DIR_NAME
                        | FILE_NOTIFY_CHANGE_LAST_WRITE,
                )
            };
            if h.is_null() || h == INVALID_HANDLE {
                return Err(io::Error::last_os_error());
            }
            Ok(Self(h))
        }

        pub fn wait_step(&self, cancel: &CancelEvent, deadline: Instant) -> io::Result<bool> {
            let rem = deadline.saturating_duration_since(Instant::now()).as_millis() as u32;
            if rem == 0 {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "OCR/Translate result timeout"));
            }
            let handles = [self.0, cancel.raw()];
            let res = unsafe { WaitForMultipleObjects(2, handles.as_ptr(), 0, rem) };
            if res == WAIT_OBJECT_0 {
                if unsafe { FindNextChangeNotification(self.0) } == 0 {
                    return Err(io::Error::last_os_error());
                }
                Ok(true)
            } else if res == WAIT_OBJECT_0 + 1 {
                Err(io::Error::new(io::ErrorKind::Interrupted, "job cancelled"))
            } else if res == WAIT_TIMEOUT {
                Err(io::Error::new(io::ErrorKind::TimedOut, "OCR/Translate result timeout"))
            } else {
                Err(io::Error::last_os_error())
            }
        }
    }

    impl Drop for DirWatchHandle {
        fn drop(&mut self) {
            if !self.0.is_null() && self.0 != INVALID_HANDLE {
                unsafe { FindCloseChangeNotification(self.0) };
                self.0 = INVALID_HANDLE;
            }
        }
    }

    pub fn wait_until_file_gone(dir: &Path, target: &Path, timeout: Duration) {
        if !target.exists() {
            return;
        }
        let Ok(watch) = DirWatchHandle::subscribe(dir) else {
            return;
        };
        let deadline = Instant::now() + timeout;
        while target.exists() {
            let rem = deadline.saturating_duration_since(Instant::now()).as_millis() as u32;
            if rem == 0 {
                break;
            }
            let res = unsafe { WaitForSingleObject(watch.0, rem) };
            if res != WAIT_OBJECT_0 || unsafe { FindNextChangeNotification(watch.0) } == 0 {
                break;
            }
        }
    }

    pub fn launch_region_language_settings() -> io::Result<()> {
        crate::win32_shell_ops::shell_execute_open_no_ui(super::REGION_LANGUAGE_URI)
            .map_err(io::Error::other)
    }
}

pub struct JobWatcher {
    result_path: PathBuf,
    cancel: CancelFlag,
    #[cfg(windows)]
    watch: win_watch::DirWatchHandle,
}

impl JobWatcher {
    /// Subscribe to `<data_dir>/ocr/jobs` BEFORE dispatching Summon so atomic result.json is never missed.
    pub fn subscribe(data_dir: &Path, job_id: &str, cancel: CancelFlag) -> io::Result<Self> {
        let jobs_dir = data_dir.join("ocr").join("jobs");
        #[cfg(windows)]
        let watch = win_watch::DirWatchHandle::subscribe(&jobs_dir)?;
        let result_path = jobs_dir.join(format!("job-{job_id}")).join("result.json");
        Ok(Self {
            result_path,
            cancel,
            #[cfg(windows)]
            watch,
        })
    }

    fn try_read_result(&self) -> io::Result<Option<OcrTranslateResult>> {
        let meta = match std::fs::metadata(&self.result_path) {
            Ok(m) if m.is_file() => m,
            Ok(_) => return Ok(None),
            Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
            Err(e) => return Err(e),
        };
        if meta.len() == 0 {
            return Ok(None);
        }
        if meta.len() as usize > MAX_RESULT_JSON_BYTES {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "result.json size invalid"));
        }
        let bytes = match std::fs::read(&self.result_path) {
            Ok(b) => b,
            Err(e)
                if e.kind() == io::ErrorKind::NotFound
                    || e.raw_os_error() == Some(32) =>
            {
                return Ok(None);
            }
            Err(e) => return Err(e),
        };
        if bytes.is_empty() {
            return Ok(None);
        }
        let parsed: OcrTranslateResult = serde_json::from_slice(&bytes)
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?;
        Ok(Some(parsed))
    }

    pub fn wait_for_result(self, timeout: Duration) -> io::Result<OcrTranslateResult> {
        let deadline = Instant::now() + timeout;
        loop {
            if self.cancel.is_cancelled() {
                return Err(io::Error::new(io::ErrorKind::Interrupted, "job cancelled"));
            }
            if let Some(res) = self.try_read_result()? {
                return Ok(res);
            }
            #[cfg(windows)]
            {
                let _ = self.watch.wait_step(&self.cancel.event_raw, deadline)?;
            }
            #[cfg(not(windows))]
            {
                if Instant::now() >= deadline {
                    return Err(io::Error::new(io::ErrorKind::TimedOut, "result timeout"));
                }
                std::thread::sleep(Duration::from_millis(50));
            }
        }
    }
}

/// Strictly permit ONLY fixed URI `ms-settings:regionlanguage` per contracts/ocr.md.
pub fn open_region_language_settings(uri: &str) -> io::Result<()> {
    if uri.trim() != REGION_LANGUAGE_URI {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            "only fixed ms-settings:regionlanguage URI is permitted",
        ));
    }
    #[cfg(windows)]
    {
        win_watch::launch_region_language_settings()
    }
    #[cfg(not(windows))]
    {
        Err(io::Error::new(io::ErrorKind::Unsupported, "Windows only"))
    }
}

/// Update an existing own-process window title when UI locale switches at runtime.
pub fn set_own_window_title(old_title: &str, new_title: &str) -> bool {
    if old_title == new_title {
        return true;
    }
    #[cfg(windows)]
    {
        use windows::Win32::Foundation::HWND;
        #[link(name = "user32")]
        extern "system" {
            fn SetWindowTextW(hwnd: HWND, text: *const u16) -> i32;
        }
        let Some(hwnd) = crate::win32_host::own_window(old_title) else {
            return false;
        };
        let wide: Vec<u16> = new_title.encode_utf16().chain([0]).collect();
        unsafe { SetWindowTextW(hwnd, wide.as_ptr()) != 0 }
    }
    #[cfg(not(windows))]
    {
        let _ = (old_title, new_title);
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn job_id_and_payload_follow_ocr_contract() {
        let id = next_job_id("tr");
        assert!(!id.is_empty() && id.len() <= 64);
        assert!(id.chars().all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '-'));

        let mut glossary = BTreeMap::new();
        glossary.insert("HELLO".into(), "你好".into());
        let p = build_text_translate_payload(
            &id,
            "HELLO",
            "en",
            "zh-CN",
            &["glossary", "glossary"],
            &glossary,
            true,
        );
        let v: serde_json::Value = serde_json::from_str(&p).unwrap();
        assert_eq!(v["engines"], serde_json::json!(["glossary"]));
        // Online must stay false when only glossary is selected.
        assert_eq!(v["online"], serde_json::json!(false));
        let image = build_image_translate_payload(&id, r"C:\image.png", "en", "zh-CN",
            "auto", "small", &["glossary"], &glossary, false);
        let v: serde_json::Value = serde_json::from_str(&image).unwrap();
        assert_eq!(v["pin"], true);
        assert_eq!(v["online"], false);
    }

    #[test]
    fn region_settings_guard_rejects_arbitrary_uris() {
        assert!(open_region_language_settings("https://example.com").is_err());
        assert!(open_region_language_settings("cmd.exe").is_err());
        assert!(!is_valid_local_image_path(r"\\server\share\a.png"));
        assert!(is_valid_local_image_path(r"F:\capture\sample.png"));
    }

    #[test]
    fn dir_watcher_receives_atomic_result_json() {
        let base = crate::test_temp_dir().join(format!("coop_n05_watch_{}", next_job_id("t")));
        let job_id = next_job_id("atom");
        let cancel = CancelFlag::new().unwrap();
        let watcher = JobWatcher::subscribe(&base, &job_id, cancel).unwrap();
        let job_dir = job_dir_for(&base, &job_id);
        let producer = std::thread::spawn(move || {
            std::thread::sleep(Duration::from_millis(60));
            std::fs::create_dir_all(&job_dir).unwrap();
            let tmp = job_dir.join("result.tmp");
            let dst = job_dir.join("result.json");
            std::fs::write(
                &tmp,
                r#"{"status":"ok","selected":"glossary","translations":[{"engine":"glossary","lines":["你好"],"error":""}]}"#,
            )
            .unwrap();
            std::fs::rename(&tmp, &dst).unwrap();
        });
        let res = watcher.wait_for_result(Duration::from_secs(3)).unwrap();
        producer.join().unwrap();
        assert_eq!(res.status, "ok");
        assert_eq!(res.selected, "glossary");
        assert_eq!(res.translations[0].lines, vec!["你好".to_string()]);
        let _ = std::fs::remove_dir_all(&base);
    }

    #[cfg(windows)]
    #[test]
    fn dir_watcher_retries_transient_sharing_violation_on_result_json() {
        use std::os::windows::fs::OpenOptionsExt;

        let base = crate::test_temp_dir().join(format!("coop_m05_share_{}", next_job_id("s")));
        let job_id = next_job_id("lock");
        let cancel = CancelFlag::new().unwrap();
        let watcher = JobWatcher::subscribe(&base, &job_id, cancel).unwrap();
        let job_dir = job_dir_for(&base, &job_id);
        std::fs::create_dir_all(&job_dir).unwrap();
        let dst = job_dir.join("result.json");
        let locked = std::fs::OpenOptions::new()
            .create(true)
            .write(true)
            .share_mode(0)
            .open(&dst)
            .unwrap();
        let producer = std::thread::spawn(move || {
            use std::io::Write;
            let mut f = locked;
            std::thread::sleep(Duration::from_millis(80));
            f.write_all(br#"{"status":"ok","selected":"glossary","translations":[{"engine":"glossary","lines":["ok"],"error":""}]}"#)
                .unwrap();
            f.flush().unwrap();
            drop(f);
        });
        let res = watcher.wait_for_result(Duration::from_secs(3)).unwrap();
        producer.join().unwrap();
        assert_eq!(res.status, "ok");
        assert_eq!(res.selected, "glossary");
        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn job_generation_rejects_cancelled_and_stale_completions() {
        let mut gen = JobGeneration::default();
        let g1 = gen.begin();
        assert!(gen.is_current(g1));
        gen.invalidate();
        assert!(!gen.is_current(g1));
        let g2 = gen.begin();
        assert!(!gen.is_current(g1));
        assert!(gen.is_current(g2));
        gen.invalidate();
        assert!(!gen.is_current(g2));

        let base = crate::test_temp_dir().join(format!("coop_n05_overlay_{}", next_job_id("o")));
        std::fs::create_dir_all(&base).unwrap();
        let valid = base.join("translated.png");
        std::fs::write(&valid, b"png").unwrap();
        assert_eq!(resolve_safe_overlay_path(&base, "translated.png"), Some(valid));
        assert_eq!(resolve_safe_overlay_path(&base, "../translated.png"), None);
        assert_eq!(resolve_safe_overlay_path(&base, r"sub\translated.png"), None);
        assert_eq!(resolve_safe_overlay_path(&base, "C:translated.png"), None);
        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn all_six_engines_and_outbound_confirmation_follow_contract() {
        let all = deduplicate_engines(&[
            "glossary",
            "web",
            "index_translate",
            "google",
            "deepl",
            "openai",
            "web",
            "unknown",
        ]);
        assert_eq!(
            all,
            vec!["glossary", "web", "index_translate", "google", "deepl", "openai"]
        );
        let glossary = BTreeMap::new();
        let online_payload = build_text_translate_payload(
            "tr_1",
            "hello",
            "auto",
            "zh-CN",
            &["web", "index_translate", "openai", "google", "deepl"],
            &glossary,
            true,
        );
        let v: serde_json::Value = serde_json::from_str(&online_payload).unwrap();
        assert_eq!(v["online"], serde_json::json!(true));
        assert_eq!(v["userConfirmedOutbound"], serde_json::json!(true));
        assert_eq!(v["engines"].as_array().unwrap().len(), MAX_ENGINES_PER_REQUEST);

        let offline_payload = build_text_translate_payload(
            "tr_2",
            "hello",
            "auto",
            "zh-CN",
            &["web"],
            &glossary,
            false,
        );
        let v_off: serde_json::Value = serde_json::from_str(&offline_payload).unwrap();
        assert_eq!(v_off["online"], serde_json::json!(false));
        assert!(v_off.get("userConfirmedOutbound").is_none());
    }

    #[test]
    fn merge_lines_smart_handles_cjk_latin_and_hyphens() {
        assert_eq!(merge_lines_smart("第一行中文\n第二行测试"), "第一行中文第二行测试");
        assert_eq!(merge_lines_smart("日本語の\n文章です"), "日本語の文章です");
        assert_eq!(merge_lines_smart("Hello\nworld"), "Hello world");
        assert_eq!(merge_lines_smart("Привет\nмир"), "Привет мир");
        assert_eq!(merge_lines_smart("inter-\nnational"), "international");
        assert_eq!(merge_lines_smart("item -\nnext"), "item - next");
    }
}
