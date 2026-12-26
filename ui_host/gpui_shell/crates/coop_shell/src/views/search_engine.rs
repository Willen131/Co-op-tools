// Purpose: Omni Search engine: Search.v1 pipe client, 6-category order, no-service fallback, :port/:kill.
// Entry: SearchCategory, CategoryOrder, SearchServiceStatus, SearchEngine, PortProcessEntry.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/search_engine.rs (N-04 WRITE_LOCK).
// Ownership: Stateless queries + pure state types; read-only OS queries, zero process termination.
// Thread: Pipe I/O and filesystem/IPHelper queries run on background worker threads; models Send+Sync.
// Failure: Pipe absence degrades cleanly to user-mode local search; never fakes IPC or kills PIDs.

#[path = "search_ports.rs"]
mod ports;
pub(super) use ports::close_payload;
pub use ports::{is_protected_process, query_live_ports_and_processes, PortBinding, PortProcessEntry};

use std::collections::HashSet;
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use serde::{Deserialize, Serialize};

use crate::catalog::{filter_tools, resolve_tool_icon, TOOL_CATALOG};
use crate::i18n::I18nCatalog;
use crate::theme::IconTileTone;
use crate::views::localized_tool_name;

pub const SEARCH_PIPE_PATH: &str = r"\\.\pipe\CoopTools.Search.v1";
pub const SEARCH_ACK_BYTE: u8 = 0x01;
pub const MAX_SEARCH_REQ_BYTES: usize = 65_536;
pub const MAX_SEARCH_RESP_BYTES: usize = 1_048_576;
pub const CATEGORY_ORDER_FILE: &str = "search_category_order.json";

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SearchCategory {
    Apps,
    Commands,
    Files,
    Content,
    Bookmarks,
    Processes,
}

impl SearchCategory {
    pub const ALL: [Self; 6] = [Self::Apps, Self::Commands, Self::Files, Self::Content, Self::Bookmarks, Self::Processes];

