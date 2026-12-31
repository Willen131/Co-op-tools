// Purpose: Portable/sandbox-safe settings persistence and real-time hotkey conflict detector.
// Entry: SettingsStore, SettingsSnapshot, StorageMode, HotkeyConflict, detect_hotkey_conflicts().
// Scope: L5 ui_host/gpui_shell config store honoring portable.flag and COOP_PORTABLE_DIR.
// Ownership: Owned by CoopShellView; never touches Windows registry, SCM, or Desktop.
// Thread: UI-Thread config read/write (small atomic JSON file).
// Failure: Corrupt or missing JSON cleanly falls back to defaults without panicking.

use std::collections::{BTreeMap, HashMap};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, PoisonError};

use serde::{Deserialize, Serialize};

use crate::catalog::TOOL_CATALOG;
#[path = "hotkey_snapshot.rs"]
mod hotkey_snapshot;
use crate::hotkeys::{self, chord, REVERSE};
use crate::theme::{ColorSchemeMode, ThemeVariant};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StorageMode {
    PortableFlag,
    SandboxOverride,
    StandardAppData,
}

impl StorageMode {
    pub fn is_portable(self) -> bool {
        !matches!(self, Self::StandardAppData)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HotkeyConflict {
    pub normalized: String,
    pub display: String,
    pub tool_keys: Vec<String>,
}

pub const PURE_OFFLINE_FLAG: &str = "pure_offline.flag";

const OFFLINE_KEYS: [&str; 5] = [
    "offline",
    "offlineMode",
    "pureOffline",
    "pure_offline",
    "offlineOnly",
];

const OFFLINE_SECTIONS: [&str; 6] = [
    "general", "backup", "network", "privacy", "settings", "security",
];

fn json_object_locks_offline(map: &serde_json::Map<String, serde_json::Value>) -> bool {
    OFFLINE_KEYS.iter().any(|key| {
        map.get(*key)
            .is_some_and(|val| val.as_bool() != Some(false))
    })
}

fn json_value_locks_offline(val: &serde_json::Value) -> bool {
    let Some(root) = val.as_object() else {
        return true;
    };
    if json_object_locks_offline(root) {
        return true;
    }
    OFFLINE_SECTIONS.iter().any(|sec| {
        root.get(*sec)
            .is_some_and(|v| v.as_object().is_none_or(json_object_locks_offline))
    })
}

fn json_file_locks_offline(path: &Path) -> bool {
    let meta = match std::fs::symlink_metadata(path) {
        Ok(m) => m,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return false,
        Err(_) => return true,
    };
    if !meta.is_file() || meta.len() > (16 << 20) {
        return true;
    }
    let Ok(bytes) = std::fs::read(path) else {
        return true;
    };
    let Ok(val) = serde_json::from_slice::<serde_json::Value>(&bytes) else {
        return true;
    };
    json_value_locks_offline(&val)
}

pub const DEFAULT_KEYCAST_POSITION: &str = "top_left";
pub const DEFAULT_KEYCAST_CUSTOM_X: f32 = 4.0;
pub const DEFAULT_KEYCAST_CUSTOM_Y: f32 = 6.0;
pub const DEFAULT_KEYCAST_FONT_SIZE: u32 = 28;
pub const DEFAULT_KEYCAST_OPACITY: u32 = 86;
pub const DEFAULT_KEYCAST_DURATION: u32 = 2500;
pub const DEFAULT_KEYCAST_MERGE_TIMEOUT: u32 = 1200;
pub const DEFAULT_KEYCAST_FILTER_MODE: &str = "shortcuts_and_confirm";

pub fn clamp_keycast_pct(raw: f32, fallback: f32) -> f32 {
    if raw.is_finite() {
        (raw.clamp(0.0, 100.0) * 10.0).round() / 10.0
    } else {
        fallback
    }
}

fn keycast_pct_f64(raw: f32, fallback: f32) -> f64 {
    let clamped = clamp_keycast_pct(raw, fallback);
    ((clamped as f64) * 10.0).round() / 10.0
}

fn ser_keycast_x<S: serde::Serializer>(val: &f32, s: S) -> Result<S::Ok, S::Error> {
    s.serialize_f64(keycast_pct_f64(*val, DEFAULT_KEYCAST_CUSTOM_X))
}

fn ser_keycast_y<S: serde::Serializer>(val: &f32, s: S) -> Result<S::Ok, S::Error> {
    s.serialize_f64(keycast_pct_f64(*val, DEFAULT_KEYCAST_CUSTOM_Y))
}

pub fn normalize_keycast_position(raw: &str) -> &'static str {
    match raw.trim().to_ascii_lowercase().replace('-', "_").as_str() {
        "top_left" => "top_left",
        "top_center" => "top_center",
        "top_right" => "top_right",
        "bottom_left" => "bottom_left",
        "bottom_center" => "bottom_center",
        "bottom_right" => "bottom_right",
        "custom" => "custom",
        _ => DEFAULT_KEYCAST_POSITION,
    }
}

pub fn normalize_keycast_filter_mode(raw: &str) -> &'static str {
    match raw.trim().to_ascii_lowercase().replace('-', "_").as_str() {
        "shortcuts_and_confirm" | "smart_shortcuts" => "shortcuts_and_confirm",
        "shortcuts_only" => "shortcuts_only",
        "with_single_modifiers" => "with_single_modifiers",
        "all_keys" => "all_keys",
        _ => DEFAULT_KEYCAST_FILTER_MODE,
    }
}

fn default_keycast_position() -> String {
    DEFAULT_KEYCAST_POSITION.to_string()
}

fn parse_keycast_position_value(val: &serde_json::Value) -> &'static str {
    match val {
        serde_json::Value::Number(n) => match n.as_u64() {
            Some(0) => "bottom_center",
            Some(1) => "bottom_left",
            Some(2) => "bottom_right",
            _ => DEFAULT_KEYCAST_POSITION,
        },
        serde_json::Value::String(s) => normalize_keycast_position(s),
        _ => DEFAULT_KEYCAST_POSITION,
    }
}

fn de_keycast_position<'de, D: serde::Deserializer<'de>>(d: D) -> Result<String, D::Error> {
    let val = Option::<serde_json::Value>::deserialize(d)?;
    let pos = val
        .as_ref()
        .map(parse_keycast_position_value)
        .unwrap_or(DEFAULT_KEYCAST_POSITION);
    Ok(pos.to_string())
}

fn resolve_keycast_filter_mode(
    mode: Option<&serde_json::Value>,
    legacy_shortcuts_only: Option<&serde_json::Value>,
) -> String {
    if let Some(val) = mode {
        if let Some(s) = val.as_str() {
            return normalize_keycast_filter_mode(s).to_string();
        }
    }
    if let Some(val) = legacy_shortcuts_only {
        if let Some(b) = val.as_bool() {
            return if b {
                "shortcuts_and_confirm"
            } else {
                "all_keys"
            }
            .to_string();
        }
        if let Some(s) = val.as_str() {
            return normalize_keycast_filter_mode(s).to_string();
        }
    }
    DEFAULT_KEYCAST_FILTER_MODE.to_string()
}

