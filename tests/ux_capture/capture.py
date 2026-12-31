# Purpose: WU02 private UX capture matrix and audit report
# Entry: scripts/run_ux_capture.ps1
# Scope: immutable candidate, explicit baseline, fresh sandbox per palette
# Thread: one supervised session, serial themes
# Ownership: all evidence below .build/wu02/<GUID>
# Failure: preserve raw measurements and unverified cells, never certify release
import sys

sys.dont_write_bytecode = True

import argparse
import ctypes as c
import json
import math
import os
from pathlib import Path
import struct
import traceback
import uuid

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE),str(HERE.parent/'stability_soak')]
import win
import picker_capture
import picker_present
from win import P,D,U,api,require,check
from fixtures import (HOST,SHELL,FILES,THEMES,SCENES,REVIEW_SCENES,BUILD,GOALS,inputs,prepare,validate,safe,pattern,fixture,
                      summarize,usable,scene_content,digest,CAPTURE_PROTOCOL,COLD_STAGE,WARM_STAGE,COLD_ARTIFACTS,BRIDGE_PATH)
import package_release as package
from wait_probe import wait_enabled,audit_wait
from tsf_probe import tsf_enabled,audit_tsf
from package_release import check_region_capture
from screen import Guard,qpc,FREQ,TAG,keyboard,mouse,image
from session import failure,Session,ResultWatch,theme_pixels,born,physical_route,PHYSICAL_ACTIONS,KEYS,BINDINGS,ime_probe_mode,parse_ime_prewarm,read_ime_prewarm,search_probe_enabled,read_ocr_debug_log,read_search_trace
from input_guard import audit_physical_receipt, audit_wu02_unicode_receipt
from visual import ROUTES,nav_center,THEMES as COLORS
import numpy as np


def test_palettes():
    for theme,(color,_) in COLORS.items():
        patch = np.full((400,250,3),240 if theme.endswith('light') else 25,dtype=np.uint8)
        accent = np.array([color&255,(color>>8)&255,color>>16])
        tint = round(240*.95) if theme.endswith('light') else round(25*.94+255*.06)
        for index,route in enumerate(ROUTES):
            y = nav_center(index)
            row = patch.copy()
            row[y-8:y+8,12:15] = accent
            require(not theme_pixels(row,theme,route=route)['matches'],'isolated accent accepted')
            row[y-19:y+19,170:205] = tint
            for other in THEMES:
                require(theme_pixels(row,other,route=route)['matches']==(theme==other),'palette classifier')
            row[y-15:y+15,12:15] = accent
            require(not theme_pixels(row,theme,route=route)['matches'],'stretched frame accepted')


def test(root,rows):
    bad = [dict(row) for row in rows]
    bad[0]['sha256']='0'*64
    for manifest in (bad,rows[:-1],rows[:5]+rows[:1]):
        try:
            validate(root,manifest)
        except RuntimeError:
            continue
        raise RuntimeError('invalid baseline accepted')
    require(qpc()<=qpc() and FREQ>0 and born(-1)>0,'QPC/process creation time')
    keys = keyboard([[17,18,16,67]])
    require(len(keys)==8 and all(len(k)==40 and struct.unpack_from('<Q',k,24)[0]==TAG for k in keys),
            'keyboard ABI')
    require(len(mouse(2))==40 and struct.unpack_from('<Q',mouse(2),32)[0]==TAG,'mouse ABI')
    base = np.asarray(pattern(1280,800,0))[:,:,::-1]
    flat = np.full_like(base,230)
    require(not usable(base,base) and not usable(flat,base),'blank or stale frame accepted')
    patch = flat.copy()
    patch[:480,:960] = np.asarray(fixture('table'))[:,:,::-1]
    require(usable(patch,base) and image(patch).size==(1280,800),'first frame detection')
    test_palettes()
    stats = summarize([dict(scene='f1',ms=v) for v in (1,35,2,3)])
    require(stats['f1']['p50']==2 and stats['f1']['p95']==35 and stats['f1']['limit_met']
            and not stats['f1']['goal_met'] and stats['picker']['limit_met'] is None,'gate statistics')
    require(len(SCENES)==len(set(SCENES)) and set(GOALS)<=set(SCENES),'matrix')
    watch = ResultWatch(root.parent/'offline-observer')
    folder = watch.root/'job-ocr_selftest'
    folder.mkdir()
    tmp = folder/'result.tmp'
    tmp.write_text('{"status":"error","error":"no_text"}',encoding='ascii')
    tmp.rename(folder/'result.json')
    watch.worker.join(2)
    require(watch.completed and watch.result.get('error')=='no_text' and not watch.error,'OCR observer')


# Mirrors Session.observe's live call sites. The OCR result paths intentionally
# save only the single verified frame; the empty result keeps its opening row.
SCREEN_GPUI = {'home','search-empty','search-results','ocr-loading','ocr-text','ocr-empty','clipboard'}
SCREEN_FOCUS = SCREEN_GPUI-{'clipboard'} | {'f1','f1-hover','f1-secondary'}
SCREEN_SETTLE = {'home','search-empty','search-results','clipboard','recorder','f3','f3-toolbar',
                 'f1','f1-hover','f1-secondary','toast'}


def audit_phase_identity(root,report,theme,*,limit=True):
    require(not {'diagnostic_point','diagnostic_ime_probe','diagnostic_search_probe','diagnostic_wait_probe','diagnostic_tsf_probe','debugger_perturbed'}&report.keys(),
            'point is not full matrix evidence')
    return _audit_phase_identity(root,report,theme,limit=limit,point=None)


