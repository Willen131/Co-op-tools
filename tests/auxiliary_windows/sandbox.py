# Purpose: Confine one verified GPUI shell and inspect its private desktop.
# Entry: Session, isolation_state, capture, press, type_query
# Scope: Only the suspended child, its Job and its own HWNDs.
# Ownership: ExitStack drains the Job before releasing native handles.
# Thread: Controller owns Win32 state, watchdog only terminates the Job.
# Failure: Propagate failed calls, premature exit, leaked processes and isolation changes.
import sys

sys.dont_write_bytecode = True

import ctypes as c
from ctypes import wintypes as w
from contextlib import ExitStack
from datetime import datetime, timezone
import os
import subprocess
import threading
import time
import uuid

from PIL import Image
import win32event
import win32gui
import win32job as jobs
import win32process

USER = c.WinDLL("user32", use_last_error=True)
GDI = c.WinDLL("gdi32", use_last_error=True)
ENUM = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)


def api(lib, func, result, *args):
    fn = getattr(lib, func)
    fn.argtypes = args
    fn.restype = result
    return fn


create_desktop = api(USER, "CreateDesktopW", w.HANDLE, w.LPCWSTR, w.LPCWSTR, c.c_void_p,
                     w.DWORD, w.DWORD, c.c_void_p)
open_input = api(USER, "OpenInputDesktop", w.HANDLE, w.DWORD, w.BOOL, w.DWORD)
info = api(USER, "GetUserObjectInformationW", w.BOOL, w.HANDLE, c.c_int, c.c_void_p,
           w.DWORD, c.POINTER(w.DWORD))
close_desktop = api(USER, "CloseDesktop", w.BOOL, w.HANDLE)
enum_windows = api(USER, "EnumDesktopWindows", w.BOOL, w.HANDLE, ENUM, w.LPARAM)
dpi = api(USER, "GetDpiForWindow", w.UINT, w.HWND)
clip_seq = api(USER, "GetClipboardSequenceNumber", w.DWORD)
send = api(USER, "SendMessageTimeoutW", c.c_ssize_t, w.HWND, w.UINT, w.WPARAM, w.LPARAM,
           w.UINT, w.UINT, c.POINTER(c.c_size_t))
post = api(USER, "PostMessageW", w.BOOL, w.HWND, w.UINT, w.WPARAM, w.LPARAM)
print_window = api(USER, "PrintWindow", w.BOOL, w.HWND, w.HDC, w.UINT)
create_dib = api(GDI, "CreateDIBSection", w.HBITMAP, w.HDC, c.c_void_p, w.UINT,
                 c.POINTER(c.c_void_p), w.HANDLE, w.DWORD)


def checked(value):
    if not value:
        raise c.WinError(c.get_last_error())
    return value


def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def isolation_state():
    desktop = checked(open_input(0, False, 1))
    try:
        buf, size = c.create_unicode_buffer(256), w.DWORD()
        checked(info(desktop, 2, buf, c.sizeof(buf), c.byref(size)))
        require(buf.value, "unknown input desktop")
        return {"input": buf.value, "clipboard_sequence": checked(clip_seq())}
    finally:
        checked(close_desktop(desktop))


def configure_job(job):
    limits = jobs.QueryInformationJobObject(job, 9)
    flags = jobs.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | jobs.JOB_OBJECT_LIMIT_ACTIVE_PROCESS
    limits["BasicLimitInformation"].update(LimitFlags=flags, ActiveProcessLimit=1)
    jobs.SetInformationJobObject(job, 9, limits)
    jobs.SetInformationJobObject(job, 4, {"UIRestrictionsClass": 0xFF})
    basic = jobs.QueryInformationJobObject(job, 9)["BasicLimitInformation"]
    require(basic["LimitFlags"] & flags == flags and basic["ActiveProcessLimit"] == 1,
            "missing Job process limits")
    ui = jobs.QueryInformationJobObject(job, 4)["UIRestrictionsClass"]
    require(ui & 0xFF == 0xFF, "missing UI limits including read/write clipboard bans")
    return ui


