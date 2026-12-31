# Purpose: replay protected U4 picker frames and a full hotkey sequence
# Entry: py -3 -B -I tests/stability_soak/test_frames_picker.py
# Scope: synthetic records in a fresh temporary .build/u4soak directory, never a release run
# Thread: serial, no live input or desktop calls
# Ownership: fabricated identities and counters, no product or clipboard
# Failure: reject unknown, stale, replayed, truncated and late evidence
import sys

sys.dont_write_bytecode = True

from pathlib import Path
from types import SimpleNamespace
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import run_chaos_soak as runner
from desktop import HOT, POOL, STORM
import frames
import input_guard as g
import st01_bridge as st01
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


def fixture_send(ordinal,at,prior,peer,pool):
    # Fabricated only for offline replay; this function is never imported by the runner.
    recipe=st01.ORDER[ordinal-1]
    pid,host,shell=peer['verifier_pid'],peer['host_pid'],peer['shell_pid']
    ids=(pid,host,shell,pool['home'])
    codes=st01.RECIPES[recipe]; n=len(codes); m=2 if recipe==1 else 0
    base=0x10000*ordinal; tags=tuple(base+i+1 for i in range(n))
    masks=tuple(base+11+i for i in range(m)); stamp=prior+2
    wire=g.READY.pack(0,recipe,pid,host,shell,n,m,prior,ids[3],2*ordinal,ordinal,stamp+450,stamp,
                      *codes,*([0]*(8-n)),*tags,*([0]*(8-n)),*masks,*([0]*(2-m)))
    ticket=st01.Ticket.parse_checked(wire,recipe,prior,ids,stamp,ordinal)
    b=st01.Batch(ticket,None,st01._aux_target(recipe,pool),peer['home_tid']); b.arm()
    edges=list(zip(tags,codes,(stamp,)*n))
    if m: edges[2:2]=list(zip(masks,g.MASK_CODES,(stamp+1,)*m))
    for i,(tag,code,when) in enumerate(edges):
        b.observe(tag,when,16|(128 if code>>16 else 0),stamp+1,True,code,at+10+i,
                  (ids[3],shell,ids[3],ids[3],peer['home_tid']),clock_value=when)
    raw=(1 if recipe==1 else 0,)*n
    mask=g.MASK_RECEIPT.pack(*raw,2,2,0,0,at+11,at+16) if m else bytes(24)
    wire=g.SENT.pack(0,recipe,n,n,24 if m else n,m,prior,stamp,ordinal*2,
                     at,at+25,stamp,stamp+1,at+30,*raw,*([0]*(8-n)),*mask)
    proof=b.confirm(wire,stamp,stamp+2)
    count=n+m
    return dict(mode='st01-authenticated',recipe=recipe,verifier_pid=pid,hwnd=ids[3],pid=shell,
                product_ordinal=ordinal,prepare_sequence=ordinal*2,foreground=ids[3],held=[],chords=st01.CHORDS[recipe],
                qpc_ns=at,qpc_frequency=10**9,sent=count,observed=count,expected=count,mouse=0,keyboard=count,
                before_tick=prior,after_tick=stamp,clock_matched=True,physical_receipt=proof,
                input_timing=dict(phase='matched',clock_transitions=proof['clock_transitions']))


