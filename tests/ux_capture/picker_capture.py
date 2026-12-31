# Purpose: bind WU02 picker presentation, owned canvas and final copy
# Entry: collect inside Channel.arm, audit_matrix for read-only release replay
# Scope: four fresh private hosts, one guarded gesture per theme
# Thread: serial controller, QPC ticks converted once at injection
# Ownership: product BGRA only until arm closes, PNG bytes from checked files
# Failure: no fallback to screen pixels or submission-only timing
import sys

sys.dont_write_bytecode = True

import hashlib

import picker_present as pp
from fixtures import HOST, THEMES, safe, summarize
from win import require
from input_guard import audit_physical_receipt, PHYSICAL_RECIPES, SEND_CLOCK_FORMAT

WRITER = 'owned WM_DESTROYCLIPBOARD writer + sequence + exact RGB vs target.png'


def collect(session,row,armed,handle,created):
    pid,w = session.child.pid,row['hwnd']
    target,theme = session.screen.target,session.theme
    start = row['start_qpc']*10**9//pp.HZ
    row.update(created_100ns=created,generation=armed.serial,fixture=target,theme=theme)
    proof = row['submission'] = armed.collect(w,pid,handle,created,start)
    if type(proof.get('composed_frame_ns')) is not int:
        return
    end = pp.audit(proof,start,pid,w,created,1,target,theme)
    x,y,right,bottom = row['rect']
    require(armed.serial==1 and armed.canvas is not None and
            (row['dpi'],right-x,bottom-y)==(proof['dpi'],proof['width'],proof['height']),
            'picker geometry, canvas or generation changed')
    session.save(row,armed.canvas)
    png = safe(session.out/'picker.png').read_bytes()
    require(pp.audit_canvas(proof,png,theme),'invalid product canvas')
    row.update(source=pp.SOURCE,canvas_source=pp.CANVAS_SOURCE,content_seen=True,
               width=right-x,height=bottom-y,frame_ns=end,ms=(end-start)/10**6)


def positive(*values):
    return all(type(n) is int and n>0 for n in values)


