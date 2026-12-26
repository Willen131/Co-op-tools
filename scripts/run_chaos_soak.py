# Purpose: Wave 5 ST-01 portable runner and strict JSON release gate
# Entry: py -3 -B scripts/run_chaos_soak.py --help
# Scope: .build/u4soak only, full run needs disposable interactive session
# Thread: main thread, job-scoped children
# Ownership: one fresh portable directory per invocation
# Failure: incomplete evidence never qualifies as a release pass
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import threading
import sys
import time
import traceback
import uuid

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT/'.build/u4soak'
sys.dont_write_bytecode = True
sys.path.insert(0,str(ROOT/'tests/stability_soak'))
sys.path.insert(0,str(ROOT/'scripts'))
import release_build
from package_release import model_index
import win
from win import require

PRODUCTS = dict(host='CoopTools.exe', guard='CoopTools_KeyGuard.exe',
                service='CoopTools_SearchService.exe', cli='coop-tools-cli.exe',
                viewer='CoopTools_PhotoViewer.exe', shell='CoopTools_GpuiShell.exe')
FILES = dict.fromkeys(PRODUCTS)
FILES['probe'] = OUT/'native/st01.exe'


def file_id(path):
    return dict(name=path.name,size=path.stat().st_size,sha256=hashlib.sha256(path.read_bytes()).hexdigest())


def candidate_files(candidate,baseline):
    import re
    candidate,baseline = Path(candidate).absolute(),Path(baseline).absolute()
    if candidate == ROOT/release_build.CANDIDATE:
        items = release_build.verify_pair(ROOT,candidate,baseline)
    else:
        # Historical manifest fixtures remain readable by the offline self-test.
        match = re.fullmatch(r'verification build ([0-9]+[a-zA-Z0-9_-]*)',candidate.name)
        require(match and candidate.parent==ROOT/'.build' and candidate.is_dir() and candidate.resolve()==candidate
                and baseline==ROOT/'.build/integrated'/('baseline-'+match[1]+'.json')
                and baseline.resolve()==baseline,'candidate and baseline must be matching workspace paths')
        items = json.loads(baseline.read_text(encoding='utf-8-sig'))
    require(type(items) is list and len(items)==6 and {r['name'] for r in items}==set(PRODUCTS.values()),
            'expected six distinct PE names')
    require({p.name for p in candidate.glob('*.exe')}==set(PRODUCTS.values()),'unexpected PE inventory')
    expected = {}
    for row in items:
        path = candidate/row['name']
        require(path.is_file() and path.resolve()==path and type(row['size']) is int and
                file_id(path)==dict(name=row['name'],size=row['size'],sha256=row['sha256'].lower()),
                'PE manifest mismatch '+row['name'])
        expected[row['name']] = dict(name=row['name'],size=row['size'],sha256=row['sha256'].lower())
    return candidate,expected


COUNTERS = ('private_ws_bytes','gdi','user','handles')
WARM_UI_MAX_BYTES = 70 * 1024**2
TRAY_MAX_BYTES = 15 * 1024**2
WS_GROWTH_LIMIT = 16 * 1024  # bytes per round, exclusive
DIAG_SWITCHES = ('COOP_CAPTURE_DIAG','COOP_GPUI_PANIC_TRACE','COOP_HOTKEY_DIAG','COOP_PICKER_DIAG')
TRAY_FILES = tuple(FILES)
PHASES = {
    'self-test': ('engine','offline'),
    'preflight': ('stage',),
    'tray': ('startup','tray','shutdown','monitor','audit'),
    'full': ('engine','offline','tray','device','startup','clipboard','port','pixels','home','auxiliary',
             'storm','pages','idle','shutdown','monitor','clipboard_cleanup','audit'),
}


def complete(data):
    expected = PHASES[data['mode']]
    return (data['errors']==[] and data['dumps']==[] and not data.get('phase_failures')
            and not data.get('pixel_cleanup_errors')
            and all(data['phases'].get(name)=='passed' and data['checks'].get(name)
                    and data['checks'][name] not in ('running','failed','not_run') for name in expected))


