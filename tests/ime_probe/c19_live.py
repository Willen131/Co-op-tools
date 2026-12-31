# Purpose: run the isolated C19 native IME point only after explicit launch consent.
# Entry: exercise, then post-drain audit; never reachable from the score matrix.
# Scope: exact clay-light warm search HWND, original shell/birth/GUI queue on WinSta0.
# Ownership: two fixed, independently authenticated batches. No text or clipboard reads.
# Thread: main verifier advances from actual product state; deadline is not a scoring wait.
# Failure: never repair focus, switch IME, send Unicode, or retry input after a failure.
import ctypes as c
import os
import re
import time
from pathlib import Path
import win
from win import U,K,P,D,W,api,check,require
from fixtures import ROOT,SHELL,safe,digest
from screen import FREQ,qpc,pump
from native_ticket import issue,Result
from native_receipt import audit_native

KEY='CoopTools.WU02.C19.ImeState'
def authorized(r,phase,theme):
    uid=r.get('id')
    return (phase=='warm' and theme==r.get('diagnostic_theme')=='clay-light' and r.get('review') is False
        and r.get('release_pass') is False and r.get('diagnostic_point')=='search-empty'
        and r.get('diagnostic_ime_probe')=='observe' and isinstance(uid,str) and
        re.fullmatch(r'[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}',uid) and
        os.environ.get('WU02_IME_NATIVE_RUN')==os.environ.get('WU02_RUN')==uid and
        re.fullmatch(r'[0-9a-f]{64}',os.environ.get('WU02_IME_NATIVE_SHA256','')) is not None)

def exercise(s,hwnd):
    r=s.runlog.report; require(authorized(r,s.phase,s.theme) and s.root==ROOT/'.build/wu02'/r['id']/'clay-light'/'portable',
                               'invalid native IME launch scope')
    shell=safe(s.root/SHELL)
    row=[row for row in r['baseline'] if row['name']==SHELL]
    require(len(row)==1 and shell.stat().st_size==row[0]['size'] and digest(shell)==row[0]['sha256'],'IME shell fingerprint differs')
    pid=s.warm['shell_pid'];birth=s.warm['shell_birth'];tid=s.warm['shell_gui']['tid'];handle,name,stamp=s.procs[pid]
    identity=(hwnd,pid,tid,birth);require(name==SHELL and stamp==birth and s.find('search')==hwnd and hwnd not in (s.screen.anchor,s.screen.target),
                                          'IME search stage does not match the retained product')
    def focus():
        # Do not call members()/guard.verify() while a live ticket owns an evolving clock.
        win.private_input();state=win.gui_state(hwnd)
        require(win.verify_child(handle,pid)==birth and win.foreground()==hwnd and win.is_visible(hwnd) and not win.is_icon(hwnd)
                and win.pidof(hwnd)==pid and state.get('thread')==tid and state.get('active')==state.get('focus')==hwnd
                and win.desktop_name(api(U,'GetThreadDesktop',P,D)(tid))==win.private_desktop
                and (api(U,'GetKeyboardLayout',P,D)(tid) or 0)&0xffff==0x0804 and win.foreground()==hwnd,
                'IME focused HWND, layout, session or process lifetime changed')
        return identity
    dll=safe(ROOT/'.build/wu02/ime-native/wu02_ime_fixed.dll');expected=os.environ['WU02_IME_NATIVE_SHA256']
    require(dll.is_file() and dll.stat().st_nlink==1,'invalid fixed IME DLL path')
    pin=check(api(K,'CreateFileW',P,W,D,D,P,D,D,P)(str(dll),0x80000000,1,None,3,0x00200000,None))
    require(pin!=P(-1).value,'cannot pin IME DLL')
    tickets=[];facts=s.warm['ime_native_attempt']=dict(sha256=expected,pid=pid,tid=tid,birth=birth,hwnd=hwnd,tickets=tickets,attempts=[])
    try:
        require(digest(dll)==expected,'IME DLL fingerprint changed')
        lib=c.WinDLL(str(dll),winmode=0x100|0x800,use_last_error=True)
        fn=lib.Wu02ImeFixedSend
        fn.argtypes=[D,P,P,P,D,D,c.c_uint64,W,D,c.c_uint64,c.POINTER(c.c_uint64),D,c.POINTER(Result)]
        fn.restype=D
        require(digest(dll)==expected,'IME verifier changed during load')
        def stage(n):
            # Deadline is bounded, private, diagnostic only, and separated from first-frame timing.
            end=time.monotonic()+1.8
            while time.monotonic()<end:
                s.guard.verify();focus()
                value=api(U,'GetPropW',P,P,W)(hwnd,KEY) or 0
                if value==n:return
                require(value==n-1,'unexpected native IME observation phase')
                pump();time.sleep(.002)
            require(False,'private native IME phase '+str(n)+' not observed')
        for n in (1,2):
            facts['waiting_for_phase']=n
            stage(n)
            attempt={};facts['attempts'].append(attempt)
            tickets.append(issue(s.guard,n,identity,focus,fn,handle,win.job,shell,attempt))
        facts['waiting_for_phase']=3;stage(3)
        s.guard.verify();facts['received_result_qpc']=qpc()
    finally:
        win.close(pin)

def after_drain(s):
    facts=s.warm['ime_native_attempt'];require(s.report['cleanup'] is True and s.warm['completed_qpc']>s.warm['ready_qpc'],
                                             'no drained IME stage')
    path=safe(s.root/'ime-search-observe.qpc');require(0<path.stat().st_size<=32768 and path.stat().st_nlink==1,
                                                     'missing or redirected IME trace')
    proof=audit_native(path.read_bytes(),FREQ,facts['pid'],facts['tid'],facts['hwnd'],facts['birth'],
                      s.warm['ready_qpc'],s.warm['completed_qpc'],facts['tickets'])
    require(proof['association_protocol']=='sync-before-native-focus',
            'C27 native IME receipt must prove synchronous attachment before focus')
    s.warm['ime_native_proof']=proof
    s.log('ime-native-proof',phase='warm',**proof)
