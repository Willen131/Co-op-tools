# Purpose: capture real, release-bound UI frames on isolated Windows desktops.
# Entry: py -3 -B scripts/capture_opus_review_pack.py [--group 1 ...] [--dpi 96|120]
# Scope: private desktop HWNDs or audited WU02 fixtures, never the user's screen.
# Thread: serial controller, supervised desktop and isolated child jobs.
# Ownership: .build/opus_aesthetic_review for review, .build/opus_runs for evidence.
# Failure: retain verified frames, list gaps separately, return nonzero for incomplete groups.
from __future__ import annotations

import argparse
from contextlib import ExitStack, contextmanager
import ctypes
import json
import os
import re
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import time
import uuid

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / ".build"
PACK = BUILD / "opus_aesthetic_review"
RUNS = BUILD / "opus_runs"
sys.path[:0] = [str(ROOT / "scripts")] + [str(ROOT / "tests" / name) for name in
                ("auxiliary_windows", "stability_soak", "ux_capture")]
from PIL import Image, ImageChops, ImageStat
import win32file
import win32pipe
import win32event
import win32gui
import win32job
import win32process

import release_build
from pipes import Endpoint, write
import sandbox
import verify as v
from visual import ROUTES, nav_center
from session import NATIVE as CLASSES, theme_pixels
import win
from fixtures import THEMES, digest, fixture, safe
import numpy as np

LABELS = dict(zip(ROUTES, ("首页", "截屏与贴图", "全盘秒搜", "识字与翻译", "剪贴与输入", "分屏与手势", "设置")))
APPEARANCE = dict(zip(THEMES, ("陶土浅色", "陶土深色", "原生蓝浅色", "原生蓝深色")))
MODALS = {"palette": "命令面板", "query": "命令面板 · 搜索", "calculate": "命令面板 · 算式",
          "shortcuts": "快捷键总表", "guide": "新手导览", "modules": "全部 32 项模块",
          "workspaces": "工作区 1–9"}
AUX = dict(search="全局秒搜", quicklook="空格极速预览", tray="托盘快捷菜单", clipboard="剪贴板时间轴",
           phrases="剪贴板时间轴", ocr="识字工作台", translator="多引擎并发翻译",
           todo="原生待办", superpanel="超级面板")
NATIVE = {"viewer": "看图器 · 顶底栏", "f1": "区域截屏 · 放大镜", "f1-hover": "截屏 · 选区与标注栏",
          "f1-secondary": "截屏 · 颜色与粗细", "f3-toolbar": "贴图 · 右上角操作栏",
          "scroll": "滚动长截图", "recorder": "录屏控制条", "keycast": "演示 · 按键回显",
          "region": "识字 · 屏幕框选", "picker": "屏幕取色", "inspector": "进程检查器",
          "lock": "文件占用解锁", "ribbon": "文件对话框快跳条", "snap": "磁吸分屏预览",
          "toast": "全局提示", "confirm": "确认弹窗"}


def inventory():
    pages = {}
    for theme in THEMES:
        for route in ("home", "settings"):
            pages[f"{theme}-{route}"] = LABELS[route] + " · " + APPEARANCE[theme]
    for route in ROUTES[1:-1]:
        pages[route] = LABELS[route]
        pages[route + "-tab"] = LABELS[route] + " · 切换子标签"
    return {1: pages, 2: MODALS, 3: {**AUX, "phrases": "剪贴板 · 短语"}, 4: NATIVE}


def difference(a, b, box=None):
    if box:
        a, b = a.crop(box), b.crop(box)
    delta = ImageChops.difference(a, b).convert("L")
    return sum(delta.histogram()[10:])


def write_json(path, value):
    temp = path.with_name(uuid.uuid4().hex + ".tmp")
    temp.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")
    temp.replace(path)


