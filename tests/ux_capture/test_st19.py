# Purpose: ST19 synthetic input, focus, pixel and cleanup regressions
# Entry: py -3 -B -I tests/ux_capture/test_st19.py
# Scope: no product, window, clipboard, hook or desktop calls
# Thread: synchronous, simulated hook and clock delivery
# Ownership: fabricated bitmaps, ticks, PIDs and handles
# Failure: reject uncertain attribution and preserve the first exception
import sys

sys.dont_write_bytecode = True

import json
from pathlib import Path
import struct
import unittest
from unittest.mock import Mock,patch

import numpy as np
sys.path.insert(0,str(Path(__file__).resolve().parent))
import capture
import fixtures
import input_guard as guard
import screen
import session


class InputTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch.object(guard,'closed_observer',None))
        self.last = self.enterContext(patch.object(guard,'last_input',return_value=12))
        self.enterContext(patch.object(guard,'tick',return_value=20))
        self.enterContext(patch.multiple(guard.win,private_input=Mock(),job_pids=lambda:{5},
                          foreground=lambda:11,pidof=lambda w:5,gui_state=lambda w:dict(focus=11),
                          is_visible=lambda w:True,is_icon=lambda w:False))
        self.monitor = guard.InputGuard(Mock(data={}))
        self.monitor.thread = Mock()
        self.payload = screen.keyboard([[18]])[0]+screen.mouse(2)

    def emit(self,n,data,size):
        for i,key in enumerate((True,False)):
            offset = i*size+(16 if key else 24)
            stamp,token = struct.unpack_from('<I4xQ',data,offset)
            self.monitor.batch.observe(token,stamp,True,22,key)
        return n

    def test_delayed_clock(self):
        self.last.side_effect = [12,12,20]
        trace = {}
        self.monitor.send(self.emit,2,self.payload,40,11,5,trace)
        self.assertEqual((trace['keyboard'],trace['mouse'],trace['observed'],self.monitor.last),(1,1,2,20))

    def test_delayed_hooks(self):
        def delayed(n,data,size):
            self.last.return_value = 20
            sleep.side_effect = lambda _:self.emit(n,data,size)
            return n
        with patch.object(guard.time,'sleep') as sleep:
            self.monitor.send(delayed,2,self.payload,40,11,5)
        self.assertEqual(self.monitor.last,20)

    def test_unknown_intermediate_clock_fails_immediately(self):
        self.last.side_effect = [12,17,20]
        with self.assertRaises(guard.Interference):
            self.monitor.send(self.emit,2,self.payload,40,11,5)
        self.assertEqual(self.monitor.last,12)
        self.assertIsNone(self.monitor.batch)

    def test_wrong_device_tag_hardware_and_replay(self):
        batch = guard.Batch(9,0xfffffffe,1,[True])
        for token,stamp,inj,now,key in [(9,batch.stamp,True,1,False),(0,batch.stamp,True,1,True),
                (9,batch.stamp,False,1,True),(9,1,True,1,True),(9,batch.stamp,True,301,True)]:
            with self.assertRaises(guard.Interference):
                batch.observe(token,stamp,inj,now,key)
        batch.observe(9,batch.stamp,True,1,True)
        with self.assertRaises(guard.Interference):
            batch.observe(9,batch.stamp,True,1,True)

    def test_stop_retains_first_error_and_independent_reasons(self):
        self.monitor.error = 'external hardware input'
        self.monitor.thread.is_alive.return_value = False
        self.last.return_value = 13
        with patch.object(guard.win,'pidof',return_value=91):
            self.monitor.__exit__(ValueError,ValueError(),None)
        self.assertEqual(set(self.monitor.run.record.call_args.kwargs['issues']),
                         {'hook','clock','focus','observer'})
        with self.assertRaises(guard.Interference):
            guard.cleanup_tick(13)

    def test_cleanup_after_st_observer_cannot_adopt_foreign_tick(self):
        guard.closed_observer = (12,True)
        self.assertEqual(guard.cleanup_tick(3),12)
        self.last.return_value = 15
        with self.assertRaises(guard.Interference):
            guard.cleanup_tick(3)