    pub fn id(self) -> &'static str {
        match self {
            Self::Apps => "apps", Self::Commands => "commands", Self::Files => "files",
            Self::Content => "content", Self::Bookmarks => "bookmarks", Self::Processes => "processes",
        }
    }

    pub fn label(self, zh: bool) -> &'static str {
        match (self, zh) {
            (Self::Apps, true) => "应用", (Self::Apps, false) => "Apps",
            (Self::Commands, true) => "命令", (Self::Commands, false) => "Commands",
            (Self::Files, true) => "文件", (Self::Files, false) => "Files",
            (Self::Content, true) => "全文", (Self::Content, false) => "Content",
            (Self::Bookmarks, true) => "书签与算式", (Self::Bookmarks, false) => "Bookmarks",
            (Self::Processes, true) => "端口与进程", (Self::Processes, false) => "Ports",
        }
    }

    pub fn icon(self) -> &'static str {
        match self {
            Self::Apps => "tool-command-palette", Self::Commands => "tool-omni-search",
            Self::Files => "tool-file-dialog", Self::Content => "tool-content-search",
            Self::Bookmarks => "tool-bookmarks", Self::Processes => "tool-port-killer",
        }
    }

    pub fn tone(self) -> IconTileTone {
        match self {
            Self::Apps | Self::Files => IconTileTone::Blue,
            Self::Commands | Self::Processes => IconTileTone::Amber,
            Self::Content => IconTileTone::Green,
            Self::Bookmarks => IconTileTone::Purple,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct CategoryOrder {
    pub order: Vec<SearchCategory>,
}

impl Default for CategoryOrder {
    fn default() -> Self {
        Self {
            order: SearchCategory::ALL.to_vec(),
        }
    }
}

impl CategoryOrder {
    pub fn normalized(mut list: Vec<SearchCategory>) -> Self {
        let mut out = Vec::with_capacity(6);
        for cat in list.drain(..) {
            if !out.contains(&cat) {
                out.push(cat);
            }
        }
        for cat in SearchCategory::ALL {
            if !out.contains(&cat) {
                out.push(cat);
            }
        }
        Self { order: out }
    }

    pub fn rank(&self, cat: SearchCategory) -> usize {
        self.order.iter().position(|c| *c == cat).unwrap_or(6)
    }

    pub fn reorder(&mut self, from: SearchCategory, to: SearchCategory) -> bool {
        if from == to {
            return false;
        }
        let Some(src) = self.order.iter().position(|c| *c == from) else {
            return false;
        };
        let Some(dst) = self.order.iter().position(|c| *c == to) else {
            return false;
        };
        let item = self.order.remove(src);
        self.order.insert(dst, item);
        true
    }

    pub fn move_by(&mut self, cat: SearchCategory, delta: isize) -> bool {
        let Some(idx) = self.order.iter().position(|c| *c == cat) else {
            return false;
        };
        let next = (idx as isize + delta).clamp(0, (self.order.len().saturating_sub(1)) as isize) as usize;
        if next == idx {
            return false;
        }
        let item = self.order.remove(idx);
        self.order.insert(next, item);
        true
    }

    pub fn load_from(dir: &Path) -> Self {
        let path = dir.join(CATEGORY_ORDER_FILE);
        std::fs::read(&path)
            .ok()
            .and_then(|bytes| serde_json::from_slice::<Self>(&bytes).ok())
            .map(|raw| Self::normalized(raw.order))
            .unwrap_or_default()
    }

    pub fn save_to(&self, dir: &Path) -> io::Result<()> {
        std::fs::create_dir_all(dir)?;
        let path = dir.join(CATEGORY_ORDER_FILE);
        let tmp = dir.join(format!("{CATEGORY_ORDER_FILE}.tmp"));
        let bytes = serde_json::to_vec_pretty(self)
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?;
        {
            let mut file = std::fs::File::create(&tmp)?;
            file.write_all(&bytes)?;
            file.sync_all()?;
        }
        std::fs::rename(&tmp, &path)?;
        Ok(())
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SearchServiceStatus {
    MftReady {
        mft_volumes: u32,
    },
    UserIndexBuilding {
        priority_ready: bool,
        user_volumes: u32,
        user_entries: u64,
    },
    UserIndexReady {
        user_volumes: u32,
        user_entries: u64,
    },
    UserModePipe,
    OfflineNoService {
        reason: String,
    },
}

impl SearchServiceStatus {
    /// Connected Search.v1 user-mode index (mftVolumes=0) is a real index, not "no index".
    pub fn has_index(&self) -> bool {
        !matches!(self, Self::OfflineNoService { .. })
    }

    pub fn is_indexing(&self) -> bool {
        matches!(self, Self::UserIndexBuilding { .. })
    }

    pub fn is_full_ready(&self) -> bool {
        matches!(self, Self::MftReady { mft_volumes } if *mft_volumes > 0)
            || matches!(self, Self::UserIndexReady { .. })
    }

    pub fn show_gentle_banner(&self) -> bool {
        matches!(self, Self::OfflineNoService { .. })
    }

    pub fn summary(&self, zh: bool) -> String {
        match (self, zh) {
            (Self::MftReady { mft_volumes }, true) => format!("全盘索引已就绪 · 已覆盖 {mft_volumes} 个磁盘"),
            (Self::MftReady { mft_volumes }, false) => format!("Full-drive index ready · {mft_volumes} drive(s) indexed"),
            (Self::UserIndexReady { user_volumes, user_entries }, true) if *user_volumes > 0 => {
                format!("本地全盘索引已就绪 · {user_volumes} 个磁盘 · {user_entries} 项")
            }
            (Self::UserIndexReady { user_volumes, user_entries }, false) if *user_volumes > 0 => {
                format!("Local full-drive index ready · {user_volumes} drive(s) · {user_entries} items")
            }
            (Self::UserIndexReady { .. } | Self::UserModePipe, true) => {
                "本地索引已连接 · 常用文件夹、应用与工具已就绪".to_string()
            }
            (Self::UserIndexReady { .. } | Self::UserModePipe, false) => {
                "Local index active · Common folders, apps, and tools are ready".to_string()
            }
            (Self::UserIndexBuilding { priority_ready: true, user_entries, .. }, true) => {
                format!("常用目录已就绪 · 正在继续索引（已扫描 {user_entries} 项）")
            }
            (Self::UserIndexBuilding { priority_ready: true, user_entries, .. }, false) => {
                format!("Priority folders ready · Indexing drives ({user_entries} items)")
            }
            (Self::UserIndexBuilding { user_entries, .. }, true) => {
                format!("正在建立本地索引 · 已扫描 {user_entries} 项")
            }
            (Self::UserIndexBuilding { user_entries, .. }, false) => {
                format!("Indexing local drives · {user_entries} items")
            }
            (Self::OfflineNoService { .. }, true) => "本地快速检索已就绪 · 如需全盘索引可按需启动搜索".to_string(),
            (Self::OfflineNoService { .. }, false) => "Local search ready · Start on-demand search for full-drive indexing".to_string(),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SearchAction {
    SummonTool { tool_id: u16, payload: String },
    SystemCommand(String),
    OpenUrl(String),
    OpenApp(String),
    OpenFile(PathBuf),
    QuickLookFile(PathBuf),
    OpenPortKiller { query: String, pid: u32, protected: bool },
    CopyMathResult(String),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SearchResultItem {
    pub id: String,
    pub category: SearchCategory,
    pub title: String,
    pub subtitle: String,
    pub badge: String,
    pub icon: String,
    pub system_icon: Option<super::icons::WireIcon>,
    pub highlight: Option<std::ops::Range<usize>>,
    pub path: Option<PathBuf>,
    pub line: Option<u32>,
    pub protected: bool,
    pub action: SearchAction,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum QueryMode {
    Omni,
    Content,
    Port { filter: String },
    Kill { filter: String },
    Math { expr: String },
}

fn strip_content_token_prefix(tok: &str) -> Option<&str> {
    if let Some(rest) = tok.strip_prefix("内容:") {
        return Some(rest);
    }
    if let Some(rest) = tok.strip_prefix("内容：") {
        return Some(rest);
    }
    let lower = tok.to_ascii_lowercase();
    if lower.starts_with("content:") {
        return Some(&tok[8..]);
    }
    if lower.starts_with("in:") {
        return Some(&tok[3..]);
    }
    None
}

pub fn has_content_predicate(raw: &str) -> bool {
    raw.split_whitespace()
        .any(|tok| strip_content_token_prefix(tok).is_some())
}

pub fn normalize_content_query(raw: &str) -> String {
    let trimmed = raw.trim();
    if let Some(rest) = strip_content_token_prefix(trimmed) {
        if !trimmed.contains(char::is_whitespace) {
            return rest.trim().to_string();
        }
        // Single-prefix content query like `content:hello world` without other predicates.
        let has_other_filter = rest.split_whitespace().any(|t| t.contains(':'));
        if !has_other_filter {
            return rest.trim().to_string();
        }
    }
    trimmed
        .split_whitespace()
        .map(|tok| match strip_content_token_prefix(tok) {
            Some(rest) => format!("content:{rest}"),
            None => tok.to_string(),
        })
        .collect::<Vec<_>>()
        .join(" ")
}

pub fn parse_query_mode(raw: &str) -> QueryMode {
    let trimmed = raw.trim();
    if let Some(rest) = trimmed.strip_prefix(":port") {
        return QueryMode::Port {
            filter: rest.trim().to_string(),
        };
    }
    if let Some(rest) = trimmed.strip_prefix(":kill") {
        return QueryMode::Kill {
            filter: rest.trim().to_string(),
        };
    }
    if let Some(rest) = trimmed.strip_prefix('=') {
        return QueryMode::Math {
            expr: rest.trim().to_string(),
        };
    }
    if has_content_predicate(trimmed) {
        return QueryMode::Content;
    }
    QueryMode::Omni
}

/// Normalize Windows extended-length paths (`\\?\C:\...`, `\\?\UNC\server\share`) for display.
pub fn display_extended_path(raw: &str) -> String {
    if let Some(unc) = raw.strip_prefix(r"\\?\UNC\") {
        return format!(r"\\{unc}");
    }
    if let Some(local) = raw.strip_prefix(r"\\?\") {
        return local.to_string();
    }
    raw.to_string()
}

/// Clean parent directory path for result subtitle ("title + parent path").
pub fn parent_display_path(raw: &str) -> String {
    let clean = display_extended_path(raw);
    match Path::new(&clean).parent() {
        Some(parent) if !parent.as_os_str().is_empty() => {
            let s = parent.to_string_lossy();
            if s.starts_with(r"\\") && s.ends_with('\\') && s.len() > 2 {
                s.trim_end_matches('\\').to_string()
            } else {
                s.into_owned()
            }
        }
        _ => clean,
    }
}

#[derive(Debug, Serialize)]
struct PipeRequest<'a> {
    op: &'a str,
    #[serde(skip_serializing_if = "Option::is_none")]
    query: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    root: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    limit: Option<u32>,
}

#[derive(Debug, Deserialize)]
struct PipeResponse {
    ok: bool,
    #[serde(default)]
    error: Option<String>,
    #[serde(default, rename = "mftVolumes")]
    mft_volumes: Option<u32>,
    #[serde(default, rename = "userReady")]
    user_ready: Option<bool>,
    #[serde(default, rename = "userFullReady")]
    user_full_ready: Option<bool>,
    #[serde(default, rename = "userVolumes")]
    user_volumes: Option<u32>,
    #[serde(default, rename = "userEntries")]
    user_entries: Option<u64>,
    #[serde(default)]
    results: Vec<PipeResultRow>,
}

#[derive(Debug, Deserialize)]
struct PipeResultRow {
    #[serde(default)]
    path: String,
    #[serde(default)]
    name: String,
    #[serde(default)]
    kind: String,
    #[serde(default)]
    snippet: Option<String>,
    icon: Option<String>,
    match_offset: Option<usize>,
    match_len: Option<usize>,
    #[serde(default)]
    line: Option<u32>,
}

/// Exchange one length-prefixed UTF-8 JSON frame per `.agent_bus/contracts/search.md`.
pub fn exchange_search_frame<S: Read + Write>(stream: &mut S, request_json: &[u8]) -> io::Result<Vec<u8>> {
    if request_json.is_empty()
        || request_json.len() > MAX_SEARCH_REQ_BYTES
        || request_json.contains(&0)
        || request_json.starts_with(&[0xEF, 0xBB, 0xBF])
    {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "invalid search request frame"));
    }
    let len_bytes = (request_json.len() as u32).to_le_bytes();
    stream.write_all(&len_bytes)?;
    stream.write_all(request_json)?;
    stream.flush()?;

    let mut resp_len_buf = [0u8; 4];
    stream.read_exact(&mut resp_len_buf)?;
    let resp_len = u32::from_le_bytes(resp_len_buf) as usize;
    if resp_len == 0 || resp_len > MAX_SEARCH_RESP_BYTES {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "invalid search response length"));
    }
    let mut body = vec![0u8; resp_len];
    stream.read_exact(&mut body)?;
    if body.contains(&0) || body.starts_with(&[0xEF, 0xBB, 0xBF]) {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "invalid search response payload"));
    }
    // Best-effort 1-byte ack so Search.v1 broker's post-send read completes immediately.
    let _ = stream.write_all(&[SEARCH_ACK_BYTE]);
    let _ = stream.flush();
    Ok(body)
}

fn status_from_pipe_response(resp: PipeResponse) -> SearchServiceStatus {
    if !resp.ok {
        return SearchServiceStatus::OfflineNoService {
            reason: resp.error.unwrap_or_else(|| "status_rejected".to_string()),
        };
    }
    let mft_vols = resp.mft_volumes.unwrap_or(0);
    if mft_vols > 0 {
        return SearchServiceStatus::MftReady { mft_volumes: mft_vols };
    }
    let has_user_fields = resp.user_full_ready.is_some()
        || resp.user_ready.is_some()
        || resp.user_volumes.is_some()
        || resp.user_entries.is_some();
    if !has_user_fields {
        return SearchServiceStatus::UserModePipe;
    }
    let user_volumes = resp.user_volumes.unwrap_or(0);
    let user_entries = resp.user_entries.unwrap_or(0);
    match resp.user_full_ready {
        Some(true) => SearchServiceStatus::UserIndexReady { user_volumes, user_entries },
        Some(false) => SearchServiceStatus::UserIndexBuilding {
            priority_ready: resp.user_ready.unwrap_or(false),
            user_volumes,
            user_entries,
        },
        None if resp.user_ready == Some(false) => SearchServiceStatus::UserIndexBuilding {
            priority_ready: false,
            user_volumes,
            user_entries,
        },
        None => SearchServiceStatus::UserIndexReady { user_volumes, user_entries },
    }
}

pub fn parse_search_status_response(raw: &[u8]) -> SearchServiceStatus {
    match serde_json::from_slice::<PipeResponse>(raw) {
        Ok(resp) => status_from_pipe_response(resp),
        Err(err) => SearchServiceStatus::OfflineNoService { reason: err.to_string() },
    }
}

fn call_search_pipe(pipe_path: &str, req: &PipeRequest<'_>, timeout: Duration) -> io::Result<PipeResponse> {
    let payload = serde_json::to_vec(req)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidInput, e))?;
    let file = crate::pipe::connect(pipe_path, None, true)?;
    let mut timed = crate::pipe::TimedPipe(file, Instant::now() + timeout);
    let raw = exchange_search_frame(&mut timed, &payload)?;
    serde_json::from_slice::<PipeResponse>(&raw)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))
}

