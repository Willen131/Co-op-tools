// Purpose: Read-only Win32 TCP/UDP port table & Toolhelp32 process snapshot with critical whitelist.
// Entry: is_protected_process(), PortBinding, PortProcessEntry, query_live_ports_and_processes().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/search_ports.rs (NU02 WRITE_LOCK).
// Ownership: Stateless read-only OS inspection with RAII handle cleanup; zero process termination.
// Thread: Background worker threads only; returned structs are Send+Sync.
// Failure: Missing APIs or access denied degrade to empty results without panic.

use std::collections::{BTreeMap, BTreeSet};

pub fn close_payload(pid: u32, protected: bool, force: bool) -> Option<String> {
    if protected || pid <= 4 || pid == std::process::id() {
        return None;
    }
    // Explicit pid form avoids ambiguities with listening port numbers.
    let verb = if force { "kill" } else { "kill_graceful" };
    Some(format!("{verb} pid {pid}"))
}

#[test]
fn close_actions_are_pid_only_and_exclude_protected_entries() {
    assert_eq!(close_payload(8080, false, false).as_deref(), Some("kill_graceful pid 8080"));
    assert_eq!(close_payload(8080, false, true).as_deref(), Some("kill pid 8080"));
    assert!(close_payload(8080, true, true).is_none());
    assert!(close_payload(4, false, false).is_none());
    assert!(close_payload(std::process::id(), false, true).is_none());
}

