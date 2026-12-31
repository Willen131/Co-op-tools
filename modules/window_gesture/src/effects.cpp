// Purpose: Bounded input injection, monitor DDC and audio sessions
// Entry: src/effects.cpp
// Layer: L4 window_gesture
// Thread: UI-Thread and brightness worker
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#include "effects.h"
#include <coop/PhysicalInput.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <algorithm>
#include <wrl/client.h>
namespace coop::window_gesture {
namespace {
INPUT key(DWORD vk,bool up) {
    INPUT i{};
    i.type=INPUT_KEYBOARD;
    i.ki.wVk=static_cast<WORD>(vk);
    i.ki.dwFlags=(up?KEYEVENTF_KEYUP:0) |
        ((vk>=VK_PRIOR && vk<=VK_DELETE) || vk==VK_LWIN || vk>=VK_VOLUME_MUTE?KEYEVENTF_EXTENDEDKEY:0);
    return i;
}
}
bool HeldKeys::sync(const Filter& f,ExitGuard* observer) noexcept {
    KeyMask keys=pending;
    for(UINT vk=1;vk<f.held.size();++vk) if(f.held[vk]) {
        keys.set(vk);
        keys.set(f.targets[vk]);
    }
    if(f.caps) keys.set(VK_CAPITAL);
    if(f.escape) keys.set(VK_ESCAPE);
    if(f.tab) keys.set(VK_TAB);
    return !observer || observer->publish(keys,Source::Filter);
}
bool HeldKeys::drain(Filter& f,ExitGuard* observer,Sender send) noexcept {
    for(UINT vk=1;vk<f.held.size();++vk) if(f.held[vk]) {
        ledger.MarkDown(vk);
        if(f.targets[vk]) ledger.MarkDown(f.targets[vk]);
    }
    if(f.caps) ledger.MarkDown(VK_CAPITAL);
    if(f.escape) ledger.MarkDown(VK_ESCAPE);
    if(f.tab) ledger.MarkDown(VK_TAB);
    // A locked desktop may refuse SendInput. Keep those bits through unlock.
    const bool sent=ledger.ReleaseAllHeldKeys(send);
    pending={};
    if(!sent) for(UINT vk=1;vk<256;++vk) if(ledger.IsHeld(vk)) pending.set(vk);
    f={};
    return sync(f,observer) && sent;
}
bool Injector::reset() noexcept {
    for(UINT i=n;i>0;--i) {
        if(send(1,&outstanding[i-1],sizeof(INPUT))!=1) continue;
        for(UINT j=i;j<n;++j) outstanding[j-1]=outstanding[j];
        --n;
    }
    return sync() && n==0;
}
bool Injector::perform(Action a,DWORD physical) noexcept {
    if(!reset()) return false;
    INPUT batch[10]{};
    UINT pairs=0;
    if(a.op==Op::Replay) {
        bool right=a.key==WM_RBUTTONDOWN;
        batch[0].mi.dwFlags=right?MOUSEEVENTF_RIGHTDOWN:MOUSEEVENTF_MIDDLEDOWN;
        batch[1].mi.dwFlags=right?MOUSEEVENTF_RIGHTUP:MOUSEEVENTF_MIDDLEUP;
        pairs=1;
    } else if(a.op==Op::Text) {
        batch[0].type=INPUT_KEYBOARD;
        batch[0].ki.wScan=static_cast<WORD>(a.key);
        batch[0].ki.dwFlags=KEYEVENTF_UNICODE;
        batch[1]=batch[0];
        batch[1].ki.dwFlags|=KEYEVENTF_KEYUP;
        pairs=1;
    } else if(a.op==Op::Tap) {
        for(auto [mask,vk]:{std::pair{MOD_CONTROL,VK_LCONTROL},std::pair{MOD_SHIFT,VK_LSHIFT},
                             std::pair{MOD_ALT,VK_LMENU},std::pair{MOD_WIN,VK_LWIN}}) {
            if((a.mods&~physical)&mask) batch[pairs++]=key(vk,false);
        }
        batch[pairs++]=key(a.key,false);
        for(UINT i=0;i<pairs;++i) batch[2*pairs-i-1]=key(batch[i].ki.wVk,true);
    } else return false;
    // Never leave a modifier down between calls, even for auto-repeat.
    for(UINT i=0;i<2*pairs;++i) {
        if(batch[i].type==INPUT_KEYBOARD) batch[i].ki.dwExtraInfo=physical_input::SELF_TAG;
        else batch[i].mi.dwExtraInfo=physical_input::SELF_TAG;
    }
    for(UINT i=0;i<pairs;++i) outstanding[i]=batch[2*pairs-i-1];
    n=pairs;
    if(!sync()) {n=0; sync(); return false;}
    auto sent=send(2*pairs,batch,sizeof(INPUT));
    n=sent<=pairs?sent:2*pairs-sent;
    bool recorded=sync();
    if(sent==2*pairs) return recorded;
    reset();
    return false;
}
bool windowAction(HWND w,Op op) noexcept {
    if(!IsWindow(w)) return false;
    const auto ex=GetWindowLongPtrW(w,GWL_EXSTYLE);
    constexpr auto marker=L"CoopTools.Gesture.Opacity";
    switch(op) {
    case Op::Maximize: return ShowWindowAsync(w,IsZoomed(w)?SW_RESTORE:SW_MAXIMIZE)!=FALSE;
    case Op::Minimize: return ShowWindowAsync(w,SW_MINIMIZE)!=FALSE;
    case Op::Close: return PostMessageW(w,WM_CLOSE,0,0)!=FALSE;
    case Op::Topmost:
        return SetWindowPos(w,(ex&WS_EX_TOPMOST)?HWND_NOTOPMOST:HWND_TOPMOST,0,0,0,0,
            SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOSIZE|SWP_NOOWNERZORDER|
            (GetWindowThreadProcessId(w,nullptr)==GetCurrentThreadId()?0:SWP_ASYNCWINDOWPOS))!=FALSE;
    case Op::Opacity:
        if(GetPropW(w,marker)) {
            SetLastError(0);
            if(!SetWindowLongPtrW(w,GWL_EXSTYLE,ex&~WS_EX_LAYERED) && GetLastError()) return false;
            RemovePropW(w,marker);
            RedrawWindow(w,nullptr,nullptr,RDW_INVALIDATE|RDW_FRAME|RDW_ALLCHILDREN);
            return true;
        }
        // Preserve applications that own their per-pixel alpha or color key.
        if((ex&WS_EX_LAYERED) || !SetPropW(w,marker,w)) return false;
        SetLastError(0);
        if(!SetWindowLongPtrW(w,GWL_EXSTYLE,ex|WS_EX_LAYERED) && GetLastError()) {
            RemovePropW(w,marker);
            return false;
        }
        if(SetLayeredWindowAttributes(w,0,190,LWA_ALPHA)) return true;
        SetWindowLongPtrW(w,GWL_EXSTYLE,ex);
        RemovePropW(w,marker);
        return false;
    default: return false;
    }
}
int brightness(HMONITOR monitor,bool up) noexcept {
    DWORD count{};
    PHYSICAL_MONITOR physical[16]{};
    if(!GetNumberOfPhysicalMonitorsFromHMONITOR(monitor,&count) || !count || count>16 ||
       !GetPhysicalMonitorsFromHMONITOR(monitor,count,physical)) return -1;
    int changed=-1;
    for(DWORD i=0;i<count;++i) {
        auto h=physical[i].hPhysicalMonitor;
        DWORD lo{},hi{},value{};
        if(!GetMonitorBrightness(h,&lo,&value,&hi) || value<lo || value>hi || lo==hi) continue;
        DWORD step=std::max(1ul,(hi-lo)/20);
        auto next=up?value+std::min(hi-value,step):value-std::min(value-lo,step);
        if(SetMonitorBrightness(h,next))
            changed=static_cast<int>(100.0*(next-lo)/(hi-lo)+0.5);
    }
    DestroyPhysicalMonitors(count,physical);
    return changed;
}
int volume(DWORD pid,bool up) noexcept {
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioSessionManager2> manager;
    ComPtr<IAudioSessionEnumerator> sessions;
    int count{};
    if(FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&devices))) ||
       FAILED(devices->GetDefaultAudioEndpoint(eRender,eMultimedia,&device))) return -1;
    if(!pid) {
        ComPtr<IAudioEndpointVolume> master;
        float value{};
        if(FAILED(device->Activate(__uuidof(IAudioEndpointVolume),CLSCTX_INPROC_SERVER,nullptr,
                reinterpret_cast<void**>(master.GetAddressOf()))) ||
           FAILED(master->GetMasterVolumeLevelScalar(&value)) ||
           FAILED(master->SetMasterVolumeLevelScalar(std::clamp(value+(up?.02f:-.02f),0.f,1.f),nullptr)) ||
           FAILED(master->GetMasterVolumeLevelScalar(&value))) return -1;
        return static_cast<int>(100.f*value+.5f);
    }
    if(FAILED(device->Activate(__uuidof(IAudioSessionManager2),CLSCTX_INPROC_SERVER,nullptr,
                                reinterpret_cast<void**>(manager.GetAddressOf()))) ||
       FAILED(manager->GetSessionEnumerator(&sessions)) || FAILED(sessions->GetCount(&count))) return -1;
    int done=-1;
    for(int i=0;i<count;i++) {
        ComPtr<IAudioSessionControl> session;
        ComPtr<IAudioSessionControl2> detail;
        ComPtr<ISimpleAudioVolume> level;
        DWORD owner{};
        float v{};
        if(SUCCEEDED(sessions->GetSession(i,&session)) && SUCCEEDED(session.As(&detail)) &&
           SUCCEEDED(detail->GetProcessId(&owner)) && owner==pid && SUCCEEDED(session.As(&level)) &&
           SUCCEEDED(level->GetMasterVolume(&v)) &&
           SUCCEEDED(level->SetMasterVolume(std::clamp(v+(up?.05f:-.05f),0.f,1.f),nullptr)) &&
           SUCCEEDED(level->GetMasterVolume(&v))) done=static_cast<int>(100.f*v+.5f);
    }
    return done;
}
}
