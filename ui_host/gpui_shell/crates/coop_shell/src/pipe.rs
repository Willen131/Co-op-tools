// Purpose: SID-local named pipe client with server identity checks and bounded I/O.
// Entry: connect, TimedPipe.
// Scope: Windows GPUI host transport.
// Ownership: Each worker owns its file and drains cancelled operations before returning.
// Thread: Blocking I/O workers only.
// Failure: Never replay a write after an ambiguous disconnect or deadline.

use std::ffi::c_void;
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::windows::{fs::OpenOptionsExt, io::AsRawHandle};
use std::time::{Duration, Instant};

type Handle = *mut c_void;

// The shell manifest doesn't enable Win32_System_IO or Win32_System_Pipes.
#[repr(C)]
#[derive(Default)]
struct Overlapped {
    internal: usize,
    high: usize,
    offset: [u32; 2],
    event: Handle,
}
#[link(name = "kernel32")]
extern "system" {
    fn GetNamedPipeServerProcessId(pipe: Handle, pid: *mut u32) -> i32;
    fn WaitNamedPipeW(path: *const u16, timeout: u32) -> i32;
    fn ReadFile(pipe: Handle, data: *mut u8, len: u32, count: *mut u32, op: *mut Overlapped)
        -> i32;
    fn WriteFile(
        pipe: Handle,
        data: *const u8,
        len: u32,
        count: *mut u32,
        op: *mut Overlapped,
    ) -> i32;
    fn GetOverlappedResultEx(
        pipe: Handle,
        op: *mut Overlapped,
        count: *mut u32,
        ms: u32,
        alert: i32,
    ) -> i32;
    fn CancelIoEx(pipe: Handle, op: *mut Overlapped) -> i32;
}

pub fn connect(path: &str, expected: Option<u32>, timed: bool) -> io::Result<File> {
    let name = path
        .strip_prefix(r"\\.\pipe\")
        .filter(|s| !s.is_empty() && !s.contains(['\\', '/', '\0']));
    if name.is_none() {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "expected local pipe",
        ));
    }
    let mut options = OpenOptions::new();
    options.read(true).write(true).security_qos_flags(0x10000); // SECURITY_IDENTIFICATION + SQOS_PRESENT
    if timed {
        options.custom_flags(0x40000000);
    } // FILE_FLAG_OVERLAPPED
    let end = Instant::now() + Duration::from_secs(2);
    let file = loop {
        match options.open(path) {
            Ok(file) => break file,
            Err(e) if e.raw_os_error() == Some(231) && Instant::now() < end => {
                let wide: Vec<u16> = path.encode_utf16().chain([0]).collect();
                unsafe {
                    WaitNamedPipeW(wide.as_ptr(), 200);
                }
            }
            Err(e) => return Err(e),
        }
    };
    if let Some(expected) = expected {
        let mut pid = 0;
        if unsafe { GetNamedPipeServerProcessId(file.as_raw_handle(), &mut pid) } == 0 {
            return Err(io::Error::last_os_error());
        }
        if pid != expected {
            return Err(io::Error::new(
                io::ErrorKind::PermissionDenied,
                "host PID mismatch",
            ));
        }
        crate::trace(&format!("connected {path} server={pid}"));
    }
    Ok(file)
}

pub struct TimedPipe(pub File, pub Instant);
impl TimedPipe {
    fn transfer(
        &mut self,
        start: impl FnOnce(Handle, *mut u32, *mut Overlapped) -> i32,
    ) -> io::Result<usize> {
        let ms = self.1.saturating_duration_since(Instant::now()).as_millis() as u32;
        if ms == 0 {
            return Err(io::ErrorKind::TimedOut.into());
        }
        let handle = self.0.as_raw_handle();
        let mut op = Overlapped::default();
        let mut count = 0;
        // One operation at a time on this handle, so its own signal is sufficient.
        if start(handle, &mut count, &mut op) == 0 {
            let err = io::Error::last_os_error();
            if err.raw_os_error() != Some(997) {
                return Err(err);
            } // ERROR_IO_PENDING
            unsafe {
                if GetOverlappedResultEx(handle, &mut op, &mut count, ms, 0) == 0 {
                    let error = io::Error::last_os_error();
                    CancelIoEx(handle, &mut op);
                    GetOverlappedResultEx(handle, &mut op, &mut count, u32::MAX, 0);
                    // WAIT_TIMEOUT must match the error returned for an already expired deadline.
                    if error.raw_os_error() == Some(258) {
                        return Err(io::ErrorKind::TimedOut.into());
                    }
                    return Err(error);
                }
            }
        }
        Ok(count as usize)
    }
}
impl Read for TimedPipe {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        self.transfer(|h, n, op| unsafe { ReadFile(h, buf.as_mut_ptr(), buf.len() as u32, n, op) })
    }
}
impl Write for TimedPipe {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        self.transfer(|h, n, op| unsafe { WriteFile(h, buf.as_ptr(), buf.len() as u32, n, op) })
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    } // unbuffered, no blocking FlushFileBuffers
}