def sanitize_environment(environ):
    # Only the exact diagnostic switch names with the exact ASCII value '1'
    # survive isolation; every other COOP_/COOPTOOLS_ entry is removed.
    enabled = []
    for name in tuple(environ):
        if not name.startswith(('COOP_','COOPTOOLS_')):
            continue
        value = environ[name]
        if type(value) is str and name in DIAG_SWITCHES and value == '1':
            enabled.append(name)
        else:
            del environ[name]
    return sorted(enabled)


def session_name(name):
    require(name and name.startswith('CoopSoak-'),'use the dedicated desktop supervisor')
    expected = 'CoopSoak-{'+str(uuid.UUID(name[9:])).upper()+'}'
    require(name==expected,'invalid session identifier')
    return expected


def rows(root,name):
    with (root/(name+'.jsonl')).open(encoding='utf8') as f:
        for line in f:
            yield json.loads(line)


def audit_samples(root,monitor):
    peak = {name:dict.fromkeys(COUNTERS,0) for name in ('host','shell')}
    for r in rows(root,'resources_curve'):
        for name,values in peak.items():
            if name not in r:
                continue
            reading = r[name]
            require(isinstance(reading,dict) and reading.get('pid')==monitor['pids'][name],
                    'incorrect resource sample PID')
            for key in COUNTERS:
                value = reading.get(key)
                require(type(value) is int and value>=0,'invalid resource sample')
                values[key] = max(value,values[key])
    require(peak==monitor['sampled_peaks'] and all(v['private_ws_bytes']>0 for v in peak.values()),
            'unverified resource peaks')
    require(peak['shell']['private_ws_bytes'] <= WARM_UI_MAX_BYTES,
            'GPUI private working set exceeded 70 MiB')
    seen = set()
    for r in rows(root,'child_endpoints'):
        require(r['tcp_udp_v4_v6']==[] and r['pid'] in r['queried'],'missing child endpoint evidence')
        seen.add(r['exe'])
    require('host' in seen,'missing portable host verification')
    return seen


def tray_peak(samples,pid):
    require(len(samples)>=10 and samples[0]['elapsed_s']<.5 and samples[-1]['elapsed_s']>=10
            and all(0<b['elapsed_s']-a['elapsed_s']<1 for a,b in zip(samples,samples[1:])),
            'incomplete post-exit tray sample')
    for r in samples:
        require(r['pid']==pid and r['shell']['running'] is False and r['shell']['exit_code']==0
                and type(r['private_ws_bytes']) is int and 0<r['private_ws_bytes']<=TRAY_MAX_BYTES,
                'tray process or 15 MiB limit')
    return max(r['private_ws_bytes'] for r in samples)


def audit_tray(root,data):
    checks = data['checks']
    require(all(isinstance(checks.get(k),dict) for k in ('monitor','tray','shutdown')),
            'missing or failed tray, shutdown or monitor phase')
    monitor = checks['monitor']
    audit_samples(root,monitor)
    pids = monitor['pids']
    handles = checks['tray']['hwnd']
    require(checks['shutdown']==dict(host=0,shell=0) and checks['tray']['cycles']==20
            and data['startup']['ready'] and data['startup']['pipe_server_pid']==pids['host']
            and data['startup']['hwnd']==handles['host'],'tray process evidence')
    events = list(rows(root,'tray'))
    require(len(events)==20,'missing tray cycles')
    for i,r in enumerate(events,1):
        x,y,right,bottom = r['rect']
        require(r['i']==i*50 and 0<r['tray_callback_restore_ms']<1500 and right>x and bottom>y
                and r['pids']==pids and r['hwnd']==handles and r['foreground']==handles['shell'],
                'unverified tray activation')
    samples = list(rows(root,'endpoints'))
    require(len(samples)==monitor['endpoint_samples'] and any(r['pids']==pids for r in samples),
            'tray endpoint coverage')
    for r in samples:
        require(r['tcp_udp_v4_v6']==[] and r['pids'] in (pids,dict(host=pids['host']))
                and r['excluded_target'] is None and r['queried']==sorted(set(r['job'])|set(r['pids'].values())),
                'invalid tray endpoint sample')
    require(checks['tray']['ui_exit'] is True,'tray UI did not exit')
    cold = data['cold']
    frame = cold['frame']
    require(frame['source']=='composed-client' and frame['pid']==pids['shell']
            and frame['hwnd']==handles['shell'] and frame['visible'] and
            0<cold['ms']==(frame['frame_ns']-cold['start_ns'])/1e6<=600,'unverified or late cold frame')
    peak = tray_peak(list(rows(root,'tray_idle')),pids['host'])
    return dict(cycles=len(events),pids=pids,post_exit_peak_bytes=peak)


