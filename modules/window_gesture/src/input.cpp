// Purpose: Synchronous right and middle gestures, rocker, edge wheel, Caps layer and switch policy
// Entry: src/input.cpp
// Layer: L4 window_gesture
// Thread: Hook-NoAlloc
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#include "input.h"
#include <algorithm>
#include <cmath>

namespace coop::window_gesture {
namespace {
constexpr std::wstring_view presets[]={
    L"acad.exe",L"zwcad.exe",L"gcad.exe",L"caxa*.exe",L"ugraf.exe",L"sldworks.exe",
    L"cnext.exe",L"xtop.exe",L"inventor.exe",L"fusion360.exe",L"rhino.exe",L"revit.exe",
    L"sketchup.exe",L"microstation.exe",L"mastercam.exe",L"x2.exe",L"lceda-pro.exe",
    L"pcbnew.exe",L"eeschema.exe",L"kicad.exe",L"allegro.exe",L"powerpcb.exe",
    L"blender.exe",L"maya.exe",L"3dsmax.exe",L"cinema 4d.exe",L"houdini.exe",
    L"houdinifx.exe",L"zbrush.exe",L"unrealeditor.exe",L"ue4editor.exe",L"unity.exe",
    L"adobe substance 3d painter.exe"
};
static_assert(std::size(presets)==33);
bool equal(std::wstring_view name,std::wstring_view pattern) noexcept {
    if(name.size()!=pattern.size()) return false;
    for(size_t i=0;i<name.size();++i) {
        auto ch=name[i];
        if(ch>=L'A' && ch<=L'Z') ch+=32;
        if(ch!=pattern[i]) return false;
    }
    return true;
}
constexpr DWORD ctrl=MOD_CONTROL, cs=ctrl|MOD_SHIFT;
Action mapped(DWORD vk,bool codeApp) noexcept {
    switch(vk) {
    case 'I': return tap(VK_UP);
    case 'J': return tap(VK_LEFT);
    case 'K': return tap(VK_DOWN);
    case 'L': return tap(VK_RIGHT);
    case 'U': return tap(VK_HOME);
    case 'O': return tap(VK_END);
    case 'H': return tap(VK_BACK);
    case VK_OEM_1: return tap(VK_DELETE);
    case 'P': return tap(VK_PRIOR);
    case 'N': return tap(VK_NEXT);
    case 'R': if(codeApp) return tap(VK_F2); break;
    case 'D': if(codeApp) return tap('D',ctrl); break;
    case 'F': if(codeApp) return tap('F',cs); break;
    }
    return {};
}
constexpr KeyBindingInfo kCapsBindings[] = {
    {"I", "Up", false}, {"J", "Left", false}, {"K", "Down", false}, {"L", "Right", false},
    {"U", "Home", false}, {"O", "End", false}, {"H", "Backspace", false}, {";", "Delete", false},
    {"P", "PageUp", false}, {"N", "PageDown", false},
    {"R", "F2", true}, {"D", "Ctrl+D", true}, {"F", "Ctrl+Shift+F", true},
};
}
std::span<const KeyBindingInfo> capsBindings() noexcept {
    return kCapsBindings;
}
bool professional(std::wstring_view name) noexcept {
    if(name.size()>=8 && equal(name.substr(0,4),L"caxa") && equal(name.substr(name.size()-4),L".exe")) return true;
    for(auto preset:presets) if(equal(name,preset)) return true;
    return false;
}
bool nativeSwitcher(std::wstring_view cls) noexcept {
    for(auto name:{L"multitaskingviewframe",L"taskswitcherwnd",L"taskswitcheroverlaywnd",
                   L"foregroundstaging",L"xamlexplorerhostislandwindow",L"notifyiconoverflowwindow",
                   L"toplevelwindowforoverflowxamlisland",L"shell_secondarytraywnd",L"tasklistthumbnailwnd",
                   L"windows.ui.composition.desktopwindowcontentbridge",L"controlcenterwindow"})
        if(equal(cls,name)) return true;
    return false;
}
Scope classify(std::wstring_view name,bool full) noexcept {
    bool excluded=full || name.empty();
    for(auto app:{L"cs2.exe",L"dota2.exe",L"valorant.exe",L"mstsc.exe",L"vmware.exe",L"vmware-view.exe",
                  L"msrdc.exe",L"anydesk.exe",L"teamviewer.exe",L"rustdesk.exe",L"sunloginclient.exe",
                  L"todesk.exe",L"vncviewer.exe",L"parsecd.exe",L"moonlight.exe",L"virtualboxvm.exe",
                  L"valorant-win64-shipping.exe",L"league of legends.exe",L"overwatch.exe",L"r5apex.exe",
                  L"tslgame.exe",L"fortniteclient-win64-shipping.exe"})
        excluded|=equal(name,app);
    return {excluded,professional(name),equal(name,L"code.exe")};
}
Action stroke(DWORD path) noexcept {
    switch(path) {
    case code("L"): return tap(VK_LEFT,MOD_ALT);
    case code("R"): return tap(VK_RIGHT,MOD_ALT);
    case code("U"): return {Op::Maximize};
    case code("D"): return {Op::Minimize};
    case code("DR"): return tap('W',ctrl);
    case code("RD"): return tap('T',cs);
    case code("DL"): return {Op::Close};
    case code("URD"): return {Op::Topmost};
    case code("ULD"): return {Op::Opacity};
    case code("UR"): return tap(VK_TAB,ctrl);
    case code("UL"): return tap(VK_TAB,cs);
    case code("LUR"): return tap(VK_F5);
    case code("UD"): return tap('T',ctrl);
    case code("LD"): return tap('D',MOD_WIN);
    case code("RU"): return tap(VK_TAB,MOD_WIN);
    case code("DRD"): return {Op::Snip};
    case code("LRD"): return {Op::Translate};
    case code("LU"): return tap('X',ctrl);
    case code("RL"): return tap('A',ctrl);
    case code("LR"): return tap('Z',ctrl);
    case code("UDU"): return tap(VK_F5,ctrl);
    case code("DUD"): return tap(VK_ESCAPE,cs);
    }
    return {};
}
Decision Filter::key(const InputEvent& e,Scope s,unsigned modes) noexcept {
    const auto k=e.vk;
    if(k>=held.size()) return {};
    const bool down=e.message==WM_KEYDOWN || e.message==WM_SYSKEYDOWN;
    if(k==VK_SHIFT || k==VK_LSHIFT || k==VK_RSHIFT) {
        const unsigned side=k==VK_RSHIFT?2u:k==VK_LSHIFT?1u:3u;
        if(down) shiftMask|=side;
        else shiftMask&=~side;
        shift=shiftMask!=0;
    }
    if(k==VK_MENU || k==VK_LMENU || k==VK_RMENU) {
        // Always pass both physical edges. Only a captured Tab needs a menu mask.
        const unsigned side=k==VK_RMENU?2u:k==VK_LMENU?1u:(down?1u:3u);
        if(down) altMask|=side;
        else altMask&=~side;
        if(!altMask && switching) {
            switching=false;
            return {false,{s.bypass?Op::Cancel:Op::Accept}};
        }
    }
    if(!down && held[k]) { held[k]=false; targets[k]=0; return {true}; }
    if(k==VK_TAB && !down && tab) { tab=false; return {true}; }
    if(k==VK_ESCAPE && !down && escape) { escape=false; return {true}; }
    if(k==VK_CAPITAL && caps && !down) {
        caps=false;
        return {true,used || s.bypass?Action{}:tap(VK_CAPITAL)};
    }
    // A source may auto-repeat after Caps/Alt was released. Passing that repeat
    // while swallowing its eventual up would leave the foreground key down.
    if(down && ((held[k] && (!caps || s.bypass || k==VK_DELETE)) ||
       (k==VK_TAB && tab && (!switching || s.bypass)) ||
       (k==VK_ESCAPE && escape) || (k==VK_CAPITAL && caps))) return {true};
    if(s.bypass || !down) return {};
    if((modes&Switch) && altMask && k==VK_TAB) {
        const bool first=!switching;
        if(first) pageWheel=0;
        switching=tab=true;
        return {true,{shift?Op::Prev:Op::Next},first};
    }
    if(s.dragging && (modes&Snap) && k==VK_ESCAPE) {
        escape=true;
        return {true,{Op::Cancel}};
    }
    if(switching && (k==VK_DOWN || k==VK_UP || k==VK_NEXT || k==VK_PRIOR)) {
        held[k]=true;
        return {true,{k==VK_DOWN || k==VK_NEXT?Op::PageNext:Op::PagePrev}};
    }
    if(switching && k==VK_DELETE) {
        held[k]=true;
        return {true,{Op::DeleteWindow}};
    }
    if(switching && k==VK_ESCAPE) {
        switching=false;
        escape=true;
        return {true,{Op::Cancel}};
    }
    if(k==VK_ESCAPE && trigger) cancelled=true;
    if(!(modes&Keys)) return {};
    if(k==VK_CAPITAL) {
        if(!caps) used=false;
        caps=true;
        return {true};
    }
    if(caps) {
        used=true;
        if(auto a=mapped(k,s.code)) {
            held[k]=true;
            targets[k]=static_cast<BYTE>(a.key);
            return {true,a};
        }
    }
    return {held[k]};
}
Decision Filter::mouse(const InputEvent& e,Scope s) noexcept {
    const auto msg=e.message;
    const auto p=e.point;
    constexpr DWORD right=WM_RBUTTONDOWN, middle=WM_MBUTTONDOWN, leftBtn=WM_LBUTTONDOWN;
    if(msg==WM_LBUTTONUP || msg==WM_RBUTTONUP || msg==WM_MBUTTONUP) {
        const DWORD btn=msg-1;
        if(btn==leftBtn) left=false;
        if(paired==btn) { paired=0; return {true}; }
        if(trigger!=btn) return {};
        trigger=0;
        if(chord || cancelled || s.bypass || s.dragging || (path && e.time-last>700)) return {true};
        if(!path) return {true,{Op::Replay,btn}};
        if(btn==middle) {
            switch(path) {
            case code("L"): return {true,tap(VK_MEDIA_PREV_TRACK)};
            case code("R"): return {true,tap(VK_MEDIA_NEXT_TRACK)};
            case code("U"): return {true,tap(VK_MEDIA_PLAY_PAUSE)};
            case code("D"): return {true,tap(VK_VOLUME_MUTE)};
            }
            return {true};
        }
        return {true,{Op::Stroke,path}};
    }
    if(s.bypass || s.dragging) {cancelled=true; left=false; return {};}
    if(msg==WM_MOUSEMOVE) {
        if(left && (std::abs(double(p.x)-leftStart.x)>=6 || std::abs(double(p.y)-leftStart.y)>=6))
            moved=true;
        if(!trigger || cancelled || chord) return {};
        const double dx=double(p.x)-anchor.x, dy=double(p.y)-anchor.y;
        const double length=dx*dx+dy*dy;
        const auto threshold=18.0*std::clamp(s.dpi,96u,384u)/96;
        if(length<threshold*threshold) return {};
        if(path && e.time-last>700) { cancelled=true; return {}; }
        last=e.time;
        // Keep the extremum until a reverse leg clears the rebound radius.
        const double x=std::abs(dx), y=std::abs(dy);
        // Keep a straight segment through small angular jitter near 22.5 degrees.
        const auto previous=path&15;
        const double ratio=(previous&1)?1.80:previous?2.95:2.41421356;
        DWORD dir=x>ratio*y?(dx>0?1:5):y>ratio*x?(dy>0?3:7):
                  dy>0?(dx>0?2:4):(dx>0?8:6);
        const double distance=std::sqrt(length);
        if(previous && ((dir+8-previous)&7)==4 &&
           distance<std::clamp(armLength*.24,threshold,threshold*2.5)) return {};
        anchor=p;
        armLength=previous==dir?armLength+distance:distance;
        if(previous==dir) { ++lastLength; return {}; }
        // Collapse a one-segment fillet between two orthogonal turns.
        if((path>>4) && lastLength==1) {
            auto a=(path>>4)&15, b=path&15;
            if(a==dir && ((a+8-b)%8==1 || (b+8-a)%8==1)) {
                path>>=4;
                lastLength=2;
                return {};
            }
            // A fillet is one octant from each leg. A half turn such as
            // U-R-D also has a midpoint but all three legs are intentional.
            const auto turn=(b+8-a)&7;
            if((turn==1 || turn==7) && ((dir+8-b)&7)==turn) path>>=4;
        }
        if(path>>28) {cancelled=true; return {};}
        path=(path<<4)|dir;
        lastLength=1;
        if((path>>8 & 255)==(path&255) && std::abs(int((path>>4)&15)-int(path&15))==4) cancelled=true;
        return {};
    }
    if(msg==WM_MOUSEWHEEL) {
        int delta=static_cast<short>(HIWORD(e.mouse_data));
        if(!delta) return {};
        bool up=delta>0;
        Action a;
        if(trigger==right && !cancelled) {
            if(!path) a=tap(up?VK_LEFT:VK_RIGHT,MOD_WIN|ctrl);
            else if(path==code("U")) a={Op::MasterVolume,up?1u:0u};
            else if(path==code("R")) a=tap(VK_TAB,up?cs:ctrl);
            if(a) chord=true;
        } else if(!trigger && PtInRect(&s.monitor,p)) {
            auto m=s.monitor;
            if(p.y>=m.bottom-2) a={Op::MasterVolume,up?1u:0u};
            else if(p.y<m.top+2) a=tap(VK_TAB,up?cs:ctrl);
            else if(p.x<m.left+2) a={Op::Light,up?1u:0u};
            else if(p.x>=m.right-2) a={Op::AppVolume,up?1u:0u};
        }
        if(!a) return {};
        if(a.op!=wheelAction.op || a.key!=wheelAction.key || a.mods!=wheelAction.mods) wheel=0;
        wheelAction=a;
        wheel+=delta;
        if(std::abs(wheel)<WHEEL_DELTA) return {true};
        wheel%=WHEEL_DELTA;
        return {true,a};
    }
    if(msg!=leftBtn && msg!=middle && msg!=right) return {};
    if(msg==right && s.professional) return {};
    if(trigger==right && msg!=right && !paired && !cancelled) {
        Action a;
        if(msg==middle) {
            if(!path) a=tap('W',ctrl);
            else if(path==code("U")) a=tap(VK_VOLUME_MUTE);
        } else {
            if(!path) a=stroke(code("L"));
            if(path==code("L")) a=tap('C',ctrl);
            if(path==code("R")) a=tap('V',ctrl);
            if(path==code("U")) a=tap(VK_HOME,ctrl);
            if(path==code("D")) a=tap(VK_END,ctrl);
        }
        if(a) {chord=true; paired=msg; return {true,a};}
    }
    if(trigger) {cancelled=true; return {};}
    if(msg==leftBtn) {left=true; leftStart=p; moved=false; return {};}
    if(left) {
        if(moved || paired) return {};
        paired=msg;
        return {true,msg==right?stroke(code("R")):tap('T',cs)};
    }
    trigger=msg;
    path=0;
    last=e.time;
    anchor=p;
    cancelled=chord=false;
    return {true};
}
Decision Filter::feed(const InputEvent& e,Scope s,unsigned modes) noexcept {
    if(e.message>=WM_KEYFIRST && e.message<=WM_KEYLAST) {
        if(e.flags&LLKHF_INJECTED) return {};
        return key(e,s,modes);
    }
    if(e.flags&LLMHF_INJECTED) return {};
    if(e.message==WM_RBUTTONUP && cancelRight) {
        cancelRight=false;
        return {true};
    }
    if((modes&Snap) && s.dragging && !s.bypass) {
        if(e.message==WM_RBUTTONDOWN) {
            cancelRight=true;
            return {true,{Op::Cancel}};
        }
        if(e.message==WM_MOUSEWHEEL && shift) {
            snapWheel+=static_cast<short>(HIWORD(e.mouse_data));
            int steps=snapWheel/WHEEL_DELTA;
            snapWheel%=WHEEL_DELTA;
            if(!steps) return {true};
            return {true,{Op::Layout,static_cast<DWORD>((steps%4+4)%4)}};
        }
    } else snapWheel=0;
    if((modes&Switch) && switching && !s.bypass && e.message==WM_MOUSEWHEEL) {
        pageWheel+=static_cast<short>(HIWORD(e.mouse_data));
        const int pages=pageWheel/WHEEL_DELTA;
        pageWheel%=WHEEL_DELTA;
        if(!pages) return {true};
        return {true,{pages>0?Op::PagePrev:Op::PageNext}};
    }
    if(!(modes&Mouse)) return {};
    return mouse(e,s);
}
}