class Session:
    def __init__(self, stack: ExitStack, report, before):
        self.report, self.before = report, before
        self.name = "AuxGate-" + uuid.uuid4().hex
        self.desktop = checked(create_desktop(self.name, None, None, 0, 0x10000000, None))
        stack.callback(lambda: checked(close_desktop(self.desktop)))
        require(self.name != before["input"] and isolation_state() == before, "desktop changed")
        self.job = jobs.CreateJobObject(None, "Job-" + self.name)
        stack.callback(self.job.Close)
        report.update(desktop=self.name, ui_mask=configure_job(self.job))
        self.stack = stack

    def launch(self, folder, args, env, default_image, *, lang="zh", theme="clay", mode="light"):
        exe = str(folder / "CoopTools_GpuiShell.exe")
        home = folder / "home"
        for name in ("Desktop", "Documents", "Downloads", "roaming", "local"):
            (home / name).mkdir(parents=True)
        for flag in ("pure_offline.flag", "search-fixture.flag"):
            require((folder / "data" / flag).is_file(), "missing safety flag")
        # Do not inherit host pipe, tracing, profile or library search overrides.
        system = os.environ["SystemRoot"]
        env.update(SystemRoot=system, WINDIR=system, PATH=system + r"\System32",
                   USERPROFILE=str(home), HOME=str(home), APPDATA=str(home / "roaming"),
                   LOCALAPPDATA=str(home / "local"), COOP_GPUI_PANIC_TRACE="1",
                   COOP_QUICKLOOK_PATH=str(default_image))
        cli = [exe, *args, "--portable-dir", str(folder), "--data-dir", str(folder / "data"),
               "--lang", lang, "--theme", theme, "--mode", mode, "--route", "home"]
        si = win32process.STARTUPINFO()
        si.lpDesktop = "WinSta0\\" + self.name
        launch_start = datetime.now(timezone.utc)
        self.proc, thread, self.pid, _ = win32process.CreateProcess(
            exe, subprocess.list2cmdline(cli), None, None, False,
            win32process.CREATE_SUSPENDED, env, str(folder), si)
        self.stack.callback(self.proc.Close)
        self.stack.callback(thread.Close)
        self.report["pid"] = self.pid
        try:
            jobs.AssignProcessToJobObject(self.job, self.proc)
        except BaseException:
            win32process.TerminateProcess(self.proc, 1)
            win32event.WaitForSingleObject(self.proc, 3000)
            raise
        self.stack.callback(self.drain)
        require(jobs.IsProcessInJob(self.proc, self.job), "child outside Job")
        self.created = win32process.GetProcessTimes(self.proc)["CreationTime"]
        require(launch_start.timestamp() - .1 <= self.created.timestamp() <= datetime.now(timezone.utc).timestamp() + .1,
                "creation time outside launch interval")
        self.report["created"] = self.created.isoformat()
        self.timer = threading.Timer(45, self.timeout)
        self.timer.daemon = True
        self.timer.start()
        self.stack.callback(self.stop_timer)
        require(win32process.ResumeThread(thread) == 1, "failed to resume sandbox")

    def timeout(self):
        self.report["watchdog"] = True
        jobs.TerminateJobObject(self.job, 124)

    def stop_timer(self):
        self.timer.cancel()
        self.timer.join()
        require(not self.report.get("watchdog"), "session timeout")

    def active(self):
        return jobs.QueryInformationJobObject(self.job, 1)["ActiveProcesses"]

    def drain(self):
        # A crashing shell may destroy its HWNDs just before the process signals.
        # Give it time to publish the real exit code before forced cleanup.
        if self.active():
            win32event.WaitForSingleObject(self.proc, 1000)
        count = self.active()
        self.report["active_before_cleanup"] = count
        if count:
            jobs.TerminateJobObject(self.job, 125)
        end = time.monotonic() + 3
        while self.active() and time.monotonic() < end:
            time.sleep(.01)
        self.report["active_after_cleanup"] = self.active()
        self.report["total_processes"] = jobs.QueryInformationJobObject(self.job, 1)["TotalProcesses"]
        require(self.report["total_processes"] == 1, "unexpected child process")
        self.report["exit"] = f"0x{win32process.GetExitCodeProcess(self.proc) & 0xffffffff:08x}"
        require(not self.report["active_after_cleanup"], "Job did not drain")
        require(not count, "Job still active at cleanup")

    def check(self):
        if isolation_state() != self.before:
            self.report["isolation_changed"] = True
            raise RuntimeError("desktop or clipboard changed")
        require(jobs.IsProcessInJob(self.proc, self.job) and self.active() == 1 and
                win32process.GetProcessTimes(self.proc)["CreationTime"] == self.created,
                "lost Job membership or process identity")
        require(win32event.WaitForSingleObject(self.proc, 0) == 258, "unexpected GPUI exit")

    def quit(self, events):
        self.check()
        events.send("quit")
        require(win32event.WaitForSingleObject(self.proc, 5000) == 0, "quit timeout")
        require(win32process.GetExitCodeProcess(self.proc) == 0, "bad GPUI exit code")

    def windows(self):
        # Do no Python window inspection inside a ctypes callback (exceptions get lost).
        handles = []

        @ENUM
        def visit(hwnd, _):
            handles.append(hwnd)
            return True

        # A newly created desktop with no windows returns FALSE and ERROR_SUCCESS.
        c.set_last_error(0)
        if not enum_windows(self.desktop, visit, 0) and (handles or c.get_last_error()):
            raise c.WinError(c.get_last_error())
        result = {}
        for hwnd in handles:
            if win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid and win32gui.IsWindowVisible(hwnd):
                title = win32gui.GetWindowText(hwnd)
                if not title:
                    kind = win32gui.GetClassName(hwnd)
                    require(kind in {"UAC_InputIndicatorOverlayWnd", "UAC Input Indicator"},
                            f"unexpected untitled window: {kind}")
                    self.report.setdefault("untitled", {})[hwnd] = {
                        "class": kind, "rect": win32gui.GetClientRect(hwnd)}
                    continue
                require(title not in result, f"duplicate window {title!r}")
                result[title] = hwnd
        return result

    def own(self, hwnd):
        self.check()
        require(hwnd in self.windows().values(), "lost target HWND")


