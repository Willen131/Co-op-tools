# Purpose: run the real standard EDIT before native IME product tickets in the same private Job.
# Entry: exercise, only the existing explicit clay-light native composition point.
# Scope: exact hash-pinned local fixture and sender, never an arbitrary window or key sequence.
# Ownership: owns only the newly started control; no access to external input or clipboard data.
# Thread: one bounded serial control, same guard & last-input chain as the subsequent warm bridge.
# Failure: refuse GPUI input on a failed control; retain stage and counts without text or handles.
import ctypes as c
from contextlib import ExitStack
import os
import re
import subprocess as sp
import time
import win
from fixtures import ROOT,digest,safe
from native_ticket import issue,Result
from screen import pump,qpc
from win import U,K,P,D,W,api,require

KEY='CoopTools.WU02.C33.EditState'
def pin(stack,path,key):
    expected=os.environ.get(key,'')
    require(re.fullmatch(r'[0-9a-f]{64}',expected) is not None,'missing frozen EDIT fixture digest')
    require(safe(path).is_file() and path.stat().st_nlink==1,'invalid EDIT fixture')
    handle=api(K,'CreateFileW',P,W,D,D,P,D,D,P)(str(path),0x80000000,1,None,3,0x00200000,None)
    require(handle not in (None,0,P(-1).value),'cannot pin EDIT fixture')
    stack.callback(win.close,handle)
    require(digest(path)==expected,'private EDIT fixture fingerprint changed')
    return expected

def audit(raw,tickets,closed):
    m=re.fullmatch(rb'C33-EDIT 1 ([1-9][0-9]{0,18}) ([1-9][0-9]{0,18}) ([1-9][0-9]{0,18})\r?\n',raw)
    require(m and len(tickets)==2,'incomplete standard EDIT trace')
    ready,composed,committed=map(int,m.groups())
    a,b=tickets
    require((a['stage'],b['stage'],a['inserted'],b['inserted'])==(1,2,4,2) and
            a['final_tick']==b['prior_tick'] and
            all(a[k]==b[k] for k in ('pid','tid','birth','hwnd')) and
            all(len(t['edges'])==n and all(e['nonce_matched'] is True for e in t['edges'])
                for t,n in ((a,4),(b,2))) and
            ready<=a['send_begin_qpc']<=a['edges'][0]['qpc']<=composed<b['send_begin_qpc']
            <=b['edges'][0]['qpc']<=committed<=closed,'EDIT observations do not match the authenticated input')
    return dict(ready_qpc=ready,composition_qpc=composed,result_qpc=committed,authenticated_edges=[4,2])

def exercise(s):
    facts=s.warm['ime_edit_control']=dict(status='pending',stage='scope',attempts=[])
    try:
        _exercise(s,facts)
    except BaseException as exc:
        # Stable classes only; never exception payloads or arbitrary window data.
        facts.update(status='failed',failure_class=(
            'timeout' if isinstance(exc,(TimeoutError,sp.TimeoutExpired)) else
            'os-error' if isinstance(exc,OSError) else
            'guard-rejected' if isinstance(exc,RuntimeError) else
            'invalid-evidence' if isinstance(exc,ValueError) else 'aborted'))
        raise
