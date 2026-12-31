// Purpose: own authenticated, fixed-recipe physical ST01 transactions.
// Entry: --st01-bridge --dedicated-empty-test-session and offline pipe checks.
// Scope: exact private desktop, canonical staged release and retained Home only.
// Thread: main verifies ownership/input; pipe worker publishes complete frames.
// Ownership: original parent, nested product job, image pins and ephemeral receipts.
// Failure: reject stale/partial/foreign requests; fail closed on missing proof or expiry.
#include "st01_bridge.h"
#include "release_session.h"
#include "../../include/coop/PhysicalInput.h"
#include <algorithm>
#include <chrono>
#include <cwchar>
#include <iostream>
#include <set>
#include <limits>
#include <thread>
#include <mutex>
#include <typeinfo>
#include <objbase.h>
#include <intrin.h>
#include <cstdio>

namespace physical::st01 {
namespace p=coop::physical_input::st01;
namespace {
const auto base=(fs::path(p::fixedRoot)/L".build"/L"u4soak");
const auto verifier=(base/L"physical"/L"coop_physical_verifier.exe");
const auto supervisor=(base/L"runner"/L"desktop_runner.exe");
constexpr auto query=SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION;
DWORD tick() {
    LASTINPUTINFO i{sizeof(i)};require(GetLastInputInfo(&i)!=FALSE,"last input tick unavailable");return i.dwTime;
}
ULONGLONG qpc() {
    LARGE_INTEGER q{};require(QueryPerformanceCounter(&q) && q.QuadPart>0,"QPC unavailable");return q.QuadPart;
}
ULONGLONG decimal(std::wstring_view s) {
    require(!s.empty() && s.size()<=20 && s[0]!=L'0',"invalid inherited numeric value");
    ULONGLONG n=0;
    for(auto c:s) {
        require(c>=L'0' && c<=L'9' && n<=(~ULONGLONG(0)-(c-L'0'))/10,"invalid inherited numeric value");
        n=n*10+(c-L'0');
    }
    return n;
}
HANDLE inherited(const wchar_t* s) {
    auto h=reinterpret_cast<HANDLE>(decimal(s));DWORD flags{};
    require(h!=INVALID_HANDLE_VALUE && GetHandleInformation(h,&flags) && (flags&HANDLE_FLAG_INHERIT) &&
            SetHandleInformation(h,HANDLE_FLAG_INHERIT,0),"missing inherited handle");return h;
}
Handle dup(HANDLE h,DWORD rights) {
    HANDLE other{};
    require(DuplicateHandle(GetCurrentProcess(),h,GetCurrentProcess(),&other,rights,TRUE,0)!=FALSE,"inherit restricted capability");
    return take(other);
}
DWORD sessionId(DWORD pid) {
    DWORD s{};require(pid && ProcessIdToSessionId(pid,&s) && s,"interactive session identity");return s;
}
bool same(const fs::path& a,const fs::path& b) {return p::eq(a.native(),b.native());}
struct Peer {
    Handle parent,job,thread,grand;
    std::wstring desk;
    DWORD pid,tid,session;
    ULONGLONG born,grandBirth;
    Peer(Handle parent_,Handle job_,DWORD tid_,const wchar_t* name)
      :parent(std::move(parent_)),job(std::move(job_)),
       thread(take(OpenThread(THREAD_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,tid_))),
       grand(take(OpenProcess(query,FALSE,p::creator(GetProcessId(parent.get()))))),
       desk(name),pid(GetProcessId(parent.get())),tid(tid_),session(sessionId(GetCurrentProcessId())),
       born(p::birth(parent.get())),grandBirth(p::birth(grand.get())) {
        const auto py=fs::path(p::image(parent.get())).filename();
        require(p::validDesktop(desk) && GetProcessId(grand.get())==p::creator(pid) &&
            same(p::image(grand.get()),supervisor) && p::creator(GetCurrentProcessId())==pid &&
            (same(py,L"python.exe") || same(py,L"python3.exe")) &&
            grandBirth && born>=grandBirth && p::birth(GetCurrentProcess())>=born &&
            sessionId(pid)==session && sessionId(GetProcessId(grand.get()))==session,"controller ancestry");
        verify();
    }
    void verify() const {
        wchar_t name[96]{};DWORD n{};
        require(GetUserObjectInformationW(GetProcessWindowStation(),UOI_NAME,name,sizeof(name),&n) &&
            p::eq(name,L"WinSta0") && p::activeDesk(tid,desk) && p::activeDesk(GetCurrentThreadId(),desk) &&
            p::live(parent.get()) && p::live(thread.get()) && p::live(grand.get()) &&
            GetProcessIdOfThread(thread.get())==pid && GetThreadId(thread.get())==tid &&
            p::birth(parent.get())==born && p::birth(grand.get())==grandBirth &&
            p::kills(job.get()) && p::member(GetCurrentProcess(),job.get()) && p::member(parent.get(),job.get()),
            "lost private controller/session/job");
    }
};
void actualPath(HANDLE h,fs::path expected) {
    expected.make_preferred();
    wchar_t text[32768]{};const auto n=GetFinalPathNameByHandleW(h,text,32768,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    require(n>4 && n<32768 && !wcsncmp(text,L"\\\\?\\",4) && p::eq(text+4,expected.native()),"redirected pinned handle");
}
void pinDir(Session& s,const fs::path& dir) {
    auto h=take(CreateFileW(dir.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION i{};require(GetFileInformationByHandle(h.get(),&i) &&
        (i.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) && !(i.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT),"redirected scope");
    actualPath(h.get(),dir);s.pinned.emplace_back(std::move(h));
}
void sameBytes(HANDLE a,HANDLE b) {
    LARGE_INTEGER x{},y{};require(GetFileSizeEx(a,&x) && GetFileSizeEx(b,&y) && x.QuadPart>0 &&
        x.QuadPart==y.QuadPart && x.QuadPart<=256LL*1024*1024,"staged image size");
    std::array<BYTE,65536> src{},dst{};
    for(auto left=x.QuadPart;left>0;) {
        DWORD r{},s{},size=DWORD(std::min<LONGLONG>(left,src.size()));
        require(ReadFile(a,src.data(),size,&r,nullptr) && r==size &&
                ReadFile(b,dst.data(),size,&s,nullptr) && s==size && !memcmp(src.data(),dst.data(),size),"staged image mismatch");
        left-=size;
    }
}
void pinStage(Session& s,const fs::path& stage) {
    const auto orig=root/L"bin"/L"release";
    for(const auto& d:{root,root/L"bin",orig,root/L".build",root/L".build"/L"integrated",base,base/L"physical",
                      base/L"runner",base/L"native",stage,stage/L"data"}) pinDir(s,d);
    auto file=[&](const fs::path& path){auto f=s.pin(path);actualPath(f,path);return f;};
    (void)file(verifier);(void)file(supervisor);
    s.ctx.release=orig;
    s.verify_release(); // retain original six, integrated receipt, sizes, SHA-256, timestamps
    s.ctx.release=stage;
    for(const auto& name:{L"CoopTools.exe",L"CoopTools_GpuiShell.exe",L"CoopTools_KeyGuard.exe",
                          L"CoopTools_PhotoViewer.exe",L"CoopTools_SearchService.exe",L"coop-tools-cli.exe"})
        sameBytes(file(orig/name),file(stage/name));
    sameBytes(file(base/L"native"/L"st01.exe"),file(stage/L"st01.exe"));
    DWORD total{};
    for(const auto& item:fs::directory_iterator(stage)) if(same(item.path().extension(),L".exe")) ++total;
    require(total==7,"unexpected executable inventory");
    for(const auto& flag:{stage/L"portable.flag",stage/L"data"/L"pure_offline.flag",stage/L"data"/L"search-fixture.flag"}) {
        auto h=file(flag);char c[2]{};DWORD n{};require(ReadFile(h,c,2,&n,nullptr) && n==1 && c[0]=='1',"fixture marker");
    }
}
void jobMembers(HANDLE job,const std::set<DWORD>& expected) {
    alignas(8) BYTE buf[1024]{};
    auto* ids=reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buf);
    require(QueryInformationJobObject(job,JobObjectBasicProcessIdList,ids,sizeof(buf),nullptr) &&
        ids->NumberOfAssignedProcesses==ids->NumberOfProcessIdsInList &&
        ids->NumberOfProcessIdsInList<=(sizeof(buf)-offsetof(JOBOBJECT_BASIC_PROCESS_ID_LIST,ProcessIdList))/sizeof(ULONG_PTR),
        "incomplete Job inventory");
    std::set<DWORD> found;
    for(DWORD i=0;i<ids->NumberOfProcessIdsInList;++i) found.insert(DWORD(ids->ProcessIdList[i]));
    require(found==expected,"unexpected startup Job membership");
}
void cleanStart() {
    auto snap=take(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));PROCESSENTRY32W row{sizeof(row)};
    require(Process32FirstW(snap.get(),&row)!=FALSE,"missing process inventory");
    do {
        for(auto name:{L"CoopTools.exe",L"CoopTools_GpuiShell.exe",L"CoopTools_KeyGuard.exe",
                       L"CoopTools_PhotoViewer.exe",L"CoopTools_SearchService.exe",L"coop-tools-cli.exe"})
            require(!p::eq(name,row.szExeFile),"existing product process");
    } while(Process32NextW(snap.get(),&row));
    require(GetLastError()==ERROR_NO_MORE_FILES,"incomplete process inventory");
    for(auto name:{LR"(\\.\pipe\CoopTools.Kernel.v1)",LR"(\\.\pipe\CoopTools.Search.v1)"})
        require(!WaitNamedPipeW(name,1) && GetLastError()==ERROR_FILE_NOT_FOUND,"existing product pipe");
    Handle h(OpenEventW(SYNCHRONIZE,FALSE,L"Local\\CoopTools.Host.v1"),CloseHandle);
    require(!h && GetLastError()==ERROR_FILE_NOT_FOUND,"existing product event");
}
struct Home {HWND w{};DWORD pid{},tid{},count{};};
Home uniqueHome() {
    Home h{};
    require(EnumWindows([](HWND w,LPARAM l)->BOOL {
        wchar_t cls[64]{},title[32]{};
        if(GetAncestor(w,GA_ROOT)!=w || GetWindow(w,GW_OWNER) || !GetClassNameW(w,cls,64) || wcscmp(cls,L"Zed::Window") ||
           !GetWindowTextW(w,title,32) || wcscmp(title,L"Co-op Tools")) return TRUE;
        auto& r=*reinterpret_cast<Home*>(l);++r.count;r.w=w;r.tid=GetWindowThreadProcessId(w,&r.pid);return TRUE;
    },reinterpret_cast<LPARAM>(&h))!=FALSE && h.count<=1,"ambiguous private Home");return h;
}
struct Product {
    const Peer& peer;
    Context ctx;
    Session s{ctx};
    Home home{};
    Handle homeThread{nullptr,CloseHandle};
    ULONGLONG hostBorn{},shellBorn{};
    bool finished{};
    explicit Product(const Peer& p_):peer(p_) {}
    ~Product() {if(s.job && !finished) TerminateJobObject(s.job.get(),125);}
    Identity start() {
        peer.verify();
        jobMembers(peer.job.get(),{GetCurrentProcessId(),peer.pid});
        require(same(root,fs::path(p::fixedRoot)),"inconsistent ST01 fixed root");
        const auto stage=base/peer.desk;
        require(same(fs::current_path(),stage) && same(p::image(GetCurrentProcess()),verifier),"unexpected physical verifier scope");
        pinStage(s,stage);cleanStart();peer.verify();
        require(!uniqueHome().count,"Home already exists");
        s.job=take(CreateJobObjectW(nullptr,nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION policy{};policy.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(SetInformationJobObject(s.job.get(),JobObjectExtendedLimitInformation,&policy,sizeof(policy)) &&
                p::kills(s.job.get()) && p::member(GetCurrentProcess(),s.job.get(),false),"inner product Job policy");
        auto owner=dup(GetCurrentProcess(),query),inner=dup(s.job.get(),JOB_OBJECT_QUERY),outer=dup(peer.job.get(),JOB_OBJECT_QUERY);
        HANDLE capability[]{owner.get(),inner.get(),outer.get()};
        HANDLE assign=s.job.get();STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);
        SIZE_T size{};InitializeProcThreadAttributeList(nullptr,2,0,&size);require(size!=0,"attribute size");
        std::vector<BYTE> bytes(size);si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(bytes.data());
        require(InitializeProcThreadAttributeList(si.lpAttributeList,2,0,&size)!=FALSE,"attribute list");
        struct Release {LPPROC_THREAD_ATTRIBUTE_LIST ptr;~Release(){DeleteProcThreadAttributeList(ptr);}} cleanup{si.lpAttributeList};
        require(UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,capability,sizeof(capability),nullptr,nullptr) &&
                UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_JOB_LIST,&assign,sizeof(assign),nullptr,nullptr),"restricted inheritance");
        auto exe=stage/L"CoopTools.exe", shellPath=stage/L"CoopTools_GpuiShell.exe";
        auto cmd=L"\""+exe.native()+L"\" --st01-physical-input="+std::to_wstring(reinterpret_cast<ULONG_PTR>(owner.get()))+
            L","+std::to_wstring(reinterpret_cast<ULONG_PTR>(inner.get()))+L","+std::to_wstring(reinterpret_cast<ULONG_PTR>(outer.get()))+
            L","+std::to_wstring(GetCurrentThreadId());
        std::wstring desktop=L"WinSta0\\"+peer.desk;si.StartupInfo.lpDesktop=desktop.data();
        PROCESS_INFORMATION pi{};
        require(CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,TRUE,EXTENDED_STARTUPINFO_PRESENT|CREATE_NO_WINDOW,nullptr,
            stage.c_str(),&si.StartupInfo,&pi)!=FALSE,"private product launch");
        CloseHandle(pi.hThread);s.host.reset(pi.hProcess);ctx.host_pid=pi.dwProcessId;hostBorn=p::birth(s.host.get());
        require(ctx.host_pid && hostBorn>=p::birth(GetCurrentProcess()) && p::creator(ctx.host_pid)==GetCurrentProcessId() &&
            same(p::image(s.host.get()),exe) && p::member(s.host.get(),s.job.get()) && p::member(s.host.get(),peer.job.get()) &&
            sessionId(ctx.host_pid)==peer.session,"unexpected launched host identity");
        const auto end=GetTickCount64()+18000;
        do {
            peer.verify();require(p::live(s.host.get()),"host exited during prewarm");
            home=uniqueHome();
            if(home.count) break;
            pump(12);
        } while(GetTickCount64()<end);
        require(home.count==1 && home.tid && home.pid && !IsWindowVisible(home.w),"missing original hidden Home");
        s.shell=take(OpenProcess(query,FALSE,home.pid));ctx.shell_pid=home.pid;shellBorn=p::birth(s.shell.get());
        homeThread=take(OpenThread(SYNCHRONIZE|THREAD_QUERY_LIMITED_INFORMATION,FALSE,home.tid));
        require(shellBorn>=hostBorn && p::creator(home.pid)==ctx.host_pid && same(p::image(s.shell.get()),shellPath) &&
                sessionId(home.pid)==peer.session,"unexpected prewarmed shell identity");
        identity(false);
        return {0,GetCurrentProcessId(),ctx.host_pid,ctx.shell_pid,GetCurrentThreadId(),home.tid,
                reinterpret_cast<ULONG_PTR>(home.w),p::birth(GetCurrentProcess()),hostBorn,shellBorn};
    }
    void identity(bool front) const {
        peer.verify(); DWORD pid{};
        const auto fresh=uniqueHome();
        require(fresh.count==1 && fresh.w==home.w && fresh.tid==home.tid && fresh.pid==home.pid &&
            p::live(homeThread.get()) && p::live(s.host.get()) && p::live(s.shell.get()) &&
            GetThreadId(homeThread.get())==home.tid && GetProcessIdOfThread(homeThread.get())==home.pid &&
            GetProcessId(s.host.get())==ctx.host_pid && GetProcessId(s.shell.get())==ctx.shell_pid &&
            p::birth(s.host.get())==hostBorn && p::birth(s.shell.get())==shellBorn && p::activeDesk(home.tid,peer.desk) &&
            GetWindowThreadProcessId(home.w,&pid)==home.tid && pid==home.pid &&
            p::kills(s.job.get()) && p::member(GetCurrentProcess(),s.job.get(),false) &&
            p::member(s.host.get(),s.job.get()) && p::member(s.shell.get(),s.job.get()) &&
            p::member(s.host.get(),peer.job.get()) && p::member(s.shell.get(),peer.job.get()),"original Home or product capability lost");
        if(front) {
            GUITHREADINFO g{sizeof(g)};
            require(GetForegroundWindow()==home.w && IsWindowVisible(home.w) && !IsIconic(home.w) &&
                GetGUIThreadInfo(home.tid,&g) && g.hwndFocus==home.w && g.hwndActive==home.w &&
                !g.hwndCapture && !g.hwndMenuOwner && !g.hwndMoveSize && !(g.flags&0x1e),"Home does not own foreground/focus");
            for(int key=1;key<256;++key) require(!(GetAsyncKeyState(key)&0x8000),"physical key already down");
        }
    }
    void finish() {
        DWORD x{},y{};require(s.host && s.shell && WaitForSingleObject(s.host.get(),0)==WAIT_OBJECT_0 &&
            WaitForSingleObject(s.shell.get(),0)==WAIT_OBJECT_0 && GetExitCodeProcess(s.host.get(),&x) && !x &&
            GetExitCodeProcess(s.shell.get(),&y) && !y,"unclean original host or shell shutdown");
        jobMembers(s.job.get(),{});finished=true;
    }
};

struct RequestBuffer {Header header{};DWORD a{},b{};};
enum class FrameFailure { None,Closed,Deadline,Malformed };
enum class FrameResult { Idle,Ready,Closed,Deadline,Malformed,WaitFailed };
// The blocking reader owns the sole receive endpoint. It first reads exactly
// one byte, then publishes a non-extendible frame deadline to the independent
// main thread. A live but silent controller can wait BETWEEN frames forever,
// not midway through a header/body. Never publish a partial frame.
class FrameInbox {
    Handle firstByte_=take(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    Handle ready_=take(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    std::mutex lock_;
    std::atomic<ULONGLONG> expires_{};
    std::atomic<FrameFailure> failure_{FrameFailure::None};
    RequestBuffer frame_{};
    const DWORD window_;
    static bool exact(HANDLE h,void* data,DWORD size) noexcept {
        auto* buf=static_cast<BYTE*>(data);
        while(size) {
            DWORD n{};
            if(!ReadFile(h,buf,size,&n,nullptr) || !n || n>size) return false;
            buf+=n;size-=n;
        }
        return true;
    }
    FrameResult failedResult() const noexcept {
        switch(failure_.load()) {
        case FrameFailure::Deadline:return FrameResult::Deadline;
        case FrameFailure::Malformed:return FrameResult::Malformed;
        default:return FrameResult::Closed;
        }
    }
public:
    explicit FrameInbox(DWORD window=500):window_(window) {}
    bool fail(FrameFailure reason=FrameFailure::Closed) noexcept {
        FrameFailure expected=FrameFailure::None;
        failure_.compare_exchange_strong(expected,reason);
        SetEvent(ready_.get());return false;
    }
    bool failed() const noexcept {return failure_.load()!=FrameFailure::None;}
    bool read(HANDLE pipe,RequestBuffer& complete) noexcept {
        RequestBuffer r{};
        auto* header=reinterpret_cast<BYTE*>(&r.header);
        if(!exact(pipe,header,1)) return fail();
        const auto start=GetTickCount64();
        if(start>~ULONGLONG(0)-window_) return fail(FrameFailure::Deadline);
        const auto deadline=start+window_;
        expires_=deadline;
        if(!SetEvent(firstByte_.get())) return fail();
        // The main thread is not blocked on this ReadFile. Expiry independently
        // tears down the gate, and its bounded cleanup cancels only this worker.
        if(!exact(pipe,header+1,DWORD(sizeof(Header)-1))) return fail();
        if(GetTickCount64()>=deadline) return fail(FrameFailure::Deadline);
        const auto& h=r.header;
        if(h.magic!=magic || h.version!=1 || !h.seq ||
           !((h.op==1 && !h.bytes) || (h.op==3 && h.bytes==8) ||
             (h.op==4 && h.bytes==4) || (h.op==6 && !h.bytes))) return fail(FrameFailure::Malformed);
        DWORD body[2]{};
        if(!exact(pipe,body,h.bytes)) return fail();
        if(GetTickCount64()>=deadline) return fail(FrameFailure::Deadline);
        r.a=body[0];r.b=body[1];
        {std::lock_guard guard(lock_);frame_=r;}
        // The expiry is cleared only after the complete frame is retained,
        // while the reader's own independent deadline test is still decisive.
        expires_=0;
        complete=r;
        if(!SetEvent(ready_.get())) return fail();
        return true;
    }
    FrameResult receive(HANDLE parent,Header& h,DWORD& a,DWORD& b,DWORD wait) {
        const auto until=GetTickCount64()+wait;
        HANDLE waits[]{parent,ready_.get(),firstByte_.get()};
        for(;;) {
            if(failed()) return failedResult();
            const auto now=GetTickCount64(),expiry=expires_.load();
            if(expiry && now>=expiry) return FrameResult::Deadline;
            const auto stop=expiry?std::min(expiry,until):until;
            const auto wake=WaitForMultipleObjects(3,waits,FALSE,stop>now?DWORD(stop-now):0);
            if(wake==WAIT_OBJECT_0+2) continue; // first byte; arm the independent watchdog
            if(wake==WAIT_TIMEOUT) {
                if(failed()) return failedResult();
                const auto latest=expires_.load(),observed=GetTickCount64();
                if(latest && observed>=latest) return FrameResult::Deadline;
                if(observed>=until) return FrameResult::Idle;
                continue;
            }
            if(failed()) return failedResult();
            if(wake!=WAIT_OBJECT_0+1) return wake==WAIT_FAILED?FrameResult::WaitFailed:FrameResult::Closed;
            std::lock_guard guard(lock_);h=frame_.header;a=frame_.a;b=frame_.b;return FrameResult::Ready;
        }
    }

};
void joinBounded(std::thread& worker) noexcept {
    if(!worker.joinable()) return;
    for(unsigned i=0;i<40;++i) {
        CancelSynchronousIo(worker.native_handle());
        if(WaitForSingleObject(worker.native_handle(),25)==WAIT_OBJECT_0) {worker.join();return;}
    }
    // This process is disposable. Live callers have already drained/failed
    // their own inner product job as required (outer supervisor stays owner).
    TerminateProcess(GetCurrentProcess(),2);
}

// Real in-process anonymous pipes and a peer that stays alive. No desktop,
// hook, product process or real input is involved in these fixtures.
struct FrameFixture {
    Handle rx{nullptr,CloseHandle},tx{nullptr,CloseHandle};
    // WaitForMultipleObjects rejects the GetCurrentProcess() pseudo-handle
    // (STATUS_INVALID_HANDLE), unlike WaitForSingleObject. Match the real
    // controller by retaining a true process handle with SYNCHRONIZE.
    Handle peer=take(OpenProcess(SYNCHRONIZE,FALSE,GetCurrentProcessId()));
    FrameInbox inbox{150};
    std::thread reader;
    FrameFixture() {
        HANDLE a{},b{};require(CreatePipe(&a,&b,nullptr,4096)!=FALSE,"offline pipe fixture");
        rx=take(a);tx=take(b);
    }
    ~FrameFixture(){joinBounded(reader);}
    void put(const void* bytes,DWORD n) {
        DWORD wrote{};require(WriteFile(tx.get(),bytes,n,&wrote,nullptr) && wrote==n,"offline fixture write");
    }
    void start(){reader=std::thread([this]{RequestBuffer complete{};inbox.read(rx.get(),complete);});}
    FrameResult receive(Header& h,DWORD& a,DWORD& b,DWORD ms=1200) {
        return inbox.receive(peer.get(),h,a,b,ms);
    }
};
bool frameFixtures() {
    const char* stage="setup";
    auto mark=[&](const char* event){std::fprintf(stderr,"ST01 offline frame %s %s\n",stage,event);std::fflush(stderr);};
    auto fail=[&](const char* reason){mark(reason);return false;};
    try {
        const Header prepare{magic,1,3,2,8};
        const DWORD body[]{6,77};
        auto partial=[&](bool inBody) {
            FrameFixture f;
            f.put(&prepare,inBody?DWORD(sizeof(prepare)):DWORD(sizeof(prepare)/2));
            if(inBody) f.put(body,DWORD(sizeof(body[0])));
            f.start();
            Header h{};DWORD a{},b{};const auto began=GetTickCount64();
            // The writer is deliberately still open with a real live peer.
            // A close, polling timeout or malformed frame is NOT this deadline.
            const auto result=f.receive(h,a,b);
            if(result!=FrameResult::Deadline) return fail("expected frame deadline");
            if(GetTickCount64()-began>=1000) return fail("deadline not bounded");
            if(h.seq || a || b) return fail("partial frame published");
            return true;
        };
        stage="half-header";mark("start");if(!partial(false)) return false;mark("pass");
        stage="half-body";mark("start");if(!partial(true)) return false;mark("pass");
        {
            stage="inter-frame idle";mark("start");
            FrameFixture f;f.start();
            Header h{};DWORD a{},b{};
            if(f.receive(h,a,b,350)!=FrameResult::Idle) return fail("empty idle was not idle");
            mark("pass");
            stage="legal fragments";mark("start");f.put(&prepare,1);
            if(f.receive(h,a,b,20)!=FrameResult::Idle) return fail("one byte unexpectedly returned a frame");
            const auto* bytes=reinterpret_cast<const BYTE*>(&prepare);
            f.put(bytes+1,DWORD(sizeof(prepare)-1));f.put(body,DWORD(sizeof(body)));
            if(f.receive(h,a,b)!=FrameResult::Ready || h.magic!=magic || h.op!=3 || h.seq!=2 || a!=6 || b!=77)
                return fail("complete fragmented frame mismatch");
            mark("pass");
        }
        {
            stage="truncated close";mark("start");
            FrameFixture f;f.put(&prepare,DWORD(sizeof(prepare)/2));f.tx.reset();f.start();
            Header h{};DWORD a{},b{};
            if(f.receive(h,a,b)!=FrameResult::Closed || h.seq) return fail("truncated frame not rejected as closed");
            mark("pass");
        }
        {
            stage="wrong frame length";mark("start");
            FrameFixture f;auto invalid=prepare;invalid.bytes=4;
            f.put(&invalid,DWORD(sizeof(invalid)));f.start();
            Header h{};DWORD a{},b{};
            if(f.receive(h,a,b)!=FrameResult::Malformed || h.seq) return fail("malformed frame not rejected");
            mark("pass");
        }
        return true;
    } catch(...) {return fail("offline fixture exception");}
}

class Channel {
    Handle rx_,tx_,response_=take(CreateEventW(nullptr,FALSE,FALSE,nullptr)),
        flushed_=take(CreateEventW(nullptr,FALSE,FALSE,nullptr)),stop_=take(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    HANDLE parent_;
    FrameInbox inbox_;
    std::mutex lock_;
    std::array<BYTE,sizeof(Header)+sizeof(Ready)> bytes_{};
    DWORD size_{};
    std::thread worker_;
    static bool writeExact(HANDLE h,BYTE* b,DWORD size) noexcept {
        while(size) {
            DWORD n{};if(!WriteFile(h,b,size,&n,nullptr) || !n || n>size) return false;
            b+=n;size-=n;
        }
        return true;
    }
    void work() noexcept {
        for(;;) {
            RequestBuffer r{};
            if(!inbox_.read(rx_.get(),r)) break;
            HANDLE waits[]{stop_.get(),parent_,response_.get()};
            if(WaitForMultipleObjects(3,waits,FALSE,INFINITE)!=WAIT_OBJECT_0+2) break;
            std::array<BYTE,sizeof(Header)+sizeof(Ready)> wire{};
            DWORD len{};
            {std::lock_guard guard(lock_);len=size_;wire=bytes_;SecureZeroMemory(bytes_.data(),bytes_.size());size_=0;}
            const auto ok=len && len<=wire.size() && writeExact(tx_.get(),wire.data(),len);
            SecureZeroMemory(wire.data(),wire.size());
            if(!ok || !SetEvent(flushed_.get())) break;
            if(r.header.op==6) return;
        }
        inbox_.fail();SetEvent(flushed_.get());
    }
public:
    Channel(Handle rx,Handle tx,const Peer& peer):rx_(std::move(rx)),tx_(std::move(tx)),parent_(peer.parent.get()) {
        ULONG client{},server{};DWORD inFlags{},outFlags{};
        require(GetFileType(rx_.get())==FILE_TYPE_PIPE && GetFileType(tx_.get())==FILE_TYPE_PIPE &&
            GetNamedPipeInfo(rx_.get(),&inFlags,nullptr,nullptr,nullptr) && (inFlags&PIPE_SERVER_END) &&
            !(inFlags&PIPE_TYPE_MESSAGE) && GetNamedPipeInfo(tx_.get(),&outFlags,nullptr,nullptr,nullptr) &&
            !(outFlags&(PIPE_SERVER_END|PIPE_TYPE_MESSAGE)) &&
            GetNamedPipeClientProcessId(rx_.get(),&client) && client==peer.pid &&
            GetNamedPipeServerProcessId(tx_.get(),&server) && server==peer.pid,"wrong control pipe peer/type");
        worker_=std::thread([this]{work();});
    }
    ~Channel() {
        SetEvent(stop_.get());joinBounded(worker_);
        SecureZeroMemory(bytes_.data(),bytes_.size());
    }
    bool receive(Header& h,DWORD& a,DWORD& b,DWORD ms) {
        switch(inbox_.receive(parent_,h,a,b,ms)) {
        case FrameResult::Ready:return true;
        case FrameResult::Idle:return false;
        case FrameResult::Deadline:throw std::runtime_error("control frame deadline");
        case FrameResult::Malformed:throw std::runtime_error("malformed controller frame");
        case FrameResult::WaitFailed:throw std::runtime_error("controller wait failed");
        default:throw std::runtime_error("controller channel closed");
        }
    }
    template<class T> void reply(const Header& req,const T& value) {
        static_assert(sizeof(T)<=sizeof(Ready));
        const Header h{magic,1,WORD(req.op|0x8000u),req.seq,DWORD(sizeof(T))};
        {std::lock_guard guard(lock_);require(!size_,"overlapping response");
         memcpy(bytes_.data(),&h,sizeof(h));memcpy(bytes_.data()+sizeof(h),&value,sizeof(T));size_=sizeof(h)+sizeof(T);}
        HANDLE waits[]{parent_,flushed_.get()};
        require(SetEvent(response_.get()) && WaitForMultipleObjects(2,waits,FALSE,500)==WAIT_OBJECT_0+1 && !inbox_.failed(),"controller receipt not delivered");
    }
};
// Retain the OVERLAPPED and its own bounded payload until completion has been
// confirmed. CancelIoEx only requests cancellation; it never proves completion.
struct PipeOperation {
    OVERLAPPED overlapped{};
    std::array<BYTE,8*sizeof(ULONG_PTR)> buffer{};
    explicit PipeOperation(HANDLE event){overlapped.hEvent=event;}
    ~PipeOperation(){SecureZeroMemory(buffer.data(),buffer.size());}
};
bool cancelComplete(HANDLE pipe,OVERLAPPED& op) noexcept {
    (void)CancelIoEx(pipe,&op);
    if(WaitForSingleObject(op.hEvent,200)!=WAIT_OBJECT_0) return false;
    DWORD ignored{};
    if(GetOverlappedResult(pipe,&op,&ignored,FALSE)) return true;
    return GetLastError()!=ERROR_IO_INCOMPLETE && HasOverlappedIoCompleted(&op);
}
[[noreturn]] void fatalPending(std::unique_ptr<PipeOperation>& operation,HANDLE productJob) noexcept {
    // Never unwind an operation/buffer whose kernel completion is unknown.
    // This is solely the disposable verifier and its retained product job;
    // the parent/supervisor separately own and drain the enclosing job.
    (void)operation.release();
    if(productJob) TerminateJobObject(productJob,125);
    TerminateProcess(GetCurrentProcess(),125);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT); // no stack unwind if self-termination fails
}
struct Kernel {
    Handle pipe{nullptr,CloseHandle},event=take(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    const HANDLE productJob;
    ULONGLONG expiry;
    Kernel(DWORD host,ULONGLONG until,HANDLE job):productJob(job),expiry(until) {
        require(productJob!=nullptr,"missing product job for pipe lifetime");
        do {
            const HANDLE h=CreateFileW(LR"(\\.\pipe\CoopTools.Kernel.v1)",GENERIC_WRITE|GENERIC_READ,0,nullptr,OPEN_EXISTING,
                                       FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr);
            if(h!=INVALID_HANDLE_VALUE) {pipe=take(h);break;}
            require(GetLastError()==ERROR_PIPE_BUSY,"product pipe unavailable");Sleep(1);
        } while(GetTickCount64()<expiry);
        ULONG pid{};require(pipe && GetNamedPipeServerProcessId(pipe.get(),&pid) && pid==host,"wrong product server");
    }
    void io(void* data,DWORD size,bool write) {
        auto* buf=static_cast<BYTE*>(data);
        while(size) {
            const auto now=GetTickCount64();
            require(now<expiry,"expired product transaction");
            auto op=std::make_unique<PipeOperation>(event.get());
            require(size<=op->buffer.size() && ResetEvent(event.get())!=FALSE,"kernel pipe frame or event");
            if(write) memcpy(op->buffer.data(),buf,size);
            DWORD n{};
            const BOOL done=write?WriteFile(pipe.get(),op->buffer.data(),size,&n,&op->overlapped):
                                  ReadFile(pipe.get(),op->buffer.data(),size,&n,&op->overlapped);
            if(!done) {
                require(GetLastError()==ERROR_IO_PENDING,"kernel pipe closed");
                if(WaitForSingleObject(event.get(),DWORD(expiry-now))!=WAIT_OBJECT_0) {
                    if(!cancelComplete(pipe.get(),op->overlapped)) fatalPending(op,productJob);
                    throw std::runtime_error("product pipe deadline");
                }
                if(!GetOverlappedResult(pipe.get(),&op->overlapped,&n,FALSE)) {
                    if(!HasOverlappedIoCompleted(&op->overlapped) &&
                       !cancelComplete(pipe.get(),op->overlapped)) fatalPending(op,productJob);
                    throw std::runtime_error("incomplete kernel reply");
                }
            }
            require(n && n<=size && GetTickCount64()<expiry,"incomplete/expired product frame");
            if(!write) memcpy(buf,op->buffer.data(),n);
            buf+=n;size-=n;
        }
    }
};
// Real pending overlapped read with its open same-process peer. No product,
// desktop, hook, or input. Successful cancellation remains a failed request,
// while a kernel which does not confirm cancellation must not unwind its buffer.
bool cancellationFixture() {
    std::fprintf(stderr,"ST01 offline cancellation start\n");std::fflush(stderr);
    const char* stage="identity";
    auto fail=[&](const char* why){std::cerr<<"ST01 offline cancellation "<<stage<<": "<<why<<'\n';return false;};
    try {
        GUID id{};wchar_t suffix[40]{};
        require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id,suffix,40)>0,"offline pipe identity");
        const std::wstring name=std::wstring(LR"(\\.\pipe\Coop-ST01-offline-)")+suffix;
        stage="create server";
        auto server=take(CreateNamedPipeW(name.c_str(),PIPE_ACCESS_INBOUND|FILE_FLAG_OVERLAPPED|FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,4096,4096,0,nullptr));
        stage="open same-process peer";
        auto client=take(CreateFileW(name.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
        ULONG clientPid{};
        require(GetNamedPipeClientProcessId(server.get(),&clientPid) && clientPid==GetCurrentProcessId(),"offline pipe peer");
        auto event=take(CreateEventW(nullptr,TRUE,FALSE,nullptr));
        auto op=std::make_unique<PipeOperation>(event.get());
        stage="connect";
        if(!ConnectNamedPipe(server.get(),&op->overlapped)) {
            const auto e=GetLastError();
            if(e==ERROR_IO_PENDING) {
                if(!cancelComplete(server.get(),op->overlapped)) {fail("connect cancellation not confirmed");fatalPending(op,nullptr);}
                return fail("unexpected asynchronous connect");
            }
            require(e==ERROR_PIPE_CONNECTED,"offline pipe connection");
        }
        // A fresh operation/event state, no prior OVERLAPPED is reused.
        op=std::make_unique<PipeOperation>(event.get());
        require(ResetEvent(event.get())!=FALSE,"offline read event");
        DWORD wrote{};
        stage="pending read";
        const BOOL ready=ReadFile(server.get(),op->buffer.data(),4,&wrote,&op->overlapped);
        if(ready || GetLastError()!=ERROR_IO_PENDING) return fail("read did not pend");
        const auto wait=WaitForSingleObject(event.get(),30);
        stage="cancel read";
        const auto completed=cancelComplete(server.get(),op->overlapped);
        if(!completed) {fail("read cancellation not confirmed");fatalPending(op,nullptr);}
        DWORD read{};
        if(wait!=WAIT_TIMEOUT) return fail("pending read did not time out");
        if(GetOverlappedResult(server.get(),&op->overlapped,&read,FALSE) ||
           GetLastError()!=ERROR_OPERATION_ABORTED || !HasOverlappedIoCompleted(&op->overlapped))
            return fail("missing completed aborted status");
        std::fprintf(stderr,"ST01 offline cancellation pass\n");std::fflush(stderr);return true;
    } catch(...) {return fail("offline fixture API exception");}
}

struct Pending {
    DWORD action{},controlSeq{},ordinal{},prior{};
    p::Plan plan{};
    ULONGLONG begin{},stamp{},expiry{};
    std::array<ULONG_PTR,8> tags{};
    std::unique_ptr<Kernel> kernel;
    ~Pending(){SecureZeroMemory(tags.data(),sizeof(tags));}
};
struct Ticket {
    Product& product;
    std::unique_ptr<Pending> pending;
    // Process-local replay ledger only; never emit or persist historical capabilities.
    std::unique_ptr<ULONG_PTR[]> used{new ULONG_PTR[8*1022]{}};
    size_t usedCount{};
    ~Ticket(){SecureZeroMemory(used.get(),8*1022*sizeof(ULONG_PTR));}
    void prepare(DWORD seq,DWORD ordinal,DWORD action,DWORD prior,Ready& out) {
        require(!pending && action && action==p::expectedAction(ordinal),"unexpected recipe");
        product.identity(true);require(tick()==prior,"changed input tick before arm");
        auto t=std::make_unique<Pending>();t->action=action;t->controlSeq=seq;t->ordinal=ordinal;t->plan=p::recipe(action);t->prior=prior;
        require(t->plan.count && t->plan.count<=8,"invalid recipe");t->begin=GetTickCount64();t->expiry=wu02::expiryBound(t->begin);
        require(t->expiry!=0,"invalid product deadline");
        t->kernel=std::make_unique<Kernel>(product.ctx.host_pid,t->expiry,product.s.job.get());
        coop::physical_input::Header req{},ack{};req.command=p::command;req.sequence=ordinal;req.length=sizeof(DWORD);
        t->kernel->io(&req,sizeof(req),true);t->kernel->io(&action,sizeof(action),true);t->kernel->io(&ack,sizeof(ack),false);
        const DWORD size=t->plan.count+(action==1?2u:0u);
        require(ack.magic==req.magic && ack.version==req.version && ack.command==32768 && !ack.tool && !ack.status &&
            ack.sequence==ordinal && ack.length==size*sizeof(ULONG_PTR) && size<=t->tags.size(),"product acknowledgement mismatch");
        t->kernel->io(t->tags.data(),ack.length,false);
        require(p::freshTags(used.get(),usedCount,t->tags.data(),size,coop::physical_input::SELF_TAG),"reused or reserved capability");
        std::copy_n(t->tags.data(),size,used.get()+usedCount);usedCount+=size;
        t->stamp=GetTickCount64();
        while((!DWORD(t->stamp) || DWORD(t->stamp)==prior) && t->stamp<t->expiry) {Sleep(1);t->stamp=GetTickCount64();}
        product.identity(true);require(DWORD(t->stamp) && DWORD(t->stamp)!=prior && tick()==prior &&
            wu02::validSendWindow(t->begin,t->stamp,GetTickCount64(),t->expiry),"prepare expired or input changed");
        out.action=action;out.bridgePid=GetCurrentProcessId();out.hostPid=product.ctx.host_pid;out.shellPid=product.ctx.shell_pid;
        out.rawCount=t->plan.count;out.maskCount=(action==1)?2:0;out.previousTick=prior;
        out.anchor=reinterpret_cast<ULONG_PTR>(product.home.w);out.prepareSeq=seq;out.ticketGeneration=encodeSendClockOrdinal(ordinal);
        out.expiresTick=t->expiry;out.rawStampTick=t->stamp;out.codes=t->plan.codes;
        std::copy_n(t->tags.data(),out.rawCount,out.tags.data());
        if(out.maskCount) std::copy_n(t->tags.data()+out.rawCount,2,out.maskTags.data());
        pending=std::move(t);out.status=0;
    }
    void send(DWORD prepareSeq,Sent& out) {
        auto t=std::move(pending);
        require(t && prepareSeq==t->controlSeq,"old send");
        INPUT batch[8]{};
        struct Erase {INPUT* b;~Erase(){SecureZeroMemory(b,sizeof(INPUT)*8);}} erase{batch};
        for(DWORD i=0;i<t->plan.count;++i) {
            const auto code=t->plan.codes[i];
            batch[i].type=INPUT_KEYBOARD;
            batch[i].ki.wVk=WORD(code&255u);batch[i].ki.dwFlags=(code&0x10000u)?KEYEVENTF_KEYUP:0;
            batch[i].ki.dwExtraInfo=t->tags[i];
        }
        out.action=t->action;out.rawCount=t->plan.count;out.maskCount=t->action==1?2:0;out.prepareSeq=t->controlSeq;
        product.identity(true);
        require(tick()==t->prior,"input changed/expired before send");
        // Align to a fresh 15.625ms system tick edge before SendInput, keeping
        // the terminal key-up OS-stamped (ki.time=0) for SEND-clock attribution.
        const ULONGLONG alignStart=GetTickCount64();
        const ULONGLONG alignLimit=(t->expiry>alignStart && t->expiry-alignStart>20ULL)?alignStart+20ULL:t->expiry;
        ULONGLONG alignTick=alignStart;
        while((alignTick==alignStart || !DWORD(alignTick) || DWORD(alignTick)==t->prior) &&
              alignTick<alignLimit && tick()==t->prior) {
            SwitchToThread();alignTick=GetTickCount64();
        }
        while((!DWORD(alignTick) || DWORD(alignTick)==t->prior) && alignTick<t->expiry && tick()==t->prior) {
            SwitchToThread();alignTick=GetTickCount64();
        }
        product.identity(true);out.beforeTick=tick();out.sendBeginTick=GetTickCount64();out.sendBeginQpc=qpc();
        const DWORD sendStamp=DWORD(out.sendBeginTick);
        require(out.beforeTick==t->prior && sendStamp && sendStamp!=t->prior &&
                wu02::validSendWindow(t->begin,out.sendBeginTick,out.sendBeginTick,t->expiry),
                "input changed/expired before send");
        for(DWORD i=0;i+1<t->plan.count;++i) batch[i].ki.time=sendStamp;
        out.inserted=SendInput(t->plan.count,batch,sizeof(INPUT));out.sendEndQpc=qpc();out.sendEndTick=GetTickCount64();
        // A partial batch aborts; no input against a potentially changed foreground.
        require(out.inserted==t->plan.count && wu02::validSendWindow(t->begin,out.sendBeginTick,out.sendEndTick,t->expiry),
                "incomplete authenticated input");
        const DWORD n=t->action==1?24:t->plan.count;
        const auto until=std::min(t->expiry,GetTickCount64()+80);
        for(;;) {
            BYTE op=2;std::array<BYTE,24> receipt{};
            t->kernel->io(&op,1,true);t->kernel->io(receipt.data(),n,false);out.receiptQpc=qpc();
            out.productReceiptLen=n;std::copy_n(receipt.data(),out.rawCount,out.rawReceipt.data());
            if(t->action==1) {
                out.altReceipt=receipt;require(receipt[4]!=3,"Alt+Space mask failed");
            }
            bool all=true;
            for(DWORD i=0;i<out.rawCount;++i) {
                require(!(out.rawReceipt[i]&~0x1f),"unknown consumer receipt");
                // Registered WM_HOTKEY and local WM_KEY can legitimately consume no low-level
                // grant. Preserve their immediate snapshot; the controller must independently
                // prove the real route, every LL edge and the scene on the original clock.
                if(t->action==1) all=all && (out.rawReceipt[i]&1)!=0;
            }
            if(all && (t->action!=1 || out.altReceipt[4]==2)) break;
            require(GetTickCount64()<until,"missing product raw/mask receipt");Sleep(1);
        }
        const wu02::Recipe plan{t->plan.count,t->action==1,t->plan.codes};
        wu02::ReceiptProof proof{out.inserted,out.rawCount,out.productReceiptLen,out.maskCount,out.sendBeginQpc,out.sendEndQpc,
                                  out.receiptQpc,out.rawReceipt,out.altReceipt};
        require(wu02::validTransportReceipt(plan,proof),"invalid authenticated receipt");
        product.identity(false);out.afterTick=tick();BYTE done=1;t->kernel->io(&done,1,true);
        require(GetTickCount64()<t->expiry,"expired receipt");out.status=0;
    }
};
}
bool frameSelfTest(){return frameFixtures() && cancellationFixture();}
int run(int argc,wchar_t** argv) {
    try {
        require(argc==9 && !wcscmp(argv[1],L"--st01-bridge") && !wcscmp(argv[2],L"--dedicated-empty-test-session") &&
            p::validDesktop(argv[3]) && same(p::image(GetCurrentProcess()),verifier),"ST01 private session only");
        const auto tid=decimal(argv[8]);require(tid<=MAXDWORD,"invalid parent TID");
        std::array<HANDLE,4> h{inherited(argv[4]),inherited(argv[5]),inherited(argv[6]),inherited(argv[7])};
        for(size_t i=0;i<h.size();++i) for(size_t j=0;j<i;++j) require(h[i]!=h[j],"duplicate inherited handle");
        Peer peer(take(h[2]),take(h[3]),DWORD(tid),argv[3]);Channel channel(take(h[0]),take(h[1]),peer);
        Product product(peer);State state;Ticket ticket{product};
        while(!state.closed) {
            peer.verify();
            const auto now=GetTickCount64();DWORD timeout=250;
            if(ticket.pending) {require(now<ticket.pending->expiry,"expired prepare");timeout=DWORD(std::min<ULONGLONG>(timeout,ticket.pending->expiry-now));}
            Header header{};DWORD a{},b{};
            if(!channel.receive(header,a,b,timeout)) continue;
            require(state.accept(header,a,b),"invalid ST01 frame, ordinal or generation");
            switch(header.op) {
            case 1:channel.reply(header,product.start());break;
            case 3:{
                Ready ready{};
                struct Erase {Ready& r;~Erase(){SecureZeroMemory(&r,sizeof(r));}} erase{ready};
                ticket.prepare(header.seq,state.ordinal,a,b,ready);channel.reply(header,ready);break;
            }
            case 4:{Sent sent{};ticket.send(a,sent);channel.reply(header,sent);break;}
            case 6:product.finish();channel.reply(header,DWORD(0));break;
            default:throw std::runtime_error("unexpected ST01 operation");
            }
        }
        return 0;
    } catch(const std::exception& e) {
        // Only fixed own categories from runtime_error enter diagnostics.
        if(typeid(e)==typeid(std::runtime_error)) std::cerr<<"ST01 bridge: "<<e.what()<<'\n';
        else std::cerr<<"ST01 bridge: local verification failed\n";
    } catch(...) {std::cerr<<"ST01 bridge: failure\n";}
    return 2;
}
}

