// Purpose: Private pipe guard protocol for incomplete modifier batches
// Entry: src/guard.h
// Layer: L4 window_gesture
// Thread: UI-Thread and independent exit watcher
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <array>

namespace coop::window_gesture {
// One private byte stream per domain. Only the read endpoint is inherited.
// A broken pipe is also the signal on hard process termination.
struct KeyMask {
    std::array<BYTE,32> bytes{};
    void set(UINT vk) noexcept {
        if(vk && vk<256) bytes[vk/8]|=static_cast<BYTE>(1u<<(vk%8));
    }
    bool has(UINT vk) const noexcept {return (bytes[vk/8]&(1u<<(vk%8)))!=0;}
    bool operator==(const KeyMask&) const =default;
};
static_assert(sizeof(KeyMask)==32);
inline KeyMask pendingMask(const INPUT* up,UINT count) noexcept {
    KeyMask result;
    for(UINT i=0;i<count;++i) {
        if(up[i].type==INPUT_KEYBOARD) result.set(up[i].ki.wVk);
        else if(up[i].mi.dwFlags&MOUSEEVENTF_RIGHTUP) result.set(VK_RBUTTON);
        else if(up[i].mi.dwFlags&MOUSEEVENTF_MIDDLEUP) result.set(VK_MBUTTON);
        else if(up[i].mi.dwFlags&MOUSEEVENTF_LEFTUP) result.set(VK_LBUTTON);
        else if(up[i].mi.dwFlags&MOUSEEVENTF_XUP) {
            if(up[i].mi.mouseData&XBUTTON1) result.set(VK_XBUTTON1);
            if(up[i].mi.mouseData&XBUTTON2) result.set(VK_XBUTTON2);
        }
    }
    return result;
}
template<typename Release>
int observe(HANDLE pipe,Release release) noexcept {
    if(!pipe || GetFileType(pipe)!=FILE_TYPE_PIPE) return 32;
    KeyMask mask,next;
    DWORD n{},offset{};
    while(ReadFile(pipe,next.bytes.data()+offset,static_cast<DWORD>(sizeof(next))-offset,&n,nullptr)) {
        offset+=n;
        if(offset==sizeof(next)) {mask=next; offset=0;}
    }
    if(GetLastError()!=ERROR_BROKEN_PIPE) return 33;
    int failures=0;
    for(WORD vk=1;vk<256;++vk) if(mask.has(vk) && !release(vk)) ++failures;
    return failures;
}
enum class Source { Injection, Filter, Menu };
struct ExitGuard {
    HANDLE writer{},process{},writeEvent{};
    SRWLOCK lock=SRWLOCK_INIT;
    KeyMask mask{},sources[3]{};
    ExitGuard()=default;
    ExitGuard(const ExitGuard&)=delete;
    ExitGuard& operator=(const ExitGuard&)=delete;
    ~ExitGuard();
    bool launch(const wchar_t* executable) noexcept;
    bool prepareLocked() noexcept;
    bool prepare() noexcept;
    bool publish(KeyMask next,Source source=Source::Injection) noexcept;
    bool retireIfIdle(DWORD waitMs=200) noexcept;
};
}
