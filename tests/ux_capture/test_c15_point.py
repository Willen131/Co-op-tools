# Purpose: Independent WU02 point reports are diagnostic, never release receipts.
# Entry: python -B -I tests/ux_capture/test_c15_point.py
# Scope: Synthetic isolated report and ledger audit only.
# Thread: Synchronous offline regression.
# Ownership: In-memory mock records; no desktop or clipboard access.
# Failure: Reject invalid scope, perturbed timing certification and forged evidence.
import sys
import unittest
from pathlib import Path
from unittest.mock import patch, MagicMock

sys.dont_write_bytecode=True
sys.path.insert(0,str(Path(__file__).resolve().parent))
import capture as cap

def report(point='search-empty'):
    return dict(diagnostic_point=point,diagnostic_theme='clay-light',review=False,
                release_pass=False,mode='live',capture_protocol=cap.CAPTURE_PROTOCOL,
                expected=['home','search-empty','search-results','ocr-loading','ocr-text','ocr-empty'] if point=='ocr-after-search' else
                         ['home','ocr-loading','ocr-text'] if point=='ocr-first' else
                         ['home','search-empty']+(['search-results'] if point=='search-results' else []),
                themes={})

class PointTests(unittest.TestCase):
    def test_ime_probe_requires_explicit_matching_diagnostic_scope(self):
        for point in ('search-empty','ocr-first'):
            for mode in ('observe','associate'):
                r=report(point); r['diagnostic_ime_probe']=mode
                self.assertEqual(cap.ime_probe_mode(r,'warm','clay-light'),mode)
                self.assertIsNone(cap.ime_probe_mode(r,'cold','clay-light'))
                self.assertIsNone(cap.ime_probe_mode(r,'warm','blue-dark'))
                self.assertEqual(cap.capture_themes(r),('clay-light',))
        for point in ('search-results','search-empty'):
            for key,val in (('diagnostic_ime_probe','foreign'),('diagnostic_theme',None),
                            ('review',True),('release_pass',True),('diagnostic_point',None),
                            ('capture_protocol',None)):
                r=report(point); r['diagnostic_ime_probe']='observe'; r[key]=val
                with self.subTest(point=point,key=key),self.assertRaises(RuntimeError):
                    cap.capture_themes(r)
        r=report('search-results'); r['diagnostic_ime_probe']='observe'
        with self.assertRaises(RuntimeError): cap.capture_themes(r)
        with self.assertRaises(RuntimeError):
            cap.capture_themes(dict(review=False,diagnostic_ime_probe='associate',themes={}))
        with self.assertRaises(RuntimeError):
            cap.audit_phase_identity(None,dict(diagnostic_ime_probe='observe'),'clay-light')
        self.assertIsNone(cap.ime_probe_mode(report(),'warm','clay-light'))

    def test_ime_receipt_exact_mode_clocks_order_and_restoration(self):
        def wire(mode):
            stages=[('OwnedHidden.before',1),('ImmGetContext.original',0),
                    ('ImmGetDefaultIMEWnd',1),('ImmGetContext.observed',0)]
            if mode=='associate':
                stages += [('ImmAssociateContextEx.default',1),('ImmGetContext.attached',1),
                           ('ImmReleaseContext.attached',1),('ImmAssociateContextEx.restore',1)]
            stages += [('ImmGetContext.restored',0),('OwnedHidden.after',1)]
            rows=[f'begin hz=10000000 mode={mode} qpc=200']
            rows.extend(f'api {label} {210+i*10} {211+i*10} status={ok}' for i,(label,ok) in enumerate(stages))
            rows+=['end qpc=400 success=1 restored=1']
            return ('\n'.join(rows)+'\n').encode('ascii')
        for mode in ('observe','associate'):
            raw=wire(mode)
            proof=cap.parse_ime_prewarm(raw,mode,10_000_000,100,500)
            self.assertEqual((proof['mode'],proof['begin_qpc'],proof['end_qpc']),(mode,200,400))
            cases=[raw.replace(b'success=1',b'success=0'),raw.replace(b'restored=1',b'restored=0'),
                   raw.replace(b'hz=10000000',b'hz=9000000'),raw.replace(b'qpc=200',b'qpc=99'),
                   raw.replace(b'qpc=400',b'qpc=501'),raw.replace(b' 210 211 ',b' 210 209 '),
                   raw.replace(b'ImmGetContext.restored',b'foreign'),raw.replace(b' 210 211 ',b' 220 221 '),
                   raw.replace(b'ImmGetContext.original 220 221 status=0',b'ImmGetContext.original 220 221 status=1'),
                   raw.replace(b'ImmGetContext.restored',b'ImmGetContext.observed'),
                   raw[:-1]+b' extra\n',raw.rsplit(b'\n',2)[0]]
            if mode=='associate':
                cases += [raw.replace(b'ImmAssociateContextEx.restore 280 281 status=1',
                                      b'ImmAssociateContextEx.restore 280 281 status=0')]
            for bad in cases:
                with self.subTest(mode=mode,wire=bad[:100]),self.assertRaises(RuntimeError):
                    cap.parse_ime_prewarm(bad,mode,10_000_000,100,500)
            with self.assertRaises(RuntimeError):
                cap.parse_ime_prewarm(raw,'associate' if mode=='observe' else 'observe',10_000_000,100,500)

    def test_ime_receipt_ledger_and_boundary_replay_fail_closed(self):
        r=report(); r['diagnostic_ime_probe']='observe'; r['qpc_hz']=10_000_000
        proof=dict(mode='observe',begin_qpc=200,end_qpc=400,sha256='a'*64,success=True,restored=True)
        marker=dict(path=cap.WARM_STAGE+'/ime-prewarm.qpc',observed_qpc=500,status='verified')
        warm=dict(exact_grant_qpc=100,ready_qpc=600,ime_prewarm=proof,ime_prewarm_check=marker)
        r['themes']={'clay-light':dict(warm_verifier=warm)}
        event=dict(event='warm-ime-prewarm',theme='clay-light',phase='warm',qpc=550,observed_qpc=500,**proof)
        with patch.object(cap,'ledger_rows',return_value=[event]),patch.object(cap,'read_ime_prewarm',return_value=proof) as read:
            cap.audit_ime_prewarm(Path('.'),r,'clay-light')
            read.assert_called_once_with(Path('clay-light')/cap.WARM_STAGE/'ime-prewarm.qpc','observe',10_000_000,100,500)
        for events in ([],[event,event],[dict(event,qpc=601)],[dict(event,observed_qpc=450)],
                       [dict(event,sha256='b'*64)],[dict(event,restored=False)],[dict(event,phase='cold')]):
            with self.subTest(events=events),patch.object(cap,'ledger_rows',return_value=events), \
                 patch.object(cap,'read_ime_prewarm',return_value=proof),self.assertRaises(RuntimeError):
                cap.audit_ime_prewarm(Path('.'),r,'clay-light')
        marker['status']='missing-or-invalid'
        with patch.object(cap,'ledger_rows',return_value=[event]),self.assertRaises(RuntimeError):
            cap.audit_ime_prewarm(Path('.'),r,'clay-light')
        del r['diagnostic_ime_probe']
        with patch.object(cap,'ledger_rows',return_value=[]),self.assertRaises(RuntimeError):
            cap.audit_ime_prewarm(Path('.'),r,'clay-light')

    def test_debug_after_search_is_perturbed_and_cannot_certify_performance(self):
        r=report('ocr-after-search')
        self.assertEqual(tuple(cap.point_scenes(r)),('home','search-empty','search-results','ocr-loading','ocr-text','ocr-empty'))
        r['themes']={'clay-light':dict(scenes={},cleanup=True)}
        run=cap.Run(Path('.'),r)
        with patch.object(cap,'audit_point_evidence'),patch.object(cap,'audit_point_pixels'):
            run.audit()
        self.assertTrue(r['debugger_perturbed']); self.assertIsNone(r['point_limit_met'])
        self.assertEqual(r['point_latency'],{}); self.assertFalse(r['release_pass'])
        with self.assertRaisesRegex(ValueError,'missing/mismatched live capture'):
            cap.package.capture(None,None,dict(mode='live',state='debug-observed',gaps=[],limits_exceeded=[]))

    def test_debug_scene_stops_observer_before_cleanup_on_success_or_crash(self):
        for crash in (False,True):
            s=MagicMock(); s.runlog.report=report('ocr-after-search');s.phase='warm';s.theme='clay-light'
            order=[]
            s.startup.side_effect=lambda:order.append('startup')
            s.run_ocr_debug_point.side_effect=lambda:cap.Session.run_ocr_debug_point(s)
            observer=MagicMock();s.make_ocr_debugger.return_value=observer
            observer.start.side_effect=lambda:order.append('attach')
            observer.stop.side_effect=lambda:order.append('detach')
            s.search.side_effect=lambda **_:order.append('search')
            def ocr(blank):
                order.append('blank' if blank else 'table')
                if crash: raise RuntimeError('synthetic AV')
            s.ocr.side_effect=ocr;s.finish.side_effect=lambda:order.append('finish')
            if crash:
                with self.assertRaises(RuntimeError): cap.Session.run_point(s,'ocr-after-search')
            else: cap.Session.run_point(s,'ocr-after-search')
            self.assertEqual(order,['startup','attach','search','table']+([] if crash else ['blank'])+['detach','finish'])
            s.search.assert_called_once_with(results=True,point=True)
            self.assertEqual([c.args for c in s.ocr.call_args_list],[(False,)]+([] if crash else [(True,)]))
        s=MagicMock();obs=MagicMock();s.make_ocr_debugger.return_value=obs
        obs.start.side_effect=RuntimeError('failed exact attach')
        with self.assertRaises(RuntimeError):cap.Session.run_ocr_debug_point(s)
        obs.stop.assert_called_once_with();s.search.assert_not_called()

    def test_explicit_search_trace_scope_and_ime_isolation(self):
        r=report('search-results');r['diagnostic_search_probe']=True
        self.assertTrue(cap.search_probe_enabled(r,'warm','clay-light'))
        self.assertFalse(cap.search_probe_enabled(r,'cold','clay-light'))
        self.assertFalse(cap.search_probe_enabled(r,'warm','blue-dark'))
        self.assertFalse(cap.search_probe_enabled(report('search-results'),'warm','clay-light'))
        for k,v in [('diagnostic_point','search-empty'),('diagnostic_point','ocr-after-search'),
                    ('diagnostic_theme',None),('diagnostic_search_probe',1),('review',True),
                    ('release_pass',True),('diagnostic_ime_probe','observe')]:
            bad=dict(r,**{k:v})
            with self.subTest(k=k,v=v),self.assertRaises(RuntimeError):cap.capture_themes(bad)

    def test_scope_is_fail_closed(self):
        self.assertEqual(tuple(cap.point_scenes(report())),('home','search-empty'))
        self.assertEqual(tuple(cap.point_scenes(report('search-results'))),('home','search-empty','search-results'))
        for key,val in [('expected',cap.SCENES),('diagnostic_point','picker'),('review',True),
                        ('release_pass',True),('diagnostic_theme',None),('capture_protocol',None)]:
            r=report(); r[key]=val
            with self.subTest(key=key),self.assertRaises(RuntimeError):
                cap.point_scenes(r)

    def test_point_dispatch_and_cleanup(self):
        for point in ('search-empty','search-results'):
            s=MagicMock(); s.runlog.report=report(point); s.phase='warm'; s.theme='clay-light'
            cap.Session.run_point(s,point)
            s.startup.assert_called_once_with()
            s.search.assert_called_once_with(results=point=='search-results',point=True)
            s.finish.assert_called_once_with()
            s.ocr.assert_not_called(); s.picker.assert_not_called(); s.region.assert_not_called()
        s=MagicMock(); s.runlog.report=report(); s.phase='warm'; s.theme='clay-light'
        s.search.side_effect=RuntimeError('synthetic failure')
        with self.assertRaises(RuntimeError): cap.Session.run_point(s,'search-empty')
        s.finish.assert_called_once_with()

    def test_ocr_first_runs_only_the_original_positive_fixture(self):
        self.assertEqual(tuple(cap.point_scenes(report('ocr-first'))),('home','ocr-loading','ocr-text'))
        s=MagicMock(); s.runlog.report=report('ocr-first'); s.phase='warm'; s.theme='clay-light'
        cap.Session.run_point(s,'ocr-first')
        s.startup.assert_called_once_with(); s.ocr.assert_called_once_with(False)
        s.finish.assert_called_once_with()
        s.search.assert_not_called(); s.picker.assert_not_called(); s.region.assert_not_called()
        s=MagicMock(); s.runlog.report=report('ocr-first'); s.phase='warm'; s.theme='clay-light'
        s.ocr.side_effect=RuntimeError('synthetic host failure')
        with self.assertRaises(RuntimeError): cap.Session.run_point(s,'ocr-first')
        s.finish.assert_called_once_with()

    def test_ocr_first_only_scores_loading_but_requires_text_and_no_physical_ticket(self):
        r=report('ocr-first'); theme='clay-light'
        scenes={'home':{},'ocr-loading':{'ms':34},'ocr-text':{'ms':142,'completion_to_frame_ms':9}}
        r['themes']={theme:dict(scenes=scenes,cleanup=True)}
        run=cap.Run(Path('.'),r)
        with patch.object(cap,'_audit_phase_identity') as cohort,patch.object(cap,'_audit_physical_scenes') as physical, \
             patch.object(cap,'audit_screen_scene') as screen,patch.object(cap,'audit_point_pixels'),patch.object(cap,'audit_ocr_point'):
            run.audit()
            physical.assert_called_once_with(Path('.'),r,theme,())
            self.assertEqual([c.args[-1] for c in screen.call_args_list],['home','ocr-loading','ocr-text'])
        self.assertEqual(r['gaps'],[]);self.assertIs(r['point_limit_met'],True)
        self.assertEqual(r['point_latency']['ocr-text'],dict(ms=142,completion_to_frame_ms=9,limit_ms=None,met=None))
        del scenes['ocr-text']
        run.audit()
        self.assertIsNone(r['point_limit_met']); self.assertTrue(r['gaps'])

    def test_ocr_first_requires_only_the_original_mode2_handoff(self):
        # Reuse real mode2 validation with synthetic exact owned warm record.
        # Zero physical/Unicode input; ack clock after grant, same HWND/PID on result.
        scene=dict(pid=22,matched_pid=22,start_qpc=500,ack_qpc=510,first_qpc=520)
        proof=dict(mode=2,status=0,target_pid=22,winerror=0,target_birth=9,owner_anchor=40,
                   foreground_hwnd=40,grant_qpc=480,receipt_qpc=0)
        proof.update(dict.fromkeys(('pregrant_status','pregrant_winerror','pregrant_target_pid',
                   'pregrant_prepare_sequence','pregrant_target_birth','pregrant_owner_anchor','pregrant_qpc'),0))
        scene['foreground_handoff']=proof
        group=dict(warm_verifier=dict(shell_pid=22,shell_birth=9,anchor_hwnd=40,ready_qpc=400,completed_qpc=700),
                   scenes={'ocr-loading':scene})
        event=dict(theme='clay-light',event='foreground-handoff',phase='warm',scene='ocr-loading',qpc=490,**proof)
        with patch.object(cap,'ledger_rows',return_value=[event]):
            cap.audit_product_handoffs(None,'clay-light',group,point='ocr-first')
        for field,value in [('mode',1),('status',1),('pregrant_qpc',470),('target_birth',8),('target_pid',23),('foreground_hwnd',41)]:
            bad=dict(proof,**{field:value}); scene['foreground_handoff']=bad
            with patch.object(cap,'ledger_rows',return_value=[dict(event,**{field:value})]),self.assertRaises(RuntimeError):
                cap.audit_product_handoffs(None,'clay-light',group,point='ocr-first')
        scene['foreground_handoff']=proof
        with patch.object(cap,'ledger_rows',return_value=[event,event]),self.assertRaises(RuntimeError):
            cap.audit_product_handoffs(None,'clay-light',group,point='ocr-first')

    def test_wrong_phase_aborts_without_any_gesture(self):
        s=MagicMock(); s.runlog.report=report(); s.phase='cold'
        with self.assertRaises(RuntimeError): cap.Session.run_point(s,'search-empty')
        s.startup.assert_not_called(); s.search.assert_not_called()

    def test_full_audits_reject_point_report(self):
        for mode in ('search-empty','search-results','ocr-first'):
            r=report(mode)
            for fn in (cap.audit_phase_identity,cap.audit_physical_scenes):
                with self.assertRaisesRegex(RuntimeError,'point'):
                    fn(None,r,'clay-light')
            with self.assertRaisesRegex(ValueError,'missing/mismatched live capture'):
                cap.package.capture(None,None,dict(mode='live',state='point-passed',gaps=[],limits_exceeded=[]))

    def test_missing_cleanup_or_incomplete_evidence_is_not_a_pass(self):
        r=report(); r['themes']={'clay-light':dict(scenes={},cleanup=False)}
        run=cap.Run(Path('.'),r);run.audit()
        self.assertTrue(r['gaps'])
        self.assertIsNone(r['point_limit_met'])

    def test_rehashed_identical_pixels_or_replaced_hash_do_not_pass(self):
        from hashlib import sha256
        from io import BytesIO
        from types import SimpleNamespace
        from PIL import Image
        import numpy as np
        r=report(); base=np.zeros((100,180,3),dtype='uint8')
        rng=np.random.default_rng(1024)
        first=rng.integers(0,256,size=base.shape,dtype='uint8')
        def png(a):
            out=BytesIO();Image.fromarray(a).save(out,format='PNG');return out.getvalue()
        rows={'search-empty-first.png':png(first),'search-empty-point-baseline.png':png(base)}
        scene=dict(first_rect=[7,9,187,109],dpi=96)
        def receipts():
            for suffix in ('-first','-point-baseline'):
                name='search-empty'+suffix+'.png'
                scene['file'+suffix]=dict(name=name,sha256=sha256(rows[name]).hexdigest())
        def entry(path):
            raw=rows[Path(path).name]
            return SimpleNamespace(sha256=sha256(raw).hexdigest(),content=lambda:raw)
        r['themes']={'clay-light':dict(scenes={'search-empty':scene})};receipts()
        with patch.object(cap.package,'checked',side_effect=lambda root,p:p),patch.object(cap.package.Entry,'read',side_effect=entry):
            cap.audit_point_pixels(None,r,'clay-light')
            scene['file-first']['sha256']='0'*64
            with self.assertRaisesRegex(RuntimeError,'changed point PNG'): cap.audit_point_pixels(None,r,'clay-light')
            rows['search-empty-first.png']=rows['search-empty-point-baseline.png'];receipts()
            with self.assertRaisesRegex(RuntimeError,'no verified content'): cap.audit_point_pixels(None,r,'clay-light')

    def test_unrequested_unicode_is_rejected_on_empty_only(self):
        # Nonce tests are shared with the full physical/Unicode validator.
        # An empty-only plan may not smuggle a second physical recipe.
        r=report(); r['themes']={'clay-light':dict(scenes={'home':{},'search-empty':{},'picker':{}},cleanup=True)}
        with self.assertRaisesRegex(RuntimeError,'scope or cleanup'):
            cap.audit_point_evidence(None,r,'clay-light')

    def test_independent_results_do_not_certify_activation(self):
        r=report('search-results')
        rows={k:{'ms':v} for k,v in [('home',100),('search-empty',2036),('search-results',34)]}
        r['themes']={'clay-light':dict(scenes=rows,cleanup=True)}
        run=cap.Run(Path('.'),r)
        with patch.object(cap,'audit_point_evidence'),patch.object(cap,'audit_point_pixels'):
            run.audit()
        self.assertEqual(r['gaps'],[]); self.assertIs(r['point_limit_met'],True)
        self.assertIs(r['point_latency']['search-empty']['met'],False)
        self.assertFalse(r['release_pass'])
        with patch.object(cap,'audit_point_evidence',side_effect=RuntimeError('forged nonce')),patch.object(cap,'audit_point_pixels'):
            run.audit()
        self.assertTrue(r['gaps']); self.assertIsNone(r['point_limit_met'])

if __name__=='__main__':
    unittest.main()
