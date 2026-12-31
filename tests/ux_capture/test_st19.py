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

    def test_region_observation_revalidates_final_pixels(self):
        from PIL import Image,ImageDraw
        w,h = 1120,740
        base = fixtures.pattern(w,h,0)
        box = w//4,h//4,3*w//4,3*h//5
        scene = Image.blend(base,Image.new('RGB',base.size,'#151412'),.36)
        scene.paste(base.crop(box),box[:2])
        ImageDraw.Draw(scene).rectangle(box,outline='#c96442',width=2)
        base,good = (np.asarray(p)[:,:,::-1].copy() for p in (base,scene))
        self.s.wait,self.s.save,self.s.log = Mock(),Mock(),Mock()
        geometry = dict(hwnd=11,pid=5,rect=(0,0,w,h),dpi=96,foreground=11,visible=True,wda=0,layer='native')
        for valid,final in ((True,good),(False,np.zeros_like(good)),(False,base)):
            self.s.save.reset_mock()
            self.s.stable_frame = Mock(side_effect=[(110,good,dict(geometry)),(370,final,dict(geometry))])
            rec = dict(scene='region',selection=list(box))
            with self.subTest(valid=valid), patch.multiple(session,pump=Mock(),qpc=lambda:100,clock=lambda:1,
                    pidof=lambda _:5,foreground=lambda:11,FREQ=1000,scene_content=Mock(side_effect=[True,valid])):
                self.s.observe(rec,'region',100,base,.24,5,expected=11)
            if valid:
                self.assertTrue(rec.get('settled_content_seen'))
                self.assertFalse(rec.get('timeout',False))
                self.assertIn('',[call.args[2] if len(call.args)>2 else '' for call in self.s.save.call_args_list])
                self.assertIn('-base',[call.args[2] for call in self.s.save.call_args_list if len(call.args)>2])
            else:
                self.assertTrue(rec.get('timeout'))
                self.assertFalse(rec.get('settled_content_seen',True))
                self.assertNotIn('',[call.args[2] if len(call.args)>2 else '' for call in self.s.save.call_args_list])


    def test_navigation_all_palettes(self):
        capture.test_palettes()


class DualColdStatsTests(unittest.TestCase):
    def test_home_limit_uses_entry_span_without_hiding_original_measurement(self):
        homes=[dict(scene='home',ms=1100+i) for i in range(4)]
        proofs=[dict(fresh_copy_total_ms=1100+i,app_cold_first_frame_ms=597+i) for i in range(4)]
        row=fixtures.summarize(homes,cold_starts=proofs)['home']
        self.assertEqual(row['metric'],'app_cold_first_frame_ms')
        self.assertEqual((row['maximum'],row['limit_met']),(600,True))
        self.assertEqual(row['fresh_copy_total_ms']['maximum'],1103)
        proofs[-1]['app_cold_first_frame_ms']=600.01
        self.assertFalse(fixtures.summarize(homes,cold_starts=proofs)['home']['limit_met'])
        row=fixtures.summarize(homes,cold_starts=[])['home']
        self.assertEqual((row['measured'],row['unmeasured'],row['limit_met']),(0,4,None))


