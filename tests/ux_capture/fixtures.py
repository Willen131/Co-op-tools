# Purpose: verify and stage six immutable PEs and synthetic UX inputs
# Entry: prepare / validate
# Scope: bin/release and matching integrated baseline
# Thread: serial before any desktop switch
# Ownership: new portable roots, no candidate data copied
# Failure: reject links, mismatched inventory or missing models
import sys

sys.dont_write_bytecode = True

import hashlib
import json
import math
from pathlib import Path
import shutil
import stat

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from win import require

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/'scripts'))
import release_build
from package_release import model_index
BUILD = ROOT/'.build'
THEMES = ('clay-light','clay-dark','blue-light','blue-dark')
HOST, SHELL = 'CoopTools.exe', 'CoopTools_GpuiShell.exe'
FILES = {HOST, SHELL, 'coop-tools-cli.exe', 'CoopTools_KeyGuard.exe',
         'CoopTools_PhotoViewer.exe', 'CoopTools_SearchService.exe'}
SCENES = ('home','search-empty','search-results','ocr-loading','ocr-text','ocr-empty',
          'clipboard','recorder','f3','f3-toolbar','f1','f1-hover','f1-secondary','picker','toast')
# Review-only captures run in their own single-theme session. Keep the
# measured four-theme WU02 latency matrix and release verdict independent.
REVIEW_SCENES = ('home','recorder','f3','f3-toolbar','f1','f1-hover','f1-secondary','picker',
                 'toast','scroll','keycast','region','inspector','lock','confirm','ribbon','snap')
GOALS = {'home':600, 'f1':16, 'picker':16, 'ocr-loading':20, 'search-empty':25,
         'search-results':10, 'clipboard':30, 'recorder':30, 'f3':25}


def safe(path):
    require(path.is_relative_to(ROOT), 'outside workspace')
    for part in reversed((path,*path.parents)):
        if part.is_relative_to(ROOT):
            require(not part.lstat().st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT, 'link: '+str(part))
    return path


def digest(path):
    with safe(path).open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()


def inputs(candidate,baseline):
    src, manifest = Path(candidate).absolute(), Path(baseline).absolute()
    rows = release_build.verify_pair(ROOT,src,manifest)
    validate(src,rows)
    return src, rows


def validate(src,rows):
    require(len(rows)==6 and {r['name'] for r in rows}==FILES,'baseline must name exactly six PEs')
    require({p.name for p in safe(src).glob('*.exe')}==FILES,'candidate PE inventory')
    for row in rows:
        p = safe(src/row['name'])
        require(p.stat().st_size==row['size'] and digest(p)==row['sha256'].lower(), 'PE mismatch '+p.name)


def fixture(kind):
    img = Image.new('RGB',(960,480),'white')
    if kind=='blank':
        return img
    draw = ImageDraw.Draw(img)
    font = ImageFont.load_default(size=46)
    for i,row in enumerate([('MODEL','UNITS','PRICE'),('ALPHA','238','1200'),('DELTA','135','850'),
                           ('OMEGA','729','4600')]):
        for j,word in enumerate(row):
            x,y = 24+j*304,24+i*108
            draw.rectangle((x,y,x+304,y+108),outline='#436489',width=2)
            draw.text((x+25,y+25),word,font=font,fill='#142335')
    return img


