# Purpose: reproduce fast hero reversals and Chromium clipboard bursts
# Entry: run(root, seconds)
# Scope: disposable portable copy on a private input desktop
# Thread: guarded interactive test runner
# Ownership: parent owns clipboard transaction, desktop and job
# Failure: exit, hidden home, stale desktop or missed copies fail
"""Exercise a disposable portable host on a dedicated input desktop only.
The outer runner owns the desktop, process job and clipboard transaction.
"""
import sys
sys.dont_write_bytecode = True
import ctypes as c
from pathlib import Path
import os, random, subprocess, time
import win32gui as gui, win32process as proc, win32api as api, win32service as svc
from ctypes import wintypes as w

u=c.WinDLL('user32')
k=c.WinDLL('kernel32')
def count(p):
    n=w.DWORD()
    if not k.GetProcessHandleCount(w.HANDLE(p),c.byref(n)): raise c.WinError()
    return [n.value]+[u.GetGuiResources(w.HANDLE(p),i) for i in (0,1)]
def desktop():
    h=svc.OpenInputDesktop(0,False,1)
    name=c.create_unicode_buffer(256)
    if not u.GetUserObjectInformationW(w.HANDLE(int(h)),2,name,c.sizeof(name),c.byref(w.DWORD())):raise c.WinError()
    return name.value
def windows():
    result=[]
    def visit(h,_):
        if gui.IsWindowVisible(h) and gui.GetWindowRect(h)[2]-gui.GetWindowRect(h)[0]>500:
            result.append((h,proc.GetWindowThreadProcessId(h)[1]))
        return True
    gui.EnumWindows(visit,None)
    return result
def locate(test):
    for _ in range(150):
        for h,p in windows():
            if test(h,p):return h,p
        time.sleep(.1)
    raise RuntimeError('fixture window did not appear')
def run(root,seconds):
    desk=desktop()
    if not desk.startswith("CoopSoak-{") or not root.resolve().is_relative_to(Path.cwd().resolve()/'.build'):
        raise RuntimeError('dedicated guarded fixture required')
    u.SetProcessDpiAwarenessContext(c.c_void_p(-4))
    profile = root / 'profile'
    roaming = profile / 'roaming'
    local = profile / 'local'
    tmp = root / 'tmp'
    for folder in (profile, roaming, local, tmp):
        folder.mkdir(parents=True, exist_ok=True)
    env = dict(
        os.environ,
        COOP_GPUI_PANIC_TRACE='1',
        COOP_CAPTURE_DIAG='1',
        PYTHONDONTWRITEBYTECODE='1',
        PYTHONNOUSERSITE='1',
        TEMP=str(tmp),
        TMP=str(tmp),
        USERPROFILE=str(profile),
        HOME=str(profile),
        APPDATA=str(roaming),
        LOCALAPPDATA=str(local),
    )
    p=subprocess.Popen([root/'CoopTools.exe'],cwd=root,env=env)
    def shell(h,pid):
        handle=api.OpenProcess(0x1410,0,pid)
        return Path(proc.GetModuleFileNameEx(handle,0)).resolve()==root/'CoopTools_GpuiShell.exe'
    home,pid=locate(shell)
    child=api.OpenProcess(0x101000,0,pid)
    def status():
        result={'host':p.poll(),'gpui':proc.GetExitCodeProcess(child),'visible':bool(gui.IsWindowVisible(home))}
        if result!={'host':None,'gpui':259,'visible':True}:
            raise RuntimeError(str(result))
        if desktop()!=desk:raise RuntimeError('desktop changed')
        return [count(p._handle),count(int(child))]
    try:
        print('idle start',status(),flush=True)
        time.sleep(12)
        print('idle end',status(),flush=True)
        # Reverse hero motion inside the 260 ms easing interval. No clipboard
        # producer is running here, so a panic is attributable to hover.
        scale=u.GetDpiForWindow(home)/96
        for i in range(30):
            xy=gui.ClientToScreen(home,(int((400 if i%2 else 220)*scale),int(265*scale)))
            api.SetCursorPos(xy)
            time.sleep(.065)
            status()
        api.SetCursorPos(gui.ClientToScreen(home,(int(420*scale),int(377*scale))))
        time.sleep(2)
        print('hover only',status(),flush=True)
        if not seconds:return
        html=root/'external.html'
        html.write_text('<title>CoopSoakFixture</title><p>Copy</p><script>let n=0;document.oncopy=e=>{e.preventDefault();let t="CoopSoakFixture "+(++n);e.clipboardData.setData("text/plain",t);e.clipboardData.setData("text/html","<b>"+t+"</b>");document.title="CoopSoakFixture "+n}</script>')
        edge=Path(os.environ['ProgramFiles(x86)'])/'Microsoft/Edge/Application/msedge.exe'
        browser=subprocess.Popen([edge,'--user-data-dir='+str(root/'edge'),'--no-first-run','--no-default-browser-check','--disable-background-networking','--disable-sync','--disable-extensions','--disable-breakpad','--disable-component-update','--app='+html.as_uri()],env=env)
        hwnd,_=locate(lambda h,pid:gui.GetWindowText(h).startswith('CoopSoakFixture'))
        start=time.monotonic()
        rng=random.Random(72)
        i=done=routes=0
        while time.monotonic()-start<seconds:
            sample=status()
            if i%50==0:print('sample',round(time.monotonic()-start,2),done,routes,sample,flush=True)
            if i%15==0:
                gui.SetForegroundWindow(home)
                scale=u.GetDpiForWindow(home)/96
                j=routes%7
                xy=gui.ClientToScreen(home,(int(85*scale),int((72+40*j+(38 if j else 0))*scale)))
                api.SetCursorPos(xy)
                time.sleep(.06)
                if gui.WindowFromPoint(xy)!=home:raise RuntimeError('covered navigation')
                api.mouse_event(2,0,0);api.mouse_event(4,0,0)
                routes+=1
                time.sleep(.18)
                gui.SetForegroundWindow(hwnd)
                time.sleep(.05)
            x,y,r,b=gui.GetWindowRect(home)
            api.SetCursorPos((rng.randrange(x+24,r-24),rng.randrange(y+50,b-24)))
            if gui.GetForegroundWindow()!=hwnd:raise RuntimeError('lost fixture focus')
            before=u.GetClipboardSequenceNumber()
            for key,flags in [(17,0),(67,0),(67,2),(17,2)]:api.keybd_event(key,0,flags,0)
            time.sleep(.085)
            done+=before!=u.GetClipboardSequenceNumber()
            i+=1
        print('end',done,routes,status(),gui.GetWindowText(hwnd)[:30],flush=True)
        if done<seconds*4:raise RuntimeError('copy rate below minimum')
    finally:
        print('final host',p.poll(),'shell',proc.GetExitCodeProcess(child),'panic',len(list(root.glob('gpui-panic-*'))),'dumps',len(list(root.glob('data/crash/*.dmp'))),flush=True)
if __name__=='__main__':run(Path(sys.argv[1]).resolve(),int(sys.argv[2]))
