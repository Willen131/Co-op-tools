# Purpose: Win64 process telemetry, owned-window access and kernel frames
# Entry: imported by ST-01
# Scope: caller job only, no global input on import
# Thread: synchronous runner
# Ownership: process handles held until cleanup
# Failure: absent counters, partial frames and API failures raise
import sys

sys.dont_write_bytecode = True

import ctypes as c
from ctypes import byref as ref
from ctypes.wintypes import RECT, POINT
import os
from pathlib import Path
import struct
import time

D, P, L, W = c.c_uint32, c.c_void_p, c.c_ssize_t, c.c_wchar_p
K, U, G, IP = (c.WinDLL(n, use_last_error=True) for n in ('kernel32','user32','gdi32','iphlpapi'))
clock = time.perf_counter


def api(lib, name, result, *args):
    fn = getattr(lib, name)
    fn.restype, fn.argtypes = result, args
    return fn


def require(test, why):
    if not test:
        raise RuntimeError(why)
    return test


def check(value):
    if not value:
        raise c.WinError(c.get_last_error())
    return value


def until(fn, what, seconds=1.5, interval=.008):
    end = clock() + seconds
    while clock() < end:
        value = fn()
        if value and clock() < end:
            return value
        time.sleep(interval)
    raise TimeoutError(what)


close = api(K,'CloseHandle',D,P)
foreground = api(U,'GetForegroundWindow',P)
is_visible = api(U,'IsWindowVisible',D,P)
is_window = api(U,'IsWindow',D,P)
get_child = api(U,'GetDlgItem',P,P,D)
post = api(U,'PostMessageW',D,P,D,L,L)
window_pid = api(U,'GetWindowThreadProcessId',D,P,P)
get_class = api(U,'GetClassNameW',D,P,W,D)
get_title = api(U,'GetWindowTextW',D,P,W,D)
is_icon = api(U,'IsIconic',D,P)
set_front = api(U,'SetForegroundWindow',D,P)
get_rect = api(U,'GetWindowRect',D,P,P)
send_timeout = api(U,'SendMessageTimeoutW',L,P,D,L,L,D,D,P)
get_gui = api(U,'GetGuiResources',D,P,D)
get_times = api(K,'GetProcessTimes',D,P,P,P,P,P)
get_handles = api(K,'GetProcessHandleCount',D,P,P)
wait = api(K,'WaitForSingleObject',D,P,D)
job = None
private_desktop = None


def desktop_name(handle):
    name = c.create_unicode_buffer(256)
    check(api(U,'GetUserObjectInformationW',D,P,D,P,D,P)(check(handle),2,name,c.sizeof(name),None))
    return name.value


def confirm_desktop(expected):
    thread = api(K,'GetCurrentThreadId',D)()
    actual = desktop_name(api(U,'GetThreadDesktop',P,D)(thread))
    current = check(api(U,'OpenInputDesktop',P,D,D,D)(0,0,1))
    try:
        require(actual==expected==desktop_name(current),'wrong thread or input desktop')
    finally:
        check(api(U,'CloseDesktop',D,P)(current))


def private_input():
    require(private_desktop and private_desktop.startswith('CoopSoak-'),'private desktop required')
    confirm_desktop(private_desktop)


def isolate():
    global job
    require(c.sizeof(P) == 8, 'requires x64')
    job = check(api(K,'CreateJobObjectW',P,P,W)(None,None))
    limits = c.create_string_buffer(144)  # JOBOBJECT_EXTENDED_LIMIT_INFORMATION, x64
    struct.pack_into('<I',limits,16,0x2000)
    check(api(K,'SetInformationJobObject',D,P,D,P,D)(job,9,limits,len(limits)))
    check(api(K,'AssignProcessToJobObject',D,P,P)(job,-1))


def job_pids():
    buf = (c.c_uint64*66)()
    check(api(K,'QueryInformationJobObject',D,P,D,P,D,P)(job,3,buf,c.sizeof(buf),None))
    count = buf[0] >> 32
    require(count == (buf[0] & 0xffffffff) and count <= 65, 'partial job membership')
    return set(buf[1:1+count])


def creation(h):
    times = (c.c_ulonglong*4)()
    check(get_times(h,*(ref(times,i*8) for i in range(4))))
    require(times[0]>0,'missing creation time')
    return times[0]