def verify_tray(run):
    root = OUT/(session_name(run.root.name)+'-tray')
    require(root.resolve()==root,'redirected tray evidence')
    data = json.loads((root/'result.json').read_text(encoding='utf8'))
    require(data['mode']=='tray' and data['status']=='passed' and data['release_pass'] is False
            and complete(data) and not any(root.rglob('*.dmp')),
            f'tray phase failed: {root}')
    require(data['files']=={name:run.data['files'][name] for name in TRAY_FILES},
            'tray and private binaries differ')
    require(data['baseline']==run.data['baseline'] and data['resources']==run.data['resources'],'tray and private resources differ')
    return dict(path=str(root),**audit_tray(root,data))


def slopes(curve):
    require(len(curve)==100 and [r['round'] for r in curve]==list(range(1,101)), 'incomplete curve')
    result = {}
    for name in ('host','shell'):
        require(len({r[name]['pid'] for r in curve}) == 1, 'changed PID')
        result[name] = {}
        for field in COUNTERS:
            y = [r[name][field] for r in curve]
            require(all(type(v) is int and v >= 0 for v in y), 'invalid counter')
            x = range(-79,80,2)
            result[name][field] = 2*sum(a*b for a,b in zip(x,y[20:]))/sum(a*a for a in x)
    return result


def steady(values):
    return all(values[name][key] < WS_GROWTH_LIMIT if key == 'private_ws_bytes'
               else values[name][key] <= 0
               for name in ('host','shell') for key in COUNTERS)


def cpu_percent(delta, seconds):
    require(seconds >= 10 and delta >= 0,'invalid idle sample')
    return delta / (100000 * seconds)


def save(path, data):
    tmp = path.with_suffix('.tmp')
    tmp.write_text(json.dumps(data,ensure_ascii=False,indent=2,allow_nan=False),encoding='utf8')
    tmp.replace(path)


def audit(run):
    from desktop import HOT, STORM, ROUTES, THEMES
    counts = {}
    storm = list(rows(run.root,'storm'))
    require(len(storm)==1000,'missing storm records')
    require(run.data['checks']['tray']==verify_tray(run),'unverified tray evidence')
    monitor = run.data['checks']['monitor']
    require({'viewer','cli','probe'}<=audit_samples(run.root,monitor),'missing child samples')
    for i,r in enumerate(storm):
        require(r['i']==i+1 and r['name']==STORM[i%len(STORM)] and r['ok'] is True
                and r['proof'] and 0<r['elapsed_ms']<1500,'failed/missing lifecycle')
        proof = r['proof']
        if r['name']=='Ctrl+K':
            require(isinstance(proof,list) and len(proof)==3 and min(proof[:2])>.90
                    and len(proof[2])==20,'missing palette proof')
        else:
            _,proc,cls,title = HOT[r['name']]
            require(isinstance(proof,dict) and proof['pid']==monitor['pids'][proc] and proof['hwnd']
                    and proof['target']==[cls,title] and 0<proof['open_ms']<=r['elapsed_ms'],
                    'missing owned window evidence')
    events = list(rows(run.root,'lifecycle'))
    require(len(events)==40,'missing module/burst evidence')
    for i in range(20):
        module,burst = events[2*i:2*i+2]
        require(module['i']==burst['i']==50*(i+1) and len(module['module']['disabled'])==6
                and module['module']['enabled_count']==6 and len(module['module']['saved'])==6
                and all(module['module']['restored'].values())
                and 0<burst['overlap_ms']<1500 and len(set(burst['windows'].values()))==2,
                'incomplete tray/module/burst cycle')
    cells = set()
    for r in rows(run.root,'pages'):
        cell = r['round'],r['theme'],r['language']
        require(cell not in cells and set(r['pages'])==set(ROUTES) and len(set(r['pages'].values()))==7 and r['markers'] and r['sidebar'],
                'invalid page cell')
        cells.add(cell)
    require(cells=={(i,t,l) for i in range(1,101) for t in THEMES for l in ('en','zh')},
            'missing page cells')
    curve = list(rows(run.root,'curve'))
    rates = slopes(curve)
    require(all(row[name]['pid']==pid for row in curve for name,pid in monitor['pids'].items()),
            'curve PID not monitored')
    require(steady(rates) and rates==run.data['slope_per_round_21_100'],'unverified curve')
    for r in rows(run.root,'endpoints'):
        require(r['tcp_udp_v4_v6']==[],'endpoint evidence missing or nonzero')
        target = r['excluded_target']
        require(target is None or target==run.data['checks']['port']['target'],'unrecognized exclusion')
        require(r['queried']==sorted((set(r['job'])-{target})|set(r['pids'].values())),
                'missing job child endpoint coverage')
        for name,pid in r['pids'].items():
            require(pid==monitor['pids'][name],'unknown monitored PID')
            counts[name] = counts.get(name,0)+1
    require(counts['host']==monitor['endpoint_samples'] and counts['shell']>=2,'endpoint coverage')
    require(len(cells)==800 and run.data['checks']['pages']['cells']==800 and
            run.data['checks']['pages']['pages']==5600,'incomplete page coverage')
    audit_interactions(run,storm,monitor)
    return dict(hotkeys=len(storm),page_cells=len(cells),endpoint_counts=counts)


