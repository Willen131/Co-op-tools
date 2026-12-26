// Purpose: drive the active input desktop and render a known pixel fixture.
// Entry: create_target, visible, pump, key, click and chord.
// Scope: explicit interactive runs only.
// Thread: calling GUI thread pumps window messages.
// Ownership: controller destroys the fixture before process exit.
// Failure: report loss of input desktop or incomplete input delivery.
#include "physical.h"
#include <algorithm>
#include <stdexcept>

namespace physical {
void pump(DWORD ms) {
    auto deadline=GetTickCount64()+ms;
    do {
        MSG msg{};
        while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if (msg.message==WM_QUIT) throw std::runtime_error("desktop quit");
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        auto now=GetTickCount64();
        if (now>=deadline) break;
        MsgWaitForMultipleObjects(0,nullptr,FALSE,DWORD(deadline-now),QS_ALLINPUT);
    } while (true);
}

bool input_desktop() {
    BOOL active{};
    DWORD used{};
    return GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_IO,&active,sizeof(active),&used)
        && active;
}

bool chord(std::initializer_list<WORD> keys) {
    if (!input_desktop() || !keys.size() || keys.size()>8) return false;
    INPUT keys_in[16]{};
    UINT count{};
    for (auto vk:keys) {
        if (!vk || (GetAsyncKeyState(vk)&0x8000)) return false;
        auto& stroke=keys_in[count++];
        stroke.type=INPUT_KEYBOARD;
        stroke.ki.wVk=vk;
    }
    for (auto i=count; i; --i) {
        keys_in[count]=keys_in[i-1];
        keys_in[count++].ki.dwFlags=KEYEVENTF_KEYUP;
    }
    auto sent=sendFixtureInput(count,keys_in,sizeof(INPUT));
    if (sent && sent<count) {
        auto held=std::min(sent,count-sent);
        sendFixtureInput(held,keys_in+count-held,sizeof(INPUT));
    }
    return sent==count;
}
bool key(WORD vk) { return chord({vk}); }
bool click(int x,int y) {
    if (!input_desktop() || !SetCursorPos(x,y) || (GetAsyncKeyState(VK_LBUTTON)&0x8000)) return false;
    INPUT mouse[2]{};
    mouse[0].mi.dwFlags=MOUSEEVENTF_LEFTDOWN;
    mouse[1].mi.dwFlags=MOUSEEVENTF_LEFTUP;
    auto sent=sendFixtureInput(2,mouse,sizeof(INPUT));
    if (sent==1) sendFixtureInput(1,&mouse[1],sizeof(INPUT));
    return sent==2;
}

HWND visible(DWORD pid,const wchar_t* class_name) {
    struct Match { DWORD pid; const wchar_t* name; HWND result; } state{pid,class_name,nullptr};
    EnumWindows([](HWND w,LPARAM data)->BOOL {
        auto& info=*reinterpret_cast<Match*>(data);
        DWORD owner{};
        wchar_t name[256]{};
        if (GetWindowThreadProcessId(w,&owner) && owner==info.pid && IsWindowVisible(w)
            && (!info.name || (GetClassNameW(w,name,256) && !wcscmp(name,info.name)))) {
            info.result=w;
            return FALSE;
        }
        return TRUE;
    },reinterpret_cast<LPARAM>(&state));
    return state.result;
}

void create_target(Context& c) {
    WNDCLASSW cls{};
    cls.hInstance=GetModuleHandleW(nullptr);
    cls.lpszClassName=L"Coop.Physical.Checkerboard";
    cls.lpfnWndProc=[](HWND w,UINT msg,WPARAM wp,LPARAM lp)->LRESULT {
        if (msg!=WM_PAINT) return DefWindowProcW(w,msg,wp,lp);
        PAINTSTRUCT ps{};
        HDC dc=BeginPaint(w,&ps);
        for (int i=0;i<4;++i) {
            int x=i%2*target_w/2, y=i/2*target_h/2;
            RECT box{x,y,x+target_w/2,y+target_h/2};
            auto brush=CreateSolidBrush(colors[i]);
            FillRect(dc,&box,brush);
            DeleteObject(brush);
        }
        EndPaint(w,&ps);
        return 0;
    };
    if (!RegisterClassW(&cls)) throw std::runtime_error("checkerboard class");
    int x=(GetSystemMetrics(SM_CXSCREEN)-target_w)/2, y=(GetSystemMetrics(SM_CYSCREEN)-target_h)/2;
    c.target=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,cls.lpszClassName,L"Physical E2E",
        WS_POPUP|WS_VISIBLE,x,y,target_w,target_h,nullptr,nullptr,cls.hInstance,nullptr);
    if (x<0 || y<0 || !c.target || !GetWindowRect(c.target,&c.rect)) throw std::runtime_error("checkerboard");
    UpdateWindow(c.target);
    SetForegroundWindow(c.target);
}
}
