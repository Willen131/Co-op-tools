# Purpose: join two strict native test tickets with actual GPUI IME handler results.
# Entry: audit_native after the verified private Job has drained and restored Default.
# Scope: C19 private search point only; old observe receipts cannot imply typing.
# Ownership: retains anonymous verified edges, no key values, text or candidate lists.
# Thread: pure offline replay.
# Failure: stale, partial, unpaired, over-budget or cross-window evidence is denied.
from receipt import audit, check

def _int(n):return type(n) is int and 0<=n<2**64

def audit_native(raw,hz,pid,tid,hwnd,birth,lower,upper,tickets):
    check(_int(birth) and birth>0 and type(tickets) is list and len(tickets)==2)
    r=audit(raw,hz,pid,tid,hwnd,lower,upper)
    check(r['langid']==0x0804 and r['open']==r['conversion_ok']==r['attach_return']==r['detach_return']==1 and
          r['conversion']&1 and r['himc_present'] and r['hidden_detached'] and
          (r['association_protocol']=='sync-before-native-focus' or r['timer_150_elapsed']))
    rows=[(int(t),k,int(v)) for _,t,k,v in (l.split() for l in raw.decode('ascii').splitlines()[1:])]
    def ts(name):return [t for t,k,v in rows if k==name and v==1]
    def single(name):
        stamps=ts(name);check(len(stamps)==1);return stamps[0]
    sync=r['association_protocol']=='sync-before-native-focus'
    start=single('activate-sync' if sync else 'timer150');call=single('attach-call');attach=single('attach');detach=single('detach')
    release=single('release');check(start<=call<=attach<=release<detach and (attach-start)<2*hz)
    activation_start=start
    # Match each successful product HIS context acquisition and release, including nested handlers.
    depth=0
    for t,k,v in rows:
        if k=='product-get':
            check(v==1 and release<=t<=detach);depth+=1
        if k=='product-release':
            check(v==1 and depth>0 and release<=t<=detach);depth-=1
        if k in ('gcs-comp','gcs-result','comp-applied','result-applied','cfs-point','cfs-candidate','result-han-readback'):
            check(depth>0 and v==1)
    check(depth==0)
    last=release;previous_tick=None
    for stage,(p,n) in enumerate(zip(tickets,(4,2)),1):
        check(type(p) is dict and all(k in p and _int(p[k]) for k in ('stage','pid','tid','hwnd','birth','inserted',
              'send_begin_qpc','send_end_qpc','receipt_qpc','arm_tick64','begin_tick64','end_tick64','receipt_tick64','final_tick','prior_tick')))
        check((p['stage'],p['hwnd'],p['pid'],p['tid'],p['birth'],p['inserted'])==(stage,hwnd,pid,tid,birth,n))
        start,end,proof=(p[k] for k in ('send_begin_qpc','send_end_qpc','receipt_qpc'))
        a,sent_begin,sent_end,c=(p[k] for k in ('arm_tick64','begin_tick64','end_tick64','receipt_tick64'))
        check(last<=start<=end<=proof<=detach and proof-start<hz*3//10 and a<=sent_begin<=sent_end<=c<a+300)
        check(type(p['edges']) is list and len(p['edges'])==n)
        prev_q=start; prev_t=sent_begin; prev_obs=a; chain=[p['prior_tick']]
        for i,e in enumerate(p['edges']):
            check(type(e) is dict and e.get('nonce_matched') is True and e.get('index')==i)
            q,t,obs,stamp64=(e.get(k) for k in ('qpc','tick','observed_tick64','stamp64'))
            check(all(_int(x) for x in (q,t,obs,stamp64)) and t<=0xffffffff and prev_q<=q<=end and prev_obs<=obs<=c)
            t64=obs-((obs-t)&0xffffffff)
            check(prev_t<=t64<=sent_end and sent_begin<=t64<=obs and t64==stamp64)
            prev_q=q;prev_t=t64;prev_obs=obs
            if chain[-1]!=t:chain.append(t)
        check(chain[-1]==p['final_tick'] and (previous_tick is None or previous_tick==p['prior_tick']))
        # Native clock sampling can skip intermediate edges, but not introduce a tick.
        seq=p.get('transitions');check(type(seq) is list and len(seq)>0 and seq[0]==chain[0] and seq[-1]==chain[-1])
        it=iter(chain);check(all(_int(t) and any(v==t for v in it) for t in seq))
        last=proof;previous_tick=p['final_tick']
    first,commit=tickets
    letters=first['edges'][0]['qpc']; space=commit['edges'][0]['qpc']
    comp=[q for q in ts('comp-applied') if letters<=q<commit['send_begin_qpc']]
    result=[q for q in ts('result-applied') if space<=q<detach]
    han=[q for q in ts('result-han-readback') if space<=q<detach]
    check(comp and result and han and result[0]<=han[0] and any(comp[0]<=q<commit['send_begin_qpc'] for q in ts('gcs-comp')) and
          any(han[0]<=q<detach for q in ts('gcs-result')))
    check(all(any(letters<=q<detach for q in ts(n)) for n in ('cfs-point','cfs-candidate')))
    check(detach-letters<2*hz)
    return dict(r,condition='native-composition-committed',native_inputs_sent=6,composition_verified=True,han_readback_verified=True,
                attach_call_ms=(attach-call)*1000/hz,timer_to_call_ms=None if sync else (call-activation_start)*1000/hz,
                composition_after_first_edge_ms=(comp[0]-letters)*1000/hz,commit_after_space_ms=(result[0]-space)*1000/hz)
