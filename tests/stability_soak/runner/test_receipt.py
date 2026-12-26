# Purpose: exercise real fixture cleanup against an in-memory station
# Entry: py -3 -B -I tests/stability_soak/runner/test_receipt.py
# Scope: offline, no Win32 bindings or desktop modules imported
# Thread: main unittest process
# Ownership: fabricated tokens, clocks and owners only
# Failure: never accept unowned writes or a stale sequence
import ast
from contextlib import contextmanager
from pathlib import Path
import struct
import sys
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


class ReceiptTests(unittest.TestCase):
    def setUp(self):
        self.seq, self.tick, self.trusted, self.owner = 5, 9, 9, None
        self.writes, self.locked, self.format = [], False, 0
        self.opens = self.clears = self.error = 0
        self.opener, self.pid = 11, 42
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
            self.on_close()
            return True

        def clear():
            self.assertTrue(self.locked)
            self.clears += 1
            self.seq += 1
            self.format = 0
            self.owner = self.window
            self.on_clear()
            return True

        def publish(fmt, handle):
            self.assertTrue(self.locked)
            self.seq += 1
            self.format = fmt
            return handle

        def report(data):
            self.assertTrue(self.locked)
            self.assertEqual(len(data),32)
            self.on_report()
            self.writes.append(struct.unpack('<IIIIIIQ',data))

        def api(_, name, *args):
            return {'CreateWindowExW':lambda *a:11, 'DestroyWindow':self.destroy,
                    'GlobalAlloc':lambda *a:123, 'GlobalFree':lambda h:0,
                    'SetClipboardData':publish}[name]

        def checkpoint():
            if self.tick != self.trusted:
                raise Interference('unattributed GetLastInputInfo change')

        def cleanup_tick(initial):
            checkpoint()
            return self.trusted

        path = HERE.parent/'faults.py'
        fixture = definitions(path,'empty_clipboard','Clipboard')
        mock = SimpleNamespace(CountClipboardFormats=lambda:int(bool(self.format)),
                               EmptyClipboard=clear,CloseClipboard=close)
        guard = SimpleNamespace(last_input=lambda:self.tick,checkpoint=checkpoint,
                                cleanup_tick=cleanup_tick,Interference=Interference)
        ctypes = SimpleNamespace(c_int=None,memmove=lambda *args:None,
                                 set_last_error=lambda e:setattr(self,'error',e),get_last_error=lambda:self.error)
        env = dict(U=mock,K=None,D=None,P=None,L=None,W=None,api=api,guard=guard,c=ctypes,
                   sequence=lambda:self.seq,clip_owner=lambda:self.owner,check=require,safe=safe,
                   require=require,contextmanager=contextmanager,private_input=lambda:require(self.desktop),
                   open_clip=opened,clip_opener=lambda:self.opener if self.locked else None,
                   pidof=lambda w:self.pid if w==11 else 43,first_format=lambda _:self.format,
                   lock=lambda h:h,unlock=lambda h:True,clip_format=lambda f:self.format==f,struct=struct)
        exec(compile(ast.Module(fixture, []), str(path), 'exec'), env)
        self.env = env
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

    def test_f3_dib_unlock_unattributed_tick_before_cleanup(self):
        fixture = self.ux()
        fixture.put(8,b'synthetic DIB')
        self.assertFalse(self.locked)
        self.assertEqual(self.writes,[(FIXTURE,8,5,7,9,42,11)])
        self.tick += 1
        opens = self.opens
        with self.assertRaises(Interference):
            fixture.cleanup()
        self.assertEqual(self.opens,opens)
        self.assertEqual((self.format,self.seq,self.clears,len(self.writes)),(8,7,1,1))
        self.tick = self.trusted
        with self.assertRaises(RuntimeError):
            fixture.put(0,None)
        self.assertEqual(self.opens,opens)

    def test_wu02_pin_aborts_before_toolbar_and_preserves_first_failure(self):
        ux = HERE.parents[1]/'ux_capture'/'session.py'
        session = definitions(ux,'Session')[0]
        session.body = [m for m in session.body if getattr(m,'name',None) in ('pin','finish')]
        image = SimpleNamespace(save=lambda buf,fmt:buf.write(bytes(14)+b'DIB'))
        image.resize = lambda size:image
        env = dict(fixture=lambda name:image,job_pids=lambda:{42},os=SimpleNamespace(getpid=lambda:42),
                   require=require,failure=lambda e:type(e).__name__)
        exec(compile(ast.Module([session],[]),str(ux),'exec'),env)
        driver = env['Session']()
        driver.clip,driver.child,driver.screen = self.ux(),None,None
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
        self.assertEqual(self.writes,[(FIXTURE,8,5,7,9,42,11)])
        self.assertEqual((self.opens,self.clears,self.format),(3,1,8))

    def test_f3_input_inside_close_does_not_lose_dib_receipt(self):
        fixture = self.ux()
        self.on_close = lambda:setattr(self,'tick',10)
        with self.assertRaises(Interference):
            fixture.put(8,b'DIB')
        self.assertEqual(self.writes,[(FIXTURE,8,5,7,9,42,11)])
        self.assertEqual((self.format,self.clears),(8,1))

    def test_post_unlock_foreign_write_even_with_same_owner(self):
        fixture = self.ux()
        def replace():
            self.seq += 1
            self.format = 99
        self.on_close = replace
        with self.assertRaises(RuntimeError):
            fixture.put(8,b'DIB')
        self.assertEqual(fixture.seq,7)
        self.assertEqual(self.writes,[(FIXTURE,8,5,7,9,42,11)])
        with self.assertRaises(RuntimeError):
            fixture.cleanup()
        self.assertEqual((self.seq,self.format,self.clears),(8,99,1))

    def test_foreign_write_before_cleanup(self):
        fixture = self.ux()
        fixture.put(8,b'DIB')
        self.seq,self.owner,self.format = 8,88,13
        with self.assertRaises(RuntimeError):
            fixture.cleanup()
        self.assertEqual((self.seq,self.owner,self.format,self.clears),(8,88,13,1))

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
            fixture.put(13,b'text')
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
                fixture = guarded_fixture(SimpleNamespace(**self.env),5,9,lambda data:None)()
                fixture.put(8,b'DIB')
                setattr(self,field,value)
                with self.assertRaises(RuntimeError):
                    fixture.cleanup()
                self.assertEqual((self.format,self.seq),(8,7))

    def test_broken_pipe_no_second_write(self):
        fixture = self.fixture()
        def fail():
            raise BrokenPipeError()
        self.on_report = fail
        with self.assertRaises(Interference) as failure:
            fixture.put(8,b'DIB')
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
        fixture.put(13,b'sentinel')
        self.seq += 2
        self.owner = 44
        with fixture.open(picker_sequence=self.seq):
            fixture.observed_pick(self.seq,44,43)
        return fixture

    def test_picker_expiry_after_guarded_handoff(self):
        fixture = self.picker_fixture()
        fixture.put(13,b'sentinel')
        self.assertEqual((self.format,self.owner),(13,11))
        self.assertEqual(self.writes[-1],(FIXTURE,13,9,11,9,42,11))
        # No dependency on the old picker survives in the next storm fixture.
        fixture.put(8,b'dib')
        fixture.cleanup()
        self.assertEqual([r[0] for r in self.writes],[FIXTURE,PICKER,FIXTURE,FIXTURE,CLEAR])

    def test_picker_expiry_before_handoff_aborts(self):
        fixture = self.picker_fixture()
        self.owner = None
        with self.assertRaises(Interference):
            fixture.put(13,b'sentinel')
        self.assertEqual(self.writes[-1][0],PICKER)
        self.assertEqual((self.format,self.seq),(13,9))

    def test_picker_replaced_before_handoff_aborts(self):
        fixture = self.picker_fixture()
        self.seq += 1
        self.owner = 99
        with self.assertRaises(Interference):
            fixture.put(13,b'sentinel')
        self.assertEqual(self.writes[-1][0],PICKER)
        self.assertEqual((self.format,self.seq,self.owner),(13,10,99))

    def test_four_themes_distinct_writes_and_readbacks(self):
        for i in range(4):
            fixture = self.ux()
            start = self.seq
            self.tick += 1
            self.trusted = self.tick
            fixture.put(13,b'text')
            fixture.put(8,b'dib')
            fixture.put(13,b'sentinel')
            self.seq += 2
            self.owner = 44
            with fixture.open(picker_sequence=self.seq):
                fixture.observed_pick(self.seq,44,43)
            fixture.cleanup()
            self.assertEqual(self.writes[-5:],[
                (FIXTURE,13,start,start+2,self.tick,42,11),
                (FIXTURE,8,start+2,start+4,self.tick,42,11),
                (FIXTURE,13,start+4,start+6,self.tick,42,11),
                (PICKER,13,start+6,start+8,self.tick,43,44),
                (CLEAR,0,start+8,start+9,self.tick,42,11)])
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


if __name__ == '__main__':
    unittest.main()
