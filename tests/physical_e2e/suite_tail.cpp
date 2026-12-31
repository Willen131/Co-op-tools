// Purpose: run B16 to B32 independently and preserve negative observations.
// Entry: physical::suite_b_tail.
// Scope: synthetic controls and the interactive verifier session.
// Thread: caller owns the GUI queue and apartment.
// Ownership: controls are destroyed with each fixture.
// Failure: missing guard, exception or absent physical observation fails a case.
#include "suite_tail.h"
#include <iostream>

namespace physical::first {
namespace {
std::string describe_window(HWND w) {
    if(!w) return "null";
    DWORD pid{};
    GetWindowThreadProcessId(w,&pid);
    wchar_t cls[96]{};
    GetClassNameW(w,cls,96);
    return std::format("{}[pid={}]",utf8(cls),pid);
}
bool reset_case(Context& c,std::string* why=nullptr) {
    if(!input_desktop() || !belongs(c.target,GetCurrentProcessId())) {
        if(why) *why=std::format("desktop={} target_owned={}",input_desktop(),belongs(c.target,GetCurrentProcessId()));
        return false;
    }
    // Only close known auxiliary surfaces in this session. Never close Home,
    // the hidden host, or an unrelated process with a matching window class.
    auto auxiliary=[&](HWND w) {
        if(!IsWindowVisible(w)) return false;
        wchar_t cls[96]{},title[256]{};
        if(!GetClassNameW(w,cls,96)) return false;
        if(belongs(w,c.shell_pid) && std::wstring_view(cls)==L"Zed::Window") {
            GetWindowTextW(w,title,256);
            return std::wstring_view(title).starts_with(L"Co-op Tools · ");
        }
        if(belongs(w,c.host_pid)) for(auto known:{L"CoopTools.CaptureSnip",L"CoopTools.CaptureStudio",
            L"CoopTools.Scroll",L"CoopTools.Pin",L"CoopTools.FileLocksmith"})
            if(std::wstring_view(cls)==known) return true;
        return false;
    };
    std::vector<HWND> closing;
    if(IsIconic(c.target)) ShowWindow(c.target,SW_RESTORE);
    if(!SetWindowPos(c.target,HWND_TOPMOST,c.rect.left,c.rect.top,target_w,target_h,SWP_NOACTIVATE|SWP_SHOWWINDOW)) {
        if(why) *why="target_topmost_failed";
        return false;
    }
    auto quiet=Clock::now();
    const bool ok=until(5000,[&]{
        if(!input_desktop() || !belongs(c.target,GetCurrentProcessId())) return false;
        // Let transient HUDs finish normally. Never send WM_CLOSE to a toast.
        bool clear=!visible(c.host_pid,L"CoopTools_AcrylicToastHud_v1") &&
                   !visible(c.host_pid,L"CoopTools.KeycastOverlay") &&
                   !visible(c.host_pid,L"CoopTools.Gesture.Panel");
        for(HWND w=nullptr;(w=FindWindowExW(nullptr,w,nullptr,nullptr));) {
            if(!auxiliary(w)) continue;
            clear=false;
            if(std::find(closing.begin(),closing.end(),w)==closing.end() && auxiliary(w) && PostMessageW(w,WM_CLOSE,0,0))
                closing.push_back(w);
        }
        if(!clear) { quiet=Clock::now(); return false; }
        auto fg=GetForegroundWindow();
        if(fg!=c.target) {
            if(!fg || belongs(fg,c.host_pid) || belongs(fg,c.shell_pid) || belongs(fg,GetCurrentProcessId()))
                SetForegroundWindow(c.target);
            clear=false;
        } else if(GetFocus()!=c.target) {SetFocus(c.target);clear=false;}
        if(!clear || !tail::foreground(c.target) || !tail::released()) quiet=Clock::now();
        return elapsed(quiet)>=100;
    });
    if(!ok) {
        std::string aux;
        for(HWND w=nullptr;(w=FindWindowExW(nullptr,w,nullptr,nullptr));) {
            if(!auxiliary(w)) continue;
            if(!aux.empty()) aux+=',';
            aux+=describe_window(w);
        }
        int held{};
        for(int i=0;i<256;++i) held+=!!(GetAsyncKeyState(i)&0x8000);
        auto diag=std::format("desktop={} toast={} keycast={} gesture={} aux=[{}] fg={} focus_match={} keys_down={}",
            input_desktop(),visible(c.host_pid,L"CoopTools_AcrylicToastHud_v1")!=nullptr,
            visible(c.host_pid,L"CoopTools.KeycastOverlay")!=nullptr,
            visible(c.host_pid,L"CoopTools.Gesture.Panel")!=nullptr,
            aux,describe_window(GetForegroundWindow()),GetFocus()==c.target,held);
        std::cerr<<"reset_case timeout: "<<diag<<std::endl;
        if(why) *why=std::move(diag);
    }
    return ok;
}
}
bool CaseGuard::ready() const {
    return reset_case(c) && SUCCEEDED(DwmFlush()) && tail::foreground(c.target) &&
           GetFocus()==c.target && tail::released();
}
CaseGuard::~CaseGuard() noexcept {
    try {
        std::string why;
        if(reset_case(c,&why)) return;
        result.pass=false;
        result.detail+=" (auxiliary window or foreground cleanup failed: "+why+")";
    } catch(...) {result.pass=false;}
}
}