class ProcessLifetimeTests(unittest.TestCase):
    """Pure mock of actual Session.members and finish; never open a real PID."""
    KEYGUARD = 'CoopTools_KeyGuard.exe'

    def setUp(self):
        self.s = session.Session(Mock(report={'themes':{}},root=Path('.')),'blue-light',Mock())
        self.s.procs = {101:(11,fixtures.HOST,100),102:(12,self.KEYGUARD,120)}
        self.s.earliest = 90
        self.s.clip = Mock()
        self.s.log = Mock()
        self.active = {9,101}
        self.wait_states = {11:258,12:0}
        self.births = {11:100,12:120}
        self.pids = {11:101,12:102}
        self.exits = {11:dict(running=False,exit_code=0,exit_hex='0x00000000',exit_time_ns=1000),
                      12:dict(running=False,exit_code=0,exit_hex='0x00000000',exit_time_ns=2000)}
        self.discovery = {}
        self.jobs = self.enterContext(patch.object(session,'job_pids',side_effect=lambda:set(self.active)))
        self.wait = self.enterContext(patch.object(session,'wait',side_effect=lambda h,_:self.wait_states[h]))
        self.enterContext(patch.object(session,'born',side_effect=lambda h:self.births[h]))
        self.enterContext(patch.object(session,'process_status',side_effect=self.fake_status))
        self.enterContext(patch.object(session.os,'getpid',return_value=9))
        self.enterContext(patch.object(session,'qpc',return_value=400))
        self.enterContext(patch.object(session,'api',side_effect=self.fake_api))
        self.owned = self.enterContext(patch.object(session,'owned_process',side_effect=self.fake_owned))
        self.closed = self.enterContext(patch.object(session,'close'))

    def fake_status(self,h):
        return dict(running=True) if self.wait_states[h]==258 else dict(self.exits[h])

    def fake_api(self,lib,name,*types):
        if name=='GetProcessId':
            return lambda h:self.pids[h]
        if name=='OpenProcess':
            return lambda access,inherit,pid:self.discovery[pid][0]
        if name=='QueryFullProcessImageNameW':
            def image(h,flags,buf,n):
                path = next(path for probe,owned,path in self.discovery.values() if probe==h)
                buf.value=str(path)
                return True
            return image
        self.fail('unexpected real API seam '+name)

    def fake_owned(self,pid,path):
        _,h,expected=self.discovery[pid]
        self.assertEqual(path,expected)
        return h

    def add_discovery(self,pid,path):
        self.discovery[pid]=(31,13,path)
        self.births[31]=self.births[13]=130
        self.pids[13]=pid
        self.wait_states[13]=258
        self.active.add(pid)

    def test_known_keyguard_can_retire_normally_without_losing_identity(self):
        self.assertEqual(self.s.members(),{9,101})
        self.assertEqual(self.s.procs[102],(12,self.KEYGUARD,120))
        retired=self.s.retired_guards[102]
        self.assertEqual((retired['pid'],retired['image'],retired['creation']),(102,self.KEYGUARD,120))
        self.assertEqual((retired['running'],retired['exit_code'],retired['exit_time_ns']),(False,0,2000))
        self.assertIs(retired['retired_while_running'],True)
        self.assertEqual(retired['retired_qpc'],400)
        self.assertEqual(self.s.members(),{9,101})
        self.assertEqual([call.args[0] for call in self.s.log.call_args_list],['process-retired'])
        self.closed.assert_not_called()
        self.assertGreaterEqual(self.s.guard.verify.call_count,2)
        self.assertGreaterEqual(self.s.clip.verify.call_count,2)

    def test_signaled_guard_in_first_job_snapshot_rechecks_once(self):
        self.jobs.side_effect=[{9,101,102},{9,101}]
        self.assertEqual(self.s.members(),{9,101})
        self.assertEqual(self.jobs.call_count,2)
        self.assertIn(102,self.s.retired_guards)
        self.closed.assert_not_called()

    def test_signaled_guard_still_in_job_after_recheck_rejected(self):
        self.active.add(102)
        with self.assertRaises(RuntimeError):
            self.s.members()
        self.assertFalse(getattr(self.s,'retired_guards',{}))
        self.closed.assert_not_called()

    def test_prior_guard_pid_reappearance_is_not_a_new_process(self):
        self.assertEqual(self.s.members(),{9,101})
        self.active.add(102)
        with self.assertRaises(RuntimeError):
            self.s.members()
        self.owned.assert_not_called()
        self.closed.assert_not_called()

    def test_rearmed_guard_must_have_new_verified_staged_pid(self):
        self.assertEqual(self.s.members(),{9,101})
        self.add_discovery(103,self.s.root/self.KEYGUARD)
        self.assertEqual(self.s.members(),{9,101,103})
        self.assertEqual(self.s.procs[102],(12,self.KEYGUARD,120))
        self.assertEqual(self.s.procs[103],(13,self.KEYGUARD,130))
        self.owned.assert_called_once_with(103,self.s.root/self.KEYGUARD)
        self.closed.assert_called_once_with(31)  # temporary query handle only

    def test_missing_live_or_abnormal_or_wrong_identity_guard_rejected(self):
        for field,value in (('wait',258),('exit',7),('birth',121),('pid',777)):
            with self.subTest(field=field):
                self.wait_states[12]=258 if field=='wait' else 0
                self.exits[12]['exit_code']=value if field=='exit' else 0
                self.births[12]=value if field=='birth' else 120
                self.pids[12]=value if field=='pid' else 102
                with self.assertRaises(RuntimeError):
                    self.s.members()
                self.assertFalse(getattr(self.s,'retired_guards',{}))
        self.closed.assert_not_called()

    def test_host_shell_and_other_products_cannot_retire_early(self):
        for image in (fixtures.HOST,fixtures.SHELL,'CoopTools_SearchService.exe'):
            with self.subTest(image=image):
                self.s.procs[102]=(12,image,120)
                with self.assertRaises(RuntimeError):
                    self.s.members()
                self.assertFalse(getattr(self.s,'retired_guards',{}))
        self.closed.assert_not_called()

    def test_controller_absent_rejected_even_if_guard_retires(self):
        self.active.remove(9)
        with self.assertRaisesRegex(RuntimeError,'Job'):
            self.s.members()
        self.assertFalse(getattr(self.s,'retired_guards',{}))

    def test_unknown_conhost_or_outside_staged_image_rejected(self):
        self.active.add(102)
        self.wait_states[12]=258
        for path in (self.s.root/'conhost.exe',
                     Path('C:/Windows/System32/conhost.exe'),
                     Path('C:/outside')/self.KEYGUARD):
            with self.subTest(path=path):
                self.closed.reset_mock()
                self.add_discovery(103,path)
                with self.assertRaisesRegex(RuntimeError,'unexpected process image'):
                    self.s.members()
                self.owned.assert_not_called()
                self.closed.assert_called_once_with(31)
                self.assertNotIn(103,self.s.procs)

    def test_cleanup_collects_retained_retired_guard_exactly_once(self):
        self.assertEqual(self.s.members(),{9,101})
        self.active={9}
        self.wait_states[11]=0
        self.s.finish()
        rows=self.s.report['processes']
        self.assertEqual({row['pid'] for row in rows},{101,102})
        self.assertEqual(len(rows),2)
        guard_row=next(row for row in rows if row['pid']==102)
        self.assertEqual(guard_row,self.s.retired_guards[102])
        self.assertTrue(self.s.report['cleanup'])
        self.assertTrue(self.s.report['cleanup_steps']['job_drained'])
        self.assertCountEqual([call.args[0] for call in self.closed.call_args_list],[11,12])
        self.s.clip.cleanup.assert_called_once()

    def test_cleanup_rejects_changed_retired_proof(self):
        self.assertEqual(self.s.members(),{9,101})
        self.active={9}
        self.wait_states[11]=0
        self.exits[12]['exit_time_ns']+=1
        with self.assertRaises(RuntimeError):
            self.s.finish()
        self.assertFalse(self.s.report['cleanup'])
        self.assertTrue(self.s.report['cleanup_steps']['job_drained'])
        self.assertCountEqual([call.args[0] for call in self.closed.call_args_list],[11,12])


