# Purpose: reject misplaced or incomplete C16 warm wait samples.
# Entry: python -B -I tests/ux_capture/test_c16_wait.py
# Scope: synthetic wait traces and launch permissions, no real threads.
# Thread: synchronous offline tests.
# Ownership: in-memory inputs, no desktop or clipboard operations.
# Failure: a sampled activation is never timing or release evidence.
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode=True
sys.path.insert(0,str(Path(__file__).resolve().parent))
from test_c15_point import report
import capture as cap
import wait_probe as probe


class WaitTests(unittest.TestCase):
    def test_provenance(self):
        r=dict(report(),diagnostic_wait_probe=True)
        self.assertTrue(probe.wait_enabled(r,'warm','clay-light'))
        self.assertFalse(probe.wait_enabled(r,'cold','clay-light'))
        self.assertFalse(probe.wait_enabled(report(),'warm','clay-light'))
        for k,v in [('diagnostic_theme','blue-light'),('diagnostic_point','search-results'),
                    ('review',True),('release_pass',True),('diagnostic_wait_probe',1),
                    ('diagnostic_ime_probe','observe'),('diagnostic_search_probe',True),
                    ('capture_protocol',None)]:
            with self.subTest(k=k),self.assertRaises(RuntimeError):
                cap.capture_themes(dict(r,**{k:v}))
        for validate in (cap.audit_physical_scenes,cap.audit_phase_identity):
            with self.assertRaises(RuntimeError): validate(None,dict(diagnostic_wait_probe=True),'clay-light')

    # The P1 WCT call finished about 540 ms after entry. Stack must be
    # independent of that call, not taken late with a rewritten timestamp.
    stack=(b'begin v=2 hz=1000 activate=499 enter=500\n'
           b'sample begin=800 end=801 phase_ok=1 context_ok=1 resumed=1\n'
           b'frame 0 win32u.dll 0x1de\nframe 1 CoopTools_GpuiShell.exe 0xabcd\nend valid=1\n')
    wct=(b'begin v=2 hz=1000 activate=499 enter=500\n'
         b'wct begin=802 end=1040 phase_ok=1 ok=1 error=0 cycle=0\n'
         b'node 0 Thread Blocked\nnode 1 Mutex Owned\nend valid=1\n')

    def test_stack_is_independent_of_wct(self):
        raw=self.stack
        proof=probe.parse_wait(raw,1000,498,1100)
        self.assertEqual((proof['activate_qpc'],proof['begin_qpc'],proof['end_qpc'],proof['frames']),
                         (499,800,801,2))
        self.assertNotIn('wct_end_qpc',proof)
        for bad in (raw[:-1],raw+b'end valid=1\n',raw.replace(b'valid=1',b'valid=0'),
                    raw.replace(b'v=2',b'v=1'),raw.replace(b'hz=1000',b'hz=999'),
                    raw.replace(b'activate=499',b'activate=501'),raw.replace(b'activate=499',b'activate=401'),
                    raw.replace(b'begin=800',b'begin=748'),raw.replace(b'begin=800',b'begin=802'),
                    raw.replace(b'end=801',b'end=901'),raw.replace(b'resumed=1',b'resumed=0'),
                    raw.replace(b'phase_ok=1',b'phase_ok=0'),raw.replace(b'context_ok=1',b'context_ok=0'),
                    raw.replace(b'frame 0 ',b'frame 2 '),raw.replace(b'win32u.dll',b'F:/x/private.dll'),
                    raw.replace(b'win32u.dll',b'Unrelated.exe'),raw.replace(b'0x1de',b'0x100000000'),
                    raw.replace(b'win32u.dll 0x1de',b'unknown 0x1de'),
                    raw.replace(b'frame 0 win32u.dll 0x1de\nframe 1 CoopTools_GpuiShell.exe 0xabcd',
                                b'frame 0 unknown 0x0')):
            with self.subTest(bad=bad),self.assertRaises(RuntimeError):
                probe.parse_wait(bad,1000,498,1100)

    def test_wct_is_separately_scoped_and_bound(self):
        stack=probe.parse_wait(self.stack,1000,498,1100)
        proof=probe.parse_wct(self.wct,1000,498,1100,stack)
        self.assertEqual((proof['wct_begin_qpc'],proof['wct_end_qpc'],proof['nodes']),(802,1040,2))
        for bad in (b'',self.stack,self.wct.replace(b'v=2',b'v=1'),
                    self.wct.replace(b'enter=500',b'enter=501'),self.wct.replace(b'activate=499',b'activate=498'),
                    self.wct.replace(b'begin=802',b'begin=800'),self.wct.replace(b'begin=802',b'begin=901'),
                    self.wct.replace(b'end=1040',b'end=1101'),self.wct.replace(b'end=1040',b'end=801'),
                    self.wct.replace(b'valid=1',b'valid=0'),self.wct.replace(b'phase_ok=1',b'phase_ok=0'),
                    self.wct.replace(b' ok=1',b' ok=0'),self.wct.replace(b'error=0',b'error=5'),
                    self.wct.replace(b'0 Thread',b'0 Mutex'),self.wct.replace(b'1 Mutex',b'1 Thread'),
                    self.wct.replace(b'1 Mutex Owned',b'1 ForeignPID Secret'),self.wct.replace(
                        b'node 1 Mutex Owned',b'node 1 Mutex Owned\nnode 2 Mutex Owned')):
            with self.subTest(bad=bad),self.assertRaises(RuntimeError):
                probe.parse_wct(bad,1000,498,1100,stack)
        self.assertEqual(probe.parse_wct(self.wct.replace(b'node 1 Mutex Owned\n',b''),1000,498,1100,stack)['nodes'],1)

    def test_sampling_never_scores_or_passes_ordinary_timing(self):
        r=dict(report(),diagnostic_wait_probe=True); r['themes']={'clay-light':dict(scenes={},cleanup=True)}
        with patch.object(cap,'audit_point_evidence'),patch.object(cap,'audit_point_pixels'):
            cap.Run(Path('.'),r).audit()
        self.assertIsNone(r['point_limit_met']);self.assertEqual(r['point_latency'],{})
        self.assertFalse(r['release_pass'])
        with self.assertRaises(ValueError):
            cap.package.capture(None,None,dict(mode='live',state='wait-observed',gaps=[],limits_exceeded=[]))

if __name__=='__main__':
    unittest.main()
