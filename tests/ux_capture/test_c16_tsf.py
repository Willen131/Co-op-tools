# Purpose: keep the TSF apartment experiment separate from release timing.
# Entry: python -B -I tests/ux_capture/test_c16_tsf.py
# Scope: synthetic bounded stage records and report authorization.
# Thread: synchronous unit tests; never starts the shell.
# Ownership: fixtures in memory; no clipboard or desktop access.
# Failure: incomplete or unrelated evidence cannot score the point.
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode=True
sys.path.insert(0,str(Path(__file__).resolve().parent))
import capture as cap
from test_c15_point import report


class TsfTests(unittest.TestCase):
    def test_ordinary_point_cannot_request_tsf(self):
        with self.assertRaises(RuntimeError):
            cap.capture_themes(dict(report('search-results'),diagnostic_tsf_probe=True))

    def test_scope_and_score(self):
        import tsf_probe as p
        r=dict(report(),diagnostic_tsf_probe=True)
        self.assertTrue(p.tsf_enabled(r,'warm','clay-light'))
        self.assertFalse(p.tsf_enabled(r,'cold','clay-light'))
        self.assertFalse(p.tsf_enabled(r,'warm','blue-light'))
        self.assertFalse(p.tsf_enabled(report(),'warm','clay-light'))
        for key,value in [('diagnostic_theme','clay-dark'),('review',True),('release_pass',True),
                          ('diagnostic_tsf_probe',1),('diagnostic_ime_probe','observe'),
                          ('diagnostic_wait_probe',True),('diagnostic_search_probe',True),
                          ('debugger_perturbed',True),('capture_protocol',None)]:
            with self.subTest(key=key),self.assertRaises(RuntimeError):
                cap.capture_themes(dict(r,**{key:value}))
        for audit in (cap.audit_phase_identity,cap.audit_physical_scenes):
            with self.assertRaises(RuntimeError):
                audit(None,dict(diagnostic_tsf_probe=True),'clay-light')
        r['themes']={'clay-light':dict(scenes={},cleanup=True)}
        with patch.object(cap,'audit_point_evidence'),patch.object(cap,'audit_point_pixels'):
            cap.Run(Path('.'),r).audit()
        self.assertIsNone(r['point_limit_met'])
        self.assertEqual(r['point_latency'],{})
        self.assertFalse(r['release_pass'])
        with self.assertRaises(ValueError):
            cap.package.capture(None,None,dict(mode='live',state='tsf-observed',gaps=[],limits_exceeded=[]))


    @staticmethod
    def wire(rows,finish=True):
        out=['begin hz=1000 qpc=100']
        for i,(stage,status) in enumerate(rows):
            out.append(f'E {101+4*i} {stage}')
            if status is not None:
                hr='80004005' if status=='error' else '00000000'
                out.append(f'X {102+4*i} {stage} status={status} hr={hr}')
        if finish: out.append('end qpc=160')
        return ('\n'.join(out)+'\n').encode('ascii')

    def test_existing_and_created_managers(self):
        import tsf_probe as p
        for prev,flags in [('present','active'),('present','inactive'),('absent','inactive'),('not-loaded','inactive')]:
            steps=[('Apartment','sta'),('Get',prev)]
            if prev!='present': steps+=[('Create','ok')]
            steps+=[('FlagsBefore',flags)]
            if flags=='inactive': steps += [('Activate','ok'),('FlagsAfter','active'),('Deactivate','ok')]
            steps += [('Release','ok')]
            r=p.parse_tsf(self.wire(steps),1000,99,170)
            self.assertTrue(r['complete'] and r['observed'])
            self.assertEqual([s['stage'] for s in r['stages']],[s for s,_ in steps])
            self.assertEqual((r['begin_qpc'],r['last_qpc'],len(r['sha256'])),(100,160,64))

    def test_failed_and_interrupted_evidence(self):
        import tsf_probe as p
        for steps in [[('Apartment','rejected')],[('Apartment','sta'),('Get','error')],
                      [('Apartment','sta'),('Get','present'),('FlagsBefore','error')],
                      [('Apartment','sta'),('Get','absent'),('Create','error')],
                      [('Apartment','sta'),('Get','present'),('FlagsBefore','inactive'),('Activate','error')]]:
            r=p.parse_tsf(self.wire(steps+[('Release','ok')]),1000,99,180)
            self.assertTrue(r['complete']); self.assertFalse(r['observed'])
        steps=[('Apartment','sta'),('Get','absent'),('Create',None)]
        r=p.parse_tsf(self.wire(steps,False),1000,90,140)
        self.assertFalse(r['complete'] or r['observed'])
        self.assertEqual(r['stages'][-1],dict(stage='Create',begin_qpc=109))
        from types import SimpleNamespace
        session=SimpleNamespace(root=Path('.'),samples={'search-empty':{'dispatch_start_qpc':99}},warm={})
        with patch.object(p,'read_tsf',return_value=r): p.collect_failed_tsf(session)
        self.assertEqual(session.warm['focus_tsf_failure_trace'],dict(scope='dispatch-only',lower_qpc=99,trace=r))
        self.assertNotIn('focus_tsf_trace',session.warm)

    def test_rejects_stale_foreign_or_forged_rows(self):
        import tsf_probe as p
        raw=self.wire([('Apartment','sta'),('Get','present'),('FlagsBefore','active'),('Release','ok')])
        for bad in (raw.replace(b'1000',b'1001'),raw.replace(b'qpc=100',b'qpc=50'),raw.replace(b'qpc=160',b'qpc=250'),
                    raw.replace(b'X 102',b'X 100'),raw.replace(b'E 105 Get',b'E 105 Create'),
                    raw.replace(b'FlagsBefore',b'FlagsAfter'),raw.replace(b' E ',b' arbitrary ') + b'x',
                    raw.replace(b'hr=00000000',b'hr=0x0'),raw.replace(b'hr=00000000',b'hr=80004005'),
                    raw.replace(b'status=sta ',b'status=secret '),
                    raw.replace(b'E 101 Apartment',b'E 101 Apartment hwnd=123'),
                    raw.replace(b'E 101 Apartment',b'E 101 Apartment\nE 101 Apartment'),
                    raw.replace(b'end qpc=160',b'X 150 Release status=ok hr=00000000\nend qpc=160'),
                    raw + b'end qpc=160\n',raw+b'\xff\n',b'x'*5000):
            with self.subTest(bad=bad),self.assertRaises(RuntimeError): p.parse_tsf(bad,1000,99,180)
        for bad in [[('Apartment','sta'),('Get','error'),('Create','ok')],
                    [('Apartment','sta'),('Get','present'),('FlagsBefore','active'),('Activate','ok')],
                    [('Apartment','sta'),('Get','present'),('FlagsBefore','inactive'),('Activate','ok'),
                     ('FlagsAfter','active'),('Release','ok')]]:
            with self.assertRaises(RuntimeError): p.parse_tsf(self.wire(bad),1000,99,180)

    def test_audit_binds_ledger_phase_and_hash(self):
        import tsf_probe as p
        r=dict(report(),diagnostic_tsf_probe=True,qpc_hz=1000)
        proof=p.parse_tsf(self.wire([('Apartment','sta'),('Get','present'),('FlagsBefore','active'),('Release','ok')]),
                          1000,99,180)
        w=dict(ready_qpc=80,completed_qpc=185,focus_tsf_trace=proof)
        r['themes']={'clay-light':dict(scenes={'search-empty':{'start_qpc':99}},warm_verifier=w)}
        event=dict(event='warm-focus-tsf',phase='warm',theme='clay-light',qpc=170,**proof)
        with patch.object(p,'read_tsf',return_value=proof),patch.object(p.os.path,'lexists',return_value=False):
            p.audit_tsf(Path('.'),r,'clay-light',[event])
            for events in [[],[event,event],[dict(event,qpc=150)],[dict(event,phase='cold')],[dict(event,sha256='0'*64)]]:
                with self.assertRaises(RuntimeError): p.audit_tsf(Path('.'),r,'clay-light',events)
            w['focus_tsf_failure_trace']=proof
            with self.assertRaises(RuntimeError): p.audit_tsf(Path('.'),r,'clay-light',[event])

if __name__=='__main__':
    unittest.main()
