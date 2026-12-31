# Purpose: exercise real fixture cleanup against an in-memory station
# Entry: py -3 -B -I tests/stability_soak/runner/test_receipt.py
# Scope: offline, no Win32 bindings or desktop modules imported
# Thread: main unittest process
# Ownership: fabricated tokens, clocks and owners only
# Failure: never accept unowned writes or a stale sequence
import ast
import ctypes as memory
from contextlib import contextmanager
from pathlib import Path
import struct
import sys
import traceback
from types import SimpleNamespace
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import clipboard_receipt
from clipboard_receipt import guarded_fixture, FIXTURE, CLEAR, PICKER


def require(ok, reason='failed'):
    if not ok:
        raise RuntimeError(reason)
    return ok


class Interference(RuntimeError):
    pass


def safe(value, reason):
    if not value:
        raise Interference(reason)
    return value


def definitions(path, *names):
    tree = ast.parse(path.read_text(encoding='utf8'))
    return [node for node in tree.body if getattr(node,'name',None) in names]


def dib_fixture(bits=32):
    width,height=3,2
    stride=((width*bits+31)//32)*4
    pixels=bytes(range(stride*height))
    header=struct.pack('<IiiHHIIiiII',40,width,height,1,bits,0,len(pixels),0,0,0,0)
    return header+pixels


class ReceiptTests(unittest.TestCase):
    def setUp(self):
        self.seq, self.tick, self.trusted, self.owner = 5, 9, 9, None
        self.writes, self.locked, self.format = [], False, 0
        self.opens = self.clears = self.error = 0
        self.handles, self.contents, self.transferred, self.freed = {}, {}, set(), []
        self.alloc_calls, self.fail_alloc, self.fail_format = 0, 0, 0
        self.simulate_synthesis = False
        self.opener, self.pid = 11, 42
        self.external_opener, self.reader_pid = None, 43
        self.on_close = self.on_clear = self.on_report = lambda:None
        self.desktop = self.available = True
        fake_os = patch.object(clipboard_receipt, 'os', SimpleNamespace(getpid=lambda:42))
        fake_os.start()
        self.addCleanup(fake_os.stop)

        def opened(window):
            self.opens += 1
            self.assertFalse(self.locked)
            self.locked = self.available
            self.window = window
            return self.locked

        def close():
            self.assertTrue(self.locked)
            self.locked = False
            if self.simulate_synthesis and self.owner == self.window:
                # The dedicated Win32 probe observed +3 on text-only and +2
                # on DIB-only CloseClipboard, but 0 when all companions exist.
                expected = {13:{13,16,1,7}, 8:{8,17,2}}.get(self.format,set())
                self.seq += len(expected-self.contents.keys())
            self.on_close()
            return True

        def clear():
            self.assertTrue(self.locked)
            self.clears += 1
            self.seq += 1
            self.format = 0
            self.contents.clear()
            self.owner = self.window
            self.on_clear()
            return True

        def remember(kind, size, header=b''):
            self.alloc_calls += 1
            if self.fail_alloc == self.alloc_calls:
                return 0
            h = 1000+self.alloc_calls
            self.handles[h] = (kind, header, memory.create_string_buffer(size))
            return h

        def allocate(flags,size):
            self.assertEqual(flags,0x42)
            return remember('global',size)

        def bitmap(dc,hdr,init,pixels,info,usage):
            self.assertEqual((dc,init,usage),(77,4,0))
            header=memory.string_at(info,40)
            self.assertEqual(memory.string_at(hdr,40),header)
            _,width,height,_,bits,_,_,_,_,_,_=struct.unpack('<IiiHHIIiiII',header)
            size=((width*bits+31)//32)*4*abs(height)
            h=remember('bitmap',size,header)
            if h:
                memory.memmove(self.handles[h][2],pixels,size)
            return h

        def release(h,kind):
            self.assertNotIn(h,self.transferred,'system-owned handle freed')
            self.assertNotIn((h,kind),self.freed,'double free')
            self.assertEqual(self.handles[h][0],kind)
            self.freed.append((h,kind))
            return 0 if kind=='global' else True

        def publish(fmt, handle):
            self.assertTrue(self.locked)
            self.assertNotIn(handle,self.transferred)
            if self.fail_format == fmt:
                return 0
            kind,header,buf=self.handles[handle]
            self.assertEqual(kind,'bitmap' if fmt==2 else 'global')
            self.seq += 1
            if not self.format:
                self.format = fmt
            self.contents[fmt] = header+bytes(buf.raw)
            self.transferred.add(handle)
            return handle

        def report(data):
            self.assertTrue(self.locked)
            self.assertEqual(len(data),32)
            self.on_report()
            self.writes.append(struct.unpack('<IIIIIIQ',data))

        def api(_, name, *args):
            return {'CreateWindowExW':lambda *a:11, 'DestroyWindow':self.destroy,
                    'GlobalAlloc':allocate, 'GlobalFree':lambda h:release(h,'global'),
                    'GetDC':lambda w:77 if w is None else 0, 'ReleaseDC':lambda w,dc:(w,dc)==(None,77),
                    'CreateDIBitmap':bitmap, 'DeleteObject':lambda h:release(h,'bitmap'),
                    'RegisterClipboardFormatW':lambda name:{'ExcludeClipboardContentFromMonitorProcessing':0xc501,
                                                            'CanIncludeInClipboardHistory':0xc502}[name],
                    'SetClipboardData':publish}[name]

        def checkpoint():
            if self.tick != self.trusted:
                raise Interference('unattributed GetLastInputInfo change')

        def cleanup_tick(initial):
            checkpoint()
            return self.trusted

        path = HERE.parent/'faults.py'
        fixture = definitions(path,'empty_clipboard','fixture_parts','fixture_ddb','Clipboard')
        mock = SimpleNamespace(CountClipboardFormats=lambda:len(self.contents) or int(bool(self.format)),
                               EmptyClipboard=clear,CloseClipboard=close)
        guard = SimpleNamespace(last_input=lambda:self.tick,checkpoint=checkpoint,
                                cleanup_tick=cleanup_tick,Interference=Interference)
        ctypes = SimpleNamespace(c_int=memory.c_int,memmove=memory.memmove,
                                 create_string_buffer=memory.create_string_buffer,
                                 set_last_error=lambda e:setattr(self,'error',e),get_last_error=lambda:self.error)
        env = dict(U=mock,K=None,G=None,D=None,P=memory.c_void_p,L=None,W=None,ref=memory.byref,
                   api=api,guard=guard,c=ctypes,
                   sequence=lambda:self.seq,clip_owner=lambda:self.owner,check=require,safe=safe,
                   require=require,contextmanager=contextmanager,private_input=lambda:require(self.desktop),
                   open_clip=opened,clip_opener=lambda:self.opener if self.locked else self.external_opener,
                   pidof=lambda w:self.pid if w==11 else self.reader_pid if w==22 else 43,
                   first_format=lambda _:self.format,
                   lock=lambda h:memory.addressof(self.handles[h][2]),unlock=lambda h:True,
                   clip_format=lambda f:self.format==f or f in self.contents,struct=struct)
        exec(compile(ast.Module(fixture, []), str(path), 'exec'), env)
        env.update(time=__import__('time'),win=SimpleNamespace(quiet_opener=lambda lookup:lookup()))
        self.env = env
        self.report_receipt = report
        self.fixture = guarded_fixture(SimpleNamespace(**env),self.seq,self.tick,report)
        # Exercise the actual WU02 readback subclass without importing the desktop.
        ux = HERE.parents[1]/'ux_capture'/'session.py'
        env = dict(env,Clipboard=self.fixture)
        exec(compile(ast.Module(definitions(ux,'FixtureClipboard'), []),str(ux),'exec'),env)
        self.ux = env['FixtureClipboard']

    def destroy(self,window):
        if window == self.owner:
            self.owner = None
        return True

    def isolated_fixture(self):
        # Each payload case simulates its own empty disposable station and
        # receipt pipe. A fail-closed latch must never leak into another case.
        self.seq,self.owner,self.format=5,None,0
        self.contents.clear()
        self.writes.clear()
        return guarded_fixture(SimpleNamespace(**self.env),5,9,self.report_receipt)()

    def test_complete_text_fixture_has_no_synthesized_close_drift(self):
        self.simulate_synthesis=True
        for text in ('ST01', '\ufffd\u0378\u20ac\ufdef'*(10*1024*1024//8)):
            with self.subTest(length=len(text)):
                fixture=self.isolated_fixture()
                before=self.seq
                raw=(text+'\0').encode('utf-16le')
                try:
                    fixture.put(13,raw)
                except Interference as error:
                    self.assertEqual(str(error),'external clipboard change or lost lease')
                    self.assertEqual(self.writes[-1][3],before+2)
                    self.assertEqual(self.seq-self.writes[-1][3],3)
                    self.fail('text-only publication produced +3 post-CloseClipboard sequence drift')
                self.assertEqual(self.contents, {13:raw,16:struct.pack('<I',0x409),
                    1:text.encode('cp1252',errors='replace')+b'\0',
                    7:text.encode('cp437',errors='replace')+b'\0'})
                self.assertEqual(self.writes[-1],(FIXTURE,13,before,before+5,9,42,11))
                self.assertEqual(self.seq,before+5)
                fixture.cleanup()

    def test_complete_dib_preserves_24_and_32_bit_pixels_without_close_drift(self):
        self.simulate_synthesis=True
        for bits in (24,32):
            with self.subTest(bits=bits):
                fixture=self.isolated_fixture()
                before=self.seq
                raw=dib_fixture(bits)
                try:
                    fixture.put(8,raw)
                except Interference as error:
                    self.assertEqual(str(error),'external clipboard change or lost lease')
                    self.assertEqual(self.writes[-1][3],before+2)
                    self.assertEqual(self.seq-self.writes[-1][3],2)
                    self.fail('DIB-only publication produced +2 post-CloseClipboard sequence drift')
                self.assertEqual(set(self.contents),{8,17,2})
                self.assertEqual(self.contents[8],raw)
                self.assertEqual(self.contents[2],raw)
                v5=self.contents[17]
                self.assertEqual(struct.unpack_from('<IiiHH',v5),(124,3,2,1,bits))
                self.assertEqual(struct.unpack_from('<I',v5,16)[0],3 if bits==32 else 0)
                self.assertEqual(struct.unpack_from('<I',v5,56)[0],0x73524742)
                self.assertEqual(v5[124:],raw[40:])
                self.assertEqual(self.writes[-1],(FIXTURE,8,before,before+4,9,42,11))
                self.assertEqual(self.seq,before+4)
                fixture.cleanup()

    def test_partial_text_write_frees_only_untransferred_memory(self):
        fixture=self.fixture()
        self.fail_format=16
        with self.assertRaises(Interference):
            fixture.put(13,'ST01\0'.encode('utf-16le'))
        self.assertEqual(len(self.handles),4)
        self.assertEqual(len(self.transferred),1)
        self.assertEqual(len(self.freed),3)
        self.assertTrue(all(kind=='global' for _,kind in self.freed))
        self.assertEqual(set(self.contents),{13})
        self.assertEqual(self.writes,[])
        with self.assertRaises(Interference):
            fixture.cleanup()
        self.assertEqual(self.clears,1)

    def test_first_dib_write_failure_releases_all_staged_global_and_gdi_handles(self):
        fixture=self.fixture()
        self.fail_format=8
        with self.assertRaises(Interference):
            fixture.put(8,dib_fixture(24))
        self.assertEqual(len(self.handles),3)
        self.assertFalse(self.transferred)
        self.assertCountEqual([kind for _,kind in self.freed],['global','global','bitmap'])
        self.assertEqual(self.writes,[])
        self.assertEqual(self.clears,1)

    def test_bitmap_write_failure_does_not_free_transferred_dibs(self):
        fixture=self.fixture()
        self.fail_format=2
        with self.assertRaises(Interference):
            fixture.put(8,dib_fixture())
        self.assertEqual(len(self.handles),3)
        self.assertEqual(len(self.transferred),2)
        self.assertEqual([kind for _,kind in self.freed],['bitmap'])
        self.assertEqual(set(self.contents),{8,17})
        self.assertEqual(self.writes,[])

    def test_staging_failure_never_touches_clipboard(self):
        fixture=self.fixture()
        opens=self.opens
        self.fail_alloc=2
        with self.assertRaises(Interference):
            fixture.put(13,'ST01\0'.encode('utf-16le'))
        self.assertEqual(self.clears,0)
        self.assertEqual(self.opens,opens)
        self.assertFalse(self.transferred)
        self.assertEqual([kind for _,kind in self.freed],['global'])

    def wu02_clipboard_driver(self,release_at=.012,reader_class='CoopTools.ClipboardInput.v1',
                              interfere=None):
        # Real Session.run and its scoped settle method, actual guarded
        # FixtureClipboard; host/desktop/clock and all Win32 APIs are simulated.
        ux=HERE.parents[1]/'ux_capture'/'session.py'
        fail,cls=definitions(ux,'failure','Session')
        cls.body=[m for m in cls.body if getattr(m,'name',None) in
                  ('run','settle_clipboard_readback','rejected_clipboard_reader')]
        self.settle_clock,self.reader_class_reads,self.outside_waits=0.,0,0
        self.reader_started,self.slept=False,False
        self.reader_lookup_done=False
        self.reader_winerror=0
        self.reader_rechecks=[]
        self.window_checks=[]
        self.last_reader_probe_error=0
        def lookup_reader(w,out):
            self.assertEqual(w,22)
            self.reader_lookup_done=True
            memory.cast(out,memory.POINTER(memory.c_uint32))[0]=self.reader_pid
            self.error=self.reader_winerror
            return 4300 if self.reader_pid else 0
        def observe_opener():
            if self.reader_lookup_done and self.reader_rechecks:
                value=self.reader_rechecks.pop(0)
                self.error=self.last_reader_probe_error
                return value
            return self.env['clip_opener']()
        helpers=dict(require=require,c=SimpleNamespace(set_last_error=lambda e:setattr(self,'error',e),get_last_error=lambda:self.error),
                     D=memory.c_uint32,ref=memory.byref,window_pid=lookup_reader)
        names=('clipboard_reader_identity','clipboard_reader_failure','clipboard_reader_sample','clipboard_failure_metadata',
               'quiet_opener','unresolved_fixture_opener','settle_fixture_readers')
        exec(compile(ast.Module(definitions(HERE.parent/'win.py',*names),[]),'win.py','exec'),helpers)
        helpers['is_window']=lambda w:self.window_checks.append(w) or bool(self.external_opener==w)
        def sleep(delay):
            self.assertFalse(self.locked)
            self.settle_clock+=delay
            if not self.slept:
                self.slept=True
                if interfere:
                    interfere()
            if release_at is not None and self.settle_clock>=release_at:
                self.external_opener=None
                self.available=True
        def get_class(w,buf,n):
            self.assertEqual(w,22)
            self.assertEqual(self.reader_pid,43,'foreign PID class queried before ownership proof')
            self.reader_class_reads+=1
            buf.value=reader_class
            return len(reader_class)
        helpers.update(get_class=get_class)
        helpers['c'].create_unicode_buffer=memory.create_unicode_buffer
        self.reader_proofs,self.reader_waits=[],[]
        self.reader_births={4400:200,4500:300}
        self.reader_states={4400:258,4500:258}
        def verify_child(handle,pid):
            self.assertIn((handle,pid),((4400,44),(4500,45)))
            self.reader_proofs.append((handle,pid))
            return self.reader_births[handle]
        def wait(handle,timeout):
            self.assertIn(handle,self.reader_states)
            self.assertEqual(timeout,0)
            self.reader_waits.append(handle)
            return self.reader_states[handle]
        env=dict(require=require,HOST='CoopTools.exe',SHELL='CoopShell.exe',
                 Path=Path,traceback=traceback,wait=wait,
                 clock=lambda:self.settle_clock,time=SimpleNamespace(sleep=sleep),
                  pump=lambda:None,clip_opener=observe_opener,pidof=self.env['pidof'],
                  win=SimpleNamespace(get_class=get_class,verify_child=verify_child,SummonStatusError=type('SummonStatusError',(Exception,),{}),
                                      **{n:helpers[n] for n in names if n in helpers}),
                 c=SimpleNamespace(create_unicode_buffer=memory.create_unicode_buffer))
        exec(compile(ast.Module([fail,cls],[]),str(ux),'exec'),env)
        driver=env['Session']()
        driver.clip=self.ux()
        driver.child=SimpleNamespace(pid=43)
        driver.procs={43:(4321,'CoopTools.exe',100),44:(4400,'CoopShell.exe',200)}
        driver.bridge=SimpleNamespace(pid=45,handle=4500,birth=300)
        driver.members=lambda:{42,43,44,45}
        driver.guard=SimpleNamespace(verify=self.env['guard'].checkpoint)
        driver.runlog=SimpleNamespace(report={'review':False})
        driver.report={}
        for name in ('startup','search','ocr','dismiss','pin','snip','region','picker','finish','log'):
            setattr(driver,name,lambda *a,**kw:None)
        driver.open=lambda *a,**kw:None
        def outside_wait(seconds):
            self.outside_waits+=1
            self.fail('old .2s wait remained after metadata readback')
        driver.wait=outside_wait
        def start_reader():
            if self.writes and 13 in self.contents and not self.reader_started:
                self.reader_started=True
                self.external_opener=22
                self.available=False
        self.on_close=start_reader
        return driver

    def assert_wu02_failed_and_preserved(self,driver,opens):
        self.assertEqual(self.opens,opens)
        self.assertEqual(self.writes,[(FIXTURE,13,5,10,9,42,11)])
        self.assertEqual(self.clears,1)
        with self.assertRaises(RuntimeError):
            driver.clip.cleanup()
        self.assertEqual(self.opens,opens)
        self.assertEqual(self.clears,1)

    def test_wu02_known_reader_settles_before_only_metadata_readback(self):
        driver=self.wu02_clipboard_driver()
        driver.run()
        self.assertEqual(self.opens,3)
        self.assertEqual(self.writes,[(FIXTURE,13,5,10,9,42,11)])
        self.assertEqual(self.clears,1)
        self.assertEqual(self.seq,10)
        self.assertEqual(self.outside_waits,0)
        self.assertGreater(self.reader_class_reads,0)
        self.assertGreaterEqual(self.settle_clock,.2)
        self.assertLess(self.settle_clock,.205)

    def test_wu02_unknown_reader_pid_aborts_before_class_or_open(self):
        driver=self.wu02_clipboard_driver()
        self.reader_pid=99
        with self.assertRaisesRegex(RuntimeError,'unverified clipboard reader PID'):
            driver.run()
        self.assertEqual(self.reader_class_reads,0)
        self.assertEqual((self.reader_proofs,self.reader_waits),([],[]))
        self.assert_wu02_failed_and_preserved(driver,2)
        self.assert_reader_category(driver,'unknown-or-external')

    def assert_reader_category(self,driver,reader):
        report=driver.report['first_failure']
        expected={'category','type','frames','reader','reader_probe'}
        if reader=='lookup-unavailable':
            expected.add('reader_observation')
        self.assertEqual(set(report),expected)
        self.assertEqual((report['category'],report['type'],report['reader']),('clipboard','RuntimeError',reader))

    def test_wu02_unavailable_reader_lookup_is_preserved(self):
        driver=self.wu02_clipboard_driver()
        self.reader_pid=0
        with self.assertRaisesRegex(RuntimeError,'unverified clipboard reader PID'):
            driver.run()
        self.assertEqual(self.reader_class_reads,0)
        self.assertEqual((self.reader_proofs,self.reader_waits),([],[]))
        self.assert_wu02_failed_and_preserved(driver,2)
        self.assert_reader_category(driver,'lookup-unavailable')
        self.assertEqual(driver.report['first_failure']['reader_observation']['classification'],'opener-not-gone')

    def test_wu02_unavailable_reader_failure_probe_never_grants_authority(self):
        driver=self.wu02_clipboard_driver()
        self.reader_pid=0
        self.reader_winerror=1400
        self.reader_rechecks=[None,8675309]
        with self.assertRaisesRegex(RuntimeError,'unverified clipboard reader PID'):
            driver.run()
        self.assert_wu02_failed_and_preserved(driver,2)
        self.assertEqual(self.reader_class_reads,0)
        report=driver.report['first_failure']
        self.assertIn('reader_probe',report)
        self.assertEqual(report['reader_probe'],dict(thread_found=False,pid_found=False,winerror=1400,
            rechecks=[dict(same=False,closed=True,changed=False),dict(same=False,closed=False,changed=True)]))
        self.assertNotIn('8675309',str(report))
        self.assertEqual(report['reader_observation']['classification'],'opener-changed')

    def test_wu02_unresolved_nonzero_opener_then_absent_keeps_original_lease(self):
        driver=self.wu02_clipboard_driver(release_at=None)
        self.reader_pid=0
        self.reader_winerror=1400
        calls=[]
        driver.log=lambda name,**kw:calls.append((name,kw))
        real=self.env['clip_opener']
        def disappear():
            earlier=real()
            if self.reader_started and not self.reader_lookup_done:
                self.external_opener=None
                self.available=True
            return earlier
        self.env['clip_opener']=disappear
        driver.run()
        self.assertEqual(self.opens,3)
        self.assertEqual(self.writes,[(FIXTURE,13,5,10,9,42,11)])
        self.assertEqual(self.window_checks,[22])
        self.assertEqual(calls,[('clipboard-readback-settle',dict(owned_readers=0,transient_releases=1))])
        self.assertGreaterEqual(self.settle_clock,.2)

    def test_wu02_null_hwnd_rechecks_with_error_not_a_release(self):
        driver=self.wu02_clipboard_driver()
        self.reader_pid=0
        self.reader_rechecks=[None,None]
        self.reader_winerror=1400
        self.last_reader_probe_error=5
        with self.assertRaisesRegex(RuntimeError,'unverified clipboard reader PID'):
            driver.run()
        self.assert_wu02_failed_and_preserved(driver,2)
        self.assertEqual(self.window_checks,[22])
        report=driver.report['first_failure']
        self.assertEqual(report['reader_probe']['winerror'],1400)
        self.assertEqual(report['reader_observation']['classification'],'metadata-error')
        self.assertEqual(report['reader_observation']['recheck_winerrors'],[5,5])

    def test_wu02_unattributed_open_failure_is_sanitized_not_retried(self):
        driver=self.wu02_clipboard_driver(release_at=None)
        self.reader_pid=43
        # A clean final metadata sample does not prove the subsequent lock succeeds.
        original_lookup=driver.settle_clipboard_readback.__func__.__globals__['clip_opener']
        driver.settle_clipboard_readback.__func__.__globals__['clip_opener']=lambda:None if self.settle_clock>=.2 else original_lookup()
        initial_open=self.env['open_clip']
        def open_with_error(w):
            ok=initial_open(w)
            if not ok:
                self.error=5
            return ok
        self.env['open_clip']=open_with_error
        with self.assertRaises(Interference):
            driver.run()
        self.assert_wu02_failed_and_preserved(driver,3)
        report=driver.report['first_failure']
        self.assertEqual(report['clipboard_open'],dict(stage='clipboard-open',holder='external-or-unknown',winerror=5))
        self.assertNotIn('elapsed_ns',str(report))
        self.assertNotIn('CoopTools.ClipboardInput.v1',str(report))

    def test_pin_and_both_picker_calibrations_use_guarded_fixture_readback(self):
        driver=self.wu02_clipboard_driver()
        ux=HERE.parents[1]/'ux_capture'/'session.py'
        cls=definitions(ux,'Session')[0]
        cls.body=[m for m in cls.body if getattr(m,'name',None) in ('pin','picker')]
        image=SimpleNamespace(save=lambda buf,fmt:buf.write(bytes(14)+dib_fixture(24)))
        image.resize=lambda size:image
        env=dict(fixture=lambda _:image,nullcontext=__import__('contextlib').nullcontext)
        exec(compile(ast.Module([cls],[]),str(ux),'exec'),env)
        settled=[]
        driver.screen=SimpleNamespace(target=11,anchor=12,focus=lambda:None,move=lambda *a:None)
        driver.baseline=lambda:None
        driver.picker_channel=SimpleNamespace(enabled=False)
        driver.wait=lambda *_:None
        driver.log=lambda what,**kw:settled.append((what,kw))
        env['Session'].pin(driver)
        env['Session'].picker(driver)
        self.assertEqual([r[1] for r in self.writes],[8,13,13])
        self.assertEqual(len(settled),3)
        self.assertEqual(self.opens,7)
        self.assertEqual(settled[0][0],'clipboard-readback-settle')
        self.assertTrue(all(r[0]==FIXTURE and r[6]==11 for r in self.writes))
        self.assertEqual(self.seq,self.writes[-1][3])
        self.assertEqual(self.writes[-1][3]-self.writes[-1][2],self.writes[-2][3]-self.writes[-2][2])

    def test_wu02_null_window_holder_after_bracket_does_not_grant_lock(self):
        driver=self.wu02_clipboard_driver(release_at=None)
        self.reader_pid=0
        self.reader_winerror=1400
        real=self.env['clip_opener']
        def anonymous():
            current=real()
            if self.reader_started and not self.reader_lookup_done:
                self.external_opener=None  # New anonymous holder, still unavailable.
            return current
        self.env['clip_opener']=anonymous
        with self.assertRaises(Interference):
            driver.run()
        self.assert_wu02_failed_and_preserved(driver,3)
        self.assertEqual(self.window_checks,[22])
        self.assertEqual(driver.report['first_failure']['clipboard_open']['holder'],'unknown-or-released')

    def test_wu02_release_observation_does_not_adopt_changed_sequence(self):
        driver=self.wu02_clipboard_driver(release_at=None)
        self.reader_pid=0
        real=self.env['clip_opener']
        def changed():
            current=real()
            if self.reader_started and not self.reader_lookup_done:
                self.external_opener=None
                self.available=True
                self.seq+=1
            return current
        self.env['clip_opener']=changed
        with self.assertRaisesRegex(Interference,'external clipboard change or lost lease'):
            driver.run()
        self.assert_wu02_failed_and_preserved(driver,2)

    def test_wu02_reader_probe_does_not_serialize_foreign_identifiers(self):
        driver=self.wu02_clipboard_driver()
        self.reader_pid=9876543
        with self.assertRaisesRegex(RuntimeError,'unverified clipboard reader PID'):
            driver.run()
        self.assert_wu02_failed_and_preserved(driver,2)
        self.assertEqual(self.reader_class_reads,0)
        report=driver.report['first_failure']
        self.assertIn('reader_probe',report)
        self.assertEqual(report['reader_probe'],dict(thread_found=True,pid_found=True,winerror=0,
            rechecks=[dict(same=True,closed=False,changed=False)]*2))
        self.assertNotIn('9876543',str(report))
        self.assertNotIn('4300',str(report))

    def test_wu02_retained_shell_reader_is_still_rejected(self):
        driver=self.wu02_clipboard_driver()
        self.reader_pid=44
        with self.assertRaisesRegex(RuntimeError,'unverified clipboard reader PID'):
            driver.run()
        self.assertEqual(self.reader_class_reads,0)
        self.assertEqual((self.reader_proofs,self.reader_waits),([(4400,44)],[4400]))
        self.assert_wu02_failed_and_preserved(driver,2)
        self.assert_reader_category(driver,'owned-shell')

    def test_wu02_retained_bridge_reader_is_still_rejected(self):
        driver=self.wu02_clipboard_driver()
        self.reader_pid=45
        with self.assertRaisesRegex(RuntimeError,'unverified clipboard reader PID'):
            driver.run()
        self.assertEqual(self.reader_class_reads,0)
        self.assertEqual((self.reader_proofs,self.reader_waits),([(4500,45)],[4500]))
        self.assert_wu02_failed_and_preserved(driver,2)
        self.assert_reader_category(driver,'owned-bridge')

    def test_wu02_dead_retained_reader_is_not_classified_owned(self):
        driver=self.wu02_clipboard_driver()
        self.reader_pid=44
        self.reader_states[4400]=0
        with self.assertRaisesRegex(RuntimeError,'unverified clipboard reader PID'):
            driver.run()
        self.assertEqual(self.reader_class_reads,0)
        self.assert_wu02_failed_and_preserved(driver,2)
        self.assert_reader_category(driver,'unknown-or-external')

    def test_wu02_changed_retained_reader_birth_is_not_classified_owned(self):
        driver=self.wu02_clipboard_driver()
        self.reader_pid=45
        self.reader_births[4500]=301
        with self.assertRaisesRegex(RuntimeError,'unverified clipboard reader PID'):
            driver.run()
        self.assertEqual(self.reader_class_reads,0)
        self.assert_wu02_failed_and_preserved(driver,2)
        self.assert_reader_category(driver,'unknown-or-external')

    def test_wu02_unlisted_reader_annotation_is_not_serialized(self):
        driver=self.wu02_clipboard_driver()
        error=RuntimeError('clipboard error')
        error.wu02_clipboard_reader='raw-private-label'
        report=driver.run.__globals__['failure'](error)
        self.assertEqual(set(report),{'category','type','frames'})

    def test_wu02_wrong_host_reader_class_aborts_before_open(self):
        driver=self.wu02_clipboard_driver(reader_class='Foreign.Window')
        with self.assertRaises(RuntimeError):
            driver.run()
        self.assertGreater(self.reader_class_reads,0)
        self.assert_wu02_failed_and_preserved(driver,2)

    def test_wu02_settle_does_not_adopt_same_owner_new_sequence(self):
        driver=self.wu02_clipboard_driver(interfere=lambda:setattr(self,'seq',11))
        with self.assertRaises(RuntimeError):
            driver.run()
        self.assertEqual((self.seq,self.owner),(11,11))
        self.assert_wu02_failed_and_preserved(driver,2)

    def test_wu02_settle_does_not_adopt_new_owner_even_same_sequence(self):
        driver=self.wu02_clipboard_driver(interfere=lambda:setattr(self,'owner',88))
        with self.assertRaises(RuntimeError):
            driver.run()
        self.assertEqual((self.seq,self.owner),(10,88))
        self.assert_wu02_failed_and_preserved(driver,2)

    def test_wu02_settle_requires_original_input_tick_not_later_authorized_tick(self):
        def changed_tick():
            self.tick=self.trusted=10
        driver=self.wu02_clipboard_driver(interfere=changed_tick)
        with self.assertRaises(RuntimeError):
            driver.run()
        self.assertEqual(self.tick,10)
        self.assert_wu02_failed_and_preserved(driver,2)

    def test_wu02_reader_still_busy_after_settle_fails_once_without_retry(self):
        driver=self.wu02_clipboard_driver(release_at=None)
        with self.assertRaisesRegex(RuntimeError,'clipboard busy at end of settle'):
            driver.run()
        self.assertGreaterEqual(self.settle_clock,.2)
        self.assertLess(self.settle_clock,.205)
        self.assert_wu02_failed_and_preserved(driver,2)

    def test_f3_dib_unlock_unattributed_tick_before_cleanup(self):
        fixture = self.ux()
        fixture.put(8,dib_fixture())
        self.assertFalse(self.locked)
        self.assertEqual(self.writes,[(FIXTURE,8,5,9,9,42,11)])
        self.tick += 1
        opens = self.opens
        with self.assertRaises(Interference):
            fixture.cleanup()
        self.assertEqual(self.opens,opens)
        self.assertEqual((self.format,self.seq,self.clears,len(self.writes)),(8,9,1,1))
        self.tick = self.trusted
        with self.assertRaises(RuntimeError):
            fixture.put(0,None)
        self.assertEqual(self.opens,opens)

    def test_wu02_pin_aborts_before_toolbar_and_preserves_first_failure(self):
        ux = HERE.parents[1]/'ux_capture'/'session.py'
        session = definitions(ux,'Session')[0]
        session.body = [m for m in session.body if getattr(m,'name',None) in ('pin','finish')]
        image = SimpleNamespace(save=lambda buf,fmt:buf.write(bytes(14)+dib_fixture(24)))
        image.resize = lambda size:image
        env = dict(fixture=lambda name:image,job_pids=lambda:{42},os=SimpleNamespace(getpid=lambda:42),
                   require=require,failure=lambda e:type(e).__name__)
        exec(compile(ast.Module([session],[]),str(ux),'exec'),env)
        driver = env['Session']()
        driver.clip,driver.child,driver.screen = self.ux(),None,None
        driver.settle_clipboard_readback=lambda checkpoint:checkpoint()
        driver.procs,driver.samples,driver.report = {},{},dict(processes=[])
        driver.log = lambda *args,**kwargs:None
        def f3(scene,key):
            self.assertEqual((scene,key),('f3','f3'))
            self.assertFalse(self.locked)
            self.tick += 1
            self.env['guard'].checkpoint()
        driver.open = f3
        with self.assertRaisesRegex(Interference,'unattributed'):
            try:
                driver.pin()
            except Interference:
                with self.assertRaisesRegex(RuntimeError,'cleanup after interference'):
                    driver.finish()
                raise
        self.assertFalse(driver.report['cleanup'])
        self.assertEqual(self.writes,[(FIXTURE,8,5,11,9,42,11)])
        self.assertEqual((self.opens,self.clears,self.format),(3,1,0xc501))

    def test_f3_input_inside_close_does_not_lose_dib_receipt(self):
        fixture = self.ux()
        self.on_close = lambda:setattr(self,'tick',10)
        with self.assertRaises(Interference):
            fixture.put(8,dib_fixture())
        self.assertEqual(self.writes,[(FIXTURE,8,5,9,9,42,11)])
        self.assertEqual((self.format,self.clears),(8,1))

    def test_post_unlock_foreign_write_even_with_same_owner(self):
        fixture = self.ux()
        def replace():
            self.seq += 1
            self.format = 99
        self.on_close = replace
        with self.assertRaises(RuntimeError):
            fixture.put(8,dib_fixture())
        self.assertEqual(fixture.seq,9)
        self.assertEqual(self.writes,[(FIXTURE,8,5,9,9,42,11)])
        with self.assertRaises(RuntimeError):
            fixture.cleanup()
        self.assertEqual((self.seq,self.format,self.clears),(10,99,1))

    def test_foreign_write_before_cleanup(self):
        fixture = self.ux()
        fixture.put(8,dib_fixture())
        self.seq,self.owner,self.format = 10,88,13
        with self.assertRaises(RuntimeError):
            fixture.cleanup()
        self.assertEqual((self.seq,self.owner,self.format,self.clears),(10,88,13,1))

    def test_nonempty_even_unknown_format(self):
        self.format = 0xc001
        with self.assertRaises(RuntimeError):
            self.fixture()
        self.assertEqual(self.clears,0)

    def test_enum_failure_before_empty(self):
        fixture = self.fixture()
        def bad(fmt):
            self.error = 5
            return 0
        self.env['first_format'] = bad
        with self.assertRaises(RuntimeError):
            fixture.put(13,'text\0'.encode('utf-16le'))
        self.assertEqual(self.clears,0)

    def test_busy_no_retry(self):
        fixture = self.fixture()
        self.available = False
        with self.assertRaises(RuntimeError):
            fixture.cleanup()
        self.assertEqual((self.opens,self.clears),(2,0))

    def test_unverified_owner_or_input_after_clear(self):
        for field,value in [('seq',5),('owner',91),('tick',10),('format',13),('opener',0)]:
            with self.subTest(field=field):
                fixture = guarded_fixture(SimpleNamespace(**self.env),5,9,self.fail)()
                self.on_clear = lambda:setattr(self,field,value)
                with self.assertRaises(RuntimeError):
                    fixture.cleanup()
                self.assertFalse(self.locked)
                self.seq,self.owner,self.tick,self.format,self.opener = 5,None,9,0,11

    def test_lost_authority_before_cleanup(self):
        for field,value in [('owner',None),('pid',9),('desktop',False),('opener',99)]:
            with self.subTest(field=field):
                self.seq,self.owner,self.pid,self.format,self.opener,self.desktop = 5,None,42,0,11,True
                self.contents.clear()
                fixture = guarded_fixture(SimpleNamespace(**self.env),5,9,lambda data:None)()
                fixture.put(8,dib_fixture())
                setattr(self,field,value)
                with self.assertRaises(RuntimeError):
                    fixture.cleanup()
                self.assertEqual((self.format,self.seq),(8,9))

    def test_broken_pipe_no_second_write(self):
        fixture = self.fixture()
        def fail():
            raise BrokenPipeError()
        self.on_report = fail
        with self.assertRaises(Interference) as failure:
            fixture.put(8,dib_fixture())
        self.assertIsInstance(failure.exception.__cause__,BrokenPipeError)
        with self.assertRaises(RuntimeError):
            fixture.cleanup()
        self.assertEqual(self.clears,1)

    def test_readback_sees_takeover(self):
        fixture = self.fixture()
        fixture.put(0,None)
        self.seq += 1
        with self.assertRaises(RuntimeError):
            with fixture.open():
                self.fail('foreign data exposed')
        self.assertEqual(self.writes,[(CLEAR,0,5,6,9,42,11)])

    def picker_fixture(self):
        fixture = self.fixture()
        fixture.put(13,'sentinel\0'.encode('utf-16le'))
        self.seq += 2
        self.owner = 44
        with fixture.open(picker_sequence=self.seq):
            fixture.observed_pick(self.seq,44,43)
        return fixture

    def test_picker_expiry_after_guarded_handoff(self):
        fixture = self.picker_fixture()
        fixture.put(13,'sentinel\0'.encode('utf-16le'))
        self.assertEqual((self.format,self.owner),(13,11))
        self.assertEqual(self.writes[-1],(FIXTURE,13,12,17,9,42,11))
        # No dependency on the old picker survives in the next storm fixture.
        fixture.put(8,dib_fixture())
        fixture.cleanup()
        self.assertEqual([r[0] for r in self.writes],[FIXTURE,PICKER,FIXTURE,FIXTURE,CLEAR])

    def test_picker_expiry_before_handoff_aborts(self):
        fixture = self.picker_fixture()
        self.owner = None
        with self.assertRaises(Interference):
            fixture.put(13,'sentinel\0'.encode('utf-16le'))
        self.assertEqual(self.writes[-1][0],PICKER)
        self.assertEqual((self.format,self.seq),(13,12))

    def test_picker_replaced_before_handoff_aborts(self):
        fixture = self.picker_fixture()
        self.seq += 1
        self.owner = 99
        with self.assertRaises(Interference):
            fixture.put(13,'sentinel\0'.encode('utf-16le'))
        self.assertEqual(self.writes[-1][0],PICKER)
        self.assertEqual((self.format,self.seq,self.owner),(13,13,99))

    def test_four_themes_distinct_writes_and_readbacks(self):
        for i in range(4):
            fixture = self.ux()
            start = self.seq
            self.tick += 1
            self.trusted = self.tick
            fixture.put(13,'text\0'.encode('utf-16le'))
            fixture.put(8,dib_fixture())
            fixture.put(13,'sentinel\0'.encode('utf-16le'))
            self.seq += 2
            self.owner = 44
            with fixture.open(picker_sequence=self.seq):
                fixture.observed_pick(self.seq,44,43)
            fixture.cleanup()
            self.assertEqual(self.writes[-5:],[
                (FIXTURE,13,start,start+5,self.tick,42,11),
                (FIXTURE,8,start+5,start+9,self.tick,42,11),
                (FIXTURE,13,start+9,start+14,self.tick,42,11),
                (PICKER,13,start+14,start+16,self.tick,43,44),
                (CLEAR,0,start+16,start+17,self.tick,42,11)])
        self.assertEqual(len(self.writes),20)

    def test_external_clear_before_fixture(self):
        self.seq += 1
        with self.assertRaises(RuntimeError):
            self.fixture()
        self.assertEqual(self.writes,[])

    def test_external_input_between_themes(self):
        self.fixture().cleanup()
        self.tick += 1
        with self.assertRaises(RuntimeError):
            self.fixture()

    def test_external_change_after_clear(self):
        fixture = self.fixture()
        self.on_close = lambda:setattr(self,'seq',7)
        with self.assertRaises(RuntimeError):
            fixture.cleanup()
        self.assertNotEqual(self.writes[-1][3],self.seq)

    def test_wu02_empty_clear_does_not_reopen_when_monitor_takes_lock(self):
        # Real C08: the sole locked CLEAR already succeeded, then the
        # product monitor opened the clipboard before the redundant readback.
        fixture=self.ux()
        def occupied():
            self.available=False
            self.external_opener=22
        self.on_close=occupied
        self.assertEqual(fixture.cleanup(),dict(destroyed=True))
        self.assertEqual((self.opens,self.clears,self.seq,self.owner,self.format), (2,1,6,None,0))
        self.assertEqual(self.writes,[(CLEAR,0,5,6,9,42,11)])
        self.assertFalse(self.locked)

    def test_wu02_clear_unlocked_metadata_error_latches(self):
        fixture=self.ux()
        count=self.env['U'].CountClipboardFormats
        def uncertain():
            if not self.locked:
                self.error=5
                return 0
            return count()
        self.env['U'].CountClipboardFormats=uncertain
        with self.assertRaises(RuntimeError):
            fixture.cleanup()
        self.assertEqual((self.opens,self.clears),(2,1))
        self.assertEqual(self.writes,[(CLEAR,0,5,6,9,42,11)])
        # Even a later instance must not recover an uncertain lease or retry.
        self.env['U'].CountClipboardFormats=count
        with self.assertRaises(RuntimeError):
            self.ux()
        self.assertEqual((self.opens,self.clears),(2,1))

    def test_wu02_clear_unlocked_nonempty_metadata_fails_without_reopen(self):
        fixture=self.ux()
        self.on_close=lambda:setattr(self,'format',0xc001)
        with self.assertRaises(RuntimeError):
            fixture.cleanup()
        self.assertEqual((self.opens,self.clears,self.format),(2,1,0xc001))
        self.assertEqual(self.writes,[(CLEAR,0,5,6,9,42,11)])

    def test_wu02_clear_post_close_foreign_owner_fails_without_retry(self):
        fixture=self.ux()
        self.on_close=lambda:setattr(self,'owner',88)
        with self.assertRaises(Interference):
            fixture.cleanup()
        self.assertEqual((self.opens,self.clears,self.owner),(2,1,88))
        self.assertEqual(self.writes,[(CLEAR,0,5,6,9,42,11)])

    def test_wu02_clear_post_close_foreign_sequence_fails_without_retry(self):
        fixture=self.ux()
        def replace():
            self.seq=7
            self.owner=88
            self.format=13
        self.on_close=replace
        with self.assertRaises(Interference):
            fixture.cleanup()
        self.assertEqual((self.opens,self.clears,self.seq,self.owner,self.format),(2,1,7,88,13))
        self.assertEqual(self.writes,[(CLEAR,0,5,6,9,42,11)])

    def test_wu02_clear_post_close_unattributed_tick_fails_without_retry(self):
        fixture=self.ux()
        self.on_close=lambda:setattr(self,'tick',10)
        with self.assertRaises(Interference):
            fixture.cleanup()
        self.assertEqual((self.opens,self.clears,self.tick),(2,1,10))
        self.assertEqual(self.writes,[(CLEAR,0,5,6,9,42,11)])

    def test_wu02_clear_metadata_does_not_adopt_later_authorized_tick(self):
        fixture=self.ux()
        count=self.env['U'].CountClipboardFormats
        def later_tick():
            if not self.locked:
                # Even a new tick accepted by the input observer is not
                # the same tick that authorized the completed CLEAR receipt.
                self.tick=self.trusted=10
            return count()
        self.env['U'].CountClipboardFormats=later_tick
        with self.assertRaises(Interference):
            fixture.cleanup()
        self.assertEqual((self.opens,self.clears,self.tick,self.trusted),(2,1,10,10))
        self.assertEqual(self.writes,[(CLEAR,0,5,6,9,42,11)])
        self.env['U'].CountClipboardFormats=count
        with self.assertRaises(RuntimeError):
            self.ux()
        self.assertEqual((self.opens,self.clears),(2,1))


if __name__ == '__main__':
    unittest.main()
