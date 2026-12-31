# Purpose: observe tool 12 in the verified host and production GPUI.
# Entry: py -3 -B tests/ocr_workbench/verify.py --hidden-build release
# Scope: new private desktop, no input injection, no desktop or clipboard capture.
# Ownership: separate portable copy and kill-on-close Job per session.
# Thread: controller polls only its own Job and renders only the workbench HWND.
# Failure: keep all observations; never retry a failed request silently.
import sys

sys.dont_write_bytecode = True

import argparse
from contextlib import ExitStack
import ctypes as c
import json
import os
from pathlib import Path
import subprocess
import time
import traceback
import uuid

import numpy as np
import win32event
import win32file
import pywintypes
import win32gui
import win32job as jobs
import win32process as proc

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT/'tests'/d) for d in ('stability_soak', 'ux_capture', 'auxiliary_windows')]
import win
from win import K, U, D, P, W, api, check, require, until
import fixtures as fx
import sandbox as sb

OUT = ROOT/'.build/ocr-ux'
TITLE = 'Co-op Tools · 识字工作台'
qpc = time.perf_counter_ns


def vacant(ours=None):
    class Entry(c.Structure):
        _fields_ = [('size', D), ('usage', D), ('pid', D), ('heap', P),
                    ('rest', D * 5), ('name', c.c_wchar * 260)]
    snap = api(K, 'CreateToolhelp32Snapshot', P, D, D)(2, 0)
    require(snap != P(-1).value, 'process snapshot failed')
    try:
        item = Entry(c.sizeof(Entry))
        check(api(K, 'Process32FirstW', D, P, P)(snap, c.byref(item)))
        while True:
            require(item.name.lower() != fx.HOST.lower() or item.pid == ours, 'foreign host')
            if not api(K, 'Process32NextW', D, P, P)(snap, c.byref(item)):
                require(c.get_last_error() == 18, 'partial process snapshot')
                break
    finally:
        win.close(snap)
    if ours is None:
        event = api(K, 'OpenEventW', P, D, D, W)(0x100000, 0, r'Local\CoopTools.Host.v1')
        if event:
            win.close(event)
            raise RuntimeError('host event occupied')
        require(c.get_last_error() == 2, 'host event check failed')
        require(not api(K, 'WaitNamedPipeW', D, W, D)(r'\\.\pipe\CoopTools.Kernel.v1', 1)
                and c.get_last_error() == 2, 'Kernel.v1 occupied')


def desktop_check(desktop):
    receiving = D()
    check(sb.info(desktop, 6, c.byref(receiving), 4, None))  # UOI_IO
    require(not receiving.value, 'test desktop received input')


def isolate(stack, log):
    name = 'OCR-' + uuid.uuid4().hex
    desk = check(sb.create_desktop(name, None, None, 0, 0x10000000, None))
    stack.callback(lambda: check(sb.close_desktop(desk)))
    require(win.desktop_name(desk) == name, 'desktop mismatch')
    desktop_check(desk)
    # Bind only the observer thread, never change the input desktop.
    tid = api(K, 'GetCurrentThreadId', D)()
    old = check(api(U, 'GetThreadDesktop', P, D)(tid))
    bind = api(U, 'SetThreadDesktop', D, P)
    check(bind(desk))
    stack.callback(lambda: check(bind(old)))
    job = jobs.CreateJobObject(None, 'Job-' + name)
    stack.callback(job.Close)
    win.job = int(job)
    flags = jobs.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | jobs.JOB_OBJECT_LIMIT_ACTIVE_PROCESS
    limits = jobs.QueryInformationJobObject(job, 9)
    limits['BasicLimitInformation'].update(LimitFlags=flags, ActiveProcessLimit=2)
    jobs.SetInformationJobObject(job, 9, limits)
    mask = jobs.JOB_OBJECT_UILIMIT_READCLIPBOARD | jobs.JOB_OBJECT_UILIMIT_WRITECLIPBOARD
    jobs.SetInformationJobObject(job, 4, {'UIRestrictionsClass': mask})
    basic = jobs.QueryInformationJobObject(job, 9)['BasicLimitInformation']
    require(basic['LimitFlags'] & flags == flags and basic['ActiveProcessLimit'] == 2 and
            jobs.QueryInformationJobObject(job, 4)['UIRestrictionsClass'] == mask, 'Job limits')
    log.update(desktop=name, input=False, job_flags=flags, clipboard_ban=mask)
    return desk, job


