// Purpose: one-use Kernel.v1 input tickets on a supervised desktop.
// Entry: attach, arm, keyboard, mouse
// Layer: L3
// Thread: one pipe worker and independent low-level hook threads
// Ownership: inherited query-only handles live until the host exits
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <cwchar>

namespace coop::physical_input {
enum class Consumer { Hotkeys, Expansion, Queue, Presentation, Gesture, Count };
constexpr WORD verifier_nonce=0x701;
constexpr DWORD maxBatch=32;
constexpr ULONG_PTR SELF_TAG=0x434f4f5053454c46ull;
constexpr DWORD selfMouseTag=DWORD(SELF_TAG&0xffffffffu);
struct Header {
    DWORD magic=0x504f4f43;
    WORD version=1,command=verifier_nonce,tool{},status{};
    DWORD sequence{},length{};
};
static_assert(sizeof(Header)==20 && sizeof(ULONG_PTR)==8);
inline bool privateDesktop(DWORD thread) noexcept {
    wchar_t name[96]{};
    DWORD size{};
    BOOL active{};
    auto desktop=GetThreadDesktop(thread);
    return desktop && GetUserObjectInformationW(desktop,UOI_NAME,name,sizeof(name),&size)
        && wcsncmp(name,L"CoopSoak-{",10)==0
        && GetUserObjectInformationW(desktop,UOI_IO,&active,sizeof(active),&size) && active;
}
struct Receiver {
    HANDLE parent{};
    DWORD pid{};
    HWND target{};
    SRWLOCK lock=SRWLOCK_INIT;
    ULONGLONG expires{};
    DWORD count{};
    DWORD codes[maxBatch]{};
    ULONG_PTR nonce[maxBatch]{};
    LONG seen[maxBatch]{};
    LONG prefix[unsigned(Consumer::Count)]{};
    ~Receiver() { if(parent) CloseHandle(parent); }
};
inline Receiver receiver;
inline bool attach(HANDLE parent,HANDLE job,DWORD thread) noexcept {
    if (!privateDesktop(GetCurrentThreadId()) || !thread || receiver.parent) return false;
    BOOL member{};
    auto pid=GetProcessId(parent);
    auto peer=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,thread);
    const bool owned=peer && GetProcessIdOfThread(peer)==pid;
    if(peer) CloseHandle(peer);
    wchar_t path[32768]{};
    DWORD length=32768;
    if (!pid || !owned || !privateDesktop(thread) || WaitForSingleObject(parent,0)!=WAIT_TIMEOUT ||
        !IsProcessInJob(GetCurrentProcess(),job,&member) || !member ||
        !QueryFullProcessImageNameW(parent,0,path,&length)) return false;
    auto base=wcsrchr(path,L'\\');
    if (!base || _wcsicmp(base+1,L"coop_physical_verifier.exe") ||
        !SetHandleInformation(parent,HANDLE_FLAG_INHERIT,0)) return false;
    CloseHandle(job);
    receiver.parent=parent;
    receiver.pid=pid;
    return true;
}
inline DWORD keyboardCode(DWORD key,bool up) noexcept {
    if (key==VK_LSHIFT || key==VK_RSHIFT) key=VK_SHIFT;
    if (key==VK_LCONTROL || key==VK_RCONTROL) key=VK_CONTROL;
    if (key==VK_LMENU || key==VK_RMENU) key=VK_MENU;
    return key | (up ? 0x10000u : 0u);
}
inline bool validCode(DWORD code) noexcept {
    return (code && (code&~0x10000u)>0 && (code&~0x10000u)<256 && (code&255)!=VK_PACKET) ||
        code==WM_MOUSEMOVE || code==WM_MOUSEWHEEL || code==WM_LBUTTONDOWN ||
        code==WM_LBUTTONUP || code==WM_RBUTTONDOWN || code==WM_RBUTTONUP;
}
// Mouse hooks receive only 32 bits of extra info. The preceding zero-distance
// move carries the upper half. Both events use Windows' own input clock.
inline ULONG_PTR mouseTag(ULONG_PTR extra,DWORD prefix) noexcept {
    if (!prefix || prefix==selfMouseTag || extra!=DWORD(extra) || !extra || extra==selfMouseTag) return 0;
    return (ULONG_PTR(prefix)<<32)|extra;
}
inline bool arm(HANDLE pipe,const void* codes,DWORD count) noexcept {
    ULONG pid{};
    auto& r=receiver;
    if(!r.parent || !count || count>maxBatch || !GetNamedPipeClientProcessId(pipe,&pid) ||
       pid!=r.pid || WaitForSingleObject(r.parent,0)!=WAIT_TIMEOUT || !privateDesktop(GetCurrentThreadId()))
        return false;
    DWORD owner{};
    auto target=GetForegroundWindow();
    if(!GetWindowThreadProcessId(target,&owner) || (owner!=pid && owner!=GetCurrentProcessId())) return false;
    ULONG_PTR fresh[maxBatch]{};
    struct Erase { ULONG_PTR* p; ~Erase(){SecureZeroMemory(p,sizeof(fresh));} } erase{fresh};
    if(BCryptGenRandom(nullptr,reinterpret_cast<PUCHAR>(fresh),count*ULONG(sizeof(ULONG_PTR)),
                       BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0) return false;
    for(DWORD i=0;i<count;++i) {
        DWORD code{};
        memcpy(&code,static_cast<const BYTE*>(codes)+i*sizeof(code),sizeof(code));
        if(!validCode(code) || !fresh[i] || fresh[i]==SELF_TAG) return false;
        if(code>=WM_MOUSEFIRST && code<=WM_MOUSELAST) {
            auto hi=DWORD(fresh[i]>>32),lo=DWORD(fresh[i]);
            if(mouseTag(lo,hi)!=fresh[i] || lo==hi) return false;
            for(DWORD j=0;j<i;++j)
                if(hi==DWORD(fresh[j]>>32) || hi==DWORD(fresh[j]) || lo==DWORD(fresh[j]>>32)) return false;
        }
        for(DWORD j=0;j<i;++j) if(fresh[i]==fresh[j]) return false;
    }
    AcquireSRWLockExclusive(&r.lock);
    r.target=target;
    memcpy(r.codes,codes,count*sizeof(DWORD));
    memcpy(r.nonce,fresh,count*sizeof(ULONG_PTR));
    r.expires=GetTickCount64()+500;
    r.count=count;
    ReleaseSRWLockExclusive(&r.lock);
    return true;
}
inline void disarm() noexcept {
    auto& r=receiver;
    AcquireSRWLockExclusive(&r.lock);
    r.count=0;
    r.target=nullptr;
    r.expires=0;
    SecureZeroMemory(r.nonce,sizeof(r.nonce));
    ZeroMemory(r.codes,sizeof(r.codes));
    ZeroMemory(r.seen,sizeof(r.seen));
    SecureZeroMemory(r.prefix,sizeof(r.prefix));
    ReleaseSRWLockExclusive(&r.lock);
}
inline bool claim(Receiver& r,Consumer hook,ULONG_PTR tag,DWORD code,HWND target,ULONGLONG now) noexcept {
    if(!tag || tag==SELF_TAG || !target || target!=r.target || now>=r.expires || hook>=Consumer::Count) return false;
    for(DWORD i=0;i<r.count;++i) {
        if(tag!=r.nonce[i] || r.codes[i]!=code) continue;
        const LONG mask=1L<<unsigned(hook);
        return !(InterlockedOr(&r.seen[i],mask)&mask);
    }
    return false;
}
inline bool claimMouse(Receiver& r,Consumer hook,ULONG_PTR extra,DWORD msg,HWND target,ULONGLONG now) noexcept {
    if(hook>=Consumer::Count) return false;
    auto& slot=r.prefix[unsigned(hook)];
    auto high=DWORD(InterlockedExchange(&slot,0));
    if(!target || target!=r.target || now>=r.expires || extra!=DWORD(extra) || !extra || extra==selfMouseTag)
        return false;
    if(msg==WM_MOUSEMOVE) for(DWORD i=0;i<r.count;++i) {
        if(r.codes[i]>=WM_MOUSEFIRST && r.codes[i]<=WM_MOUSELAST && extra==(r.nonce[i]>>32)) {
            InterlockedExchange(&slot,LONG(extra));
            return false;
        }
    }
    return claim(r,hook,mouseTag(extra,high),msg,target,now);
}
inline bool consume(Consumer hook,ULONG_PTR tag,DWORD code) noexcept {
    auto& r=receiver;
    if(!tag || tag==SELF_TAG || !r.parent || !TryAcquireSRWLockShared(&r.lock)) return false;
    struct Unlock { ~Unlock(){ ReleaseSRWLockShared(&receiver.lock); } } unlock;
    DWORD foreground{};
    if(!r.count || !GetWindowThreadProcessId(r.target,&foreground) ||
       (foreground!=r.pid && foreground!=GetCurrentProcessId()) ||
       WaitForSingleObject(r.parent,0)!=WAIT_TIMEOUT || !privateDesktop(GetCurrentThreadId())) return false;
    if(code>=WM_MOUSEFIRST && code<=WM_MOUSELAST)
        return claimMouse(r,hook,tag,code,GetForegroundWindow(),GetTickCount64());
    return claim(r,hook,tag,code,GetForegroundWindow(),GetTickCount64());
}
inline bool keyboard(Consumer consumer,const KBDLLHOOKSTRUCT& key) noexcept {
    if(key.dwExtraInfo==SELF_TAG || (key.flags&LLKHF_LOWER_IL_INJECTED)) return false;
    return !(key.flags&LLKHF_INJECTED) ||
        consume(consumer,key.dwExtraInfo,keyboardCode(key.vkCode,(key.flags&LLKHF_UP)!=0));
}
inline bool mouse(Consumer consumer,const MSLLHOOKSTRUCT& action,WPARAM msg) noexcept {
    if(action.dwExtraInfo==SELF_TAG || action.dwExtraInfo==selfMouseTag || (action.flags&LLMHF_LOWER_IL_INJECTED)) return false;
    return !(action.flags&LLMHF_INJECTED) || consume(consumer,action.dwExtraInfo,DWORD(msg));
}
}
