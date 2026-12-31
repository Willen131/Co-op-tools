# Purpose: audit the opt-in TSF apartment experiment without scoring it.
# Entry: guarded warm clay-light/search-empty point and offline evidence replay.
# Scope: only the staged focus-tsf.qpc, original QPC epoch and finite tokens.
# Thread: serial controller, outside the measured scene.
# Ownership: no pointers, IDs, external input, paths or application strings in the payload.
# Failure: a failed/hung stage may leave a prefix; never a successful point or release receipt.
import sys

sys.dont_write_bytecode=True

import hashlib
import os
import re
import stat

from fixtures import CAPTURE_PROTOCOL, COLD_STAGE, WARM_STAGE, safe
from screen import FREQ, qpc
from win import require, until


def tsf_enabled(report,phase,theme):
    if 'diagnostic_tsf_probe' not in report:
        return False
    require(report['diagnostic_tsf_probe'] is True and report.get('diagnostic_point')=='search-empty'
            and report.get('diagnostic_theme')=='clay-light' and report.get('review') is False
            and report.get('release_pass') is False and report.get('capture_protocol')==CAPTURE_PROTOCOL
            and set(report['themes'])<={'clay-light'}
            and not {'diagnostic_ime_probe','diagnostic_search_probe','diagnostic_wait_probe','debugger_perturbed'}
            & report.keys(),'invalid TSF diagnostic scope')
    return phase=='warm' and theme=='clay-light'


_TICK=r'([1-9][0-9]{0,18})'
_NEXT={
    'Apartment':{'sta':'Get','rejected':'Release','error':'Release'},
    'Get':{'present':'FlagsBefore','absent':'Create','not-loaded':'Create','error':'Release'},
    'Create':{'ok':'FlagsBefore','error':'Release'},
    'FlagsBefore':{'active':'Release','inactive':'Activate','error':'Release'},
    'Activate':{'ok':'FlagsAfter','error':'Release'},
    'FlagsAfter':{'active':'Deactivate','inactive':'Deactivate','error':'Deactivate'},
    'Deactivate':{'ok':'Release','error':'Release'},
    'Release':{'ok':'end','error':'end'},
}
_MAX=4096
_NAME='focus-tsf.qpc'


def parse_tsf(raw,hz,lower,upper):
    """Strictly parse a complete receipt or a complete-line diagnostic prefix."""
    require(type(raw) is bytes and 0<len(raw)<=_MAX and raw.endswith(b'\n')
            and all(type(i) is int and 0<i<2**63 for i in (hz,lower,upper)) and lower<=upper,
            'invalid TSF trace scope')
    try:
        lines=raw.decode('ascii').replace('\r\n','\n')[:-1].split('\n')
    except UnicodeError:
        raise RuntimeError('invalid TSF trace encoding') from None
    head=re.fullmatch(r'begin hz='+_TICK+r' qpc='+_TICK,lines[0])
    require(1<=len(lines)<=18 and head and int(head[1])==hz,'invalid TSF trace header')
    start=last=int(head[2])
    require(lower<=start<=upper,'unrelated TSF trace epoch')
    expect='Apartment'; entered=False; complete=False; stages=[]
    for line in lines[1:]:
        require(not complete,'extra TSF trace data')
        if expect=='end':
            end=re.fullmatch(r'end qpc='+_TICK,line)
            require(end,'missing TSF end')
            tick=int(end[1]); complete=True
        elif not entered:
            begin=re.fullmatch(r'E '+_TICK+r' '+expect,line)
            require(begin,'unexpected TSF entry')
            tick=int(begin[1]); entered=True
            stages.append(dict(stage=expect,begin_qpc=tick))
        else:
            out=re.fullmatch(r'X '+_TICK+r' '+expect+r' status=([a-z-]+) hr=([0-9a-f]{8})',line)
            require(out and out[2] in _NEXT[expect] and ((out[3]!='00000000')==(out[2]=='error')),
                    'unexpected TSF exit, HRESULT or status')
            tick=int(out[1]); entered=False
            stages[-1].update(end_qpc=tick,status=out[2],hr=out[3])
            expect=_NEXT[expect][out[2]]
        require(last<=tick<=upper,'non-monotonic or unrelated TSF timestamp')
        last=tick
    states={s['stage']:s.get('status') for s in stages}
    observed=complete and states.get('Release')=='ok' and (states.get('FlagsBefore')=='active'
             or states.get('FlagsAfter')=='active' and states.get('Deactivate')=='ok')
    return dict(sha256=hashlib.sha256(raw).hexdigest(),hz=hz,begin_qpc=start,last_qpc=last,
                complete=complete,observed=observed,stages=stages)