def full_round(root,exe):
    pool = dict(zip(POOL,range(100,104)))
    monitor = dict(pids=dict(host=12,shell=13),created_100ns=dict(host=44,shell=45))
    warm = dict(pid=13,created_100ns=monitor['created_100ns'],sample=dict(private_ws_bytes=123),hwnd=pool)
    checks = dict(home=dict(hidden_reuse=True,hwnd=pool['home']),shutdown=dict(host=0,shell=0),
        port=dict(target=14,created_100ns=46,confirmation=dict(frame_ns=1),exit=1,after=[]),auxiliary={})
    hot,storm,inputs,submissions = [],[],[],[]
    peer=dict(verifier_pid=11,host_pid=12,shell_pid=13,verifier_tid=31,home_tid=32,
              home_hwnd=pool['home'],verifier_birth=43,host_birth=44,shell_birth=45)
    periods,lines,bursts=[],[],[]
    def add(at):
        ordinal=len(inputs)+1
        trace=fixture_send(ordinal,at,inputs[-1]['after_tick'] if inputs else 0,peer,pool)
        inputs.append(dict(trace,error=None,time_ns=at))
        periods.append(dict(product_ordinal=ordinal,end_qpc=at+10**6))
        for i,(tool,_) in enumerate(st01.ROUTE_TOOLS[trace['recipe']]):
            stage='hook_message' if trace['recipe']==1 else 'message'
            lines.append(f't_us={at//1000+i+1} tool={tool} stage={stage} elapsed_us=0 status=0')
        return trace
    for i,start in ((0,10**9),(-3,2*10**9)):
        hot.append(frames.timing(i,'home',start,client(start,13,pool['home'])))
    for idx in range(1002):
        i = -idx-1 if idx<2 else idx-1
        name = ('Alt+X','Alt+Space')[idx] if idx<2 else STORM[(i-1)%len(STORM)]
        chord,role = HOT[name][:2]
        pid = monitor['pids'][role]
        w = pool['home'] if name=='Ctrl+K' else pool.get(name,55)
        start,n = (idx+3)*10**9,2*len(chord)
        trace = add(start)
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
        if i>0 and i%50==0:
            bursts.append(dict(i=i,overlap_ms=20,windows={'F3':55,'Alt+V':pool['Alt+V']},inputs=[add(start+10**8)]))
    checks['auxiliary']['Alt+Space']['result'] = dict(query='u4needle',rows=3,ms=1,
        frame=dict(pid=13,hwnd=pool['Alt+Space']))
    logs = dict(hot=hot,injections=inputs,input_guard=[dict(stopped=True,error=None,last_tick=inputs[-1]['after_tick'])],
        st01_route_windows=periods,lifecycle=bursts,
        toast=[dict(dim=d,picker=55,toast=dict(pid=12,hwnd=56,frame_ns=1)) for d in (0,40)])
    (root/'data').mkdir(parents=True)
    (root/'data/hotkey-diag.log').write_text('\n'.join(lines),encoding='ascii')
    exit_info=dict(pid=11,creation_100ns=43,exit_code=0,drained=True,completed_ordinals=1022)
    checks['st01_verifier_cleanup']=exit_info
    run = SimpleNamespace(root=root,data=dict(mode='full',baseline={'sha256':'a'*64},checks=checks,prewarm=warm,
        phases={'st01_verifier_cleanup':'passed'},st01_bridge_exit=exit_info,st01_route_log=st01.route_file(root),
        st01_verifier=dict(session=root.name,baseline_sha256='a'*64,peer=peer,
                           file=dict(name=exe.name,size=exe.stat().st_size,sha256=st01.digest(exe))),
        private_input_tick=0,hot_summary=frames.summarize(hot),picker_submissions=pp.summary(submissions)))
    return run,storm,monitor,logs


class FullStorm(unittest.TestCase):
    def test_replay_all_generations(self):
        runner.OUT.mkdir(parents=True,exist_ok=True)
        out=Path(self.enterContext(tempfile.TemporaryDirectory(dir=runner.OUT)))
        exe=out/'fixture-only-st01.bin'; exe.write_bytes(b'offline fixture, not a PE')
        root=out/'CoopSoak-{00000000-0000-0000-0000-000000000001}'
        self.enterContext(patch.multiple(st01,OUT=out,EXE=exe))
        run,storm,monitor,logs = full_round(root,exe)
        def audit():
            runner.audit_interactions(run,storm,monitor)
        with patch.object(runner,'rows',side_effect=lambda root,name:logs[name]):
            audit()
            self.assertEqual(run.data['hot_summary']['total']['requests'],1004)
            self.assertEqual(run.data['picker_submissions']['requests'],167)
            with patch.dict(logs['injections'][0],marker=99),self.assertRaises(RuntimeError):
                audit()
            with patch.dict(logs,st01_route_windows=logs['st01_route_windows'][:-1]),self.assertRaises(RuntimeError):
                audit()
            path=root/'data/hotkey-diag.log'
            original=path.read_text(encoding='ascii')
            for bad in (original.split('\n',1)[-1],original.replace('tool=7 stage=message','tool=7 stage=hook_message',1)):
                path.write_text(bad,encoding='ascii')
                with patch.dict(run.data,st01_route_log=st01.route_file(root)),self.assertRaises(RuntimeError):
                    audit()
            path.write_text(original,encoding='ascii')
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
