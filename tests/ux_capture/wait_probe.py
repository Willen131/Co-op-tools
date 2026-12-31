# Purpose: verify a bounded read-only wait sample from the staged warm shell.
# Entry: explicit clay-light / search-empty diagnostic only.
# Scope: owned portable/focus-wait.qpc; no desktop or process attachment here.
# Thread: synchronous controller collection after the physical scene.
# Ownership: immutable per-run receipt; never follows a redirected file.
# Failure: missing, stale, incomplete or perturbed data cannot certify timing.
import sys

sys.dont_write_bytecode=True

import hashlib
import re
import stat

from fixtures import CAPTURE_PROTOCOL, WARM_STAGE, COLD_STAGE, safe
from win import require, until
from screen import FREQ, qpc


def wait_enabled(report,phase,theme):
    if 'diagnostic_wait_probe' not in report:
        return False
    require(report['diagnostic_wait_probe'] is True and report.get('diagnostic_point')=='search-empty'
            and report.get('diagnostic_theme')=='clay-light' and report.get('review') is False
            and report.get('release_pass') is False and report.get('capture_protocol')==CAPTURE_PROTOCOL
            and set(report['themes'])<={'clay-light'}
            and not {'diagnostic_ime_probe','diagnostic_search_probe','debugger_perturbed'} & report.keys(),
            'invalid activation wait diagnostic scope')
    return phase=='warm' and theme=='clay-light'


# V2 keeps the UI stack result independent of a slow synchronous WCT call.
# A single verified stack file is useful offline, never a joined receipt.
_D=r'([1-9][0-9]{0,18})'
_TYPES={'CriticalSection','SendMessage','Mutex','ALPC','COM','ThreadWait','ProcessWait',
        'COMActivation','SocketIO','SmbIO','unknown'}
_STATUSES={'NoAccess','Running','Blocked','PidOnly','PidOnlyRpcss','Owned','NotOwned',
           'Abandoned','Unknown','Error','unknown'}


def _header(raw,hz,lower,upper,min_lines,max_lines):
    require(type(raw) is bytes and 0<len(raw)<=16384 and raw.endswith(b'\n')
            and type(hz) is int and hz>0 and type(lower) is int and type(upper) is int and 0<lower<upper,
            'invalid wait sample scope')
    try:
        lines=raw.decode('ascii').replace('\r\n','\n')[:-1].split('\n')
    except UnicodeError:
        raise RuntimeError('invalid wait sample encoding') from None
    require(min_lines<=len(lines)<=max_lines and lines[-1]=='end valid=1','incomplete or truncated wait sample')
    header=re.fullmatch(r'begin v=2 hz='+_D+r' activate='+_D+r' enter='+_D,lines[0])
    require(header,'invalid wait sample header')
    freq,activate,enter=map(int,header.groups())
    require(freq==hz and lower<=activate<=enter<upper,'wrong wait sample epoch')
    return lines,activate,enter


def _in_window(hz,enter,point):
    return 250*hz<=1000*(point-enter)<=400*hz


def parse_wait(raw,hz,lower,upper):
    lines,activate,enter=_header(raw,hz,lower,upper,4,27)
    sample=re.fullmatch(r'sample begin='+_D+r' end='+_D+r' phase_ok=1 context_ok=1 resumed=1',lines[1])
    require(sample,'invalid own stack proof')
    begin,end=map(int,sample.groups())
    require(begin<=end<=upper and _in_window(hz,enter,begin) and _in_window(hz,enter,end),
            'stack sample outside authorized activation interval')
    frames=known=0; stopped=False
    for row in lines[2:-1]:
        m=re.fullmatch(r'frame ([0-9]{1,2}) ([A-Za-z0-9_][A-Za-z0-9_.-]{0,99}) (0x[0-9a-fA-F]{1,8})',row)
        require(not stopped and m and int(m[1])==frames,'invalid wait stack frame')
        rva=int(m[3],16); unknown=m[2]=='unknown'; name=m[2].lower()
        require((rva==0 if unknown else name.endswith('.dll') or name=='cooptools_gpuishell.exe'),
                'invalid module or relative address')
        known+=not unknown; frames+=1; stopped=unknown
    require(known>0,'wait stack contains no module-relative frames')
    return dict(sha256=hashlib.sha256(raw).hexdigest(),hz=hz,activate_qpc=activate,enter_qpc=enter,
                begin_qpc=begin,end_qpc=end,frames=frames)


