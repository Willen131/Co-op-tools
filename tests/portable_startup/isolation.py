# Purpose: Launch one known image in an atomic single-process Job.
# Entry: exclusive(), run_case()
# Scope: Private non-input desktop, no access to clipboard or outside processes.
# Ownership: Only handles created by the controller, never reopen by PID.
# Thread: Serial controller owns desktop, process, Job and output handles.
# Failure: Abort on busy session, failed proof, timeout or incomplete drain.
import sys

sys.dont_write_bytecode = True

import ctypes as c
from ctypes import wintypes as w
from contextlib import ExitStack, contextmanager
import msvcrt
import os
from pathlib import Path
import subprocess
import time
import uuid

import win32api
import win32job as jobs
import win32security as security


def require(value, message):
    if not value:
        raise RuntimeError(message)


def bind(library, name, result, *parameters):
    func = getattr(library, name)
    func.restype, func.argtypes = result, parameters
    return func


K = c.WinDLL("kernel32", use_last_error=True)
U = c.WinDLL("user32", use_last_error=True)
H, D, P, S = w.HANDLE, w.DWORD, c.c_void_p, c.c_size_t
close = bind(K, "CloseHandle", w.BOOL, H)
mutex = bind(K, "CreateMutexW", H, P, w.BOOL, w.LPCWSTR)
snapshot = bind(K, "CreateToolhelp32Snapshot", H, D, D)
first = bind(K, "Process32FirstW", w.BOOL, H, P)
following = bind(K, "Process32NextW", w.BOOL, H, P)
desktop = bind(U, "CreateDesktopW", H, w.LPCWSTR, P, P, D, D, P)
input_desktop = bind(U, "OpenInputDesktop", H, D, w.BOOL, D)
desktop_info = bind(U, "GetUserObjectInformationW", w.BOOL, H, c.c_int, P, D, P)
close_desktop = bind(U, "CloseDesktop", w.BOOL, H)
init_attrs = bind(K, "InitializeProcThreadAttributeList", w.BOOL, P, D, D, P)
set_attr = bind(K, "UpdateProcThreadAttribute", w.BOOL, P, D, S, P, S, P, P)
free_attrs = bind(K, "DeleteProcThreadAttributeList", None, P)
create = bind(K, "CreateProcessW", w.BOOL, w.LPCWSTR, w.LPWSTR, P, P, w.BOOL, D, P, w.LPCWSTR, P, P)
in_job = bind(K, "IsProcessInJob", w.BOOL, H, H, P)
process_id = bind(K, "GetProcessId", D, H)
image_name = bind(K, "QueryFullProcessImageNameW", w.BOOL, H, D, w.LPWSTR, P)
process_times = bind(K, "GetProcessTimes", w.BOOL, H, P, P, P, P)
wall_time = bind(K, "GetSystemTimeAsFileTime", None, P)
resume = bind(K, "ResumeThread", D, H)
wait = bind(K, "WaitForSingleObject", D, H, D)
release_mutex = bind(K, "ReleaseMutex", w.BOOL, H)
exit_code = bind(K, "GetExitCodeProcess", w.BOOL, H, P)
error_mode = bind(K, "SetErrorMode", D, D)
KILL = 125
CREATE_SUSPENDED = 4
PROC_THREAD_ATTRIBUTE_HANDLE_LIST = 0x20002
PROC_THREAD_ATTRIBUTE_JOB_LIST = 0x2000D


class Entry(c.Structure):
    _fields_ = [("size", D), ("usage", D), ("pid", D), ("heap", S), ("module", D),
                ("threads", D), ("parent", D), ("priority", w.LONG), ("flags", D),
                ("name", w.WCHAR * 260)]


class Startup(c.Structure):
    _fields_ = [("cb", D), ("reserved", P), ("desktop", w.LPWSTR), ("title", P),
                ("geometry", D * 7), ("flags", D), ("show", w.WORD), ("reserved2", w.WORD),
                ("reserved3", P), ("stdin", H), ("stdout", H), ("stderr", H), ("attrs", P)]