def pattern(width,height,shift):
    img = Image.new('RGB',(width,height))
    d = ImageDraw.Draw(img)
    colors = ['#2385c1','#eeb359','#368f79','#af475d','#ecece6','#343a54']
    for n,x in enumerate(range(0,width,80)):
        d.rectangle((x,0,x+79,height),fill=colors[(n+shift)%len(colors)])
    img.paste(fixture('table').resize((width//2,width//4)), (width//4,height//6))
    d.rectangle((32,32,200,200), fill='#2385c1')
    return img


def prepare(src,rows,out,theme):
    root = out/theme/'portable'
    data = root/'data'
    search = data/'search-fixtures'
    search.mkdir(parents=True)
    for name in sorted(FILES):
        shutil.copyfile(safe(src/name),root/name)
    validate(root,rows)
    for sub in ('assets','resources/i18n'):
        def guard(folder, names):
            for name in names:
                safe(Path(folder)/name)
            return []
        shutil.copytree(safe(src/sub),root/sub,ignore=guard)
    models = next((safe(src/sub) for sub in ('models','ocr-models') if (src/sub).is_dir()),BUILD/'ocr-models')
    expected = {name:sha.lower() for sha,name in (line.split() for line in
                model_index(ROOT).read_text(encoding='utf-8-sig').splitlines())}
    require(len(expected)==8 and {p.name for p in safe(models).glob('*.onnx')}==set(expected),
            'eight OCR models required')
    (root/'models').mkdir()
    for p in models.glob('*.onnx'):
        shutil.copyfile(safe(p),root/'models'/p.name)
        require(expected[p.name]==digest(root/'models'/p.name),'model copy mismatch')
    for flag in (root/'portable.flag',data/'pure_offline.flag',data/'search-fixture.flag'):
        flag.write_bytes(b'1')
    palette,appearance = theme.split('-')
    (data/'settings.json').write_text(json.dumps(dict(palette=palette,appearance=appearance,
                                                     language='zh',pure_offline=True)),encoding='utf8')
    (data/'appearance.txt').write_text(f'{palette} {appearance} zh\n',encoding='ascii')
    (data/'hotkeys.ini').write_text('[color_picker]\nmods=7\nkey=67\n',encoding='ascii')
    for i in range(8):
        (search/f'wuxsample-{i:02}-ALPHA.txt').write_text(f'ALPHA item {i}',encoding='ascii')
    for kind in ('table','blank'):
        fixture(kind).save(data/(kind+'.png'))
    return root


def usable(frame,base):
    # Require new strokes in both directions, spread across several scan
    # lines. A frame, solid panel, divider or retained wallpaper cannot pass.
    if frame.shape!=base.shape or min(frame.shape[:2])<16:
        return False
    step = max(1,min(frame.shape[:2])//450)
    a,b = (p[5:-5:step,5:-5:step,:3].astype(np.int16).sum(axis=2,dtype=np.int16)//3
           for p in (frame,base))
    changed = abs(a-b)>12
    def strokes(a,b,changed):
        edge = (abs(np.diff(a))>28) & (abs(np.diff(b))<=28)
        edge &= changed[:,:-1] | changed[:,1:]
        # Reject long, straight panel outlines even if several are nested.
        interior = edge[2:-2] & ~(edge[:-4] & edge[4:])
        return np.count_nonzero(interior)>=24 and np.count_nonzero(interior.sum(axis=1)>=3)>=5
    return bool(changed.sum()>60 and strokes(a,b,changed) and strokes(a.T,b.T,changed.T))


def scene_content(scene,frame,base,dpi,accent=None):
    if frame.shape!=base.shape or not dpi:
        return False
    h,w = frame.shape[:2]
    scale = dpi/96
    if scene=='f1':
        # Hud.cpp dims the synthetic bitmap with 46% #111111.
        fg,bg = (p[::8,::8,:3].astype(np.int16) for p in (frame,base))
        if bg.std()<=20:
            return False
        if np.mean(np.all(abs(fg-(bg*.54+17*.46))<6,axis=2))>.70:
            return True
        # Automatic window selection can fill the complete synthetic desktop.
        # A stale desktop or an outline alone must not count as a lens frame.
        if accent is None or min(w,h)<400:
            return False
        bgr = np.array([accent&255,(accent>>8)&255,(accent>>16)&255])
        edges = (frame[0],frame[-1],frame[:,0],frame[:,-1])
        if any(np.mean(np.all(abs(edge[:,:3]-bgr)<5,axis=1))<.95 for edge in edges):
            return False
        changed = np.any(abs(fg-bg)>12,axis=2)
        lens = changed & np.all(abs(fg-[32,34,35])<=12,axis=2)
        # Ignore isolated dark digits in the selection's size label.
        xs = np.flatnonzero(lens.sum(axis=0)>=5*scale)
        ys = np.flatnonzero(lens.sum(axis=1)>=7*scale)
        if not xs.size or not ys.size or lens.sum()<140*scale*scale or changed.mean()>.15:
            return False
        width,height = (np.ptp(xs)+1)*8,(np.ptp(ys)+1)*8
        return bool(abs(width-212*scale)<=18 and abs(height-174*scale)<=18)
    if scene=='search-results':
        top,row = round(88*scale),round(52*scale)
        return h>=top+3*row and all(usable(frame[y:y+row],base[y:y+row])
                                     for y in range(top,top+3*row,row))
    if scene=='search-empty':
        return usable(frame[:round(58*scale),:w*2//3],base[:round(58*scale),:w*2//3])
    if scene=='home':
        return usable(frame[round(48*scale):,round(230*scale):],
                      base[round(48*scale):,round(230*scale):])
    if scene in ('ocr-loading','ocr-text','ocr-empty'):
        # Ignore header, footer and the static left-hand source preview.
        roi = (slice(round(70*scale),-round(38*scale)),slice(w//2,None))
        return usable(frame[roi],base[roi])
    return usable(frame,base)


def summarize(samples):
    result = {}
    for name,goal in GOALS.items():
        rows = [s for s in samples if s['scene']==name]
        values = sorted(s['ms'] for s in rows if s.get('ms') is not None)
        d = dict(measured=len(values),unmeasured=len(THEMES)-len(values),
                 timeout=sum(s.get('timeout',False) for s in rows),
                 goal_ms=goal,goal_met=None,limit_ms=600 if name=='home' else 35,limit_met=None)
        if values:
            d.update(p50=values[math.ceil(len(values)*.5)-1],p95=values[math.ceil(len(values)*.95)-1],
                     maximum=max(values))
            if len(values)==len(THEMES):
                d.update(goal_met=max(values)<goal if name!='home' else max(values)<=goal,
                         limit_met=max(values)<=d['limit_ms'])
        result[name]=d
    return result