#[derive(Deserialize)]
#[serde(default)]
struct WireSettingsSnapshot {
    palette: ThemeVariant,
    appearance: ColorSchemeMode,
    language: String,
    pure_offline: bool,
    enabled_tools: BTreeMap<String, bool>,
    hotkeys: BTreeMap<String, Vec<String>>,
    color_picker_format: String,
    port_confirm_kill: bool,
    awake_minutes: u32,
    #[serde(deserialize_with = "de_keycast_position")]
    keycast_position: String,
    keycast_custom_x: Option<f64>,
    keycast_custom_y: Option<f64>,
    keycast_font_size: Option<i64>,
    keycast_opacity: Option<i64>,
    keycast_filter_mode: Option<serde_json::Value>,
    keycast_shortcuts_only: Option<serde_json::Value>,
    keycast_duration: Option<i64>,
    keycast_merge_keys: Option<bool>,
    keycast_merge_timeout: Option<i64>,
    keycast_bypass_fullscreen: Option<bool>,
    dimmer_percent: u32,
    clean_paste_strip_utm: bool,
    auto_start_requested: bool,
    search_service_installed: bool,
    shortcut_created: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(from = "WireSettingsSnapshot")]
pub struct SettingsSnapshot {
    pub palette: ThemeVariant,
    pub appearance: ColorSchemeMode,
    pub language: String,
    pub pure_offline: bool,
    pub enabled_tools: BTreeMap<String, bool>,
    pub hotkeys: BTreeMap<String, Vec<String>>,
    #[serde(skip)]
    effective_hotkeys: BTreeMap<String, Vec<String>>,
    #[serde(skip)]
    conflicted_requests: BTreeMap<&'static str, Vec<String>>,
    #[serde(skip)]
    pub destroy_ui: bool,
    pub color_picker_format: String,
    pub port_confirm_kill: bool,
    pub awake_minutes: u32,
    pub keycast_position: String,
    #[serde(serialize_with = "ser_keycast_x")]
    pub keycast_custom_x: f32,
    #[serde(serialize_with = "ser_keycast_y")]
    pub keycast_custom_y: f32,
    pub keycast_font_size: u32,
    pub keycast_opacity: u32,
    pub keycast_filter_mode: String,
    pub keycast_duration: u32,
    pub keycast_merge_keys: bool,
    pub keycast_merge_timeout: u32,
    pub keycast_bypass_fullscreen: bool,
    pub dimmer_percent: u32,
    pub clean_paste_strip_utm: bool,
    pub auto_start_requested: bool,
    pub search_service_installed: bool,
    pub shortcut_created: bool,
}

impl Default for WireSettingsSnapshot {
    fn default() -> Self {
        let d = SettingsSnapshot::default();
        Self {
            palette: d.palette,
            appearance: d.appearance,
            language: d.language,
            pure_offline: d.pure_offline,
            enabled_tools: d.enabled_tools,
            hotkeys: d.hotkeys,
            color_picker_format: d.color_picker_format,
            port_confirm_kill: d.port_confirm_kill,
            awake_minutes: d.awake_minutes,
            keycast_position: d.keycast_position,
            keycast_custom_x: None,
            keycast_custom_y: None,
            keycast_font_size: None,
            keycast_opacity: None,
            keycast_filter_mode: None,
            keycast_shortcuts_only: None,
            keycast_duration: None,
            keycast_merge_keys: None,
            keycast_merge_timeout: None,
            keycast_bypass_fullscreen: None,
            dimmer_percent: d.dimmer_percent,
            clean_paste_strip_utm: d.clean_paste_strip_utm,
            auto_start_requested: d.auto_start_requested,
            search_service_installed: d.search_service_installed,
            shortcut_created: d.shortcut_created,
        }
    }
}

impl From<WireSettingsSnapshot> for SettingsSnapshot {
    fn from(w: WireSettingsSnapshot) -> Self {
        Self {
            palette: w.palette,
            appearance: w.appearance,
            language: w.language,
            pure_offline: w.pure_offline,
            enabled_tools: w.enabled_tools,
            hotkeys: w.hotkeys,
            effective_hotkeys: BTreeMap::new(),
            conflicted_requests: BTreeMap::new(),
            destroy_ui: false,
            color_picker_format: w.color_picker_format,
            port_confirm_kill: w.port_confirm_kill,
            awake_minutes: w.awake_minutes,
            keycast_position: normalize_keycast_position(&w.keycast_position).to_string(),
            keycast_custom_x: w.keycast_custom_x.map_or(DEFAULT_KEYCAST_CUSTOM_X, |v| clamp_keycast_pct(v as f32, DEFAULT_KEYCAST_CUSTOM_X)),
            keycast_custom_y: w.keycast_custom_y.map_or(DEFAULT_KEYCAST_CUSTOM_Y, |v| clamp_keycast_pct(v as f32, DEFAULT_KEYCAST_CUSTOM_Y)),
            keycast_font_size: w.keycast_font_size.map_or(DEFAULT_KEYCAST_FONT_SIZE, |v| v.clamp(14, 64) as u32),
            keycast_opacity: w.keycast_opacity.map_or(DEFAULT_KEYCAST_OPACITY, |v| v.clamp(20, 100) as u32),
            keycast_filter_mode: resolve_keycast_filter_mode(w.keycast_filter_mode.as_ref(), w.keycast_shortcuts_only.as_ref()),
            keycast_duration: w.keycast_duration.map_or(DEFAULT_KEYCAST_DURATION, |v| v.clamp(600, 10000) as u32),
            keycast_merge_keys: w.keycast_merge_keys.unwrap_or(true),
            keycast_merge_timeout: w.keycast_merge_timeout.map_or(DEFAULT_KEYCAST_MERGE_TIMEOUT, |v| v.clamp(200, 5000) as u32),
            keycast_bypass_fullscreen: w.keycast_bypass_fullscreen.unwrap_or(true),
            dimmer_percent: w.dimmer_percent,
            clean_paste_strip_utm: w.clean_paste_strip_utm,
            auto_start_requested: w.auto_start_requested,
            search_service_installed: w.search_service_installed,
            shortcut_created: w.shortcut_created,
        }
    }
}

