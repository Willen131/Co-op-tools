// Purpose: authenticate the optional WU02 synthetic picker fixture across nested jobs.
// Entry: bind once from the explicit verifier launch; verdict on every armed request.
// Scope: pinned Python controller, pinned native parent, immutable launch relationships.
// Thread: host startup and picker STA only; no hooks, timers, IPC or desktop capture.
// Ownership: two inherited query-only handles; verifier handle borrowed for its host lifetime.
// Failure: incomplete identity, unrelated peer, stale birth, or ambiguous job refuses evidence.
#pragma once
#include "src/internal.h"
#include <array>
#include <filesystem>
#include <tlhelp32.h>

namespace coop::dev_inspector::picker_scope {
struct Facts {
    DWORD peer, pinned;
    uint64_t born, pinnedBorn;
    bool samePrincipal, direct, nested, chain, outer, canvas;
};
constexpr std::string_view verdict(const Facts &f) noexcept {
    if (!f.peer || f.peer != f.pinned || !f.born || f.born != f.pinnedBorn || !f.samePrincipal)
        return "identity";
    // The stronger WU02 launch scope is mandatory for any product-canvas
    // evidence. U4 scalar evidence alone retains the original direct path.
    if (f.canvas != f.nested) return "scope";
    if (f.nested) return f.chain && f.outer ? "nested" : "scope";
    return f.direct ? "direct" : "scope";
}
inline uint64_t born(HANDLE p) noexcept {
    FILETIME a{}, b{}, c{}, d{};
    return p && GetProcessTimes(p,&a,&b,&c,&d) ? (uint64_t(a.dwHighDateTime)<<32)|a.dwLowDateTime : 0;
}
inline bool live(HANDLE p) noexcept { return p && WaitForSingleObject(p,0)==WAIT_TIMEOUT; }
inline bool member(HANDLE p,HANDLE j,bool expected=true) noexcept {
    BOOL yes{};
    return p && j && IsProcessInJob(p,j,&yes) && (yes!=FALSE)==expected;
}
inline bool kills(HANDLE j) noexcept {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    return j && QueryInformationJobObject(j,JobObjectExtendedLimitInformation,&info,sizeof(info),nullptr) &&
           (info.BasicLimitInformation.LimitFlags&JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE);
}
inline bool samePrincipal(HANDLE candidate) noexcept {
    HANDLE a{}, b{};
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&a)) return false;
    Handle host(a);
    if (!OpenProcessToken(candidate,TOKEN_QUERY,&b)) return false;
    Handle peer(b);
    DWORD ours{}, theirs{}, bytes{};
    if (!GetTokenInformation(a,TokenSessionId,&ours,sizeof(ours),&bytes) ||
        !GetTokenInformation(b,TokenSessionId,&theirs,sizeof(theirs),&bytes) || !ours || ours!=theirs)
        return false;
    for (auto kind : {TokenUser,TokenIntegrityLevel}) {
        // Both TOKEN_USER::User and TOKEN_MANDATORY_LABEL::Label are SID_AND_ATTRIBUTES.
        struct SidBuffer { SID_AND_ATTRIBUTES field{}; BYTE sid[SECURITY_MAX_SID_SIZE]{}; };
        SidBuffer x{}, y{};
        if (!GetTokenInformation(a,kind,&x,sizeof(x),&bytes) || !GetTokenInformation(b,kind,&y,sizeof(y),&bytes) ||
            !IsValidSid(x.field.Sid) || !IsValidSid(y.field.Sid) || !EqualSid(x.field.Sid,y.field.Sid)) return false;
    }
    return true;
}
inline std::filesystem::path processImage(HANDLE process) {
    std::wstring path(32768,L'\0');
    DWORD count=static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process,0,path.data(),&count) || !count) return {};
    path.resize(count);
    return path;
}
inline bool exactChain(DWORD host,DWORD bridge,DWORD owner) noexcept {
    if (!host || !bridge || !owner || host==bridge || host==owner || bridge==owner) return false;
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
    if (snapshot.get()==INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W p{}; p.dwSize=sizeof(p);
    bool first{}, second{};
    if (Process32FirstW(snapshot.get(),&p)) do {
        if (p.th32ProcessID==host) first=p.th32ParentProcessID==bridge;
        if (p.th32ProcessID==bridge) second=p.th32ParentProcessID==owner;
        if (first && second) return true;
    } while (Process32NextW(snapshot.get(),&p));
    return false;
}
struct Scope {
    Handle owner,outer;
    HANDLE bridge{};
    DWORD pid{}, bridgePid{};
    uint64_t birth{}, bridgeBirth{}, hostBirth{};
    bool active() const noexcept { return bool(owner); }
    bool chainLive() const noexcept {
        return live(owner.get()) && live(bridge) && GetProcessId(owner.get())==pid && GetProcessId(bridge)==bridgePid &&
               born(owner.get())==birth && born(bridge)==bridgeBirth && born(GetCurrentProcess())==hostBirth;
    }
    bool exactOuter() const noexcept {
        return member(owner.get(),outer.get()) && member(bridge,outer.get()) && member(GetCurrentProcess(),outer.get());
    }
};
inline Scope controllerScope;
inline bool authenticatePickerScope(HANDLE bridge,HANDLE inner,HANDLE controller,HANDLE outer) noexcept {
    try {
        if (controllerScope.active()) return false;
        const std::array objects{bridge,inner,controller,outer};
        for (size_t i=0;i<objects.size();++i) {
            if (!objects[i] || objects[i]==INVALID_HANDLE_VALUE ||
                std::find(objects.begin(),objects.begin()+i,objects[i])!=objects.begin()+i) return false;
        }
        // Never let the optional capabilities propagate into GPUI or other products.
        if (!SetHandleInformation(controller,HANDLE_FLAG_INHERIT,0) ||
            !SetHandleInformation(outer,HANDLE_FLAG_INHERIT,0)) return false;
        Scope s;
        s.owner.reset(controller); s.outer.reset(outer); s.bridge=bridge;
        s.pid=GetProcessId(controller); s.bridgePid=GetProcessId(bridge);
        s.birth=born(controller); s.bridgeBirth=born(bridge); s.hostBirth=born(GetCurrentProcess());
        const auto exe=processImage(bridge), py=processImage(controller).filename();
        if (_wcsicmp(exe.c_str(),LR"(F:\Co-op tools\.build\wu02\native\coop_physical_verifier.exe)") ||
            (_wcsicmp(py.c_str(),L"python.exe") && _wcsicmp(py.c_str(),L"python3.exe")) ||
            !s.birth || s.birth>s.bridgeBirth || s.bridgeBirth>s.hostBirth || !s.chainLive() ||
            !exactChain(GetCurrentProcessId(),s.bridgePid,s.pid) || !s.exactOuter() || !kills(inner) || !kills(outer) ||
            !member(GetCurrentProcess(),inner) || !member(bridge,inner,false) || !member(controller,inner,false) ||
            !samePrincipal(controller) || !samePrincipal(bridge)) return false;
        controllerScope=std::move(s);
        return true;
    } catch (...) { return false; }
}
inline DWORD st01ControllerPid(DWORD host, DWORD bridge) noexcept {
    if (!host || !bridge || host == bridge) return 0;
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snapshot.get() == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W p{};
    p.dwSize = sizeof(p);
    bool hostChild{};
    DWORD owner{};
    if (Process32FirstW(snapshot.get(), &p)) do {
        if (p.th32ProcessID == host) hostChild = p.th32ParentProcessID == bridge;
        if (p.th32ProcessID == bridge) owner = p.th32ParentProcessID;
        if (hostChild && owner) break;
    } while (Process32NextW(snapshot.get(), &p));
    return hostChild && owner && owner != host && owner != bridge ? owner : 0;
}
struct St01Scope {
    Handle owner;
    HANDLE bridge{}, inner{}, outer{};
    DWORD ownerPid{}, bridgePid{};
    uint64_t ownerBirth{}, bridgeBirth{}, hostBirth{};
    bool active() const noexcept { return owner && bridge && inner && outer; }
    bool matchesController(DWORD candidatePid, HANDLE peerProcess) const noexcept {
        return active() && candidatePid == ownerPid && peerProcess &&
               live(owner.get()) && live(bridge) &&
               GetProcessId(owner.get()) == ownerPid && GetProcessId(bridge) == bridgePid &&
               born(owner.get()) == ownerBirth && born(peerProcess) == ownerBirth &&
               born(bridge) == bridgeBirth && born(GetCurrentProcess()) == hostBirth &&
               member(GetCurrentProcess(), inner) && member(GetCurrentProcess(), outer) &&
               member(bridge, outer) && member(bridge, inner, false) &&
               member(owner.get(), outer) && member(owner.get(), inner, false);
    }
};
inline St01Scope st01Scope;
inline bool authenticateSt01PickerScope(HANDLE bridge, HANDLE inner, HANDLE outer) noexcept {
    try {
        if (st01Scope.active() || controllerScope.active()) return false;
        const std::array objects{bridge, inner, outer};
        for (size_t i = 0; i < objects.size(); ++i) {
            if (!objects[i] || objects[i] == INVALID_HANDLE_VALUE ||
                std::find(objects.begin(), objects.begin() + i, objects[i]) != objects.begin() + i) return false;
        }
        St01Scope s;
        s.bridge = bridge; s.inner = inner; s.outer = outer;
        s.bridgePid = GetProcessId(bridge);
        s.bridgeBirth = born(bridge);
        s.hostBirth = born(GetCurrentProcess());
        s.ownerPid = st01ControllerPid(GetCurrentProcessId(), s.bridgePid);
        if (!s.ownerPid) return false;
        s.owner.reset(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, s.ownerPid));
        s.ownerBirth = born(s.owner.get());
        const auto exe = processImage(bridge), py = processImage(s.owner.get()).filename();
        if (_wcsicmp(exe.c_str(), LR"(F:\Co-op tools\.build\u4soak\physical\coop_physical_verifier.exe)") ||
            (_wcsicmp(py.c_str(), L"python.exe") && _wcsicmp(py.c_str(), L"python3.exe")) ||
            !s.bridgePid || !s.ownerBirth || !s.bridgeBirth || !s.hostBirth ||
            s.ownerBirth > s.bridgeBirth || s.bridgeBirth > s.hostBirth ||
            !live(s.owner.get()) || !live(bridge) || GetProcessId(s.owner.get()) != s.ownerPid ||
            !kills(inner) || !kills(outer) || !member(GetCurrentProcess(), inner) ||
            !member(GetCurrentProcess(), outer) || !member(bridge, outer) ||
            !member(bridge, inner, false) || !member(s.owner.get(), outer) ||
            !member(s.owner.get(), inner, false) || !samePrincipal(bridge) || !samePrincipal(s.owner.get()))
            return false;
        st01Scope = std::move(s);
        return true;
    } catch (...) { return false; }
}
} // namespace coop::dev_inspector::picker_scope
