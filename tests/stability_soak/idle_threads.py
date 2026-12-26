# Purpose: optional ST-01 thread CPU evidence outside the process CPU interval
# Entry: snapshot, save
# Scope: the full portable run's two retained, job-owned process handles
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