pub fn probe_search_service(pipe_path: &str) -> SearchServiceStatus {
    let req = PipeRequest {
        op: "status",
        query: None,
        root: None,
        limit: None,
    };
    match call_search_pipe(pipe_path, &req, Duration::from_millis(900)) {
        Ok(resp) => status_from_pipe_response(resp),
        Err(err) => SearchServiceStatus::OfflineNoService {
            reason: err.to_string(),
        },
    }
}

pub fn parse_search_pipe_response(op: &str, raw: &[u8]) -> Result<Vec<SearchResultItem>, String> {
    let resp = serde_json::from_slice::<PipeResponse>(raw).map_err(|e| e.to_string())?;
    if !resp.ok {
        return Err(resp.error.unwrap_or_else(|| "search_failed".to_string()));
    }
    Ok(map_pipe_rows(op, resp.results, "en"))
}

pub fn query_search_pipe(
    pipe_path: &str,
    op: &str,
    query: &str,
    root: Option<&str>,
    limit: u32,
) -> Result<Vec<SearchResultItem>, String> {
    query_search_pipe_localized(pipe_path, op, query, root, limit, "en")
}

fn query_search_pipe_localized(
    pipe_path: &str,
    op: &str,
    query: &str,
    root: Option<&str>,
    limit: u32,
    locale: &str,
) -> Result<Vec<SearchResultItem>, String> {
    let trimmed = query.trim();
    if trimmed.is_empty() || trimmed.encode_utf16().count() > 1024 {
        return Err("invalid_query".to_string());
    }
    let req = PipeRequest { op, query: Some(trimmed), root, limit: Some(limit.clamp(1, 200)) };
    let resp = call_search_pipe(pipe_path, &req, Duration::from_secs(2)).map_err(|e| e.to_string())?;
    if !resp.ok {
        return Err(resp.error.unwrap_or_else(|| "search_failed".to_string()));
    }
    Ok(map_pipe_rows(op, resp.results, locale))
}