impl Default for SettingsSnapshot {
    fn default() -> Self {
        let mut enabled_tools = BTreeMap::new();
        let mut hotkeys = BTreeMap::new();
        for tool in TOOL_CATALOG {
            enabled_tools.insert(tool.key.to_string(), tool.default_enabled);
            if !tool.default_shortcut.is_empty() {
                hotkeys.insert(
                    tool.key.to_string(),
                    tool.default_shortcut
                        .iter()
                        .map(|s| (*s).to_string())
                        .collect(),
                );
            }
        }
        hotkeys.insert(
            REVERSE.into(),
            vec!["Ctrl".into(), "Shift".into(), "G".into()],
        );
        enabled_tools.insert(REVERSE.into(), true);
        enabled_tools.insert(hotkeys::AUDIO.into(), true);
        hotkeys.insert(hotkeys::AUDIO.into(), vec!["Ctrl".into(), "Alt".into(), "M".into()]);
        Self {
            palette: ThemeVariant::Clay,
            appearance: ColorSchemeMode::Light,
            language: "zh".to_string(),
            pure_offline: false,
            enabled_tools,
            hotkeys,
            effective_hotkeys: BTreeMap::new(),
            conflicted_requests: BTreeMap::new(),
            destroy_ui: false,
            color_picker_format: "hex".to_string(),
            port_confirm_kill: true,
            awake_minutes: 60,
            keycast_position: DEFAULT_KEYCAST_POSITION.to_string(),
            keycast_custom_x: DEFAULT_KEYCAST_CUSTOM_X,
            keycast_custom_y: DEFAULT_KEYCAST_CUSTOM_Y,
            keycast_font_size: DEFAULT_KEYCAST_FONT_SIZE,
            keycast_opacity: DEFAULT_KEYCAST_OPACITY,
            keycast_filter_mode: DEFAULT_KEYCAST_FILTER_MODE.to_string(),
            keycast_duration: DEFAULT_KEYCAST_DURATION,
            keycast_merge_keys: true,
            keycast_merge_timeout: DEFAULT_KEYCAST_MERGE_TIMEOUT,
            keycast_bypass_fullscreen: true,
            dimmer_percent: 25,
            clean_paste_strip_utm: true,
            auto_start_requested: false,
            search_service_installed: false,
            shortcut_created: false,
        }
    }
}

impl SettingsSnapshot {
    pub fn tool_enabled(&self, key: &str) -> bool {
        self.enabled_tools.get(key).copied().unwrap_or_else(|| {
            matches!(key, REVERSE | hotkeys::AUDIO)
                || crate::catalog::find_tool_by_key(key).is_some_and(|t| t.default_enabled)
        })
    }

    pub(crate) fn shortcut_enabled(&self, key: &str) -> bool {
        self.tool_enabled(key) && match key {
            REVERSE => self.tool_enabled("dialog_jump"),
            hotkeys::AUDIO => self.tool_enabled("audio_clean_paste"),
            _ => true,
        }
    }

    pub fn intended_shortcut_for(&self, tool_key: &str) -> Vec<String> {
        if tool_key == REVERSE
            && !self.hotkeys.contains_key(tool_key)
            && !self.enabled_tools.contains_key(REVERSE)
        {
            return vec!["Ctrl".into(), "Shift".into(), "G".into()];
        }
        self.hotkeys.get(tool_key).cloned().unwrap_or_default()
    }

    pub fn set_shortcut(&mut self, tool_key: &str, keys: Vec<String>) {
        if keys.is_empty() {
            if tool_key == "ocr" {
                self.hotkeys.insert(tool_key.into(), Vec::new());
            } else {
                self.hotkeys.remove(tool_key);
            }
            if matches!(tool_key, REVERSE | hotkeys::AUDIO) {
                self.enabled_tools.insert(tool_key.into(), false);
            }
        } else {
            if matches!(tool_key, REVERSE | hotkeys::AUDIO) {
                self.enabled_tools.insert(tool_key.into(), true);
            }
            self.hotkeys.insert(tool_key.to_string(), keys);
        }
    }

    #[cfg(test)]
    pub fn reset_default_hotkeys(&mut self) {
        self.hotkeys = Self::default().hotkeys;
        for name in [REVERSE, hotkeys::AUDIO] {
            self.enabled_tools.insert(name.into(), true);
        }
        self.discard_superseded_shortcuts();
    }
}

pub fn normalize_hotkey(keys: &[String]) -> Option<(String, String)> {
    let (key, mods) = chord(keys)?;
    let mut norm = hotkeys::key_parts(key, mods);
    for part in &mut norm {
        part.make_ascii_lowercase();
    }
    norm.sort();
    let display = keys
        .iter()
        .map(|key| key.trim())
        .collect::<Vec<_>>()
        .join(" + ");
    Some((norm.join("+"), display))
}

impl SettingsSnapshot {
    pub fn detect_hotkey_conflicts(&self) -> Vec<HotkeyConflict> {
        let mut buckets: HashMap<String, (String, Vec<String>)> = HashMap::new();
        for name in hotkeys::SECTIONS {
            if !self.shortcut_enabled(name) {
                continue;
            }
            if let Some((norm, display)) = normalize_hotkey(&self.intended_shortcut_for(name)) {
                buckets
                    .entry(norm)
                    .or_insert_with(|| (display, Vec::new()))
                    .1
                    .push(name.into());
            }
        }
        let mut conflicts: Vec<HotkeyConflict> = buckets
            .into_iter()
            .filter(|(_, (_, tools))| tools.len() > 1)
            .map(|(normalized, (display, mut tool_keys))| {
                tool_keys.sort();
                HotkeyConflict {
                    normalized,
                    display,
                    tool_keys,
                }
            })
            .collect();
        conflicts.sort_by(|a, b| a.normalized.cmp(&b.normalized));
        conflicts
    }
}

static WRITE_LOCK: Mutex<()> = Mutex::new(());

#[derive(Debug, Clone)]
pub struct SettingsStore {
    pub mode: StorageMode,
    pub data_dir: PathBuf,
    pub config_path: PathBuf,
    synced_runtime_enabled: Arc<Mutex<Option<BTreeMap<String, bool>>>>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct AppearanceIntent {
    pub palette: ThemeVariant,
    pub appearance: ColorSchemeMode,
    pub language: String,
}

#[derive(Default)]
struct AppearanceQueueState {
    pending: Option<AppearanceIntent>,
    running: bool,
}

#[derive(Clone, Default)]
pub(crate) struct AppearanceQueue(Arc<Mutex<AppearanceQueueState>>);

impl AppearanceQueue {
    pub(crate) fn push(&self, intent: AppearanceIntent) -> bool {
        let mut state = self.0.lock().unwrap_or_else(PoisonError::into_inner);
        state.pending = Some(intent);
        if state.running {
            false
        } else {
            state.running = true;
            true
        }
    }

    pub(crate) fn take_pending(&self) -> Option<AppearanceIntent> {
        self.0
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .pending
            .take()
    }

    pub(crate) fn drain_blocking(&self, store: &SettingsStore) -> io::Result<()> {
        let mut last_result = Ok(());
        loop {
            let _guard = WRITE_LOCK.lock().unwrap_or_else(PoisonError::into_inner);
            let next = {
                let mut state = self.0.lock().unwrap_or_else(PoisonError::into_inner);
                let next = state.pending.take();
                if next.is_none() {
                    state.running = false;
                }
                next
            };
            let Some(intent) = next else {
                return last_result;
            };
            last_result = store.save_appearance_only_locked(
                intent.palette,
                intent.appearance,
                &intent.language,
            );
        }
    }