class CaptureTests(unittest.TestCase):
    def setUp(self):
        self.s = session.Session(Mock(report={'themes':{}},root=Path('.')),'blue-light',Mock())
        self.s.screen = Mock(width=1200,height=800,anchor=3)
        self.s.members = Mock(return_value={5})
        self.s.find = Mock(return_value=11)
        self.s.child = Mock(pid=5)
        self.s.host = 11

    def test_binding_must_survive_rearm(self):
        data = Mock()
        data.read_text.side_effect = [json.dumps({'file_search':keys}) for keys in
                                      ([],['Alt','Space'],[])]
        with patch.multiple(session,safe=lambda _:data,pump=Mock(),pidof=lambda _:5):
            with self.assertRaisesRegex(RuntimeError,'binding lost'):
                self.s.binding('search-empty',{})
        self.s.guard.before_search.assert_called_once()

    def test_dispatch_only_counts_current_search(self):
        lines = [f't_us={t} tool={tool} stage={name} elapsed_us=5 status=0'
                 for t,tool,name in [(2,1,'show'),(10,1,'hook_message'),(11,20,'show'),
                                     (14,1,'show'),(15,1,'signaled'),(20,1,'pipe_done')]]
        self.assertEqual([e['stage'] for e in session.search_route(lines,10,16)],
                         ['hook_message','show','signaled'])

    def test_match_rejects_wrong_subject(self):
        self.s.procs = {5:(1,fixtures.HOST,11)}
        with patch.multiple(session,windows=lambda *_:[(11,5,session.NATIVE['host'],'')],pidof=lambda _:9):
            with self.assertRaisesRegex(RuntimeError,'PID'):
                session.Session.find(self.s,'host')

    def test_new_strokes_required_in_every_search_row(self):
        from PIL import Image,ImageDraw,ImageFont
        bitmap = Image.new('RGB',(680,260),'white')
        draw = ImageDraw.Draw(bitmap)
        base = np.zeros((260,680,3),dtype='u1')
        for row in range(3):
            draw.text((65,96+52*row),f'wuxsample {row}',font=ImageFont.load_default(size=16),fill='black')
            self.assertEqual(fixtures.scene_content('search-results',np.asarray(bitmap),base,96),row==2)

    def test_anchor_rejects_fullscreen_or_wrong_owner(self):
        d = screen.Desktop.__new__(screen.Desktop)
        d.guard,d.anchor,d.target,d.box = Mock(),11,12,(0,0,1200,800)
        d.focus_box = (1100,700,1132,732)
        with patch.multiple(screen,foreground=lambda:11,gui_state=lambda _:dict(focus=11),
                            hit=lambda _:11,is_visible=lambda _:True,pidof=lambda _:screen.os.getpid(),
                            rect=lambda _:d.focus_box):
            d.check_anchor()
            with patch.object(screen,'pidof',return_value=0),self.assertRaises(RuntimeError):
                d.check_anchor()
            d.focus_box = d.box
            with self.assertRaises(RuntimeError):
                d.check_anchor()

    def test_resize_and_bounds_reuse_deadline(self):
        a,b = (1,1,100,100),(1,1,120,120)
        self.s.screen.inspect.return_value = 11
        self.s.screen.grab.side_effect = [(100,'discard'),(110,'good')]
        rec = {}
        with patch.multiple(session,rect=Mock(side_effect=[(-1,1,99,99),a,a,b,b,b,b]),
                     pump=Mock(),affinity=lambda *args:1,pidof=lambda _:5,is_visible=lambda _:True,
                     dpi=lambda _:96,qpc=lambda:90,clock=lambda:1):
            stamp,pixels,e = self.s.stable_frame('search',11,2,rec)
            self.assertIsNone(self.s.stable_frame('search',11,1,rec))
        self.assertEqual((stamp,pixels,e['rect']),(110,'good',b))
        self.assertEqual(rec,dict(discarded_bounds=1,discarded_moving=1))

    def test_cleanup_does_not_hide_first_failure(self):
        self.s.startup = Mock(side_effect=ValueError('sensitive'))
        self.s.child = None
        self.s.screen.close.side_effect = RuntimeError('secondary')
        self.s.clip = Mock()
        with patch.object(session,'job_pids',return_value={session.os.getpid()}):
            with self.assertRaises(ValueError):
                self.s.run()
        self.s.clip.cleanup.assert_called_once()
        self.assertEqual(self.s.report['first_failure']['type'],'ValueError')
        self.assertNotIn('sensitive',json.dumps(self.s.report))
        self.assertTrue(self.s.report['cleanup_steps']['job_drained'])
        self.assertFalse(self.s.report['cleanup'])

    def test_ocr_times_from_request(self):
        self.s.samples['ocr-loading'] = dict(start_qpc=10,first_qpc=12)
        self.s.open = Mock(return_value=11)
        self.s.baseline = Mock(return_value='base')
        self.s.dismiss = Mock()
        self.s.begin = Mock(return_value={})
        self.s.observe = Mock(side_effect=lambda rec,*args,**kw:rec.update(first_qpc=90))
        watch = Mock(completed=70,error=None)
        watch.finish.return_value = dict(status='ok',blocks=[1],text='ALPHA')
        with patch.multiple(session,ResultWatch=lambda _:watch,FREQ=1000):
            self.s.ocr(False)
        self.assertEqual(self.s.observe.call_args.args[2],10)
        self.assertEqual(self.s.begin.return_value['completion_to_frame_ms'],20)

    def test_no_border_background_or_stale_frame(self):
        base = np.asarray(fixtures.pattern(1280,800,0))[:,:,::-1]
        rect = np.full_like(base,230)
        rect[12:-12,12:-12] = 50
        rect[14:-14,14:-14] = 210
        self.assertFalse(fixtures.usable(rect,base))
        self.assertFalse(fixtures.usable(base,base))
        rect[:480,:960] = np.asarray(fixtures.fixture('table'))[:,:,::-1]
        self.assertTrue(fixtures.usable(rect,base))
        dim = np.rint(base*.54+17*.46).astype('u1')
        self.assertTrue(fixtures.scene_content('f1',dim,base,96))
        self.assertFalse(fixtures.scene_content('f1',rect,base,96))

    def test_navigation_all_palettes(self):
        capture.test_palettes()


if __name__=='__main__':
    unittest.main()
