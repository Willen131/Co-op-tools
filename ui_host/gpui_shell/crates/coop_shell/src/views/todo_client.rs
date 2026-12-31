// Purpose: TodoSync (ToolId 28) IPC protocol models, JSON builders, and SID reply pipe server.
// Entry: TodoTaskItem, TodoListResponse, TodoStatsResponse, TodoReplyServer, build_todo_*_payload.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/todo_client.rs (N-05 WRITE_LOCK).
// Ownership: RAII Win32 named-pipe server handle for CoopTools.Todo.Reply.<id>; zero network I/O.
// Thread: Reply pipe wait/read runs on background threads only; models are Send+Sync.
// Failure: Returns io::Error on pipe/timeout/PID mismatch; never fakes tasks or mutates real AppData.

use std::collections::hash_map::RandomState;
use std::hash::{BuildHasher, Hasher};
#[cfg(not(windows))]
use std::io;
use std::path::Path;
use std::sync::atomic::{AtomicU64, Ordering};
#[cfg(not(windows))]
use std::time::Duration;
use std::time::{SystemTime, UNIX_EPOCH};

use gpui_kit::{Hsla, Rgba};
use serde::{Deserialize, Serialize};

use crate::theme::{CoopThemeTokens, ThemeVariant};

#[derive(Debug, Clone, Copy, PartialEq)]
pub(super) struct AcrylicPalette {
    pub bg: Hsla,
    pub bar: Hsla,
    pub border: Hsla,
    pub divider: Hsla,
    pub hover: Hsla,
    pub selected: Hsla,
}

fn rgba_u8(r: u8, g: u8, b: u8, a: f32) -> Hsla {
    Rgba {
        r: (r as f32) / 255.0,
        g: (g as f32) / 255.0,
        b: (b as f32) / 255.0,
        a,
    }
    .into()
}

pub(super) fn acrylic_palette(tokens: &CoopThemeTokens) -> AcrylicPalette {
    match (tokens.variant, tokens.dark) {
        (ThemeVariant::Clay, true) => AcrylicPalette {
            bg: rgba_u8(34, 32, 30, 0.78),
            bar: rgba_u8(32, 31, 30, 0.60),
            border: rgba_u8(255, 255, 255, 0.11),
            divider: rgba_u8(255, 255, 255, 0.08),
            hover: rgba_u8(255, 255, 255, 0.08),
            selected: rgba_u8(219, 133, 102, 0.15),
        },
        (ThemeVariant::Clay, false) => AcrylicPalette {
            bg: rgba_u8(248, 246, 242, 0.82),
            bar: rgba_u8(245, 243, 240, 0.64),
            border: rgba_u8(26, 25, 23, 0.09),
            divider: rgba_u8(26, 25, 23, 0.07),
            hover: rgba_u8(26, 25, 23, 0.04),
            selected: rgba_u8(201, 100, 66, 0.10),
        },
        (ThemeVariant::Blue, true) => AcrylicPalette {
            bg: rgba_u8(32, 33, 36, 0.78),
            bar: rgba_u8(36, 36, 38, 0.60),
            border: rgba_u8(255, 255, 255, 0.11),
            divider: rgba_u8(255, 255, 255, 0.08),
            hover: rgba_u8(255, 255, 255, 0.08),
            selected: rgba_u8(96, 184, 240, 0.16),
        },
        (ThemeVariant::Blue, false) => AcrylicPalette {
            bg: rgba_u8(243, 243, 243, 0.82),
            bar: rgba_u8(243, 243, 243, 0.64),
            border: rgba_u8(0, 0, 0, 0.09),
            divider: rgba_u8(0, 0, 0, 0.07),
            hover: rgba_u8(0, 0, 0, 0.04),
            selected: rgba_u8(0, 103, 192, 0.10),
        },
    }
}

#[derive(Debug, PartialEq, Eq)]
pub(super) enum DraftSubmitError {
    Empty,
    Busy,
}

#[derive(Default)]
pub(super) struct TodoDraft {
    text: String,
    revision: u64,
}

impl TodoDraft {
    pub(super) fn text(&self) -> &str {
        &self.text
    }

    pub(super) fn edit(&mut self, value: String) {
        if self.text != value {
            self.text = value;
            self.revision = self.revision.wrapping_add(1);
        }
    }

    pub(super) fn begin_submit(
        &mut self,
        gate: &mut TodoActionGate,
    ) -> Result<(u64, String), DraftSubmitError> {
        let title = self.text.trim();
        if title.is_empty() {
            return Err(DraftSubmitError::Empty);
        }
        if !gate.try_begin_mutation() {
            return Err(DraftSubmitError::Busy);
        }
        // Keep the exact draft until the host confirms the add. Transport or
        // reply failures leave the text in place without implicitly resubmitting.
        Ok((self.revision, title.to_owned()))
    }

    pub(super) fn finish_submit(&mut self, revision: u64, reply: &[u8]) -> bool {
        let Ok(response) = serde_json::from_slice::<serde_json::Value>(reply) else {
            return false;
        };
        // The host sends ok and success. Legacy successful replies have ok
        // alone; an explicit false or malformed success must never clear text.
        if response.get("ok").and_then(|v| v.as_bool()) != Some(true)
            || response.get("success").is_some_and(|v| v.as_bool() != Some(true))
        {
            return false;
        }
        if self.revision == revision {
            self.edit(String::new());
        }
        true
    }
}

#[derive(Debug, PartialEq, Eq)]
pub(super) enum TodoDeleteClick {
    Arm,
    Submit,
    Ignore,
}

#[derive(Debug, Default)]
pub(super) struct TodoDeleteConfirmation {
    id: Option<String>,
    revision: u64,
}

