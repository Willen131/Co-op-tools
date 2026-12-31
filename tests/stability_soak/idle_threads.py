# Purpose: optional ST-01 thread CPU evidence outside the process CPU interval
# Entry: snapshot, save (full); tray_observer (guarded tray measurement)
# Scope: verified retained job handles, two in full or only the surviving tray host
# Thread: idle caller only, no polling or background work
# Ownership: borrowed process handles, transient thread handles
# Failure: diagnostics are independent of the original idle result
import sys

sys.dont_write_bytecode = True

import ctypes as c
from contextlib import suppress
import json
import os
from pathlib import Path
import time
import uuid

import win
from win import D, K, P, W, api, check, close, ref, require, wait

_OUT = Path(__file__).resolve().parents[2]/'.build/u4soak'
_IMAGES = {'host':'CoopTools.exe', 'shell':'CoopTools_GpuiShell.exe'}
_MODULES = {s.lower() for s in _IMAGES.values()} | {
    'ntdll.dll','kernel32.dll','kernelbase.dll','user32.dll','combase.dll',
    'd3d11.dll','dxgi.dll','dcomp.dll','win32u.dll','ucrtbase.dll',
}
_NT = c.WinDLL('ntdll')
_NO_MORE_ENTRIES = 0x8000001A
_THREAD_ACCESS = 0x100000 | 0x40  # SYNCHRONIZE | THREAD_QUERY_INFORMATION


def _root(run):
    name = win.private_desktop
    require(run.data.get('mode')=='full' and name and name.startswith('CoopSoak-')
            and name=='CoopSoak-{'+str(uuid.UUID(name[9:])).upper()+'}', 'invalid run')
    root = _OUT/name
    flag = root/'portable.flag'
    require(run.root==root and root.resolve(strict=True)==root
            and flag.is_file() and flag.resolve(strict=True)==flag, 'invalid portable root')
    return root


def _validate(session,root):
    pids,procs = session.pids,session.procs
    require(win.job and pids.keys()==procs.keys()==_IMAGES.keys()
            and len(set(pids.values()))==2 and os.getpid() not in pids.values()
            and {os.getpid(),*pids.values()} <= win.job_pids(), 'invalid job')
    for role,filename in _IMAGES.items():
        h = procs[role]
        owned = D()
        check(api(K,'IsProcessInJob',D,P,P,P)(h,win.job,ref(owned)))
        require(owned.value and api(K,'GetProcessId',D,P)(h)==pids[role]
                and wait(h,0)==258, 'invalid process')
        image = root/filename
        buf,n = c.create_unicode_buffer(32768),D(32768)
        check(api(K,'QueryFullProcessImageNameW',D,P,D,W,P)(h,0,buf,ref(n)))
        require(Path(buf.value)==session.run.exe[role]==image
                and image.resolve(strict=True)==image, 'invalid image')


def _start_module(process,thread):
    # The thread entry point is not its current instruction pointer. Resolve
    # mapping metadata only. Never persist addresses, paths or arbitrary names.
    if not hasattr(_NT,'NtQueryInformationThread') or not hasattr(K,'K32GetMappedFileNameW'):
        return None
    address = P()
    query = api(_NT,'NtQueryInformationThread',D,P,D,P,D,P)
    if query(thread,9,ref(address),c.sizeof(address),None) or not address.value:
        return None
    buf = c.create_unicode_buffer(1024)
    n = api(K,'K32GetMappedFileNameW',D,P,P,W,D)(process,address,buf,len(buf))
    if 0 < n < len(buf):
        name = buf.value.rsplit('\\',1)[-1].lower()
        if name in _MODULES:
            return name
    return None