def type_query(session, hwnd, text, pump):
    require(text in ("alpha", "beta"), "unexpected query")
    session.own(hwnd)
    checked(send(hwnd, 7, 0, 0, 2, 2000, None))  # WM_SETFOCUS
    # GPUI's focused InputState consumes WM_CHAR. Posting printable keydowns
    # as well risks TranslateMessage inserting each character twice.
    for letter in text:
        session.own(hwnd)
        lp = 1 | (USER.MapVirtualKeyW(ord(letter.upper()), 0) << 16)
        session.report.setdefault("keys", []).append([time.perf_counter_ns(), hwnd, letter])
        checked(post(hwnd, 0x102, ord(letter), lp))
        pump(.04)


def press(session, hwnd, key, count=1):
    # Result clicks and PressEnter both execute OpenFile via the shell.
    # Only navigation followed by Space requests an in-process QuickLook.
    vk = {"down": 40, "space": 32, "escape": 27}[key]
    require(count == 1 or (key == "space" and count == 2), "invalid repeat")
    lp = 1 | (USER.MapVirtualKeyW(vk, 0) << 16)
    if key == "down":
        lp |= 1 << 24
    for _ in range(count):
        session.own(hwnd)
        session.report.setdefault("keys", []).append([time.perf_counter_ns(), hwnd, key])
        checked(post(hwnd, 0x100, vk, lp))
        checked(post(hwnd, 0x101, vk, lp | 0xC0000000))


def capture(session, hwnd):
    session.own(hwnd)
    _, _, width, height = win32gui.GetClientRect(hwnd)
    require(0 < width <= 8192 and 0 < height <= 8192, "invalid preview dimensions")
    with ExitStack() as cleanup:
        dc = checked(win32gui.GetDC(hwnd))
        cleanup.callback(win32gui.ReleaseDC, hwnd, dc)
        mem = checked(win32gui.CreateCompatibleDC(dc))
        cleanup.callback(win32gui.DeleteDC, mem)
        # BITMAPINFOHEADER: top-down, 32-bit BGRX, uncompressed.
        header = (w.LONG * 10)(40, width, -height, (32 << 16) | 1)
        bits = c.c_void_p()
        bitmap = checked(create_dib(mem, header, 0, c.byref(bits), None, 0))
        cleanup.callback(win32gui.DeleteObject, bitmap)
        old = win32gui.SelectObject(mem, bitmap)
        cleanup.callback(win32gui.SelectObject, mem, old)
        checked(print_window(hwnd, mem, 3))
        pixels = c.string_at(checked(bits.value), width * height * 4)
        return Image.frombytes("RGB", (width, height), pixels, "raw", "BGRX")