impl TodoDeleteConfirmation {
    pub(super) fn armed_id(&self) -> Option<&str> {
        self.id.as_deref()
    }

    pub(super) fn revision(&self) -> u64 {
        self.revision
    }

    pub(super) fn cancel(&mut self) -> bool {
        self.revision = self.revision.wrapping_add(1);
        self.id.take().is_some()
    }

    pub(super) fn on_row_selected(&mut self, id: &str) -> bool {
        if self.armed_id().is_some_and(|armed| armed != id) {
            return self.cancel();
        }
        false
    }

    pub(super) fn on_list_changed(&mut self) -> bool {
        self.cancel()
    }

    pub(super) fn click(
        &mut self,
        id: &str,
        visible_confirm: bool,
        rendered_revision: u64,
        click_count: usize,
    ) -> TodoDeleteClick {
        // Confirm must be a separate click on the currently rendered prompt.
        // Replays from virtualization, a previous list or a double-click
        // must never be interpreted as permission to delete.
        if click_count != 1 || rendered_revision != self.revision {
            return TodoDeleteClick::Ignore;
        }
        if visible_confirm {
            if self.armed_id() != Some(id) {
                return TodoDeleteClick::Ignore;
            }
            self.cancel();
            return TodoDeleteClick::Submit;
        }
        if self.armed_id() == Some(id) {
            return TodoDeleteClick::Ignore;
        }
        self.id = Some(id.to_owned());
        self.revision = self.revision.wrapping_add(1);
        TodoDeleteClick::Arm
    }
}

#[derive(Debug, Clone, Copy)]
pub(super) enum TodoRpcScope {
    Unscoped,
    List(u64),
}

impl TodoRpcScope {
    pub(super) fn current_result<T, E>(
        self,
        current_generation: u64,
        result: Result<T, E>,
    ) -> Option<Result<T, E>> {
        // Neither a result nor a failure from an obsolete list request
        // may replace the current list or its status.
        if matches!(self, Self::List(gen) if gen != current_generation) {
            return None;
        }
        Some(result)
    }
}

#[derive(Debug, Default)]
pub(super) struct TodoActionGate {
    in_flight_rpcs: usize,
    mutation_in_flight: bool,
    refresh_in_flight: bool,
    refresh_queued: bool,
}

impl TodoActionGate {
    pub(super) fn is_loading(&self) -> bool {
        self.in_flight_rpcs > 0
    }

    pub(super) fn begin_rpc(&mut self) {
        self.in_flight_rpcs = self.in_flight_rpcs.saturating_add(1);
    }

    pub(super) fn end_rpc(&mut self) {
        self.in_flight_rpcs = self.in_flight_rpcs.saturating_sub(1);
    }

    pub(super) fn try_begin_mutation(&mut self) -> bool {
        if self.mutation_in_flight {
            return false;
        }
        self.mutation_in_flight = true;
        true
    }

    pub(super) fn end_mutation(&mut self) {
        self.mutation_in_flight = false;
    }

    pub(super) fn try_begin_refresh(&mut self) -> bool {
        if self.refresh_in_flight {
            self.refresh_queued = true;
            return false;
        }
        self.refresh_in_flight = true;
        self.refresh_queued = false;
        true
    }

    pub(super) fn end_refresh(&mut self) -> bool {
        self.refresh_in_flight = false;
        if self.refresh_queued {
            self.refresh_queued = false;
            true
        } else {
            false
        }
    }
}

pub const TODO_TOOL_ID: u16 = 28;
pub const TODO_REPLY_PIPE_PREFIX: &str = r"\\.\pipe\CoopTools.Todo.Reply.";
pub const MAX_TODO_REPLY_BYTES: usize = 1_048_576;

static TODO_REQ_SEQ: AtomicU64 = AtomicU64::new(1);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TodoSmartView {
    MyDay,
    Important,
    Planned,
    Tasks,
    All,
    Completed,
}

impl TodoSmartView {
    pub const ALL: [Self; 6] = [
        Self::MyDay,
        Self::Important,
        Self::Planned,
        Self::Tasks,
        Self::All,
        Self::Completed,
    ];