def verify_child(h,pid):
    owned = D()
    check(api(K,'IsProcessInJob',D,P,P,P)(h,job,ref(owned)))
    born = creation(h)
    require(owned.value and api(K,'GetProcessId',D,P)(h)==pid and pid!=os.getpid()
            and born>=creation(-1),'wrong job, PID or creation time')
    return born


def owned_process(pid, path):
    require(pid in job_pids() and pid != os.getpid(), 'foreign process')
    h = check(api(K,'OpenProcess',P,D,D,D)(0x101410,False,pid))
    try:
        name, n, owned = c.create_unicode_buffer(32768), D(32768), D()
        check(api(K,'IsProcessInJob',D,P,P,P)(h,job,ref(owned)))
        check(api(K,'QueryFullProcessImageNameW',D,P,D,W,P)(h,0,name,ref(n)))
        require(owned.value and Path(name.value).resolve() == path.resolve(), 'unexpected executable')
        verify_child(h,pid)
        return h
    except BaseException:
        close(h)
        raise


def pidof(w):
    pid = D()
    window_pid(w,ref(pid))
    return pid.value


def clipboard_reader_identity(opener):
    # Same single lookup as pidof, preserving its immediate status for a
    # failure-only diagnostic. Never retain the actual window thread or PID.
    pid = D()
    c.set_last_error(0)
    tid = window_pid(opener,ref(pid))
    error = c.get_last_error()
    return pid.value if tid else 0,dict(thread_found=bool(tid),pid_found=bool(pid.value),
                                         winerror=error&0xffffffff)


def clipboard_reader_failure(opener,probe,lookup):
    # Preserve the original lookup WinError before any other Win32 call.
    # Only bracket an unresolved opener with IsWindow. A zero HWND is not a
    # statement that the clipboard is unlocked (OpenClipboard(NULL) exists).
    unknown = bool(probe and not probe['thread_found'] and not probe['pid_found'])
    rows,errors,exists = [],[],None
    for i in range(2):
        c.set_last_error(0)
        current = lookup()
        errors.append(c.get_last_error()&0xffffffff)
        rows.append(dict(same=current==opener,closed=not current,changed=bool(current and current!=opener)))
        if unknown and i==0:
            exists = bool(is_window(opener))  # Not an ownership check.
    receipt = dict(probe,rechecks=rows) if probe is not None else None
    if not unknown:
        return receipt,None
    label = ('metadata-error' if any(errors) else
             'opener-gone' if all(row['closed'] for row in rows) else
             'opener-changed' if any(row['changed'] for row in rows) else 'opener-not-gone')
    return receipt,dict(classification=label,window_existed=exists,recheck_winerrors=errors)


def verify_private_clipboard_station():
    import re
    require(isinstance(private_desktop,str) and
            re.fullmatch(r'CoopSoak-\{[0-9A-Fa-f]{8}(?:-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}\}',private_desktop),
            'clipboard private desktop identity missing')
    private_input()
    require(desktop_name(api(U,'GetProcessWindowStation',P)()).lower()=='winsta0',
            'clipboard private station changed')


def quiet_opener(lookup):
    c.set_last_error(0)
    value=lookup()
    require(not c.get_last_error(),'clipboard opener metadata failed')
    return value


def unresolved_fixture_opener(probe,observation,checkpoint):
    # This signature does NOT identify the opener, its desktop or its access.
    # Only wait on metadata after a genuine write. Never grant a lease or open.
    if (not checkpoint or not probe or not observation or probe['thread_found'] or probe['pid_found']
            or probe['winerror']!=1400 or observation['window_existed'] is not False
            or observation['classification'] not in ('opener-not-gone','opener-gone')
            or any(observation['recheck_winerrors'])):
        return False
    checkpoint()
    verify_private_clipboard_station()
    checkpoint()
    return True


def settle_fixture_readers(checkpoint,guard,sample,lookup,clock,pump,sleep):
    # A None sample denotes an unverified active opener. Do not log it as
    # owned or released; never retry the following exclusive OpenClipboard.
    end,readers,released,pending=clock()+.2,set(),0,None
    while clock()<end:
        checkpoint()
        guard()
        opener=quiet_opener(lookup)
        if opener:
            require(pending is None or opener==pending,'clipboard unresolved opener changed')
            status=sample(opener,pending is not None)
            if status is None:
                pending=opener
            elif status:
                require(pending is None,'clipboard unknown reader identity changed')
                readers.add(opener)
            else:
                pending=None
                released+=1
        else:
            pending=None
        checkpoint()
        pump()
        sleep(min(.004,max(0,end-clock())))
    checkpoint()
    guard()
    require(not quiet_opener(lookup),'clipboard busy at end of settle')
    checkpoint()
    return len(readers),released


