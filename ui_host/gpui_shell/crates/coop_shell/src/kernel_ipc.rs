// Purpose: GPUI local named-pipe IPC client for CoopTools.Kernel.v1 protocol.
// Entry: KernelIpcClient, KernelCommand, KernelStatus, KernelIpcOutcome, encode/decode_ack.
// Scope: L5 ui_host/gpui_shell IPC client aligned with libs/plugin_sdk/gpui_ipc.rs.
// Ownership: Owns dedicated worker thread for serial pipe exchange; drops pipe on any error.
// Thread: Worker thread performs blocking pipe I/O; UI thread submits non-blocking requests.
// Failure: Never fakes success; returns TransportError or non-Ok KernelStatus on failure.

use std::io::{self, Read, Write};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex, PoisonError};
use std::thread;
use std::time::{Duration, Instant};

pub const DEFAULT_KERNEL_PIPE: &str = r"\\.\pipe\CoopTools.Kernel.v1";
#[path = "../../../../../libs/plugin_sdk/gpui_ipc.rs"]
mod sdk;
pub use sdk::{HEADER, MAX_PAYLOAD};

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum KernelCommand {
    Summon { tool_id: u16, payload: String },
    Dismiss { tool_id: u16 },
    Trim { level: u16 },
    Power { state: u16 },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u16)]
pub enum KernelStatus {
    Ok = 0,
    InvalidArgument = 1,
    AlreadyRegistered = 2,
    NotRegistered = 3,
    Busy = 4,
    Unsupported = 5,
    Failed = 6,
}

impl KernelStatus {
    pub fn from_u16(code: u16) -> Option<Self> {
        match code {
            0 => Some(Self::Ok),
            1 => Some(Self::InvalidArgument),
            2 => Some(Self::AlreadyRegistered),
            3 => Some(Self::NotRegistered),
            4 => Some(Self::Busy),
            5 => Some(Self::Unsupported),
            6 => Some(Self::Failed),
            _ => None,
        }
    }

    pub fn code(self) -> u16 {
        self as u16
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Ok => "Ok",
            Self::InvalidArgument => "InvalidArgument",
            Self::AlreadyRegistered => "AlreadyRegistered",
            Self::NotRegistered => "NotRegistered",
            Self::Busy => "Busy",
            Self::Unsupported => "Unsupported",
            Self::Failed => "Failed",
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum KernelIpcOutcome {
    Ack {
        seq: u32,
        status: KernelStatus,
    },
    TransportError {
        seq: u32,
        pipe: String,
        message: String,
    },
}

impl KernelIpcOutcome {
    pub fn is_ok(&self) -> bool {
        matches!(
            self,
            Self::Ack {
                status: KernelStatus::Ok,
                ..
            }
        )
    }

    pub fn summary(&self) -> String {
        match self {
            Self::Ack { seq, status } => {
                format!("ACK #{seq}: {} ({})", status.label(), status.code())
            }
            Self::TransportError { seq, pipe, message } => {
                format!("IPC #{seq} offline ({pipe}): {message}")
            }
        }
    }
}

impl KernelCommand {
    fn wire(&self) -> sdk::Command<'_> {
        match self {
            Self::Summon { tool_id, payload } => sdk::Command::Summon(*tool_id, payload),
            Self::Dismiss { tool_id } => sdk::Command::Dismiss(*tool_id),
            Self::Trim { level } => sdk::Command::Trim(*level),
            Self::Power { state } => sdk::Command::Power(*state),
        }
    }
}
pub fn encode(seq: u32, cmd: &KernelCommand, out: &mut [u8]) -> Option<usize> {
    sdk::encode(seq, cmd.wire(), out)
}
pub fn decode_ack(seq: u32, frame: &[u8]) -> Option<KernelStatus> {
    KernelStatus::from_u16(sdk::decode_ack(seq, frame)?)
}
pub fn exchange<T: Read + Write>(
    stream: &mut T,
    seq: u32,
    cmd: &KernelCommand,
    scratch: &mut [u8],
) -> io::Result<KernelStatus> {
    KernelStatus::from_u16(sdk::exchange(stream, seq, cmd.wire(), scratch)?)
        .ok_or_else(|| io::ErrorKind::InvalidData.into())
}

/// Encode a frame preview (bytes + uppercase hex header) for the Settings interactive sandbox.
#[cfg(test)]
pub fn encode_frame_preview(seq: u32, cmd: &KernelCommand) -> Option<(Vec<u8>, String)> {
    let payload_len = match cmd {
        KernelCommand::Summon { payload, .. } => payload.len(),
        _ => 0,
    };
    let mut buf = vec![0u8; HEADER + payload_len];
    let len = encode(seq, cmd, &mut buf)?;
    buf.truncate(len);
    let header_hex = buf[..HEADER]
        .iter()
        .map(|b| format!("{b:02X}"))
        .collect::<Vec<_>>()
        .join(" ");
    Some((buf, header_hex))
}

struct IpcRequest {
    seq: u32,
    cmd: KernelCommand,
    reply: Box<dyn FnOnce(KernelIpcOutcome) + Send>,
}

/// Dedicated worker-thread IPC client for `\\.\pipe\CoopTools.Kernel.v1`.
pub struct KernelIpcClient {
    pipe_path: String,
    next_seq: AtomicU32,
    tx: Sender<IpcRequest>,
    last_outcome: Mutex<Option<KernelIpcOutcome>>,
}

impl KernelIpcClient {
    pub fn new(pipe_override: Option<String>) -> Arc<Self> {
        Self::for_host(pipe_override, None)
    }
    pub fn for_host(pipe_override: Option<String>, pid: Option<u32>) -> Arc<Self> {
        let pipe_path = pipe_override
            .or_else(|| std::env::var("COOP_KERNEL_PIPE").ok())
            .filter(|s| !s.trim().is_empty())
            .unwrap_or_else(|| DEFAULT_KERNEL_PIPE.to_string());

        let (tx, rx): (Sender<IpcRequest>, Receiver<IpcRequest>) = mpsc::channel();
        let worker_pipe = pipe_path.clone();
        let _ = thread::Builder::new()
            .name("coop-kernel-ipc".to_string())
            .spawn(move || Self::worker_loop(worker_pipe, pid, rx));

        Arc::new(Self {
            pipe_path,
            next_seq: AtomicU32::new(1),
            tx,
            last_outcome: Mutex::new(None),
        })
    }