    pub fn api_name(self) -> &'static str {
        match self {
            Self::MyDay => "my_day",
            Self::Important => "important",
            Self::Planned => "planned",
            Self::Tasks => "tasks",
            Self::All => "all",
            Self::Completed => "completed",
        }
    }

    pub fn label(self, zh: bool) -> &'static str {
        match (self, zh) {
            (Self::MyDay, true) => "我的一天",
            (Self::MyDay, false) => "My Day",
            (Self::Important, true) => "重要",
            (Self::Important, false) => "Important",
            (Self::Planned, true) => "已计划",
            (Self::Planned, false) => "Planned",
            (Self::Tasks, true) => "任务箱",
            (Self::Tasks, false) => "Tasks",
            (Self::All, true) => "全部任务",
            (Self::All, false) => "All",
            (Self::Completed, true) => "已完成",
            (Self::Completed, false) => "Completed",
        }
    }

    pub fn icon(self) -> &'static str {
        match self {
            Self::MyDay => "sun",
            Self::Important => "tool-clean-paste",
            Self::Planned => "tool-table-extract",
            Self::Tasks => "square-check",
            Self::All => "layers",
            Self::Completed => "check",
        }
    }
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct TodoStepItem {
    #[serde(default)]
    pub id: String,
    #[serde(default)]
    pub title: String,
    #[serde(default)]
    pub completed: bool,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct TodoTaskItem {
    #[serde(default)]
    pub id: String,
    #[serde(default)]
    pub list_id: String,
    #[serde(default)]
    pub title: String,
    #[serde(default)]
    pub note: String,
    #[serde(default)]
    pub completed: bool,
    #[serde(default)]
    pub important: bool,
    #[serde(default)]
    pub in_my_day: bool,
    #[serde(default)]
    pub due_date: String,
    #[serde(default)]
    pub recurrence: String,
    #[serde(default)]
    pub steps: Vec<TodoStepItem>,
    #[serde(default)]
    pub tags: Vec<String>,
    #[serde(default)]
    pub created_at: i64,
    #[serde(default)]
    pub updated_at: i64,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct TodoListResponse {
    #[serde(default)]
    pub ok: bool,
    #[serde(default)]
    pub view: String,
    #[serde(default)]
    pub total: usize,
    #[serde(default)]
    pub truncated: bool,
    #[serde(default)]
    pub tasks: Vec<TodoTaskItem>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct TodoSmartCounts {
    #[serde(default)]
    pub my_day: usize,
    #[serde(default)]
    pub important: usize,
    #[serde(default)]
    pub planned: usize,
    #[serde(default)]
    pub assigned: usize,
    #[serde(default)]
    pub all_active: usize,
    #[serde(default)]
    pub tasks_inbox: usize,
    #[serde(default)]
    pub completed: usize,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct TodoStatsResponse {
    #[serde(default)]
    pub ok: bool,
    #[serde(default)]
    pub portable: bool,
    #[serde(default)]
    pub smart_counts: TodoSmartCounts,
    #[serde(default)]
    pub tasks_total: usize,
    #[serde(default)]
    pub tasks_open: usize,
    #[serde(default)]
    pub tasks_completed: usize,
    #[serde(default)]
    pub steps_total: usize,
    #[serde(default)]
    pub steps_done: usize,
}

impl TodoStatsResponse {
    pub fn count_for(&self, view: TodoSmartView) -> usize {
        match view {
            TodoSmartView::MyDay => self.smart_counts.my_day,
            TodoSmartView::Important => self.smart_counts.important,
            TodoSmartView::Planned => self.smart_counts.planned,
            TodoSmartView::Tasks => self.smart_counts.tasks_inbox,
            TodoSmartView::All => self.smart_counts.all_active,
            TodoSmartView::Completed => self.smart_counts.completed,
        }
    }
}

/// Generate a fresh 1..48 ASCII alphanumeric reply pipe ID per contracts/todo.md.
pub fn next_reply_id() -> String {
    let seq = TODO_REQ_SEQ.fetch_add(1, Ordering::Relaxed);
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos() as u64)
        .unwrap_or(seq);
    let mut h = RandomState::new().build_hasher();
    h.write_u64(seq);
    h.write_u64(nanos);
    h.write_u32(std::process::id());
    format!("td{:x}{:08x}", seq, h.finish() as u32)
}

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

pub fn build_stats_payload(reply: &str, data_dir: &Path) -> String {
    serde_json::json!({
        "op": "stats",
        "reply": reply,
        "data_dir": data_dir.to_string_lossy(),
    })
    .to_string()
}

pub fn build_list_payload(
    view: TodoSmartView,
    status: &str,
    query: &str,
    limit: u32,
    reply: &str,
    data_dir: &Path,
) -> String {
    let mut obj = serde_json::json!({
        "op": "todo_list",
        "view": view.api_name(),
        "status": status,
        "limit": limit.clamp(1, 500),
        "reply": reply,
        "data_dir": data_dir.to_string_lossy(),
    });
    if !query.trim().is_empty() {
        obj["query"] = serde_json::Value::String(query.trim().to_string());
    }
    obj.to_string()
}

pub fn build_add_payload(
    title: &str,
    note: &str,
    due: Option<&str>,
    important: bool,
    my_day: bool,
    reply: &str,
    data_dir: &Path,
) -> String {
    let mut obj = serde_json::json!({
        "op": "todo_add",
        "title": title.trim(),
        "important": important,
        "my_day": my_day,
        "reply": reply,
        "data_dir": data_dir.to_string_lossy(),
    });
    if !note.trim().is_empty() {
        obj["note"] = serde_json::Value::String(note.trim().to_string());
    }
    if let Some(d) = due.filter(|s| !s.trim().is_empty()) {
        obj["due"] = serde_json::Value::String(d.trim().to_string());
    }
    obj.to_string()
}

pub fn build_task_op_payload(op: &str, id: &str, reply: &str, data_dir: &Path) -> String {
    serde_json::json!({
        "op": op,
        "id": id,
        "reply": reply,
        "data_dir": data_dir.to_string_lossy(),
    })
    .to_string()
}

pub fn build_pack_inspect_payload(file: &str, passphrase: &str, reply: &str, data_dir: &Path) -> String {
    serde_json::json!({
        "op": "pack_inspect",
        "file": file.trim(),
        "passphrase": passphrase,
        "reply": reply,
        "data_dir": data_dir.to_string_lossy(),
    })
    .to_string()
}

pub fn build_pack_sync_status_payload(folder: &str, reply: &str, data_dir: &Path) -> String {
    serde_json::json!({
        "op": "pack_sync_status",
        "folder": folder.trim(),
        "reply": reply,
        "data_dir": data_dir.to_string_lossy(),
    })
    .to_string()
}

#[cfg(windows)]
mod win_reply_pipe {
    use std::ffi::c_void;
    use std::io;
    use std::ptr::null_mut;
    use std::time::{Duration, Instant};

    use super::{MAX_TODO_REPLY_BYTES, TODO_REPLY_PIPE_PREFIX};

    type Handle = *mut c_void;
    const INVALID_HANDLE: Handle = (-1isize) as Handle;
    const PIPE_ACCESS_DUPLEX: u32 = 0x0000_0003;
    const FILE_FLAG_FIRST_PIPE_INSTANCE: u32 = 0x0008_0000;
    const FILE_FLAG_OVERLAPPED: u32 = 0x4000_0000;
    const PIPE_TYPE_BYTE: u32 = 0x0000_0000;
    const PIPE_READMODE_BYTE: u32 = 0x0000_0000;
    const PIPE_WAIT: u32 = 0x0000_0000;
    const PIPE_REJECT_REMOTE_CLIENTS: u32 = 0x0000_0008;
    const TOKEN_QUERY: u32 = 0x0008;
    const TOKEN_USER_CLASS: u32 = 1;
    const ACL_REVISION: u32 = 2;
    const FILE_ALL_ACCESS: u32 = 0x001F_01FF;
    const SECURITY_DESCRIPTOR_REVISION: u32 = 1;
    const SE_DACL_PROTECTED: u16 = 0x1000;
    const ERROR_IO_PENDING: i32 = 997;
    const ERROR_PIPE_CONNECTED: i32 = 535;
    const ERROR_NO_DATA: i32 = 232;

    #[repr(C)]
    #[derive(Default)]
    struct Overlapped {
        internal: usize,
        high: usize,
        offset: [u32; 2],
        event: Handle,
    }

    #[repr(C)]
    struct SecurityAttributes {
        length: u32,
        sd: *mut c_void,
        inherit: i32,
    }

    #[repr(C)]
    struct SidAndAttributes {
        sid: *mut c_void,
        attributes: u32,
    }

    #[link(name = "kernel32")]
    extern "system" {
        fn GetCurrentProcess() -> Handle;
        fn CloseHandle(h: Handle) -> i32;
        fn CreateEventW(sa: *mut c_void, manual: i32, initial: i32, name: *const u16) -> Handle;
        fn CreateNamedPipeW(
            name: *const u16,
            open_mode: u32,
            pipe_mode: u32,
            max_instances: u32,
            out_buf: u32,
            in_buf: u32,
            default_timeout: u32,
            sa: *const SecurityAttributes,
        ) -> Handle;
        fn ConnectNamedPipe(pipe: Handle, ov: *mut Overlapped) -> i32;
        fn DisconnectNamedPipe(pipe: Handle) -> i32;
        fn GetNamedPipeClientProcessId(pipe: Handle, pid: *mut u32) -> i32;
        fn ReadFile(pipe: Handle, buf: *mut u8, len: u32, read: *mut u32, ov: *mut Overlapped) -> i32;
        fn GetOverlappedResultEx(pipe: Handle, ov: *mut Overlapped, count: *mut u32, ms: u32, alert: i32) -> i32;
        fn CancelIoEx(pipe: Handle, ov: *mut Overlapped) -> i32;
    }

    #[link(name = "advapi32")]
    extern "system" {
        fn OpenProcessToken(proc_h: Handle, access: u32, token: *mut Handle) -> i32;
        fn GetTokenInformation(token: Handle, class: u32, buf: *mut u8, len: u32, ret: *mut u32) -> i32;
        fn InitializeAcl(acl: *mut u8, len: u32, rev: u32) -> i32;
        fn AddAccessAllowedAce(acl: *mut u8, rev: u32, mask: u32, sid: *mut c_void) -> i32;
        fn InitializeSecurityDescriptor(sd: *mut u8, rev: u32) -> i32;
        fn SetSecurityDescriptorDacl(sd: *mut u8, present: i32, dacl: *mut u8, defaulted: i32) -> i32;
        fn SetSecurityDescriptorControl(sd: *mut u8, mask: u16, bits: u16) -> i32;
    }

    pub struct TodoReplyServer {
        handle: Handle,
    }

    unsafe impl Send for TodoReplyServer {}

    impl Drop for TodoReplyServer {
        fn drop(&mut self) {
            if !self.handle.is_null() && self.handle != INVALID_HANDLE {
                unsafe {
                    let _ = DisconnectNamedPipe(self.handle);
                    let _ = CloseHandle(self.handle);
                }
                self.handle = INVALID_HANDLE;
            }
        }
    }

    impl TodoReplyServer {
        pub fn create(reply_id: &str) -> io::Result<Self> {
            if reply_id.is_empty()
                || reply_id.len() > 48
                || !reply_id.bytes().all(|b| b.is_ascii_alphanumeric())
            {
                return Err(io::Error::new(io::ErrorKind::InvalidInput, "invalid todo reply id"));
            }
            let mut token: Handle = null_mut();
            if unsafe { OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut token) } == 0 {
                return Err(io::Error::last_os_error());
            }
            let mut needed = 0u32;
            unsafe { GetTokenInformation(token, TOKEN_USER_CLASS, null_mut(), 0, &mut needed) };
            let mut token_buf = vec![0u8; needed.max(64) as usize];
            let ok_tok = unsafe {
                GetTokenInformation(token, TOKEN_USER_CLASS, token_buf.as_mut_ptr(), needed, &mut needed)
            };
            unsafe { CloseHandle(token) };
            if ok_tok == 0 {
                return Err(io::Error::last_os_error());
            }
            let sid = unsafe { (*(token_buf.as_ptr() as *const SidAndAttributes)).sid };
            let mut acl = [0u64; 32]; // 256 bytes, 8-byte aligned
            let mut sd = [0u64; 16]; // 128 bytes, 8-byte aligned
            let acl_ptr = acl.as_mut_ptr() as *mut u8;
            let sd_ptr = sd.as_mut_ptr() as *mut u8;
            let sd_ok = unsafe {
                InitializeAcl(acl_ptr, 256, ACL_REVISION) != 0
                    && AddAccessAllowedAce(acl_ptr, ACL_REVISION, FILE_ALL_ACCESS, sid) != 0
                    && InitializeSecurityDescriptor(sd_ptr, SECURITY_DESCRIPTOR_REVISION) != 0
                    && SetSecurityDescriptorDacl(sd_ptr, 1, acl_ptr, 0) != 0
                    && SetSecurityDescriptorControl(sd_ptr, SE_DACL_PROTECTED, SE_DACL_PROTECTED) != 0
            };
            if !sd_ok {
                return Err(io::Error::last_os_error());
            }
            let sa = SecurityAttributes {
                length: std::mem::size_of::<SecurityAttributes>() as u32,
                sd: sd_ptr as *mut c_void,
                inherit: 0,
            };
            let full = format!("{TODO_REPLY_PIPE_PREFIX}{reply_id}");
            let wide: Vec<u16> = full.encode_utf16().chain([0]).collect();
            let h = unsafe {
                CreateNamedPipeW(
                    wide.as_ptr(),
                    PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                    1,
                    65536,
                    65536,
                    0,
                    &sa,
                )
            };
            if h.is_null() || h == INVALID_HANDLE {
                return Err(io::Error::last_os_error());
            }
            Ok(Self { handle: h })
        }

        fn read_exact_timed(&self, buf: &mut [u8], deadline: Instant, ev: Handle) -> io::Result<()> {
            let mut offset = 0usize;
            while offset < buf.len() {
                let rem = deadline.saturating_duration_since(Instant::now()).as_millis() as u32;
                if rem == 0 {
                    return Err(io::ErrorKind::TimedOut.into());
                }
                let mut ov = Overlapped {
                    event: ev,
                    ..Default::default()
                };
                let mut count = 0u32;
                let slice = &mut buf[offset..];
                let ok = unsafe {
                    ReadFile(
                        self.handle,
                        slice.as_mut_ptr(),
                        slice.len() as u32,
                        &mut count,
                        &mut ov,
                    )
                };
                if ok == 0 {
                    let err = io::Error::last_os_error();
                    if err.raw_os_error() != Some(ERROR_IO_PENDING) {
                        return Err(err);
                    }
                    let got = unsafe { GetOverlappedResultEx(self.handle, &mut ov, &mut count, rem, 0) };
                    if got == 0 {
                        let e = io::Error::last_os_error();
                        unsafe {
                            CancelIoEx(self.handle, &mut ov);
                            GetOverlappedResultEx(self.handle, &mut ov, &mut count, u32::MAX, 0);
                        }
                        return Err(e);
                    }
                }
                if count == 0 {
                    return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "todo reply pipe EOF"));
                }
                offset += count as usize;
            }
            Ok(())
        }

        pub fn wait_and_read(self, expected_pid: Option<u32>, timeout: Duration) -> io::Result<Vec<u8>> {
            let deadline = Instant::now() + timeout;
            let ev = unsafe { CreateEventW(null_mut(), 1, 0, null_mut()) };
            if ev.is_null() {
                return Err(io::Error::last_os_error());
            }
            struct EventGuard(Handle);
            impl Drop for EventGuard {
                fn drop(&mut self) {
                    unsafe { CloseHandle(self.0) };
                }
            }
            let _guard = EventGuard(ev);

            let mut ov = Overlapped {
                event: ev,
                ..Default::default()
            };
            let connected = unsafe { ConnectNamedPipe(self.handle, &mut ov) };
            if connected == 0 {
                let err = io::Error::last_os_error();
                let code = err.raw_os_error();
                // On this single-use pipe the host may have written and closed before
                // ConnectNamedPipe. ERROR_NO_DATA still allows PID checks and buffered reads.
                if code != Some(ERROR_PIPE_CONNECTED) && code != Some(ERROR_NO_DATA) {
                    if code != Some(ERROR_IO_PENDING) {
                        return Err(err);
                    }
                    let rem = deadline.saturating_duration_since(Instant::now()).as_millis() as u32;
                    let mut ignored = 0u32;
                    if unsafe { GetOverlappedResultEx(self.handle, &mut ov, &mut ignored, rem, 0) } == 0 {
                        let e = io::Error::last_os_error();
                        unsafe {
                            CancelIoEx(self.handle, &mut ov);
                            GetOverlappedResultEx(self.handle, &mut ov, &mut ignored, u32::MAX, 0);
                        }
                        return Err(e);
                    }
                }
            }

            if let Some(expected) = expected_pid {
                let mut client_pid = 0u32;
                if unsafe { GetNamedPipeClientProcessId(self.handle, &mut client_pid) } == 0 {
                    return Err(io::Error::last_os_error());
                }
                if client_pid != expected {
                    return Err(io::Error::new(
                        io::ErrorKind::PermissionDenied,
                        "todo reply client PID mismatch",
                    ));
                }
            }

            let mut len_buf = [0u8; 4];
            self.read_exact_timed(&mut len_buf, deadline, ev)?;
            let len = u32::from_le_bytes(len_buf) as usize;
            if len == 0 || len > MAX_TODO_REPLY_BYTES {
                return Err(io::Error::new(io::ErrorKind::InvalidData, "todo reply length invalid"));
            }
            let mut body = vec![0u8; len];
            self.read_exact_timed(&mut body, deadline, ev)?;
            if body.contains(&0) {
                return Err(io::Error::new(io::ErrorKind::InvalidData, "todo reply contains NUL"));
            }
            Ok(body)
        }
    }
}