def audit_interactions(run,storm,monitor):
    import frames
    import picker_present as pp
    from desktop import HOT,POOL
    checks = run.data['checks']
    warm = run.data['prewarm']
    pool = warm['hwnd']
    shell = monitor['pids']['shell']
    require(warm['pid']==shell and warm['created_100ns']==monitor['created_100ns']
            and 0<monitor['created_100ns']['host']<=monitor['created_100ns']['shell']
            and 0<warm['sample']['private_ws_bytes']<=WARM_UI_MAX_BYTES
            and set(pool)==set(POOL) and len(set(pool.values()))==4 and checks['home']['hidden_reuse']
            and checks['home']['hwnd']==pool['home'],'unverified prewarm or home reuse')
    require(checks['shutdown']==dict(host=0,shell=0),'missing shutdown status')
    confirmations = checks['port']
    require(confirmations['target'] not in monitor['pids'].values() and confirmations['created_100ns']>0
            and confirmations['confirmation']['frame_ns'] and confirmations['exit']==1
            and confirmations['after']==[],'missing process confirmation')
    observations = list(rows(run.root,'input_guard'))
    require(len(observations)==1 and observations[0]['stopped'] and not observations[0]['error'],
            'input guard failed')
    sends = {}
    last = run.data['private_input_tick']
    for item in rows(run.root,'injections'):
        require(item['before_tick']==last and item['marker'] not in sends and item['marker'] and not item['error']
                and item['sent']==item['expected']==item['observed']>0 and item['tick']==item['after_tick'],
                'incomplete tagged input')
        sends[item['marker']] = item
        last = item['after_tick']
    require(last==observations[0]['last_tick'],'input clock discontinuity')
    toasts = list(rows(run.root,'toast'))
    require([r['dim'] for r in toasts]==[0,40] and all(r['toast']['pid']==monitor['pids']['host']
            and r['toast']['hwnd']!=r['picker'] and r['toast']['frame_ns'] for r in toasts),
            'unverified colour feedback')
    aux = checks['auxiliary']
    result = aux['Alt+Space']['result']
    require(result['query']=='u4needle' and result['rows']==3 and result['frame']['hwnd']==pool['Alt+Space']
            and result['frame']['pid']==shell and result['ms']>0,'search result missing')
    hot = list(rows(run.root,'hot'))
    require(len(hot)==1004 and frames.summarize(hot)==run.data['hot_summary'],'missing warm timing')
    actions = [(-1,'Alt+X',aux['Alt+X']),(-2,'Alt+Space',aux['Alt+Space'])]
    actions.extend((r['i'],r['name'],r) for r in storm)
    for row,i in zip(hot[:2],(0,-3)):
        require(row['name']=='home' and row['i']==i and row['frame'].get('affinity')==0,
                'missing or protected warm home request')
        frames.audit_frame(row,row['start_ns'],shell,pool['home'])
    submissions = []
    used = set()
    previous = hot[1]['frame']['frame_ns']
    for row,(i,name,action) in zip(hot[2:],actions):
        trace = action['inputs'][0]
        sent = sends[trace['marker']]
        require((row['i'],row['name'])==(i,name) and trace['chords']==[HOT[name][0]]
                and trace['marker'] not in used and trace['qpc_ns']>previous
                and sent['pid']==shell and sent['hwnd']==pool['home']
                and all(sent[k]==trace[k] for k in ('qpc_ns','sent','observed','expected','tick')),
                'hotkey input mismatch')
        used.add(trace['marker'])
        pid = monitor['pids'][HOT[name][1]]
        w = pool['home'] if name=='Ctrl+K' else (action['hwnd'] if i<0 else action['proof']['hwnd'])
        require(pool.get(name,w)==w,'replaced warm handle')
        if name==pp.KEY:
            require(trace['foreground']==pool['home'] and trace['held']==[] and len(action['inputs'])==1
                    and sent['keyboard']==sent['expected']==8 and sent['mouse']==0
                    and sent['clock_matched'] is True,'unverified picker gesture')
            frames.audit_frame(row,trace['qpc_ns'],pid,w,born=monitor['created_100ns']['host'],
                               generation=len(submissions)+1,target=action['proof'].get('fixture'))
            submissions.append(row['frame']['submission'])
        else:
            require(row['frame'].get('affinity')==0,'unknown hotkey frame protection')
            frames.audit_frame(row,trace['qpc_ns'],pid,w)
        previous = row['frame']['frame_ns']
    require(submissions and pp.summary(submissions)==run.data.get('picker_submissions'),
            'missing or inconsistent picker submission statistics')