    pub fn pipe_path(&self) -> &str {
        &self.pipe_path
    }

    pub fn last_seq(&self) -> u32 {
        self.next_seq.load(Ordering::Relaxed).saturating_sub(1)
    }

    pub fn last_outcome(&self) -> Option<KernelIpcOutcome> {
        self.last_outcome.lock().unwrap_or_else(PoisonError::into_inner).clone()
    }

    fn enqueue(&self, cmd: KernelCommand, reply: impl FnOnce(KernelIpcOutcome) + Send + 'static) {
        let seq = self.next_seq.fetch_add(1, Ordering::Relaxed);
        let req = IpcRequest {
            seq,
            cmd,
            reply: Box::new(reply),
        };
        if let Err(e) = self.tx.send(req) {
            (e.0.reply)(KernelIpcOutcome::TransportError {
                seq,
                pipe: self.pipe_path.clone(),
                message: "IPC worker unavailable".into(),
            });
        }
    }

    /// Queue immediately in UI order. Only this request's completion wakes the task.
    pub fn submit(
        self: &Arc<Self>,
        cmd: KernelCommand,
    ) -> impl std::future::Future<Output = KernelIpcOutcome> + 'static {
        let state = Arc::new(Mutex::new((None, None::<std::task::Waker>)));
        let callback = state.clone();
        let client = self.clone();
        self.enqueue(cmd, move |outcome| {
            *client.last_outcome.lock().unwrap_or_else(PoisonError::into_inner) = Some(outcome.clone());
            let mut slot = callback.lock().unwrap_or_else(PoisonError::into_inner);
            slot.0 = Some(outcome);
            let waker = slot.1.take();
            drop(slot);
            if let Some(waker) = waker {
                waker.wake()
            }
        });
        std::future::poll_fn(move |cx| {
            let mut slot = state.lock().unwrap_or_else(PoisonError::into_inner);
            if let Some(outcome) = slot.0.take() {
                return std::task::Poll::Ready(outcome);
            }
            slot.1 = Some(cx.waker().clone());
            std::task::Poll::Pending
        })
    }