def _threads(process,pid):
    # Enumerate this handle only. Never take a system thread snapshot or
    # reopen a TID that could already belong to another process.
    advance = api(_NT,'NtGetNextThread',D,P,P,D,D,D,P)
    times = api(K,'GetThreadTimes',D,P,P,P,P,P)
    rows = {}
    current = None
    try:
        while True:
            nxt = P()
            status = advance(process,current,_THREAD_ACCESS,0,0,ref(nxt))
            if status==_NO_MORE_ENTRIES:
                require(rows,'empty thread snapshot')
                return rows
            require(status==0 and nxt.value,'thread enumeration failed')
            previous,current = current,nxt.value
            if previous:
                check(close(previous))
            require(api(K,'GetProcessIdOfThread',D,P)(current)==pid,'thread owner changed')
            tid = check(api(K,'GetThreadId',D,P)(current))
            values = (c.c_uint64*4)()
            check(times(current,*(ref(values,i*8) for i in range(4))))
            state = wait(current,0)
            require(state in (0,258),'unknown thread state')
            row = dict(alive=state==258,kernel_100ns=values[2],user_100ns=values[3])
            if row['alive']:
                with suppress(OSError,AttributeError):
                    module = _start_module(process,current)
                    if module:
                        row['start_module'] = module
            rows[tid,values[0]] = row
    finally:
        if current:
            check(close(current))


def snapshot(session):
    stage = 'scope'
    try:
        if session.run.data.get('mode')!='full':
            return None
        root = _root(session.run)
        _validate(session,root)
        stage = 'snapshot'
        point = dict(start_ns=time.time_ns(),processes={})
        for role in _IMAGES:
            pid = session.pids[role]
            item = point['processes'][role] = dict(pid=pid)
            try:
                item['threads'] = _threads(session.procs[role],pid)
            except Exception as exc:
                item.update(error='thread_query',winerror=getattr(exc,'winerror',None))
        point['end_ns'] = time.time_ns()
        return point
    except Exception as exc:
        return dict(error=stage,winerror=getattr(exc,'winerror',None))


def _diff(before,after):
    rows = []
    for tid,created in sorted(before.keys() | after.keys()):
        a,b = before.get((tid,created)),after.get((tid,created))
        row = dict(tid=tid,created_filetime_100ns=created,before=a,after=b,delta_100ns=None)
        # An absent endpoint is not a zero reading. Short-lived threads may
        # escape both snapshots, and the endpoints bracket the process reads.
        if a and b:
            kernel = b['kernel_100ns']-a['kernel_100ns']
            user = b['user_100ns']-a['user_100ns']
            if min(kernel,user)>=0:
                row['delta_100ns'] = dict(kernel=kernel,user=user,total=kernel+user)
            else:
                row['error'] = 'counter_regression'
        rows.append(row)
    return rows


def save(run,before,after):
    if before is None and after is None:
        return
    try:
        root = _root(run)
        report = {label:{k:v for k,v in point.items() if k!='processes'}
                  for label,point in [('before',before),('after',after)]}
        if 'error' not in before and 'error' not in after:
            report['processes'] = {}
            for role in _IMAGES:
                a,b = before['processes'][role],after['processes'][role]
                require(a['pid']==b['pid'],'changed process')
                item = report['processes'][role] = dict(pid=a['pid'])
                for label,point in [('before',a),('after',b)]:
                    if 'error' in point:
                        item[label+'_error'] = dict(error=point['error'],winerror=point['winerror'])
                item['threads'] = _diff(a.get('threads',{}),b.get('threads',{}))
        payload = json.dumps(report,indent=2,allow_nan=False)
        with (root/'idle_threads.json').open('x',encoding='utf8') as stream:
            stream.write(payload+'\n')
    except Exception:
        # No exception text here: OS errors can contain private paths.
        with suppress(OSError,ValueError):
            print('ST-01 idle thread evidence unavailable',file=sys.stderr)


def _tray_scope(session,report):
    # No caller-supplied PID and no global thread snapshot. Only use the retained
    # handle of the original window's host, after the shell exited normally.
    run = session.run
    name = run.root.name
    require(run.data['mode']=='tray' and name.startswith('CoopSoak-{') and name.endswith('}-tray')
            and name=='CoopSoak-{'+str(uuid.UUID(name[9:-5])).upper()+'}-tray','invalid tray run')
    root = _OUT/name
    flag, image = root/'portable.flag',root/_IMAGES['host']
    require(run.root==root and root.resolve(strict=True)==root and flag.is_file()
            and flag.resolve(strict=True)==flag and run.exe['host']==image
            and image.resolve(strict=True)==image,'invalid tray root')
    h, pid = session.procs['host'],session.pids['host']
    state, binding = report['guard']['before'],report['binding']
    require(session.closing.is_set() and win.job and win.job_pids()=={os.getpid(),pid}
            and wait(h,0)==258 and wait(session.procs['shell'],0)==0
            and win.verify_child(h,pid)==session.born['host']==binding['creation_100ns']==state['host_creation_100ns']
            and state['desktop']=='Default' and state['shell_exit_code']==0
            and state['host_pid']==binding['pid']==pid and state['host_hwnd']==session.hwnd['host']
            and binding['session']==name,'invalid tray host')
    buf,n = c.create_unicode_buffer(32768),D(32768)
    check(api(K,'QueryFullProcessImageNameW',D,P,D,W,P)(h,0,buf,ref(n)))
    require(Path(buf.value)==image,'unexpected tray executable')
    owner = D()
    tid = check(win.window_pid(session.hwnd['host'],ref(owner)))
    require(owner.value==pid,'tray window changed owner')
    return h,pid,tid


