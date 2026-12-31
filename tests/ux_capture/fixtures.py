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
CAPTURE_PROTOCOL = 'dual-cold-home-verifier-v3'
COLD_STAGE, WARM_STAGE = 'portable-cold', 'portable'
COLD_ARTIFACTS = 'cold-home'
BRIDGE_PATH = '.build/wu02/native/coop_physical_verifier.exe'
FILES = {HOST, SHELL, 'coop-tools-cli.exe', 'CoopTools_KeyGuard.exe',
         'CoopTools_PhotoViewer.exe', 'CoopTools_SearchService.exe'}
SCENES = ('home','search-empty','search-results','ocr-loading','ocr-text','ocr-empty',
          'clipboard','recorder','f3','f3-toolbar','f1','f1-hover','f1-secondary','region','picker','toast')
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


def prepare(src,rows,out,theme,stage=WARM_STAGE):
    require(stage in (COLD_STAGE,WARM_STAGE),'unexpected fixture stage')
    root = out/theme/stage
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


def _gray_roi(p,step):
    v = p[5:-5:step,5:-5:step,:3]
    if v.dtype == np.uint8 and v.shape[2] == 3:
        # Exact signed 16-bit sum (0..765) and floor division; avoid the
        # temporary 3-channel cast and general axis reduction on BGRA frames.
        g = np.add(v[...,0],v[...,1],dtype=np.int16)
        g += v[...,2]
        g //= 3
        return g
    return v.astype(np.int16).sum(axis=2,dtype=np.int16)//3