def clipboard_reader_sample(opener,child,members,procs,host,rejected,lookup,*,checkpoint=None,pending=False):
    # The only accepted active reader is the currently authenticated Job host
    # sink. A disappeared, unidentified HWND is not recorded as an owned reader.
    pid,probe = clipboard_reader_identity(opener) if child else (None,None)
    if not child or pid!=child.pid:
        receipt,obs = clipboard_reader_failure(opener,probe,lookup)
        if child and pid==0 and obs:
            gone=obs['classification']=='opener-gone'
            # Preserve C20's original instantaneous disappearance case, but a
            # pending inaccessible reader must retain the exact 1400 signature.
            if gone and not pending:
                return False  # Check lease/input again; no extra lock attempt.
            if unresolved_fixture_opener(probe,obs,checkpoint):
                return False if gone else None  # Never an authorized reader.
        err = RuntimeError('unverified clipboard reader PID')
        err.wu02_clipboard_reader = rejected(opener,pid)
        err.wu02_clipboard_reader_probe,err.wu02_reader_observation = receipt,obs
        raise err
    require(not pending,'clipboard unknown reader identity changed')
    def refuse(label,code):
        err = RuntimeError('unverified clipboard reader '+label)
        err.wu02_reader_host_failure = (label,code)
        raise err
    if pid not in members() or procs.get(pid,(None,None))[1]!=host:
        refuse('host-not-verified',None)
    name = c.create_unicode_buffer(128)
    c.set_last_error(0)
    found = get_class(opener,name,len(name))
    code = c.get_last_error()&0xffffffff
    if not found or name.value!='CoopTools.ClipboardInput.v1':
        refuse('class-unavailable' if not found else 'host-other-class',code if not found else None)
    current = lookup()
    final_pid,final_probe = clipboard_reader_identity(opener)
    if final_pid!=pid or (current and current!=opener):
        refuse('host-identity-changed',final_probe['winerror'])
    return True


def clipboard_failure_metadata(error):
    # Structured, closed schemas only. Never emit a foreign HWND, PID, class
    # name, title, clipboard bytes, or the interpolated exception text.
    result = {}
    u32 = lambda n:type(n) is int and 0<=n<=0xffffffff
    label = getattr(error,'wu02_clipboard_reader',None)
    if label in ('lookup-unavailable','owned-shell','owned-bridge','unknown-or-external'):
        result['reader']=label
    probe = getattr(error,'wu02_clipboard_reader_probe',None)
    if ('reader' in result and type(probe) is dict and probe.keys()=={'thread_found','pid_found','winerror','rechecks'}
            and type(probe['thread_found']) is bool and type(probe['pid_found']) is bool
            and u32(probe['winerror']) and type(probe['rechecks']) is list and len(probe['rechecks'])<=2
            and all(type(row) is dict and row.keys()=={'same','closed','changed'}
                    and all(type(v) is bool for v in row.values()) and sum(row.values())==1
                    for row in probe['rechecks'])):
        result['reader_probe']=probe
    obs = getattr(error,'wu02_reader_observation',None)
    if (label=='lookup-unavailable' and 'reader_probe' in result and type(obs) is dict
            and obs.keys()=={'classification','window_existed','recheck_winerrors'}
            and obs['classification'] in ('opener-not-gone','opener-changed','metadata-error')
            and type(obs['window_existed']) is bool and type(obs['recheck_winerrors']) is list
            and len(obs['recheck_winerrors'])==2 and all(u32(n) for n in obs['recheck_winerrors'])):
        result['reader_observation']=obs
    host = getattr(error,'wu02_reader_host_failure',None)
    if (type(host) is tuple and len(host)==2 and host[0] in
            ('host-not-verified','class-unavailable','host-other-class','host-identity-changed')
            and (host[1] is None or u32(host[1]))):
        result['host_reader']=dict(classification=host[0],winerror=host[1])
    busy = getattr(error,'clipboard_open_failure',None)
    if (type(busy) is tuple and len(busy)==3 and busy[0] in ('clipboard-open','sentinel-open')
            and busy[1] in ('unknown-or-released','external-or-unknown','own-fixture-window',
                'owned-host-clipboard-sink','owned-host-other-window','owned-job-reader') and u32(busy[2])):
        result['clipboard_open']=dict(stage=busy[0],holder=busy[1],winerror=busy[2])
    return result