    pub fn send_blocking(&self, cmd: KernelCommand) -> KernelIpcOutcome {
        let (tx, rx) = mpsc::channel();
        self.enqueue(cmd, move |outcome| {
            let _ = tx.send(outcome);
        });
        let result = rx
            .recv()
            .unwrap_or_else(|_| KernelIpcOutcome::TransportError {
                seq: self.last_seq(),
                pipe: self.pipe_path.clone(),
                message: "IPC worker disconnected".into(),
            });
        *self.last_outcome.lock().unwrap_or_else(PoisonError::into_inner) = Some(result.clone());
        result
    }

    pub fn summon(&self, tool_id: u16, payload: impl Into<String>) -> KernelIpcOutcome {
        self.send_blocking(KernelCommand::Summon {
            tool_id,
            payload: payload.into(),
        })
    }

    pub fn dismiss(&self, tool_id: u16) -> KernelIpcOutcome {
        self.send_blocking(KernelCommand::Dismiss { tool_id })
    }

    pub fn trim_memory(&self, level: u16) -> KernelIpcOutcome {
        self.send_blocking(KernelCommand::Trim { level })
    }

    fn worker_loop(pipe_path: String, pid: Option<u32>, rx: Receiver<IpcRequest>) {
        let mut scratch = vec![0u8; HEADER + 65536];
        while let Ok(req) = rx.recv() {
            let needed = HEADER
                + match &req.cmd {
                    KernelCommand::Summon { payload, .. } => payload.len(),
                    _ => 0,
                };
            if needed > scratch.len() && needed <= HEADER + MAX_PAYLOAD {
                scratch.resize(needed, 0);
            }
            // Kernel.v1 serves a single client. Close it before notifying the
            // caller so that CLI and other tools can connect between commands.
            // The separate host-to-shell activation stream remains persistent.
            let result = crate::pipe::connect(&pipe_path, pid, true).and_then(|file| {
                let mut stream = crate::pipe::TimedPipe(file, Instant::now() + Duration::from_secs(5));
                exchange(&mut stream, req.seq, &req.cmd, &mut scratch)
            });
            let outcome = match result {
                Ok(status) => KernelIpcOutcome::Ack { seq: req.seq, status },
                Err(err) => KernelIpcOutcome::TransportError {
                    seq: req.seq,
                    pipe: pipe_path.clone(),
                    message: err.to_string(),
                },
            };
            (req.reply)(outcome);
        }
    }
}

#[cfg(all(test, windows))]
mod pipe_tests {
    use super::*;
    use crate::views::clipboard::client::{
        build_clear_payload, build_delete_payload, next_request_hex32, read_clipboard_reply_pipe,
        CLIPBOARD_REPLY_PIPE_PREFIX, CLIPBOARD_TOOL_ID,
    };
    use std::ffi::c_void;
    use std::fs::File;
    use std::os::windows::io::FromRawHandle;
    use std::ptr::null_mut;
    #[repr(C)]
    struct SecurityAttributes {
        length: u32,
        sd: *mut c_void,
        inherit: i32,
    }
    #[repr(C)]
    struct Overlapped {
        internal: usize,
        high: usize,
        offset: [u32; 2],
        event: *mut c_void,
    }
    #[link(name = "kernel32")]
    extern "system" {
        fn CreateNamedPipeW(name: *const u16, mode: u32, flags: u32, instances: u32,
            output: u32, input: u32, timeout: u32, security: *const SecurityAttributes) -> *mut c_void;
        fn ConnectNamedPipe(pipe: *mut c_void, overlapped: *mut Overlapped) -> i32;
        fn GetNamedPipeClientProcessId(pipe: *mut c_void, pid: *mut u32) -> i32;
        fn PeekNamedPipe(pipe: *mut c_void, data: *mut c_void, size: u32,
            read: *mut u32, available: *mut u32, left: *mut u32) -> i32;
    }
    fn create_test_pipe(path: &str) -> File {
        let wide: Vec<_> = path.encode_utf16().chain([0]).collect();
        // First instance, duplex byte stream, reject remote clients.
        let handle = unsafe { CreateNamedPipeW(wide.as_ptr(), 0x80003, 8, 1, 128, 128, 0, null_mut()) };
        assert_ne!(handle as isize, -1);
        unsafe { File::from_raw_handle(handle) }
    }