def tray_attribution(a,b,samples):
    # Process accounting may not reconcile with the sum of individual endpoints.
    # A raw nonzero TID delta alone does not attribute the formal CPU window.
    out = dict(status='inconclusive')
    for key in ('pid','creation_100ns','hwnd_tid'):
        if a[key]!=b[key]:
            return dict(**out,reason='host_identity_changed')
    out.update(pid=a['pid'],creation_100ns=a['creation_100ns'],hwnd_tid=a['hwnd_tid'])
    out['before'] = {k:a[k] for k in ('start_ns','end_ns','outer_cpu')}
    out['after'] = {k:b[k] for k in ('start_ns','end_ns','outer_cpu')}
    rows = out['threads'] = _diff(a['threads'],b['threads'])
    for row in rows:
        row['host_window_thread'] = row['tid']==a['hwnd_tid']
    if not samples or not (a['end_ns']<=samples[0]['monotonic_ns']<=samples[-1]['monotonic_ns']<=b['start_ns']):
        return dict(**out,reason='window_not_bracketed')
    keys = ('kernel','user')
    begin,end = ({k:p[k+'_100ns'] for k in keys} for p in (samples[0],samples[-1]))
    delta = out['process_delta_100ns'] = {k:end[k]-begin[k] for k in keys}
    if begin!=a['outer_cpu'] or end!=b['outer_cpu']:
        return dict(**out,reason='cpu_outside_window')
    if not rows or any(not r['delta_100ns'] or not r['before']['alive'] or not r['after']['alive'] for r in rows):
        return dict(**out,reason='incomplete_thread_endpoints')
    sums = out['thread_delta_sum_100ns'] = {k:sum(r['delta_100ns'][k] for r in rows) for k in keys}
    if delta!=sums:
        return dict(**out,reason='thread_process_accounting_disagrees')
    out['active_tids'] = [r['tid'] for r in rows if r['delta_100ns']['total']>0]
    out['status'] = 'accounted' if out['active_tids'] else 'no_cpu_delta'
    return out


def tray_observer(session,report):
    # Optional evidence, no clipboard APIs, no new handle to any process.
    # Take an *outer* process accounting sample on each side to detect CPU
    # occurring in the padding between thread enumeration and formal samples.
    shots = {}
    diagnostic = report['tray_thread_diagnostic'] = dict(status='incomplete')
    def observe(label):
        try:
            h,pid,tid = _tray_scope(session,report)
            start = time.perf_counter_ns()
            if label=='before':
                outer = win.cpu_times(h)
            threads = _threads(h,pid)
            if label=='after':
                outer = win.cpu_times(h)
            shots[label] = dict(start_ns=start,end_ns=time.perf_counter_ns(),pid=pid,hwnd_tid=tid,
                                creation_100ns=session.born['host'],outer_cpu=outer,threads=threads)
            if label=='after' and 'before' in shots:
                rows = report['targets']
                require(len(rows)==1 and rows[0]['pid']==pid,'tray target changed')
                diagnostic.update(tray_attribution(shots['before'],shots['after'],rows[0]['samples']))
        except Exception as error:
            # Never convert an unavailable observer into a passing measurement, or
            # persist arbitrary error text. The independent guards still fail closed.
            diagnostic.update(status='unavailable')
            diagnostic[label+'_error'] = dict(type=type(error).__name__,winerror=getattr(error,'winerror',None))
    return observe