    pub(crate) fn flush_blocking(&self, store: &SettingsStore) {
        let _guard = WRITE_LOCK.lock().unwrap_or_else(PoisonError::into_inner);
        let pending = self
            .0
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .pending
            .take();
        if let Some(intent) = pending {
            if let Err(err) = store.save_appearance_only_locked(
                intent.palette,
                intent.appearance,
                &intent.language,
            ) {
                crate::trace(&format!("appearance save on release failed: {err}"));
            }
        }
    }
}

#[derive(Debug)]
pub(crate) enum SettingsEditError {
    HotkeyConflict,
    Save(io::Error),
}

// All replacements and backups are ready before the first public rename.
// A staged file is owned only after create_new succeeds.
struct Staged(PathBuf);

impl Staged {
    fn write(path: &Path, bytes: &[u8]) -> io::Result<Self> {
        use std::sync::atomic::{AtomicU64, Ordering};
        static NEXT: AtomicU64 = AtomicU64::new(0);
        let mut name = path.as_os_str().to_owned();
        name.push(format!(
            ".{}.{}.tmp",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        let tmp = PathBuf::from(name);
        let mut file = std::fs::File::create_new(&tmp)?;
        let staged = Self(tmp);
        file.write_all(bytes)?;
        file.sync_all()?;
        Ok(staged)
    }
}

impl Drop for Staged {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

// The native reader accepts one LF or CRLF line. Do not rewrite a matching
// ordinary file on the UI thread: staging it would flush and notify the host.
#[cfg(windows)]
fn appearance_is_current(path: &Path, line: &str) -> bool {
    use std::io::Read;
    use std::os::windows::fs::{MetadataExt, OpenOptionsExt};
    use windows::Win32::Storage::FileSystem::{
        FILE_ATTRIBUTE_OFFLINE, FILE_ATTRIBUTE_REPARSE_POINT, FILE_FLAG_OPEN_REPARSE_POINT,
        FILE_SHARE_READ,
    };

    let Ok(file) = std::fs::File::options().read(true).share_mode(FILE_SHARE_READ.0)
        .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0).open(path) else { return false };
    let Ok(meta) = file.metadata() else { return false };
    if !meta.is_file() || meta.permissions().readonly()
        || meta.file_attributes() & (FILE_ATTRIBUTE_REPARSE_POINT.0 | FILE_ATTRIBUTE_OFFLINE.0) != 0
        || meta.len() > line.len() as u64 + 1 { return false; }
    let mut bytes = Vec::with_capacity(line.len() + 1);
    if file.take(line.len() as u64 + 2).read_to_end(&mut bytes).is_err() { return false; }
    bytes == line.as_bytes() || bytes.strip_suffix(b"\r\n")
        .is_some_and(|body| Some(body) == line.as_bytes().strip_suffix(b"\n"))
}

fn file_error(path: &Path, err: io::Error) -> io::Error {
    io::Error::new(err.kind(), format!("{}: {err}", path.display()))
}

struct Change {
    path: PathBuf,
    next: Option<Staged>,
    previous: Option<Staged>,
}

impl Change {
    fn prepare(path: PathBuf, bytes: Option<&[u8]>) -> io::Result<Self> {
        let stage = |data: &[u8]| Staged::write(&path, data).map_err(|err| file_error(&path, err));
        let previous = match std::fs::symlink_metadata(&path) {
            Ok(meta)
                if !meta.is_file() || meta.permissions().readonly() || meta.len() > 16 << 20 =>
            {
                return Err(file_error(
                    &path,
                    io::Error::other("unsafe or unwritable settings file"),
                ))
            }
            Ok(_) => Some(stage(
                &std::fs::read(&path).map_err(|err| file_error(&path, err))?,
            )?),
            Err(err) if err.kind() == io::ErrorKind::NotFound => None,
            Err(err) => return Err(file_error(&path, err)),
        };
        let next = bytes.map(stage).transpose()?;
        Ok(Self {
            path,
            next,
            previous,
        })
    }

    fn apply(&self, replacement: Option<&Staged>) -> io::Result<()> {
        match replacement {
            Some(temp) => std::fs::rename(&temp.0, &self.path),
            None => match std::fs::remove_file(&self.path) {
                Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
                result => result,
            },
        }
        .map_err(|err| file_error(&self.path, err))
    }

    fn commit(changes: &[Self]) -> io::Result<()> {
        for (index, change) in changes.iter().enumerate() {
            if let Err(err) = change.apply(change.next.as_ref()) {
                let mut message = err.to_string();
                for old in changes[..index].iter().rev() {
                    if let Err(rollback) = old.apply(old.previous.as_ref()) {
                        message.push_str(&format!("; rollback failed: {rollback}"));
                    }
                }
                return Err(io::Error::new(err.kind(), message));
            }
        }
        Ok(())
    }
}

impl SettingsStore {
    fn new(mode: StorageMode, data_dir: PathBuf) -> Self {
        Self {
            mode,
            config_path: data_dir.join("settings.json"),
            data_dir,
            synced_runtime_enabled: Arc::new(Mutex::new(None)),
        }
    }

    pub fn from_data_dir(data_dir: PathBuf, portable: bool) -> Self {
        let mode = if portable {
            StorageMode::PortableFlag
        } else {
            StorageMode::StandardAppData
        };
        Self::new(mode, data_dir)
    }

    pub fn detect(portable_override: Option<&Path>) -> Self {
        if let Some(dir) = portable_override {
            let data_dir = if dir.join("portable.flag").is_file() {
                dir.join("data")
            } else {
                dir.to_path_buf()
            };
            return Self::new(StorageMode::SandboxOverride, data_dir);
        }
        if let Ok(env_dir) = std::env::var("COOP_PORTABLE_DIR") {
            let dir = PathBuf::from(env_dir);
            if !dir.as_os_str().is_empty() {
                let data_dir = if dir.join("portable.flag").is_file() {
                    dir.join("data")
                } else {
                    dir
                };
                return Self::new(StorageMode::SandboxOverride, data_dir);
            }
        }
        if let Ok(exe) = std::env::current_exe() {
            if let Some(exe_dir) = exe.parent() {
                if exe_dir.join("portable.flag").is_file() {
                    return Self::new(StorageMode::PortableFlag, exe_dir.join("data"));
                }
            }
        }
        let base = std::env::var_os("APPDATA")
            .map(PathBuf::from)
            .unwrap_or_else(|| PathBuf::from("."));
        Self::new(StorageMode::StandardAppData, base.join("CoopTools"))
    }

    pub fn pure_offline_flag_path(&self) -> PathBuf {
        self.data_dir.join(PURE_OFFLINE_FLAG)
    }

    pub fn runtime_settings_path(&self) -> PathBuf {
        self.data_dir.join("runtime_settings.json")
    }

    fn runtime_settings_bytes(snapshot: &SettingsSnapshot) -> io::Result<Vec<u8>> {
        let format = match snapshot.color_picker_format.as_str() {
            "hex" | "rgb" | "hsl" | "oklch" => snapshot.color_picker_format.as_str(),
            _ => "hex",
        };
        let pos = normalize_keycast_position(&snapshot.keycast_position);
        let mode = normalize_keycast_filter_mode(&snapshot.keycast_filter_mode);
        let payload = serde_json::json!({
            "keycast_position": pos,
            "keycast_custom_x": keycast_pct_f64(snapshot.keycast_custom_x, DEFAULT_KEYCAST_CUSTOM_X),
            "keycast_custom_y": keycast_pct_f64(snapshot.keycast_custom_y, DEFAULT_KEYCAST_CUSTOM_Y),
            "keycast_font_size": snapshot.keycast_font_size.clamp(14, 64),
            "keycast_opacity": snapshot.keycast_opacity.clamp(20, 100),
            "keycast_filter_mode": mode,
            "keycast_shortcuts_only": mode != "all_keys",
            "keycast_duration": snapshot.keycast_duration.clamp(600, 10000),
            "keycast_merge_keys": snapshot.keycast_merge_keys,
            "keycast_merge_timeout": snapshot.keycast_merge_timeout.clamp(200, 5000),
            "keycast_bypass_fullscreen": snapshot.keycast_bypass_fullscreen,
            "dimmer_percent": snapshot.dimmer_percent.clamp(5, 95),
            "awake_minutes": snapshot.awake_minutes.clamp(1, 1440),
            "color_picker_format": format,
            "port_confirm_kill": snapshot.port_confirm_kill,
            "clean_paste_strip_utm": snapshot.clean_paste_strip_utm,
            "enabled_tools": snapshot.enabled_tools,
        });
        let bytes = serde_json::to_vec_pretty(&payload)?;
        if bytes.len() > 65536 {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "runtime settings exceed host limit"));
        }
        Ok(bytes)
    }