pub(super) fn apply_acrylic_backdrop(title: &str, dark: bool) -> bool {
    crate::win32_host::apply_acrylic_to_own_window(title, dark)
}

/// Compute centered top-left origin inside a monitor work area `[left, top, right, bottom]`.
pub fn compute_centered_origin(work: [i32; 4], win_w: i32, win_h: i32) -> (i32, i32) {
    let [left, top, right, bottom] = work;
    let avail_w = (right - left).max(0);
    let avail_h = (bottom - top).max(0);
    let x = left + ((avail_w - win_w) / 2).max(0);
    let y = top + ((avail_h - win_h) / 2).max(0);
    (x, y)
}

pub(super) fn set_window_title(
    window_id: gpui_kit::WindowId,
    old_title: &str,
    new_title: &str,
    cx: &gpui_kit::App,
) -> bool {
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
        let Some(hwnd) = crate::standby::hwnd_of(window_id, cx)
            .or_else(|| crate::win32_host::own_window(old_title))
        else {
            return false;
        };
        let wide: Vec<u16> = new_title.encode_utf16().chain([0]).collect();
        unsafe { SetWindowTextW(hwnd, wide.as_ptr()) != 0 }
    }
    #[cfg(not(windows))]
    {
        let _ = (window_id, old_title, new_title, cx);
        false
    }
}

