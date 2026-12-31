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
#include "St01PhysicalScope.h"

namespace coop::physical_input {
enum class Consumer { Hotkeys, Expansion, Queue, Presentation, Gesture, Count };
constexpr WORD verifier_nonce=0x701;
constexpr WORD verifier_alt_space=0x702;
constexpr DWORD maxBatch=32;
constexpr ULONG_PTR SELF_TAG=0x434f4f5053454c46ull;
constexpr DWORD selfMouseTag=DWORD(SELF_TAG&0xffffffffu);
// A separate, keyboard-only receipt state; no public input route is added.
constexpr DWORD altSpaceInputCount=4, altSpaceTagCount=6, altSpaceReceiptBytes=24;
constexpr DWORD altSpaceCodes[altSpaceInputCount]{
    VK_MENU,VK_SPACE,VK_SPACE|0x10000u,VK_MENU|0x10000u};
enum class AltMaskState : LONG { None=-1, Armed=0, Issued=1, Complete=2, Failed=3, Recording=4 };
struct Header {
    DWORD magic=0x504f4f43;
    WORD version=1,command=verifier_nonce,tool{},status{};
    DWORD sequence{},length{};
};
static_assert(sizeof(Header)==20 && sizeof(ULONG_PTR)==8);
inline bool validAltSpaceRequest(const Header& header,const void* payload,DWORD length) noexcept {
    if(header.magic!=0x504f4f43 || header.version!=1 || header.command!=verifier_alt_space ||
       header.tool || header.status || !header.sequence || !payload ||
       length!=altSpaceInputCount*sizeof(DWORD) || header.length!=length) return false;
    for(DWORD i=0;i<altSpaceInputCount;++i) {
        DWORD code{};
        memcpy(&code,static_cast<const BYTE*>(payload)+i*sizeof(DWORD),sizeof(code));
        if(code!=altSpaceCodes[i]) return false;
    }
    return true;
}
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
    // The ST01 extension shares this Host receiver lifetime and ticket lock.
    st01::Scope st01Scope;
    HANDLE parent{};
    DWORD pid{},verifierThread{};
    HWND target{};
    SRWLOCK lock=SRWLOCK_INIT;
    ULONGLONG expires{};
    DWORD count{};
    DWORD codes[maxBatch]{};
    ULONG_PTR nonce[maxBatch]{};
    LONG seen[maxBatch]{};
    LONG prefix[unsigned(Consumer::Count)]{};
    // Mask tags are evidence only, never members of codes[]/nonce[].
    ULONG_PTR maskDown{},maskUp{};
    ULONGLONG maskGeneration{},maskBeginQpc{},maskEndQpc{};
    DWORD maskInserted{},maskRecovery{};
    LONG maskState=LONG(AltMaskState::None);
    struct MaskClaimContext {
        bool required{};
        ULONGLONG generation{};
        ULONG_PTR spaceNonce{};
        HWND target{};
    };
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
    receiver.verifierThread=thread;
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
// Pure state helpers: the live caller must authenticate the verifier, target
// and desktop and hold the receiver lock (exclusive for install/clear).
// No helper below can acquire a verifier, inject an event or perform IPC.
inline LONG readMaskState(Receiver& r) noexcept {
    return InterlockedCompareExchange(&r.maskState,0,0);
}
inline LONG readSeen(Receiver& r,DWORD index) noexcept {
    return InterlockedCompareExchange(&r.seen[index],0,0);
}
inline void clearTicket(Receiver& r) noexcept {
    r.count=0;
    r.target=nullptr;
    r.expires=0;
    SecureZeroMemory(r.nonce,sizeof(r.nonce));
    ZeroMemory(r.codes,sizeof(r.codes));
    ZeroMemory(r.seen,sizeof(r.seen));
    SecureZeroMemory(r.prefix,sizeof(r.prefix));
    SecureZeroMemory(&r.maskDown,sizeof(r.maskDown));
    SecureZeroMemory(&r.maskUp,sizeof(r.maskUp));
    r.maskInserted=r.maskRecovery=0;
    r.maskBeginQpc=r.maskEndQpc=0;
    // Preserve the generation so a stale grant cannot publish into a new ticket.
    InterlockedExchange(&r.maskState,LONG(AltMaskState::None));
}
inline bool installAltSpaceTicket(Receiver& r,const DWORD* codes,DWORD count,
                                  const ULONG_PTR* tags,DWORD valueCount,HWND target,ULONGLONG now) noexcept {
    if(!codes || !tags || count!=altSpaceInputCount || valueCount!=altSpaceTagCount || !target ||
       r.count || r.target || r.expires || r.maskDown || r.maskUp ||
       readMaskState(r)!=LONG(AltMaskState::None) ||
       r.maskGeneration==~ULONGLONG(0) || now>~ULONGLONG(0)-500) return false;
    for(DWORD i=0;i<count;++i)
        if(codes[i]!=altSpaceCodes[i]) return false;
    for(DWORD i=0;i<valueCount;++i) {
        if(!tags[i] || tags[i]==SELF_TAG) return false;
        for(DWORD j=0;j<i;++j) if(tags[j]==tags[i]) return false;
    }
    // Validate the entire request before publishing anything.
    memcpy(r.codes,codes,count*sizeof(DWORD));
    memcpy(r.nonce,tags,count*sizeof(ULONG_PTR));
    ZeroMemory(r.seen,sizeof(r.seen));
    SecureZeroMemory(r.prefix,sizeof(r.prefix));
    r.maskDown=tags[count];
    r.maskUp=tags[count+1];
    ++r.maskGeneration;
    r.maskInserted=r.maskRecovery=0;
    r.maskBeginQpc=r.maskEndQpc=0;
    r.target=target;
    r.expires=now+500;
    InterlockedExchange(&r.maskState,LONG(AltMaskState::Armed));
    r.count=count;
    return true;
}
inline bool activeAltSpaceTicket(const Receiver& r,HWND target,ULONGLONG now) noexcept {
    return r.count==altSpaceInputCount && r.maskGeneration && r.maskDown && r.maskUp &&
        target && target==r.target && now<r.expires;
}
inline bool takeAltSpaceMask(Receiver& r,ULONG_PTR spaceNonce,HWND target,ULONGLONG now,
                             ULONG_PTR& down,ULONG_PTR& up,ULONGLONG& generation) noexcept {
    constexpr LONG hotkey=1L<<unsigned(Consumer::Hotkeys);
    if(!activeAltSpaceTicket(r,target,now) || spaceNonce!=r.nonce[1] ||
       r.codes[0]!=VK_MENU || r.codes[1]!=VK_SPACE ||
       !(readSeen(r,0)&hotkey) || !(readSeen(r,1)&hotkey) ||
       (readSeen(r,2)&hotkey) || (readSeen(r,3)&hotkey) ||
       InterlockedCompareExchange(&r.maskState,LONG(AltMaskState::Issued),LONG(AltMaskState::Armed))
           !=LONG(AltMaskState::Armed)) return false;
    down=r.maskDown;
    up=r.maskUp;
    generation=r.maskGeneration;
    return true;
}
// This records the actual SendInput return counts, not a claimed success.
// The transient Recording state ensures readers cannot see half a completion.
inline bool finishAltSpaceMask(Receiver& r,ULONGLONG generation,ULONG_PTR spaceNonce,HWND target,
                               ULONGLONG now,DWORD inserted,DWORD recovery,ULONGLONG begin,ULONGLONG end) noexcept {
    if(!activeAltSpaceTicket(r,target,now) || generation!=r.maskGeneration || spaceNonce!=r.nonce[1] ||
       inserted>2 || recovery>1 || (recovery && inserted!=1) || !begin || end<begin ||
       InterlockedCompareExchange(&r.maskState,LONG(AltMaskState::Recording),LONG(AltMaskState::Issued))
           !=LONG(AltMaskState::Issued)) return false;
    r.maskInserted=inserted;
    r.maskRecovery=recovery;
    r.maskBeginQpc=begin;
    r.maskEndQpc=end;
    const auto finalState=inserted==2 && !recovery ? AltMaskState::Complete : AltMaskState::Failed;
    InterlockedExchange(&r.maskState,LONG(finalState));
    return true;
}
inline bool readAltSpaceReceipt(Receiver& r,ULONGLONG generation,HWND target,ULONGLONG now,
                                BYTE* bytes,DWORD length) noexcept {
    if(!activeAltSpaceTicket(r,target,now) || generation!=r.maskGeneration ||
       !bytes || length!=altSpaceReceiptBytes) return false;
    const auto state=static_cast<AltMaskState>(readMaskState(r));
    if(state==AltMaskState::None) return false;
    BYTE snapshot[altSpaceReceiptBytes]{};
    for(DWORD i=0;i<altSpaceInputCount;++i) snapshot[i]=BYTE(readSeen(r,i));
    // Polling during the bounded write simply sees the prior Issued state.
    snapshot[4]=BYTE(state==AltMaskState::Recording ? AltMaskState::Issued : state);
    if(state==AltMaskState::Complete || state==AltMaskState::Failed) {
        snapshot[5]=BYTE(r.maskInserted);
        snapshot[6]=BYTE(r.maskRecovery);
        for(DWORD i=0;i<sizeof(ULONGLONG);++i) {
            snapshot[8+i]=BYTE(r.maskBeginQpc>>(i*8));
            snapshot[16+i]=BYTE(r.maskEndQpc>>(i*8));
        }
    }
    memcpy(bytes,snapshot,sizeof(snapshot));
    return true;
}

// Only the already attached verifier may open this exact Alt+Space extension.
// Recheck the retained process identity, original verifier thread and desktop.
inline bool altSpaceVerifierLive(const Receiver& r) noexcept {
    if(!r.parent || !r.pid || !r.verifierThread || GetProcessId(r.parent)!=r.pid ||
       WaitForSingleObject(r.parent,0)!=WAIT_TIMEOUT) return false;
    auto peer=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,r.verifierThread);
    if(!peer) return false;
    const bool owned=GetProcessIdOfThread(peer)==r.pid;
    CloseHandle(peer);
    const DWORD current=GetCurrentThreadId();
    if(!owned || !privateDesktop(current) || !privateDesktop(r.verifierThread)) return false;
    wchar_t local[96]{},remote[96]{};
    DWORD localSize{},remoteSize{};
    return GetUserObjectInformationW(GetThreadDesktop(current),UOI_NAME,local,sizeof(local),&localSize) &&
        GetUserObjectInformationW(GetThreadDesktop(r.verifierThread),UOI_NAME,remote,sizeof(remote),&remoteSize) &&
        !local[95] && !remote[95] && wcscmp(local,remote)==0;
}
inline bool altSpaceVerifierPeer(const Receiver& r,HANDLE pipe) noexcept {
    ULONG client{};
    return pipe && GetNamedPipeClientProcessId(pipe,&client) && client==r.pid && altSpaceVerifierLive(r);
}
inline bool verifierOwnsTarget(const Receiver& r,HWND target) noexcept {
    DWORD owner{};
    return target && GetWindowThreadProcessId(target,&owner) && owner==r.pid;
}
struct AltSpacePipeTicket {
    HWND target{};
    ULONGLONG generation{},expires{};
    ULONG_PTR tags[altSpaceTagCount]{};
    AltSpacePipeTicket()=default;
    AltSpacePipeTicket(const AltSpacePipeTicket&)=delete;
    AltSpacePipeTicket& operator=(const AltSpacePipeTicket&)=delete;
    ~AltSpacePipeTicket(){SecureZeroMemory(tags,sizeof(tags));}
};
inline bool armAltSpaceVerifier(HANDLE pipe,const Header& header,const void* payload,DWORD length,
                                AltSpacePipeTicket& ticket) noexcept {
    auto& r=receiver;
    if(r.st01Scope.enabled || ticket.generation || !validAltSpaceRequest(header,payload,length) || !altSpaceVerifierPeer(r,pipe))
        return false;
    const auto target=GetForegroundWindow();
    // Unlike legacy tickets, this specific probe must use the verifier anchor.
    if(!verifierOwnsTarget(r,target)) return false;
    ULONG_PTR fresh[altSpaceTagCount]{};
    struct Erase { ULONG_PTR* p; ~Erase(){SecureZeroMemory(p,sizeof(fresh));} } erase{fresh};
    if(BCryptGenRandom(nullptr,reinterpret_cast<PUCHAR>(fresh),ULONG(sizeof(fresh)),
                       BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0) return false;
    AcquireSRWLockExclusive(&r.lock);
    struct Unlock { ~Unlock(){ReleaseSRWLockExclusive(&receiver.lock);} } unlock;
    if(!altSpaceVerifierPeer(r,pipe) || !verifierOwnsTarget(r,target) || GetForegroundWindow()!=target ||
       !installAltSpaceTicket(r,altSpaceCodes,altSpaceInputCount,fresh,altSpaceTagCount,target,GetTickCount64()))
        return false;
    ticket.target=target;
    ticket.generation=r.maskGeneration;
    ticket.expires=r.expires;
    memcpy(ticket.tags,fresh,sizeof(fresh));
    return true;
}
inline bool readAltSpaceVerifierReceipt(HANDLE pipe,const AltSpacePipeTicket& ticket,
                                        BYTE* bytes,DWORD length) noexcept {
    auto& r=receiver;
    AcquireSRWLockShared(&r.lock);
    struct Unlock { ~Unlock(){ReleaseSRWLockShared(&receiver.lock);} } unlock;
    // A legitimate search surface may now be foreground. Read-only receipts
    // are still bound to the original verifier-owned target and generation.
    return ticket.expires==r.expires && altSpaceVerifierPeer(r,pipe) && verifierOwnsTarget(r,ticket.target) &&
        readAltSpaceReceipt(r,ticket.generation,ticket.target,GetTickCount64(),bytes,length);
}

inline bool arm(HANDLE pipe,const void* codes,DWORD count) noexcept {
    ULONG pid{};
    auto& r=receiver;
    if(r.st01Scope.enabled || !r.parent || !count || count>maxBatch || !GetNamedPipeClientProcessId(pipe,&pid) ||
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
    if(r.count || r.maskDown || r.maskUp) {
        ReleaseSRWLockExclusive(&r.lock);
        return false;
    }
    r.target=target;
    memcpy(r.codes,codes,count*sizeof(DWORD));
    memcpy(r.nonce,fresh,count*sizeof(ULONG_PTR));
    r.expires=GetTickCount64()+500;
    r.count=count;
    ReleaseSRWLockExclusive(&r.lock);
    return true;
}
// ST01 never calls the generic verifier nonce commands. The only request word
// selects the next fixed recipe in the original, finite ST01 sequence.
struct St01Ticket {
    HWND home{}; DWORD action{},count{},ordinal{}; ULONGLONG expires{},generation{};
    ULONG_PTR tags[8]{};
    St01Ticket()=default;
    St01Ticket(const St01Ticket&)=delete;
    ~St01Ticket(){SecureZeroMemory(tags,sizeof(tags));}
};
inline bool armSt01(HANDLE pipe,const Header& h,const void* payload,DWORD length,St01Ticket& t) noexcept {
    auto& r=receiver;auto& s=r.st01Scope;
    if(!s.enabled || !altSpaceVerifierPeer(r,pipe)) return false;
    // A recognized owner gets exactly one chance per ordinal. No fallback
    // or re-arm after a failed PREPARE, partial SEND or expired transaction.
    bool success=false;struct Abort {st01::Scope& scope;bool& ok;~Abort(){if(!ok)scope.failed=true;}} abort{s,success};
    DWORD action{};
    if(!payload || length!=sizeof(action) || h.length!=length || h.magic!=0x504f4f43 ||
       h.version!=1 || h.command!=st01::command || h.tool || h.status ||
       !h.sequence || h.sequence!=s.ordinal+1 || s.ordinal>=1022 || s.failed || t.action) return false;
    memcpy(&action,payload,sizeof(action));
    const auto recipe=st01::recipe(action);
    if(!recipe.count || !st01::validRequest(s.ordinal,h.sequence,action,length)) return false;
    ULONG_PTR fresh[8]{};
    struct Erase{ULONG_PTR* tags;~Erase(){SecureZeroMemory(tags,8*sizeof(ULONG_PTR));}} erase{fresh};
    const DWORD count=recipe.count+(action==1?2:0);
    if(count>8 || BCryptGenRandom(nullptr,reinterpret_cast<PUCHAR>(fresh),count*ULONG(sizeof(ULONG_PTR)),BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0) return false;
    if(!st01::freshTags(s.used.get(),s.usedCount,fresh,count,SELF_TAG)) return false;
    AcquireSRWLockExclusive(&r.lock);struct Unlock {~Unlock(){ReleaseSRWLockExclusive(&receiver.lock);}} unlock;
    if(r.count || r.maskDown || r.maskUp || s.failed || !st01::bindHome(s) || !altSpaceVerifierPeer(r,pipe)) return false;
    const auto now=GetTickCount64();
    if(!now || now>~ULONGLONG(0)-500) return false;
    if(action==1) {
        if(!installAltSpaceTicket(r,recipe.codes.data(),recipe.count,fresh,count,s.home,now)) return false;
        t.generation=r.maskGeneration;
    } else {
        r.target=s.home;memcpy(r.codes,recipe.codes.data(),recipe.count*sizeof(DWORD));
        memcpy(r.nonce,fresh,count*sizeof(ULONG_PTR));
        r.expires=now+500;r.count=recipe.count;
    }
    memcpy(s.used.get()+s.usedCount,fresh,count*sizeof(ULONG_PTR));s.usedCount+=count;
    memcpy(t.tags,fresh,count*sizeof(ULONG_PTR));
    t.home=s.home;t.ordinal=h.sequence;t.action=action;t.expires=r.expires;t.count=recipe.count;
    s.ordinal=h.sequence;success=true;return true;
}
inline bool st01Receipt(HANDLE pipe,const St01Ticket& t,BYTE* bytes,DWORD length) noexcept {
    auto& r=receiver;const auto& s=r.st01Scope;
    AcquireSRWLockShared(&r.lock);struct Unlock {~Unlock(){ReleaseSRWLockShared(&receiver.lock);}} unlock;
    const auto now=GetTickCount64();
    if(!bytes || !s.enabled || s.failed || !t.action || t.ordinal!=s.ordinal || t.expires!=r.expires ||
       t.home!=r.target || t.count!=r.count || now>=r.expires || !altSpaceVerifierPeer(r,pipe) ||
       !st01::ownerOfHome(s,t.home)) return false;
    if(t.action==1) return readAltSpaceReceipt(r,t.generation,t.home,now,bytes,length);
    if(length!=t.count) return false;
    for(DWORD i=0;i<length;++i) bytes[i]=BYTE(readSeen(r,i));
    return true;
}
inline bool maskOwnsTarget(const Receiver& r,HWND target) noexcept {
    // Action-time (including the final trigger); the read-only receipt uses
    // ownerOfHome separately because a legitimate new surface can be active.
    return r.st01Scope.enabled?st01::homeFront(r.st01Scope,target):verifierOwnsTarget(r,target);
}
inline void disarm() noexcept {
    auto& r=receiver;
    AcquireSRWLockExclusive(&r.lock);
    clearTicket(r);
    ReleaseSRWLockExclusive(&r.lock);
}
inline bool claim(Receiver& r,Consumer hook,ULONG_PTR tag,DWORD code,HWND target,ULONGLONG now) noexcept {
    if(!tag || tag==SELF_TAG || tag==r.maskDown || tag==r.maskUp ||
       !target || target!=r.target || now>=r.expires || hook>=Consumer::Count) return false;
    for(DWORD i=0;i<r.count;++i) {
        if(tag!=r.nonce[i] || r.codes[i]!=code) continue;
        const LONG mask=1L<<unsigned(hook);
        // The exact mask transaction cannot consume a later Hotkeys event first.
        if(r.maskDown && hook==Consumer::Hotkeys && i && !(readSeen(r,i-1)&mask)) return false;
        return !(InterlockedOr(&r.seen[i],mask)&mask);
    }
    return false;
}
inline bool claimMouse(Receiver& r,Consumer hook,ULONG_PTR extra,DWORD msg,HWND target,ULONGLONG now) noexcept {
    if(hook>=Consumer::Count) return false;
    auto& slot=r.prefix[unsigned(hook)];
    auto high=DWORD(InterlockedExchange(&slot,0));
    if(r.maskDown || !target || target!=r.target || now>=r.expires ||
       extra!=DWORD(extra) || !extra || extra==selfMouseTag)
        return false;
    if(msg==WM_MOUSEMOVE) for(DWORD i=0;i<r.count;++i) {
        if(r.codes[i]>=WM_MOUSEFIRST && r.codes[i]<=WM_MOUSELAST && extra==(r.nonce[i]>>32)) {
            InterlockedExchange(&slot,LONG(extra));
            return false;
        }
    }
    return claim(r,hook,mouseTag(extra,high),msg,target,now);
}
inline bool claimKeyboard(Receiver& r,Consumer hook,ULONG_PTR tag,DWORD code,HWND target,
                          ULONGLONG now,Receiver::MaskClaimContext* context) noexcept {
    if(context) *context={};
    const bool dedicated=r.maskDown && hook==Consumer::Hotkeys && code==VK_SPACE && tag==r.nonce[1];
    if(dedicated && !context) return false;
    if(!claim(r,hook,tag,code,target,now)) return false;
    // Called within the same shared lock as the successful claim.
    if(dedicated) *context={true,r.maskGeneration,tag,target};
    return true;
}
inline bool takeClaimedAltSpaceMask(Receiver& r,const Receiver::MaskClaimContext& context,HWND target,
                                    ULONGLONG now,ULONG_PTR& down,ULONG_PTR& up) noexcept {
    if(!context.required || context.generation!=r.maskGeneration || context.target!=target) return false;
    ULONGLONG generation{};
    return takeAltSpaceMask(r,context.spaceNonce,target,now,down,up,generation) &&
        generation==context.generation;
}
inline bool buildAltSpaceMaskPair(const Receiver::MaskClaimContext& context,ULONG_PTR down,
                                  ULONG_PTR up,INPUT (&mask)[2]) noexcept {
    if(context.required) {
        if(!context.generation || !context.spaceNonce || !context.target || !down || !up ||
           down==up || down==SELF_TAG || up==SELF_TAG || down==context.spaceNonce || up==context.spaceNonce)
            return false;
    } else {
        if(context.generation || context.spaceNonce || context.target || down || up) return false;
        down=up=SELF_TAG;
    }
    mask[0]={};
    mask[0].type=INPUT_KEYBOARD;
    mask[0].ki.wVk=0xe8;
    mask[0].ki.dwExtraInfo=down;
    mask[1]=mask[0];
    mask[1].ki.dwFlags=KEYEVENTF_KEYUP;
    mask[1].ki.dwExtraInfo=up;
    return true;
}
inline bool takeAuthenticatedAltSpaceMask(const Receiver::MaskClaimContext& context,
                                           ULONG_PTR& down,ULONG_PTR& up) noexcept {
    auto& r=receiver;
    if(!context.required || !TryAcquireSRWLockShared(&r.lock)) return false;
    struct Unlock { ~Unlock(){ReleaseSRWLockShared(&receiver.lock);} } unlock;
    return altSpaceVerifierLive(r) && maskOwnsTarget(r,context.target) &&
        GetForegroundWindow()==context.target &&
        takeClaimedAltSpaceMask(r,context,context.target,GetTickCount64(),down,up);
}
inline bool activeAltSpaceMaskGrant(const Receiver::MaskClaimContext& context,
                                   ULONG_PTR down,ULONG_PTR up) noexcept {
    auto& r=receiver;
    if(!context.required || !TryAcquireSRWLockShared(&r.lock)) return false;
    struct Unlock { ~Unlock(){ReleaseSRWLockShared(&receiver.lock);} } unlock;
    constexpr LONG bit=1L<<unsigned(Consumer::Hotkeys);
    return altSpaceVerifierLive(r) && maskOwnsTarget(r,context.target) &&
        GetForegroundWindow()==context.target && activeAltSpaceTicket(r,context.target,GetTickCount64()) &&
        context.generation==r.maskGeneration && context.spaceNonce==r.nonce[1] &&
        down==r.maskDown && up==r.maskUp && readMaskState(r)==LONG(AltMaskState::Issued) &&
        (readSeen(r,0)&bit) && (readSeen(r,1)&bit) && !(readSeen(r,2)&bit) && !(readSeen(r,3)&bit);
}
// Unlike the read-only receipt, hotkey completion must still fence the
// original foreground. A changed focus cannot authorize a later dispatch.
inline bool finishClaimedAltSpaceMask(Receiver& r,const Receiver::MaskClaimContext& context,
                                      HWND observedForeground,ULONGLONG now,DWORD inserted,DWORD recovery,
                                      ULONGLONG begin,ULONGLONG end) noexcept {
    return context.required && observedForeground==context.target &&
        finishAltSpaceMask(r,context.generation,context.spaceNonce,observedForeground,now,
                           inserted,recovery,begin,end);
}

inline bool finishAuthenticatedAltSpaceMask(const Receiver::MaskClaimContext& context,DWORD inserted,
                                            DWORD recovery,ULONGLONG begin,ULONGLONG end) noexcept {
    auto& r=receiver;
    if(!context.required || !TryAcquireSRWLockShared(&r.lock)) return false;
    struct Unlock { ~Unlock(){ReleaseSRWLockShared(&receiver.lock);} } unlock;
    // The proof must fence actual focus before the hotkey posts its command.
    // A later, legitimate foreground transition only affects receipt readout.
    return altSpaceVerifierLive(r) && maskOwnsTarget(r,context.target) &&
        finishClaimedAltSpaceMask(r,context,GetForegroundWindow(),GetTickCount64(),
                                  inserted,recovery,begin,end);
}

inline bool consume(Consumer hook,ULONG_PTR tag,DWORD code,Receiver::MaskClaimContext* context=nullptr) noexcept {
    if(context) *context={};
    auto& r=receiver;
    if(!tag || tag==SELF_TAG || !r.parent || !TryAcquireSRWLockShared(&r.lock)) return false;
    struct Unlock { ~Unlock(){ ReleaseSRWLockShared(&receiver.lock); } } unlock;
    DWORD foreground{};
    if(!r.count || !GetWindowThreadProcessId(r.target,&foreground) ||
       (r.st01Scope.enabled ? (foreground!=r.st01Scope.shellPid || !st01::homeFront(r.st01Scope,r.target)) :
        (foreground!=r.pid && foreground!=GetCurrentProcessId())) ||
       WaitForSingleObject(r.parent,0)!=WAIT_TIMEOUT || !privateDesktop(GetCurrentThreadId())) return false;
    if(r.maskDown && ((!r.st01Scope.enabled && foreground!=r.pid) || !altSpaceVerifierLive(r))) return false;
    if(code>=WM_MOUSEFIRST && code<=WM_MOUSELAST)
        return claimMouse(r,hook,tag,code,GetForegroundWindow(),GetTickCount64());
    return claimKeyboard(r,hook,tag,code,GetForegroundWindow(),GetTickCount64(),context);
}
inline bool keyboard(Consumer consumer,const KBDLLHOOKSTRUCT& key,Receiver::MaskClaimContext* context=nullptr) noexcept {
    if(context) *context={};
    if(key.dwExtraInfo==SELF_TAG || (key.flags&LLKHF_LOWER_IL_INJECTED)) return false;
    return !(key.flags&LLKHF_INJECTED) ||
        consume(consumer,key.dwExtraInfo,keyboardCode(key.vkCode,(key.flags&LLKHF_UP)!=0),context);
}
inline bool mouse(Consumer consumer,const MSLLHOOKSTRUCT& action,WPARAM msg) noexcept {
    if(action.dwExtraInfo==SELF_TAG || action.dwExtraInfo==selfMouseTag || (action.flags&LLMHF_LOWER_IL_INJECTED)) return false;
    return !(action.flags&LLMHF_INJECTED) || consume(consumer,action.dwExtraInfo,DWORD(msg));
}
}