    fn record_synced_runtime_enabled(&self, enabled: &BTreeMap<String, bool>) {
        *self
            .synced_runtime_enabled
            .lock()
            .unwrap_or_else(PoisonError::into_inner) = Some(enabled.clone());
    }

    fn read_runtime_enabled_tools(&self) -> Option<BTreeMap<String, bool>> {
        #[derive(Deserialize)]
        struct RuntimeEnabled {
            enabled_tools: BTreeMap<String, bool>,
        }
        let path = self.runtime_settings_path();
        let bytes = hotkey_snapshot::read_bounded(&path, 65536).ok()?;
        serde_json::from_slice::<RuntimeEnabled>(&bytes)
            .ok()
            .map(|r| r.enabled_tools)
    }

    pub(crate) fn apply_runtime_settings(&self, snapshot: &mut SettingsSnapshot) {
        self.apply_runtime_settings_inner(snapshot, true);
    }

    fn apply_runtime_settings_inner(&self, snapshot: &mut SettingsSnapshot, record_sync: bool) {
        #[derive(Deserialize)]
        struct Runtime {
            #[serde(default = "default_keycast_position", deserialize_with = "de_keycast_position")]
            keycast_position: String,
            #[serde(default)] keycast_custom_x: Option<f64>,
            #[serde(default)] keycast_custom_y: Option<f64>,
            #[serde(default)] keycast_font_size: Option<i64>,
            #[serde(default)] keycast_opacity: Option<i64>,
            #[serde(default)] keycast_filter_mode: Option<serde_json::Value>,
            #[serde(default)] keycast_shortcuts_only: Option<serde_json::Value>,
            #[serde(default)] keycast_duration: Option<i64>,
            #[serde(default)] keycast_merge_keys: Option<bool>,
            #[serde(default)] keycast_merge_timeout: Option<i64>,
            #[serde(default)] keycast_bypass_fullscreen: Option<bool>,
            dimmer_percent: u32,
            awake_minutes: u32,
            color_picker_format: String,
            port_confirm_kill: bool,
            clean_paste_strip_utm: bool,
            enabled_tools: BTreeMap<String, bool>,
        }
        let path = self.runtime_settings_path();
        let Ok(bytes) = hotkey_snapshot::read_bounded(&path, 65536) else { return };
        let Ok(runtime) = serde_json::from_slice::<Runtime>(&bytes) else { return };
        if !(5..=95).contains(&runtime.dimmer_percent)
            || !(1..=1440).contains(&runtime.awake_minutes)
            || !matches!(runtime.color_picker_format.as_str(), "hex" | "rgb" | "oklch" | "hsl") {
            return;
        }
        snapshot.keycast_position = normalize_keycast_position(&runtime.keycast_position).to_string();
        if let Some(x) = runtime.keycast_custom_x { snapshot.keycast_custom_x = clamp_keycast_pct(x as f32, DEFAULT_KEYCAST_CUSTOM_X); }
        if let Some(y) = runtime.keycast_custom_y { snapshot.keycast_custom_y = clamp_keycast_pct(y as f32, DEFAULT_KEYCAST_CUSTOM_Y); }
        if let Some(fs) = runtime.keycast_font_size { snapshot.keycast_font_size = fs.clamp(14, 64) as u32; }
        if let Some(op) = runtime.keycast_opacity { snapshot.keycast_opacity = op.clamp(20, 100) as u32; }
        snapshot.keycast_filter_mode = resolve_keycast_filter_mode(runtime.keycast_filter_mode.as_ref(), runtime.keycast_shortcuts_only.as_ref());
        if let Some(dur) = runtime.keycast_duration { snapshot.keycast_duration = dur.clamp(600, 10000) as u32; }
        if let Some(mk) = runtime.keycast_merge_keys { snapshot.keycast_merge_keys = mk; }
        if let Some(mt) = runtime.keycast_merge_timeout { snapshot.keycast_merge_timeout = mt.clamp(200, 5000) as u32; }
        if let Some(bf) = runtime.keycast_bypass_fullscreen { snapshot.keycast_bypass_fullscreen = bf; }
        snapshot.dimmer_percent = runtime.dimmer_percent;
        snapshot.awake_minutes = runtime.awake_minutes;
        snapshot.color_picker_format = runtime.color_picker_format;
        snapshot.port_confirm_kill = runtime.port_confirm_kill;
        snapshot.clean_paste_strip_utm = runtime.clean_paste_strip_utm;
        if record_sync {
            self.record_synced_runtime_enabled(&runtime.enabled_tools);
        }
        snapshot.enabled_tools.extend(runtime.enabled_tools);
    }

    pub fn env_pure_offline() -> bool {
        ["COOP_OFFLINE", "COOP_PURE_OFFLINE"]
            .iter()
            .any(|name| std::env::var_os(name).is_some())
    }

    pub fn is_pure_offline_flag_set(&self) -> bool {
        match std::fs::symlink_metadata(self.pure_offline_flag_path()) {
            Ok(_) => true,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => false,
            Err(_) => true, // Fail closed on unreadable flag state.
        }
    }

    pub fn is_legacy_config_offline(&self) -> bool {
        json_file_locks_offline(&self.data_dir.join("config.json"))
            || json_file_locks_offline(&self.data_dir.join("config").join("config.json"))
    }

    pub fn is_pure_offline_locked(&self, snapshot: &SettingsSnapshot) -> bool {
        snapshot.pure_offline
            || Self::env_pure_offline()
            || self.is_pure_offline_flag_set()
            || json_file_locks_offline(&self.config_path)
            || self.is_legacy_config_offline()
    }

    pub fn publish_appearance(&self, snapshot: &SettingsSnapshot) -> std::io::Result<()> {
        let _guard = WRITE_LOCK.lock().unwrap_or_else(PoisonError::into_inner);
        let path = self.data_dir.join("appearance.txt");
        let line = Self::appearance(snapshot);
        #[cfg(windows)]
        if appearance_is_current(&path, &line) { return Ok(()); }
        std::fs::create_dir_all(&self.data_dir)?;
        let tmp = Staged::write(&path, line.as_bytes())?;
        std::fs::rename(&tmp.0, path)
    }