def usable(frame,base):
    # Require new strokes in both directions, spread across several scan
    # lines. A frame, solid panel, divider or retained wallpaper cannot pass.
    if frame.shape!=base.shape or min(frame.shape[:2])<16:
        return False
    step = max(1,min(frame.shape[:2])//450)
    a,b = (_gray_roi(p,step) for p in (frame,base))
    changed = abs(a-b)>12
    def strokes(a,b,changed):
        edge = (abs(np.diff(a))>28) & (abs(np.diff(b))<=28)
        edge &= changed[:,:-1] | changed[:,1:]
        # Reject long, straight panel outlines even if several are nested.
        interior = edge[2:-2] & ~(edge[:-4] & edge[4:])
        return np.count_nonzero(interior)>=24 and np.count_nonzero(interior.sum(axis=1)>=3)>=5
    return bool(changed.sum()>60 and strokes(a,b,changed) and strokes(a.T,b.T,changed.T))


def region_content(frame,base,dpi,accent):
    # Desktop::drawPicker renders 36% #151412 outside the deterministic drag
    # rectangle, leaves its interior transparent, and draws a themed stroke.
    # Check the actual composed image, not just changed pixels or its filename.
    if frame.shape!=base.shape or frame.ndim!=3 or frame.shape[2]<3 or not dpi or accent is None:
        return False
    h,w = frame.shape[:2]
    if w<1120 or h<740 or not 48<=dpi<=768:
        return False
    x,y,r,b = w//4,h//4,3*w//4,3*h//5
    scale = dpi/96
    margin = max(8,math.ceil(8*scale))
    step = max(1,min(w,h)//240)
    ys,xs = np.mgrid[0:h:step,0:w:step]
    fg = frame[::step,::step,:3].astype(np.float32)
    bg = base[::step,::step,:3].astype(np.float32)
    dim = bg*.64+np.array([18,20,21])*.36
    inside = (xs>x+margin)&(xs<r-margin)&(ys>y+margin)&(ys<b-margin)
    outside = (xs<x-margin)|(xs>r+margin)|(ys<y-margin)|(ys>b+margin)
    # The dimensions badge and the controller's small focus anchor lie outside
    # the region and are not part of the dimmed background proof.
    outside &= ~((xs>=x-margin)&(xs<x+math.ceil(118*scale)+margin)&
                 (ys>=y-math.ceil(34*scale)-margin)&(ys<=y+margin))
    outside &= ~((xs>=w-56)&(ys>=h-56))
    if (not np.any(inside) or not np.any(outside) or bg.std()<20
            or np.mean(np.max(abs(fg[inside]-bg[inside]),axis=1)<=7)<.95
            or np.mean(np.max(abs(fg[outside]-dim[outside]),axis=1)<=7)<.92):
        return False
    rgb = np.array([accent&255,(accent>>8)&255,accent>>16],dtype=np.float32)
    radius = max(2,math.ceil(2*scale))
    offsets = np.arange(-radius,radius+1)
    stride = max(1,math.ceil(6*scale))
    def stroke(yy,xx):
        ink = frame[yy,xx,:3].astype(np.float32)
        back = base[yy,xx,:3].astype(np.float32)
        shade = back*.64+np.array([18,20,21])*.36
        changed = (np.max(abs(ink-back),axis=2)>12)&(np.max(abs(ink-shade),axis=2)>12)
        hit = np.zeros(changed.shape,dtype=bool)
        # Direct2D's 1.5-DIP outline can be antialiased with either original
        # or dimmed pixels at the clip boundary. Permit only that accent mix.
        for under in (back,shade):
            for alpha in (.55,.65,.75,.85,.95,1.):
                hit |= np.max(abs(ink-(rgb*alpha+under*(1-alpha))),axis=2)<=12
        return bool(np.mean(np.any(hit&changed,axis=0))>=.60)
    horizontal = np.arange(x+margin,r-margin,stride)[None,:]
    vertical = np.arange(y+margin,b-margin,stride)[None,:]
    return all(stroke(edge+offsets[:,None],horizontal) for edge in (y,b)) and all(
        stroke(vertical,edge+offsets[:,None]) for edge in (x,r))



def _lens_zoom(frame,base,scale,x,y,cx,cy):
    # The opaque zoom bitmap must cover each quadrant inside the 110-DIP
    # sample, rather than just the accent crosshair on the translucent card.
    h,w = frame.shape[:2]
    dark = np.array([32,34,35],dtype=np.int16)*24
    for l,t,r,b in ((65,24,92,48),(120,24,147,48),(65,80,92,104),(120,80,147,104)):
        l,t,r,b = round(x+l*scale),round(y+t*scale),round(x+r*scale),round(y+b*scale)
        if not (0<=l<r<=w and 0<=t<b<=h):
            return False
        a,z = (v[t:b,l:r,:3].astype(np.int16) for v in (frame,base))
        # Expected plate = .96 * #232220 + .04 * frozen destination pixel.
        if np.mean(np.max(abs(25*a-z-dark),axis=2)>20*25)<2/3:
            return False

    # Invert Hud::drawLens's placement for the possible source points, with
    # only the card rasterization/8-px sampling uncertainty. Clamping the
    # source texels at the screen edge matches Hud's nearest-neighbour blit.
    def candidates(origin,span,limit):
        pos = np.arange(limit)
        gap,span = 20*scale,span*scale
        placed = np.where(pos+gap+span<=limit,pos+gap,pos-gap-span)
        return pos[abs(np.clip(placed,0,max(0,limit-span))-origin)<=8+math.ceil(2*scale)]

    px,py = candidates(x,212,w),candidates(y,192,h)
    if not px.size or not py.size:
        return False
    # All four zoom-cell centers must agree with the same possible source,
    # at offsets +/-3 texels (each expanded to 10 DIP). Do not require these
    # opaque pixels to differ from the background underneath the card.
    possible = np.ones((py.size,px.size),dtype=bool)
    for dx,dy in ((-3,-3),(3,-3),(-3,3),(3,3)):
        xx,yy = round(cx+10*dx*scale),round(cy+10*dy*scale)
        if not (0<=xx<w and 0<=yy<h):
            return False
        ref = base[np.clip(py[:,None]+dy,0,h-1),np.clip(px[None,:]+dx,0,w-1),:3].astype(np.int16)
        possible &= np.max(abs(ref-frame[yy,xx,:3]),axis=2)<=8
        if not np.any(possible):
            return False
    return True


def _lens_content(frame,base,scale,accent,xs,ys):
    # Locate the dark card by its sampled midpoint, not by the pointer.
    x,y = (xs[0]+xs[-1])*4-106*scale,(ys[0]+ys[-1])*4-96*scale
    h,w = frame.shape[:2]

    def roi(left,top,right,bottom):
        l,t = max(0,round(x+left*scale)),max(0,round(y+top*scale))
        r,b = min(w,round(x+right*scale)),min(h,round(y+bottom*scale))
        a,z = (v[t:b,l:r,:3].astype(np.int16) for v in (frame,base))
        return a,np.max(abs(a-z),axis=2)>12

    # Hud::drawLens puts a 1-DIP theme-accent stroke over a 3-DIP
    # #111111 underlay. Admit antialiasing along that color segment.
    delta = accent.astype(np.float32)-17
    norm = np.dot(delta,delta)
    if norm<=0:
        return False

    def arm(left,top,right,bottom,axis):
        a,changed = roi(left,top,right,bottom)
        opacity = np.clip(np.sum((a-17)*delta,axis=2)/norm,.35,1.)
        hit = changed & (np.max(abs(a-(17+opacity[...,None]*delta)),axis=2)<=13)
        return hit.sum(axis=axis)>=.60*hit.shape[axis]

    # Quantization of the bounding box affects position, not line length.
    # Require opposite arms on the same row/column through the lens center.
    rad = 8/scale+1.5
    rows = np.flatnonzero(arm(64,63-rad,91,63+rad,1)&arm(121,63-rad,148,63+rad,1))
    cols = np.flatnonzero(arm(106-rad,20,106+rad,45,0)&arm(106-rad,80,106+rad,105,0))
    if not rows.size or not cols.size:
        return False
    cx = max(0,round(x+(106-rad)*scale))+np.mean(cols)
    cy = max(0,round(y+(63-rad)*scale))+np.mean(rows)
    if not _lens_zoom(frame,base,scale,x,y,cx,cy):
        return False

    # The hint brush is #9e9b95 for every theme and both locale variants.
    # Check changed neutral strokes inside the bottom text row, not text
    # identity or the preceding RGB label. Reject a solid bright divider.
    a,changed = roi(20,171,192,187)
    ink = changed & (a.min(axis=2)>=85) & (a.max(axis=2)<=190) & (np.ptp(a,axis=2)<=45)
    return bool(ink.sum()>=40*scale*scale and
                np.count_nonzero(np.diff(ink,axis=1).sum(axis=1)>=8)>=math.ceil(2*scale) and
                np.count_nonzero(np.diff(ink,axis=0).sum(axis=0)>=4)>=math.ceil(8*scale))


def scene_content(scene,frame,base,dpi,accent=None):
    if frame.shape!=base.shape or not dpi:
        return False
    h,w = frame.shape[:2]
    scale = dpi/96
    if scene=='region':
        return region_content(frame,base,dpi,accent)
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
        # Hud::drawLens paints a 212 x 192 DIP card. Span uncertainty is one
        # physical 8-px sampling cell plus the 1-DIP rim at each end.
        tolerance = min(18, 8 + math.ceil(2*scale))
        if abs(width-212*scale)>tolerance or abs(height-192*scale)>tolerance:
            return False
        return _lens_content(frame,base,scale,bgr,xs,ys)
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


def summarize(samples, *, cold_starts=None):
    # Release callers supply only certificates that replay from the staged
    # cold process and original observer clocks. No fallback to scene.ms.
    def percentiles(values):
        values = sorted(values)
        return dict(p50=values[math.ceil(len(values)*.5)-1],p95=values[math.ceil(len(values)*.95)-1],
                    maximum=values[-1]) if values else {}
    result = {}
    for name,goal in GOALS.items():
        rows = [s for s in samples if s['scene']==name]
        values = [s['ms'] for s in rows if s.get('ms') is not None]
        dual = name=='home' and cold_starts is not None
        if dual:
            values = [proof['app_cold_first_frame_ms'] for proof in cold_starts]
        d = dict(measured=len(values),unmeasured=len(THEMES)-len(values),
                 timeout=sum(s.get('timeout',False) for s in rows),
                 goal_ms=goal,goal_met=None,limit_ms=600 if name=='home' else 35,limit_met=None)
        if dual:
            raw = [proof['fresh_copy_total_ms'] for proof in cold_starts]
            d.update(metric='app_cold_first_frame_ms',fresh_copy_total_ms=dict(measured=len(raw),**percentiles(raw)))
        if values:
            d.update(percentiles(values))
            if len(values)==len(THEMES):
                d.update(goal_met=max(values)<goal if name!='home' else max(values)<=goal,
                         limit_met=max(values)<=d['limit_ms'])
        result[name]=d
    return result
