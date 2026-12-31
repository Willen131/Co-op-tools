// Purpose: Unwind an ephemeral own-UI stack sample after immediate native thread resume.
// Entry: unwind on the single private wait observer worker, never in a scored launch.
// Scope: AMD64 copy of the retained UI stack and read-only validated, loaded self/system images.
// Ownership: Never emits stack bytes, registers, absolute addresses, file paths or symbol server data.
// Thread: No DbgHelp/loader/file calls with the sampled thread suspended; no external process handle.
// Failure: Missing/invalid metadata stops the walk; unknown frames redact both the name and RVA.
use std::{
    cell::Cell,
    ffi::c_void,
    os::windows::ffi::OsStrExt,
    path::{Path, PathBuf},
};
use windows::{
    Win32::{
        Foundation::{FreeLibrary, HANDLE, HMODULE},
        System::{
            Diagnostics::Debug::*, LibraryLoader::*, ProcessStatus::*,
            SystemInformation::GetSystemDirectoryW, Threading::GetCurrentProcess,
        },
    },
    core::{BOOL, PCWSTR, s},
};

struct Image {
    module: HMODULE,
    base: u64,
    end: u64,
    name: String,
}
impl Drop for Image {
    fn drop(&mut self) {
        let _ = unsafe { FreeLibrary(self.module) };
    }
}
fn system_dir() -> Option<PathBuf> {
    let mut buf = [0u16; 512];
    let n = unsafe { GetSystemDirectoryW(Some(&mut buf)) } as usize;
    (n > 0 && n < buf.len()).then(|| PathBuf::from(String::from_utf16_lossy(&buf[..n])))
}
fn normal(p: &Path) -> String {
    let text = p.as_os_str().to_string_lossy();
    text.trim_start_matches(r"\\?\").to_ascii_lowercase()
}
fn images(sys: &Path) -> Option<Vec<Image>> {
    let proc = unsafe { GetCurrentProcess() };
    let exe = normal(&std::env::current_exe().ok()?);
    let system = normal(sys);
    let mut out = vec![];
    let mut list = [HMODULE::default(); 1024];
    let mut bytes = 0;
    let cap = size_of_val(&list) as u32;
    if !unsafe { K32EnumProcessModules(proc, list.as_mut_ptr(), cap, &mut bytes).as_bool() }
        || bytes > cap
        || bytes as usize % size_of::<HMODULE>() != 0
    {
        return None;
    }
    for m in &list[..bytes as usize / size_of::<HMODULE>()] {
        // Get a strong reference before looking at image extents. The enumerator
        // is for this process only, not a system-wide list or arbitrary PIDs.
        let mut pinned = HMODULE::default();
        if unsafe {
            GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                PCWSTR(m.0.cast()),
                &mut pinned,
            )
        }
        .is_err()
        {
            continue;
        }
        let mut image = Image {
            module: pinned,
            base: 0,
            end: 0,
            name: String::new(),
        };
        let mut name = [0u16; 1024];
        let n = unsafe { GetModuleFileNameW(Some(pinned), &mut name) } as usize;
        if n == 0 || n >= name.len() {
            continue;
        }
        let full = PathBuf::from(String::from_utf16_lossy(&name[..n]));
        let name = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
        let system_image = full.parent().is_some_and(|p| normal(p) == system)
            && name.to_ascii_lowercase().ends_with(".dll");
        if !system_image
            && !(normal(&full) == exe && name.eq_ignore_ascii_case("CoopTools_GpuiShell.exe"))
        {
            continue;
        }
        if name.is_empty()
            || name.len() > 100
            || !name
                .bytes()
                .all(|c| c.is_ascii_alphanumeric() || b"._-".contains(&c))
        {
            continue;
        }
        let mut mi = MODULEINFO::default();
        if !unsafe {
            K32GetModuleInformation(proc, pinned, &mut mi, size_of::<MODULEINFO>() as u32).as_bool()
        } || mi.SizeOfImage == 0
            || mi.lpBaseOfDll != pinned.0
        {
            continue;
        }
        image.base = pinned.0 as u64;
        let Some(end) = image.base.checked_add(u64::from(mi.SizeOfImage)) else {
            continue;
        };
        image.end = end;
        image.name = name.to_owned();
        out.push(image);
    }
    Some(out)
}
struct View<'a> {
    images: &'a [Image],
    sp: u64,
    stack: &'a [u8],
}
impl View<'_> {
    fn module(&self, pc: u64) -> Option<&Image> {
        self.images.iter().find(|i| i.base <= pc && pc < i.end)
    }
}
thread_local! {static VIEW:Cell<*const View<'static>>=const {Cell::new(std::ptr::null())};}
struct Bound;
impl Drop for Bound {
    fn drop(&mut self) {
        VIEW.with(|v| v.set(std::ptr::null()));
    }
}
fn view<T>(f: impl FnOnce(&View<'_>) -> T) -> Option<T> {
    VIEW.with(|v| {
        let p = v.get();
        if p.is_null() {
            None
        } else {
            Some(f(unsafe { &*p }))
        }
    })
}
unsafe extern "system" fn module_base(h: HANDLE, pc: u64) -> u64 {
    if h != unsafe { GetCurrentProcess() } {
        return 0;
    }
    view(|v| v.module(pc).map_or(0, |m| m.base)).unwrap_or(0)
}
unsafe extern "system" fn function(h: HANDLE, pc: u64) -> *mut c_void {
    let known = unsafe { module_base(h, pc) };
    if known == 0 {
        return std::ptr::null_mut();
    }
    let mut base = 0;
    let p = unsafe { RtlLookupFunctionEntry(pc, &mut base, None) };
    if base != known {
        std::ptr::null_mut()
    } else {
        p.cast()
    }
}
unsafe extern "system" fn read(
    h: HANDLE,
    addr: u64,
    dst: *mut c_void,
    n: u32,
    got: *mut u32,
) -> BOOL {
    if dst.is_null() || got.is_null() || h != unsafe { GetCurrentProcess() } {
        return BOOL(0);
    }
    unsafe {
        *got = 0;
    }
    if n == 0 || n > 65536 {
        return BOOL(0);
    }
    let Some(end) = addr.checked_add(u64::from(n)) else {
        return BOOL(0);
    };
    let ok = view(|v| {
        if let Some(off) = addr.checked_sub(v.sp).and_then(|x| usize::try_from(x).ok()) {
            if let Some(slice) = off
                .checked_add(n as usize)
                .and_then(|end| v.stack.get(off..end))
            {
                unsafe {
                    std::ptr::copy_nonoverlapping(slice.as_ptr(), dst.cast(), slice.len());
                    *got = n;
                }
                return true;
            }
        }
        // Metadata may only be read from currently pinned allowlisted module
        // images, never live stack/heap/handles or a different process.
        if !v.module(addr).is_some_and(|m| end <= m.end) {
            return false;
        }
        let mut done = 0;
        let ok = unsafe { ReadProcessMemory(h, addr as _, dst, n as usize, Some(&mut done)) }
            .is_ok()
            && done == n as usize;
        if ok {
            unsafe {
                *got = n;
            }
        }
        ok
    })
    .unwrap_or(false);
    BOOL(i32::from(ok))
}
type Walk = unsafe extern "system" fn(
    u32,
    HANDLE,
    HANDLE,
    *mut STACKFRAME64,
    *mut c_void,
    PREAD_PROCESS_MEMORY_ROUTINE64,
    PFUNCTION_TABLE_ACCESS_ROUTINE64,
    PGET_MODULE_BASE_ROUTINE64,
    PTRANSLATE_ADDRESS_ROUTINE64,
) -> BOOL;
pub(crate) fn unwind(thread: HANDLE, ctx: &mut CONTEXT, stack: &[u8]) -> Vec<(String, u64)> {
    let mut out = vec![];
    let Some(sys) = system_dir() else {
        return out;
    };
    let Some(mods) = images(&sys) else {
        return out;
    };
    let view = View {
        images: &mods,
        sp: ctx.Rsp,
        stack,
    };
    let emit = |out: &mut Vec<(String, u64)>, pc| {
        if let Some(m) = view.module(pc) {
            out.push((m.name.clone(), pc - m.base));
            true
        } else {
            out.push(("unknown".into(), 0));
            false
        }
    };
    if ctx.Rip == 0 || !emit(&mut out, ctx.Rip) {
        return out;
    }
    // Delay-load the local system DLL only in this sample; explicitly supply
    // all unwind callbacks. Do not initialize a DbgHelp symbol session.
    let path: Vec<u16> = sys
        .join("dbghelp.dll")
        .as_os_str()
        .encode_wide()
        .chain(Some(0))
        .collect();
    let Ok(dll) =
        (unsafe { LoadLibraryExW(PCWSTR(path.as_ptr()), None, LOAD_LIBRARY_SEARCH_SYSTEM32) })
    else {
        return out;
    };
    let _dll = Image {
        module: dll,
        base: 0,
        end: 0,
        name: String::new(),
    };
    let Some(addr) = (unsafe { GetProcAddress(dll, s!("StackWalk64")) }) else {
        return out;
    };
    let proc = unsafe { GetCurrentProcess() };
    let step: Walk = unsafe { std::mem::transmute(addr) };
    let mut sf = STACKFRAME64::default();
    let flat = |offset| ADDRESS64 {
        Offset: offset,
        Segment: 0,
        Mode: AddrModeFlat,
    };
    sf.AddrPC = flat(ctx.Rip);
    sf.AddrFrame = flat(ctx.Rbp);
    sf.AddrStack = flat(ctx.Rsp);
    let mut previous = (sf.AddrPC.Offset, sf.AddrStack.Offset);
    let bound = VIEW.with(|s| {
        if !s.get().is_null() {
            false
        } else {
            s.set((&raw const view).cast());
            true
        }
    });
    if !bound {
        return out;
    }
    let _bound = Bound;
    for i in 0..24 {
        let success = unsafe {
            step(
                0x8664,
                proc,
                thread,
                &mut sf,
                (ctx as *mut CONTEXT).cast(),
                Some(read),
                Some(function),
                Some(module_base),
                None,
            )
        };
        let next = (sf.AddrPC.Offset, sf.AddrStack.Offset);
        if !success.as_bool()
            || next.0 == 0
            || next.1 < view.sp
            || next.1 >= view.sp.saturating_add(stack.len() as u64)
        {
            break;
        }
        if next == previous {
            if i == 0 {
                continue;
            }
            break;
        }
        previous = next;
        if !emit(&mut out, next.0) || out.len() == 24 {
            break;
        }
    }
    out
}