def _exercise(s,facts):
    from c19_live import authorized
    require(authorized(s.runlog.report,s.phase,s.theme),'invalid EDIT control scope')
    s.guard.verify();win.private_input();s.screen.check_anchor()
    require(win.job_pids()=={os.getpid()} and s.screen.anchor_pid==os.getpid(),'control requires isolated controller')
    base=ROOT/'.build/wu02/ime-native';exe=base/'wu02_ime_edit.exe';dll=base/'wu02_ime_edit_fixed.dll'
    facts['stage']='pin'
    with ExitStack() as stack:
        facts['exe_sha256']=pin(stack,exe,'WU02_C33_EDIT_EXE_SHA256')
        facts['dll_sha256']=pin(stack,dll,'WU02_C33_EDIT_DLL_SHA256')
        lib=c.WinDLL(str(dll),winmode=0x100|0x800,use_last_error=True);fn=lib.Wu02ImeFixedSend
        fn.argtypes=[D,P,P,P,D,D,c.c_uint64,W,D,c.c_uint64,c.POINTER(c.c_uint64),D,c.POINTER(Result)]
        fn.restype=D
        facts['stage']='launch'
        with sp.Popen([str(exe)],cwd=base,stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.DEVNULL) as child:
            try:
                facts['stage']='identity'
                handle=int(child._handle);pid=child.pid;birth=win.verify_child(handle,pid)
                owned=win.owned_process(pid,exe);stack.callback(win.close,owned)
                require(win.verify_child(owned,pid)==birth,'EDIT executable lifetime differs')
                def grant_identity():
                    win.private_input();s.guard.verify();s.screen.check_anchor()
                    require(win.job_pids()=={os.getpid(),pid} and win.verify_child(handle,pid)==birth
                            and win.verify_child(owned,pid)==birth and child.poll() is None,
                            'unexpected private Job before EDIT control')
                grant_identity()
                facts['stage']='anchor-activation'
                # Same verified self-anchor path as the normal warm bridge, not a foreign-window activation.
                a=s.screen.activate_controller_anchor()
                facts['anchor_activation']={k:a[k] for k in ('observed','clock_matched','message_tag_matched','delivered_qpc')}
                require(a['observed']==2 and a['clock_matched'] is True and a['message_tag_matched'] is True,
                        'unverified EDIT grant anchor activation')
                grant_identity()
                facts['stage']='exact-foreground-grant'
                c.set_last_error(0)
                if not api(U,'AllowSetForegroundWindow',D,D)(pid):
                    denied=c.WinError(c.get_last_error())
                    facts['grant_winerror']=denied.winerror
                    denied.wu02_stage='exact-foreground-grant'
                    raise denied
                facts['grant_qpc']=qpc()
                facts['stage']='handoff'
                child.stdin.write(b'G');child.stdin.flush()
                def poll(find,why):
                    until=time.monotonic()+2.
                    while time.monotonic()<until:
                        s.guard.verify();win.private_input()
                        code=child.poll()
                        require(code is None,'standard EDIT exited '+str(code))
                        value=find()
                        if value:return value
                        pump();time.sleep(.002)
                    require(False,why)
                def candidate():
                    h=win.foreground()
                    if not h or win.pidof(h)!=pid:return 0
                    cls=c.create_unicode_buffer(64)
                    require(win.get_class(h,cls,64)>0 and cls.value.casefold()=='edit','unexpected private control class')
                    return h if api(U,'GetPropW',P,P,W)(h,KEY)==1 else 0
                facts['stage']='phase1-ready'
                facts['waiting_for_phase']=1
                h=poll(candidate,'EDIT did not establish native open Chinese input phase')
                tid=win.gui_state(h).get('thread');identity=(h,pid,tid,birth)
                def focus():
                    win.private_input();state=win.gui_state(h)
                    require(win.verify_child(handle,pid)==birth and win.pidof(h)==pid and win.foreground()==h
                        and win.is_visible(h) and not win.is_icon(h) and state.get('thread')==tid
                        and state.get('active')==state.get('focus')==h
                        and win.desktop_name(api(U,'GetThreadDesktop',P,D)(tid))==win.private_desktop
                        and ((api(U,'GetKeyboardLayout',P,D)(tid) or 0)&0xffff)==0x0804 and win.foreground()==h,
                        'EDIT control lost exact focus, identity or layout')
                    return identity
                tickets=[]
                for n in (1,2):
                    def phase():
                        focus();value=api(U,'GetPropW',P,P,W)(h,KEY)
                        require(value in (n-1,n),'unexpected EDIT phase')
                        return value==n
                    facts['stage']='phase1-ready' if n==1 else 'phase2-composition'
                    facts['waiting_for_phase']=n;poll(phase,'standard EDIT composition not observed')
                    attempt={};facts['attempts'].append(attempt)
                    facts['stage']='phase1-ticket' if n==1 else 'phase2-ticket'
                    tickets.append(issue(s.guard,n,identity,focus,fn,handle,win.job,exe,attempt))
                facts['stage']='phase3-result'
                facts['waiting_for_phase']=3
                def result():
                    focus();return api(U,'GetPropW',P,P,W)(h,KEY)==3
                poll(result,'standard EDIT real result not observed')
                facts['stage']='drain'
                s.guard.verify();focus();closed=qpc()
                require(api(U,'PostMessageW',D,P,D,P,P)(h,0x0010,0,0),'EDIT close refused')
                child.wait(timeout=3)
                require(child.returncode==0,'standard EDIT did not drain normally')
                facts['stage']='audit'
                facts.update(audit(child.stdout.read(192),tickets,closed))
            finally:
                if child.poll() is None:child.kill();child.wait(timeout=3)
                facts['exit_code']=child.returncode
        facts['stage']='restore'
        s.guard.verify();require(win.job_pids()=={os.getpid()},'EDIT Job did not drain')
        # The experiment started from this exact owned anchor; restore only its normal path.
        s.screen.focus();s.guard.verify()
        facts.update(stage='complete',status='passed')