class ResultWatchTests(unittest.TestCase):
    def setUp(self):
        import shutil, uuid
        self.shutil = shutil
        self.base = session.ROOT/'.build'/'tmp'/f'st19_rw_{uuid.uuid4().hex[:8]}'
        self.base.mkdir(parents=True,exist_ok=True)
        self.addCleanup(lambda: shutil.rmtree(self.base,ignore_errors=True))

    def test_event_driven_latch_catches_fast_consumer_cleanup_deterministically(self):
        import threading, time
        payload = '{"status":"ok","blocks":[{"text":"ALPHA"}],"text":"ALPHA 238"}'
        for i in range(20):
            watch = session.ResultWatch(self.base)
            latch = watch.root/'.result_watch.latch'
            self.assertTrue(latch.exists() and latch.stat().st_size==0)
            folder = watch.root/f'job-ocr_fast_{i}'
            folder.mkdir()
            tmp = folder/'result.tmp'
            tmp.write_text(payload,encoding='ascii')
            deleted = threading.Event()
            def fast_consumer():
                deadline = time.monotonic()+1.0
                while latch.exists() and time.monotonic()<deadline:
                    time.sleep(.0002)
                self.shutil.rmtree(folder,ignore_errors=True)
                deleted.set()
            t = threading.Thread(target=fast_consumer,daemon=True)
            tmp.rename(folder/'result.json')
            t.start()
            watch.worker.join(2)
            t.join(2)
            self.assertFalse(watch.worker.is_alive())
            self.assertIsNone(watch.error)
            self.assertIsInstance(watch.completed,int)
            self.assertEqual(watch.seen,folder.name)
            self.assertEqual(watch.result['status'],'ok')
            self.assertIn('ALPHA',watch.result['text'])
            self.assertTrue(deleted.is_set())
            self.assertFalse(latch.exists())
            self.assertFalse(folder.exists())

    def test_cancel_without_result_wakes_immediately_and_clears_latch(self):
        import time
        watch = session.ResultWatch(self.base)
        latch = watch.root/'.result_watch.latch'
        self.assertTrue(latch.exists())
        t0 = time.monotonic()
        watch.done.set()
        watch.worker.join(1)
        self.assertLess(time.monotonic()-t0,0.5)
        self.assertFalse(watch.worker.is_alive())
        self.assertIsNone(watch.error)
        self.assertIsNone(watch.result)
        self.assertFalse(latch.exists())

    def test_ambiguous_jobs_fails_closed_and_clears_latch(self):
        watch = session.ResultWatch(self.base)
        (watch.root/'job-ocr_a').mkdir()
        (watch.root/'job-ocr_b').mkdir()
        watch.worker.join(2)
        self.assertFalse(watch.worker.is_alive())
        self.assertIsNotNone(watch.error)
        self.assertIsNone(watch.result)
        self.assertFalse((watch.root/'.result_watch.latch').exists())


if __name__=='__main__':
    unittest.main()