fn command_item(idx: usize, id: &str, locale: &str) -> Option<SearchResultItem> {
    let (title, subtitle, icon, action) = if let Some(tool) = TOOL_CATALOG.iter().find(|t| t.key == id) {
        let name = if locale == "zh" { tool.name_zh } else { tool.name_en };
        (name, "Co-op Tools", resolve_tool_icon(tool.key),
         SearchAction::SummonTool { tool_id: tool.tool_id, payload: String::new() })
    } else {
        let (title, subtitle) = super::commands::resolve(id)?.label(locale);
        (title, subtitle, SearchCategory::Commands.icon().to_string(), SearchAction::SystemCommand(id.to_string()))
    };
    Some(SearchResultItem {
        id: format!("pipe-launcher-{idx}"),
        category: SearchCategory::Commands,
        title: title.into(),
        subtitle: subtitle.into(),
        badge: subtitle.into(),
        icon,
        system_icon: None,
        highlight: None,
        path: None,
        line: None,
        protected: false,
        action,
    })
}

pub(super) fn valid_apps_folder(target: &str) -> bool {
    let Some(id) = target.strip_prefix(r"shell:AppsFolder\") else { return false };
    let Some((package, app)) = id.split_once('!') else { return false };
    id.len() <= 256 && [package, app].iter().all(|part| {
        part.bytes().any(|b| b.is_ascii_alphanumeric()) &&
        part.bytes().all(|b| b.is_ascii_alphanumeric() || b"._-".contains(&b))
    })
}

fn snippet_range(row: &PipeResultRow, prefix: usize) -> Option<std::ops::Range<usize>> {
    let text = row.snippet.as_deref()?;
    let offset = row.match_offset?;
    let end = offset.checked_add(row.match_len?)?;
    if offset == end { return None; }
    let mut units = 0;
    let mut start = None;
    for (byte, ch) in text.char_indices() {
        if units == offset { start = Some(byte); }
        units += ch.len_utf16();
        if units == end { return Some(prefix + start?..prefix + byte + ch.len_utf8()); }
    }
    None
}

fn map_pipe_rows(op: &str, rows: Vec<PipeResultRow>, locale: &str) -> Vec<SearchResultItem> {
    rows.into_iter()
        .enumerate()
        .filter_map(|(idx, row)| {
            let kind_l = row.kind.to_ascii_lowercase();
            // Resolve the wire type before considering URLs or files. A malformed command
            // must never fall through to a different handler, even with a forged kind.
            if kind_l == "command" || row.path.get(..4).is_some_and(|s| s.eq_ignore_ascii_case("cmd:")) {
                if op != "launcher" || kind_l != "command" {
                    return None;
                }
                return command_item(idx, row.path.strip_prefix("cmd://")?, locale);
            }
            let is_calc = kind_l == "calculation" || kind_l == "calc";
            let is_bookmark = op == "launcher" && kind_l == "bookmark";
            let clean_path = display_extended_path(&row.path);
            let raw_name = if row.name.trim().is_empty() {
                Path::new(&clean_path)
                    .file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or(&clean_path)
                    .to_string()
            } else {
                row.name.clone()
            };
            if is_calc {
                let answer = raw_name.trim().strip_prefix('=').unwrap_or(raw_name.trim()).trim().to_string();
                return Some(SearchResultItem {
                    id: format!("pipe-{op}-calc-{idx}"),
                    category: SearchCategory::Bookmarks,
                    title: format!("= {answer}"),
                    subtitle: row.snippet.clone().unwrap_or_else(|| "Calc".to_string()),
                    badge: "Calc".to_string(),
                    icon: "tool-calculator".to_string(),
                    system_icon: None,
                    highlight: None,
                    path: None,
                    line: None,
                    protected: false,
                    action: SearchAction::CopyMathResult(answer),
                });
            }
            if is_bookmark {
                return Some(SearchResultItem {
                    id: format!("pipe-{op}-bm-{idx}"),
                    category: SearchCategory::Bookmarks,
                    title: raw_name,
                    subtitle: row.path.clone(),
                    badge: "Bookmark".to_string(),
                    icon: SearchCategory::Bookmarks.icon().to_string(),
                    system_icon: row.icon.and_then(super::icons::WireIcon::new),
                    highlight: None,
                    path: None,
                    line: None,
                    protected: false,
                    action: SearchAction::OpenUrl(row.path),
                });
            }
            let category = if op == "content" || kind_l == "content" {
                SearchCategory::Content
            } else if kind_l == "app" || clean_path.to_ascii_lowercase().ends_with(".lnk") {
                SearchCategory::Apps
            } else {
                SearchCategory::Files
            };
            let uwp = op == "launcher" && kind_l == "app" && valid_apps_folder(&row.path);
            if !uwp && (clean_path.contains('\0') || !Path::new(&clean_path).is_absolute()) {
                return None;
            }
            let parent = if uwp { row.path.clone() } else { parent_display_path(&clean_path) };
            let prefix = row.line.map(|line| format!("L{line} · ")).unwrap_or_default();
            let highlight = snippet_range(&row, prefix.len());
            let subtitle = match &row.snippet {
                Some(snip) => format!("{prefix}{snip} · {parent}"),
                None => parent,
            };
            let path = PathBuf::from(clean_path);
            Some(SearchResultItem {
                id: format!("pipe-{op}-{idx}"),
                category,
                title: raw_name,
                subtitle,
                badge: if row.kind.is_empty() { op.to_string() } else { row.kind },
                icon: category.icon().to_string(),
                system_icon: row.icon.and_then(super::icons::WireIcon::new),
                highlight,
                path: (!uwp).then(|| path.clone()),
                line: row.line,
                protected: false,
                action: if uwp { SearchAction::OpenApp(row.path) } else { SearchAction::OpenFile(path) },
            })
        })
        .collect()
}

/// Safe recursive-descent arithmetic evaluator (no shell, no recursion DoS).
pub fn evaluate_inline_math(input: &str) -> Option<String> {
    let src = input.trim().strip_prefix('=').unwrap_or(input.trim()).trim();
    if src.is_empty() || src.len() > 128 {
        return None;
    }
    let has_op = src.chars().any(|c| matches!(c, '+' | '-' | '*' | '/' | '%' | '(' | ')'));
    let is_hex = src.starts_with("0x") || src.starts_with("0X");
    if !has_op && !is_hex {
        return None;
    }
    let bytes = src.as_bytes();
    let mut pos = 0usize;
    let val = parse_expr(bytes, &mut pos, 0)?;
    skip_ws(bytes, &mut pos);
    if pos != bytes.len() || !val.is_finite() {
        return None;
    }
    if (val.fract()).abs() < 1e-10 && val.abs() < 1e15 {
        Some(format!("{}", val.round() as i64))
    } else {
        let s = format!("{val:.6}");
        Some(s.trim_end_matches('0').trim_end_matches('.').to_string())
    }
}

fn skip_ws(b: &[u8], pos: &mut usize) {
    while *pos < b.len() && b[*pos].is_ascii_whitespace() {
        *pos += 1;
    }
}

fn parse_expr(b: &[u8], pos: &mut usize, depth: usize) -> Option<f64> {
    if depth > 16 {
        return None;
    }
    let mut lhs = parse_term(b, pos, depth + 1)?;
    loop {
        skip_ws(b, pos);
        if *pos >= b.len() {
            break;
        }
        match b[*pos] {
            b'+' => {
                *pos += 1;
                lhs += parse_term(b, pos, depth + 1)?;
            }
            b'-' => {
                *pos += 1;
                lhs -= parse_term(b, pos, depth + 1)?;
            }
            _ => break,
        }
    }
    Some(lhs)
}

fn parse_term(b: &[u8], pos: &mut usize, depth: usize) -> Option<f64> {
    let mut lhs = parse_factor(b, pos, depth + 1)?;
    loop {
        skip_ws(b, pos);
        if *pos >= b.len() {
            break;
        }
        match b[*pos] {
            b'*' => {
                *pos += 1;
                lhs *= parse_factor(b, pos, depth + 1)?;
            }
            b'/' => {
                *pos += 1;
                let rhs = parse_factor(b, pos, depth + 1)?;
                if rhs.abs() < f64::EPSILON {
                    return None;
                }
                lhs /= rhs;
            }
            b'%' => {
                *pos += 1;
                let rhs = parse_factor(b, pos, depth + 1)?;
                if rhs.abs() < f64::EPSILON {
                    return None;
                }
                lhs %= rhs;
            }
            _ => break,
        }
    }
    Some(lhs)
}

fn parse_factor(b: &[u8], pos: &mut usize, depth: usize) -> Option<f64> {
    if depth > 24 {
        return None;
    }
    skip_ws(b, pos);
    if *pos >= b.len() {
        return None;
    }
    match b[*pos] {
        b'+' => {
            *pos += 1;
            parse_factor(b, pos, depth + 1)
        }
        b'-' => {
            *pos += 1;
            Some(-parse_factor(b, pos, depth + 1)?)
        }
        b'(' => {
            *pos += 1;
            let val = parse_expr(b, pos, depth + 1)?;
            skip_ws(b, pos);
            if *pos < b.len() && b[*pos] == b')' {
                *pos += 1;
                Some(val)
            } else {
                None
            }
        }
        _ => parse_number(b, pos),
    }
}

fn parse_number(b: &[u8], pos: &mut usize) -> Option<f64> {
    let start = *pos;
    if start + 2 <= b.len() && b[start] == b'0' && (b[start + 1] == b'x' || b[start + 1] == b'X') {
        *pos += 2;
        let hex_start = *pos;
        while *pos < b.len() && b[*pos].is_ascii_hexdigit() {
            *pos += 1;
        }
        if *pos == hex_start {
            return None;
        }
        let s = std::str::from_utf8(&b[hex_start..*pos]).ok()?;
        return u64::from_str_radix(s, 16).ok().map(|v| v as f64);
    }
    let mut dot = false;
    while *pos < b.len() && (b[*pos].is_ascii_digit() || (!dot && b[*pos] == b'.')) {
        if b[*pos] == b'.' {
            dot = true;
        }
        *pos += 1;
    }
    if *pos == start {
        return None;
    }
    std::str::from_utf8(&b[start..*pos]).ok()?.parse::<f64>().ok()
}









pub fn map_port_entries(by_port: bool, filter: &str, entries: &[PortProcessEntry], zh: bool) -> Vec<SearchResultItem> {
    let i18n = I18nCatalog::load(if zh { "zh" } else { "en" });
    map_port_entries_i18n(by_port, filter, entries, &i18n)
}

pub fn map_port_entries_i18n(
    by_port: bool,
    filter: &str,
    entries: &[PortProcessEntry],
    i18n: &I18nCatalog,
) -> Vec<SearchResultItem> {
    let prefix = if by_port { ":port" } else { ":kill" };
    let name_only = match i18n.code() {
        "zh" => "(仅进程名)",
        "zh-TW" => "(僅處理程序名稱)",
        "ar" => "(الاسم فقط)",
        _ => "(name only)",
    };
    let protected_badge = match i18n.code() {
        "zh" => "受保护",
        "zh-TW" => "受保護",
        "ar" => "محمي",
        _ => "Protected",
    };
    entries
        .iter()
        .map(|entry| {
            let port_summary = if entry.ports.is_empty() {
                String::new()
            } else {
                let joined = entry
                    .ports
                    .iter()
                    .take(4)
                    .map(|b| format!("{}:{}", b.proto, b.port))
                    .collect::<Vec<_>>()
                    .join(" · ");
                if entry.ports.len() > 4 {
                    format!("{joined} +{}", entry.ports.len() - 4)
                } else {
                    joined
                }
            };
            let path_text = entry.image_path.as_deref().unwrap_or(name_only);
            let subtitle = if port_summary.is_empty() {
                format!("PID {} · PPID {} · {path_text}", entry.pid, entry.ppid)
            } else {
                format!("PID {} · {port_summary} · {path_text}", entry.pid)
            };
            let badge = if entry.protected {
                protected_badge.to_string()
            } else if let Some(first) = entry.ports.first() {
                format!("{}:{}", first.proto, first.port)
            } else {
                format!("PID {}", entry.pid)
            };
            let summon_query = if by_port && !filter.trim().is_empty() {
                format!("{prefix} {}", filter.trim())
            } else {
                format!(":kill {}", entry.pid)
            };
            SearchResultItem {
                id: format!("proc-{}", entry.pid),
                category: SearchCategory::Processes,
                title: entry.name.clone(),
                subtitle,
                badge,
                icon: "tool-port-killer".to_string(),
                system_icon: None,
                highlight: None,
                path: entry.image_path.as_ref().map(PathBuf::from),
                line: None,
                protected: entry.protected,
                action: SearchAction::OpenPortKiller {
                    pid: entry.pid,
                    query: summon_query,
                    protected: entry.protected,
                },
            }
        })
        .collect()
}

/// Resolve local fallback roots. In portable test sandboxes where both `portable.flag`
/// and `<data_dir>/search-fixture.flag` exist, strictly confine scanning to
/// `<data_dir>/search-fixtures/` and NEVER fall back to real user profile directories.
pub fn resolve_fallback_roots(data_dir: &Path) -> Vec<PathBuf> {
    if !data_dir.as_os_str().is_empty() {
        let has_portable = data_dir.join("portable.flag").is_file()
            || data_dir
                .parent()
                .is_some_and(|p| p.join("portable.flag").is_file());
        let has_fixture_flag = data_dir.join("search-fixture.flag").is_file();
        if has_portable && has_fixture_flag {
            let fixtures = data_dir.join("search-fixtures");
            return if fixtures.is_dir() {
                vec![fixtures]
            } else {
                Vec::new()
            };
        }
    }
    default_user_roots()
}

pub fn default_user_roots() -> Vec<PathBuf> {
    let mut roots = Vec::new();
    if let Some(profile) = std::env::var_os("USERPROFILE") {
        let base = PathBuf::from(profile);
        for rel in ["Desktop", "Documents", "Downloads"] {
            let p = base.join(rel);
            if p.is_dir() {
                roots.push(p);
            }
        }
    }
    if let Some(appdata) = std::env::var_os("APPDATA") {
        let start = PathBuf::from(appdata)
            .join("Microsoft")
            .join("Windows")
            .join("Start Menu")
            .join("Programs");
        if start.is_dir() {
            roots.push(start);
        }
    }
    roots
}

#[derive(Debug, Clone)]
pub struct FallbackIndexEntry {
    pub name: String,
    pub lower_name: String,
    pub parent_display: String,
    pub path: PathBuf,
    pub category: SearchCategory,
    pub is_app: bool,
    pub is_dir: bool,
}

pub fn build_fallback_snapshot(roots: &[PathBuf], max_entries: usize) -> Vec<FallbackIndexEntry> {
    let mut out = Vec::new();
    let mut visited_dirs = 0usize;
    let mut stack: Vec<(PathBuf, u8)> = roots.iter().cloned().map(|r| (r, 0)).collect();

    while let Some((dir, depth)) = stack.pop() {
        if out.len() >= max_entries || visited_dirs >= 64 {
            break;
        }
        visited_dirs += 1;
        let Ok(rd) = std::fs::read_dir(&dir) else { continue; };
        for entry in rd.flatten().take(200) {
            let path = entry.path();
            let Some(name_os) = path.file_name() else { continue; };
            let name = name_os.to_string_lossy().to_string();
            let lower_name = name.to_ascii_lowercase();
            let is_dir = entry.file_type().map(|t| t.is_dir()).unwrap_or(false);
            let is_app = lower_name.ends_with(".lnk")
                || lower_name.ends_with(".exe")
                || lower_name.ends_with(".appref-ms");
            let category = if is_app { SearchCategory::Apps } else { SearchCategory::Files };
            let parent_display = parent_display_path(&path.to_string_lossy());
            out.push(FallbackIndexEntry {
                name: name.clone(),
                lower_name,
                parent_display,
                path: path.clone(),
                category,
                is_app,
                is_dir,
            });
            if out.len() >= max_entries {
                break;
            }
            if is_dir && depth < 2 && !name.starts_with('.') {
                stack.push((path, depth + 1));
            }
        }
    }
    out
}

pub fn match_fallback_snapshot(
    snapshot: &[FallbackIndexEntry],
    query: &str,
    max_hits: usize,
) -> Vec<SearchResultItem> {
    let q = query.trim().to_ascii_lowercase();
    if q.is_empty() {
        return Vec::new();
    }
    let tokens: Vec<&str> = q.split_whitespace().collect();
    if tokens.is_empty() {
        return Vec::new();
    }
    let mut out = Vec::new();
    for entry in snapshot {
        let matched = if tokens.len() == 1 {
            entry.lower_name.contains(tokens[0])
        } else {
            tokens.iter().all(|tok| entry.lower_name.contains(tok))
        };
        if matched {
            out.push(SearchResultItem {
                id: format!("local-{}-{}", out.len(), entry.lower_name),
                category: entry.category,
                title: entry.name.clone(),
                subtitle: entry.parent_display.clone(),
                badge: if entry.is_app { "App".into() } else if entry.is_dir { "Dir".into() } else { "File".into() },
                icon: entry.category.icon().to_string(),
                system_icon: None,
                highlight: None,
                path: Some(entry.path.clone()),
                line: None,
                protected: false,
                action: SearchAction::OpenFile(entry.path.clone()),
            });
            if out.len() >= max_hits {
                break;
            }
        }
    }
    out
}

pub fn scan_local_fallback_roots(
    roots: &[PathBuf],
    query: &str,
    max_hits: usize,
) -> Vec<SearchResultItem> {
    let q = query.trim().to_ascii_lowercase();
    if q.is_empty() {
        return Vec::new();
    }
    let snapshot = build_fallback_snapshot(roots, 2048);
    match_fallback_snapshot(&snapshot, query, max_hits)
}

fn localized_calc_badge(i18n: &I18nCatalog) -> String {
    match i18n.code() {
        "zh" => "计算",
        "zh-TW" => "計算",
        "ar" => "حساب",
        _ => "Calc",
    }
    .to_string()
}

fn localized_copy_math_hint(i18n: &I18nCatalog) -> &'static str {
    match i18n.code() {
        "zh" => "按 Enter 复制结果",
        "zh-TW" => "按 Enter 複製結果",
        "ar" => "اضغط Enter لنسخ النتيجة",
        _ => "Press Enter to copy",
    }
}