class Child(c.Structure):
    _fields_ = [("process", H), ("thread", H), ("pid", D), ("tid", D)]


def checked(result):
    if not result or result == H(-1).value:
        raise c.WinError(c.get_last_error())
    return result


def idle(programs):
    # Toolhelp supplies basenames without opening other processes.
    busy = {s.casefold() for s in programs} | {"ux_life.exe"}
    snap = checked(snapshot(2, 0))
    try:
        item = Entry(c.sizeof(Entry))
        checked(first(snap, c.byref(item)))
        while True:
            require(item.name.casefold() not in busy, f"busy session ({item.name})")
            if not following(snap, c.byref(item)):
                require(c.get_last_error() == 18, "incomplete process enumeration")
                break
    finally:
        checked(close(snap))


@contextmanager
def exclusive(programs):
    token = security.OpenProcessToken(win32api.GetCurrentProcess(), 8)
    try:
        require(not security.GetTokenInformation(token, security.TokenElevation), "refusing elevated run")
    finally:
        token.Close()
    handle = checked(mutex(None, False, r"Local\CoopTools.ST01.DesktopRunner"))
    locked=False
    try:
        result=wait(handle,30000)
        require(result in (0,0x80), "desktop gate mutex timeout")
        locked=True
        idle(programs)
        old = error_mode(0x8003)  # Suppress system error dialogs, including DLL load failures.
        try:
            yield
        finally:
            error_mode(old)
    finally:
        try:
            if locked:
                checked(release_mutex(handle))
        finally:
            checked(close(handle))


def name_of(handle):
    value, used = c.create_unicode_buffer(256), D()
    checked(desktop_info(handle, 2, value, c.sizeof(value), c.byref(used)))
    require(value.value, "unnamed desktop")
    return value.value


def check_private(handle, name):
    active = checked(input_desktop(0, False, 1))
    try:
        require(name_of(handle) == name and name_of(active).casefold() != name.casefold(),
                "private desktop unavailable")
    finally:
        checked(close_desktop(active))


def configure(job, row):
    flags = jobs.JOB_OBJECT_LIMIT_ACTIVE_PROCESS | jobs.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    limits = jobs.QueryInformationJobObject(job, 9)
    limits["BasicLimitInformation"].update(LimitFlags=flags, ActiveProcessLimit=1)
    jobs.SetInformationJobObject(job, 9, limits)
    jobs.SetInformationJobObject(job, 4, {"UIRestrictionsClass": 0xFF})
    limits = jobs.QueryInformationJobObject(job, 9)["BasicLimitInformation"]
    ui = jobs.QueryInformationJobObject(job, 4)["UIRestrictionsClass"]
    row.update(ui_mask=ui, job_flags=limits["LimitFlags"], active_limit=limits["ActiveProcessLimit"])
    require(ui == 0xFF and row["job_flags"] & flags == flags and row["active_limit"] == 1,
            "missing clipboard, process or kill limits")


def now():
    stamp = c.c_uint64()
    wall_time(c.byref(stamp))
    return stamp.value


def verify_child(child, job, exe, start, row):
    member, length, path = w.BOOL(), D(32768), c.create_unicode_buffer(32768)
    checked(in_job(child.process, int(job), c.byref(member)))
    checked(image_name(child.process, 0, path, c.byref(length)))
    times = [c.c_uint64() for _ in range(4)]
    checked(process_times(child.process, *(c.byref(t) for t in times)))
    row.update(pid=child.pid, tid=child.tid, image=path.value, created_filetime=times[0].value,
               in_job=bool(member.value), launch_filetime=start)
    require(member.value and child.pid == process_id(child.process) and Path(path.value) == exe
            and start - 10_000_000 <= times[0].value <= now() + 10_000_000 and wait(child.process, 0) == 258,
            "suspended process identity, lifetime or Job mismatch")