def audit_gesture(row,target,start,warm=None):
    g = row['gesture']
    anchor_pid = target.get('anchor_pid',target['pid'])
    native_send_clock = False
    if warm is not None or anchor_pid!=target['pid'] or g.get('mode')=='physical-ticket':
        require(type(warm) is dict and anchor_pid!=target['pid'] and g.get('mode')=='physical-ticket',
                'missing native picker warm identity')
        identity = tuple(warm.get(k) for k in ('bridge_pid','host_pid','shell_pid','anchor_hwnd'))
        require(positive(*identity) and identity[0]==anchor_pid==g['pid'] and
                identity[1]==row['pid']==row['host_pid'] and identity[3]==row['anchor']==target['anchor'],
                'unverified native picker anchor')
        proof = audit_physical_receipt(g.get('physical_receipt'),4,identity)
        require(proof['send_begin_qpc']==row['start_qpc'] and g['qpc_ns']==start==row['start_qpc']*10**9//pp.HZ
                and type(g.get('before_tick')) is int and g['before_tick']==proof['native_before_tick']
                and g['tick']==(proof['raw_stamp_tick64']&0xffffffff)
                and g['after_tick']==proof['observed_final_tick']
                and proof['raw_codes']==list(PHYSICAL_RECIPES[4])
                and proof['raw_inserted']==proof['raw_observed']==proof['host_receipt_length']==8
                and proof['mask_observed']==0 and proof['mask_receipt'] is None,
                'unverified native picker gesture clocks or receipt')
        native_send_clock = (proof.get('send_clock_format')==SEND_CLOCK_FORMAT and
                             proof['native_after_tick']==g['after_tick'])
    require(row['action']==[17,18,16,67] and row['binding']=='color_picker'
            and row['bound'] is row['hook_rearmed'] is True
            and positive(g['marker'],g['tick'],g['pid'],g['hwnd'],row['anchor'],target['pid'],anchor_pid)
            and g['hwnd']==row['anchor']==target['anchor']!=target['hwnd']
            and g['pid']==anchor_pid!=row['pid'] and (g['tick']==g['after_tick'] or native_send_clock)
            and g['clock_matched'] is True and g['mouse']==0
            and g['keyboard']==g['sent']==g['observed']==g['expected']==8
            and not g.get('failure') and not g.get('error'),'unverified picker gesture')
    require(positive(row['binding_qpc'],row['dispatch_start_qpc'],g['qpc_ns'],row['matched_qpc'],
                     row['observed_qpc']) and row['binding_qpc']<=row['dispatch_start_qpc']
            and row['dispatch_start_qpc']*10**9//pp.HZ<=g['qpc_ns']<=start
            and row['start_qpc']<=row['matched_qpc']<=row['observed_qpc']
            and row['observed_qpc']*10**9//pp.HZ<=row['frame_ns'],'picker gesture clock mismatch')


def audit_copy(row,target,toast):
    before,increment,after = (row[k] for k in ('sequence_before','sequence_increment','sequence_after'))
    require(positive(before,increment,after) and max(before,increment,after)<=0xffffffff
            and (after-before)&0xffffffff==increment and row['corroboration']==WRITER
            and row['point']==target['point']==[96,96] and row['copied']==target['rgb']=='#2385C1',
            'unverified final picker copy')
    require(positive(row['copy_start_qpc'],row['copy_end_qpc'],toast['first_qpc'],toast['hwnd'],
                     toast['copy_sequence'],toast['picker_hwnd'])
            and row['frame_ns']*pp.HZ<=row['copy_start_qpc']*10**9
            and toast['start_qpc']==row['copy_start_qpc']<=row['copy_end_qpc']<=toast['first_qpc']
            and toast['scene']=='toast' and toast['action']=='verified picker WM_KEYDOWN Enter'
            and toast['picker_hwnd']==row['hwnd']!=toast['hwnd'] and toast['pid']==row['pid']
            and toast['copy_sequence']==after and toast['visible'] is True and type(toast['wda']) is int
            and toast['wda']==0 and toast['ms']==(toast['first_qpc']-toast['start_qpc'])*1000/pp.HZ
            and toast['foreground']!=toast['hwnd'] and not toast.get('timeout')
            and toast['source']=='screen SRCCOPY|CAPTUREBLT' and toast['file']['name']=='toast.png',
            'unrelated picker feedback')


def audit_scene(group,theme,png):
    row = group['scenes']['picker']
    target = group['target']
    hosts = [p for p in group['processes'] if p['image']==HOST]
    require(group['picker_diagnostics'] is group['cleanup'] is True and len(hosts)==1
            and hosts[0]['running'] is False and hosts[0]['exit_code']==0,'unverified picker host')
    pid,w,created = hosts[0]['pid'],row['hwnd'],hosts[0]['creation']
    gui = row['gui']
    require(positive(pid,w,created,target['hwnd'],row['pid'],row['created_100ns'],row['generation'],
                     row['start_qpc'],row['frame_ns'],row['wda'],row['dpi'],row['width'],row['height'])
            and row['scene']=='picker' and row['theme']==theme and row['layer']=='native'
            and row['generation']==1 and row['fixture']==target['hwnd'] and row['created_100ns']==created
            and pid==row['pid']==row['matched_pid']==row['host_pid'] and row['wda']==17
            and row['affinity_error']==0 and row['visible'] is row['matched'] is row['focus_seen'] is True
            and w==row['matched_hwnd']==row['foreground']==gui['focus']==gui['capture']
            and not gui.get('error') and row['content_seen'] is True and not row.get('timeout'),
            'unbound picker identity, focus or protection')
    start = row['start_qpc']*10**9//pp.HZ
    proof = row['submission']
    end = pp.audit(proof,start,pid,w,created,1,target['hwnd'],theme)
    x,y,right,bottom = row['rect']
    require(row['source']==pp.SOURCE and row['canvas_source']==pp.CANVAS_SOURCE
            and row['dpi']==proof['dpi'] and min(x,y)>=0
            and right-x==row['width']==proof['width'] and bottom-y==row['height']==proof['height']
            and end==row['frame_ns'] and type(row['ms']) is float and row['ms']==(end-start)/10**6,
            'picker dimensions or raw timing mismatch')
    audit_gesture(row,target,start,group.get('warm_verifier'))
    audit_copy(row,target,group['scenes']['toast'])
    require('file-final' not in row and type(png) is bytes and
            row['file']==dict(name='picker.png',sha256=hashlib.sha256(png).hexdigest()) and
            pp.audit_canvas(proof,png,theme),'invalid picker canvas')
    return row


def audit_matrix(report,png_by_theme):
    require(type(report['qpc_hz']) is int and report['qpc_hz']==pp.HZ
            and set(report['themes'])==set(png_by_theme)==set(THEMES),'incomplete picker matrix or clock')
    rows = [audit_scene(report['themes'][t],t,png_by_theme[t]) for t in THEMES]
    require(len({(r['pid'],r['created_100ns'],r['generation']) for r in rows})==len(rows)
            and len({r['gesture']['marker'] for r in rows})==len(rows)
            and all(a['copy_end_qpc']<b['start_qpc'] for a,b in zip(rows,rows[1:])),
            'replayed picker gesture or host')
    stats = summarize(rows)['picker']
    require(stats['limit_met'] is True and stats==report['stats']['picker']
            and pp.summary([r['submission'] for r in rows])==report['picker_submissions'],
            'late picker presentation or inconsistent statistics')
    return True