class ReviewPipes(v.Pipes):
    """Supply private example data through the shell's normal reply protocols."""
    def __init__(self, stack, files, report):
        super().__init__(stack, files, report)
        self.stack = stack
        self.pending = []
        self.delivered = set()

    def poll(self, pid):
        self.pid = pid
        super().poll(pid)
        for endpoint, op, body in self.pending.copy():
            if endpoint.connect(pid):
                write(endpoint.handle, body)
                self.pending.remove((endpoint, op, body))
                self.delivered.add(op)

    def ack(self, frame):
        ack = super().ack(frame)
        _, _, op, tool, _, _, _ = struct.unpack_from("<4sHHHHII", frame)
        if op != 1 or tool not in (20, 21, 28) or frame[20:21] != b"{":
            return ack
        req = json.loads(frame[20:])
        action = req.get("op")
        if action not in ("page", "rules", "stats", "todo_list"):
            return ack
        if tool in (20, 21):
            token = req["request"]
            v.require(re.fullmatch("[0-9a-fA-F]{32}", token), "invalid clipboard request")
            if action == "page":
                items = [dict(id=i, kind="text", preview=text, pinned=i == 1)
                         for i, text in enumerate(("季度产品汇报", "请确认演示时间和会议地点。", "设计评审记录"), 1)]
                data = dict(items=items, next=0, queue=[])
            else:
                data = dict(items=[dict(id="demo", trigger=";meet", label="会议提醒",
                                        replacement="请提前五分钟进入会议。")], macros=[])
            endpoint = Endpoint(self.stack, r"\\.\pipe\CoopTools.Clipboard.v1." + token)
            body = json.dumps(data, ensure_ascii=False).encode()
            self.pending.append((endpoint, action, struct.pack("<I", len(body)) + body))
        else:
            token = req["reply"]
            v.require(re.fullmatch("[a-zA-Z0-9]{1,48}", token), "invalid task reply ID")
            tasks = [dict(id=str(i), title=title, important=i == 1, in_my_day=True)
                     for i, title in enumerate(("整理季度汇报", "核对演示文稿", "发送会议纪要"), 1)]
            data = dict(ok=True, portable=True, view=req.get("view", ""), tasks=tasks,
                        total=3, tasks_total=3, tasks_open=3,
                        smart_counts=dict(my_day=3, all_active=3, important=1))
            body = json.dumps(data, ensure_ascii=False).encode()
            handle = win32file.CreateFile(r"\\.\pipe\CoopTools.Todo.Reply." + token,
                                          0xc0000000, 0, None, 3, 0x110000, None)
            try:
                v.require(win32pipe.GetNamedPipeServerProcessId(handle) == self.pid, "foreign task pipe")
                write(handle, struct.pack("<I", len(body)) + body)
                self.delivered.add(action)
            finally:
                handle.Close()
        return ack


class HiddenHost(v.Session):
    # Native tool HWNDs often have no text; identify them by class and
    # process on the private desktop, never by global window enumeration.
    def handles(self, visible):
        self.check()
        handles = []
        @sandbox.ENUM
        def visit(hwnd, _):
            handles.append(hwnd)
            return True
        ctypes.set_last_error(0)
        if not sandbox.enum_windows(self.desktop, visit, 0) and ctypes.get_last_error():
            raise ctypes.WinError(ctypes.get_last_error())
        return [h for h in handles if win32process.GetWindowThreadProcessId(h)[1] == self.pid
                and (not visible or win32gui.IsWindowVisible(h))]

    def find(self, key, visible=True, timeout=2):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            found = [h for h in self.handles(visible) if win32gui.GetClassName(h) == CLASSES[key]]
            if found:
                v.require(len(found) == 1, "ambiguous " + key)
                return found[0]
            time.sleep(.02)
        raise TimeoutError("missing native tool " + key)

    def own(self, hwnd):
        v.require(hwnd in self.handles(True), "lost private native window")

    def post(self, hwnd, msg, wp=0, lp=0, visible=True):
        v.require(hwnd in self.handles(visible), "lost message target")
        v.checked(sandbox.post(hwnd, msg, wp, lp))

    def summon(self, tool, payload):
        self.check()
        pipe = r"\\.\pipe\CoopTools.Kernel.v1"
        win32pipe.WaitNamedPipe(pipe, 2500)
        handle = win32file.CreateFile(pipe, 0xc0000000, 0, None, 3, 0x110000, None)
        try:
            v.require(win32pipe.GetNamedPipeServerProcessId(handle) == self.pid, "foreign kernel")
            self.check()
            seq = time.monotonic_ns() & 0xffffffff
            data = payload.encode()
            header = struct.Struct("<4sHHHHII")
            packet = header.pack(b"COOP", 1, 1, tool, 0, seq, len(data)) + data
            v.require(win32file.WriteFile(handle, packet) == (0, len(packet)), "kernel write")
            end = time.monotonic() + 4
            while win32pipe.PeekNamedPipe(handle, 0)[1] < header.size:
                self.check()
                v.require(time.monotonic() < end, "kernel timeout")
                time.sleep(.01)
            ack = win32file.ReadFile(handle, header.size)[1]
            v.require(ack == header.pack(b"COOP", 1, 32768, 0, 0, seq, 0),
                      f"kernel declined tool {tool}")
        finally:
            handle.Close()