    pub fn save_appearance_only(
        &self,
        palette: ThemeVariant,
        appearance: ColorSchemeMode,
        language: &str,
    ) -> io::Result<()> {
        let _guard = WRITE_LOCK.lock().unwrap_or_else(PoisonError::into_inner);
        self.save_appearance_only_locked(palette, appearance, language)
    }

    fn save_appearance_only_locked(
        &self,
        palette: ThemeVariant,
        appearance: ColorSchemeMode,
        language: &str,
    ) -> io::Result<()> {
        std::fs::create_dir_all(&self.data_dir)?;
        let code = crate::i18n::resolve_locale_spec(language).code;
        let mut document = match std::fs::read(&self.config_path) {
            Ok(bytes) => {
                serde_json::from_slice::<serde_json::Map<String, serde_json::Value>>(&bytes)
                    .map_err(|err| file_error(&self.config_path, err.into()))?
            }
            Err(e) if e.kind() == io::ErrorKind::NotFound => serde_json::Map::new(),
            Err(e) => return Err(file_error(&self.config_path, e)),
        };
        document.insert("palette".into(), serde_json::to_value(palette)?);
        document.insert("appearance".into(), serde_json::to_value(appearance)?);
        document.insert("language".into(), serde_json::Value::String(code.to_string()));
        let bytes = serde_json::to_vec_pretty(&document)
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?;
        if bytes.len() > 16 << 20 {
            return Err(file_error(
                &self.config_path,
                io::Error::other("settings exceed read limit"),
            ));
        }
        let appearance_text = Self::appearance_line(palette, appearance, code);
        let changes = vec![
            Change::prepare(self.config_path.clone(), Some(&bytes))?,
            Change::prepare(
                self.data_dir.join("appearance.txt"),
                Some(appearance_text.as_bytes()),
            )?,
        ];
        Change::commit(&changes)
    }

    fn appearance_line(
        palette: ThemeVariant,
        appearance: ColorSchemeMode,
        language: &str,
    ) -> String {
        let code = crate::i18n::resolve_locale_spec(language).code;
        format!("{} {} {}\n", palette.id(), appearance.id(), code)
    }

    fn appearance(snapshot: &SettingsSnapshot) -> String {
        Self::appearance_line(snapshot.palette, snapshot.appearance, &snapshot.language)
    }

    pub fn load(&self) -> SettingsSnapshot {
        let mut snapshot = self.load_intent(true);
        self.reload_hotkeys(&mut snapshot);
        snapshot
    }

    fn load_intent(&self, record_sync: bool) -> SettingsSnapshot {
        let mut snapshot = match std::fs::read(&self.config_path) {
            Ok(bytes) => {
                let val = serde_json::from_slice::<serde_json::Value>(&bytes).ok();
                let mut snap: SettingsSnapshot = val
                    .as_ref()
                    .and_then(|v| serde_json::from_value(v.clone()).ok())
                    .unwrap_or_default();
                if val.as_ref().map_or(true, json_value_locks_offline) {
                    snap.pure_offline = true;
                }
                snap
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => SettingsSnapshot::default(),
            Err(_) => {
                let mut snap = SettingsSnapshot::default();
                snap.pure_offline = true;
                snap
            }
        };
        if self.is_pure_offline_flag_set() || self.is_legacy_config_offline() {
            snapshot.pure_offline = true;
        }
        if snapshot
            .hotkeys
            .get("spotlight")
            .is_some_and(|v| v == &["Ctrl", "Alt", "S"])
        {
            snapshot
                .hotkeys
                .insert("spotlight".into(), vec!["Ctrl".into(), "Ctrl".into()]);
        }
        snapshot.destroy_ui = self.data_dir.join("destroy_ui.flag").is_file();
        // Older settings may contain only a subset of the current catalog.
        for tool in TOOL_CATALOG {
            snapshot
                .enabled_tools
                .entry(tool.key.into())
                .or_insert(tool.default_enabled);
        }
        // Only pre-migration profiles lack both fields. A cleared binding
        // has an explicit disabled slot and must stay cleared on restart.
        if !snapshot.enabled_tools.contains_key(hotkeys::AUDIO) {
            snapshot.enabled_tools.insert(hotkeys::AUDIO.into(), true);
            snapshot.hotkeys.entry(hotkeys::AUDIO.into()).or_insert_with(|| {
                SettingsSnapshot::default().intended_shortcut_for(hotkeys::AUDIO)
            });
        }
        let disabled = hotkey_snapshot::read_ini(&self.data_dir.join("hotkeys.ini"))
            .map(|ini| hotkeys::import(&mut snapshot, &ini))
            .unwrap_or_default();
        // An unbound hotkey also has enabled=0 in the INI. Runtime settings
        // independently control whether a tool can be called from a button.
        self.apply_runtime_settings_inner(&mut snapshot, record_sync);
        for name in disabled {
            if snapshot.shortcut_enabled(&name) {
                snapshot.set_shortcut(&name, Vec::new());
            }
        }
        if !snapshot.hotkeys.contains_key("ocr") && snapshot.tool_enabled("ocr") {
            snapshot.set_shortcut("ocr", vec!["Alt".into(), "X".into()]);
        }
        snapshot
    }

    /// Replace each file atomically inside `data_dir` (never touches registry or services).
    pub fn save(&self, snapshot: &SettingsSnapshot) -> std::io::Result<()> {
        self.save_with_binding_change(snapshot).map(|_| ())
    }

    /// Keep rejected bindings and tool activation changes out of subsequent saves.
    pub(crate) fn save_edit(
        &self,
        current: &mut SettingsSnapshot,
        edit: impl FnOnce(&mut SettingsSnapshot),
    ) -> Result<bool, SettingsEditError> {
        let before_tools = current.enabled_tools.clone();
        let mut candidate = current.clone();
        edit(&mut candidate);
        if let Some(disk_tools) = self.read_runtime_enabled_tools() {
            let synced_base = self
                .synced_runtime_enabled
                .lock()
                .unwrap_or_else(PoisonError::into_inner)
                .clone();
            for (key, disk_val) in disk_tools {
                let explicitly_edited = candidate.enabled_tools.get(&key) != before_tools.get(&key);
                let disk_changed = synced_base
                    .as_ref()
                    .and_then(|base| base.get(&key))
                    .copied()
                    != Some(disk_val);
                if !explicitly_edited && disk_changed {
                    candidate.enabled_tools.insert(key, disk_val);
                }
            }
        }
        let changed = self.save_inner(&candidate, Some(current)).map_err(|err| {
            if err.kind() == io::ErrorKind::InvalidInput
                && !candidate.detect_hotkey_conflicts().is_empty()
            {
                SettingsEditError::HotkeyConflict
            } else {
                SettingsEditError::Save(err)
            }
        })?;
        candidate.discard_superseded_shortcuts();
        *current = candidate;
        Ok(changed)
    }

    pub(crate) fn save_with_binding_change(&self, snapshot: &SettingsSnapshot) -> io::Result<bool> {
        self.save_inner(snapshot, None)
    }

    fn save_inner(
        &self,
        snapshot: &SettingsSnapshot,
        before: Option<&SettingsSnapshot>,
    ) -> io::Result<bool> {
        let _guard = WRITE_LOCK.lock().unwrap_or_else(PoisonError::into_inner);
        std::fs::create_dir_all(&self.data_dir)?;
        // Tightening the offline lock is independent of the rest of the save.
        // Older installations may have only the JSON lock. Keep it through rollback.
        let flag = self.pure_offline_flag_path();
        if snapshot.pure_offline && self.is_pure_offline_flag_set() && !flag.is_file() {
            return Err(file_error(
                &flag,
                io::Error::other("offline lock is not a file"),
            ));
        }
        if (snapshot.pure_offline || json_file_locks_offline(&self.config_path))
            && !self.is_pure_offline_flag_set()
        {
            let staged = Staged::write(&flag, b"1\n").map_err(|err| file_error(&flag, err))?;
            std::fs::rename(&staged.0, &flag).map_err(|err| file_error(&flag, err))?;
        }
        let ini = self.data_dir.join("hotkeys.ini");
        let existing = match hotkey_snapshot::read_ini(&ini) {
            Ok(text) => text,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
            Err(e) => return Err(file_error(&ini, e)),
        };
        let text = match before {
            Some(before) if !snapshot.detect_hotkey_conflicts().is_empty() => {
                hotkeys::render_repair(snapshot, &existing, before, &self.load_intent(false))?
            }
            _ => hotkeys::render(snapshot, &existing)?,
        };
        if text.len() > 1 << 20 {
            return Err(file_error(&ini, io::Error::other("exceeds host limit")));
        }
        let mut document = match std::fs::read(&self.config_path) {
            Ok(bytes) => {
                serde_json::from_slice::<serde_json::Map<String, serde_json::Value>>(&bytes)
                    .map_err(|err| file_error(&self.config_path, err.into()))?
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => serde_json::Map::new(),
            Err(e) => return Err(file_error(&self.config_path, e)),
        };
        if let serde_json::Value::Object(fields) = serde_json::to_value(snapshot)? {
            document.extend(fields);
        }
        document.remove("keycast_shortcuts_only");
        if !snapshot.pure_offline {
            for key in ["offline", "offlineMode", "pureOffline", "offlineOnly"] {
                document.remove(key);
            }
        }
        let bytes = serde_json::to_vec_pretty(&document)
            .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e))?;
        if bytes.len() > 16 << 20 {
            return Err(file_error(
                &self.config_path,
                io::Error::other("settings exceed read limit"),
            ));
        }
        let runtime_bytes = Self::runtime_settings_bytes(snapshot)?;
        let mut changes = vec![
            Change::prepare(self.config_path.clone(), Some(&bytes))?,
            Change::prepare(self.runtime_settings_path(), Some(&runtime_bytes))?,
            Change::prepare(
                self.data_dir.join("destroy_ui.flag"),
                snapshot.destroy_ui.then_some(b"1\n"),
            )?,
            Change::prepare(
                self.data_dir.join("appearance.txt"),
                Some(Self::appearance(snapshot).as_bytes()),
            )?,
            Change::prepare(ini, Some(text.as_bytes()))?,
        ];
        if !snapshot.pure_offline && self.is_pure_offline_flag_set() {
            changes.push(Change::prepare(flag, None)?);
        }
        Change::commit(&changes)?;
        self.record_synced_runtime_enabled(&snapshot.enabled_tools);
        Ok(existing != text)
    }
}

#[cfg(test)]
#[path = "hotkey_store_tests.rs"]
mod hotkey_store_tests;

#[cfg(test)]
mod pure_offline_tests {
    use super::*;
    use std::time::{SystemTime, UNIX_EPOCH};