def guards(root, models):
    for name in ('portable.flag', 'data/pure_offline.flag', 'data/search-fixture.flag'):
        flag = fx.safe(root/name)
        require(flag.stat().st_nlink == 1 and flag.read_bytes() == b'1', 'missing guard')
    require(any(fx.safe(root/'data/search-fixtures').glob('*.txt')), 'empty fixture')
    if models:
        hashes = {name: sha.lower() for sha, name in (s.split() for s in
                  fx.model_index(ROOT).read_text(encoding='utf-8-sig').splitlines())}
        require(len(hashes) == 8 and hashes == {p.name: fx.digest(p) for p in
                (root/'models').glob('*.onnx')}, 'wrong models')
        return hashes
    require(not any((d/n).exists() for d in (root, root.parent)
                    for n in ('models', 'ocr-models', '.build/ocr-models', 'data/ocr/models')),
            'fallback has models')
    return {}


def stage(source, rows, output, theme, models):
    root = fx.prepare(source, rows, output, theme)
    if not models:
        # Keep verified originals outside all seven model search paths.
        (root/'models').rename(root.parent/'unused-onnx')
    fx.validate(root, rows)
    return root


class Trial:
    def __init__(self, stack, root, log):
        self.stack, self.root, self.log = stack, root, log
        self.desktop, self.job = isolate(stack, log)
        self.procs = {}
        self.host = self.pid = None

    def remember(self, pid, exe):
        handle = win.owned_process(pid, self.root/exe)
        self.procs[pid] = handle
        self.log[exe] = dict(pid=pid, creation=win.verify_child(handle, pid))
        return pid

    def verify(self):
        desktop_check(self.desktop)
        for pid, h in self.procs.items():
            key = fx.HOST if pid == self.host else fx.SHELL
            require(win.wait(h, 0) == 258 and win.verify_child(h, pid) == self.log[key]['creation'],
                    'process exited or changed')
        require(set(self.procs) == win.job_pids(), 'unexpected Job membership')

    def start(self):
        home = self.root/'profile'
        for sub in ('Local', 'Roaming', 'Public', 'ProgramData', 'Desktop', 'Documents', 'Downloads'):
            (home/sub).mkdir(parents=True)
        sysroot = os.environ['SystemRoot']
        env = dict(SystemRoot=sysroot, WINDIR=sysroot, PATH=sysroot+r'\System32;'+sysroot,
                   HOME=str(home), USERPROFILE=str(home), APPDATA=str(home/'Roaming'),
                   LOCALAPPDATA=str(home/'Local'), PUBLIC=str(home/'Public'),
                   PROGRAMDATA=str(home/'ProgramData'), ALLUSERSPROFILE=str(home/'ProgramData'),
                   TEMP=str(ROOT/'.build/tmp'), TMP=str(ROOT/'.build/tmp'), COOP_GPUI_STARTUP_TRACE='1')
        si = proc.STARTUPINFO()
        si.lpDesktop = 'WinSta0\\' + self.log['desktop']
        exe = str(self.root/fx.HOST)
        vacant()
        desktop_check(self.desktop)
        self.log['start_ns'] = qpc()
        h, t, pid, _ = proc.CreateProcess(exe, subprocess.list2cmdline([exe, '--tray']),
                                         None, None, False, proc.CREATE_SUSPENDED, env, str(self.root), si)
        self.stack.callback(t.Close)
        self.stack.callback(h.Close)
        try:
            jobs.AssignProcessToJobObject(self.job, h)
        except BaseException:
            proc.TerminateProcess(h, 125)
            win32event.WaitForSingleObject(h, 3000)
            raise
        self.stack.callback(self.cleanup)
        self.host = self.remember(pid, fx.HOST)
        vacant(pid)
        require(proc.ResumeThread(t) == 1, 'host resume')
        child = until(lambda: win.job_pids() - {pid}, 'GPUI spawn', 12)
        self.pid = self.remember(child.pop(), fx.SHELL)
        require(self.log[fx.SHELL]['creation'] >= self.log[fx.HOST]['creation'], 'stale GPUI')
        self.control = until(lambda: self.window(False), 'host HWND', 8)
        self.verify()
        time.sleep(1.0)

    def window(self, gui=True):
        desktop_check(self.desktop)
        handles = []
        @sb.ENUM
        def collect(hwnd, _):
            handles.append(hwnd)
            return True
        c.set_last_error(0)
        if not sb.enum_windows(self.desktop, collect, 0) and c.get_last_error():
            raise c.WinError(c.get_last_error())
        target = self.pid if gui else self.host
        kind = 'Zed::Window' if gui else 'CoopTools.Host.v1'
        title = TITLE if gui else 'Co-op Tools'
        for h in handles:
            if win.pidof(h) != target:
                continue
            if win32gui.GetClassName(h) == kind and win32gui.GetWindowText(h) == title:
                if not gui or win.is_visible(h):
                    return h

    def own(self, hwnd):
        self.verify()
        require(self.window() == hwnd and not win.is_icon(hwnd) and win.pidof(hwnd) == self.pid,
                'lost workbench')
        require(sb.dpi(hwnd) == 120, 'expected 125% DPI')

    def cleanup(self):
        try:
            before = win.job_pids()
            self.log['before_cleanup'] = sorted(before)
            if before:
                jobs.TerminateJobObject(self.job, 125)
            until(lambda: not win.job_pids(), 'job drain', 5)
            self.log.update(active_after_cleanup=jobs.QueryInformationJobObject(self.job, 1)['ActiveProcesses'],
                            total=jobs.QueryInformationJobObject(self.job, 1)['TotalProcesses'],
                            exits={pid: api_exit(handle) for pid, handle in self.procs.items()}, end_ns=qpc())
            desktop_check(self.desktop)
            require(not before and self.log['total'] == 2 and not any(self.log['exits'].values()),
                    'abnormal cleanup')
        finally:
            for h in self.procs.values():
                win.close(h)

    def quit(self):
        self.verify()
        require(self.window(False) == self.control, 'lost host HWND')
        check(win.post(self.control, 0x10, 0, 0))
        for handle in self.procs.values():
            require(win.wait(handle, 10000) == 0, 'quit timeout')
        until(lambda: not win.job_pids(), 'exit timeout', 3)