pub(super) fn center_window_on_cursor_monitor(
    window_id: gpui_kit::WindowId,
    title: &str,
    cx: &gpui_kit::App,
) -> bool {
    #[cfg(windows)]
    {
        use std::ffi::c_void;
        use windows::Win32::Foundation::{POINT, RECT};
        use windows::Win32::UI::WindowsAndMessaging::{
            GetWindowRect, SetWindowPos, SWP_NOACTIVATE, SWP_NOSIZE, SWP_NOZORDER,
        };
        #[repr(C)]
        struct MonitorInfo {
            cb_size: u32,
            rc_monitor: RECT,
            rc_work: RECT,
            dw_flags: u32,
        }
        const MONITOR_DEFAULTTONEAREST: u32 = 2;
        #[link(name = "user32")]
        extern "system" {
            fn GetCursorPos(pt: *mut POINT) -> i32;
            fn MonitorFromPoint(pt: POINT, flags: u32) -> *mut c_void;
            fn GetMonitorInfoW(monitor: *mut c_void, info: *mut MonitorInfo) -> i32;
        }
        let Some(hwnd) = crate::standby::hwnd_of(window_id, cx)
            .or_else(|| crate::win32_host::own_window(title))
        else {
            return false;
        };
        unsafe {
            let mut pt = POINT::default();
            if GetCursorPos(&mut pt) == 0 {
                return false;
            }
            let mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
            if mon.is_null() {
                return false;
            }
            let mut info = MonitorInfo {
                cb_size: std::mem::size_of::<MonitorInfo>() as u32,
                rc_monitor: RECT::default(),
                rc_work: RECT::default(),
                dw_flags: 0,
            };
            if GetMonitorInfoW(mon, &mut info) == 0 {
                return false;
            }
            let mut rect = RECT::default();
            if GetWindowRect(hwnd, &mut rect).is_err() {
                return false;
            }
            let win_w = (rect.right - rect.left).max(1);
            let win_h = (rect.bottom - rect.top).max(1);
            let work = [
                info.rc_work.left,
                info.rc_work.top,
                info.rc_work.right,
                info.rc_work.bottom,
            ];
            let (x, y) = compute_centered_origin(work, win_w, win_h);
            SetWindowPos(hwnd, None, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE).is_ok()
        }
    }
    #[cfg(not(windows))]
    {
        let _ = (window_id, title, cx);
        false
    }
}