def _audit_phase_identity(root,report,theme,*,limit,point):
    # Two process cohorts. The cold home is scored only against its own
    # cleanly exited staged host/shell; no warm completion may replace it.
    require(report.get('capture_protocol')==CAPTURE_PROTOCOL,'missing separated live protocol')
    group=report['themes'][theme]
    cold,warm=group['cold_home'],group['warm_verifier']
    home=group['scenes']['home']

    def positive(*values):
        return all(type(v) is int and v>0 for v in values)

    def exited(row):
        return (positive(row.get('pid'),row.get('creation'),row.get('exit_time_ns'))
                and row.get('running') is False and type(row.get('exit_code')) is int
                and row['exit_code']==0 and row.get('exit_hex')=='0x00000000')

    def cohort(rows,steps,host_pid,shell_pid):
        require(isinstance(rows,list) and rows and isinstance(steps,dict),'missing process cohort')
        require(all(row.get('image') in FILES and exited(row) for row in rows),
                'unknown or abnormal product process')
        ids={row['pid'] for row in rows}
        require(len(ids)==len(rows),'duplicate process PID')
        hosts=[row for row in rows if row['image']==HOST]
        shells=[row for row in rows if row['image']==SHELL]
        require(len(hosts)==len(shells)==1 and hosts[0]['pid']==host_pid
                and shells[0]['pid']==shell_pid and host_pid!=shell_pid,'unverified host/shell cohort')
        expected={'clipboard','shutdown','job_drained','targets','stage_final','guard_final'}|{f'process_{pid}' for pid in ids}
        require(expected<=steps.keys() and all(v is True for v in steps.values()),'unverified cohort cleanup')
        for row in rows:
            if 'retired_while_running' in row or 'retired_qpc' in row:
                require(row['image']=='CoopTools_KeyGuard.exe' and row.get('retired_while_running') is True
                        and positive(row.get('retired_qpc')),'unverified guard retirement')
        return ids,hosts[0],shells[0]

    require(cold.get('stage')==COLD_STAGE and warm.get('stage')==WARM_STAGE
            and cold.get('cleanup') is True and group.get('cleanup') is True,'cold/warm staging or cleanup')
    cold_ids,_,cold_shell=cohort(cold['processes'],cold['cleanup_steps'],cold['host_pid'],cold['shell_pid'])
    warm_ids,warm_host,warm_shell=cohort(group['processes'],group['cleanup_steps'],warm['host_pid'],warm['shell_pid'])
    birth_start=cold['launch_unix_ns']
    birth_end=cold['completed_unix_ns']
    require(positive(birth_start,birth_end) and birth_start<birth_end,'cold process clock')
    for row in cold['processes']:
        created=(row['creation']-116444736000000000)*100
        # FILETIME has 100 ns units. Only one tick of clock rounding is allowed.
        require(birth_start<=created+100 and created<=row['exit_time_ns']<=birth_end,
                'cold process outside launch/exit evidence')
    require(positive(cold['stage_verified_qpc'],cold['launch_qpc'],home['first_qpc'],
                     home['settled_qpc'],cold['completed_qpc'],warm['stage_verified_qpc'],
                     warm['bridge_launch_qpc'],warm['ready_qpc'],warm['completed_qpc'])
            and cold['stage_verified_qpc']<=cold['launch_qpc']==home['start_qpc']
            <home['first_qpc']<home['settled_qpc']<cold['completed_qpc']
            <warm['stage_verified_qpc']<=warm['bridge_launch_qpc']<warm['ready_qpc']<warm['completed_qpc'],
            'cold launch/home/drain versus warm readiness timing')
    require(home['action']==[HOST] and home['pid']==home['matched_pid']==cold_shell['pid']
            and type(home.get('ms')) in (int,float) and home['ms']>0 and not home.get('timeout'),
            'unverified cold home')
    from gates import cold_start
    cold_stage=package.checked(root,theme+'/'+COLD_STAGE,True)
    proof=cold_start.audit(cold['cold_start'],cold_stage,cold_shell['pid'],cold_shell['creation'],
                           cold['launch_qpc'],home['first_qpc'],report['qpc_hz'],limit=limit)
    require(proof['fresh_copy_total_ms']==home['ms'] and positive(home.get('matched_qpc'))
            and proof['entry_qpc']<=home['matched_qpc']<=home['first_qpc'],
            'unverified fresh-copy duration or cold shell/window clock')
    bridge=warm['bridge_exit']
    bridge_pid=warm['bridge_pid']
    require(warm['protocol']==1 and warm['bridge_path']==BRIDGE_PATH
            and isinstance(warm.get('bridge_sha256'),str)
            and len(warm['bridge_sha256'])==64 and all(k in '0123456789abcdef' for k in warm['bridge_sha256'])
            and positive(warm['bridge_size'],bridge_pid,warm['bridge_birth'])
            and bridge['image']=='coop_physical_verifier.exe' and exited(bridge)
            and bridge['pid']==bridge_pid and bridge['creation']==warm['bridge_birth']
            and warm_host['creation']==warm['host_birth'] and warm_shell['creation']==warm['shell_birth']
            and warm['bridge_birth']<=warm['host_birth']<=warm['shell_birth'],
            'unverified warm verifier process identity')
    target=group['target']
    cold_target=cold['target']
    controller=target['pid']
    a=warm['anchor_rect']
    require(positive(controller,warm['anchor_hwnd']) and cold_target['pid']==controller
            and cold_target.get('anchor_pid',controller)==controller
            and target['anchor_pid']==bridge_pid and target['anchor']==warm['anchor_hwnd']
            and target['anchor_rect']==a and isinstance(a,(list,tuple)) and len(a)==4
            and all(type(x) is int for x in a) and a[2]-a[0]==a[3]-a[1]==32
            and not cold_ids & warm_ids and bridge_pid not in cold_ids|warm_ids|{controller}
            and controller not in cold_ids|warm_ids,'cross-phase process or anchor identity')
    audit_anchor_grant(root,theme,warm,target,report['qpc_hz'])
    audit_shell_gui(root,theme,warm,target)
    audit_ime_prewarm(root,report,theme)
    audit_ocr_debugger(root,report,theme,point)
    audit_search_trace(root,report,theme)
    events=list(ledger_rows(root))
    audit_wait(root,report,theme,events)
    audit_tsf(root,report,theme,events)
    audit_product_handoffs(root,theme,group,point=point)
    if point in (None,'search-results','ocr-after-search'):
        audit_search_unicode(root,report,theme)
    else:
        require(not any(e.get('mode')=='wu02-fixed-unicode' or 'unicode_receipt' in e
                        for e in ledger_rows(root)),'unexpected Unicode dispatch in activation-only point')
    for name,row in group['scenes'].items():
        if name=='home':
            continue
        require(positive(row.get('start_qpc')) and warm['ready_qpc']<row['start_qpc']<warm['completed_qpc'],
                'scene outside warm verifier lifetime')
        for key in ('first_qpc','settled_qpc','copy_end_qpc','observed_qpc'):
            if row.get(key) is not None:
                require(type(row[key]) is int and row['start_qpc']<=row[key]<warm['completed_qpc'],
                        'scene evidence outside warm verifier lifetime')
    return proof


def ledger_rows(root):
    with safe(root/'events.jsonl').open(encoding='utf8') as stream:
        for line in stream:
            row=package.parse(line.encode('utf8'))
            require(isinstance(row,dict),'invalid WU02 event row')
            yield row


def read_input_events(root):
    return [row for row in ledger_rows(root) if row.get('event')=='input' and
            (row.get('mode')=='physical-ticket' or 'physical_receipt' in row)]


def audit_shell_gui(root,theme,warm,target):
    # Replay the first observable hidden shell USER window on this private
    # desktop. The independent ledger event is before ready and all gestures.
    g=warm['shell_gui']
    rows=[r for r in ledger_rows(root) if r.get('theme')==theme and r.get('event')=='warm-shell-gui']
    require(set(g)=={'hwnd','pid','tid','birth','hidden','queue','same_desktop','probe_qpc','observed_qpc','empty_samples'}
            and all(type(g[k]) is int and g[k]>0 for k in ('hwnd','pid','tid','birth','probe_qpc','observed_qpc'))
            and all(g[k] is True for k in ('hidden','queue','same_desktop'))
            and type(g['empty_samples']) is int and g['empty_samples']>=0
            and (g['pid'],g['birth'])==(warm['shell_pid'],warm['shell_birth'])
            and g['hwnd'] not in (warm['anchor_hwnd'],target['hwnd']) and len(rows)==1
            and rows[0].get('phase')=='warm' and type(rows[0].get('qpc')) is int
            and {k for k in rows[0] if k not in ('phase','theme','event','qpc')}==set(g)
            and all(type(rows[0][k]) is type(v) and rows[0][k]==v for k,v in g.items())
            and warm['exact_grant_qpc']<g['probe_qpc']<=g['observed_qpc']<=rows[0]['qpc']<warm['ready_qpc'],
            'unverified warm product GUI queue')


def audit_ime_prewarm(root,report,theme):
    mode=ime_probe_mode(report,'warm',theme)
    warm=report['themes'][theme]['warm_verifier']
    path=root/theme/WARM_STAGE/'ime-prewarm.qpc'
    events=[e for e in ledger_rows(root) if e.get('theme')==theme and e.get('event')=='warm-ime-prewarm']
    if mode is None:
        require('ime_prewarm' not in warm and 'ime_prewarm_check' not in warm and not events
                and not path.exists(),'unsolicited IME prewarm evidence')
        return
    marker=warm['ime_prewarm_check']
    require(set(marker)=={'path','observed_qpc','status'} and marker['path']==WARM_STAGE+'/ime-prewarm.qpc'
            and marker['status']=='verified' and type(marker['observed_qpc']) is int
            and warm['exact_grant_qpc']<marker['observed_qpc']<warm['ready_qpc'],
            'unverified IME prewarm boundary')
    proof=read_ime_prewarm(path,mode,report['qpc_hz'],warm['exact_grant_qpc'],marker['observed_qpc'])
    # The fixed file and original event must agree on the complete receipt;
    # do not allow one rehashed summary to substitute for the other.
    def canonical(row): return json.dumps(row,sort_keys=True,allow_nan=False)
    require(canonical(proof)==canonical(warm['ime_prewarm']) and len(events)==1
            and events[0].get('phase')=='warm' and type(events[0].get('qpc')) is int
            and marker['observed_qpc']<=events[0]['qpc']<warm['ready_qpc']
            and canonical({k:v for k,v in events[0].items() if k not in ('event','theme','phase','qpc')})==
                canonical(dict(observed_qpc=marker['observed_qpc'],**proof)),
            'unverified IME prewarm ledger')


def audit_search_trace(root,report,theme):
    enabled=search_probe_enabled(report,'warm',theme)
    warm=report['themes'][theme]['warm_verifier']
    path=root/theme/WARM_STAGE/'search-input.qpc'
    if not enabled:
        require('search_input_trace' not in warm and not path.exists(),'unsolicited search trace evidence')
        return
    proof=read_search_trace(path,report['qpc_hz'],warm['ready_qpc'],warm['completed_qpc'])
    require(proof==warm['search_input_trace'],'changed search-input ring receipt')


