# Purpose: replay protected U4 picker frames and a full hotkey sequence
# Entry: py -3 -B -I tests/stability_soak/test_frames_picker.py
# Scope: memory-only synthetic records through the real presentation audit
# Thread: serial, no live input or desktop calls
# Ownership: fabricated identities and counters, no product or clipboard
# Failure: reject unknown, stale, replayed, truncated and late evidence
import sys

sys.dont_write_bytecode = True

from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import run_chaos_soak as runner
from desktop import HOT, POOL, STORM
import frames
import picker_present as pp


def observation(start):
    return dict(source='protected',affinity=17,hwnd=55,pid=12,foreground=55,visible=True,
                gui=dict(focus=55,capture=55),observed_ns=start+1000000,frame_ns=None)


def picker(start,generation,extra=0):
    t = start*pp.HZ//10**9
    header = pp.HEADER.pack(2,12,44,55,66,generation,pp.HZ,t+1,t+2,121,t+3,t+4,100,200,t-1,101,
                            t+5,3,150,t+7,96,284,348,0)
    proof,canvas = pp.parse(header,(t+6,201,t+5,101,101),12,12,44,55,66,generation,start,
                            start+35000000+extra,None,(96,284,348))
    assert canvas is None
    frame = observation(start)
    frames.attach_picker(frame,proof,start,12,55,44,generation,66)
    return frame


def client(start,pid,w):
    return dict(source='composed-client',frame_ns=start+1000000,pid=pid,hwnd=w,foreground=w,
                affinity=0,visible=True,sha256='ab'*32)


class PickerFrames(unittest.TestCase):
    def test_exact_limit_and_late(self):
        for extra in (0,1):
            row = frames.timing(4,pp.KEY,10**9,picker(10**9,1,extra))
            self.assertEqual(row['ms'],35+extra/10**6)
            self.assertEqual(row['ok'],not extra)
            if extra:
                with self.assertRaises(RuntimeError):
                    frames.audit_frame(row,10**9,12,55,born=44,generation=1,target=66)
            else:
                frames.audit_frame(row,10**9,12,55,born=44,generation=1,target=66)
                with self.assertRaises(RuntimeError):
                    frames.audit_frame(row,10**9,12,55)

    def test_missing_and_unrelated_evidence(self):
        start = 10**9
        for bad in (None,True,1020000000.0):
            f = observation(start)
            frames.attach_picker(f,dict(composed_frame_ns=bad),start,12,55,44,1,66)
            self.assertIsNone(f['frame_ns'])
            self.assertEqual(f['source'],'protected')
            self.assertFalse(frames.timing(4,pp.KEY,start,f)['ok'])
        proof = picker(start,1)['submission']
        for bad in (dict(proof,matched_cells=120),dict(proof,generation=2),dict(proof,theme='blue-dark'),
                    dict(proof,canvas_source=pp.CANVAS_SOURCE),dict(proof,source='picker/EndDraw')):
            with self.assertRaises(RuntimeError):
                frames.attach_picker(observation(start),bad,start,12,55,44,1,66)
        for bad in (dict(client(start,12,55),affinity=17),dict(client(start,12,55),submission=proof),
                    dict(client(start,12,55),affinity=None),picker(start,1)):
            with self.assertRaises(RuntimeError):
                frames.audit_frame(frames.timing(4,'F1',start,bad),start,12,55)

    def test_independent_observation(self):
        start = 10**9
        for key,bad in dict(affinity=0,pid=13,hwnd=56,visible=False,foreground=45,observed_ns=start,
                            gui=dict(focus=55,capture=66),frame_ns=start+99999,source='ACK').items():
            frame = picker(start,1)
            frame[key] = bad
            with self.subTest(key=key),self.assertRaises(RuntimeError):
                frames.audit_frame(frames.timing(4,pp.KEY,start,frame),start,12,55,born=44,generation=1,target=66)