fn filter_tools_localized(
    query: &str,
    i18n: &I18nCatalog,
    allow_empty_catalog: bool,
) -> Vec<&'static crate::catalog::ToolDescriptor> {
    let q = query.trim().to_lowercase();
    if q.is_empty() {
        return if allow_empty_catalog {
            TOOL_CATALOG.iter().collect()
        } else {
            Vec::new()
        };
    }
    let mut hits = filter_tools(query);
    for tool in TOOL_CATALOG {
        if hits.iter().any(|t| t.tool_id == tool.tool_id) {
            continue;
        }
        let name = localized_tool_name(tool, i18n).to_lowercase();
        let desc = tool.description(i18n).to_lowercase();
        if name.contains(&q) || desc.contains(&q) {
            hits.push(tool);
        }
    }
    hits
}

fn push_math_item(items: &mut Vec<SearchResultItem>, id: &str, expr: &str, i18n: &I18nCatalog) {
    if let Some(ans) = evaluate_inline_math(expr) {
        items.push(SearchResultItem {
            id: id.to_string(),
            category: SearchCategory::Bookmarks,
            title: format!("= {ans}"),
            subtitle: format!("{} · {}", expr.trim(), localized_copy_math_hint(i18n)),
            badge: localized_calc_badge(i18n),
            icon: "tool-calculator".to_string(),
            system_icon: None,
            highlight: None,
            path: None,
            line: None,
            protected: false,
            action: SearchAction::CopyMathResult(ans),
        });
    }
}