def drain(child, job, row):
    if wait(child.process, 0) != 0:
        jobs.TerminateJobObject(job, KILL)
        row["job_terminated"] = True
    require(wait(child.process, 5000) == 0, "cleanup timeout")
    result = D()
    checked(exit_code(child.process, c.byref(result)))
    end = time.monotonic() + 3
    while True:
        counts = jobs.QueryInformationJobObject(job, 1)
        row.update(exit_code=result.value, active_after=counts["ActiveProcesses"],
                   total_processes=counts["TotalProcesses"], end_ns=time.perf_counter_ns())
        if not row["active_after"] or time.monotonic() >= end:
            break
        time.sleep(.01)
    require(row["active_after"] == 0 and row["total_processes"] == 1, "unexpected Job accounting")


def run_case(folder, evidence, env, row, programs):
    exe = folder / row["program"]
    suspended = row["suspended_only"]
    args = row["args"]
    idle(programs)
    name = "Clean-" + uuid.uuid4().hex
    row.update(desktop=name, resumed=False, job_terminated=False)
    with ExitStack() as stack:
        desk = checked(desktop(name, None, None, 0, 0x10000000, None))
        stack.callback(lambda: checked(close_desktop(desk)))
        check_private(desk, name)
        job = jobs.CreateJobObject(None, "Job-" + name)
        stack.callback(job.Close)
        require(win32api.GetLastError() != 183, "unexpected existing Job")
        configure(job, row)

        # Explicit handle list plus atomic Job membership, including on controller death.
        inp = stack.enter_context(open(os.devnull, "rb"))
        out = stack.enter_context((evidence / (row["case"] + ".out")).open("xb"))
        handles = (H * 2)(*(msvcrt.get_osfhandle(f.fileno()) for f in (inp, out)))
        for handle in handles:
            os.set_handle_inheritable(handle, True)
        job_list = (H * 1)(int(job))
        size = S()
        init_attrs(None, 2, 0, c.byref(size))
        attrs = c.create_string_buffer(size.value)
        checked(init_attrs(attrs, 2, 0, c.byref(size)))
        stack.callback(free_attrs, attrs)
        for key, values in ((PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles),
                            (PROC_THREAD_ATTRIBUTE_JOB_LIST, job_list)):
            checked(set_attr(attrs, 0, key, values, c.sizeof(values), None, None))
        info = Startup(cb=c.sizeof(Startup), desktop="WinSta0\\" + name, flags=0x101,
                       stdin=handles[0], stdout=handles[1], stderr=handles[1],
                       attrs=c.addressof(attrs))
        block = c.create_unicode_buffer("".join(f"{k}={env[k]}\0" for k in sorted(env, key=str.upper)))
        command = c.create_unicode_buffer(subprocess.list2cmdline([str(exe), *args]))
        child = Child()
        row["start_ns"] = time.perf_counter_ns()
        start = now()
        # DETACHED_PROCESS avoids a hidden console host consuming a second Job slot.
        flags = CREATE_SUSPENDED | subprocess.DETACHED_PROCESS | 0x00080000 | 0x400
        row["creation_flags"] = flags
        checked(create(str(exe), command, None, None, True, flags, block, str(folder),
                       c.byref(info), c.byref(child)))
        stack.callback(lambda: checked(close(child.process)))
        stack.callback(lambda: checked(close(child.thread)))
        with ExitStack() as cleanup:
            cleanup.callback(drain, child, job, row)
            verify_child(child, job, exe, start, row)
            check_private(desk, name)
            if not suspended:
                require(resume(child.thread) == 1, "unexpected suspension count")
                row["resumed"] = True
                require(wait(child.process, 15000) == 0, "child timeout or wait failure")
        check_private(desk, name)
        require(row["job_terminated"] == suspended and row["exit_code"] == (KILL if suspended else 0),
                f"unexpected exit or cleanup: {row['exit_code']}")
    idle(programs)
