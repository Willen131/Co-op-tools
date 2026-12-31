# Purpose: replay WU02 product-canvas and timing evidence offline
# Entry: py -3 -B -I tests/ux_capture/test_picker_capture.py
# Scope: synthetic QPC, process, input and RGB records for all four themes
# Thread: single, no desktop interaction
# Ownership: temporary PNGs only in .build/g23
# Failure: changed association, missing pixels or late observation must fail
import sys

sys.dont_write_bytecode = True

import copy
from contextlib import nullcontext
import hashlib
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0,str(Path(__file__).resolve().parent))
import capture
import input_guard as guard
import fixtures
import picker_capture as pc
import picker_present as pp
import session
from session import Session
import test_picker_present as synthetic
from test_wu02_physical_input import synthetic_receipt


def sample(run,idx,theme,bridge_pid=None,shell_pid=None):
    s = Session(run,theme,None)
    s.out.mkdir()
    pid,born,w,target,anchor = 10+idx,100+idx,55,66,77
    s.child,s.screen = SimpleNamespace(pid=pid),SimpleNamespace(target=target)
    t = pp.HZ*idx
    start = t*10**9//pp.HZ
    header = pp.HEADER.pack(2,pid,born,w,target,1,pp.HZ,t+1,t+2,121,t+3,t+4,100,200,t-1,101,
                            t+5,3,150,t+7,96,284,348,idx)
    canvas = synthetic.Presentation.canvas(theme)
    proof,canvas = pp.parse(header+canvas.tobytes(),(t+6,201,t+5,101,101),pid,pid,born,w,target,1,
                            start,start+35_000_000,theme,(96,284,348))
    armed = SimpleNamespace(serial=1,canvas=canvas,collect=Mock(return_value=proof))
    s.report.update(cleanup=True,picker_diagnostics=True,
        processes=[dict(pid=pid,creation=born,image=fixtures.HOST,running=False,exit_code=0)],
        target=dict(hwnd=target,anchor=anchor,pid=9,rgb='#2385C1',point=[96,96]))
    gesture = dict(pid=9,hwnd=anchor,marker=idx,tick=5,after_tick=5,clock_matched=True,mouse=0,
                   keyboard=8,sent=8,expected=8,observed=8,qpc_ns=start-1)
    if bridge_pid is not None:
        # Exercise the same parser, six-field hook evidence and native receipt
        # verifier as the real controller, with invented fixture identities.
        shell_pid = shell_pid if shell_pid is not None else 1000+idx
        codes = guard.PHYSICAL_RECIPES[4]
        tags = tuple(idx*10000+i for i in range(1,9))
        identity = (bridge_pid,pid,shell_pid,anchor)
        ready = guard.READY.pack(0,4,bridge_pid,pid,shell_pid,8,0,4,
                                 anchor,idx,0,500,5,*codes,*tags,0,0)
        batch = guard.PhysicalBatch(guard.PhysicalTicket.parse(ready,4,4,identity,5))
        batch.arm()
        for i,(code,tag) in enumerate(zip(codes,tags)):
            batch.observe(tag,5,0x90 if code&0x10000 else 0x10,6,True,code,t+i+1,(anchor,bridge_pid))
        batch.sample_clock(4); batch.sample_clock(5)
        sent = guard.SENT.pack(0,4,8,8,8,0,4,5,idx,t,t+8,5,6,t+10,*([1]*8),*bytes(24))
        physical = batch.confirm(sent,5,6)
        s.report['target']['anchor_pid'] = bridge_pid
        gesture.update(pid=bridge_pid,marker=idx,qpc_ns=start,before_tick=4,
                       mode='physical-ticket',physical_receipt=physical)
    row = s.samples['picker'] = dict(scene='picker',action=[17,18,16,67],binding='color_picker',
        bound=True,hook_rearmed=True,anchor=anchor,gesture=gesture,binding_qpc=t-3,dispatch_start_qpc=t-2,
        start_qpc=t,matched_qpc=t+3,observed_qpc=t+4,hwnd=w,matched_hwnd=w,pid=pid,host_pid=pid,
        matched_pid=pid,matched=True,visible=True,layer='native',focus_seen=True,foreground=w,
        gui=dict(focus=w,capture=w),wda=17,affinity_error=0,dpi=96,rect=[12,24,296,372])
    pc.collect(s,row,armed,99,born)
    armed.collect.assert_called_once_with(w,pid,99,born,start)
    row.update(point=[96,96],copied='#2385C1',corroboration=pc.WRITER,sequence_before=0xffffffff,
               sequence_increment=2,sequence_after=1,copy_start_qpc=t+pp.HZ//2,copy_end_qpc=t+pp.HZ//2+5)
    s.samples['toast'] = dict(scene='toast',action='verified picker WM_KEYDOWN Enter',
        start_qpc=row['copy_start_qpc'],first_qpc=row['copy_end_qpc']+2,picker_hwnd=w,hwnd=88,pid=pid,
        copy_sequence=1,ms=7000/pp.HZ,wda=0,foreground=anchor,visible=True,source='screen SRCCOPY|CAPTUREBLT',
        file=dict(name='toast.png'))
    return (s.out/'picker.png').read_bytes()


class PickerCapture(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = fixtures.BUILD/'g23'
        root.mkdir(exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=root)
        cls.addClassCleanup(tmp.cleanup)
        run = capture.Run(Path(tmp.name),dict(themes={},qpc_hz=pp.HZ))
        cls.png = {theme:sample(run,i,theme) for i,theme in enumerate(fixtures.THEMES,1)}
        run.audit()
        cls.root,cls.report = run.root,json.loads(json.dumps(run.report))
        cls.theme = fixtures.THEMES[0]

    def test_live_matrix_dispatches_ocr_region_once(self):
        expected = set("home search-empty search-results ocr-loading ocr-text ocr-empty clipboard "
                       "recorder f3 f3-toolbar f1 f1-hover f1-secondary picker toast region".split())
        self.assertCountEqual(fixtures.SCENES, expected)
        for review in (False,True):
            driver = Mock()
            driver.runlog.report = dict(review=review)
            Session.run(driver)
            driver.region.assert_called_once_with()
            self.assertEqual(sum(call.args[0]=='scroll' for call in driver.open.call_args_list),int(review))

    def test_four_owned_canvases_and_limit(self):
        self.assertTrue(pc.audit_matrix(self.report,self.png))
        self.assertFalse(any(scene=='picker' for _,scene,_ in self.report['gaps']))
        self.assertEqual(self.report['stats']['picker']['maximum'],35)
        self.assertEqual(self.report['stats']['picker']['measured'],4)

    def test_picker_driver_links_copy_to_armed_gesture(self):
        original = self.report['themes'][self.theme]
        row = copy.deepcopy(original['scenes']['picker'])
        proof = row.pop('submission')
        for key in ('sequence_before','sequence_after','sequence_increment','copy_start_qpc',
                    'copy_end_qpc','copied','point','file','corroboration','frame_ns','canvas_source'):
            del row[key]
        row.update(source='WDA/identity-only',content_seen=False,ms=None)
        armed = SimpleNamespace(serial=1,canvas=synthetic.Presentation.canvas(self.theme),
                                collect=Mock(return_value=proof))
        with tempfile.TemporaryDirectory(dir=self.root) as folder:
            run = Mock(root=Path(folder),report=dict(themes={}))
            s = Session(run,self.theme,None)
            s.out.mkdir()
            s.child,s.screen = Mock(pid=11),Mock(target=66,anchor=77)
            s.screen.inspect.return_value = 55
            s.procs = {11:(99,fixtures.HOST,101)}
            s.picker_channel = Mock(enabled=True)
            s.picker_channel.arm.return_value = nullcontext(armed)
            s.members,s.baseline,s.wait = Mock(),Mock(),Mock()
            s.open = Mock(return_value=55)
            s.find = lambda key:55 if key=='picker' else None
            s.samples['picker'] = row
            s.clip = Mock(seq=0xfffffffb)
            # Simulate both calibration receipt transitions and run the real
            # scoped settle loop against an entirely in-memory, unoccupied fixture.
            s.guard = Mock()
            now = 0.
            checkpoints = []
            def sleep(delay):
                nonlocal now
                now += delay
            def put(fmt,data,*,settle):
                self.assertEqual((fmt,data),(13,'WU02\0'.encode('utf-16le')))
                self.assertEqual(settle,s.settle_clipboard_readback)
                owner,seq = s.clip, (s.clip.seq+2)&0xffffffff
                owner.seq = seq
                def verify():
                    self.assertIs(s.clip,owner)
                    self.assertEqual(owner.seq,seq)
                checkpoint = Mock(side_effect=verify)
                checkpoint()
                settle(checkpoint)
                checkpoint()
                self.assertGreater(checkpoint.call_count,2)
                checkpoints.append(seq)
                return 2  # Measured equivalent of the product's unmarked write.
            s.clip.put_private.side_effect = put
            def copied(*args):
                s.clip.seq = 1
                return '#2385C1'
            s.clip.picked.side_effect = copied
            toast = dict(scene='toast',action='verified picker WM_KEYDOWN Enter')
            s.begin,s.observe = Mock(return_value=toast),Mock()
            def cursor(ptr):
                ptr._obj.x = ptr._obj.y = 96
                return 1
            def policy(w,ptr):
                ptr._obj.value = 17
                return 1
            stamp = pp.HZ+pp.HZ//2
            with patch.multiple(session,U=Mock(GetCursorPos=cursor),affinity=policy,
                                foreground=lambda:55,qpc=Mock(side_effect=[stamp,stamp+5]),
                                clock=lambda:now,time=SimpleNamespace(sleep=sleep),
                                clip_opener=lambda:None,pump=lambda:None), \
                    patch.object(session.win,'gui_state',return_value=dict(focus=55,capture=55)):
                s.picker()
            self.assertEqual(checkpoints,[0xfffffffd,0xffffffff])
            self.assertEqual(s.clip.put_private.call_count,2)
            self.assertGreaterEqual(now,.4)
            self.assertGreater(s.guard.verify.call_count,2)
            self.assertEqual([call.kwargs for call in run.event.call_args_list
                              if call.args[0]=='clipboard-readback-settle'],
                             [dict(theme=self.theme,owned_readers=0,transient_releases=0)]*2)
            s.picker_channel.arm.assert_called_once_with(66)
            s.clip.picked.assert_called_once_with(11,55,2)
            s.observe.assert_called_once_with(toast,'toast',stamp,s.baseline.return_value,.26,1.25)
            self.assertEqual((toast['picker_hwnd'],toast['copy_sequence']),(55,1))
            self.assertEqual(row,original['scenes']['picker'])

    def test_native_picker_anchor_must_bind_authenticated_bridge(self):
        group = copy.deepcopy(self.report['themes'][self.theme])
        row,target = group['scenes']['picker'],group['target']
        start = row['start_qpc']*10**9//pp.HZ
        target['anchor_pid'] = 910
        identity = (910,row['pid'],920,target['anchor'])
        group['warm_verifier'] = dict(zip(('bridge_pid','host_pid','shell_pid','anchor_hwnd'),identity))
        receipt = synthetic_receipt(4,identity,row['start_qpc'])
        row['gesture'].update(pid=910,mode='physical-ticket',physical_receipt=receipt,qpc_ns=start,before_tick=4)
        pc.audit_scene(group,self.theme,self.png[self.theme])
        for section,field,value in (('target','anchor_pid',911),('target','anchor_pid',target['pid']),
                ('gesture','pid',target['pid']),('gesture','mode','ordinary'),('gesture','qpc_ns',start-1),
                ('gesture','before_tick',99),('receipt','bridge_pid',911),('receipt','anchor',target['hwnd']),
                ('receipt','recipe',1),('receipt','host_pid',910),('receipt','shell_pid',921),
                ('receipt','send_begin_qpc',row['start_qpc']-1),('receipt','observed_final_tick',6),
                ('receipt','native_before_tick',99),('receipt','raw_observed',7),('receipt','raw_inserted',7),
                ('receipt','mask_observed',2),('receipt','host_receipt_length',24),
                ('receipt','raw_receipt',[1]*7),('receipt','edges',receipt['edges'][:-1]),
                ('warm','bridge_pid',911),('warm','host_pid',910),('warm','shell_pid',921),
                ('warm','anchor_hwnd',target['hwnd'])):
            alternate = copy.deepcopy(group)
            r,t = alternate['scenes']['picker'],alternate['target']
            g = r['gesture']
            part = dict(target=t,gesture=g,receipt=g['physical_receipt'],warm=alternate['warm_verifier'])[section]
            part[field] = value
            with self.subTest(section=section,field=field),self.assertRaises(RuntimeError):
                pc.audit_scene(alternate,self.theme,self.png[self.theme])
        for change in ('no-warm','claimed-warm-legacy','clock-alias','missing-proof','minimal-proof'):
            altered = copy.deepcopy(group)
            g = altered['scenes']['picker']['gesture']
            if change=='no-warm': del altered['warm_verifier']
            elif change=='claimed-warm-legacy':
                legacy = copy.deepcopy(self.report['themes'][self.theme]); legacy['warm_verifier']=altered['warm_verifier']
                altered = legacy
            elif change=='clock-alias': g.update(tick=6,after_tick=6)
            elif change=='missing-proof': del g['physical_receipt']
            else: g['physical_receipt'] = dict(bridge_pid=910,anchor=target['anchor'],recipe=4,host_pid=row['pid'])
            with self.subTest(change=change),self.assertRaises(RuntimeError):
                pc.audit_scene(altered,self.theme,self.png[self.theme])

    def test_reject_mutations(self):
        changes = {
            '':dict(wda=0,affinity_error=87,visible=False,foreground=42,hwnd=56,pid=111,matched_pid=99,
                    host_pid=7,created_100ns=42,generation=True,fixture=99,start_qpc=pp.HZ+1,dpi=120,
                    width=285,height=349,rect=[0,0,285,348],source='picker/EndDraw',canvas_source='screen',
                    theme='blue-dark',point=[96,95],copied='#2385C0',binding='other',action=[67],
                    bound=False,focus_seen=False,hook_rearmed=False,sequence_before=3,sequence_increment=3,
                    sequence_after=0,copy_start_qpc=pp.HZ,copy_end_qpc=pp.HZ,corroboration='ACK',
                    ms=34.999,frame_ns=10**9,**{'file-final':{}}),
            'gesture':dict(marker=0,observed=7,pid=1,hwnd=66,clock_matched=False,qpc_ns=10**9+1),
            'gui':dict(focus=88,capture=88),
            'submission':dict(matched_cells=120,generation=2,created_100ns=42,canvas_sha256='a'*64),
            'file':dict(name='picker-final.png',sha256='c'*64),
            'toast':dict(pid=99,copy_sequence=2,picker_hwnd=1,start_qpc=pp.HZ,foreground=88,wda=17)}
        for key,fields in changes.items():
            for field,value in fields.items():
                data = copy.deepcopy(self.report)
                scenes = data['themes'][self.theme]['scenes']
                row = scenes['picker']
                (scenes['toast'] if key=='toast' else row[key] if key else row)[field] = value
                with self.subTest(section=key,field=field),self.assertRaises(RuntimeError):
                    pc.audit_matrix(data,self.png)

    def test_changed_png_even_with_recomputed_file_hash(self):
        frame = synthetic.Presentation.canvas(self.theme)
        frame[24,29,0] ^= 1
        bad = synthetic.Presentation.png(frame)
        data = copy.deepcopy(self.report)
        data['themes'][self.theme]['scenes']['picker']['file']['sha256'] = hashlib.sha256(bad).hexdigest()
        with self.assertRaises(RuntimeError):
            pc.audit_matrix(data,{**self.png,self.theme:bad})
        with self.assertRaises(RuntimeError):
            pc.audit_matrix(data,{})

    def test_missing_or_late_and_replayed_statistics(self):
        for key in ('late','missing','stats','marker','summary','clock','pid'):
            data = copy.deepcopy(self.report)
            first,second,*_ = data['themes'].values()
            row = first['scenes']['picker']
            if key=='late':
                row['frame_ns'] += 1
                row['submission'].update(observed_ns=row['frame_ns'],composed_frame_ns=row['frame_ns'])
                row['ms'] = 35.000001
                capture.Run(self.root,data).audit()
                self.assertIn('picker',data['limits_exceeded'])
            elif key=='missing':
                del row['submission']
                capture.Run(self.root,data).audit()
                self.assertTrue(any(scene=='picker' for _,scene,_ in data['gaps']))
            elif key=='stats':
                data['stats']['picker']['measured'] -= 1
            elif key=='marker':
                second['scenes']['picker']['gesture']['marker'] = row['gesture']['marker']
            elif key=='summary':
                data['picker_submissions']['requests'] -= 1
            elif key=='pid':
                first['processes'][0]['creation'] += 1
            else:
                data['qpc_hz'] += 1
            with self.subTest(key=key),self.assertRaises((RuntimeError,KeyError)):
                pc.audit_matrix(data,self.png)

    def test_other_tools_cannot_use_picker_path(self):
        for wda in (17,1,None):
            data = copy.deepcopy(self.report)
            scenes = data['themes'][self.theme]['scenes']
            scenes['f1'] = dict(scenes['picker'],scene='f1',wda=wda)
            capture.Run(self.root,data).audit()
            self.assertIn([self.theme,'f1','protected or unknown affinity'],data['gaps'])


if __name__=='__main__':
    unittest.main()