def api_exit(handle):
    rc = D()
    check(api(K, 'GetExitCodeProcess', D, P, P)(handle, c.byref(rc)))
    return rc.value


def sample(image):
    pixels = np.asarray(image)[6:-6:2, 6:-6:2].astype(np.int16)
    require(pixels.size > 10000, 'invalid window')
    return pixels


def changed(pixels, previous):
    if (np.abs(np.diff(pixels, axis=1)) > 32).sum() < 300:
        return False
    if previous is None:
        return True
    require(previous.shape == pixels.shape, 'unstable dimensions')
    return (np.abs(pixels - previous) > 35).sum() > 500


def observe(trial, kind, previous, stack):
    data = trial.root/'data'
    # Alt+X / show starts region selection. The chooser has its own command.
    payload = 'workspace' if kind == 'choose' else str(fx.safe(data/(kind+'.png')))
    rec = dict(tool=12, payload=payload, frames=[])
    trial.log[kind] = rec
    vacant(trial.host)
    trial.verify()
    if kind != 'choose':
        watcher = win32file.CreateFile(str(data), 1, 7, None, 3, 0x42000000, None)
        stack.callback(watcher.Close)
        ov = pywintypes.OVERLAPPED()
        ov.hEvent = win32event.CreateEvent(None, True, False, None)
        buf = win32file.AllocateReadBuffer(65536)
        def arm():
            win32event.ResetEvent(ov.hEvent)
            win32file.ReadDirectoryChangesW(watcher, buf, True, 3, ov, None)
        arm()
        stack.callback(win32file.CancelIo, watcher)
    start = rec['start_ns'] = qpc()
    win.summon(trial.host, 12, payload)
    rec['ack_ns'] = qpc()
    hwnd = until(trial.window, 'OCR window timeout', 5, .002)
    rec.update(hwnd=hwnd, dpi=sb.dpi(hwnd), visible=bool(win.is_visible(hwnd)),
               rect=win32gui.GetWindowRect(hwnd), gui=win.gui_state(hwnd),
               source='PrintWindow(client, renderfullcontent)')
    pending = []
    deadline = start + (3 if kind == 'choose' else 33)*10**9
    done = None
    first = None
    while qpc() < deadline:
        if kind != 'choose' and not done and win32event.WaitForSingleObject(ov.hEvent, 0) == 0:
            size = win32file.GetOverlappedResult(watcher, ov, False)
            events = win32file.FILE_NOTIFY_INFORMATION(buf, size)
            arm()
            for action, path in events:
                if path.startswith('ocr\\jobs\\job-'):
                    rec.setdefault('events', []).append((qpc(), action, path))
                    if path.endswith('\\result.json') or (action == 2 and path.count('\\') == 2):
                        done = rec['observed_ns'] = qpc()
        frame = sb.capture(trial, hwnd)
        stamp = qpc()
        pixels = sample(frame)
        if changed(pixels, previous) and (first is None or
                (len(pending) < 3 and stamp-first > (len(pending)*105_000_000))):
            pending.append((stamp, frame))
            if first is None:
                first = rec['changed_ns'] = stamp
                rec['changed_ms'] = (stamp-start)/1e6
                if kind == 'choose':
                    done = stamp
        if done and stamp-done > 480_000_000:
            break
        time.sleep(.02 if first else .001)
    pending.append((stamp, frame))
    for i, (when, image) in enumerate(pending):
        name = f'{kind}-' + ('final' if i == len(pending)-1 else str(i)) + '.png'
        rec['frames'].append(dict(name=name, ns=when, ms=(when-start)/1e6))
        image.save(trial.root.parent/name, compress_level=2)
    print(kind, rec.get('changed_ms'), bool(done), flush=True)
    require(first and done and changed(pixels, previous), 'unchanged pixels or missing job event')
    return pixels


