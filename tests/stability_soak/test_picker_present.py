# Purpose: offline negative cases for protected first-submission diagnostics
# Entry: unittest discover
# Scope: synthetic messages and local self-owned pipe only
# Thread: test controller
# Ownership: no screen, input, clipboard, product or external process access
# Failure: all forged, stale and missing samples must remain unverified
import sys

sys.dont_write_bytecode = True

import ctypes as c
import io
import os
from pathlib import Path
import unittest
import numpy as np
from unittest.mock import Mock, patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import run_chaos_soak as runner
import frames
import picker_present as pp
from win import K, D, P, W, api, check, close, ref


class PickerEvidence(unittest.TestCase):
    def setUp(self):
        self.args = [12,12,44,55,66,2,10**9,2*10**9]
        self.row = [1,12,44,55,66,2,pp.HZ,pp.HZ+1,pp.HZ+pp.HZ*35//1000,1]

    def test_switch(self):
        for value in ('0',' 1','01','1 ','yes','1'):
            env = {pp.SWITCH:value,'COOP_PICKER_SESSION':'untrusted',pp.SWITCH+'_EXTRA':'1'}
            enabled = runner.sanitize_environment(env)
            self.assertEqual(enabled,[pp.SWITCH] if value=='1' else [])
            self.assertNotIn('COOP_PICKER_SESSION',env)
            with patch.dict(os.environ,{pp.SWITCH:value}):
                channel = pp.Channel(env)
                self.assertEqual(channel.enabled,value=='1')
                self.assertEqual('COOP_PICKER_SESSION' in env,value=='1')
                if channel.enabled:
                    self.assertRegex(env['COOP_PICKER_SESSION'],r'^[0-9a-f]{32}$')

    def test_exact_limit_and_composition(self):
        proof = pp.verify(pp.WIRE.pack(*self.row),*self.args)
        self.assertTrue(proof['submit_within_35ms'])
        self.assertIsNone(proof['composed_frame_ns'])
        self.row[8] += 1
        late = pp.verify(pp.WIRE.pack(*self.row),*self.args)
        self.assertFalse(late['submit_within_35ms'])
        stats = pp.summary([proof,late,{},dict(source='unverified')])
        self.assertEqual((stats['requests'],stats['late'],stats['unverified']),(4,1,2))
        self.assertEqual(stats['composition'],'unverified')
        for source in ('protected','ACK','picker/EndDraw','composed-client'):
            frame = dict(source=source,visible=True,hwnd=55,pid=12,frame_ns=1020000000,
                         submission=proof,sha256='0a'*32)
            with self.assertRaises(RuntimeError):
                frames.audit_frame(frames.timing(1,pp.KEY,10**9,frame),10**9,12,55)

    def test_wrong_writer_or_partial(self):
        raw = pp.WIRE.pack(*self.row)
        for payload in (raw[:-1],raw+b'\0',raw*2,b'ACK',bytes(80)):
            with self.assertRaises(RuntimeError):
                pp.verify(payload,*self.args)
        with self.assertRaises(RuntimeError):
            pp.verify(raw,99,*self.args[1:])

    def test_reject_forgery_replay_and_failure(self):
        for field,value in enumerate((2,13,45,56,67,1,pp.HZ+1,pp.HZ,0,0)):
            row = self.row.copy()
            row[field] = value
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                pp.verify(pp.WIRE.pack(*row),*self.args)
        for sample,submit in ((pp.HZ+5,pp.HZ+5),(pp.HZ+2,pp.HZ+1),(pp.HZ+2,pp.HZ*2+1)):
            self.row[7:9] = sample,submit
            with self.assertRaises(RuntimeError):
                pp.verify(pp.WIRE.pack(*self.row),*self.args)

    def test_capture_never_reads_protected_or_ambiguous_picker(self):
        with patch.object(sys,'path',[str(Path(__file__).resolve().parents[1]/'ux_capture'),*sys.path]):
            import session
        owner = Mock()
        owner.screen.inspect.return_value = owner.find.return_value = 55
        def affinity(w,ptr):
            ptr._obj.value = policy
            return success
        with patch.multiple(session,rect=lambda w:(0,0,284,348),dpi=lambda w:96,
                            is_visible=lambda w:True,pidof=lambda w:12,affinity=affinity):
            for policy,success in ((17,True),(0,False),(0,True)):
                stamp,pixels,evidence = session.Session.frame(owner,'picker',55)
                self.assertIsNone(pixels)
                self.assertEqual(evidence['wda'],policy if success else None)
        owner.screen.grab.assert_not_called()

    def test_visibility_and_owner(self):
        from input_guard import Interference
        state = dict(focus=55,capture=55)
        with patch.multiple(pp.win,private_input=Mock(),job_pids=lambda:{12},wait=lambda h,t:258,
                            verify_child=lambda h,p:44,pidof=lambda w:12,gui_state=lambda w:state,
                            foreground=lambda:55,is_visible=lambda w:True,is_icon=lambda w:False), \
                patch.object(pp,'api',return_value=lambda *args:0), \
                patch.object(pp.frames,'display_policy',return_value=17):
            state['capture'] = 0
            with self.assertRaises(Interference):
                pp.visible(55,12,100,44)
            state['capture'] = 55
            for name,fn in (('foreground',lambda:9),('is_icon',lambda w:True),
                            ('is_visible',lambda w:False),('pidof',lambda w:99),
                            ('verify_child',lambda h,p:45)):
                with patch.object(pp.win,name,fn), self.assertRaises(Interference):
                    pp.visible(55,12,100,44)
            with patch.object(pp.frames,'display_policy',return_value=0), self.assertRaises(Interference):
                pp.visible(55,12,100,44)

    @patch('picker_present.win.private_input')
    @patch('picker_present.fixture_at_cursor')
    @patch('picker_present.visible')
    def test_local_transport(self,*mocks):
        import time
        with patch.dict(os.environ,{pp.SWITCH:'1'}):
            channel = pp.Channel({})
        pid = os.getpid()
        with channel.arm(66):
            client = api(K,'CreateFileW',P,W,D,D,P,D,D,P)(
                r'\\.\pipe\CoopTools.Picker.'+channel.token,0x40000000,0,None,3,0x100000,None)
            self.assertNotEqual(client,P(-1).value)
            try:
                server = D()
                check(api(K,'GetNamedPipeServerProcessId',D,P,P)(client,ref(server)))
                self.assertEqual(server.value,pid)
                now = time.perf_counter_ns()
                tick = now*pp.HZ//10**9
                raw = pp.HEADER.pack(2,pid,44,55,66,1,pp.HZ,tick-9,tick-8,121,tick-7,tick-6,
                                     100,200,tick-20,101,tick-5,9,210,tick-2,96,284,348,0)
                n = D()
                check(api(K,'WriteFile',D,P,P,D,P,P)(client,raw,len(raw),ref(n),None))
                self.assertEqual(n.value,len(raw))
                mocks[0].return_value = (96,284,348)
                with patch.object(pp,'_timing',return_value=(tick-3,201,tick-5,101,100)):
                    proof = channel.collect(55,pid,None,44,now-1000000)
                self.assertEqual(proof['source'],pp.SOURCE,proof)
                self.assertIsNone(channel.canvas)
                self.assertEqual(channel.collect(55,pid,None,44,now-1000000)['source'],'unverified')
            finally:
                close(client)


class Presentation(unittest.TestCase):
    def setUp(self):
        t = pp.HZ
        self.header = [2,12,44,55,66,2,t,t+1,t+2,121,t+3,t+4,100,200,t-1,101,t+5,3,150,t+7,96,284,348,0]
        self.witness = (t+6,201,t+5,101,101)
        self.start = 10**9
        self.end = self.start+35_000_000

    def parse(self,theme=None,canvas=b'',header=None,witness=None):
        return pp.parse(pp.HEADER.pack(*(header or self.header))+canvas,witness or self.witness,
                        12,12,44,55,66,2,self.start,self.end,theme,(96,284,348))

    def test_dxgi_and_layered(self):
        for kind in ('dxgi','layered'):
            if kind=='layered':
                self.header[17:19] = [0,0]
            proof,canvas = self.parse()
            self.assertIsNone(canvas)
            self.assertEqual(pp.audit(proof,self.start,12,55,44,2,66),self.end)
            self.assertEqual(proof['composed_frame_ns']-proof['start_ns'],35_000_000)
            self.end += 1
            late,_ = self.parse()
            self.assertGreater(pp.audit(late,self.start,12,55)-self.start,35_000_000)
            self.end -= 1
        with self.assertRaises(RuntimeError):
            self.parse(witness=(*self.witness[:4],100))

    def test_no_evidence_substitution(self):
        t = pp.HZ
        for key,bad in enumerate((1,99,0,0,55,3,t+1,t,t+3,120,t+2,t+3,101,0,t+4,100,t+4,0,0,t+5,95,285,349,1)):
            header = self.header.copy()
            header[key] = bad
            with self.subTest(key=pp.FIELDS[key]),self.assertRaises(RuntimeError):
                self.parse(header=header)
        for key,bad in ((12,0),(14,0),(15,99),(17,2**32),(18,2**32),(19,t*2)):
            header = self.header.copy()
            header[key] = bad
            with self.subTest(extra=pp.FIELDS[key],bad=bad),self.assertRaises(RuntimeError):
                self.parse(header=header)
        for witness in ((0,201,t+5,101,101),(t+4,201,t+5,101,101),(t+6,0,t+5,101,101),
                        (t+6,201,t+4,101,101),(t+6,201,t+5,0,0),(t+6,201,t+5,101,102),
                        (t*2,201,t+5,101,101),(t+6,201,t*2,101,101)):
            with self.subTest(witness=witness),self.assertRaises(RuntimeError):
                self.parse(witness=witness)
        with self.assertRaises(RuntimeError):
            self.parse(canvas=b'junk')
        proof,_ = self.parse()
        for key in proof:
            partial = proof.copy()
            del partial[key]
            with self.subTest(key=key),self.assertRaises(RuntimeError):
                pp.audit(partial,self.start,12,55)
        for key,bad in dict(composed_frame_ns=self.end-1,source='picker/EndDraw',fixture_match=1,
                            generation=True,submit_ms=0,peer=99,observed_ns=self.start).items():
            with self.assertRaises(RuntimeError):
                pp.audit(dict(proof,**{key:bad}),self.start,12,55)
        for params in ((13,55,44,2,66),(12,56,44,2,66),(12,55,43,2,66),(12,55,44,1,66),(12,55,44,2,67)):
            with self.assertRaises(RuntimeError):
                pp.audit(proof,self.start,*params)

    @staticmethod
    def canvas(theme):
        dark = theme.endswith('dark')
        frame = np.full((348,284,4),24 if dark else 200,dtype=np.uint8)
        frame[:,:,3] = 255
        for i in range(11):
            for j in range(11):
                x,y = 21+22*i,16+22*j
                frame[y:y+21,x:x+21,:3] = (193,133,35)
        frame[270:286,105:172:4,:3] = 225 if dark else 25
        frame[294:306,55:215:4,:3] = pp.ACCENTS[theme][::-1]
        return frame

    @staticmethod
    def png(frame):
        from PIL import Image
        output = io.BytesIO()
        Image.fromarray(frame[:,:,2::-1].copy()).save(output,format='PNG',compress_level=1)
        return output.getvalue()

    def test_all_themes_and_wrong_canvas(self):
        for index,theme in enumerate(pp.THEMES[1:],1):
            self.header[-1] = index
            frame = self.canvas(theme)
            proof,parsed = self.parse(theme,frame.tobytes())
            self.assertTrue(np.array_equal(frame,parsed))
            png = self.png(parsed)
            self.assertTrue(pp.audit_canvas(proof,png,theme))
            with self.assertRaises(RuntimeError):
                pp.audit(proof,self.start,12,55)
            for bad in (png[:-1],png+b'x',self.png(frame[:-1])):
                with self.assertRaises(RuntimeError):
                    pp.audit_canvas(proof,bad,theme)
            for other in pp.THEMES[1:]:
                if theme!=other:
                    with self.assertRaises(RuntimeError):
                        pp.audit_canvas(proof,png,other)
                    with self.assertRaises(RuntimeError):
                        self.parse(theme,self.canvas(other).tobytes())
            frame[0,0,0] ^= 1
            with self.assertRaises(RuntimeError):
                pp.audit_canvas(proof,self.png(frame),theme)
            frame[24,29,0] ^= 1
            for bad in (frame.tobytes(),frame.tobytes()[:-1],b''):
                with self.assertRaises(RuntimeError):
                    self.parse(theme,bad)

    def test_directed_canvas_transport(self):
        # Only the pipe is live. No HWND, desktop switch, DWM query or screen IO.
        def calls(lib,name,*types):
            if lib is pp.U:
                return {'GetPropW':lambda *_:0,'SetPropW':lambda *_:1,'RemovePropW':lambda *_:1}[name]
            return api(lib,name,*types)
        env = {'coop_picker_canvas':'stale'}
        theme = 'blue-dark'
        pid = os.getpid()
        with patch.dict(os.environ,{pp.SWITCH:'1'}),patch.object(pp,'api',calls), \
                patch.multiple(pp.win,private_input=Mock(),private_desktop='synthetic',creation=lambda _:77), \
                patch.multiple(pp,visible=lambda *_:(96,284,348),fixture_at_cursor=Mock(),_timing=lambda:self.witness):
            pp.Channel(env)
            self.assertFalse(any(k.upper()=='COOP_PICKER_CANVAS' for k in env))
            channel = pp.Channel(env,theme)
            self.assertEqual(env['COOP_PICKER_CANVAS'],f'{theme}:{pid}:77:synthetic')
            with channel.arm(66):
                client = api(K,'CreateFileW',P,W,D,D,P,D,D,P)(
                    r'\\.\pipe\CoopTools.Picker.'+channel.token,0x40000000,0,None,3,0x100000,None)
                self.assertNotEqual(client,P(-1).value)
                try:
                    self.header[1],self.header[5],self.header[-1] = pid,1,4
                    frame = self.canvas(theme)
                    raw = pp.HEADER.pack(*self.header)+frame.tobytes()
                    n = D()
                    check(api(K,'WriteFile',D,P,P,D,P,P)(client,raw,len(raw),ref(n),None))
                    self.assertEqual(n.value,len(raw))
                    with patch.object(pp.time,'perf_counter_ns',return_value=self.end):
                        proof = channel.collect(55,pid,None,44,self.start)
                    self.assertEqual(proof['source'],pp.SOURCE,proof)
                    self.assertTrue(pp.audit_canvas(proof,self.png(channel.canvas),theme))
                finally:
                    close(client)
            self.assertIsNone(channel.canvas)

    def test_process_local_dwm_counters_build_26300(self):
        t = pp.HZ
        for witness in ((t+6,2,t+5,1,1),(t+6,2,t+6,1,0)):
            proof,canvas = self.parse(witness=witness)
            self.assertIsNone(canvas)
            self.assertEqual(pp.audit(proof,self.start,12,55,44,2,66),self.end)
            self.assertTrue(proof['submit_within_35ms'])
        coincidental = self.header.copy()
        coincidental[12],coincidental[13],coincidental[15] = 1,2,2
        for layered in (False,True):
            header = coincidental.copy()
            if layered:
                header[17:19] = [0,0]
            proof,_ = self.parse(header=header,witness=(t+7,3,t+6,2,2))
            self.assertEqual(pp.audit(proof,self.start,12,55,44,2,66),self.end)
        layered_local = self.header.copy()
        layered_local[17:19] = [0,0]
        proof,_ = self.parse(header=layered_local,witness=(t+6,2,t+5,1,1))
        self.assertEqual(pp.audit(proof,self.start,12,55,44,2,66),self.end)
        local_witness = (t+6,2,t+5,1,1)
        for label,mut_h,mut_w in (
            ('compose>seen',{},(t+6,2,t+4,1,1)),
            ('future-fence',{19:t*2},local_witness),
            ('future-seen',{},(t+6,2,t*2,1,1)),
            ('future-blank',{},(t*2,2,t+5,1,1)),
            ('frame==frame0',{15:100},local_witness),
            ('frame<frame0',{15:99},local_witness),
            ('repaint<visible',{11:t+2},local_witness),
            ('blank<=repaint',{},(t+4,2,t+5,1,1)),
            ('confirmed>latest',{},(t+6,2,t+5,1,2)),
            ('refresh0==0',{13:0},local_witness),
            ('refresh==0',{},(t+6,0,t+5,1,1)),
            ('latest==0',{},(t+6,2,t+5,0,0)),
            ('layered-unconfirmed-zero',{17:0,18:0},(t+6,2,t+5,1,0)),
            ('layered-unconfirmed-lag',{17:0,18:0},(t+6,3,t+5,2,1)),
            ('layered-unconfirmed-later-seen',{17:0,18:0},(t+6,3,t+6,2,1)),
            ('partial-dxgi-no-present',{17:0},local_witness),
            ('partial-dxgi-no-flip',{18:0},local_witness),
        ):
            header = self.header.copy()
            for idx,val in mut_h.items():
                header[idx] = val
            with self.subTest(case=label),self.assertRaises(RuntimeError):
                self.parse(header=header,witness=mut_w)

    def test_process_local_collect_transport(self):
        t = pp.HZ
        pid = os.getpid()
        for kind,present_pair,timings,clocks,expect_reason in (
            ('dxgi-local',(3,150),[(t+6,2,t+5,1,0)],[self.start,self.end],None),
            ('dxgi-upcoming-vblank',(3,150),[(t+6,2,t+6,1,0)],[self.start,self.start,self.end],None),
            ('dxgi-future-witness-timeout',(3,150),[(t+10*t,2,t+10*t,1,0)],
             [self.start,self.start+300_000_000],'DWM witness clock ahead'),
            ('layered-local-settle',(0,0),[(t+6,2,t+5,1,0),(t+6,3,t+5,2,2)],
             [self.start,self.start+1_000_000,self.end],None),
            ('layered-local-timeout',(0,0),[(t+6,2,t+5,1,0)],[self.start,self.start+300_000_000],
             'DWM frame not confirmed'),
        ):
            with self.subTest(kind=kind),patch.dict(os.environ,{pp.SWITCH:'1'}), \
                    patch.multiple(pp.win,private_input=Mock()), \
                    patch.multiple(pp,visible=lambda *_:(96,284,348),fixture_at_cursor=Mock()):
                channel = pp.Channel({})
                with channel.arm(66):
                    client = api(K,'CreateFileW',P,W,D,D,P,D,D,P)(
                        r'\\.\pipe\CoopTools.Picker.'+channel.token,0x40000000,0,None,3,0x100000,None)
                    self.assertNotEqual(client,P(-1).value)
                    try:
                        header = self.header.copy()
                        header[1],header[5],header[17],header[18] = pid,1,*present_pair
                        raw = pp.HEADER.pack(*header)
                        n = D()
                        check(api(K,'WriteFile',D,P,P,D,P,P)(client,raw,len(raw),ref(n),None))
                        self.assertEqual(n.value,len(raw))
                        timing_mock = Mock(side_effect=timings)
                        perf_mock = Mock(side_effect=clocks)
                        with patch.object(pp,'_timing',timing_mock), \
                                patch.object(pp.time,'perf_counter_ns',perf_mock), \
                                patch.object(pp.time,'sleep'):
                            proof = channel.collect(55,pid,None,44,self.start)
                        if expect_reason is None:
                            self.assertEqual(proof['source'],pp.SOURCE,proof)
                            self.assertEqual(proof['composed_frame_ns'],self.end)
                            self.assertEqual(timing_mock.call_count,len(timings))
                        else:
                            self.assertEqual(proof['source'],'unverified',proof)
                            self.assertEqual(proof['reason'],expect_reason)
                    finally:
                        close(client)

    def test_swatch_signed_hbitmap_comparison(self):
        signed_handle = c.c_ssize_t(0xffffffff80001234).value
        unsigned_handle = c.c_void_p(0xffffffff80001234).value
        self.assertLess(signed_handle,0)
        self.assertGreater(unsigned_handle,0)
        calls = []
        def fake_send(hwnd,msg,wp=0,lp=0):
            calls.append((hwnd,msg,wp,lp))
            return signed_handle if msg==0x173 else 0
        class FakeChannel:
            @pp.contextmanager
            def arm(self,target):
                yield dict(target=target)
        fake_create = Mock(return_value=1234)
        fake_bitmap = Mock(return_value=unsigned_handle)
        fake_destroy = Mock(return_value=1)
        fake_delete = Mock(return_value=1)
        def fake_api(dll,name,*args):
            return {'CreateWindowExW':fake_create,'CreateBitmap':fake_bitmap,
                    'DestroyWindow':fake_destroy,'DeleteObject':fake_delete}[name]
        with patch.object(pp,'api',side_effect=fake_api), \
                patch.object(pp.win,'private_input'), \
                patch.object(pp.win,'foreground',return_value=55), \
                patch.object(pp.win,'pidof',return_value=99), \
                patch.object(pp.win,'send',side_effect=fake_send), \
                patch.object(pp.U,'ShowWindow',return_value=1), \
                patch.object(pp.U,'UpdateWindow',return_value=1), \
                patch.object(pp.c,'WinDLL',return_value=Mock(DwmFlush=Mock(return_value=0))), \
                patch.object(pp.frames,'unobscured'), \
                patch('visual.move'), \
                patch('input_guard.checkpoint'):
            with pp.swatch(55,99,FakeChannel()) as armed:
                self.assertEqual(armed,dict(target=1234))
            self.assertEqual(fake_create.call_args[0][3],0x8000010e)
            fake_send_bad = lambda hwnd,msg,wp=0,lp=0: (signed_handle+1) if msg==0x173 else 0
            with patch.object(pp.win,'send',side_effect=fake_send_bad):
                with self.assertRaisesRegex(RuntimeError,'swatch installation'):
                    with pp.swatch(55,99,FakeChannel()):
                        pass
