// Purpose: constrain the opt-in ST01 receiver to its own staged host and real GPUI Home.
// Entry: attach once at startup, retainShell on actual child creation, bindHome before a fixed ticket.
// Scope: private active CoopSoak desktop, exact native owner and nested kill-on-close Jobs.
// Ownership: process-lifetime query handles; no target or input supplied by a pipe peer.
// Failure: any identity change, replacement, unexpected recipe or sequence refuses authorization.
// Thread: host startup/child publication, then existing Receiver lock around ticket and Home state.
#pragma once
#include <windows.h>
#include <tlhelp32.h>
#include <array>
#include <atomic>
#include <string>
#include <string_view>
#include <memory>
#include <new>

namespace coop::physical_input::st01 {
// This QA opt-in does not trust a suffix on a relocatable install. Its one
// development root matches the verifier; unsigned same-user build tools are
// trusted, not an Authenticode or same-account tamper-resistance boundary.
inline constexpr wchar_t fixedRoot[]=LR"(F:\Co-op tools)";
inline constexpr WORD command=0x703;
struct Plan { DWORD count{}; std::array<DWORD,8> codes{}; };
constexpr Plan recipe(DWORD action) noexcept {
    constexpr DWORD up=0x10000;
    switch(action) {
    case 1:return {4,{VK_MENU,VK_SPACE,VK_SPACE|up,VK_MENU|up}};
    case 2:return {2,{VK_F1,VK_F1|up}};
    case 3:return {2,{VK_F3,VK_F3|up}};
    case 4:return {8,{VK_CONTROL,VK_MENU,VK_SHIFT,'C','C'|up,VK_SHIFT|up,VK_MENU|up,VK_CONTROL|up}};
    case 5:return {4,{VK_MENU,'V','V'|up,VK_MENU|up}};
    case 6:return {4,{VK_MENU,'X','X'|up,VK_MENU|up}};
    case 7:return {4,{VK_CONTROL,'K','K'|up,VK_CONTROL|up}};
    case 8:return {6,{VK_F3,VK_F3|up,VK_MENU,'V','V'|up,VK_MENU|up}};
    default:return {};
    }
}
constexpr DWORD expectedAction(DWORD ordinal) noexcept {
    if(!ordinal || ordinal>1022) return 0;
    if(ordinal<=2) return ordinal==1?6:1;
    constexpr DWORD cycle[]{2,5,3,4,7,1};
    const DWORD index=ordinal-3, within=index%51;
    return within==50?8:cycle[((index/51)*50+within)%6];
}
inline bool validDesktop(std::wstring_view s) noexcept {
    if(s.size()!=47 || !s.starts_with(L"CoopSoak-{") || s.back()!=L'}') return false;
    for(size_t i=0;i<36;++i) {
        const auto ch=s[10+i];
        if(i==8 || i==13 || i==18 || i==23) { if(ch!=L'-') return false; }
        else if(!(ch>=L'0' && ch<=L'9') && !(ch>=L'A' && ch<=L'F')) return false;
    }
    return true;
}
inline bool eq(std::wstring_view a,std::wstring_view b) noexcept {
    return a.size()==b.size() && a.size()<32768 && CompareStringOrdinal(a.data(),int(a.size()),b.data(),int(b.size()),TRUE)==CSTR_EQUAL;
}
inline bool validPaths(const std::wstring& host,const std::wstring& owner,const std::wstring& desk) {
    const auto base=std::wstring(fixedRoot)+LR"(\.build\u4soak\)";
    return validDesktop(desk) && eq(host,base+desk+LR"(\CoopTools.exe)") &&
        eq(owner,base+LR"(physical\coop_physical_verifier.exe)");
}
struct LaunchFacts {
    DWORD owner,host,parent,tidOwner,ownerSession,hostSession;
    ULONGLONG ownerBorn,hostBorn;
    bool ownerOuter,ownerInner,hostInner,hostOuter,innerKills,outerKills,ownerLive,privatePeer,paths;
};
constexpr bool validLaunch(const LaunchFacts& f) noexcept {
    return f.owner && f.host && f.owner!=f.host && f.owner==f.parent && f.owner==f.tidOwner &&
        f.ownerSession && f.ownerSession==f.hostSession && f.ownerBorn && f.ownerBorn<=f.hostBorn &&
        f.ownerOuter && !f.ownerInner && f.hostInner && f.hostOuter && f.innerKills && f.outerKills &&
        f.ownerLive && f.privatePeer && f.paths;
}
constexpr bool validRequest(DWORD previous,DWORD seq,DWORD action,DWORD bytes) noexcept {
    return previous<1022 && seq==previous+1 && action && expectedAction(seq)==action && bytes==sizeof(DWORD);
}
struct ShellFacts { DWORD host,pid,parent; ULONGLONG hostBorn,childBorn; bool live,inner,outer,image; };
constexpr bool validShell(const ShellFacts& f) noexcept {
    return f.host && f.pid && f.pid!=f.host && f.parent==f.host && f.hostBorn && f.childBorn>=f.hostBorn &&
        f.live && f.inner && f.outer && f.image;
}
inline bool validHome(HWND home,HWND front,HWND active,HWND focus,HWND capture,HWND menu,HWND moving,
                      DWORD flags,bool visible,bool iconic,bool identity) noexcept {
    return identity && home && home==front && home==active && home==focus && !capture && !menu && !moving &&
        !(flags&0x1e) && visible && !iconic;
}
inline bool freshTags(const ULONG_PTR* used,size_t old,const ULONG_PTR* tags,DWORD count,ULONG_PTR reserved) noexcept {
    if(!used || !tags || !count || count>8 || old>8*1022-count) return false;
    for(DWORD i=0;i<count;++i) {
        if(!tags[i] || tags[i]==reserved) return false;
        for(size_t j=0;j<old;++j) if(used[j]==tags[i]) return false;
        for(DWORD j=0;j<i;++j) if(tags[j]==tags[i]) return false;
    }
    return true;
}
inline ULONGLONG birth(HANDLE h) noexcept {
    FILETIME a{},b{},c{},d{};
    return h && GetProcessTimes(h,&a,&b,&c,&d)?(ULONGLONG(a.dwHighDateTime)<<32)|a.dwLowDateTime:0;
}
inline DWORD creator(DWORD id) noexcept {
    auto snap=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snap==INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W row{};row.dwSize=sizeof(row);
    DWORD pid{};
    if(Process32FirstW(snap,&row)) do {if(row.th32ProcessID==id){pid=row.th32ParentProcessID;break;}} while(Process32NextW(snap,&row));
    CloseHandle(snap);return pid;
}
inline std::wstring image(HANDLE h,DWORD flag=0) {
    std::wstring result(32768,L'\0');DWORD n=DWORD(result.size());
    if(!h || !QueryFullProcessImageNameW(h,flag,result.data(),&n) || !n || n>=result.size()) return {};
    result.resize(n);return result;
}
inline bool activeDesk(DWORD tid,const std::wstring& expected) noexcept {
    auto h=GetThreadDesktop(tid);wchar_t text[96]{};DWORD bytes{};BOOL active{};
    return h && GetUserObjectInformationW(h,UOI_NAME,text,sizeof(text),&bytes) && bytes>=sizeof(wchar_t) &&
        bytes<=sizeof(text) && text[95]==0 && expected==text &&
        GetUserObjectInformationW(h,UOI_IO,&active,sizeof(active),&bytes) && active;
}
inline bool member(HANDLE p,HANDLE j,bool want=true) noexcept {
    BOOL result{};return p && j && IsProcessInJob(p,j,&result) && (result!=FALSE)==want;
}
inline bool kills(HANDLE j) noexcept {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    return j && QueryInformationJobObject(j,JobObjectExtendedLimitInformation,&limits,sizeof(limits),nullptr) &&
        (limits.BasicLimitInformation.LimitFlags&JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE);
}
inline bool live(HANDLE h) noexcept {return h && WaitForSingleObject(h,0)==WAIT_TIMEOUT;}
struct Scope {
    bool enabled{};std::atomic_bool failed{};
    HANDLE owner{},ownerThread{},inner{},outer{},shellThread{};
    std::atomic<HANDLE> shell{};
    DWORD ownerPid{},ownerTid{},shellPid{},shellTid{},ordinal{};
    ULONGLONG ownerBorn{},hostBorn{},shellBorn{};
    HWND home{};
    std::unique_ptr<ULONG_PTR[]> used;size_t usedCount{};
    std::wstring desk,hostImage;std::array<HANDLE,8> pins{};
    ~Scope(){
        if(used) SecureZeroMemory(used.get(),usedCount*sizeof(ULONG_PTR));
        for(auto h:pins) if(h) CloseHandle(h);
        for(HANDLE h:{ownerThread,inner,outer,shell.load(),shellThread}) if(h) CloseHandle(h);
    }
};
struct WaitSet {
    std::array<HANDLE,3> signals{};
    DWORD count{},wakeIndex{},settingsIndex{};
    bool hasOwner{},hasSettings{};
};
inline WaitSet waitSet(HANDLE owner,HANDLE wake,HANDLE settings) noexcept {
    WaitSet result;
    if(owner) {result.hasOwner=true;result.signals[result.count++]=owner;}
    result.wakeIndex=result.count;result.signals[result.count++]=wake;
    result.settingsIndex=result.count;
    if(settings) {result.hasSettings=true;result.signals[result.count++]=settings;}
    return result;
}
// Pins are acquired top-down. Reject links and junctions before descending;
// no descendant or PE can be renamed/replaced until all tests end.
inline bool canonicalNode(const std::wstring& expected,const std::wstring& final,DWORD attrs,DWORD links,bool dir) {
    return !expected.empty() && final.size()==expected.size()+4 && final.starts_with(LR"(\\?\)") &&
        eq(std::wstring_view(final).substr(4),expected) && !(attrs&FILE_ATTRIBUTE_REPARSE_POINT) &&
        bool(attrs&FILE_ATTRIBUTE_DIRECTORY)==dir && (dir || links==1);
}
inline std::wstring finalName(HANDLE h,DWORD volume) {
    std::wstring result(32768,L'\0');
    const auto n=GetFinalPathNameByHandleW(h,result.data(),DWORD(result.size()),volume|FILE_NAME_NORMALIZED);
    if(!n || n>=result.size()) return {};
    result.resize(n);return result;
}
inline bool pinNode(const std::wstring& path,bool dir,HANDLE& slot) {
    if(slot) return false;
    auto h=CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,dir?FILE_SHARE_READ|FILE_SHARE_WRITE:FILE_SHARE_READ,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|(dir?FILE_FLAG_BACKUP_SEMANTICS:0),nullptr);
    if(h==INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(h,&info) || !canonicalNode(path,finalName(h,VOLUME_NAME_DOS),
        info.dwFileAttributes,info.nNumberOfLinks,dir)) {CloseHandle(h);return false;}
    slot=h;return true;
}
inline bool imageMatchesPin(HANDLE proc,HANDLE pin) {
    if(!pin) return false;
    const auto kernelName=image(proc,PROCESS_NAME_NATIVE),node=finalName(pin,VOLUME_NAME_NT);
    BY_HANDLE_FILE_INFORMATION data{};
    return !kernelName.empty() && !node.empty() && eq(kernelName,node) && GetFileInformationByHandle(pin,&data) &&
        data.nNumberOfLinks==1 && !(data.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT));
}
inline bool pinLaunch(Scope& s,HANDLE owner,const std::wstring& desk) {
    auto& locks=s.pins;
    const auto root=std::wstring(fixedRoot),build=root+LR"(\.build)",soak=build+LR"(\u4soak)";
    const auto native=soak+LR"(\physical)",stage=soak+L"\\"+desk;
    return pinNode(root,true,locks[0]) && pinNode(build,true,locks[1]) && pinNode(soak,true,locks[2]) &&
        pinNode(native,true,locks[3]) && pinNode(stage,true,locks[4]) &&
        pinNode(native+LR"(\coop_physical_verifier.exe)",false,locks[5]) &&
        pinNode(stage+LR"(\CoopTools.exe)",false,locks[6]) && pinNode(stage+LR"(\CoopTools_GpuiShell.exe)",false,locks[7]) &&
        imageMatchesPin(owner,locks[5]) && imageMatchesPin(GetCurrentProcess(),locks[6]);
}
inline bool attach(Scope& s,HANDLE p,HANDLE inner,HANDLE outer,DWORD tid) {
    if(s.enabled || !p || !inner || !outer || p==inner || p==outer || inner==outer || !tid) return false;
    const auto pid=GetProcessId(p),host=GetCurrentProcessId();
    DWORD ps{},hs{};
    wchar_t name[96]{},station[32]{};DWORD n{};
    if(!GetUserObjectInformationW(GetProcessWindowStation(),UOI_NAME,station,sizeof(station),&n) || _wcsicmp(station,L"WinSta0")) return false;
    if(!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,name,sizeof(name),&n) ||
        !validDesktop(name) || !ProcessIdToSessionId(pid,&ps) || !ProcessIdToSessionId(host,&hs)) return false;
    const auto selfImage=image(GetCurrentProcess()), ownerImage=image(p);
    const auto pb=birth(p),hb=birth(GetCurrentProcess());
    auto thread=OpenThread(THREAD_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,tid);
    if(!thread) return false;
    bool ok=validLaunch({pid,host,creator(host),GetProcessIdOfThread(thread),ps,hs,pb,hb,
        member(p,outer),!member(p,inner,false),member(GetCurrentProcess(),inner),member(GetCurrentProcess(),outer),
        kills(inner),kills(outer),live(p)&&live(thread),activeDesk(tid,name)&&activeDesk(GetCurrentThreadId(),name),
        validPaths(selfImage,ownerImage,name)});
    for(auto h:{p,inner,outer}) {
        DWORD flags{};
        ok=ok && GetHandleInformation(h,&flags) && (flags&HANDLE_FLAG_INHERIT) && SetHandleInformation(h,HANDLE_FLAG_INHERIT,0);
    }
    if(ok) ok=pinLaunch(s,p,name);
    if(ok) s.used.reset(new(std::nothrow) ULONG_PTR[8*1022]{});
    if(!ok || !s.used){CloseHandle(thread);return false;}
    s.hostImage=selfImage;s.desk=name;s.owner=p;s.inner=inner;s.outer=outer;s.ownerThread=thread;
    s.ownerPid=pid;s.ownerTid=tid;s.ownerBorn=pb;s.hostBorn=hb;s.enabled=true;return true;
}
inline bool retainShell(Scope& s,HANDLE child) {
    if(!s.enabled) return true;
    const DWORD pid=GetProcessId(child);const auto born=birth(child);
    HANDLE h{};
    const auto path=s.hostImage.substr(0,s.hostImage.find_last_of(L'\\')+1)+L"CoopTools_GpuiShell.exe";
    if(s.failed || s.shell.load() || !validShell({GetCurrentProcessId(),pid,creator(pid),s.hostBorn,born,
       live(child),member(child,s.inner),member(child,s.outer),eq(image(child),path) && imageMatchesPin(child,s.pins[7])}) ||
       !DuplicateHandle(GetCurrentProcess(),child,GetCurrentProcess(),&h,PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,0)) {
        s.failed=true;return false;
    }
    s.shellPid=pid;s.shellBorn=born;s.shell.store(h);return true;
}
inline bool retained(const Scope& s) noexcept {
    const auto shell=s.shell.load();
    return s.enabled && !s.failed && shell && live(shell) && live(s.owner) && live(s.ownerThread) &&
        GetProcessId(shell)==s.shellPid && GetProcessId(s.owner)==s.ownerPid && GetProcessIdOfThread(s.ownerThread)==s.ownerPid &&
        birth(shell)==s.shellBorn && birth(s.owner)==s.ownerBorn && birth(GetCurrentProcess())==s.hostBorn &&
        member(shell,s.inner) && member(shell,s.outer) && member(GetCurrentProcess(),s.inner) &&
        member(GetCurrentProcess(),s.outer) && member(s.owner,s.outer) && member(s.owner,s.inner,false) &&
        activeDesk(GetCurrentThreadId(),s.desk) && activeDesk(s.ownerTid,s.desk);
}
inline bool ownerOfHome(const Scope& s,HWND w) noexcept {
    DWORD pid{};
    return w && s.home==w && retained(s) && s.shellThread && live(s.shellThread) &&
        GetProcessIdOfThread(s.shellThread)==s.shellPid && GetWindowThreadProcessId(w,&pid)==s.shellTid &&
        pid==s.shellPid && activeDesk(s.shellTid,s.desk);
}
inline bool homeFront(const Scope& s,HWND w) noexcept {
    GUITHREADINFO gui{sizeof(gui)};
    return ownerOfHome(s,w) && GetGUIThreadInfo(s.shellTid,&gui) &&
        validHome(w,GetForegroundWindow(),gui.hwndActive,gui.hwndFocus,gui.hwndCapture,gui.hwndMenuOwner,gui.hwndMoveSize,
                  gui.flags,IsWindowVisible(w)!=FALSE,IsIconic(w)!=FALSE,true);
}
inline bool bindHome(Scope& s) noexcept {
    if(!retained(s)) return false;
    struct Found {DWORD pid;HWND w{};DWORD count{};} found{s.shellPid};
    if(!EnumWindows([](HWND w,LPARAM param)->BOOL{
        auto& f=*reinterpret_cast<Found*>(param);DWORD pid{};wchar_t cls[64]{},title[32]{};
        if(GetWindowThreadProcessId(w,&pid) && pid==f.pid && GetClassNameW(w,cls,64) &&
           !wcscmp(cls,L"Zed::Window") && GetWindowTextW(w,title,32) && !wcscmp(title,L"Co-op Tools") &&
           GetAncestor(w,GA_ROOT)==w && !GetWindow(w,GW_OWNER)) {++f.count;f.w=w;}
        return TRUE;
    },reinterpret_cast<LPARAM>(&found)) || found.count!=1 || (s.home && s.home!=found.w)) return false;
    if(!s.home) {
        DWORD pid{};const auto tid=GetWindowThreadProcessId(found.w,&pid);
        auto h=OpenThread(THREAD_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,tid);
        if(!h || !live(h) || pid!=s.shellPid || GetProcessIdOfThread(h)!=pid || !activeDesk(tid,s.desk)) {
            if(h) CloseHandle(h);return false;
        }
        s.home=found.w;s.shellTid=tid;s.shellThread=h;
    }
    return homeFront(s,s.home);
}
} // namespace coop::physical_input::st01