    fn temp_dir(tag: &str) -> PathBuf {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .expect("clock")
            .as_nanos();
        let dir = crate::test_temp_dir()
            .join(format!("coop_pure_offline_{tag}_{nanos}"));
        std::fs::create_dir_all(&dir).expect("mkdir");
        std::fs::write(dir.join("portable.flag"), b"1").unwrap();
        dir
    }

    #[cfg(windows)]
    #[test]
    fn startup_appearance_preserves_current_line_and_repairs_only_differences() {
        use std::fs::{self, File};
        use std::time::{Duration, UNIX_EPOCH};
        let dir = temp_dir("startup_appearance");
        let store = SettingsStore::from_data_dir(dir.clone(), true);
        let snapshot = SettingsSnapshot::default();
        let lf = SettingsStore::appearance(&snapshot);
        let path = dir.join("appearance.txt");
        store.publish_appearance(&snapshot).unwrap();
        assert_eq!(fs::read(&path).unwrap(), lf.as_bytes());
        for line in [lf.clone(), lf.replace('\n', "\r\n")] {
            fs::write(&path, &line).unwrap();
            File::options().write(true).open(&path).unwrap()
                .set_modified(UNIX_EPOCH + Duration::from_secs(1_000_000_000)).unwrap();
            let before = path.metadata().unwrap().modified().unwrap();
            store.publish_appearance(&snapshot).unwrap();
            assert_eq!(path.metadata().unwrap().modified().unwrap(), before);
            assert_eq!(fs::read(&path).unwrap(), line.as_bytes());
        }
        for bad in [b"blue dark xx\n".as_slice(), b"clay light zh\nextra", &[0; 513]] {
            fs::write(&path, bad).unwrap();
            store.publish_appearance(&snapshot).unwrap();
            assert_eq!(fs::read(&path).unwrap(), lf.as_bytes());
        }
        fs::remove_file(&path).unwrap();
        fs::create_dir(&path).unwrap();
        assert!(store.publish_appearance(&snapshot).is_err());
        assert!(path.is_dir());
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn ocr_unbind_survives_reload_and_runtime_enables_optional_tools() {
        let dir = temp_dir("hotkey_migration");
        let store = SettingsStore::from_data_dir(dir.clone(), true);
        let mut s = store.load();
        s.set_shortcut("ocr", vec![]);
        let names = ["keycast", "keyboard_remap", "awake_night_dimmer"];
        for name in names { s.enabled_tools.insert(name.into(), true); }
        store.save(&s).unwrap();
        assert!(store.load().intended_shortcut_for("ocr").is_empty());
        std::fs::write(dir.join("hotkeys.ini"), "[ocr]\nenabled=0\n").unwrap();
        let mut loaded = store.load();
        assert!(loaded.intended_shortcut_for("ocr").is_empty());
        store.apply_hotkeys(&mut loaded, &serde_json::to_vec(&s.hotkeys).unwrap());
        for name in names { assert!(!loaded.shortcut_for(name).is_empty(), "{name}"); }
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn runtime_matches_host_contract_and_loads_external_updates() {
        let dir = temp_dir("runtime");
        let store = SettingsStore::from_data_dir(dir.clone(), true);
        let mut snapshot = store.load();
        assert_eq!(snapshot.keycast_position, "top_left");
        assert_eq!(snapshot.keycast_filter_mode, "shortcuts_and_confirm");
        snapshot.enabled_tools.insert("pin".into(), false);
        snapshot.color_picker_format = "oklch".into();
        store.save(&snapshot).unwrap();
        let path = dir.join("runtime_settings.json");
        let mut v: serde_json::Value = serde_json::from_slice(&std::fs::read(&path).unwrap()).unwrap();
        assert_eq!(v.as_object().unwrap().len(), 17);
        assert_eq!(v["keycast_duration"], 2500);
        assert_eq!(v["keycast_position"], "top_left");
        assert_eq!(v["keycast_filter_mode"], "shortcuts_and_confirm");
        assert_eq!(v["keycast_shortcuts_only"], true);
        assert_eq!(v["enabled_tools"]["pin"], false);
        assert_eq!(v["color_picker_format"], "oklch");
        // Legacy integer position + legacy bool filter mode (no keycast_filter_mode)
        v.as_object_mut().unwrap().remove("keycast_filter_mode");
        v["keycast_duration"] = 5000.into();
        v["keycast_position"] = 2.into();
        v["keycast_shortcuts_only"] = false.into();
        v["awake_minutes"] = 1440.into();
        v["dimmer_percent"] = 95.into();
        v["port_confirm_kill"] = false.into();
        v["clean_paste_strip_utm"] = false.into();
        v["enabled_tools"]["pin"] = true.into();
        std::fs::write(&path, v.to_string()).unwrap();
        let loaded = store.load();
        assert_eq!(loaded.keycast_duration, 5000);
        assert_eq!(loaded.keycast_position, "bottom_right");
        assert_eq!(loaded.keycast_filter_mode, "all_keys");
        assert_eq!((loaded.awake_minutes, loaded.dimmer_percent), (1440, 95));
        assert!(!loaded.port_confirm_kill && !loaded.clean_paste_strip_utm);
        assert!(loaded.tool_enabled("pin"));
        // Canonical string position + 4-tier filter mode + smart_shortcuts alias
        v["keycast_position"] = "top_right".into();
        v["keycast_filter_mode"] = "with_single_modifiers".into();
        std::fs::write(&path, v.to_string()).unwrap();
        let loaded2 = store.load();
        assert_eq!(loaded2.keycast_position, "top_right");
        assert_eq!(loaded2.keycast_filter_mode, "with_single_modifiers");
        // Invalid values fall back safely to top_left + shortcuts_and_confirm
        v["keycast_position"] = 99.into();
        v["keycast_filter_mode"] = "smart_shortcuts".into();
        std::fs::write(&path, v.to_string()).unwrap();
        let loaded3 = store.load();
        assert_eq!(loaded3.keycast_position, "top_left");
        assert_eq!(loaded3.keycast_filter_mode, "shortcuts_and_confirm");
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn settings_snapshot_deserializes_legacy_and_canonical_keycast_formats() {
        let leg0: SettingsSnapshot =
            serde_json::from_str(r#"{"keycast_position":0,"keycast_shortcuts_only":true}"#).unwrap();
        assert_eq!(leg0.keycast_position, "bottom_center");
        assert_eq!(leg0.keycast_filter_mode, "shortcuts_and_confirm");

        let leg1: SettingsSnapshot =
            serde_json::from_str(r#"{"keycast_position":1,"keycast_shortcuts_only":false}"#).unwrap();
        assert_eq!(leg1.keycast_position, "bottom_left");
        assert_eq!(leg1.keycast_filter_mode, "all_keys");

        let leg2: SettingsSnapshot = serde_json::from_str(r#"{"keycast_position":2}"#).unwrap();
        assert_eq!(leg2.keycast_position, "bottom_right");
        assert_eq!(leg2.keycast_filter_mode, "shortcuts_and_confirm");

        let empty: SettingsSnapshot = serde_json::from_str(r#"{}"#).unwrap();
        assert_eq!(empty.keycast_position, "top_left");
        assert_eq!(empty.keycast_filter_mode, "shortcuts_and_confirm");

        let both: SettingsSnapshot = serde_json::from_str(
            r#"{"keycast_position":"top_center","keycast_filter_mode":"shortcuts_only","keycast_shortcuts_only":false}"#,
        )
        .unwrap();
        assert_eq!(both.keycast_position, "top_center");
        assert_eq!(both.keycast_filter_mode, "shortcuts_only");
    }

    #[test]
    fn offline_sections_allow_absence_but_lock_on_malformed_values() {
        use serde_json::json;

        assert!(!json_value_locks_offline(&json!({})));
        for section in OFFLINE_SECTIONS {
            assert!(!json_value_locks_offline(&json!({(section): {}})));
            assert!(!json_value_locks_offline(&json!({(section): {"offline": false}})));
            assert!(json_value_locks_offline(&json!({(section): {"offline": true}})));
            for malformed in [json!(null), json!("strict"), json!(false), json!(0), json!([])] {
                let config = json!({"pure_offline": false, (section): malformed});
                assert!(json_value_locks_offline(&config), "{config}");
            }
        }
    }

    #[test]
    fn pure_offline_persists_atomic_flag_and_fails_closed() {
        let dir = temp_dir("persist");
        let store = SettingsStore::from_data_dir(dir.clone(), true);
        let mut snap = store.load();
        assert!(!snap.pure_offline);
        assert!(!store.is_pure_offline_flag_set());

        snap.pure_offline = true;
        store.save(&snap).expect("save on");
        assert!(store.is_pure_offline_flag_set());
        assert!(store.load().pure_offline);
        assert!(!dir.join("pure_offline.flag.tmp").exists());

        snap.pure_offline = false;
        store.save(&snap).expect("save off");
        assert!(!store.is_pure_offline_flag_set());
        assert!(!store.load().pure_offline);

        // Corrupt settings.json must fail closed.
        std::fs::write(&store.config_path, b"{corrupt").expect("corrupt write");
        assert!(store.load().pure_offline);

        // Corrupt legacy config.json must fail closed.
        std::fs::write(&store.config_path, br#"{"pure_offline":false}"#).expect("reset");
        std::fs::write(dir.join("config.json"), b"not-json").expect("corrupt legacy");
        assert!(store.load().pure_offline);

        // Legacy camelCase pureOffline in config/config.json locks offline.
        std::fs::remove_file(dir.join("config.json")).expect("rm legacy");
        std::fs::create_dir_all(dir.join("config")).expect("mkdir cfg");
        std::fs::write(
            dir.join("config").join("config.json"),
            br#"{"general":{"pureOffline":true}}"#,
        )
        .expect("write nested");
        assert!(store.load().pure_offline);

        // Directory masquerading as pure_offline.flag fails closed.
        std::fs::remove_dir_all(dir.join("config")).expect("rm cfg");
        assert!(!store.load().pure_offline);
        std::fs::create_dir_all(store.pure_offline_flag_path()).expect("flag dir");
        assert!(store.is_pure_offline_flag_set());
        assert!(store.load().pure_offline);

        assert!(store.save(&store.load()).is_err());
        assert!(store.is_pure_offline_flag_set());
        let _ = std::fs::remove_dir_all(&dir);
    }
}