def read_tsf(path,hz,lower,upper):
    meta=safe(path).stat()
    require(stat.S_ISREG(meta.st_mode) and meta.st_nlink==1 and 0<=meta.st_size<=_MAX,'invalid TSF file')
    with path.open('rb') as f:
        opened=os.fstat(f.fileno())
        require(os.path.samestat(meta,opened) and opened.st_nlink==1,'changed TSF file identity')
        raw=f.read(_MAX+1)
    # The writer appends; live collection may race a just-opened or unfinished line.
    if len(raw)<=_MAX and not raw.endswith(b'\n'):
        return None
    return parse_tsf(raw,hz,lower,upper)


def collect_tsf(session):
    path=session.root/_NAME
    start=session.samples['search-empty']['start_qpc']
    def published():
        session.guard.verify()
        try:
            proof=read_tsf(path,FREQ,start,qpc())
        except FileNotFoundError:
            return None
        if proof and proof['complete']:
            require(proof['observed'],'TSF API result incomplete or unsuccessful')
            return proof
        return None
    proof=until(published,'bounded TSF trace writer',2.)
    session.warm['focus_tsf_trace']=proof
    session.log('warm-focus-tsf',phase='warm',**proof)


def collect_failed_tsf(session):
    # Only after attempted cleanup, never starts another experiment or marks a pass.
    try:
        row=session.samples['search-empty']; gesture=row.get('gesture',{})
        lo=row.get('start_qpc'); source='scene'
        if not lo:
            lo=gesture.get('physical_receipt',{}).get('send_begin_qpc'); source='physical-receipt'
        if not lo:
            lo=gesture.get('physical_failure_diagnostic',{}).get('native_send_shape',{}).get('send_begin_qpc')
            source='failed-native-shape'
        if not lo:
            lo=row.get('dispatch_start_qpc'); source='dispatch-only'
        if type(lo) is not int or lo<=0:
            return
        proof=read_tsf(session.root/_NAME,FREQ,lo,qpc())
        if proof:
            session.warm['focus_tsf_failure_trace']=dict(scope=source,lower_qpc=lo,trace=proof)
    except (OSError,RuntimeError,KeyError,TypeError,ValueError):
        pass # The original guard/scene failure and raw file (if any) remain authoritative.


def audit_tsf(root,report,theme,events):
    enabled=tsf_enabled(report,'warm',theme)
    group=report['themes'][theme]; warm=group['warm_verifier']
    path=root/theme/WARM_STAGE/_NAME
    require(not os.path.lexists(root/theme/COLD_STAGE/_NAME),'unsolicited cold TSF trace')
    rows=[row for row in events if row.get('theme')==theme and row.get('event')=='warm-focus-tsf']
    require('focus_tsf_failure_trace' not in warm,'failed TSF dump is not observed-state evidence')
    if not enabled:
        require('focus_tsf_trace' not in warm and not os.path.lexists(path) and not rows,'unsolicited TSF trace')
        return
    proof=read_tsf(path,report['qpc_hz'],group['scenes']['search-empty']['start_qpc'],warm['completed_qpc'])
    require(proof and proof['complete'] and proof['observed'] and proof==warm.get('focus_tsf_trace')
            and len(rows)==1 and rows[0].get('phase')=='warm'
            and all(type(rows[0].get(k)) is type(v) and rows[0][k]==v for k,v in proof.items())
            and warm['ready_qpc']<=proof['begin_qpc']<=proof['last_qpc']<=rows[0]['qpc']<=warm['completed_qpc'],
            'changed, incomplete or unverified TSF trace receipt')