class Run:
    def __init__(self, mode,session=None):
        require(OUT.resolve()==OUT,'redirected build directory')
        self.root = OUT/(session_name(session)+('-tray' if mode=='tray' else '') if session
                         else time.strftime('%Y%m%d-%H%M%S')+'-'+uuid.uuid4().hex[:10])
        self.root.mkdir(parents=True)
        (self.root/'portable.flag').write_text('1',encoding='ascii')
        data = self.root/'data'
        data.mkdir()
        for flag in ('pure_offline.flag','search-fixture.flag'):
            (data/flag).write_text('1',encoding='ascii')
        fixtures = data/'search-fixtures'
        fixtures.mkdir()
        for tag in ('846271','319572','667291'):
            (fixtures/f'u4needle-{tag}.txt').write_text('fixture '+tag,encoding='ascii')
        self.path = self.root/'result.json'
        phases = dict.fromkeys(PHASES.get(mode,()),'not_run')
        self.data = dict(mode=mode,release_pass=False,status='incomplete',errors=[],files={},checks=phases.copy(),
                         phases=phases)
        self.action = None
        self.exe = {}
        self.target_lock = threading.Lock()
        self.target = None
        self.on_failure = None
        self.flush()

    def flush(self):
        save(self.path,self.data)

    def stage(self, names):
        candidate,expected = candidate_files(self.candidate,self.baseline)
        self.data['baseline'] = file_id(Path(self.baseline))
        self.data['candidate'] = str(candidate)
        missing = []
        for key in names:
            src = candidate/PRODUCTS[key] if key in PRODUCTS else FILES[key]
            if not src.is_file() or src.resolve()!=src:
                missing.append(str(src))
                continue
            dest = self.root/src.name
            shutil.copyfile(src,dest)
            with dest.open('rb') as f:
                require(f.read(2)==b'MZ',str(src))
            self.exe[key] = dest
            identity = file_id(dest)
            require(key=='probe' or identity==expected[src.name],'copied PE mismatch '+src.name)
            self.data['files'][key] = dict(source=str(src),**identity)
        require(not missing,'missing/redirected: '+', '.join(missing))
        manifest = {}
        model_root = next((candidate/name for name in ('models','ocr-models')
                           if (candidate/name).is_dir()),ROOT/'.build/ocr-models')
        for base,target in [(candidate/'assets','assets'),(candidate/'resources/i18n','resources/i18n'),
                            (model_root,'models')]:
            require(base.is_dir() and base.resolve()==base,'missing/redirected '+str(base))
            for src in sorted(base.rglob('*')):
                require(src.resolve()==src,'redirected resource '+str(src))
                dest = self.root/target/src.relative_to(base)
                if src.is_dir():
                    dest.mkdir(parents=True,exist_ok=True)
                    continue
                if target=='models' and src.suffix!='.onnx':
                    continue
                dest.parent.mkdir(parents=True,exist_ok=True)
                shutil.copyfile(src,dest)
                manifest[dest.relative_to(self.root).as_posix()] = hashlib.sha256(dest.read_bytes()).hexdigest()
        for key in ('color_picker','file_search','ocr','snip'):
            require(f'assets/illustrations/{key}.svg' in manifest,'missing illustration '+key)
        require('assets/icons/tool-map.json' in manifest and 'resources/i18n/languages.manifest.json' in manifest
                and all(f'resources/i18n/locales/{k}.json' in manifest for k in ('en','zh'))
                and len(list((self.root/'resources/i18n/locales').glob('*.json')))>=16,'incomplete UI resources')
        models = {name:digest.lower() for digest,name in
                  (line.split() for line in model_index(ROOT).read_text(encoding='utf-8-sig').splitlines())}
        require(len(models)==8 and len(list((self.root/'models').rglob('*.onnx')))==8 and all(manifest.get('models/'+name)==digest for name,digest in models.items()),
                'missing or changed OCR models')
        save(self.root/'resources.json',manifest)
        self.data['resources'] = dict(files=len(manifest),
            sha256=hashlib.sha256((self.root/'resources.json').read_bytes()).hexdigest())

    def call(self, key, *args, code=0):
        with subprocess.Popen([self.exe[key],*args],cwd=self.root,stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE,creationflags=subprocess.CREATE_NO_WINDOW) as p:
            end = time.monotonic()+15
            try:
                born = win.verify_child(int(p._handle),p.pid)
                while True:
                    queried = (win.job_pids()-{os.getpid()})|{p.pid}
                    ports = win.endpoints(queried)
                    self.record('child_endpoints',exe=key,pid=p.pid,queried=sorted(queried),tcp_udp_v4_v6=ports)
                    require(not ports,'child listener detected')
                    try:
                        stdout,stderr = p.communicate(timeout=.20)
                        break
                    except subprocess.TimeoutExpired:
                        if time.monotonic()>=end:
                            raise
            except BaseException:
                p.kill()
                p.communicate()
                raise
        log = f'{key}-{p.pid}.stderr.log'
        (self.root/log).write_bytes(stderr)
        self.record('commands',exe=key,pid=p.pid,created_100ns=born,exit_code=p.returncode,stderr=log)
        require(p.returncode==code,f'{key} exit {p.returncode} expected {code}: {stderr[:160]!r}')
        return stdout

    def record(self, category, **fields):
        value = dict(time_ns=time.time_ns(),**fields)
        with (self.root/(category+'.jsonl')).open('a',encoding='utf8') as f:
            f.write(json.dumps(value,ensure_ascii=False,allow_nan=False)+'\n')

    def mark(self,phase,**fields):
        self.action = dict(phase=phase,start_ns=time.time_ns(),**fields)
        self.record('actions',**self.action)

    def failure(self,name,error):
        detail = dict(phase=name,action=self.action,error=f'{type(error).__name__} {error}',
                      traceback=traceback.format_exc())
        if self.on_failure:
            try:
                detail['processes'] = self.on_failure(name)
            except Exception as diagnostic:
                detail['snapshot_error'] = repr(diagnostic)
        message = detail['error']
        for proc,state in detail.get('processes',{}).items():
            if not state['running'] and state['exit_hex'] not in message:
                message += f"; {proc} PID {state['pid']} exited {state['exit_hex']}"
        self.data['errors'].append(f'{name}: {message}')
        self.data.setdefault('first_failure',detail)
        self.data.setdefault('phase_failures',{}).setdefault(name,[]).append(
            {key:value for key,value in detail.items() if key!='traceback'})
        self.record('failures',**detail)

    def phase(self, name, fn):
        self.action = None
        self.data['phases'][name] = 'running'
        self.data['checks'][name] = 'running'
        self.flush()
        try:
            result = fn()
            if name in self.data.get('phase_failures',{}):
                self.data['checks'][name] = 'failed'
                self.data['phases'][name] = 'failed'
                return None
            require(result,'no evidence')
            self.data['checks'][name] = result
            self.data['phases'][name] = 'passed'
        except BaseException as e:
            self.data['checks'][name] = 'failed'
            self.data['phases'][name] = 'failed'
            self.failure(name,e)
            if not isinstance(e,Exception):
                raise
            return None
        finally:
            self.flush()
        return result

    def offline(self):
        guard = json.loads(self.call('probe','guard'))
        require(guard['protected_names']==9 and all(guard.values()) and guard['shared']==win.WS_SHARED
                and guard['shared_ex']==0x8000,'guard or PSAPI shared bit mismatch')
        decoded = {}
        for suffix,blob in [('png',b'\x89PNG\r\n\x1a\n\0\0\0\rIHDR'),
                            ('jpg',b'\xff\xd8\xff\xe0\0\x10JFIF\0')]:
            path = self.root/('cut.'+suffix)
            path.write_bytes(blob)
            result = json.loads(self.call('viewer','--probe-decode',path,code=2))
            require(result['ok'] is False and result['frames']==0 and
                    result['errorCode'] in (3,5,6,8,9,14),f'unexpected decode: {result}')
            decoded[suffix] = result
        blocked = self.root/'exclusive.png'
        blocked.write_bytes(b'test')
        handle = win.api(win.K,'CreateFileW',win.P,win.W,win.D,win.D,win.P,win.D,win.D,win.P)(
            str(blocked),0x80000000,0,None,3,0,None)
        require(handle != win.P(-1).value,'cannot establish share denial')
        try:
            for name,path in [('share_denied',blocked),('long_component',self.root/('a'*1024+'.png'))]:
                result = json.loads(self.call('viewer','--probe-decode',path,code=2))
                require(result['ok'] is False and result['errorCode']==2, f'{name}: {result}')
                decoded[name] = result
        finally:
            win.close(handle)
        denied = self.root/'denied.png'
        win.deny_read_fixture(denied)
        try:
            result = json.loads(self.call('viewer','--probe-decode',denied,code=2))
            require(result['ok'] is False and result['errorCode']==2,'access denied not handled')
            decoded['access_denied'] = dict(win32=5,**result)
        finally:
            denied.unlink()
        pack = self.root/'invalid.ctpack'
        pack.write_bytes(b'{"format":"ctpack","payload":[')
        result = json.loads(self.call('cli','pack','inspect','--offline','--json','--in',pack,
                                      '--data-dir',self.root/'data','--config',self.root/'data/config.json',code=5))
        require(result['ok'] is False and result['errorCode']=='invalid_backup_json',str(result))
        return dict(guard=guard,viewer=decoded,pack=result)