fn push_command_items(
    items: &mut Vec<SearchResultItem>,
    query: &str,
    active_filter: Option<SearchCategory>,
    i18n: &I18nCatalog,
) {
    let allow_empty = active_filter == Some(SearchCategory::Commands);
    for tool in filter_tools_localized(query, i18n, allow_empty) {
        items.push(SearchResultItem {
            id: format!("cmd-{}", tool.key),
            category: SearchCategory::Commands,
            title: localized_tool_name(tool, i18n),
            subtitle: tool.description(i18n),
            badge: i18n.tr(tool.module_page.title_i18n_key(), "Tools"),
            icon: resolve_tool_icon(tool.key),
            system_icon: None,
            highlight: None,
            path: None,
            line: None,
            protected: false,
            action: SearchAction::SummonTool {
                tool_id: tool.tool_id,
                payload: String::new(),
            },
        });
    }
}

/// Sub-millisecond synchronous search for instant (<10ms) window expansion.
pub fn run_instant_local_search_i18n(
    query: &str,
    snapshot: &[FallbackIndexEntry],
    order: &CategoryOrder,
    active_filter: Option<SearchCategory>,
    i18n: &I18nCatalog,
) -> Vec<SearchResultItem> {
    let trimmed = query.trim();
    if trimmed.is_empty() && active_filter.is_none() {
        return Vec::new();
    }
    let mut items = Vec::new();
    match parse_query_mode(query) {
        QueryMode::Math { expr } => push_math_item(&mut items, "math-eval", &expr, i18n),
        QueryMode::Omni => {
            push_math_item(&mut items, "math-inline", query, i18n);
            push_command_items(&mut items, query, active_filter, i18n);
            if !trimmed.is_empty() && !snapshot.is_empty() {
                items.extend(match_fallback_snapshot(snapshot, trimmed, 60));
            }
        }
        QueryMode::Port { .. } | QueryMode::Kill { .. } | QueryMode::Content => {}
    }
    rank_and_filter_results(items, order, active_filter)
}

