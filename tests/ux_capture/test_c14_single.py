# Purpose: offline assertions for one-theme WU02 diagnostic isolation
# Entry: python -B -I tests/ux_capture/test_c14_single.py
# Scope: in-memory timings and mocked guards only; no actual station input
# Thread: synchronous
# Ownership: synthetic report, no candidate or clipboard access
# Failure: reject incomplete diagnostics, never claim formal capture
import sys
import unittest
from pathlib import Path
from unittest.mock import MagicMock,patch

sys.dont_write_bytecode=True
sys.path.insert(0,str(Path(__file__).resolve().parent))
import capture as cap


class DiagnosticTests(unittest.TestCase):
    def base(self):
        return dict(diagnostic_theme='clay-light',review=False,release_pass=False,
                    mode='live',themes={},qpc_hz=cap.FREQ)

    def test_scope_is_explicit_and_not_visual_review_or_formal(self):
        self.assertEqual(cap.capture_themes(self.base()),('clay-light',))
        self.assertEqual(cap.capture_themes({'review':False}),cap.THEMES)
        self.assertEqual(cap.capture_themes({'review':True}),cap.THEMES[:1])
        for field,val in [('review',True),('diagnostic_theme','invalid'),
                          ('themes',{'blue-dark':{}}),('release_pass',True)]:
            r=self.base(); r[field]=val
            with self.subTest(field=field),self.assertRaises(RuntimeError):
                cap.capture_themes(r)

    def test_one_sample_scored_without_fabricating_three_more(self):
        rows=[dict(scene=k,ms=35.0) for k in cap.GOALS]
        proofs=[dict(app_cold_first_frame_ms=600.0,fresh_copy_total_ms=1300.0)]
        stats=cap.summarize(rows,cold_starts=proofs)
        self.assertEqual(cap.diagnostic_limits(stats),dict.fromkeys(cap.GOALS,True))
        self.assertTrue(all(x['unmeasured']==3 and x['limit_met'] is None for x in stats.values()))
        for k in cap.GOALS:
            with self.subTest(scene=k):
                v=stats[k]['maximum']
                stats[k]['maximum']=v+.0001
                self.assertIs(cap.diagnostic_limits(stats)[k],False)
                stats[k]['maximum']=v
        for key in ('measured','maximum','timeout'):
            r={k:v.copy() for k,v in stats.items()}
            r['picker'][key]={'measured':0,'maximum':float('nan'),'timeout':1}[key]
            self.assertIsNone(cap.diagnostic_limits(r)['picker'])
        self.assertIsNone(cap.diagnostic_limits(cap.summarize(rows,cold_starts=[]))['home'])

    def test_missing_all_sixteen_rows_reported_for_selected_theme_only(self):
        run=cap.Run(Path('.'),self.base())
        run.audit()
        self.assertEqual({tuple(g[:2]) for g in run.report['gaps'] if g[2]=='missing'},
                         {('clay-light',s) for s in cap.SCENES})
        self.assertEqual(run.report['limits_exceeded'],[])
        self.assertEqual(run.report['diagnostic_limits'],dict.fromkeys(cap.GOALS,None))

    def test_prepare_stages_only_requested_real_pairs_without_touching_station(self):
        uid='9f3e4626-f5d8-414d-b2db-ab21084edcb4'
        for extra,themes in (([],cap.THEMES),(['--diagnostic-theme','blue-dark'],('blue-dark',))):
            with self.subTest(extra=extra),patch.object(cap,'BUILD',MagicMock()), \
                 patch.object(cap,'safe'),patch.object(cap,'inputs',return_value=(Path('candidate'),[])), \
                 patch.object(cap,'prepare',return_value=MagicMock()) as stage,patch.object(cap.Run,'event'), \
                 patch.object(cap.Run,'flush',autospec=True) as flush,patch('builtins.print'), \
                 patch.dict(cap.os.environ,WU02_RUN=uid), \
                 patch.object(sys,'argv',['capture.py','--prepare','--candidate','bin/release',
                                          '--baseline','baseline.json',*extra]):
                self.assertEqual(cap.main(),0)
                self.assertEqual([call.args[-2:] for call in stage.call_args_list],
                                 [(t,v) for t in themes for v in (cap.COLD_STAGE,cap.WARM_STAGE)])
                r=flush.call_args.args[0].report
                self.assertEqual((r['expected'],r['state'],r['capture_protocol'],r['release_pass']),
                                 (cap.SCENES,'prepared',cap.CAPTURE_PROTOCOL,False))
                self.assertEqual('diagnostic_theme' in r,bool(extra))

    def test_formal_packager_rejects_diagnostic_state_before_opening_sources(self):
        from package_release import capture
        with self.assertRaisesRegex(ValueError,'missing/mismatched live capture'):
            capture(None,None,dict(mode='live',state='diagnostic-passed',gaps=[],limits_exceeded=[]))

    def test_live_dispatch_keeps_both_real_phases_and_never_certifies(self):
        # Exercise the real Run.live orchestration, not an alternative diagnostic loop.
        desktop='CoopSoak-{9F3E4626-F5D8-414D-B2DB-AB21084EDCB4}'
        for failed in (False,True):
            with self.subTest(failed=failed):
                r=self.base(); run=cap.Run(Path('.'),r)
                def winapi(library,name,*_):
                    if name=='IsProcessInJob':
                        return lambda h,j,p:(setattr(p._obj,'value',1) or 1)
                    return lambda *_:1
                with patch.object(cap,'api',side_effect=winapi),patch.object(cap,'Guard'), \
                     patch.object(cap.win,'private_input'),patch.object(cap.win,'isolate'), \
                     patch.object(cap.win,'private_desktop',None,create=True), \
                     patch.object(cap.win,'job_pids',return_value={cap.os.getpid()}), \
                     patch.object(run,'flush'),patch.object(run,'event'),patch.object(cap,'digest',return_value='a'*64), \
                     patch.object(run,'audit',side_effect=lambda:r.update(gaps=[],limits_exceeded=['picker'] if failed else [])), \
                     patch.object(cap,'Session') as session:
                    code=run.live(desktop)
                self.assertEqual(code,2 if failed else 0)
                self.assertEqual(r['state'],'incomplete' if failed else 'diagnostic-passed')
                self.assertFalse(r['release_pass'])
                self.assertEqual([(call.args[1],call.kwargs.get('phase')) for call in session.call_args_list],
                                 [('clay-light','cold'),('clay-light','warm')])
                session.return_value.run_cold.assert_called_once()
                session.return_value.run.assert_called_once()


if __name__=='__main__':
    unittest.main()