def parse_wct(raw,hz,lower,upper,stack):
    lines,activate,enter=_header(raw,hz,lower,upper,4,5)
    require((hz,activate,enter)==(stack['hz'],stack['activate_qpc'],stack['enter_qpc']),
            'stack and WCT sample epochs differ')
    sample=re.fullmatch(r'wct begin='+_D+r' end='+_D+r' phase_ok=1 ok=1 error=0 cycle=([01])',lines[1])
    require(sample,'incomplete or uncorrelated WCT sample')
    begin,end,cycle=map(int,sample.groups())
    require(stack['end_qpc']<=begin<=end<=upper and _in_window(hz,enter,begin),
            'WCT sample outside authorized activation interval')
    nodes=0
    for row in lines[2:-1]:
        m=re.fullmatch(r'node ([01]) ([A-Za-z]+) ([A-Za-z]+)',row)
        require(m and int(m[1])==nodes and (m[2]=='Thread' if nodes==0 else m[2] in _TYPES)
                and m[3] in _STATUSES,'invalid WCT node')
        nodes+=1
    return dict(wct_sha256=hashlib.sha256(raw).hexdigest(),wct_begin_qpc=begin,wct_end_qpc=end,
                wct_ok=True,cycle=bool(cycle),nodes=nodes)


def _raw(path):
    s=safe(path).stat()
    require(stat.S_ISREG(s.st_mode) and s.st_nlink==1 and 0<s.st_size<=16384,'invalid wait trace file')
    with path.open('rb') as file:
        raw=file.read(16385)
    require(len(raw)==s.st_size,'changed wait trace file')
    return raw


def read_wait(path,hz,lower,upper):
    stack=parse_wait(_raw(path),hz,lower,upper)
    return dict(stack,**parse_wct(_raw(path.with_name('focus-wct.qpc')),hz,lower,upper,stack))


def collect_wait(session):
    path=session.root/'focus-wait.qpc'
    def published():
        session.guard.verify()
        try:
            return read_wait(path,FREQ,session.samples['search-empty']['start_qpc'],qpc())
        except FileNotFoundError:
            return None # The writer publishes the finished receipt by atomic rename.
    proof=until(published,'bounded wait trace writer',2.)
    session.warm['focus_wait_trace']=proof
    session.log('warm-focus-wait',phase='warm',**proof)


def audit_wait(root,report,theme,events):
    enabled=wait_enabled(report,'warm',theme)
    group=report['themes'][theme]
    warm=group['warm_verifier']
    path=root/theme/WARM_STAGE/'focus-wait.qpc'
    names=('focus-wait.qpc','focus-wct.qpc')
    require(not any((root/theme/COLD_STAGE/n).exists() for n in names),'unsolicited cold wait trace')
    rows=[e for e in events if e.get('theme')==theme and e.get('event')=='warm-focus-wait']
    if not enabled:
        require('focus_wait_trace' not in warm and not any(path.with_name(n).exists() for n in names)
                and not rows,'unsolicited wait trace')
        return
    proof=read_wait(path,report['qpc_hz'],group['scenes']['search-empty']['start_qpc'],warm['completed_qpc'])
    require(proof==warm.get('focus_wait_trace') and len(rows)==1 and rows[0].get('phase')=='warm'
            and all(type(rows[0].get(k)) is type(v) and rows[0][k]==v for k,v in proof.items())
            and warm['ready_qpc']<=proof['enter_qpc']<=proof['wct_end_qpc']<=rows[0]['qpc']<=warm['completed_qpc'],
            'changed or unverified wait trace receipt')