pub fn run_local_search(
    query: &str,
    pipe_path: &str,
    fallback_roots: &[PathBuf],
    order: &CategoryOrder,
    active_filter: Option<SearchCategory>,
    zh: bool,
) -> (Vec<SearchResultItem>, Option<String>) {
    let i18n = I18nCatalog::load(if zh { "zh" } else { "en" });
    let (ranked, unavailable) =
        run_local_search_i18n(query, pipe_path, fallback_roots, order, active_filter, &i18n);
    let note = unavailable.then(|| {
        if zh {
            "全文检索服务暂未启动".to_string()
        } else {
            "Full-text index is not running yet".to_string()
        }
    });
    (ranked, note)
}

pub fn run_background_search_i18n(
    query: &str,
    pipe_path: &str,
    snapshot: &[FallbackIndexEntry],
    fallback_roots: &[PathBuf],
    order: &CategoryOrder,
    active_filter: Option<SearchCategory>,
    i18n: &I18nCatalog,
) -> (Vec<SearchResultItem>, bool) {
    if query.trim().is_empty() && active_filter.is_none() {
        return (Vec::new(), false);
    }
    let mut items = Vec::new();
    let mut content_unavailable = false;
    match parse_query_mode(query) {
        QueryMode::Port { filter } => {
            let entries = query_live_ports_and_processes(true, &filter);
            items.extend(map_port_entries_i18n(true, &filter, &entries, i18n));
        }
        QueryMode::Kill { filter } => {
            let entries = query_live_ports_and_processes(false, &filter);
            items.extend(map_port_entries_i18n(false, &filter, &entries, i18n));
        }
        QueryMode::Math { expr } => push_math_item(&mut items, "math-eval", &expr, i18n),
        QueryMode::Content => {
            let term = normalize_content_query(query);
            if !term.is_empty() {
                match query_search_pipe(pipe_path, "content", &term, None, 60) {
                    Ok(rows) => items.extend(rows),
                    Err(_) => content_unavailable = true,
                }
            }
        }
        QueryMode::Omni => {
            let trimmed = query.trim();
            if active_filter == Some(SearchCategory::Content) && !trimmed.is_empty() {
                match query_search_pipe(pipe_path, "content", trimmed, None, 60) {
                    Ok(rows) => items.extend(rows),
                    Err(_) => content_unavailable = true,
                }
            } else {
                push_math_item(&mut items, "math-inline", query, i18n);
                push_command_items(&mut items, query, active_filter, i18n);
                if !trimmed.is_empty() {
                    let mut seen_paths: HashSet<String> = HashSet::new();
                    let mut push_dedup = |rows: Vec<SearchResultItem>, dst: &mut Vec<SearchResultItem>| {
                        for item in rows {
                            if let Some(p) = &item.path {
                                let key = p.to_string_lossy().to_ascii_lowercase();
                                if !seen_paths.insert(key) {
                                    continue;
                                }
                            }
                            dst.push(item);
                        }
                    };
                    if let Ok(rows) = query_search_pipe_localized(pipe_path, "launcher", trimmed, None, 25, i18n.code()) {
                        push_dedup(rows, &mut items);
                    }
                    let mut files_pipe_ok = false;
                    if let Ok(rows) = query_search_pipe(pipe_path, "files", trimmed, None, 60) {
                        push_dedup(rows, &mut items);
                        files_pipe_ok = true;
                    }
                    if !files_pipe_ok {
                        let fallback = if !snapshot.is_empty() {
                            match_fallback_snapshot(snapshot, trimmed, 60)
                        } else {
                            scan_local_fallback_roots(fallback_roots, trimmed, 60)
                        };
                        push_dedup(fallback, &mut items);
                    }
                }
            }
        }
    }
    (rank_and_filter_results(items, order, active_filter), content_unavailable)
}

pub fn run_local_search_i18n(
    query: &str,
    pipe_path: &str,
    fallback_roots: &[PathBuf],
    order: &CategoryOrder,
    active_filter: Option<SearchCategory>,
    i18n: &I18nCatalog,
) -> (Vec<SearchResultItem>, bool) {
    run_background_search_i18n(query, pipe_path, &[], fallback_roots, order, active_filter, i18n)
}

pub fn rank_and_filter_results(
    mut items: Vec<SearchResultItem>,
    order: &CategoryOrder,
    active_filter: Option<SearchCategory>,
) -> Vec<SearchResultItem> {
    if let Some(cat) = active_filter {
        items.retain(|i| i.category == cat);
    }
    items.sort_by_key(|item| order.rank(item.category));
    items
}