def self_test():
    import desktop
    rows = [dict(round=i,**{name:dict(pid=pid,**dict.fromkeys(COUNTERS,8))
                            for name,pid in [('host',1),('shell',2)]}) for i in range(1,101)]
    rows[0]['host']['handles']=9999
    require(steady(slopes(rows)),'warm-up exclusion')
    rows[-1]['shell']['user']+=1
    require(not steady(slopes(rows)),'positive slope escaped')
    for curve in ([],rows[:-1],rows[::-1]):
        try:
            slopes(curve)
        except RuntimeError:
            continue
        raise RuntimeError('accepted incomplete curve')
    require(cpu_percent(100000,10)==.1,'cpu units')
    own = win.sample(-1)
    require(own['private_ws_bytes']>0 and own['handles']>0,'invalid process metrics')
    require(os.getpid() in win.job_pids(),'runner is outside job')
    require(win.endpoints({os.getpid()})==[],'self-test listener')
    return dict(negative_tests=True,desktop_imported=bool(desktop),live_desktop=False,
                runner_counters=own,runner_endpoints=[])


def main():
    global OUT
    parser = argparse.ArgumentParser(description='ST-01 Windows x64; output under .build/u4soak/<run>/result.json')
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--preflight',action='store_true',help='validate and stage only, never launch a product')
    group.add_argument('--self-test',action='store_true',help='offline checks and portable decoder/pack/guard probes')
    group.add_argument('--run',action='store_true',help='entire release gate, uses desktop, clipboard and loopback target')
    group.add_argument('--tray-stage',action='store_true',help=argparse.SUPPRESS)
    parser.add_argument('--candidate',type=Path,default=os.getenv('U4_SOAK_CANDIDATE'))
    parser.add_argument('--baseline',type=Path,default=os.getenv('U4_SOAK_BASELINE'))
    parser.add_argument('--session',type=session_name,help=argparse.SUPPRESS)
    parser.add_argument('--test-build',type=Path,help=argparse.SUPPRESS)
    parser.add_argument('--isolated-desktop',action='store_true',help='confirm dedicated disposable user session, empty clipboard, no other apps')
    args = parser.parse_args()
    if not args.candidate or not args.baseline:
        parser.error('supply --candidate and --baseline')
    if not args.self_test and args.candidate.absolute() != ROOT/release_build.CANDIDATE:
        parser.error('use bin/release for live runs and preflight')
    if (args.run or args.tray_stage) != bool(args.session):
        parser.error('use scripts/run_isolated_soak.ps1 -Run for live tests')
    if args.test_build:
        build = args.test_build.resolve()
        require(args.self_test and OUT in build.parents and (build/'portable.flag').is_file(),
                'invalid self-test build')
        OUT = build
        FILES['probe'] = build/'st01.exe'
    mode = 'full' if args.run else 'tray' if args.tray_stage else 'preflight' if args.preflight else 'self-test'
    run = Run(mode,args.session)
    run.candidate,run.baseline = args.candidate,args.baseline
    print(run.path,flush=True)
    try:
        require(not args.run or args.isolated_desktop,'requires --isolated-desktop')
        if args.run:
            win.private_desktop = args.session
            win.private_input()
            from input_guard import last_input
            run.data['private_input_tick'] = last_input()
        for key in ('U4_SOAK_CANDIDATE','U4_SOAK_BASELINE'):
            os.environ.pop(key,None)
        run.data['diag_switches'] = sanitize_environment(os.environ)
        run.flush()
        os.environ.update(TEMP=str(run.root),TMP=str(run.root),CARGO_TARGET_DIR=str(ROOT/'.cargo_target'),
                          USERPROFILE=str(run.root),HOME=str(run.root),COOP_PORTABLE_DIR=str(run.root),
                          COOP_SEARCH_PIPE=rf'\\.\pipe\CoopTools.ST01.{run.root.name}',
                          APPDATA=str(run.root/'data'),LOCALAPPDATA=str(run.root/'data'))
        if args.preflight:
            def staged():
                run.stage(PRODUCTS)
                return dict(products=len(PRODUCTS),resources=run.data['resources'])
            run.phase('stage',staged)
        else:
            win.isolate()
        if args.tray_stage:
            from desktop import exercise_tray
            run.stage(TRAY_FILES)
            exercise_tray(run)
            if not run.data['errors']:
                run.phase('audit',lambda:audit_tray(run.root,run.data))
        elif not args.preflight:
            run.stage(FILES)
            run.phase('engine',self_test)
            run.phase('offline',run.offline)
        if args.run:
            from desktop import exercise
            run.phase('tray',lambda:verify_tray(run))
            exercise(run,slopes,steady,cpu_percent)
            if not run.data['errors']:
                run.phase('audit',lambda:audit(run))
    except BaseException as e:
        run.failure('main',e)
    dumps = [str(p.relative_to(run.root)) for p in run.root.rglob('*.dmp')]
    run.data['dumps'] = dumps
    ok = complete(run.data)
    run.data.update(status='passed' if ok else 'failed',release_pass=ok and args.run)
    run.flush()
    print(json.dumps(dict(status=run.data['status'],release_pass=run.data['release_pass'],errors=run.data['errors'])))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