def audit_ocr_debugger(root,report,theme,point):
    warm=report['themes'][theme]['warm_verifier']
    path=root/theme/'ocr-host-exception.log'
    rows=[e for e in ledger_rows(root) if e.get('theme')==theme and
          e.get('event') in ('ocr-host-observer-start','ocr-host-observer-stop')]
    if point!='ocr-after-search':
        require('ocr_host_observer' not in warm and not rows and not path.exists(),
                'unsolicited debugger evidence')
        return
    p=warm['ocr_host_observer']
    require(report.get('debugger_perturbed') is True and p['perturbed'] is True
            and p['dll_path']=='.build/wu02/native/wu02_ocr_host_observer.dll'
            and isinstance(p['dll_sha256'],str) and len(p['dll_sha256'])==64
            and all(ch in '0123456789abcdef' for ch in p['dll_sha256'])
            and type(p['dll_size']) is int and p['dll_size']>0 and p['log_path']=='ocr-host-exception.log'
            and p['host_pid']==warm['host_pid'] and p['host_birth']==warm['host_birth']
            and p['start_status']==p['stop_status']==0,'unverified exact observer DLL or attach')
    scenes=report['themes'][theme]['scenes']
    receipt=read_ocr_debug_log(path,p['host_pid'],p['host_birth'],p['start_call_qpc'],p['stop_return_qpc'])
    require(receipt==p['receipt'] and receipt['terminal']=='detach status=0'
            and warm['ready_qpc']<=p['start_call_qpc']<=receipt['attach_qpc']<=p['start_return_qpc']
            <scenes['search-empty']['start_qpc']<scenes['ocr-loading']['start_qpc']
            <=scenes['ocr-text']['first_qpc']<scenes['ocr-empty']['request_qpc']
            <=scenes['ocr-empty']['first_qpc']<=p['stop_call_qpc']<=receipt['terminal_qpc']
            <=p['stop_return_qpc']<warm['completed_qpc'],'unverified original observer and scene clocks')
    require([r.get('event') for r in rows]==['ocr-host-observer-start','ocr-host-observer-stop']
            and all(r.get('phase')=='warm' for r in rows),'missing or duplicate observer ledger')
    start={k:v for k,v in p.items() if k not in ('stop_call_qpc','stop_status','stop_return_qpc','receipt')}
    require({k:v for k,v in rows[0].items() if k not in ('event','theme','phase','qpc')}==start
            and {k:v for k,v in rows[1].items() if k not in ('event','theme','phase','qpc')}==p
            and p['start_return_qpc']<=rows[0]['qpc']<scenes['search-empty']['start_qpc']
            and p['stop_return_qpc']<=rows[1]['qpc']<warm['completed_qpc'],
            'changed observer ledger')


