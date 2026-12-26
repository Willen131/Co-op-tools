// Purpose: Release all owned keys still pending at parent exit
// Entry: src/watcher.cpp
// Layer: L4 window_gesture
// Thread: Independent blocking pipe reader
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#include "guard.h"
#include <cwchar>
int wmain(int argc,wchar_t** argv) {
    if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
        if (auto setDirs = reinterpret_cast<BOOL(WINAPI*)(DWORD)>(
                GetProcAddress(k32, "SetDefaultDllDirectories"))) {
            (void)setDirs(LOAD_LIBRARY_SEARCH_SYSTEM32);
        }
        using SetProcessInfoFn = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
        if (auto setProcInfo = reinterpret_cast<SetProcessInfoFn>(
                GetProcAddress(k32, "SetProcessInformation"))) {
            PROCESS_POWER_THROTTLING_STATE state{};
            state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
            state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
            state.StateMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
            (void)setProcInfo(GetCurrentProcess(), ProcessPowerThrottling,
                              &state, static_cast<DWORD>(sizeof(state)));
        }
    }
    if(argc!=3 || wcscmp(argv[1],L"--watch")) return 2;
    auto h=reinterpret_cast<HANDLE>(wcstoull(argv[2],nullptr,10));
    auto result=coop::window_gesture::observe(h,[](WORD vk) noexcept {
        INPUT input{};
        if(vk==VK_RBUTTON || vk==VK_MBUTTON || vk==VK_LBUTTON || vk==VK_XBUTTON1 || vk==VK_XBUTTON2) {
            input.type=INPUT_MOUSE;
            input.mi.dwFlags=vk==VK_RBUTTON?MOUSEEVENTF_RIGHTUP:vk==VK_MBUTTON?MOUSEEVENTF_MIDDLEUP:
                             vk==VK_LBUTTON?MOUSEEVENTF_LEFTUP:MOUSEEVENTF_XUP;
            if(vk==VK_XBUTTON1 || vk==VK_XBUTTON2) input.mi.mouseData=vk==VK_XBUTTON1?XBUTTON1:XBUTTON2;
        } else {
            input.type=INPUT_KEYBOARD;
            input.ki.wVk=vk;
            input.ki.wScan=static_cast<WORD>(MapVirtualKeyW(vk,MAPVK_VK_TO_VSC));
            bool extended=(vk>=VK_PRIOR && vk<=VK_DELETE) || vk==VK_LWIN || vk==VK_RWIN ||
                          vk==VK_RCONTROL || vk==VK_RMENU || (vk>=VK_BROWSER_BACK && vk<=VK_LAUNCH_APP2);
            input.ki.dwFlags=KEYEVENTF_KEYUP|(extended?KEYEVENTF_EXTENDEDKEY:0);
        }
        return SendInput(1,&input,sizeof(input))==1;
    });
    CloseHandle(h);
    return result;
}