class Review:
    def __init__(self, groups, expected_dpi):
        self.groups, self.dpi = groups, expected_dpi
        self.source, baseline, _ = release_build.verify(ROOT)
        self.verified = v.validate(self.source, ROOT / release_build.BASELINE)
        self.release = baseline.sha256
        self.root = RUNS / uuid.uuid4().hex
        for folder in (PACK, RUNS, self.root):
            folder.mkdir(exist_ok=True)
            v.inspect_path(folder, True)
        self.before = v.isolation_state()
        self.index = RUNS / "index.json"
        self.records = {}
        archive = self.root / "superseded"
        if self.index.exists():
            prior = json.loads(safe(self.index).read_text(encoding="utf-8"))
            for name, record in prior["frames"].items():
                path = PACK / name
                if path.parent != PACK or not path.is_file() or digest(path) != record["sha256"]:
                    continue
                if prior["release"] != self.release or (int(name[0]) in groups and record["dpi"] == self.dpi):
                    # Archive only prior, hash-matched outputs owned by this script.
                    v.inspect_path(path, False)
                    archive.mkdir(exist_ok=True)
                    v.inspect_path(archive, True)
                    path.replace(archive/name)
                else:
                    self.records[name] = record
        self.expected = {(g, key): desc for g, rows in inventory().items() if g in groups
                         for key, desc in rows.items()}
        self.found = set()
        self.errors = {}
        self.flush()
        print(self.root, flush=True)

    def save(self, group, key, image, dpi):
        v.require(dpi in (96, 120) and dpi == self.dpi, f"unexpected actual DPI {dpi}")
        v.require(min(image.size) >= 16 and max(ImageStat.Stat(image).stddev) > 5, f"blank {key}")
        name = f"{group}-{key}-{dpi * 100 // 96}.png"
        description = self.expected[group, key]
        temp = self.root / name
        image.save(temp, format="PNG")
        checksum = digest(temp)
        v.require(not any(r["sha256"] == checksum and n != name for n, r in self.records.items()),
                  f"duplicate frame {name}")
        v.require(not os.path.lexists(PACK / name), "untracked existing screenshot "+name)
        temp.replace(PACK / name)
        self.records[name] = dict(description=description, sha256=checksum, dpi=dpi)
        self.found.add((group, key))
        self.flush()
        print(name, flush=True)

    def flush(self):
        write_json(self.index, dict(release=self.release, frames=self.records))
        manifest = self.root / "MANIFEST.md"
        manifest.write_text("| PNG | 界面与场景 |\n|---|---|\n" + "".join(
            f"| {name} | {r['description']} |\n" for name, r in sorted(self.records.items())),
            encoding="utf-8")
        manifest.replace(PACK / "MANIFEST.md")
        missing = [f"{g}-{key}" for g, key in self.expected if (g, key) not in self.found]
        write_json(self.root / "status.json", dict(release=self.release, dpi=self.dpi, missing=missing,
                                                   errors=self.errors))
        return missing

    @contextmanager
    def shell(self, theme="clay-light"):
        folder = self.root / uuid.uuid4().hex
        env = v.prepare(self.source, folder, self.verified)
        files = v.fixtures(folder)
        with ExitStack() as stack:
            report = {}
            app = v.Session(stack, report, self.before)
            pipes = ReviewPipes(stack, files, report)
            env.update(pipes.env)
            palette, mode = theme.split("-")
            app.launch(folder, pipes.args, env, files["alpha"], theme=palette, mode=mode)
            scene = v.Scenario(app, pipes, folder, report)
            scene.wait(lambda w: v.HOME in w and pipes.event.connected, "home startup", 15)
            try:
                scene.pump(.65)
                yield scene, scene.seen[v.HOME]
            finally:
                app.quit(pipes)
        v.require(report["exit"] == "0x00000000" and not report["active_after_cleanup"], "dirty exit")
        # Keep the evidence and fixtures. Retire only the known, unchanged
        # shell copy after its private job has drained.
        exe = folder / v.SHELL
        v.require(v.fingerprint(exe) == self.verified[v.SHELL], "staged shell changed")
        exe.unlink()

    @staticmethod
    def click(scene, hwnd, x, y, delay=.52):
        scale = v.checked(v.dpi(hwnd)) / 96
        _, _, width, height = win32gui.GetClientRect(hwnd)
        x, y = round(x * scale), round(y * scale)
        v.require(0 < x < width and 0 < y < height, "click outside owned client")
        point = x | (y << 16)
        for msg, button in ((0x200, 0), (0x201, 1), (0x202, 0)):
            scene.app.own(hwnd)
            v.checked(sandbox.post(hwnd, msg, button, point))
            scene.pump(.05)
        # The active row paints tile while hovered. Park on titlebar chrome
        # before validating the resting neutral background.
        scene.app.own(hwnd)
        v.checked(sandbox.post(hwnd, 0x200, 0, 150 | (22 << 16)))
        scene.pump(delay)

    def pages(self, theme):
        with self.shell(theme) as (scene, hwnd):
            dpi = v.checked(v.dpi(hwnd))
            def page(key, route):
                frame = v.capture(scene.app, hwnd)
                actual = theme_pixels(np.asarray(frame)[:, :, ::-1], theme, dpi, route=route)
                v.require(actual["matches"], "wrong navigation marker at " + key)
                self.save(1, key, frame, dpi)
                return frame
            page(theme + "-home", "home")
            self.click(scene, hwnd, 88, nav_center(6))
            page(theme + "-settings", "settings")

    def details(self, route):
        with self.shell() as (scene, hwnd):
            dpi = v.checked(v.dpi(hwnd))
            self.click(scene, hwnd, 88, nav_center(ROUTES.index(route)))
            frame = v.capture(scene.app, hwnd)
            check = theme_pixels(np.asarray(frame)[:, :, ::-1], "clay-light", dpi, route=route)
            v.require(check["matches"], "wrong module")
            self.save(1, route, frame, dpi)
            self.click(scene, hwnd, 392, 185)
            changed = v.capture(scene.app, hwnd)
            box = (round(288*dpi/96), round(220*dpi/96), changed.width, changed.height)
            v.require(difference(frame, changed, box) > 300, "subtab content unchanged")
            self.save(1, route + "-tab", changed, dpi)

    def modal(self, key):
        with self.shell() as (scene, hwnd):
            dpi = v.checked(v.dpi(hwnd))
            before = v.capture(scene.app, hwnd)
            width = before.width * 96 / dpi
            point = {"shortcuts": (width-182, 96), "guide": (width-84, 96),
                     "modules": (100, before.height*96/dpi-42)}.get(key, (width/2+55, 24))
            self.click(scene, hwnd, *point)
            frame = v.capture(scene.app, hwnd)
            v.require(difference(before, frame) > before.width*before.height*.3, "modal not visible")
            query = {"query": "截图", "calculate": "12+34", "workspaces": "workspaces"}.get(key)
            if query:
                for ch in query:
                    scene.app.own(hwnd)
                    v.checked(sandbox.post(hwnd, 0x102, ord(ch), 1))
                    scene.pump(.04)
                scene.pump(.4)
                typed = v.capture(scene.app, hwnd)
                v.require(difference(frame, typed) > 150, "query had no effect")
                frame = typed
                if key == "workspaces":
                    for msg, lp in ((0x100, 1), (0x101, 0xc0000001)):
                        scene.app.own(hwnd)
                        v.checked(sandbox.post(hwnd, msg, 13, lp))
                    scene.pump(.55)
                    frame = v.capture(scene.app, hwnd)
                    v.require(difference(typed, frame) > 1500 and difference(before, frame) >
                              before.width*before.height*.3, "workspace panel not visible")
            self.save(2, key, frame, dpi)

    def auxiliary(self, key):
        with self.shell() as (scene, _):
            title = v.HOME + " · " + AUX[key]
            scene.show(key, title)
            hwnd = scene.seen[title]
            required = {"clipboard": {"page"}, "phrases": {"rules"}, "todo": {"todo_list", "stats"}}
            if key in required:
                scene.wait(lambda _: required[key] <= scene.pipes.delivered, "missing fixture response")
            if key == "search":
                v.type_query(scene.app, hwnd, "alpha", scene.pump)
                scene.wait(lambda _: any(r.get("query") == "alpha" and r.get("results")
                                         for r in scene.pipes.requests), "file query")
            scene.pump(.55)
            frame = v.capture(scene.app, hwnd)
            dpi = v.checked(v.dpi(hwnd))
            if key == "quicklook":
                v.require(v.identify(frame, dpi/96) == "alpha", "missing preview image")
            self.save(3, key, frame, dpi)

    @contextmanager
    def native_app(self, name, args, session_type=v.Session):
        folder = self.root / name
        env = v.prepare(self.source, folder, self.verified)
        data = folder / "data"
        data.mkdir()
        for flag in ("pure_offline.flag", "search-fixture.flag", "destroy_ui.flag"):
            (data/flag).write_bytes(b"1")
        (data/"search-fixtures").mkdir()
        (data/"appearance.txt").write_text("clay light zh\n", encoding="ascii")
        fixture("table").save(folder / "report.png")
        exe = folder / name
        shutil.copyfile(self.source / name, exe)
        v.require(v.fingerprint(exe) == self.verified[name], "viewer copy changed")
        system = os.environ["SystemRoot"]
        env.update(SystemRoot=system, WINDIR=system, PATH=system + r"\System32",
                   USERPROFILE=str(folder), HOME=str(folder), APPDATA=str(folder),
                   LOCALAPPDATA=str(folder))
        with ExitStack() as stack:
            app = session_type(stack, {}, self.before)
            si = win32process.STARTUPINFO()
            si.lpDesktop = "WinSta0\\" + app.name
            args = subprocess.list2cmdline([str(exe), *args])
            app.proc, thread, app.pid, _ = win32process.CreateProcess(
                str(exe), args, None, None, False, win32process.CREATE_SUSPENDED, env, str(folder), si)
            stack.callback(app.proc.Close)
            stack.callback(thread.Close)
            try:
                win32job.AssignProcessToJobObject(app.job, app.proc)
            except BaseException:
                win32process.TerminateProcess(app.proc, 1)
                raise
            stack.callback(app.drain)
            app.created = win32process.GetProcessTimes(app.proc)["CreationTime"]
            v.require(win32process.ResumeThread(thread) == 1, "resume native app")
            yield app, folder

    def viewer(self):
        with self.native_app("CoopTools_PhotoViewer.exe", ["report.png", "--windowed"]) as (app, _):
            end = time.monotonic() + 8
            while time.monotonic() < end:
                app.check()
                hwnd = next((h for h in app.windows().values() if
                             win32gui.GetClassName(h) == "CoopTools.PhotoViewer.Wnd"), None)
                if hwnd:
                    break
                time.sleep(.025)
            v.require(hwnd, "viewer not visible")
            time.sleep(.55)
            app.own(hwnd)
            v.checked(sandbox.post(hwnd, 0x200, 0, 200 | (140 << 16)))
            time.sleep(.25)
            frame = v.capture(app, hwnd)
            dpi = v.checked(v.dpi(hwnd))
            app.own(hwnd)
            v.checked(sandbox.post(hwnd, 16, 0, 0))
            v.require(win32event.WaitForSingleObject(app.proc, 5000) == 0 and
                      win32process.GetExitCodeProcess(app.proc) == 0, "viewer exit")
            self.save(4, "viewer", frame, dpi)

    def background_huds(self):
        # The production singleton will exit rather than signal a running
        # instance on --tray. Never send IPC until PID and Job are verified.
        with self.native_app("CoopTools.exe", ["--tray"], HiddenHost) as (app, folder):
            host = app.find("host", visible=False, timeout=10)
            try:
                app.summon(14, "show")
                self.hud(app, "recorder")
                with socket.socket() as listener:
                    listener.bind(("127.0.0.1", 0))
                    listener.listen(1)
                    port = listener.getsockname()[1]
                    v.require({row[3] for row in win.endpoints(port=port)} == {os.getpid()},
                              "shared port, refusing inspector")
                    app.summon(30, f":port {port}")
                    self.hud(app, "inspector", delay=.65)
                app.summon(10, "file " + str(folder / "report.png"))
                pin = app.find("f3")
                app.post(pin, 0xa0, 2, 0)  # WM_NCMOUSEMOVE, HTCAPTION
                self.hud(app, "f3-toolbar", "toolbar", .15, close=False)
                app.post(pin, 16)
                app.summon(17, "show")
                self.hud(app, "toast", delay=.12, close=False)
                # Keycast suppresses keys if foreground privacy cannot be
                # established. Only the supervised input desktop can test it.
                app.summon(17, "hide")
                app.summon(12, "region")
                hwnd = app.find("region")
                _, _, width, height = win32gui.GetClientRect(hwnd)
                app.post(hwnd, 0x201, 1, width//4 | ((height//4)<<16))
                app.post(hwnd, 0x200, 1, 3*width//4 | ((3*height//5)<<16))
                self.hud(app, "region")
                lock = folder / "data/review-document.tmp"
                handle = win32file.CreateFile(str(lock), 0xc0000000, 0, None, 1, 0x80, None)
                try:
                    v.require(int(handle) != -1, "fixture lock")
                    app.summon(27, "scan " + str(lock))
                    # The unlock prompt requires foreground ownership. Its
                    # supervised path clicks Cancel and checks the modal owner.
                    self.hud(app, "lock", delay=1.3)
                finally:
                    handle.Close()
            finally:
                app.post(host, 16, visible=False)
                v.require(win32event.WaitForSingleObject(app.proc, 6000) == 0 and
                          win32process.GetExitCodeProcess(app.proc) == 0, "host exit")

    def hud(self, app, key, window_key=None, delay=.45, close=True):
        hwnd = None
        try:
            hwnd = app.find(window_key or key)
            time.sleep(delay)
            app.own(hwnd)
            policy = ctypes.c_uint()
            affinity = sandbox.api(v.USER, "GetWindowDisplayAffinity", ctypes.c_int,
                                   ctypes.c_void_p, ctypes.c_void_p)
            v.require(affinity(hwnd, ctypes.byref(policy)) and policy.value == 0,
                      "protected or unknown window affinity")
            self.save(4, key, v.capture(app, hwnd), v.checked(v.dpi(hwnd)))
        except Exception as exc:
            self.errors[key] = f"{type(exc).__name__}: {exc}"
            print(key, self.errors[key], flush=True)
        finally:
            if hwnd and close and win32gui.IsWindowVisible(hwnd):
                app.post(hwnd, 16)
        return hwnd

    def native(self):
        # Use the existing clipboard receipt and private-input supervisor.
        # Never fall back to SendInput on Default if its preflight refuses.
        from picker_capture import audit_scene
        runner = BUILD / "wu02/native/desktop_runner.exe"
        if not runner.is_file():
            subprocess.run(["powershell.exe", "-NoProfile", "-File", str(ROOT/"scripts/run_ux_capture.ps1"),
                            "-SelfTest", "-Candidate", str(self.source), "-Baseline",
                            str(ROOT/release_build.BASELINE)], cwd=ROOT, check=True)
        v.inspect_path(runner, False)
        uid = str(uuid.uuid4())
        env = dict(os.environ, WU02_RUN=uid)
        cmd = [sys.executable, "-I", "-B", str(ROOT/"tests/ux_capture/capture.py"), "--prepare", "--review",
               "--candidate", str(self.source), "--baseline", str(ROOT/release_build.BASELINE)]
        subprocess.run(cmd, cwd=ROOT, env=env, check=True)
        code = subprocess.run([str(runner), "--run", "300", sys.executable],
                              cwd=runner.parent, env=env).returncode
        folder = BUILD / "wu02" / uid
        report = json.loads(safe(folder/"report.json").read_text(encoding="utf-8"))
        v.require(report["id"] == uid and report.get("review") is True, "wrong capture session")
        group = report["themes"].get("clay-light", {})
        v.require(group.get("cleanup"), f"supervised capture unavailable ({code})")
        for name, row in group["scenes"].items():
            if name not in NATIVE or row.get("timeout") or not row.get("file"):
                continue
            suffix = "-context" if name=="ribbon" else ""
            path = safe(folder / "clay-light" / (name + suffix + ".png"))
            v.require(digest(path) == row["file"+suffix]["sha256"], "native frame digest mismatch")
            if name == "picker":
                audit_scene(group, "clay-light", path.read_bytes())
            elif row.get("wda") != 0 or not row.get("content_seen"):
                continue
            with Image.open(path) as image:
                self.save(4, name, image.convert("RGB"), row["dpi"])
        v.require(code == 0, f"private capture reported gaps ({code})")

    def attempt(self, name, action, *args):
        try:
            action(*args)
        except Exception as exc:
            self.errors[name] = f"{type(exc).__name__}: {exc}"
            print(name, self.errors[name], flush=True)
        finally:
            self.flush()
        v.require(v.isolation_state() == self.before, "input desktop or clipboard changed")

    def run(self):
        if 1 in self.groups:
            for theme in THEMES:
                self.attempt(theme, self.pages, theme)
            for route in ROUTES[1:-1]:
                self.attempt(route, self.details, route)
        if 2 in self.groups:
            for modal in MODALS:
                self.attempt(modal, self.modal, modal)
        if 3 in self.groups:
            for key in AUX:
                self.attempt(key, self.auxiliary, key)
        if 4 in self.groups:
            self.attempt("viewer", self.viewer)
            # The private-input supervisor may advance the empty clipboard's
            # sequence. Its own receipt/restore checks own that transition.
            try:
                if v.USER.CountClipboardFormats() or v.USER.GetClipboardOwner():
                    self.background_huds()
                else:
                    self.native()
            except Exception as exc:
                self.errors["native"] = f"{type(exc).__name__}: {exc}"
                print(self.errors["native"], flush=True)
            v.require(v.isolation_state()["input"] == self.before["input"], "desktop not restored")
        v.require(release_build.verify(ROOT)[1].sha256 == self.release, "release changed")
        missing = self.flush()
        print("Missing", missing, flush=True)
        print(PACK / "MANIFEST.md")
        return 2 if missing or self.errors else 0


def main():
    parser = argparse.ArgumentParser(description="Capture production windows at actual monitor DPI.")
    parser.add_argument("--group", action="append", type=int, choices=range(1, 5))
    parser.add_argument("--dpi", type=int, choices=(96, 120), help="Require this real system DPI")
    args = parser.parse_args()
    v.inspect_path(BUILD, True)
    temp = BUILD / "tmp"
    temp.mkdir(exist_ok=True)
    v.inspect_path(temp, True)
    os.environ.update(TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp))
    v.checked(v.USER.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4)))
    dpi = v.checked(v.USER.GetDpiForSystem())
    v.require(dpi in (96, 120) and args.dpi in (None, dpi),
              f"Current DPI is {dpi}. No resizing or display setting changes allowed.")
    review = Review(set(args.group or range(1, 5)), dpi)
    return review.run()


if __name__ == "__main__":
    sys.exit(main())