def audit_anchor_grant(root,theme,warm,target,hz):
    # This is an ordinary tagged fixture move and down/up on the controller's
    # OWN window before the grant. It must never count as a native product key.
    proof=warm['anchor_activation']
    begin,grant=warm['gui_ready_qpc'],warm['exact_grant_qpc']
    moved,clicked,delivered=(proof[k] for k in ('move_qpc','click_qpc','delivered_qpc'))
    r=warm['anchor_rect']
    def integer(v): return type(v) is int
    require(all(integer(v) and v>0 for v in (begin,moved,clicked,delivered,grant,proof['hwnd'],proof['pid']))
            and warm['bridge_launch_qpc']<begin<=moved<=clicked<=delivered<=grant<warm['ready_qpc']
            and proof['mode']=='tagged-controller-anchor-click' and proof['pid']==target['pid']
            and proof['hwnd'] not in (target['hwnd'],warm['anchor_hwnd'])
            and proof['point']==[(r[0]+r[2])//2,(r[1]+r[3])//2]
            and integer(proof['tick']) and 0<=proof['tick']<=0xffffffff
            and proof['observed']==2 and proof['clock_matched'] is True and proof['message_tag_matched'] is True,
            'unverified controller anchor handoff')
    # Only the two ledger sends and one delivered-message record may evidence
    # this interval. An appended duplicate or missing persisted delivery fails.
    subset=[v for v in ledger_rows(root) if v.get('theme')==theme and v.get('phase')=='warm' and
            (v.get('event')=='warm-anchor-activation' or
             (v.get('event')=='input' and integer(v.get('qpc')) and begin<=v['qpc']<=grant))]
    require([v['event'] for v in subset]==['input','input','warm-anchor-activation'],
            'missing or duplicate controller anchor ledger events')
    move,click,ack=subset
    require(moved<=move['qpc']<=clicked<=click['qpc']<=delivered<=ack['qpc']<=grant
            and {k:v for k,v in ack.items() if k not in ('event','phase','theme','qpc')}==proof,
            'controller anchor delivery differs from ledger')
    for row,count,issued in ((move,1,moved),(click,2,clicked)):
        keys=('hwnd','pid','mouse','keyboard','expected','sent','observed','before_tick','tick','after_tick',
              'marker','qpc_ns','send_return_ns')
        require(all(integer(row.get(k)) for k in keys) and (row['hwnd'],row['pid'])==(proof['hwnd'],proof['pid'])
                and row['mouse']==row['sent']==row['observed']==row['expected']==count and row['keyboard']==0
                and row.get('error') is None and not row.get('failure') and 'physical_receipt' not in row
                and row['clock_matched'] is True and 0<=row['tick']==row['after_tick']<=0xffffffff
                and 0<row['marker']<=0xffffffff and row['input_timing']['phase']=='matched'
                and begin*10**9//hz<=row['qpc_ns']<=issued*10**9//hz<=row['send_return_ns']<=row['qpc']*10**9//hz,
                'unverified controller mouse hook or clock')
    require(all(integer(proof.get(k)) for k in ('move_marker','marker','move_tick'))
            and move['marker']==proof['move_marker']!=click['marker']==proof['marker']
            and click['before_tick']==move['after_tick']==proof['move_tick'] and click['tick']==proof['tick'],
            'unbound anchor move/click receipts')


def audit_product_handoffs(root,theme,group,*,point=None):
    # The native foreground owner cedes only to the retained GPUI shell.
    # For search, the grant belongs to the original physical ticket (no send
    # replay). For OCR, it must precede the original IPC timing and ack.
    # Success is either a real exact-PID grant or, for search only, natural
    # preexisting shell focus corroborated by the subsequently captured HWND.
    warm,scenes=group['warm_verifier'],group['scenes']
    rows=[r for r in ledger_rows(root) if r.get('theme')==theme and r.get('event')=='foreground-handoff']
    pregrant={'pregrant_status','pregrant_winerror','pregrant_target_pid','pregrant_prepare_sequence',
              'pregrant_target_birth','pregrant_owner_anchor','pregrant_qpc'}
    expected=[]
    require(point in (None,'search-empty','search-results','ocr-first','ocr-after-search'),'unknown handoff point')
    if point!='ocr-first':
        expected.append(('search-empty',1,scenes['search-empty']))
    if point in (None,'ocr-first','ocr-after-search'):
        expected.append(('ocr-loading',2,scenes['ocr-loading']))
    if point in (None,'ocr-after-search'):
        expected.append(('ocr-empty',2,scenes['ocr-empty']['opening']))
    require([r.get('scene') for r in rows]==[name for name,_,_ in expected],
            'missing or duplicate GPUI product foreground handoff')
    for (name,mode,scene),event in zip(expected,rows):
        handoff=scene['foreground_handoff']
        require(set(handoff)=={'mode','status','target_pid','winerror','target_birth','owner_anchor',
                               'foreground_hwnd','grant_qpc','receipt_qpc'} | pregrant
                and all(type(v) is int for v in handoff.values()) and handoff['mode']==mode
                and handoff['target_pid']==warm['shell_pid']==scene['pid']==scene['matched_pid']
                and handoff['target_birth']==warm['shell_birth'] and handoff['winerror']==0
                and handoff['owner_anchor']==warm['anchor_hwnd']
                and handoff['foreground_hwnd']>0 and handoff['status'] in ((0,1) if mode==1 else (0,))
                and event.get('phase')=='warm' and type(event.get('qpc')) is int
                and json.dumps({k:v for k,v in event.items() if k not in ('event','theme','phase','scene','qpc')},
                               sort_keys=True,allow_nan=False)==json.dumps(handoff,sort_keys=True,allow_nan=False)
                and warm['ready_qpc']<handoff['grant_qpc']<=event['qpc']<=scene['first_qpc']<warm['completed_qpc'],
                'unverified exact product shell grant or handoff ledger')
        if handoff['status']==0:
            require(handoff['foreground_hwnd']==handoff['owner_anchor'],'unexpected foreground grant owner')
        else:
            require(handoff['foreground_hwnd']==scene['hwnd']==scene['foreground']==scene['matched_hwnd']
                    and handoff['foreground_hwnd']!=handoff['owner_anchor'],
                    'unverified natural search focus at native handoff')
        if mode==1:
            gesture=scene['gesture']
            receipt=gesture['physical_receipt']
            inputs=[e for e in read_input_events(root) if e.get('theme')==theme and
                    e.get('marker')==gesture['marker']]
            require(len(inputs)==1 and inputs[0]['phase']=='warm'
                    and handoff['receipt_qpc']==receipt['receipt_qpc']
                    and handoff['pregrant_status']==handoff['pregrant_winerror']==0
                    and handoff['pregrant_target_pid']==handoff['target_pid']
                    and handoff['pregrant_target_birth']==handoff['target_birth']
                    and handoff['pregrant_owner_anchor']==handoff['owner_anchor']
                    and handoff['pregrant_prepare_sequence']==receipt['prepare_sequence']
                    and warm['ready_qpc']<handoff['pregrant_qpc']<=receipt['send_begin_qpc']==scene['start_qpc']
                    <=receipt['send_end_qpc']<=handoff['receipt_qpc']<=handoff['grant_qpc']
                    <=inputs[0]['qpc']<event['qpc'],
                    'search pregrant or postgrant not bound to the original verified physical send')
        else:
            require(all(handoff[k]==0 for k in pregrant)
                    and handoff['receipt_qpc']==0 and event['qpc']<=scene['start_qpc']<=scene['ack_qpc']<=scene['first_qpc'],
                    'OCR grant not proved before original IPC request')


def audit_search_unicode(root,report,theme):
    # Keep the fixed 18-edge UTF-16 batch independent of the five native
    # chords. Reconstruct its canonical hook/clock proof, then require its
    # original warm input event (not a second send or a report-only summary).
    group=report['themes'][theme]
    warm,scenes=group['warm_verifier'],group['scenes']
    empty,row=scenes['search-empty'],scenes['search-results']
    gesture=row['gesture']
    hwnd,pid=row['hwnd'],row['pid']
    hz=report['qpc_hz']
    require(all(type(v) is int and v>0 for v in (hwnd,pid,hz))
            and hwnd==row['matched_hwnd']==row['foreground']==empty['hwnd']==empty['matched_hwnd']==empty['foreground']
            and pid==row['matched_pid']==empty['pid']==empty['matched_pid']==warm['shell_pid']
            and row['focus_seen'] is True and empty['focus_seen'] is True
            and row['action']=='unicode wuxsample','unverified fixed Unicode search window')
    proof=audit_wu02_unicode_receipt(gesture['unicode_receipt'],(hwnd,pid))
    timing=gesture['input_timing']
    require(set(gesture)=={'hwnd','pid','mode','before_tick','tick','expected','keyboard','mouse','qpc_ns',
                          'sent','after_tick','clock_matched','observed','unicode_receipt','input_timing'}
            and all(type(gesture[k]) is int for k in ('hwnd','pid','before_tick','tick','expected','keyboard','mouse',
                                                       'qpc_ns','sent','after_tick','observed'))
            and (gesture['hwnd'],gesture['pid'])==(hwnd,pid)
            and gesture['mode']=='wu02-fixed-unicode' and gesture['tick']==gesture['mouse']==0
            and gesture['expected']==gesture['keyboard']==gesture['sent']==gesture['observed']==18
            and gesture['before_tick']==proof['prior_tick'] and gesture['after_tick']==proof['final_tick']
            and gesture['clock_matched'] is True and gesture['qpc_ns']==proof['send_begin_qpc']*10**9//hz
            and json.dumps(timing,sort_keys=True,allow_nan=False)==json.dumps(dict(phase='matched',
                clock_transitions=proof['clock_transitions'],edges=proof['edges']),sort_keys=True,allow_nan=False),
            'unverified fixed Unicode observer proof')
    candidates=[e for e in ledger_rows(root) if e.get('mode')=='wu02-fixed-unicode' or 'unicode_receipt' in e]
    require(all(e.get('theme') in capture_themes(report) for e in candidates),
            'foreign fixed Unicode observer evidence')
    events=[e for e in candidates if e.get('theme')==theme]
    require(len(events)==1,'missing or duplicate fixed Unicode input event')
    e=events[0]
    require(e.get('event')=='input' and e.get('phase')=='warm' and 'error' in e and e['error'] is None
            and json.dumps({k:v for k,v in e.items() if k not in ('event','theme','phase','qpc','error')},
                           sort_keys=True,allow_nan=False)==json.dumps(gesture,sort_keys=True,allow_nan=False),
            'unverified fixed Unicode input ledger')
    clocks=(warm['ready_qpc'],empty['settled_qpc'],empty['observation_end_qpc'],row['unicode_call_entry_qpc'],
            row['start_qpc'],proof['send_end_qpc'],proof['receipt_qpc'],e['qpc'],row['first_qpc'],warm['completed_qpc'])
    require(all(type(v) is int and v>0 for v in clocks)
            and clocks[0]<clocks[1] and clocks[1]<=clocks[2]<=clocks[3]<=clocks[4]==proof['send_begin_qpc']
            <=clocks[5]<=clocks[6]<=clocks[7]<=clocks[8]<clocks[9] and clocks[4]<clocks[8],
            'fixed Unicode receipt not bound to the original search input and first frame')


def audit_physical_scenes(root,report,theme):
    require(not {'diagnostic_point','diagnostic_ime_probe','diagnostic_search_probe','diagnostic_wait_probe','diagnostic_tsf_probe','debugger_perturbed'}&report.keys(),
            'point is not full physical matrix evidence')
    return _audit_physical_scenes(root,report,theme,('search-empty','clipboard','f3','f1','picker'))


def audit_post_confirm_focus(record,proof,warm,hwnd,event_qpc,hz):
    require(type(record) is dict and set(record)=={'samples'} and type(record['samples']) is list
            and 2<=len(record['samples'])<=32 and proof['recipe']==1 and type(hz) is int and hz>0,
            'invalid post-confirm focus receipt')
    rows=record['samples']; previous=proof['receipt_qpc']; previous_tick=proof['validated_tick64']
    limit=proof['send_begin_qpc']+15*hz//1000
    common={'kind','begin_qpc','end_qpc','tick64','clock_tick'}
    for i,row in enumerate(rows):
        kind=row.get('kind'); final=i==len(rows)-1
        require(kind in (('search-focused',) if final else ('no-foreground','search-null-focus'))
                and set(row)==common|(set() if kind=='no-foreground' else {'hwnd','pid','birth','thread'})
                and all(type(v) is int for k,v in row.items() if k!='kind')
                and previous<=row['begin_qpc']<=row['end_qpc']<=min(limit,event_qpc)
                and previous_tick<=row['tick64']<proof['expiry_tick64']
                and row['clock_tick']==proof['observed_final_tick'],
                'changed or late post-confirm focus sample')
        if kind!='no-foreground':
            require(row['hwnd']==hwnd and hwnd>0 and row['pid']==warm['shell_pid']
                    and row['birth']==warm['shell_birth'] and row['thread']==warm['shell_gui']['tid'],
                    'post-confirm search target identity differs')
        previous=row['end_qpc'];previous_tick=row['tick64']


def _audit_physical_scenes(root,report,theme,order):
    # A screen frame alone can't prove a fixed native gesture. Corroborate
    # all five exact recipes with the observer event ledger and the separate
    # retained host's real fresh routing log; never trust guessed bitmap bits.
    group=report['themes'][theme]
    warm=group['warm_verifier']
    ident=(warm['bridge_pid'],warm['host_pid'],warm['shell_pid'],warm['anchor_hwnd'])
    hz=report['qpc_hz']
    require(type(hz) is int and hz>0,'invalid physical route clock')
    require(group.get('host_routing')==WARM_STAGE+'/data/hotkey-diag.log','invalid actual host log path')
    log=safe(root/theme/WARM_STAGE/'data/hotkey-diag.log')
    require(group.get('host_routing_sha256')==digest(log),'changed host route log')
    lines=log.read_text(encoding='ascii').splitlines()
    events=[e for e in read_input_events(root) if e.get('theme')==theme]
    require(len(events)==len(order),'missing or duplicate physical observer events')
    previous_seq=0
    previous_qpc=warm['ready_qpc']
    markers=set()
    for name,event in zip(order,events):
        row=group['scenes'][name]
        action,_,invoker=PHYSICAL_ACTIONS[name]
        gesture=row['gesture']
        proof=audit_physical_receipt(gesture['physical_receipt'],action,ident)
        start=row['start_qpc']
        end=row['observation_end_qpc']
        seq=proof['prepare_sequence']
        n=proof['raw_observed']+proof['mask_observed']
        require(row['action']==KEYS[name] and row['binding']==BINDINGS[name][0]
                and row['bound'] is True and row['hook_rearmed'] is True
                and row['anchor']==ident[3] and row['host_pid']==ident[1]
                and all(type(x) is int for x in (start,end,row['binding_qpc'],row['dispatch_start_qpc'],event['qpc']))
                and previous_qpc<row['binding_qpc']<=row['dispatch_start_qpc']<=start==proof['send_begin_qpc']
                <=proof['send_end_qpc']<=proof['receipt_qpc']<=event['qpc']<=end<warm['completed_qpc']
                and seq>previous_seq,'unverified physical dispatch identity/timing')
        require(type(gesture['marker']) is int and gesture['marker']>0 and gesture['marker'] not in markers
                and gesture['mode']=='physical-ticket' and gesture['pid']==ident[0] and gesture['hwnd']==ident[3]
                and gesture['before_tick']==proof['native_before_tick']
                and gesture['tick']==(proof['raw_stamp_tick64']&0xffffffff)
                and gesture['after_tick']==proof['observed_final_tick'] and gesture['clock_matched'] is True
                and gesture['qpc_ns']==start*10**9//hz and gesture['mouse']==0
                and all(type(gesture[k]) is int and gesture[k]==n for k in ('expected','keyboard','sent','observed'))
                and event.get('mode')=='physical-ticket' and event.get('phase')=='warm'
                and event.get('error') is None and all(event.get(k)==v for k,v in gesture.items()),
                'unverified or mismatched physical observer ledger')
        require('post_confirm_focus_attempt' not in event and 'post_confirm_focus_attempt' not in gesture
                and ('post_confirm_focus' in event)==('post_confirm_focus' in gesture),
                'incomplete or missing post-confirm focus ledger')
        if 'post_confirm_focus' in gesture:
            require(name=='search-empty','unexpected physical focus recovery')
            audit_post_confirm_focus(gesture['post_confirm_focus'],proof,warm,row['matched_hwnd'],event['qpc'],hz)
        route=physical_route(lines,name,start*10**6//hz,end*10**6//hz)
        invokes=[r for r in route if r['stage'] in ('message','hook_message')]
        require(row.get('host_route')==route and len(invokes)==1 and invokes[0]['ok'] is True
                and not any(r['stage']=='reject' for r in route)
                and (invokes[0]['stage']=='message' or proof['raw_receipt'][invoker]&1),
                'unverified actual host route or fallback invoking key')
        if name=='search-empty':
            # Re-read the actual retained host log, in clock order. The
            # exact single-shell pregrant must precede both host pipe edges.
            pre=group['scenes'][name]['foreground_handoff']['pregrant_qpc']
            writes=[r for r in route if r['stage']=='pipe_write']
            dones=[r for r in route if r['stage']=='pipe_done']
            require(len(writes)==len(dones)==1 and writes[0]['ok'] is True and dones[0]['ok'] is True
                    and pre*10**6//hz<=invokes[0]['t_us']<=writes[0]['t_us']<=dones[0]['t_us']
                    and route.index(invokes[0])<route.index(writes[0])<route.index(dones[0]),
                    'missing or out-of-order search pregrant versus actual host pipe route')
        markers.add(gesture['marker'])
        previous_seq,previous_qpc=seq,start


def audit_screen_scene(root,report,theme,name):
    """Read-only replay of a Session.observe screen result and owned process."""
    from io import BytesIO
    from PIL import Image

    group = report['themes'][theme]
    scenes = group['scenes']
    cold_home = name=='home' and report.get('mode')=='live' and not report.get('review')
    if cold_home:
        require(report.get('capture_protocol')==CAPTURE_PROTOCOL,'missing separated home evidence')
    processes = group['cold_home']['processes'] if cold_home else group['processes']
    artifact_dir = theme+'/'+COLD_ARTIFACTS if cold_home else theme
    hz = report['qpc_hz']
    require(type(hz) is int and hz>0,'invalid capture clock')
    layer = 'GPUI' if name in SCREEN_GPUI else 'native'
    image_name = SHELL if name in SCREEN_GPUI else HOST

    def geometry(box):
        require(isinstance(box,(tuple,list)) and len(box)==4 and all(type(v) is int for v in box),
                'invalid capture bounds')
        x,y,r,b = box
        require(0<=x<r and 0<=y<b and min(r-x,b-y)>=16 and (r-x)*(b-y)<=40_000_000,
                'invalid capture dimensions')
        return r-x,b-y

    def png(row,key,suffix,box):
        proof = row.get(key)
        filename = name+suffix+'.png'
        require(isinstance(proof,dict) and proof.get('name')==filename,'unexpected PNG filename')
        raw = package.Entry.read(package.checked(root,artifact_dir+'/'+filename)).content()
        require(package.digest(raw)==proof.get('sha256'),'changed PNG')
        size = geometry(box)
        with Image.open(BytesIO(raw)) as frame:
            require(frame.format=='PNG' and frame.mode=='RGB' and frame.size==size,'invalid PNG geometry')
            frame.verify()
        # Verify checks integrity; a second decode also detects truncated IDAT.
        with Image.open(BytesIO(raw)) as frame:
            frame.load()
            if cold_home and key=='file-first':
                # Timing is for the FIRST composed content, not the later settled
                # sidebar. Replay the same live content oracle on its actual
                # first PNG and independently retained, full desktop background.
                target=group['cold_home']['target']['file']
                require(target.get('name')=='target.png','invalid cold baseline filename')
                baseline=package.Entry.read(package.checked(root,artifact_dir+'/target.png'))
                require(baseline.sha256==target['sha256'],'changed cold baseline')
                with Image.open(BytesIO(baseline.content())) as bg:
                    x,y,r,b=box
                    require(bg.format=='PNG' and bg.mode=='RGB' and r<=bg.width and b<=bg.height
                            and bg.width*bg.height<=40_000_000,'invalid cold baseline dimensions')
                    before=np.asarray(bg.crop((x,y,r,b)))[:,:,::-1]
                require(scene_content('home',np.asarray(frame)[:,:,::-1],before,row['dpi'],COLORS[theme][0]),
                        'cold first frame contains no verified home content')
            if name=='home' and key=='file':
                # Session records this classifier on the settled composed BGR
                # frame. Replay it on the same persisted RGB PNG and geometry;
                # neither a claimed matches bit nor a rehashed lookalike suffices.
                origin = row.get('client_offset')
                require(isinstance(origin,(tuple,list)) and len(origin)==2
                        and all(type(v) is int and 0<=v<dim for v,dim in zip(origin,size))
                        and row['dpi']<=0xffffffff,'invalid home client offset or DPI')
                proof = theme_pixels(np.asarray(frame)[:,:,::-1],theme,row['dpi'],origin)
                require(proof.get('matches') is True and proof==row.get('theme_pixels'),
                        'unverified home final theme pixels')

    def observed(row,settled,suffix=''):
        pid,hwnd = row.get('pid'),row.get('hwnd')
        process = [p for p in processes if p['pid']==pid]
        start,matched,first = (row.get(k) for k in ('start_qpc','matched_qpc','first_qpc'))
        require(row.get('scene')==name and row.get('source')=='screen SRCCOPY|CAPTUREBLT'
                and row.get('layer')==layer and type(row.get('wda')) is int and row['wda']==0
                and 'submission' not in row and not row.get('timeout')
                and all(row.get(k) is True for k in ('visible','matched','content_seen'))
                and type(pid) is int and pid>0 and pid==row.get('matched_pid')
                and type(hwnd) is int and hwnd>0 and hwnd==row.get('matched_hwnd')
                and len(process)==1 and process[0]['image']==image_name and process[0]['running'] is False
                and type(process[0].get('exit_code')) is int and process[0]['exit_code']==0
                and type(process[0].get('creation')) is int and process[0]['creation']>0
                and type(row.get('dpi')) is int and row['dpi']>0 and type(row.get('samples')) is int and row['samples']>0
                and all(type(t) is int and t>0 for t in (start,matched,first))
                and start<=matched<=first and start<first and type(row.get('ms')) in (int,float)
                and row['ms']==(first-start)*1000/hz,'unverified window identity or first frame timing')
        if name in SCREEN_FOCUS:
            require(row.get('focus_seen') is True and row.get('foreground')==hwnd,'unverified focused window')
        if 'ack_qpc' in row:
            require(type(row['ack_qpc']) is int and start<=row['ack_qpc']<=first,'invalid summon timing')
        if settled:
            require(type(row.get('settled_qpc')) is int and first<row['settled_qpc'],'invalid settled frame timing')
            png(row,'file-first','-first',row.get('first_rect'))
        else:
            require('settled_qpc' not in row and 'file-first' not in row and
                    geometry(row.get('first_rect'))==geometry(row.get('rect')) and
                    tuple(row['first_rect'])==tuple(row['rect']),'unexpected single-frame evidence')
        key = 'file'+suffix
        require(('file-final' in row)==(suffix=='-final') and (suffix!='-final' or 'file' not in row),
                'unexpected alternate PNG')
        png(row,key,suffix,row.get('rect'))

    row = scenes[name]
    if name=='ocr-empty':
        opening = row['opening']
        observed(opening,False)
        observed(row,False,'-final')
    else:
        observed(row,name in SCREEN_SETTLE)
    if name=='ocr-loading':
        require(row.get('before_result') is True and type(row.get('job_completed_qpc')) is int
                and row['first_qpc']<row['job_completed_qpc'],'no verified frame before OCR result')
    if name in ('ocr-empty','ocr-text'):
        opening = row['opening'] if name=='ocr-empty' else scenes['ocr-loading']
        completion = row.get('job_completed_qpc')
        require(row.get('result_verified') is True and row.get('watch_error') is None
                and type(completion) is int and completion==opening.get('job_completed_qpc')
                and row.get('request_qpc')==row['start_qpc']==opening['start_qpc']
                and row['hwnd']==opening['hwnd'] and row['pid']==opening['pid']
                and row['start_qpc']<=completion<=row['first_qpc']
                and row.get('completion_to_frame_ms')==(row['first_qpc']-completion)*1000/hz,
                'uncorroborated OCR completion or result window')


POINT_SCENES={'search-empty':('home','search-empty'),
              'search-results':('home','search-empty','search-results'),
              'ocr-first':('home','ocr-loading','ocr-text'),
              'ocr-after-search':('home','search-empty','search-results','ocr-loading','ocr-text','ocr-empty')}


def point_scenes(report):
    ime_probe_mode(report,'warm',report.get('diagnostic_theme'))
    search_probe_enabled(report,'warm',report.get('diagnostic_theme'))
    wait_enabled(report,'warm',report.get('diagnostic_theme'))
    tsf_enabled(report,'warm',report.get('diagnostic_theme'))
    point=report.get('diagnostic_point')
    require('debugger_perturbed' not in report or point=='ocr-after-search' and report['debugger_perturbed'] is True,
            'perturbed timing cannot be an ordinary point')
    require(point in POINT_SCENES and report.get('diagnostic_theme') in THEMES
            and report.get('review') is False and report.get('release_pass') is False
            and report.get('capture_protocol')==CAPTURE_PROTOCOL
            and set(report['themes'])<={report['diagnostic_theme']},'invalid diagnostic point')
    expected=POINT_SCENES[point]
    require(isinstance(report.get('expected'),(list,tuple)) and tuple(report['expected'])==expected,
            'diagnostic point scene scope differs')
    return expected


def score_point_empty_focus(row,warm,hz):
    # New independent proof, in addition to the existing first-frame content,
    # physical ticket, Job/process and scene audit. Neither clock is restarted.
    def positive(*items):return all(type(x) is int and x>0 for x in items)
    p=row['first_search_focus']; receipt=row['gesture']['physical_receipt']
    start,first=row['start_qpc'],row['first_qpc']
    require(positive(hz,start,first,p['hwnd'],p['pid'],p['birth']) and row['scene']=='search-empty'
            and receipt['recipe']==1 and receipt['send_begin_qpc']==start and row['ms']==(first-start)*1000/hz
            and p['hwnd']==row['hwnd']==row['matched_hwnd'] and p['hwnd']!=warm['anchor_hwnd']
            and p['pid']==row['pid']==row['matched_pid']==warm['shell_pid']
            and p['birth']==warm['shell_birth'],'invalid original PointEmpty target or clock')
    a,b=p['before'],p['after']
    flags=('foreground_is_target','active_is_target','focus_is_target','gui_query_ok')
    for side in (a,b):
        require(positive(side['begin_qpc'],side['end_qpc'],side['thread']) and side['thread']==warm['shell_gui']['tid']
                and all(type(side[k]) is bool for k in flags),'invalid PointEmpty GUI observation')
    require(start<=a['begin_qpc']<=a['end_qpc']<=first<=b['begin_qpc']<=b['end_qpc'],
            'PointEmpty focus observations do not bracket original pixels')
    ticks=b['end_qpc']-start
    return all(side[k] for side in (a,b) for k in flags) and ticks*1000<=35*hz,ticks*1000/hz


def audit_point_evidence(root,report,theme):
    expected=point_scenes(report)
    require(report.get('mode')=='live' and theme==report['diagnostic_theme'] and set(report['themes'])=={theme},
            'not the measured point cohort')
    group=report['themes'][theme]
    require(group.get('cleanup') is True and set(group['scenes'])==set(expected),'incomplete point scope or cleanup')
    point=report['diagnostic_point']
    _audit_phase_identity(root,report,theme,limit=False,point=point)
    _audit_physical_scenes(root,report,theme,() if point=='ocr-first' else ('search-empty',))
    for name in expected:
        audit_screen_scene(root,report,theme,name)
    if point=='search-empty':
        row=group['scenes'][point]
        originals=[e for e in ledger_rows(root) if e.get('event')=='first' and e.get('scene')==point and e.get('theme')==theme]
        require(len(originals)==1 and all(k in row and row[k]==originals[0].get(k)
                for k in ('first_search_focus','start_qpc','first_qpc','matched_hwnd','matched_pid')),
                'PointEmpty original first-frame ledger differs')
    if point in ('ocr-first','ocr-after-search'):
        audit_ocr_point(root,report,theme)


def audit_ocr_point(root,report,theme):
    # Same original staged positive image and HWND; do not accept any OCR
    # result from another request, retained previous scene or replacement file.
    from PIL import Image
    scenes=report['themes'][theme]['scenes']
    loading,result=scenes['ocr-loading'],scenes['ocr-text']
    source=package.checked(root,theme+'/'+WARM_STAGE+'/data/table.png')
    require(loading.get('action')==['Summon',12,str(source)] and result.get('action')=='OCR job completion',
            'unexpected OCR-first source or request')
    require(result['hwnd']==result['matched_hwnd']==loading['hwnd']==loading['matched_hwnd']
            and result['pid']==result['matched_pid']==loading['pid']==loading['matched_pid']
            and loading['start_qpc']==result['start_qpc']==result['request_qpc']
            and loading['job_completed_qpc']==result['job_completed_qpc'],
            'OCR result belongs to a different request or HWND')
    with Image.open(source) as image:
        require(image.format=='PNG' and image.mode=='RGB' and image.size==(960,480)
                and np.array_equal(np.asarray(image),np.asarray(fixture('table'))),'OCR point image differs')
    if report['diagnostic_point']!='ocr-after-search':
        return
    blank=scenes['ocr-empty']; opening=blank['opening']
    source=package.checked(root,theme+'/'+WARM_STAGE+'/data/blank.png')
    require(opening.get('action')==['Summon',12,str(source)],'unexpected blank OCR request')
    with Image.open(source) as image:
        require(image.format=='PNG' and image.mode=='RGB' and image.size==(960,480)
                and np.all(np.asarray(image)==255),'staged OCR blank is not independently white RGB')
    require(blank['hwnd']==blank['matched_hwnd']==opening['hwnd']==opening['matched_hwnd']
            and blank['pid']==blank['matched_pid']==opening['pid']==opening['matched_pid']==result['pid']
            and blank['start_qpc']==blank['request_qpc']==opening['start_qpc']
            and blank['job_completed_qpc']==opening['job_completed_qpc'],'blank OCR request identity differs')
    rows=[e for e in ledger_rows(root) if e.get('theme')==theme and e.get('event')=='ocr-result']
    require([e.get('scene') for e in rows]==['ocr-text','ocr-empty'],'missing or duplicate original OCR results')
    for row,event,outcome in zip((result,blank),rows,('ok','no_text')):
        # Session saves the point-only baseline crop after the observer is stopped.
        original={k:v for k,v in row.items() if k!='file-point-baseline'}
        logged={k:v for k,v in event.items() if k not in ('event','theme','qpc')}
        job=row.get('watched_job')
        require(json.dumps(logged,sort_keys=True,allow_nan=False)==json.dumps(original,sort_keys=True,allow_nan=False)
                and row.get('result_verified') is True and row.get('watch_error') is None
                and type(job) is str and job.startswith('job-ocr_') and len(job)>8
                and row.get('ocr_outcome')==outcome,'changed OCR ledger or unexpected watched job outcome')
    probe=report['themes'][theme]['warm_verifier']['ocr_host_observer']
    empty,found=scenes['search-empty'],scenes['search-results']
    require(result['watched_job']!=blank['watched_job']
            and all(type(e.get('qpc')) is int for e in rows)
            and probe['start_return_qpc']<empty['start_qpc']<empty['first_qpc']<empty['settled_qpc']
            <found['start_qpc']<found['first_qpc']<found['settled_qpc']<loading['start_qpc']
            <loading['first_qpc']<result['job_completed_qpc']<=result['first_qpc']<=rows[0]['qpc']
            <opening['start_qpc']<opening['first_qpc']<=blank['first_qpc']
            and opening['start_qpc']<=blank['job_completed_qpc']<=blank['first_qpc']<=rows[1]['qpc']
            <=probe['stop_call_qpc'],'original search, OCR job, result or observer interval differs')


def audit_point_pixels(root,report,theme):
    # Compare the actual first composed frame with the original pre-dispatch
    # baseline crop. Both were saved only after the timed actions completed.
    from io import BytesIO
    from PIL import Image
    for name in point_scenes(report)[1:]:
        row=report['themes'][theme]['scenes'][name]
        x,y,r,b=row['first_rect']
        require(0<=x<r and 0<=y<b and (r-x)*(b-y)<=40_000_000,'invalid point crop')
        frames=[]
        first_suffix='-final' if name=='ocr-empty' else '-first' if name in SCREEN_SETTLE else ''
        for suffix in (first_suffix,'-point-baseline'):
            filename=name+suffix+'.png'
            proof=row['file'+suffix]
            entry=package.Entry.read(package.checked(root,theme+'/'+filename))
            require(proof==dict(name=filename,sha256=entry.sha256),'changed point PNG')
            with Image.open(BytesIO(entry.content())) as pic:
                require(pic.mode=='RGB' and pic.format=='PNG' and pic.size==(r-x,b-y),'invalid point PNG')
                frames.append(np.asarray(pic.copy())[:,:,::-1])
        require(scene_content(name,*frames,row['dpi'],COLORS[theme][0]),'point first PNG contains no verified content')


def capture_themes(report):
    ime_probe_mode(report,'warm',report.get('diagnostic_theme'))
    search_probe_enabled(report,'warm',report.get('diagnostic_theme'))
    wait_enabled(report,'warm',report.get('diagnostic_theme'))
    tsf_enabled(report,'warm',report.get('diagnostic_theme'))
    require('debugger_perturbed' not in report or report.get('diagnostic_point')=='ocr-after-search',
            'perturbed timing cannot be a normal capture')
    if 'diagnostic_point' in report:
        point_scenes(report)
    # Diagnostic is an explicit per-run preparation choice, not an ambient
    # environment override. Never let it narrow a multi-theme replay.
    if 'diagnostic_theme' in report:
        theme=report['diagnostic_theme']
        require(theme in THEMES and report.get('review') is False and report.get('release_pass') is False
                and set(report['themes'])<={theme},'invalid one-theme diagnostic scope')
        return (theme,)
    return THEMES[:1] if report.get('review') else THEMES


def diagnostic_limits(stats):
    # summarize intentionally issues a formal verdict only with four samples.
    # Preserve it verbatim; score the one measured sample separately. Missing
    # or invalid is unknown, never inferred to be on time or claimed late.
    out={}
    for name in GOALS:
        row=stats[name]
        value=row.get('maximum')
        out[name]=(value<=row['limit_ms'] if row['measured']==1 and not row['timeout']
                   and type(value) in (int,float) and math.isfinite(value) and value>0 else None)
    return out


class Run:
    def __init__(self,root,report):
        self.root,self.report = root,report

    @property
    def data(self):
        return self.report

    def record(self,kind,**fields):
        if getattr(self,'active_theme',None):
            fields.update(theme=self.active_theme,phase=self.active_phase)
        if kind in ('input_guard','input_failure'):
            self.report.setdefault('observer',[]).append(dict(event=kind,**fields))
        self.event('input' if kind=='injections' else kind,**fields)

    def event(self,kind,**fields):
        with (self.root/'events.jsonl').open('a',encoding='utf8') as f:
            print(json.dumps(dict(event=kind,qpc=qpc(),**fields),ensure_ascii=False),file=f)

    def flush(self):
        temp = self.root/'report.tmp'
        temp.write_text(json.dumps(self.report,ensure_ascii=False,indent=2),encoding='utf8')
        temp.replace(self.root/'report.json')

    def audit_point(self):
        r=self.report; theme=r['diagnostic_theme']; expected=point_scenes(r); point=r['diagnostic_point']
        gaps=[]; latency={}; r.update(gaps=gaps,limits_exceeded=[],point_limit_met=None,point_latency=latency)
        if point=='ocr-after-search':
            r['debugger_perturbed']=True
        try:
            audit_point_evidence(self.root,r,theme)
            audit_point_pixels(self.root,r,theme)
            if point=='ocr-after-search' or wait_enabled(r,'warm',theme) or tsf_enabled(r,'warm',theme):
                return # Instrumented focus, stack and debugger experiments never score.
            for name in expected[1:]:
                row=r['themes'][theme]['scenes'][name]
                value=row['ms']
                require(type(value) in (int,float) and math.isfinite(value) and value>0,'invalid point measurement')
                if name=='ocr-text':
                    completion=row['completion_to_frame_ms']
                    require(type(completion) in (int,float) and math.isfinite(completion)
                            and 0<=completion<=value,'invalid OCR completion timing')
                    latency[name]=dict(ms=value,completion_to_frame_ms=completion,limit_ms=None,met=None)
                elif point==name=='search-empty':
                    met,upper=score_point_empty_focus(row,r['themes'][theme]['warm_verifier'],r['qpc_hz'])
                    latency[name]=dict(ms=value,focus_pixel_upper_ms=upper,limit_ms=35,met=met)
                else:
                    latency[name]=dict(ms=value,limit_ms=35,met=value<=35)
            target='ocr-loading' if point=='ocr-first' else point
            r['point_limit_met']=latency[target]['met']
            if not r['point_limit_met']:
                r['limits_exceeded']=[target]
        except (OSError,RuntimeError,ValueError,KeyError,TypeError):
            gaps.append([theme,point,'unverified original point evidence'])

    def audit(self):
        if 'diagnostic_point' in self.report:
            return self.audit_point()
        samples = []
        gaps = []
        canvases = {}
        cold_proofs = []
        review = self.report.get('review',False)
        for theme in capture_themes(self.report):
            group = self.report['themes'].get(theme,{})
            scenes = group.get('scenes',{})
            if 'diagnostic_theme' in self.report:
                if group.get('cleanup') is not True:
                    gaps.append([theme,'cleanup','unverified'])
                if set(scenes)-set(SCENES):
                    gaps.append([theme,'scenes','unexpected diagnostic scene'])
            if self.report.get('mode')=='live' and not review and group.get('cleanup') is True:
                try:
                    cold_proofs.append(audit_phase_identity(self.root,self.report,theme,limit=False))
                except (OSError,RuntimeError,ValueError,KeyError,TypeError):
                    gaps.append([theme,'home','unverified separated cold/warm lifecycle'])
                try:
                    audit_physical_scenes(self.root,self.report,theme)
                except (OSError,RuntimeError,ValueError,KeyError,TypeError):
                    gaps.append([theme,'native-hotkeys','unverified physical observer or actual host route'])
            samples.extend(scenes.values())
            for name in REVIEW_SCENES if review else SCENES:
                rec = scenes.get(name,{})
                if not rec:
                    gaps.append([theme,name,'missing'])
                elif rec.get('timeout'):
                    gaps.append([theme,name,'timeout'])
                elif name=='picker':
                    try:
                        png = safe(self.root/theme/'picker.png').read_bytes()
                        picker_capture.audit_scene(self.report['themes'][theme],theme,png)
                        canvases[theme] = png
                    except (OSError,RuntimeError,KeyError,TypeError,ValueError):
                        gaps.append([theme,name,'unverified picker presentation, canvas or copy'])
                elif type(rec.get('wda')) is not int or rec['wda']!=0 or 'submission' in rec:
                    gaps.append([theme,name,'protected or unknown affinity'])
                elif (rec.get('scene')!=name or rec.get('source')!='screen SRCCOPY|CAPTUREBLT'
                      or type(rec.get('start_qpc')) is not int or type(rec.get('first_qpc')) is not int
                      or not 0<rec['start_qpc']<rec['first_qpc']
                      or rec.get('ms')!=(rec['first_qpc']-rec['start_qpc'])*1000/FREQ):
                    gaps.append([theme,name,'unverified composed content or timing'])
                elif not any(k in rec for k in ('file','file-final')):
                    gaps.append([theme,name,'no PNG'])
                elif name=='region':
                    try:
                        check_region_capture(self.report,theme,self.root)
                    except (OSError,RuntimeError,ValueError,KeyError,TypeError):
                        gaps.append([theme,name,'unverified region selection or final pixels'])
                elif name=='home' and not rec.get('theme_pixels',{}).get('matches'):
                    gaps.append([theme,name,'theme mismatch'])
                elif name=='ocr-loading' and not rec.get('before_result'):
                    gaps.append([theme,name,'no frame verified before result'])
                elif name in ('ocr-empty','ocr-text') and not rec.get('result_verified'):
                    gaps.append([theme,name,'OCR result not corroborated'])
                elif not review:
                    try:
                        audit_screen_scene(self.root,self.report,theme,name)
                    except (OSError,RuntimeError,ValueError,KeyError,TypeError):
                        gaps.append([theme,name,'unverified screen frame, owner or stage timing'])
        stats = summarize(samples,cold_starts=cold_proofs if self.report.get('mode')=='live' and not review else None)
        self.report['picker_submissions'] = picker_present.summary([
            s.get('submission',{}) for s in samples if s['scene']=='picker'])
        self.report.update(gaps=gaps,stats=stats,limits_exceeded=[
            k for k,v in stats.items() if v['limit_met'] is False])
        if 'diagnostic_theme' in self.report:
            verdicts=diagnostic_limits(stats)
            self.report['diagnostic_limits']=verdicts
            self.report['limits_exceeded']=[n for n,v in verdicts.items() if v is False]
            gaps.extend([self.report['diagnostic_theme'],n,'missing or invalid timing']
                        for n,v in verdicts.items() if v is None)
        if len(canvases)==len(THEMES) and stats['picker']['limit_met'] is True:
            picker_capture.audit_matrix(self.report,canvases)

    def live(self,session):
        require(session and session=='CoopSoak-{'+str(uuid.UUID(session[9:])).upper()+'}','guard required')
        self.report.update(mode='live',desktop=session,state='running')
        self.flush()
        try:
            win.private_desktop = session
            win.private_input()
            owned = D()
            check(api(win.K,'IsProcessInJob',D,P,P,P)(-1,None,c.byref(owned)))
            require(owned.value,'missing supervisor Job')
            win.isolate()
            check(api(U,'SetProcessDpiAwarenessContext',D,P)(-4))
            with Guard(self) as guard:
                for theme in capture_themes(self.report):
                    self.event('theme',theme=theme)
                    self.active_theme=theme
                    if self.report.get('review'):
                        self.active_phase='review'
                        Session(self,theme,guard).run()
                    else:
                        self.active_phase='cold'
                        Session(self,theme,guard,phase='cold').run_cold()
                        guard.verify()
                        require(win.job_pids()=={os.getpid()},'cold cohort not fully drained')
                        self.flush()
                        self.active_phase='warm'
                        warm=Session(self,theme,guard,phase='warm')
                        if 'diagnostic_point' in self.report:
                            warm.run_point(self.report['diagnostic_point'])
                        else:
                            warm.run()
                        guard.verify()
                        require(win.job_pids()=={os.getpid()},'warm cohort not fully drained')
                    self.active_theme=self.active_phase=None
                    guard.verify()
                    self.audit()
                    self.flush()
            if self.report.get('review'):
                self.report['state'] = 'incomplete' if self.report['gaps'] else 'review-only'
            else:
                ok='diagnostic-passed' if 'diagnostic_theme' in self.report else 'captured'
                if 'diagnostic_point' in self.report:
                    ok='debug-observed' if self.report['diagnostic_point']=='ocr-after-search' else 'point-passed'
                    if self.report.get('diagnostic_wait_probe') is True: ok='wait-observed'
                    if self.report.get('diagnostic_tsf_probe') is True: ok='tsf-observed'
                self.report['state'] = 'incomplete' if self.report['gaps'] or self.report['limits_exceeded'] else ok
                self.report['events_sha256']=digest(self.root/'events.jsonl')
        except BaseException as error:
            self.report.update(state='failed',failure=failure(error))
            try:
                self.audit()
            except BaseException as audit_error:
                self.report['audit_failure'] = failure(audit_error)
            self.flush()
            return 1
        self.flush()
        return 2 if self.report['state'] not in ('captured','review-only','diagnostic-passed','point-passed','debug-observed','wait-observed','tsf-observed') else 0


def main():
    parser = argparse.ArgumentParser()
    modes = parser.add_mutually_exclusive_group(required=True)
    for name in ('--prepare','--self-test','--run'):
        modes.add_argument(name,action='store_true')
    for name in ('--candidate','--baseline','--session'):
        parser.add_argument(name)
    parser.add_argument('--review',action='store_true',help='stage a single-theme visual review only')
    parser.add_argument('--diagnostic-theme',choices=THEMES,help='full single-theme diagnostic; never release evidence')
    parser.add_argument('--diagnostic-point',choices=tuple(POINT_SCENES),help='one isolated diagnostic; never release evidence')
    parser.add_argument('--diagnostic-ime-probe',choices=('observe','associate'),help='warm IME A/B; requires explicit point')
    parser.add_argument('--diagnostic-search-probe',action='store_true',help='explicit result-batch QPC trace')
    parser.add_argument('--diagnostic-wait-probe',action='store_true',help='non-scoring own warm UI wait sample')
    parser.add_argument('--diagnostic-tsf-probe',action='store_true',help='non-scoring own warm TSF apartment experiment')
    args = parser.parse_args()
    require(not args.diagnostic_tsf_probe or args.prepare and not args.review and args.diagnostic_point=='search-empty'
            and args.diagnostic_theme=='clay-light' and not args.diagnostic_wait_probe and not args.diagnostic_ime_probe
            and not args.diagnostic_search_probe,'invalid TSF diagnostic scope')
    require(not args.diagnostic_wait_probe or args.diagnostic_point=='search-empty' and args.diagnostic_theme=='clay-light'
            and args.prepare and not args.review and not args.diagnostic_ime_probe and not args.diagnostic_search_probe,
            'invalid activation wait diagnostic scope')
    require(not args.diagnostic_search_probe or args.diagnostic_point=='search-results'
            and args.diagnostic_theme and args.prepare and not args.review,'invalid search trace diagnostic scope')
    require(not args.diagnostic_ime_probe or args.diagnostic_point in ('search-empty','ocr-first')
            and args.diagnostic_theme and args.prepare and not args.review,'invalid IME diagnostic point scope')
    require(not args.diagnostic_point or args.diagnostic_theme and args.prepare and not args.review,
            'point requires explicit diagnostic theme and non-review prepare')
    require(not args.diagnostic_theme or args.prepare and not args.review,'diagnostic requires non-review prepare')
    require(not args.review or args.prepare,'--review requires --prepare')
    uid = str(uuid.UUID(os.environ['WU02_RUN']))
    root = BUILD/'wu02'/uid
    safe(BUILD)
    print('WU02',root,flush=True)
    if args.run:
        report = json.loads(safe(root/'report.json').read_text(encoding='utf8'))
        require(report['state']=='prepared' and report['id']==uid
                and (report.get('review') or report.get('capture_protocol')==CAPTURE_PROTOCOL),'not fresh')
        return Run(root,report).live(args.session)
    require(args.candidate and args.baseline and not args.session,'explicit candidate and baseline required')
    src,rows = inputs(args.candidate,args.baseline)
    root.parent.mkdir(exist_ok=True)
    safe(root.parent)
    root.mkdir()
    review = args.review
    run = Run(root,dict(id=uid,review=review,state='staging',candidate=str(src),baseline=rows,
               baseline_path=str(Path(args.baseline).absolute()),mode='offline',themes={},qpc_hz=FREQ,
               release_pass=False,expected=REVIEW_SCENES if review else SCENES,manual_review=['home keycaps and debug labels',
               'translucency across stripes and backgrounds','OCR loading state and result rendering',
               'search fixture names','secondary tools and toast color dot']))
    if args.diagnostic_theme:
        run.report['diagnostic_theme']=args.diagnostic_theme
    if not review:
        run.report['capture_protocol']=CAPTURE_PROTOCOL
    if args.diagnostic_point:
        run.report.update(diagnostic_point=args.diagnostic_point,expected=list(POINT_SCENES[args.diagnostic_point]))
        if args.diagnostic_ime_probe:
            run.report['diagnostic_ime_probe']=args.diagnostic_ime_probe
        if args.diagnostic_tsf_probe:
            run.report['diagnostic_tsf_probe']=True
        if args.diagnostic_wait_probe:
            run.report['diagnostic_wait_probe']=True
        if args.diagnostic_search_probe:
            run.report['diagnostic_search_probe']=True
        if args.diagnostic_point=='ocr-after-search':
            run.report['debugger_perturbed']=True
        point_scenes(run.report)
    run.flush()
    try:
        for theme in THEMES[:1] if args.self_test else capture_themes(run.report):
            for stage in (WARM_STAGE,) if review else (COLD_STAGE,WARM_STAGE):
                sandbox = prepare(src,rows,root,theme,stage)
                run.event('staged',theme=theme,stage=stage,models={m.name:digest(m) for m in (sandbox/'models').glob('*.onnx')})
        if args.self_test:
            test(sandbox,rows)
            run.report.update(state='offline-tested')
        else:
            run.report.update(state='prepared')
    except BaseException:
        run.report.update(state='failed',failure=traceback.format_exc())
        raise
    finally:
        run.flush()
    print(run.report['state'])
    return 0


if __name__=='__main__':
    sys.exit(main())