namespace physical::tail {
void audioEvidence(Context&,bool);
Window::Window(Context& c,int offset) {
    WNDCLASSW cls{};
    cls.hInstance=GetModuleHandleW(nullptr);
    cls.hbrBackground=GetSysColorBrush(COLOR_WINDOW);
    cls.lpszClassName=L"Physical.Input.Target";
    cls.lpfnWndProc=[](HWND hwnd,UINT msg,WPARAM w,LPARAM l)->LRESULT {
        if(msg==WM_NCCREATE) SetWindowLongPtrW(hwnd,GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
        auto self=reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        // Restore the last child on reactivation, as a native editor does.
        if(self && msg==WM_ACTIVATE && LOWORD(w)==WA_INACTIVE) {
            auto child=GetFocus();
            self->lastFocus=IsChild(hwnd,child)?child:nullptr;
        }
        if(self && msg==WM_SETFOCUS && IsChild(hwnd,self->lastFocus)) {
            SetFocus(self->lastFocus);
            return 0;
        }
        if(self && msg==WM_COMMAND && HIWORD(w)==BN_CLICKED && l &&
           self->button==reinterpret_cast<HWND>(l)) ++self->clicks;
        if(self && msg==WM_KEYDOWN) {
            if(w==VK_LEFT) ++self->left;
            if(w==VK_RIGHT) ++self->right;
        }
        if(msg==WM_CONTEXTMENU) return 0;
        if(msg==WM_NCDESTROY) {
            if(self) self->h=nullptr;
            SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        }
        return DefWindowProcW(hwnd,msg,w,l);
    };
    if(!RegisterClassW(&cls) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return;
    h=CreateWindowExW(WS_EX_APPWINDOW,cls.lpszClassName,offset?L"Physical B":L"Physical A",
        WS_OVERLAPPEDWINDOW,c.rect.left+offset,c.rect.top+offset,target_w,target_h,
        nullptr,nullptr,cls.hInstance,this);
    if(!h) return;
    edit=CreateWindowExW(0,L"EDIT",L"",WS_VISIBLE|WS_CHILD|ES_AUTOHSCROLL,10,10,420,28,
        h,nullptr,cls.hInstance,nullptr);
    secret=CreateWindowExW(0,L"EDIT",L"",WS_VISIBLE|WS_CHILD|ES_PASSWORD,10,46,250,28,
        h,nullptr,cls.hInstance,nullptr);
    RECT client{};
    if(!GetClientRect(h,&client)) return;
    int third=client.right/3;
    button=CreateWindowExW(0,L"BUTTON",L"Click",WS_VISIBLE|WS_CHILD|BS_PUSHBUTTON,third,82,third,68,
        h,nullptr,cls.hInstance,nullptr);
    // Disable animation before the first show of this verifier-owned target.
    BOOL disable=TRUE;
    DwmSetWindowAttribute(h,DWMWA_TRANSITIONS_FORCEDISABLED,&disable,sizeof(disable));
    ShowWindow(h,SW_SHOW);
    UpdateWindow(h);
}
}

namespace physical {
void suite_b_tail(Context& c) {
    using namespace tail;
    auto hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    struct Case { const char* id; first::Result (*run)(Context&); };
    const Case cases[]={{"B16",spotlight},{"B17",keycast},{"B18",gesture},{"B19",lua},
        {"B20",history},{"B21",expand},{"B22",remap},{"B23",snap},{"B24",workspace},
        {"B25",switcher},{"B26",viewer},{"B27",locksmith},{"B28",todo},{"B29",picker},
        {"B30",port},{"B31",shade},{"B32",clean}};
    for(const auto& test:cases) {
        first::Result result{false,"desktop, target, input state or clipboard guard unavailable"};
        bool volume=test.run==gesture, audio=volume || test.run==clean;
        try {
            first::CaseGuard reset{c,result};
            if(reset.ready() && clipboard::unchanged()) {
                if(test.run==picker || test.run==shade) {
                    SetWindowPos(c.target,HWND_TOPMOST,c.rect.left,c.rect.top,target_w,target_h,
                        SWP_NOACTIVATE|SWP_SHOWWINDOW);
                    RedrawWindow(c.target,nullptr,nullptr,RDW_INVALIDATE|RDW_UPDATENOW);
                } else ShowWindow(c.target,SW_HIDE);
                pump(100);
                DwmFlush();
                result=test.run(c);
                if(!until(350,released) || !clipboard::unchanged()) {
                    result.pass=false;
                    result.detail+=" (input not released or clipboard ownership lost)";
                }
            }
        } catch(...) { result={false,"failed to collect physical evidence"}; }
        c.record(test.id,result.pass,result.detail);
        if(audio) audioEvidence(c,volume);
    }
    ShowWindow(c.target,SW_SHOWNOACTIVATE);
    if(SUCCEEDED(hr)) CoUninitialize();
}
}
