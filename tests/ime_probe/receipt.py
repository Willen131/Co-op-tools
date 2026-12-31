# Purpose: replay private search UI-thread IME observations, never infer composition.
# Entry: audit(raw,hz,pid,tid,hwnd,lower,upper), with independent retained identities.
# Scope: Stage-1 opt-in diagnostic only; no input, capture or native API calls.
# Ownership: ASCII finite status fields only; no composition text is retained.
# Thread: offline, after verified Job drain and Default desktop restoration.
# Failure: deny foreign, partial, stale, reordered or ambiguous records.
import hashlib
import re

def check(ok):
    if not ok:raise ValueError('invalid, incomplete or unauthenticated private IME observation')

def audit(raw,hz,pid,tid,hwnd,lower,upper):
    check(type(raw) is bytes and 0<len(raw)<=32768 and raw.endswith(b'\n'))
    check(all(type(n) is int and 0<n<2**64 for n in (hz,pid,tid,hwnd,lower,upper)) and lower<upper)
    lines=raw.decode('ascii').splitlines()
    version=lines[0].split(' ',1)[0]
    check(version in ('v1','v2') and lines[0]==f'{version} {hz} {pid} {tid} {hwnd}' and 3<=len(lines)<=257)
    sync=version=='v2'
    rows=[];by={};prev=lower
    allowed={'bound','timer150','attach','detach','focus','lang','himc','open','conversion-ok','conversion','release','hidden','hidden-himc','hidden-release','cfs-point','cfs-candidate','gcs-comp','gcs-result','product-get','product-release','attach-call','comp-applied','result-applied','result-han-readback','end'}
    if sync:
        allowed.remove('timer150')
        allowed.update(('activate-sync','attached-himc','attached-release','native-setcontext','native-setcontext-return','native-setfocus','native-setfocus-return','tsf-confirmed','same-himc'))
    for line in lines[1:]:
        m=re.fullmatch(r'e ([1-9]\d{0,18}) ([a-z0-9-]+) (0|[1-9]\d{0,9})',line)
        check(m is not None)
        t,k,v=int(m[1]),m[2],int(m[3]);check(prev<=t<=upper and k in allowed and v<2**32)
        if k not in ('lang','conversion'):check(v in (0,1))
        if k=='lang':check(v<=65535)
        rows.append((t,k,v));by.setdefault(k,[]).append((t,v));prev=t
    def one(k):
        check(len(by.get(k,()))==1);return by[k][0]
    def yes(k):
        t,v=one(k);check(v==1);return t
    check(rows[-1][1:] == ('end',1))
    bound=yes('bound');attach,av=one('attach');detach,dv=one('detach')
    timer=None if sync else yes('timer150')
    if sync:
        chain=[yes(k) for k in ('bound','activate-sync','attach-call','attach','attached-himc','attached-release','native-setcontext','native-setcontext-return','native-setfocus','native-setfocus-return','tsf-confirmed')]
        # Equal QPC ticks cannot establish order alone; require journal order as well.
        names=[k for _,k,_ in rows]
        positions=[names.index(k) for k in ('bound','activate-sync','attach-call','attach','attached-himc','attached-release','native-setcontext','native-setcontext-return','native-setfocus','native-setfocus-return','tsf-confirmed','focus','himc','same-himc','release')]
        check(chain==sorted(chain) and positions==sorted(positions) and yes('same-himc')<=yes('release'))
    else:check(timer<=attach)
    check(bound<=attach<=detach<=yes('hidden')<=one('hidden-himc')[0]<=yes('end'))
    check((one('hidden-himc')[1]==0 and 'hidden-release' not in by) or yes('hidden-release')>=one('hidden-himc')[0])
    focus=one('focus')[1];lang=one('lang')[1] if focus else None;ctx=one('himc')[1] if focus else None
    check(attach<=one('focus')[0]<=detach)
    if focus:check(one('focus')[0]<=one('lang')[0]<=one('himc')[0]<=detach)
    else:check(not {'lang','himc'}&by.keys())
    opened=converted=conversion=None
    if ctx:
        opened=one('open')[1];converted=one('conversion-ok')[1]
        check(one('himc')[0]<=one('open')[0]<=one('conversion-ok')[0]<=yes('release')<=detach)
        if converted:
            conversion=one('conversion')[1];check(one('conversion-ok')[0]<=one('conversion')[0]<=yes('release'))
        else:check('conversion' not in by)
    else:check(not {'release','open','conversion','conversion-ok'}&by.keys())
    if not av:why='association-returned-false'
    elif not focus:why='search-not-focused-at-attach'
    elif not ctx:why='no-associated-context'
    elif not lang:why='no-layout'
    elif lang&1023!=4:why='non-chinese-layout'
    elif not opened:why='ime-closed'
    elif not converted:why='conversion-query-failed'
    elif not conversion&1:why='not-in-native-conversion'
    else:why='native-input-not-verified' if 'attach-call' in by else 'native-input-not-implemented'
    # Never infer composition or candidate placement without an authenticated native IME recipe.
    dt=None if sync else (attach-timer)*1000/hz
    product_gets=len(by.get('product-get',[]));product_rels=by.get('product-release',[])
    return dict(condition=why,association_protocol='sync-before-native-focus' if sync else 'delayed-timer-v1',
                timer_to_attach_ms=dt,timer_150_elapsed=None if sync else dt>=150,langid=lang,himc_present=None if ctx is None else bool(ctx),
                open=opened,conversion_ok=converted,conversion=conversion,attach_return=av,detach_return=dv,
                hidden_detached=bool(dv and not one('hidden-himc')[1]),product_get_count=product_gets,
                product_release_count=len(product_rels),product_release_ok=all(v==1 for t,v in product_rels),
                gcs_comp=len(by.get('gcs-comp',[])),gcs_result=len(by.get('gcs-result',[])),
                cfs_point_success=sum(v for t,v in by.get('cfs-point',[])),cfs_candidate_success=sum(v for t,v in by.get('cfs-candidate',[])),
                composition_verified=False,native_inputs_sent=0,sha256=hashlib.sha256(raw).hexdigest())