/// Hardcoded critical Windows system process protection (mirrors M-08 dev_inspector).
pub fn is_protected_process(pid: u32, name_or_path: &str) -> bool {
    if pid <= 4 || pid == std::process::id() {
        return true;
    }
    let base = name_or_path
        .rsplit(['\\', '/'])
        .next()
        .unwrap_or(name_or_path)
        .trim_end_matches([' ', '.']);
    let stem = base
        .strip_suffix(".exe")
        .or_else(|| base.strip_suffix(".EXE"))
        .unwrap_or(base);
    if stem.is_empty() {
        return true;
    }
    const CRITICAL: &[&str] = &[
        "csrss", "smss", "wininit", "winlogon", "services", "lsass", "svchost",
        "dwm", "explorer", "system", "registry", "lsaiso", "fontdrvhost", "sihost", "cooptools",
    ];
    CRITICAL.iter().any(|c| stem.eq_ignore_ascii_case(c))
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PortBinding {
    pub proto: &'static str,
    pub port: u16,
    pub state: &'static str,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PortProcessEntry {
    pub pid: u32,
    pub ppid: u32,
    pub name: String,
    pub image_path: Option<String>,
    pub ports: Vec<PortBinding>,
    pub protected: bool,
}

#[cfg(windows)]
mod win_ports {
    use super::*;
    use std::ffi::c_void;

    const AF_INET: u32 = 2;
    const AF_INET6: u32 = 23;
    const TCP_TABLE_OWNER_PID_ALL: u32 = 5;
    const UDP_TABLE_OWNER_PID: u32 = 1;
    const ERROR_INSUFFICIENT_BUFFER: u32 = 122;
    const ERROR_NOT_SUPPORTED: u32 = 50;
    const TH32CS_SNAPPROCESS: u32 = 0x0000_0002;
    const PROCESS_QUERY_LIMITED_INFORMATION: u32 = 0x1000;
    const INVALID_HANDLE: *mut c_void = -1isize as *mut c_void;

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct MibTcpRowOwnerPid {
        state: u32,
        local_addr: u32,
        local_port: u32,
        remote_addr: u32,
        remote_port: u32,
        owning_pid: u32,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct MibTcp6RowOwnerPid {
        local_addr: [u8; 16],
        local_scope_id: u32,
        local_port: u32,
        remote_addr: [u8; 16],
        remote_scope_id: u32,
        remote_port: u32,
        state: u32,
        owning_pid: u32,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct MibUdpRowOwnerPid {
        local_addr: u32,
        local_port: u32,
        owning_pid: u32,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct MibUdp6RowOwnerPid {
        local_addr: [u8; 16],
        local_scope_id: u32,
        local_port: u32,
        owning_pid: u32,
    }

    #[repr(C)]
    struct ProcessEntry32W {
        dw_size: u32,
        cnt_usage: u32,
        th32_process_id: u32,
        th32_default_heap_id: usize,
        th32_module_id: u32,
        cnt_threads: u32,
        th32_parent_process_id: u32,
        pc_pri_class_base: i32,
        dw_flags: u32,
        sz_exe_file: [u16; 260],
    }

    #[link(name = "iphlpapi")]
    extern "system" {
        fn GetExtendedTcpTable(
            table: *mut u8,
            size: *mut u32,
            order: i32,
            af: u32,
            table_class: u32,
            reserved: u32,
        ) -> u32;
        fn GetExtendedUdpTable(
            table: *mut u8,
            size: *mut u32,
            order: i32,
            af: u32,
            table_class: u32,
            reserved: u32,
        ) -> u32;
    }

    #[link(name = "kernel32")]
    extern "system" {
        fn CreateToolhelp32Snapshot(flags: u32, pid: u32) -> *mut c_void;
        fn Process32FirstW(snap: *mut c_void, entry: *mut ProcessEntry32W) -> i32;
        fn Process32NextW(snap: *mut c_void, entry: *mut ProcessEntry32W) -> i32;
        fn OpenProcess(access: u32, inherit: i32, pid: u32) -> *mut c_void;
        fn QueryFullProcessImageNameW(
            proc_handle: *mut c_void,
            flags: u32,
            exe_name: *mut u16,
            size: *mut u32,
        ) -> i32;
        fn CloseHandle(handle: *mut c_void) -> i32;
    }

    struct AutoHandle(*mut c_void);
    impl Drop for AutoHandle {
        fn drop(&mut self) {
            if !self.0.is_null() && self.0 != INVALID_HANDLE {
                unsafe { CloseHandle(self.0); }
            }
        }
    }

    fn tcp_state_label(state: u32) -> &'static str {
        match state {
            2 => "LISTEN", 5 => "ESTAB", 6 => "FIN_WAIT1",
            7 => "FIN_WAIT2", 8 => "CLOSE_WAIT", 11 => "TIME_WAIT",
            _ => "TCP",
        }
    }

    fn fetch_table(tcp: bool, af: u32) -> Vec<u8> {
        let mut size = 0u32;
        let mut buf = Vec::new();
        for _ in 0..4 {
            let rc = unsafe {
                if tcp {
                    GetExtendedTcpTable(buf.as_mut_ptr(), &mut size, 0, af, TCP_TABLE_OWNER_PID_ALL, 0)
                } else {
                    GetExtendedUdpTable(buf.as_mut_ptr(), &mut size, 0, af, UDP_TABLE_OWNER_PID, 0)
                }
            };
            if rc == ERROR_NOT_SUPPORTED {
                return Vec::new();
            }
            if rc == ERROR_INSUFFICIENT_BUFFER && size > 0 && size < 64 * 1024 * 1024 {
                buf.resize(size as usize, 0);
                continue;
            }
            if rc == 0 {
                buf.truncate(size as usize);
                return buf;
            }
            return Vec::new();
        }
        Vec::new()
    }

    fn read_u32_le(buf: &[u8]) -> u32 {
        if buf.len() < 4 { 0 } else { u32::from_le_bytes([buf[0], buf[1], buf[2], buf[3]]) }
    }

    fn push_tcp_rows<T: Copy>(
        buf: &[u8],
        proto: &'static str,
        extract: impl Fn(T) -> (u32, u32, u32),
        out: &mut BTreeMap<u32, BTreeSet<(u16, &'static str, &'static str)>>,
    ) {
        let count = read_u32_le(buf) as usize;
        let row_sz = std::mem::size_of::<T>();
        for i in 0..count {
            let off = 4 + i * row_sz;
            if off + row_sz > buf.len() { break; }
            let row = unsafe { std::ptr::read_unaligned(buf.as_ptr().add(off) as *const T) };
            let (pid, local_port, state) = extract(row);
            let port = u16::from_be((local_port & 0xFFFF) as u16);
            out.entry(pid).or_default().insert((port, proto, tcp_state_label(state)));
        }
    }

    fn push_udp_rows<T: Copy>(
        buf: &[u8],
        proto: &'static str,
        extract: impl Fn(T) -> (u32, u32),
        out: &mut BTreeMap<u32, BTreeSet<(u16, &'static str, &'static str)>>,
    ) {
        let count = read_u32_le(buf) as usize;
        let row_sz = std::mem::size_of::<T>();
        for i in 0..count {
            let off = 4 + i * row_sz;
            if off + row_sz > buf.len() { break; }
            let row = unsafe { std::ptr::read_unaligned(buf.as_ptr().add(off) as *const T) };
            let (pid, local_port) = extract(row);
            let port = u16::from_be((local_port & 0xFFFF) as u16);
            out.entry(pid).or_default().insert((port, proto, "UDP"));
        }
    }

    fn collect_ports() -> BTreeMap<u32, Vec<PortBinding>> {
        let mut out: BTreeMap<u32, BTreeSet<(u16, &'static str, &'static str)>> = BTreeMap::new();
        push_tcp_rows::<MibTcpRowOwnerPid>(&fetch_table(true, AF_INET), "TCP", |r| (r.owning_pid, r.local_port, r.state), &mut out);
        push_tcp_rows::<MibTcp6RowOwnerPid>(&fetch_table(true, AF_INET6), "TCP6", |r| (r.owning_pid, r.local_port, r.state), &mut out);
        push_udp_rows::<MibUdpRowOwnerPid>(&fetch_table(false, AF_INET), "UDP", |r| (r.owning_pid, r.local_port), &mut out);
        push_udp_rows::<MibUdp6RowOwnerPid>(&fetch_table(false, AF_INET6), "UDP6", |r| (r.owning_pid, r.local_port), &mut out);
        out.into_iter()
            .map(|(pid, set)| {
                (pid, set.into_iter().map(|(port, proto, state)| PortBinding { proto, port, state }).collect())
            })
            .collect()
    }

    fn query_image_path(pid: u32) -> Option<String> {
        let raw = unsafe { OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid) };
        if raw.is_null() {
            return None;
        }
        let _guard = AutoHandle(raw);
        let mut buf = vec![0u16; 1024];
        let mut len = buf.len() as u32;
        let ok = unsafe { QueryFullProcessImageNameW(raw, 0, buf.as_mut_ptr(), &mut len) };
        if ok == 0 || len == 0 {
            return None;
        }
        buf.truncate(len as usize);
        Some(String::from_utf16_lossy(&buf))
    }

    pub fn snapshot_ports_and_processes(by_port: bool, filter: &str) -> Vec<PortProcessEntry> {
        let ports_map = if by_port { collect_ports() } else { BTreeMap::new() };
        let snap = unsafe { CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) };
        if snap.is_null() || snap == INVALID_HANDLE {
            return Vec::new();
        }
        let _guard = AutoHandle(snap);
        let mut entry: ProcessEntry32W = unsafe { std::mem::zeroed() };
        entry.dw_size = std::mem::size_of::<ProcessEntry32W>() as u32;
        let mut out = Vec::new();
        let term = filter.trim();
        let term_lower = term.to_ascii_lowercase();
        let numeric = term.parse::<u32>().ok();

        let mut has_row = unsafe { Process32FirstW(snap, &mut entry) != 0 };
        while has_row {
            let pid = entry.th32_process_id;
            let ppid = entry.th32_parent_process_id;
            let end = entry.sz_exe_file.iter().position(|&c| c == 0).unwrap_or(entry.sz_exe_file.len());
            let name = String::from_utf16_lossy(&entry.sz_exe_file[..end]);
            let pid_ports = ports_map.get(&pid).cloned().unwrap_or_default();

            let matched = if by_port {
                if pid_ports.is_empty() {
                    false
                } else if term.is_empty() {
                    true
                } else if let Some(port_num) = numeric {
                    pid_ports.iter().any(|p| p.port as u32 == port_num) || pid == port_num
                } else {
                    name.to_ascii_lowercase().contains(&term_lower)
                }
            } else if term.is_empty() {
                true
            } else if let Some(pid_num) = numeric {
                pid == pid_num
            } else {
                name.to_ascii_lowercase().contains(&term_lower)
            };

            if matched {
                let image_path = query_image_path(pid);
                let protected = is_protected_process(pid, image_path.as_deref().unwrap_or(&name));
                out.push(PortProcessEntry {
                    pid,
                    ppid,
                    name,
                    image_path,
                    ports: pid_ports,
                    protected,
                });
            }
            has_row = unsafe { Process32NextW(snap, &mut entry) != 0 };
        }
        out.sort_by(|a, b| {
            let a_port = a.ports.first().map(|p| p.port).unwrap_or(u16::MAX);
            let b_port = b.ports.first().map(|p| p.port).unwrap_or(u16::MAX);
            a.protected
                .cmp(&b.protected)
                .then_with(|| a_port.cmp(&b_port))
                .then_with(|| a.pid.cmp(&b.pid))
        });
        out
    }
}

pub fn query_live_ports_and_processes(by_port: bool, filter: &str) -> Vec<PortProcessEntry> {
    #[cfg(windows)]
    {
        win_ports::snapshot_ports_and_processes(by_port, filter)
    }
    #[cfg(not(windows))]
    {
        let _ = (by_port, filter);
        Vec::new()
    }
}