def windows(pids, visible=True):
    found = []
    @c.WINFUNCTYPE(c.c_int,P,L)
    def collect(w, _):
        pid = pidof(w)
        if pid in pids and (not visible or is_visible(w)):
            cls, title = c.create_unicode_buffer(256), c.create_unicode_buffer(512)
            get_class(w,cls,256)
            get_title(w,title,512)
            found.append((w,pid,cls.value,title.value))
        return True
    check(U.EnumWindows(collect,0))
    return found


def send(w, msg=0, wp=0, lp=0, ms=1000):
    result = L()
    check(send_timeout(w,msg,wp,lp,0x22,ms,ref(result)))
    return result.value


def cpu_times(h):
    t = (c.c_ulonglong*4)()
    check(get_times(h,*(ref(t,i*8) for i in range(4))))
    return dict(kernel=t[2],user=t[3])


class GuiThreadInfo(c.Structure):
    _fields_ = [('size',D),('flags',D),('active',P),('focus',P),('capture',P),
                ('menu',P),('move_size',P),('caret',P),('rect',RECT)]


def gui_state(w):
    tid = window_pid(w,None) if w else 0
    info = GuiThreadInfo(c.sizeof(GuiThreadInfo))
    if not tid or not api(U,'GetGUIThreadInfo',D,D,P)(tid,ref(info)):
        return dict(thread=tid,error=c.get_last_error() if tid else None)
    return dict(thread=tid,active=info.active,focus=info.focus,capture=info.capture,
                menu=info.menu,move_size=info.move_size,flags=info.flags)


def process_status(h):
    # The retained process handle identifies the original process after exit.
    state = wait(h,0)
    require(state in (0,258),'cannot determine process status')
    if state==258:
        return dict(running=True)
    code = D()
    check(api(K,'GetExitCodeProcess',D,P,P)(h,ref(code)))
    t = (c.c_ulonglong*4)()
    check(get_times(h,*(ref(t,i*8) for i in range(4))))
    return dict(running=False,exit_code=code.value,exit_hex=f'0x{code.value:08X}',
                exit_time_ns=(t[1]-116444736000000000)*100)


def deny_read_fixture(path):
    # A brand new, deletable file. No ACL is edited on an existing file or directory.
    class Security(c.Structure):
        _fields_ = [('length',D),('descriptor',P),('inherit',D)]
    sd = P()
    convert = api(c.WinDLL('advapi32',use_last_error=True),
                  'ConvertStringSecurityDescriptorToSecurityDescriptorW',D,W,D,P,P)
    check(convert('D:P(D;;0x1;;;WD)(A;;FA;;;OW)',1,ref(sd),None))
    create = api(K,'CreateFileW',P,W,D,D,P,D,D,P)
    try:
        attrs = Security(c.sizeof(Security),sd,0)
        handle = create(str(path),0,0,ref(attrs),1,0x80,None)
        require(handle != P(-1).value,'cannot create denied fixture')
        close(handle)
    finally:
        api(K,'LocalFree',P,P)(sd)
    read = create(str(path),0x80000000,7,None,3,0,None)
    if read != P(-1).value:
        close(read)
        raise RuntimeError('denied fixture is readable')
    require(c.get_last_error()==5,'fixture did not yield ERROR_ACCESS_DENIED')


WS_SHARED = 0x100  # K32QueryWorkingSet returns PSAPI_WORKING_SET_BLOCK, not EX_BLOCK.


def private_ws(h):
    # PROCESS_MEMORY_COUNTERS_EX2.PrivateWorkingSetSize, in bytes.
    buf = c.create_string_buffer(96)
    struct.pack_into('<I',buf,0,len(buf))
    if api(K,'K32GetProcessMemoryInfo',D,P,P,D)(h,buf,len(buf)):
        value = struct.unpack_from('<Q',buf,80)[0]
        if 0 < value <= struct.unpack_from('<Q',buf,16)[0]:
            return value
    # Count resident private pages, never substitute PrivateUsage (commit).
    for n in (65536,262144,1048576,4194304):
        pages = (c.c_size_t*(n+1))()
        if api(K,'K32QueryWorkingSet',D,P,P,D)(h,pages,c.sizeof(pages)):
            require(0 < pages[0] <= n,'invalid working set')
            value = 4096 * sum(not (p & WS_SHARED) for p in pages[1:pages[0]+1])
            return require(value,'zero private working set')
        if c.get_last_error() != 24:
            break
    raise c.WinError(c.get_last_error())