pub(super) fn is_main_visible() -> bool {
    #[cfg(windows)]
    {
        use windows::Win32::UI::WindowsAndMessaging::IsWindowVisible;
        crate::win32_host::own_window(crate::win32_host::MAIN_WINDOW_TITLE)
            .is_some_and(|hwnd| unsafe { IsWindowVisible(hwnd).as_bool() })
    }
    #[cfg(not(windows))]
    {
        true
    }
}

#[cfg(windows)]
pub use win_reply_pipe::TodoReplyServer;

#[cfg(not(windows))]
pub struct TodoReplyServer;

#[cfg(not(windows))]
impl TodoReplyServer {
    pub fn create(_reply_id: &str) -> io::Result<Self> {
        Err(io::Error::new(io::ErrorKind::Unsupported, "Windows only"))
    }
    pub fn wait_and_read(self, _expected_pid: Option<u32>, _timeout: Duration) -> io::Result<Vec<u8>> {
        Err(io::Error::new(io::ErrorKind::Unsupported, "Windows only"))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    #[test]
    fn todo_list_generation_ignores_stale_errors_after_newer_results() {
        let old = TodoRpcScope::List(7);
        for error in ["pipe timeout", "host refused", "transport offline"] {
            assert_eq!(
                old.current_result(8, Err::<(), _>(error)),
                None,
                "a previous list request must not replace current status: {error}"
            );
        }
    }

    #[test]
    fn todo_list_generation_preserves_current_and_unscoped_results() {
        let latest = TodoRpcScope::List(8);
        assert_eq!(latest.current_result(8, Ok::<_, &str>("tasks")), Some(Ok("tasks")));
        assert_eq!(latest.current_result(8, Err::<(), _>("timeout")), Some(Err("timeout")));
        assert_eq!(TodoRpcScope::List(7).current_result(8, Ok::<_, &str>("stale tasks")), None);
        // Mutation and stats replies are independent of list generations.
        assert_eq!(TodoRpcScope::Unscoped.current_result(8, Ok::<_, &str>("added")), Some(Ok("added")));
        assert_eq!(TodoRpcScope::Unscoped.current_result(8, Err::<(), _>("add failed")), Some(Err("add failed")));
    }

    fn delete_click(state: &mut TodoDeleteConfirmation, id: &str, count: usize) -> TodoDeleteClick {
        let confirming = state.armed_id() == Some(id);
        let revision = state.revision();
        state.click(id, confirming, revision, count)
    }

    #[test]
    fn todo_delete_confirmation_switching_rows_requires_fresh_intent() {
        let mut state = TodoDeleteConfirmation::default();
        assert_eq!(delete_click(&mut state, "A", 1), TodoDeleteClick::Arm);
        assert!(!state.on_row_selected("A"), "the armed row can stay selected");
        assert!(state.on_row_selected("B"), "selecting B must disarm A");
        state.on_row_selected("A");
        assert_eq!(delete_click(&mut state, "A", 1), TodoDeleteClick::Arm);
    }

    #[test]
    fn todo_delete_confirmation_search_filter_and_replaced_list_cancel_old_intent() {
        let mut state = TodoDeleteConfirmation::default();
        assert_eq!(delete_click(&mut state, "A", 1), TodoDeleteClick::Arm);
        let before = state.revision();
        // A query/filter request and its accepted response are separate list changes.
        assert!(state.on_list_changed(), "request must invalidate old confirmation");
        state.on_list_changed();
        state.on_list_changed();
        assert_eq!(state.armed_id(), None);
        assert_eq!(state.click("A", true, before, 1), TodoDeleteClick::Ignore);
        assert_eq!(delete_click(&mut state, "A", 1), TodoDeleteClick::Arm);
        assert!(state.on_list_changed(), "a fresh snapshot must also invalidate confirmation");
    }

    #[test]
    fn todo_delete_confirmation_ignores_second_click_of_a_double_click() {
        let mut state = TodoDeleteConfirmation::default();
        assert_eq!(delete_click(&mut state, "A", 1), TodoDeleteClick::Arm);
        assert_eq!(delete_click(&mut state, "A", 2), TodoDeleteClick::Ignore);
        assert_eq!(state.armed_id(), Some("A"));
        assert_eq!(delete_click(&mut state, "A", 1), TodoDeleteClick::Submit);
    }

    #[test]
    fn todo_delete_confirmation_requires_rendered_confirm_and_consumes_once() {
        let mut state = TodoDeleteConfirmation::default();
        let delete_revision = state.revision();
        assert_eq!(state.click("A", false, delete_revision, 1), TodoDeleteClick::Arm);
        assert_eq!(state.click("A", false, delete_revision, 1), TodoDeleteClick::Ignore);
        let confirm_revision = state.revision();
        assert_eq!(state.click("A", true, confirm_revision, 1), TodoDeleteClick::Submit);
        // A replay of the same rendered callback cannot submit again or re-arm.
        assert_eq!(state.click("A", true, confirm_revision, 1), TodoDeleteClick::Ignore);
        assert_eq!(state.armed_id(), None);
    }

    #[test]
    fn todo_draft_preserves_exact_input_across_failed_add_and_retry() {
        let mut draft = TodoDraft::default();
        let mut gate = TodoActionGate::default();
        let raw = "  buy coffee  ";
        draft.edit(raw.to_owned());
        let (revision, title) = draft.begin_submit(&mut gate).unwrap();
        assert_eq!(title, "buy coffee");
        // A connection or ACK failure never calls the successful-reply callback.
        assert_eq!(draft.text(), raw);
        assert_eq!(draft.begin_submit(&mut gate), Err(DraftSubmitError::Busy));
        gate.end_mutation();
        let (retry, title) = draft.begin_submit(&mut gate).unwrap();
        assert_eq!(revision, retry);
        assert_eq!(title, "buy coffee");
        for reply in [
            b"not JSON".as_slice(),
            br#"{"ok":false}"#,
            br#"{"ok":true,"success":false}"#,
            br#"{"ok":true,"success":null}"#,
            br#"{"ok":"true"}"#,
            br#"{"success":true}"#,
        ] {
            assert!(!draft.finish_submit(retry, reply));
            assert_eq!(draft.text(), raw);
        }
        assert!(draft.finish_submit(retry, br#"{"ok":true,"success":true}"#));
        assert!(draft.text().is_empty());
    }

    #[test]
    fn todo_draft_confirmed_add_never_clears_newer_edits_even_with_identical_text() {
        let mut draft = TodoDraft::default();
        let mut gate = TodoActionGate::default();
        draft.edit("task".into());
        let (original, _) = draft.begin_submit(&mut gate).unwrap();
        draft.edit("new draft".into());
        draft.edit("task".into());
        assert!(draft.finish_submit(original, br#"{"ok":true}"#));
        assert_eq!(draft.text(), "task");
        gate.end_mutation();
        let (next, _) = draft.begin_submit(&mut gate).unwrap();
        assert_ne!(next, original);
        assert!(draft.finish_submit(next, br#"{"ok":true}"#));
        assert!(draft.text().is_empty());
    }

    #[test]
    fn reply_id_is_valid_alphanumeric() {
        let id = next_reply_id();
        assert!(!id.is_empty() && id.len() <= 48);
        assert!(id.bytes().all(|b| b.is_ascii_alphanumeric()));
    }

    #[cfg(windows)]
    fn closed_reply(len: u32, body: &[u8]) -> TodoReplyServer {
        use std::io::Write;

        let id = next_reply_id();
        let server = TodoReplyServer::create(&id).unwrap();
        let mut client = std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(format!("{TODO_REPLY_PIPE_PREFIX}{id}"))
            .unwrap();
        client.write_all(&len.to_le_bytes()).unwrap();
        client.write_all(body).unwrap();
        drop(client); // Force the host to close before the listener starts.
        server
    }

    #[cfg(windows)]
    #[test]
    fn todo_closed_reply_preserves_complete_frame() {
        let body = br#"{"ok":true}"#;
        let raw = closed_reply(body.len() as u32, body)
            .wait_and_read(Some(std::process::id()), Duration::from_secs(3))
            .unwrap();
        assert_eq!(raw, body);
    }

    #[cfg(windows)]
    #[test]
    fn todo_closed_reply_checks_pid_and_rejects_truncation() {
        let pid = std::process::id();
        let timeout = Duration::from_secs(3);
        let err = closed_reply(2, b"{}")
            .wait_and_read(Some(pid.wrapping_add(1)), timeout)
            .unwrap_err();
        assert_eq!(err.kind(), std::io::ErrorKind::PermissionDenied);
        let err = closed_reply(3, b"{}")
            .wait_and_read(Some(pid), timeout)
            .unwrap_err();
        assert!(matches!(
            err.kind(),
            std::io::ErrorKind::BrokenPipe | std::io::ErrorKind::UnexpectedEof
        ));
    }

    #[test]
    fn todo_reply_pipe_roundtrip_self_process() {
        let id = next_reply_id();
        let server = TodoReplyServer::create(&id).expect("create SID reply pipe");
        let pipe_path = format!("{TODO_REPLY_PIPE_PREFIX}{id}");
        let writer = std::thread::spawn(move || {
            use std::io::Write;
            let mut client = std::fs::OpenOptions::new()
                .read(true)
                .write(true)
                .open(&pipe_path)
                .expect("open reply pipe");
            let payload = br#"{"ok":true,"smart_counts":{"my_day":2,"important":1,"planned":0,"assigned":0,"all_active":3,"tasks_inbox":3,"completed":1},"tasks_total":4,"tasks_open":3,"tasks_completed":1}"#;
            client.write_all(&(payload.len() as u32).to_le_bytes()).unwrap();
            client.write_all(payload).unwrap();
        });
        let raw = server
            .wait_and_read(Some(std::process::id()), Duration::from_secs(3))
            .expect("read reply frame");
        writer.join().unwrap();
        let stats: TodoStatsResponse = serde_json::from_slice(&raw).unwrap();
        assert!(stats.ok);
        assert_eq!(stats.count_for(TodoSmartView::MyDay), 2);
        assert_eq!(stats.tasks_open, 3);
    }

    #[test]
    fn todo_view_guards_reentrancy_blur_standby_and_dual_theme() {
        let src = include_str!("todo.rs");
        assert!(
            src.contains("views::activate::<TodoWindowView>"),
            "open_todo must reuse via views::activate for warm standby reveal"
        );
        assert!(
            src.contains("views::prepare_window(") && src.contains("views::install_close_handler("),
            "open_todo must wire standby prepare_window and install_close_handler"
        );
        assert!(
            src.contains("views::dismiss("),
            "todo Esc/Close must call views::dismiss instead of raw remove_window"
        );
        assert!(
            src.contains("observe_window_activation"),
            "TodoWindowView must clear transient confirm_delete_id on window blur"
        );
        assert!(
            src.contains("TodoActionGate"),
            "TodoWindowView must guard mutations and refresh against 20x click reentrancy"
        );
        assert!(
            src.contains("acrylic_palette(tokens)") || src.contains("acrylic_palette(&tokens)"),
            "Todo acrylic_palette must depend on full CoopThemeTokens (Clay vs Blue), not dark bool alone"
        );
        let apply_block = src
            .split("fn apply_context(")
            .nth(1)
            .and_then(|s| s.split("impl Focusable").next())
            .unwrap_or("");
        assert!(
            apply_block.contains("prewarming"),
            "TodoWindowView::apply_context must skip IPC refresh when prewarming"
        );
    }

    #[test]
    fn todo_gate_absorbs_20_rapid_clicks_and_dual_theme_acrylic_differs() {
        use crate::theme::{ColorSchemeMode, CoopThemeTokens, ThemeVariant};

        let mut gate = TodoActionGate::default();
        // 20 rapid mutation clicks -> only 1 executes until released.
        assert_eq!((0..20).filter(|_| gate.try_begin_mutation()).count(), 1);
        gate.end_mutation();
        assert!(gate.try_begin_mutation());
        gate.end_mutation();

        // 20 rapid refresh clicks -> 1 immediate + 1 coalesced trailing replay.
        assert_eq!((0..20).filter(|_| gate.try_begin_refresh()).count(), 1);
        assert!(gate.end_refresh());
        assert!(gate.try_begin_refresh());
        assert!(!gate.end_refresh());

        // Refcounted loading prevents fetch_stats from clearing loading while fetch_tasks is active.
        gate.begin_rpc();
        gate.begin_rpc();
        assert!(gate.is_loading());
        gate.end_rpc();
        assert!(gate.is_loading());
        gate.end_rpc();
        assert!(!gate.is_loading());

        // Clay vs Blue acrylic palettes must differ in both Light and Dark modes.
        let clay_l = acrylic_palette(&CoopThemeTokens::resolve(ThemeVariant::Clay, ColorSchemeMode::Light, false));
        let blue_l = acrylic_palette(&CoopThemeTokens::resolve(ThemeVariant::Blue, ColorSchemeMode::Light, false));
        let clay_d = acrylic_palette(&CoopThemeTokens::resolve(ThemeVariant::Clay, ColorSchemeMode::Dark, false));
        let blue_d = acrylic_palette(&CoopThemeTokens::resolve(ThemeVariant::Blue, ColorSchemeMode::Dark, false));
        assert_ne!(clay_l, blue_l);
        assert_ne!(clay_d, blue_d);
        assert_ne!(clay_l, clay_d);
    }

    #[test]
    fn compute_centered_origin_handles_primary_secondary_and_oversized() {
        assert_eq!(compute_centered_origin([0, 0, 1920, 1040], 880, 620), (520, 210));
        assert_eq!(compute_centered_origin([-1920, 0, 0, 1040], 880, 620), (-1400, 210));
        assert_eq!(compute_centered_origin([100, 50, 700, 500], 880, 620), (100, 50));
    }
}
