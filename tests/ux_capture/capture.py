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
from fixtures import (THEMES,SCENES,REVIEW_SCENES,BUILD,GOALS,inputs,prepare,validate,safe,pattern,fixture,
                      summarize,usable,digest)
from screen import Guard,qpc,FREQ,TAG,keyboard,mouse,image
from session import failure,Session,ResultWatch,theme_pixels,born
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


class Run:
    def __init__(self,root,report):
        self.root,self.report = root,report

    @property
    def data(self):
        return self.report

    def record(self,kind,**fields):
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

    def audit(self):
        samples = []
        gaps = []
        canvases = {}
        review = self.report.get('review',False)
        for theme in THEMES[:1] if review else THEMES:
            scenes = self.report['themes'].get(theme,{}).get('scenes',{})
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
                elif name=='home' and not rec.get('theme_pixels',{}).get('matches'):
                    gaps.append([theme,name,'theme mismatch'])
                elif name=='ocr-loading' and not rec.get('before_result'):
                    gaps.append([theme,name,'no frame verified before result'])
                elif name in ('ocr-empty','ocr-text') and not rec.get('result_verified'):
                    gaps.append([theme,name,'OCR result not corroborated'])
        stats = summarize(samples)
        self.report['picker_submissions'] = picker_present.summary([
            s.get('submission',{}) for s in samples if s['scene']=='picker'])
        self.report.update(gaps=gaps,stats=stats,limits_exceeded=[
            k for k,v in stats.items() if v['limit_met'] is False])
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
                for theme in THEMES[:1] if self.report.get('review') else THEMES:
                    self.event('theme',theme=theme)
                    Session(self,theme,guard).run()
                    guard.verify()
                    self.audit()
                    self.flush()
            if self.report.get('review'):
                self.report['state'] = 'incomplete' if self.report['gaps'] else 'review-only'
            else:
                self.report['state'] = 'incomplete' if self.report['gaps'] or self.report['limits_exceeded'] else 'captured'
        except BaseException as error:
            self.report.update(state='failed',failure=failure(error))
            try:
                self.audit()
            except BaseException as audit_error:
                self.report['audit_failure'] = failure(audit_error)
            self.flush()
            return 1
        self.flush()
        return 2 if self.report['state'] not in ('captured','review-only') else 0


def main():
    parser = argparse.ArgumentParser()
    modes = parser.add_mutually_exclusive_group(required=True)
    for name in ('--prepare','--self-test','--run'):
        modes.add_argument(name,action='store_true')
    for name in ('--candidate','--baseline','--session'):
        parser.add_argument(name)
    parser.add_argument('--review',action='store_true',help='stage a single-theme visual review only')
    args = parser.parse_args()
    require(not args.review or args.prepare,'--review requires --prepare')
    uid = str(uuid.UUID(os.environ['WU02_RUN']))
    root = BUILD/'wu02'/uid
    safe(BUILD)
    print('WU02',root,flush=True)
    if args.run:
        report = json.loads(safe(root/'report.json').read_text(encoding='utf8'))
        require(report['state']=='prepared' and report['id']==uid,'not fresh')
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
    run.flush()
    try:
        for theme in THEMES[:1] if args.self_test or review else THEMES:
            sandbox = prepare(src,rows,root,theme)
            run.event('staged',theme=theme,models={m.name:digest(m) for m in (sandbox/'models').glob('*.onnx')})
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