def full_round():
    pool = dict(zip(POOL,range(100,104)))
    monitor = dict(pids=dict(host=12,shell=13),created_100ns=dict(host=44,shell=45))
    warm = dict(pid=13,created_100ns=monitor['created_100ns'],sample=dict(private_ws_bytes=123),hwnd=pool)
    checks = dict(home=dict(hidden_reuse=True,hwnd=pool['home']),shutdown=dict(host=0,shell=0),
        port=dict(target=14,created_100ns=46,confirmation=dict(frame_ns=1),exit=1,after=[]),auxiliary={})
    hot,storm,inputs,submissions = [],[],[],[]
    for i,start in ((0,10**9),(-3,2*10**9)):
        hot.append(frames.timing(i,'home',start,client(start,13,pool['home'])))
    for idx in range(1002):
        i = -idx-1 if idx<2 else idx-1
        name = ('Alt+X','Alt+Space')[idx] if idx<2 else STORM[(i-1)%len(STORM)]
        chord,role = HOT[name][:2]
        pid = monitor['pids'][role]
        w = pool['home'] if name=='Ctrl+K' else pool.get(name,55)
        start,n = (idx+3)*10**9,2*len(chord)
        send = dict(marker=idx+1,qpc_ns=start,hwnd=pool['home'],pid=13,sent=n,observed=n,expected=n,
                    keyboard=n,mouse=0,before_tick=idx,tick=idx+1,after_tick=idx+1,error=None,clock_matched=True)
        inputs.append(send)
        trace = dict(send,chords=[chord],foreground=pool['home'],held=[])
        action = dict(i=i,name=name,inputs=[trace],hwnd=w,proof=dict(hwnd=w,pid=pid))
        if idx<2:
            checks['auxiliary'][name] = action
        else:
            storm.append(action)
        if name==pp.KEY:
            action['proof']['fixture'] = 66
            frame = picker(start,len(submissions)+1)
            submissions.append(frame['submission'])
        else:
            frame = client(start,pid,w)
        hot.append(frames.timing(i,name,start,frame))
    checks['auxiliary']['Alt+Space']['result'] = dict(query='u4needle',rows=3,ms=1,
        frame=dict(pid=13,hwnd=pool['Alt+Space']))
    logs = dict(hot=hot,injections=inputs,input_guard=[dict(stopped=True,error=None,last_tick=len(inputs))],
        toast=[dict(dim=d,picker=55,toast=dict(pid=12,hwnd=56,frame_ns=1)) for d in (0,40)])
    run = SimpleNamespace(root=None,data=dict(checks=checks,prewarm=warm,private_input_tick=0,
        hot_summary=frames.summarize(hot),picker_submissions=pp.summary(submissions)))
    return run,storm,monitor,logs


class FullStorm(unittest.TestCase):
    def test_replay_all_generations(self):
        run,storm,monitor,logs = full_round()
        def audit():
            runner.audit_interactions(run,storm,monitor)
        with patch.object(runner,'rows',side_effect=lambda root,name:logs[name]):
            audit()
            self.assertEqual(run.data['hot_summary']['total']['requests'],1004)
            self.assertEqual(run.data['picker_submissions']['requests'],167)
            last = logs['hot'][-1]
            self.assertEqual(last['name'],pp.KEY)
            # Both substituted records are internally valid. Replay must supply
            # its own expected generation, fixture and process birth.
            for generation in (1,166):
                with patch.dict(last,frame=picker(last['start_ns'],generation)),self.assertRaises(RuntimeError):
                    audit()
            for record,bad in ((storm[-1]['proof'],dict(fixture=67)),
                    (monitor['created_100ns'],dict(host=43)),(logs['injections'][-1],dict(keyboard=7)),
                    (run.data['picker_submissions'],dict(requests=166)),
                    (logs['hot'][-1]['frame'],dict(affinity=1)),(logs,dict(hot=logs['hot'][:-1]))):
                with patch.dict(record,bad),self.assertRaises(RuntimeError):
                    audit()


if __name__=='__main__':
    unittest.main()