    fn accept(server: &File) {
        use std::os::windows::io::AsRawHandle;
        let handle = server.as_raw_handle();
        if unsafe { ConnectNamedPipe(handle, null_mut()) } == 0 {
            assert_eq!(io::Error::last_os_error().raw_os_error(), Some(535));
        }
        let mut caller = 0;
        assert_ne!(unsafe { GetNamedPipeClientProcessId(handle, &mut caller) }, 0);
        assert_eq!(caller, std::process::id());
    }

    #[test]
    fn clipboard_mutations_send_exact_kernel_frames_and_propagate_failures() {
        let pid = std::process::id();
        let path = format!(r"\\.\pipe\CoopTools.Test.Clipboard.{pid}");
        let client = KernelIpcClient::for_host(Some(path.clone()), Some(pid));
        let cases = [
            (build_delete_payload(&[42]), serde_json::json!({"op":"delete","id":42}), KernelStatus::Ok),
            (build_delete_payload(&[42, 7]), serde_json::json!({"op":"delete","ids":[42,7]}), KernelStatus::Busy),
            (build_clear_payload("today", "image"),
             serde_json::json!({"op":"clear","scope":"today","format":"image"}), KernelStatus::Ok),
            (build_clear_payload("bad", "all"),
             serde_json::json!({"op":"clear","scope":"bad","format":"all"}), KernelStatus::InvalidArgument),
        ];
        for (payload, expected, status) in cases {
            let mut server = create_test_pipe(&path);
            let peer = Arc::clone(&client);
            let job = thread::spawn(move || peer.summon(CLIPBOARD_TOOL_ID, payload));
            accept(&server);
            let mut frame = [0u8; HEADER];
            server.read_exact(&mut frame).unwrap();
            assert_eq!(&frame[..12], b"COOP\x01\0\x01\0\x14\0\0\0");
            let len = u32::from_le_bytes(frame[16..].try_into().unwrap()) as usize;
            assert!((1..=MAX_PAYLOAD).contains(&len));
            let mut body = vec![0; len];
            server.read_exact(&mut body).unwrap();
            assert_eq!(serde_json::from_slice::<serde_json::Value>(&body).unwrap(), expected);
            frame[6..10].copy_from_slice(&[0, 128, 0, 0]);
            frame[10..12].copy_from_slice(&status.code().to_le_bytes());
            frame[16..].fill(0);
            server.write_all(&frame).unwrap();
            assert_eq!(job.join().unwrap(), KernelIpcOutcome::Ack { seq: client.last_seq(), status });
        }
    }

    #[test]
    fn stalled_clipboard_page_cancels_the_pending_read() {
        let id = next_request_hex32();
        let mut server = create_test_pipe(&format!("{CLIPBOARD_REPLY_PIPE_PREFIX}{id}"));
        let job = thread::spawn(move || {
            read_clipboard_reply_pipe(&id, Some(std::process::id()), Duration::from_millis(250))
        });
        accept(&server);
        server.write_all(&32u32.to_le_bytes()).unwrap();
        let err = job.join().unwrap().unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::TimedOut);
    }

    #[test]
    fn idle_client_releases_the_single_kernel_endpoint_after_ack() {
        use std::os::windows::io::AsRawHandle;
        let pid = std::process::id();
        let path = format!(r"\\.\pipe\CoopTools.Test.Kernel.Idle.{pid}");
        let client = KernelIpcClient::for_host(Some(path), Some(pid));
        for _ in 0..2 {
            let mut server = create_test_pipe(client.pipe_path());
            let handle = server.as_raw_handle();
            let peer = Arc::clone(&client);
            let job = thread::spawn(move || peer.dismiss(7));
            accept(&server);
            let mut frame = [0u8; HEADER];
            server.read_exact(&mut frame).unwrap();
            frame[6..8].copy_from_slice(&0x8000u16.to_le_bytes());
            frame[8..12].fill(0);
            server.write_all(&frame).unwrap();
            assert!(job.join().unwrap().is_ok());
            let mut available = 0;
            let connected = unsafe {
                PeekNamedPipe(handle, null_mut(), 0, null_mut(), &mut available, null_mut())
            };
            assert_eq!(connected, 0, "idle GPUI client still owns Kernel.v1");
            assert_eq!(io::Error::last_os_error().raw_os_error(), Some(109));
        }
    }
}