def probe(trial, kind):
    trial.verify()
    vacant(trial.host)
    data = trial.root/'data'
    token = uuid.uuid4().hex
    payload = dict(id=token, image=str(fx.safe(data/(kind+'.png'))), engine='auto', language='auto')
    path = data/'ocr/jobs'/('job-'+token)/'result.json'
    require(not path.parent.exists(), 'duplicate request')
    win.summon(trial.host, 12, json.dumps(payload))
    until(path.is_file, 'independent tool 12 result', 30)
    result = json.loads(fx.safe(path).read_text(encoding='utf8'))
    trial.log['independent_probe'] = dict(request=payload, result=result)
    print(kind, result.get('backend'), result['status'], result.get('error'), flush=True)


def evaluate(log, models):
    table, blank = (log[k]['independent_probe']['result'] for k in ('table', 'blank'))
    text = table.get('text', '').upper()
    return dict(recognition=table['status']=='ok' and len(table.get('blocks', [])) >= 6
                and sum(s in text for s in ('MODEL','ALPHA','DELTA','OMEGA','238','729','1200')) >= 3,
                backend=table.get('backend') in (('directml','cpu') if models else ('windows',)),
                blank=blank.get('error') == 'no_text' and not blank.get('blocks'),
                markdown=bool(table.get('markdown')))


def run(root, log, models, image):
    log['models'] = guards(root, models)
    with ExitStack() as stack:
        trial = Trial(stack, root, log)
        trial.start()
        try:
            previous = None
            probe(trial, image)
            for kind in ('choose', image):
                with ExitStack() as observer:
                    previous = observe(trial, kind, previous, observer)
            if image == 'table':
                # A second external command must get Kernel.v1 back after GPUI
                # has finished its own request, without restarting either side.
                trial.verify()
                with ExitStack() as observer:
                    observe(trial, 'blank', previous, observer)
                require(log['blank']['hwnd'] == log['table']['hwnd'],
                        'second OCR request did not reuse the workbench')
                trial.verify()
        finally:
            trial.quit()
    vacant()


def self_test():
    require(fx.fixture('blank').getextrema() == ((255, 255),)*3, 'not white')
    a, b = (sample(fx.fixture(k)) for k in ('blank', 'table'))
    require(not changed(a, None) and not changed(b, b) and changed(b, a), 'frame guard')
    with ExitStack() as stack:
        desk, job = isolate(stack, {})
        desktop_check(desk)
        require(not win.job_pids(), 'unexpected process')
    print('PASS: offline fixtures, pixel checks, non-input desktop and Job limits')


def main():
    parser = argparse.ArgumentParser()
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--self-test', action='store_true')
    group.add_argument('--hidden-build', choices=['release'])
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    check(api(U, 'SetThreadDpiAwarenessContext', P, P)(-4))
    vacant()
    n = args.hidden_build
    src, rows = fx.inputs(ROOT/fx.release_build.CANDIDATE, ROOT/fx.release_build.BASELINE)
    fx.safe(fx.BUILD)
    OUT.mkdir(exist_ok=True)
    out = fx.safe(OUT)/uuid.uuid4().hex
    out.mkdir()
    print(out, flush=True)
    report = dict(build=n, baseline=rows, clock=time.get_clock_info('perf_counter').implementation,
                  sessions={}, complete=False)
    def save():
        (out/'report.json').write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding='utf8')
    try:
        for models in (True, False):
            for theme in fx.THEMES:
                group = 'enhanced' if models else 'fallback'
                print(group, theme, flush=True)
                log = report['sessions'][group+'/'+theme] = {}
                # Preserve independent cold cases as well as the same-process handoff.
                for image in ('table', 'blank'):
                    root = stage(src, rows, out/group/image, theme, models)
                    log[image] = {}
                    run(root, log[image], models, image)
                    save()
                log['checks'] = evaluate(log, models)
                save()
        fx.validate(src, rows)
        report['complete'] = True
        require(all(s['checks'][k] for s in report['sessions'].values()
                    for k in ('recognition', 'backend', 'blank', 'markdown')), 'OCR checks failed')
    except BaseException:
        report['error'] = traceback.format_exc()
        raise
    finally:
        save()


if __name__ == '__main__':
    main()