def sample(h):
    count = D()
    check(get_handles(h,ref(count)))
    gui = []
    for mode in (0,1):
        c.set_last_error(0)
        value = get_gui(h,mode)
        if not value and c.get_last_error():
            raise c.WinError(c.get_last_error())
        gui.append(value)
    return dict(private_ws_bytes=private_ws(h), gdi=gui[0], user=gui[1], handles=count.value)


def endpoints(pids=None, port=None):
    # TCP_TABLE_OWNER_PID_LISTENER=3, UDP_TABLE_OWNER_PID=1, v4/v6 rows.
    result = []
    for proto, af, size, offset in (('Tcp',2,24,8),('Tcp',23,56,20),
                                     ('Udp',2,12,4),('Udp',23,28,20)):
        table = getattr(IP,'GetExtended'+proto+'Table')
        n = D()
        for _ in range(6):
            buf = c.create_string_buffer(n.value) if n.value else None
            # A :port lookup includes non-listeners as well. Refuse any other matching row.
            kind = (5 if port is not None else 3) if proto=='Tcp' else 1
            rc = table(buf,ref(n),False,af,kind,0)
            if rc != 122:
                break
        require(rc == 0 and buf is not None and n.value >= 4, f'{proto}/{af} error {rc}')
        rows = struct.unpack_from('<I',buf)[0]
        require(4+rows*size <= len(buf),'short endpoint table')
        for i in range(rows):
            start = 4+i*size
            pid = struct.unpack_from('<I',buf,start+size-4)[0]
            number = struct.unpack_from('>H',buf,start+offset)[0]
            if (pids is None or pid in pids) and (port is None or number == port):
                result.append([proto,af,number,pid])
    return result


def kernel_pipe(pid, timeout=1000):
    name = r'\\.\pipe\CoopTools.Kernel.v1'
    check(api(K,'WaitNamedPipeW',D,W,D)(name,timeout))
    pipe = api(K,'CreateFileW',P,W,D,D,P,D,D,P)(name,0xc0000000,0,None,3,0x110000,None)
    if pipe == P(-1).value:
        raise c.WinError(c.get_last_error())
    try:
        server = D()
        check(api(K,'GetNamedPipeServerProcessId',D,P,P)(pipe,ref(server)))
        require(server.value == pid and pid in job_pids(),'foreign pipe')
        return pipe
    except BaseException:
        close(pipe)
        raise


class SummonStatusError(RuntimeError):
    """An authenticated, structurally valid nonzero kernel ACK status."""
    def __init__(self,tool,status):
        self.tool,self.status=tool,status
        super().__init__(f'Summon {tool} returned status {status}')


def verify_summon_ack(raw,tool,seq):
    header=struct.Struct('<4sHHHHII')
    require(type(raw) is bytes and len(raw)==header.size,'invalid kernel ACK length')
    magic,version,opcode,reserved,status,sequence,size=header.unpack(raw)
    # PluginSdk.h Status is uint16_t, valid values Ok..Failed (0..6).
    require((magic,version,opcode,reserved,sequence,size)==(b'COOP',1,32768,0,seq,0)
            and 0<=status<=6,'invalid kernel ACK header')
    if status:
        raise SummonStatusError(tool,status)


def summon(pid, tool, payload):
    pipe = kernel_pipe(pid)
    try:
        n = D()
        seq = time.monotonic_ns() & 0xffffffff
        data = payload.encode()
        header = struct.Struct('<4sHHHHII')
        frame = header.pack(b'COOP',1,1,tool,0,seq,len(data))+data
        check(api(K,'WriteFile',D,P,P,D,P,P)(pipe,frame,len(frame),ref(n),None))
        require(n.value == len(frame),'short request')
        ack = c.create_string_buffer(20)
        pos, deadline = 0, clock()+1.5
        while pos < 20:
            require(clock()<deadline,'kernel response timeout')
            check(api(K,'PeekNamedPipe',D,P,P,D,P,P,P)(pipe,None,0,None,ref(n),None))
            if not n.value:
                time.sleep(.005)
                continue
            check(api(K,'ReadFile',D,P,P,D,P,P)(pipe,ref(ack,pos),min(20-pos,n.value),ref(n),None))
            pos += n.value
        verify_summon_ack(ack.raw,tool,seq)
    finally:
        close(pipe)
