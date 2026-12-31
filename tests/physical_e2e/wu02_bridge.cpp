// Purpose: explicit private-desktop WU02 native owner and fixed pipe controller.
// Entry: coop_physical_verifier.exe --wu02-bridge --dedicated-empty-test-session.
// Scope: verified staged warm host, five recipes, inherited anonymous IPC only.
// Thread: native window/input owner STA; bounded pipe transport worker.
// Ownership: original six images pinned; only own nested product job/anchor.
// Failure: reject foreign identity, stale transaction, missing proof or cleanup.
#include "wu02_bridge.h"
#include "release_session.h"
#include "../../include/coop/PhysicalInput.h"
#include <tlhelp32.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cwchar>
#include <mutex>
#include <thread>

namespace physical::wu02 {
namespace {
// Only literal categories enter the private receipt. Never persist what(), IPC
// payloads, tickets, command lines, image paths or Win32-formatted messages.
struct ProbeError : std::runtime_error {
    const char* category;
    DWORD error;
    ProbeError(const char* label,DWORD code):std::runtime_error(label),category(label),error(code) {}
};
struct BridgeDiagnostic {
    fs::path run;
    std::wstring theme;
    const char* stage="bootstrap";
    std::optional<PregrantReply> deniedPregrant;
    void write(const char* reason,std::optional<DWORD> error) const noexcept {
        if(run.empty()) return; // no artifact for unverified arguments or peer
        try {
            // Deny rename/reparse while opening the fixed, exclusive leaf.
            std::vector<Handle> locks;
            for(const auto& path:{root,root/L".build",root/L".build"/L"wu02",run}) {
                auto lock=take(CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
                BY_HANDLE_FILE_INFORMATION info{};
                if(!GetFileInformationByHandle(lock.get(),&info) || !(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)
                   || info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) return;
                locks.emplace_back(std::move(lock));
            }
            const auto path=run/(L"native-"+theme+L"-failure.json");
            auto f=take(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            char result[768]{};
            const auto number=error?std::to_string(*error):std::string("null");
            std::string extra;
            if(deniedPregrant) {
                const auto& p=*deniedPregrant;
                extra=",\"pregrant_status\":"+std::to_string(p.status)+
                    ",\"pregrant_winerror\":"+std::to_string(p.winerror)+
                    ",\"pregrant_target_pid\":"+std::to_string(p.targetPid)+
                    ",\"pregrant_prepare_sequence\":"+std::to_string(p.prepareSequence)+
                    ",\"pregrant_target_birth\":"+std::to_string(p.targetBirth)+
                    ",\"pregrant_owner_anchor\":"+std::to_string(p.ownerAnchor)+
                    ",\"pregrant_qpc\":"+std::to_string(p.qpc);
            }
            const int n=std::snprintf(result,sizeof(result),
                "{\"stage\":\"%s\",\"reason\":\"%s\",\"winerror\":%s%s}\n",stage,reason,number.c_str(),extra.c_str());
            DWORD wrote{};
            if(n>0 && size_t(n)<sizeof(result)) WriteFile(f.get(),result,DWORD(n),&wrote,nullptr);
        } catch(...) {} // never replace the failed gate or open another destination
    }
    void currentFailure() const noexcept {
        try {throw;}
        catch(const ProbeError& e) {write(e.category,e.error);}
        catch(const std::exception& e) {
            const char* reason="native_failure";
            for(auto fixed:{"retained guard identity","retained guard status","retained guard did not stop",
                            "job member identity","unverified product job identity","unexpected product job state",
                            "unexpected startup member identity","retained startup member identity",
                            "retained startup member lost","startup retention limit",
                            "guard retention limit","product identity lost","partial product job membership",
                            "host or shell absent from exact job","warm host unexpectedly shown","host lost",
                            "job process identity","host and GPUI startup timeout","native anchor activation refused",
                            "native anchor lost","control pipe closed","control response unavailable","expired search pregrant"})
                if(std::string_view(e.what())==fixed) {reason=fixed;break;}
            write(reason,std::nullopt);
        } catch(...) {write("unknown_native_failure",std::nullopt);}
    }
};
ULONGLONG handoffQpc() {
    LARGE_INTEGER now{};
    require(QueryPerformanceCounter(&now) && now.QuadPart>0,"foreground handoff clock unavailable");
    return static_cast<ULONGLONG>(now.QuadPart);
}
bool alive(HANDLE process) noexcept {return process && WaitForSingleObject(process,0)==WAIT_TIMEOUT;}
ULONGLONG born(HANDLE process) {
    FILETIME creation{},exit{},kernel{},user{};
    if(!GetProcessTimes(process,&creation,&exit,&kernel,&user)) throw ProbeError("process_birth",GetLastError());
    const auto time=(ULONGLONG(creation.dwHighDateTime)<<32)|creation.dwLowDateTime;
    require(time!=0,"invalid process birth");return time;
}
std::wstring objectName(HANDLE h) {
    wchar_t name[128]{};DWORD used{};
    require(h && GetUserObjectInformationW(h,UOI_NAME,name,sizeof(name),&used),"desktop identity unavailable");
    return name;
}
fs::path imagePath(HANDLE process) {
    wchar_t path[32768]{};DWORD size=32768;
    if(!QueryFullProcessImageNameW(process,0,path,&size)) throw ProbeError("image_identity",GetLastError());
    require(size && size<32768,"image identity unavailable");
    return fs::path(std::wstring(path,size));
}
bool samePath(const fs::path& a,const fs::path& b) {return !_wcsicmp(a.c_str(),b.c_str());}
bool inJob(HANDLE process,HANDLE job) noexcept {
    BOOL member{};return IsProcessInJob(process,job,&member)!=FALSE && member;
}
DWORD parentPid() {
    const auto snapshot=take(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
    PROCESSENTRY32W p{sizeof(p)};
    for(BOOL ok=Process32FirstW(snapshot.get(),&p);ok;ok=Process32NextW(snapshot.get(),&p))
        if(p.th32ProcessID==GetCurrentProcessId()) return p.th32ParentProcessID;
    return 0;
}
ULONGLONG decimal(std::wstring_view s) {
    require(!s.empty() && s.size()<=20 &&
        std::all_of(s.begin(),s.end(),[](wchar_t c){return c>=L'0' && c<=L'9';}),"invalid inherited handle");
    std::wstring value(s);wchar_t* end{};errno=0;
    const auto n=std::wcstoull(value.c_str(),&end,10);
    require(n && !errno && end==value.data()+value.size() && std::to_wstring(n)==value,"invalid handle value");
    return n;
}
HANDLE inherited(std::wstring_view s) {
    auto h=reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(decimal(s)));
    require(h!=INVALID_HANDLE_VALUE && SetHandleInformation(h,HANDLE_FLAG_INHERIT,0)!=FALSE,"invalid inherited handle");
    return h;
}
struct Peer {
    Handle parent,job,thread;
    DWORD pid{},tid{};
    ULONGLONG creation{};
    std::wstring desk;
    Peer(Handle p,Handle j,DWORD threadId,std::wstring desktop)
        :parent(std::move(p)),job(std::move(j)),thread(take(OpenThread(THREAD_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,threadId))),
         pid(GetProcessId(parent.get())),tid(threadId),creation(born(parent.get())),desk(std::move(desktop)) {
        require(pid && pid==parentPid() && pid!=GetCurrentProcessId() &&
                GetProcessIdOfThread(thread.get())==pid,"wrong controller identity");
        const auto base=imagePath(parent.get()).filename().native();
        require(!_wcsicmp(base.c_str(),L"python.exe") || !_wcsicmp(base.c_str(),L"python3.exe"),"unexpected controller image");
        require(creation<=born(GetCurrentProcess()),"stale controller");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        require(QueryInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&limits,sizeof(limits),nullptr) &&
                (limits.BasicLimitInformation.LimitFlags&JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE),"missing supervisor job policy");
        verify();
    }
    void verify() const {
        require(alive(parent.get()) && alive(thread.get()) && GetProcessId(parent.get())==pid &&
            GetProcessIdOfThread(thread.get())==pid && born(parent.get())==creation &&
            inJob(GetCurrentProcess(),job.get()) && inJob(parent.get(),job.get()),"controller or job lost");
        require(validDesktopName(desk) && objectName(GetProcessWindowStation())==L"WinSta0" &&
            objectName(GetThreadDesktop(GetCurrentThreadId()))==desk &&
            objectName(GetThreadDesktop(tid))==desk &&
            coop::physical_input::privateDesktop(GetCurrentThreadId()),"private controller desktop lost");
        HDESK current=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
        require(current!=nullptr,"input desktop unavailable");
        try {
            const bool match=objectName(current)==desk;
            CloseDesktop(current);current=nullptr;
            require(match,"input desktop mismatch");
        } catch(...) {if(current) CloseDesktop(current);throw;}
    }
};
bool readExact(HANDLE pipe,void* dest,DWORD size,HANDLE stop) noexcept {
    auto* p=static_cast<BYTE*>(dest);
    while(size) {
        if(WaitForSingleObject(stop,0)!=WAIT_TIMEOUT) return false;
        DWORD got{};if(!ReadFile(pipe,p,size,&got,nullptr) || !got || got>size) return false;
        p+=got;size-=got;
    }
    return true;
}
bool writeExact(HANDLE pipe,const void* source,DWORD size,HANDLE stop) noexcept {
    const auto* p=static_cast<const BYTE*>(source);
    while(size) {
        if(WaitForSingleObject(stop,0)!=WAIT_TIMEOUT) return false;
        DWORD sent{};if(!WriteFile(pipe,p,size,&sent,nullptr) || !sent || sent>size) return false;
        p+=sent;size-=sent;
    }
    return true;
}
// A diagnostic-only wall-clock span on this bridge's own GUI thread. Preserve
// Win32 last-error across QPC, and retain raw BOOL/HWND results (zero is
// legitimate for ShowWindow and SetFocus). No I/O or extra message pumping.
struct HelloSpan {
    ULONGLONG begin{},end{},result{};
    static ULONGLONG raw(BOOL v) noexcept { return static_cast<DWORD>(v); }
    static ULONGLONG raw(HWND v) noexcept { return reinterpret_cast<ULONG_PTR>(v); }
    template<class F> static auto measure(HelloSpan* slot,F call) {
        if(!slot) return call();
        const DWORD incoming=GetLastError();
        slot->begin=handoffQpc();
        SetLastError(incoming);
        const auto value=call();
        const DWORD last=GetLastError();
        slot->end=handoffQpc();
        slot->result=raw(value);
        SetLastError(last);
        return value;
    }
};
struct HelloFocusPass {
    HelloSpan checked,foreground,firstSetFocus;
    unsigned setFocusCalls{};
};
struct HelloTiming {
    HelloSpan create,show;
    HelloFocusPass first,restore;
};

// Only the exact existing, same-thread STATIC fixture is subclassed. The
// observer never sends input/messages, captures raw parameters or touches any
// other HWND. Fixed QPC slots, no allocation or I/O in the measured dispatch.
struct FocusTrace {
    struct Sample { const char* tag; ULONGLONG begin,end; DWORD menu; };
    static thread_local FocusTrace* self;
    std::array<Sample,1024> samples{};
    size_t count{};
    bool overflow{},armed{};
    HWND anchor{}; WNDPROC prior{};
    Handle out{nullptr,CloseHandle};
    ULONGLONG hz{};
    HelloTiming hello;
    explicit FocusTrace(const BridgeDiagnostic& d) {
        LARGE_INTEGER f{};
        require(QueryPerformanceFrequency(&f) && f.QuadPart>0,"point QPC frequency unavailable");
        hz=static_cast<ULONGLONG>(f.QuadPart);
        out=openLeaf(d,L"-focus.qpc");
    }
    static Handle openLeaf(const BridgeDiagnostic& d,const wchar_t* suffix) {
        // The authenticated GUID run path is immutable while opening this
        // exclusive leaf. Never replace any existing file or follow links.
        std::vector<Handle> dirs;
        for(const auto& p:{root,root/L".build",root/L".build"/L"wu02",d.run}) {
            auto lock=take(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            BY_HANDLE_FILE_INFORMATION info{};
            require(GetFileInformationByHandle(lock.get(),&info) && (info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)
                    && !(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT),"point output directory redirected");
            dirs.emplace_back(std::move(lock));
        }
        return take(CreateFileW((d.run/(L"native-"+d.theme+suffix)).c_str(),GENERIC_WRITE,0,
            nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    }
    void writeHello(const BridgeDiagnostic& d,ULONGLONG birth) const {
        // Both Hello focus passes are now complete. Keep all emission out of
        // API spans and out of the later physical-ticket/first-frame path.
        auto leaf=openLeaf(d,L"-hello-timing.qpc");
        char line[256]{};
        auto write=[&](int n) {
            DWORD sent{};
            require(n>0 && size_t(n)<sizeof(line) && WriteFile(leaf.get(),line,DWORD(n),&sent,nullptr)
                    && sent==DWORD(n),"Hello timing receipt write");
        };
        write(std::snprintf(line,sizeof(line),"begin v=1 hz=%llu pid=%lu tid=%lu birth=%llu hwnd=%llu "
            "phase=warm first_setfocus_calls=%u restore_setfocus_calls=%u\n",hz,GetCurrentProcessId(),
            GetCurrentThreadId(),birth,static_cast<ULONGLONG>(reinterpret_cast<ULONG_PTR>(anchor)),
            hello.first.setFocusCalls,hello.restore.setFocusCalls));
        auto emit=[&](const char* tag,const HelloSpan& s) {
            require(s.begin && s.end>=s.begin,"incomplete Hello timing span");
            write(std::snprintf(line,sizeof(line),"%s %llu %llu raw=%llu\n",tag,s.begin,s.end,s.result));
        };
        emit("CreateWindowExW.anchor",hello.create);
        emit("ShowWindow.anchor",hello.show);
        emit("first.safeFocus.checked",hello.first.checked);
        emit("first.SetForegroundWindow",hello.first.foreground);
        emit("first.SetFocus.initial",hello.first.firstSetFocus);
        emit("restore.safeFocus.checked",hello.restore.checked);
        emit("restore.SetForegroundWindow",hello.restore.foreground);
        emit("restore.SetFocus.initial",hello.restore.firstSetFocus);
        write(std::snprintf(line,sizeof(line),"end\n"));
    }
    static ULONGLONG tick() noexcept {
        LARGE_INTEGER n{};QueryPerformanceCounter(&n);return static_cast<ULONGLONG>(n.QuadPart);
    }
    Sample* begin(const char* name) noexcept {
        if(!armed) return nullptr;
        if(count>=samples.size()) {overflow=true;return nullptr;}
        auto& s=samples[count++];s={name,tick(),0,0};return &s;
    }
    static void finish(Sample* s) noexcept {if(s) s->end=tick();}
    static const char* category(UINT msg,WPARAM w) noexcept {
        switch(msg) {
        case WM_NCACTIVATE: return w?"WM_NCACTIVATE.true":"WM_NCACTIVATE.false";
        case WM_ACTIVATE: return LOWORD(w)==WA_INACTIVE?"WM_ACTIVATE.inactive":"WM_ACTIVATE.active";
        case WM_ACTIVATEAPP:return w?"WM_ACTIVATEAPP.true":"WM_ACTIVATEAPP.false";
        case WM_SETFOCUS:return "WM_SETFOCUS";
        case WM_KILLFOCUS:return "WM_KILLFOCUS";
        case WM_GETOBJECT:return "WM_GETOBJECT";
        case WM_ENTERMENULOOP:return "WM_ENTERMENULOOP";
        case WM_EXITMENULOOP:return "WM_EXITMENULOOP";
        case WM_INITMENU:return "WM_INITMENU";
        case WM_INITMENUPOPUP:return "WM_INITMENUPOPUP";
        case WM_UNINITMENUPOPUP:return "WM_UNINITMENUPOPUP";
        case WM_SYSCOMMAND: return (w&0xfff0)==SC_KEYMENU?"WM_SYSCOMMAND.keymenu":
                                    (w&0xfff0)==SC_MOUSEMENU?"WM_SYSCOMMAND.mousemenu":nullptr;
        default:return nullptr;
        }
    }
    static LRESULT CALLBACK observe(HWND h,UINT msg,WPARAM wp,LPARAM lp) noexcept {
        // Installed only after retaining the original procedure; the bridge
        // owns and destroys the fixture on this thread before trace teardown.
        auto& t=*self;auto name=category(msg,wp);
        if(!name || !t.armed) return CallWindowProcW(t.prior,h,msg,wp,lp);
        const DWORD incoming=GetLastError();
        auto s=t.begin(name);
        SetLastError(incoming);
        const auto value=CallWindowProcW(t.prior,h,msg,wp,lp);
        // Preserve the target procedure's last-error contract after observing.
        const DWORD error=GetLastError();
        finish(s);
        if(s) {
            GUITHREADINFO info{sizeof(info)};
            s->menu=GetGUIThreadInfo(GetCurrentThreadId(),&info)?
                (info.flags&(GUI_INMENUMODE|GUI_SYSTEMMENUMODE|GUI_POPUPMENUMODE)):MAXDWORD;
        }
        SetLastError(error);
        return value;
    }
    void attach(HWND h) {
        require(h && !self && GetWindowThreadProcessId(h,nullptr)==GetCurrentThreadId(),"point anchor ownership");
        prior=reinterpret_cast<WNDPROC>(GetWindowLongPtrW(h,GWLP_WNDPROC));
        require(prior!=nullptr,"point anchor procedure missing");
        self=this;anchor=h;
        auto actual=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(h,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(&observe)));
        if(!actual){self=nullptr;anchor=nullptr;throw std::runtime_error("point anchor observation unavailable");}
        prior=actual;
    }
    void flush() {
        if(!out) return;
        armed=false;
        char line[192]{};DWORD n{};
        auto write=[&](int len) {
            require(len>0 && size_t(len)<sizeof(line) && WriteFile(out.get(),line,DWORD(len),&n,nullptr)
                    && n==DWORD(len),"point anchor output failed");
        };
        write(std::snprintf(line,sizeof(line),"begin hz=%llu count=%zu overflow=%d\n",hz,count,int(overflow)));
        for(size_t i=0;i<count;++i) {
            auto& s=samples[i];
            write(std::snprintf(line,sizeof(line),"%s %llu %llu menu=%lu\n",s.tag,s.begin,s.end,s.menu));
        }
        write(std::snprintf(line,sizeof(line),"end\n")); out.reset();
    }
    ~FocusTrace() {
        if(self==this) {
            if(IsWindow(anchor) && reinterpret_cast<WNDPROC>(GetWindowLongPtrW(anchor,GWLP_WNDPROC))==&observe)
                SetWindowLongPtrW(anchor,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(prior));
            self=nullptr;
        }
        if(out) try {flush();} catch(...) {}
    }
};
thread_local FocusTrace* FocusTrace::self=nullptr;
class Channel {
    Handle input_,output_;
    HANDLE parent_;
    Handle requestReady_=take(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    Handle responseReady_=take(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    Handle flushed_=take(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    Handle stop_=take(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    std::mutex mutex_;
    Request request_{};
    std::array<BYTE,sizeof(Header)+sizeof(ReadyReply)> response_{};
    DWORD length_{};
    std::atomic_bool failed_{};
    std::thread worker_;
    void fail() noexcept {failed_=true;SetEvent(requestReady_.get());SetEvent(flushed_.get());}
    void work() noexcept {
        for(;;) {
            Request req{};DWORD body[2]{};
            if(!readExact(input_.get(),&req.header,sizeof(req.header),stop_.get()) ||
               (req.header.bytes!=0 && req.header.bytes!=4 && req.header.bytes!=8) ||
               !readExact(input_.get(),body,req.header.bytes,stop_.get())) break;
            req.a=body[0];req.b=body[1];
            {
                std::lock_guard lock(mutex_);
                request_=req;
            }
            if(!SetEvent(requestReady_.get())) break;
            HANDLE waits[]{stop_.get(),parent_,responseReady_.get()};
            if(WaitForMultipleObjects(3,waits,FALSE,INFINITE)!=WAIT_OBJECT_0+2) break;
            decltype(response_) bytes{};
            DWORD size{};
            {
                std::lock_guard lock(mutex_);
                size=length_;bytes=response_;
                SecureZeroMemory(response_.data(),response_.size());length_=0;
            }
            const bool sent=size && size<=bytes.size() && writeExact(output_.get(),bytes.data(),size,stop_.get());
            SecureZeroMemory(bytes.data(),bytes.size());
            if(!sent || !SetEvent(flushed_.get())) break;
            if(req.header.op==WORD(Op::Stop)) return;
        }
        fail();
    }
    DWORD waitEvent(HANDLE event,DWORD ms) {
        const auto until=GetTickCount64()+ms;
        HANDLE waits[]{parent_,event};
        for(;;) {
            const auto now=GetTickCount64();
            auto* const trace=FocusTrace::self;
            auto* waiting=trace?trace->begin("channel.wait"):nullptr;
            const auto result=MsgWaitForMultipleObjectsEx(2,waits,now>=until?0:DWORD(until-now),QS_ALLINPUT,MWMO_INPUTAVAILABLE);
            if(waiting) {
                FocusTrace::finish(waiting);
                waiting->tag=result==WAIT_OBJECT_0+2?"channel.wait.messages":result==WAIT_OBJECT_0+1?
                    "channel.wait.completion":result==WAIT_TIMEOUT?"channel.wait.timeout":"channel.wait.other";
            }
            if(result==WAIT_OBJECT_0+2) {
                auto* pumping=trace?trace->begin("channel.pump"):nullptr;
                pump(0);FocusTrace::finish(pumping);
                if(GetTickCount64()>=until) return WAIT_TIMEOUT;continue;
            }
            return result;
        }
    }
public:
    Channel(Handle read,Handle write,const Peer& peer)
        :input_(std::move(read)),output_(std::move(write)),parent_(peer.parent.get()) {
        ULONG client{},server{};
        require(input_ && output_ && GetFileType(input_.get())==FILE_TYPE_PIPE &&
            GetFileType(output_.get())==FILE_TYPE_PIPE &&
            GetNamedPipeClientProcessId(input_.get(),&client) && client==peer.pid &&
            GetNamedPipeServerProcessId(output_.get(),&server) && server==peer.pid,"wrong inherited control pipe peer");
        worker_=std::thread([this]{work();});
    }
    void announceGuiReady(DWORD thread,ULONGLONG creation,HWND anchor) {
        struct Bootstrap {char magic[4];DWORD version,pid,tid;ULONGLONG birth,anchor;};
        static_assert(sizeof(Bootstrap)==32 && offsetof(Bootstrap,birth)==16);
        const Bootstrap packet{{'W','U','Q','1'},1,GetCurrentProcessId(),thread,creation,
            reinterpret_cast<ULONG_PTR>(anchor)};
        // The worker cannot write until the controller sends its first request.
        require(writeExact(output_.get(),&packet,sizeof(packet),stop_.get()),"GUI readiness unavailable");
    }
    ~Channel() {
        SetEvent(stop_.get());
        if(worker_.joinable()) {
            for(int i=0;i<20;++i) {
                CancelSynchronousIo(worker_.native_handle());
                if(WaitForSingleObject(worker_.native_handle(),50)==WAIT_OBJECT_0) {worker_.join();break;}
            }
            // Escalate only our own disposable verifier if a broken pipe driver
            // never returns. Closing the product kill-on-close job is automatic.
            if(worker_.joinable()) TerminateProcess(GetCurrentProcess(),2);
        }
        SecureZeroMemory(response_.data(),response_.size());
    }
    bool receive(Request& destination,DWORD ms) {
        auto result=waitEvent(requestReady_.get(),ms);
        if(result==WAIT_TIMEOUT && !failed_) return false;
        require(result==WAIT_OBJECT_0+1 && !failed_,"control pipe closed");
        {
            std::lock_guard lock(mutex_);
            destination=request_;
        }
        return true;
    }
    template<class T> void respond(const Header& h,const T& payload) {
        static_assert(sizeof(T)<=sizeof(ReadyReply));
        const Header header{wireMagic,wireVersion,WORD(h.op|0x8000u),h.seq,DWORD(sizeof(T))};
        {
            std::lock_guard lock(mutex_);
            require(!length_,"unconsumed control response");
            std::memcpy(response_.data(),&header,sizeof(header));
            std::memcpy(response_.data()+sizeof(header),&payload,sizeof(payload));
            length_=DWORD(sizeof(header)+sizeof(payload));
        }
        require(SetEvent(responseReady_.get()) && waitEvent(flushed_.get(),2000)==WAIT_OBJECT_0+1 && !failed_,
                "control response unavailable");
    }
};
void checkNoProducts() {
    const auto snapshot=take(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
    PROCESSENTRY32W p{sizeof(p)};
    require(Process32FirstW(snapshot.get(),&p)!=FALSE,"process enumeration");
    do {
        for(auto name:{L"CoopTools.exe",L"CoopTools_GpuiShell.exe",L"CoopTools_PhotoViewer.exe",
                       L"CoopTools_SearchService.exe",L"CoopTools_KeyGuard.exe",L"coop-tools-cli.exe"})
            require(_wcsicmp(name,p.szExeFile)!=0,"existing product process");
    } while(Process32NextW(snapshot.get(),&p));
    require(GetLastError()==ERROR_NO_MORE_FILES,"partial process enumeration");
    for(auto pipe:{LR"(\\.\pipe\CoopTools.Kernel.v1)",LR"(\\.\pipe\CoopTools.Search.v1)"})
        require(!WaitNamedPipeW(pipe,1) && GetLastError()==ERROR_FILE_NOT_FOUND,"existing product pipe");
    Handle wake(OpenEventW(SYNCHRONIZE,FALSE,L"Local\\CoopTools.Host.v1"),CloseHandle);
    require(!wake && GetLastError()==ERROR_FILE_NOT_FOUND,"existing product host");
}
bool exactWindow(HWND w,DWORD pid,DWORD tid,const RECT& box,bool focus) noexcept {
    DWORD actual{};
    RECT r{};
    GUITHREADINFO gui{sizeof(gui)};
    return w && IsWindowVisible(w) && !IsIconic(w) && GetWindowThreadProcessId(w,&actual)==tid &&
        actual==pid && GetWindowRect(w,&r) && EqualRect(&r,&box) &&
        (!focus || (GetForegroundWindow()==w && GetGUIThreadInfo(tid,&gui) && gui.hwndFocus==w));
}
RECT expectedBox() {
    const int w=GetSystemMetrics(SM_CXSCREEN),h=GetSystemMetrics(SM_CYSCREEN);
    require(GetSystemMetrics(SM_CMONITORS)==1 && w>=1120 && h>=740,"unsupported display fixture");
    return RECT{w-48,h-48,w-16,h-16};
}
void safeFocus(const Peer& peer,Context& c,const RECT& box,HelloFocusPass* pass=nullptr) {
    peer.verify();
    DWORD owner{};
    const auto current=GetForegroundWindow();
    if(current) require(GetWindowThreadProcessId(current,&owner) &&
        (owner==peer.pid || owner==GetCurrentProcessId() || owner==c.host_pid || owner==c.shell_pid),
        "foreign foreground");
    require(exactWindow(c.target,GetCurrentProcessId(),GetCurrentThreadId(),box,false),"native anchor lost");
    HelloSpan::measure(pass?&pass->foreground:nullptr,[&]{return SetForegroundWindow(c.target);});
    const auto end=GetTickCount64()+800;
    do {
        peer.verify();
        if(GetForegroundWindow()==c.target) {
            auto first=pass && ++pass->setFocusCalls==1 ? &pass->firstSetFocus : nullptr;
            HelloSpan::measure(first,[&]{return SetFocus(c.target);});
            if(exactWindow(c.target,GetCurrentProcessId(),GetCurrentThreadId(),box,true)) return;
        }
        pump(1);
    } while(GetTickCount64()<end);
    throw std::runtime_error("native anchor activation refused");
}
struct JobMembers {
    struct Guard {DWORD pid; ULONGLONG birth; Handle process;};
    const Peer& peer;
    const Session& s;
    ULONGLONG bridgeBorn;
    std::vector<Guard> guards;
    struct StartupMember {MemberIdentity identity;Handle process;};
    StartupIdentities startupIdentities;
    std::vector<StartupMember> startupMembers;
    MemberRole role(const fs::path& path) const {
        const auto& dir=s.ctx.release;
        if(samePath(path,dir/L"CoopTools_KeyGuard.exe")) return MemberRole::Guard;
        if(samePath(path,dir/L"CoopTools.exe")) return MemberRole::Host;
        if(samePath(path,dir/L"CoopTools_GpuiShell.exe")) return MemberRole::Shell;
        for(auto name:{L"CoopTools_PhotoViewer.exe",L"CoopTools_SearchService.exe",L"coop-tools-cli.exe"})
            if(samePath(path,dir/name)) return MemberRole::Auxiliary;
        return MemberRole::Unknown;
    }
    static bool jobProof(HANDLE process,HANDLE job) {
        BOOL member{};
        if(!IsProcessInJob(process,job,&member)) throw ProbeError("membership_query",GetLastError());
        return member!=FALSE;
    }
    static DWORD state(HANDLE p,std::optional<DWORD>& code) {
        const auto wait=WaitForSingleObject(p,0);
        if(wait==WAIT_FAILED) throw ProbeError("process_wait",GetLastError());
        if(wait==WAIT_OBJECT_0) {
            DWORD exit{};
            if(!GetExitCodeProcess(p,&exit)) throw ProbeError("process_status",GetLastError());
            code=exit;
        }
        return wait;
    }
    void verifyGuard(const Guard& g,bool final=false) const {
        // PID cannot be recycled while this handle is held. The immutable path,
        // birth and both memberships were verified on precisely this object.
        require(GetProcessId(g.process.get())==g.pid && born(g.process.get())==g.birth,"retained guard identity");
        std::optional<DWORD> exit;
        const auto wait=state(g.process.get(),exit);
        if(final) require(wait==WAIT_OBJECT_0,"retained guard did not stop");
        // Job membership cannot migrate off a job. Both successes below
        // refer to the initial double job proof on this same still-held object;
        // re-opening or querying a process mid-retirement would reintroduce the race.
        require(admitMember(MemberRole::Guard,g.pid,g.birth,true,true,s.ctx.host_pid,0,s.ctx.shell_pid,0,
                            bridgeBorn,wait,exit),"retained guard status");
    }
    // Startup observes the SAME job scan used to discover the shell. A
    // never-proven vanished PID still fails closed, regardless of its name.
    bool inspect(DWORD id,bool startup,ULONGLONG hostBorn=0,ULONGLONG shellBorn=0) {
        for(const auto& g:guards) if(g.pid==id) {verifyGuard(g);return true;}
        auto raw=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,id);
        if(!raw) throw ProbeError("unproven_job_member",GetLastError());
        auto p=take(raw);
        require(GetProcessId(p.get())==id,"job member identity");
        const auto kind=role(imagePath(p.get()));
        const auto birth=born(p.get());
        const bool inner=jobProof(p.get(),s.job.get()),outer=jobProof(p.get(),peer.job.get());
        require(kind!=MemberRole::Unknown && birth>=bridgeBorn && inner && outer,"unverified product job identity");
        std::optional<DWORD> exit;
        const auto wait=state(p.get(),exit);
        if(startup && kind!=MemberRole::Guard) {
            const MemberIdentity identity{kind,id,birth};
            require(startupIdentities.observe(identity,inner,outer,s.ctx.host_pid,born(s.host.get()),bridgeBorn,wait),
                    "unexpected startup member identity");
            for(const auto& prior:startupMembers) {
                if(prior.identity.pid!=id) continue;
                require(prior.identity==identity && GetProcessId(prior.process.get())==id &&
                        born(prior.process.get())==birth && alive(prior.process.get()),"retained startup member identity");
                return false;
            }
            require(startupMembers.size()<64,"startup retention limit");
            startupMembers.push_back({identity,std::move(p)});
            return false; // Session still retains the exact shell for its own shutdown proof
        }
        require(admitMember(kind,id,birth,inner,outer,s.ctx.host_pid,hostBorn,s.ctx.shell_pid,shellBorn,
                            bridgeBorn,wait,exit),"unexpected product job state");
        if(kind!=MemberRole::Guard) return false;
        require(guards.size()<64,"guard retention limit");
        guards.push_back({id,birth,std::move(p)});
        return true;
    }
};
void checkProducts(const Peer& peer,const Session& s,ULONGLONG hostBorn,ULONGLONG shellBorn,JobMembers& members) {
    peer.verify();
    require(alive(s.host.get()) && alive(s.shell.get()) && GetProcessId(s.host.get())==s.ctx.host_pid &&
        GetProcessId(s.shell.get())==s.ctx.shell_pid && born(s.host.get())==hostBorn && born(s.shell.get())==shellBorn &&
        samePath(imagePath(s.host.get()),s.ctx.release/L"CoopTools.exe") &&
        samePath(imagePath(s.shell.get()),s.ctx.release/L"CoopTools_GpuiShell.exe"),"product identity lost");
    alignas(8) BYTE block[2048]{};
    auto* ids=reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(block);
    require(s.job && QueryInformationJobObject(s.job.get(),JobObjectBasicProcessIdList,block,sizeof(block),nullptr) &&
        ids->NumberOfAssignedProcesses==ids->NumberOfProcessIdsInList &&
        ids->NumberOfProcessIdsInList<=(sizeof(block)-offsetof(JOBOBJECT_BASIC_PROCESS_ID_LIST,ProcessIdList))/sizeof(ULONG_PTR),
        "partial product job membership");
    bool hostSeen=false,shellSeen=false;
    for(DWORD i=0;i<ids->NumberOfProcessIdsInList;++i) {
        const auto id=DWORD(ids->ProcessIdList[i]);
        members.inspect(id,false,hostBorn,shellBorn);
        hostSeen|=id==s.ctx.host_pid;shellSeen|=id==s.ctx.shell_pid;
    }
    // Reconcile the entire observed non-Guard startup cohort against this
    // complete first census, using the same held objects. Even normal zero
    // exit or disappearance before HELLO is forbidden for those roles.
    for(const auto& prior:members.startupMembers) {
        const auto p=prior.process.get();
        const bool present=std::find(ids->ProcessIdList,ids->ProcessIdList+ids->NumberOfProcessIdsInList,
                                     ULONG_PTR(prior.identity.pid))!=ids->ProcessIdList+ids->NumberOfProcessIdsInList;
        require(present && alive(p),"retained startup member lost");
        const MemberIdentity current{members.role(imagePath(p)),GetProcessId(p),born(p)};
        const bool inner=JobMembers::jobProof(p,s.job.get()),outer=JobMembers::jobProof(p,peer.job.get());
        const auto wait=WaitForSingleObject(p,0);
        require(admitRetainedStartup(prior.identity,current,present,inner,outer,s.ctx.host_pid,hostBorn,
                                    s.ctx.shell_pid,shellBorn,members.bridgeBorn,wait),"retained startup member identity");
    }
    // A guard that vanished from a later job snapshot can still have failed.
    for(const auto& g:members.guards) members.verifyGuard(g);
    require(hostSeen && shellSeen && alive(s.host.get()) && alive(s.shell.get()),"host or shell absent from exact job");
    members.startupMembers.clear();
}
}

static int runVerifiedBridge(int argc,wchar_t** argv,BridgeDiagnostic& diag) {
    require(argc==11 && std::wstring_view(argv[2])==L"--dedicated-empty-test-session" &&
        validRunId(argv[3]) && validTheme(argv[4]) && validDesktopName(argv[5]),"invalid WU02 bridge arguments");
    const auto executable=root/L".build"/L"wu02"/L"native"/L"coop_physical_verifier.exe";
    check_tree(executable.parent_path());
    require(samePath(imagePath(GetCurrentProcess()),executable),"wrong native bridge image path");
    const auto selfImage=take(CreateFileW(executable.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION identity{};
    require(GetFileInformationByHandle(selfImage.get(),&identity) && identity.nNumberOfLinks==1 &&
            !(identity.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)),"redirected bridge image");
    const auto tidValue=decimal(argv[10]);
    require(tidValue<=MAXDWORD,"invalid parent thread");
    std::array<HANDLE,4> handles{
        inherited(argv[6]),inherited(argv[7]),inherited(argv[8]),inherited(argv[9])};
    for(size_t i=0;i<handles.size();++i) for(size_t j=0;j<i;++j)
        require(handles[i]!=handles[j],"duplicate inherited handle");
    Peer peer(take(handles[2]),take(handles[3]),DWORD(tidValue),argv[5]);
    diag.theme=argv[4];
    diag.run=root/L".build"/L"wu02"/argv[3];
    wchar_t flag[3]{};
    std::unique_ptr<FocusTrace> point;
    if(GetEnvironmentVariableW(L"COOP_WU02_FOCUS_PROBE",flag,3)==1 && flag[0]==L'1')
        point=std::make_unique<FocusTrace>(diag);
    Channel channel(take(handles[0]),take(handles[1]),peer);
    require(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)!=FALSE,"bridge DPI policy");
    Context c;
    c.work=root/L".build/wu02"/argv[3]/argv[4];
    c.release=c.work/L"portable";
    c.release.make_preferred();
    Session session(c);
    PreparedInput ticket;
    ProtocolState protocol;
    const auto bridgeBorn=born(GetCurrentProcess());
    JobMembers members{peer,session,bridgeBorn,{},{},{}};
    const auto box=expectedBox();
    // Establish this thread's USER queue before the parent attempts its
    // single exact-PID grant. This stage creates no window and sends no input.
    MSG bootstrap{};
    PeekMessageW(&bootstrap,nullptr,0,0,PM_NOREMOVE);
    peer.verify();
    const auto controllerAnchor=GetForegroundWindow();
    require(exactWindow(controllerAnchor,peer.pid,peer.tid,box,true),"expected controller bootstrap anchor");
    channel.announceGuiReady(GetCurrentThreadId(),bridgeBorn,controllerAnchor);
    ULONGLONG hostBorn{},shellBorn{};
    auto releaseAnchor=[&]() noexcept {
        if(!c.target) return;
        AllowSetForegroundWindow(peer.pid);
        ShowWindow(c.target,SW_HIDE);
        DestroyWindow(c.target);
        c.target=nullptr;
        MSG drain{};
        while(PeekMessageW(&drain,nullptr,0,0,PM_REMOVE)) {
            TranslateMessage(&drain);
            DispatchMessageW(&drain);
        }
    };
    struct Anchor {
        decltype(releaseAnchor)& release;
        ~Anchor(){release();}
    } anchor{releaseAnchor};
    bool stopped=false;
    std::optional<HandoffReply> searchHandoff;
    bool searchIssued=false;
    DWORD ocrHandoffs=0;
    WORD lastOp{};
    auto handoff=[&](DWORD mode,ULONGLONG receipt) {
        checkProducts(peer,session,hostBorn,shellBorn,members);
        HandoffReply proof{mode,2,c.shell_pid,0,shellBorn,reinterpret_cast<ULONG_PTR>(c.target)};
        const auto fg=GetForegroundWindow();
        proof.foregroundHwnd=reinterpret_cast<ULONG_PTR>(fg);
        proof.receiptQpc=receipt;
        DWORD owner{};
        require(fg && GetWindowThreadProcessId(fg,&owner),"foreground handoff identity unavailable");
        if(mode==1 && owner==c.shell_pid && IsWindowVisible(fg) && !IsIconic(fg)) {
            proof.status=1; // Product has already obtained foreground naturally.
        } else {
            require(exactWindow(c.target,GetCurrentProcessId(),GetCurrentThreadId(),box,true),
                    "not the actual foreground anchor for shell handoff");
            SetLastError(ERROR_SUCCESS);
            const auto ok=AllowSetForegroundWindow(c.shell_pid);
            proof.winerror=ok?0:GetLastError();
            proof.status=ok?0:2; // Never SetForegroundWindow against the product or retry.
        }
        proof.grantQpc=handoffQpc();
        return proof;
    };
    try {
        while(!stopped) {
            peer.verify();
            if(ticket.expires() && GetTickCount64()>=ticket.expires())
                throw std::runtime_error("expired WU02 ticket");
            const auto expires=ticket.expires();
            const auto now=GetTickCount64();
            const DWORD waitMs=expires ? DWORD(std::min<ULONGLONG>(250,expires>now?expires-now:0)) : 250;
            Request r{};
            if(!channel.receive(r,waitMs)) continue;
            require(accept(protocol,r.header,r.a,r.b),"invalid bridge wire/state");
            const WORD previous=lastOp;
            lastOp=r.header.op;
            diag.stage="request";
            if(searchHandoff) require(lastOp==WORD(Op::Handoff) && r.a==1,
                "pending search handoff evidence");
            switch(static_cast<Op>(r.header.op)) {
            case Op::Hello: {
                diag.stage="hello_anchor";
                require(exactWindow(GetForegroundWindow(),peer.pid,peer.tid,box,true),"expected synthetic controller anchor");
                // Refuse visible non-controller windows before launching anything.
                require(EnumWindows([](HWND w,LPARAM value)->BOOL{
                    if(!IsWindowVisible(w)) return TRUE;
                    DWORD pid{};return GetWindowThreadProcessId(w,&pid) && pid==DWORD(value);
                },LPARAM(peer.pid))!=FALSE,"foreign initial desktop window");
                diag.stage="hello_isolation";
                checkNoProducts();
                diag.stage="hello_staged_release";
                session.verify_staged_release();
                diag.stage="hello_create_anchor";
                const auto instance=GetModuleHandleW(nullptr);
                c.target=HelloSpan::measure(point?&point->hello.create:nullptr,[&] {
                    return CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",nullptr,WS_POPUP|WS_VISIBLE|SS_BLACKRECT|SS_NOTIFY,
                        box.left,box.top,box.right-box.left,box.bottom-box.top,nullptr,nullptr,instance,nullptr);
                });
                require(c.target!=nullptr,"cannot create native owner anchor");
                if(point) point->attach(c.target);
                HelloSpan::measure(point?&point->hello.show:nullptr,[&]{return ShowWindow(c.target,SW_SHOW);});
                auto focusPass=[&](HelloFocusPass* pass) {
                    HelloSpan::measure(pass?&pass->checked:nullptr,[&] {
                        safeFocus(peer,c,box,pass);
                        return TRUE; // The checked caller scope completed; not an API return.
                    });
                };
                focusPass(point?&point->hello.first:nullptr);
                diag.stage="hello_launch";
                auto inspect=[&](DWORD id){return members.inspect(id,true);};
                wchar_t pickerSwitch[2]{};
                if (GetEnvironmentVariableW(L"COOP_PICKER_DIAG",pickerSwitch,2)==1 && pickerSwitch[0]==L'1') {
                    peer.verify();
                    session.start(inspect,peer.parent.get(),peer.job.get());
                } else session.start(inspect);
                diag.stage="hello_members";
                hostBorn=born(session.host.get());shellBorn=born(session.shell.get());
                checkProducts(peer,session,hostBorn,shellBorn,members);
                diag.stage="hello_visible_windows";
                require(EnumWindows([](HWND w,LPARAM value)->BOOL{
                    if(!IsWindowVisible(w)) return TRUE;
                    DWORD pid{};return GetWindowThreadProcessId(w,&pid) &&
                        (pid==DWORD(value) || pid==GetCurrentProcessId());
                },LPARAM(peer.pid))!=FALSE,"warm host unexpectedly shown");
                diag.stage="hello_anchor_restore";
                focusPass(point?&point->hello.restore:nullptr);
                if(point) {
                    diag.stage="hello_timing_receipt";
                    point->writeHello(diag,bridgeBorn);
                }
                const HelloReply reply{0,GetCurrentProcessId(),c.host_pid,c.shell_pid,reinterpret_cast<ULONG_PTR>(c.target),
                    bridgeBorn,hostBorn,shellBorn,box.left,box.top,box.right,box.bottom};
                channel.respond(r.header,reply);
                break;
            }
            case Op::Focus: {
                diag.stage="focus";
                checkProducts(peer,session,hostBorn,shellBorn,members);
                safeFocus(peer,c,box);
                const HelloReply reply{0,GetCurrentProcessId(),c.host_pid,c.shell_pid,reinterpret_cast<ULONG_PTR>(c.target),
                    bridgeBorn,hostBorn,shellBorn,box.left,box.top,box.right,box.bottom};
                channel.respond(r.header,reply);
                break;
            }
            case Op::Prepare: {
                diag.stage="prepare";
                checkProducts(peer,session,hostBorn,shellBorn,members);
                require(exactWindow(c.target,GetCurrentProcessId(),GetCurrentThreadId(),box,true),"owner anchor changed");
                require(r.a!=1 || !searchIssued,"search handoff already issued");
                if(point && r.a==1) point->armed=true;
                ReadyReply reply;
                const bool ok=ticket.prepare(c,r.a,r.header.seq,r.b,peer.parent.get(),reply);
                struct Erase {ReadyReply& r;~Erase(){SecureZeroMemory(&r,sizeof(r));}} erase{reply};
                channel.respond(r.header,reply);
                require(ok,"native product ticket preparation failed");
                break;
            }
            case Op::Send: {
                diag.stage="send";
                checkProducts(peer,session,hostBorn,shellBorn,members);
                require(exactWindow(c.target,GetCurrentProcessId(),GetCurrentThreadId(),box,true),"owner anchor changed");
                SendReply reply;
                PregrantReply early{};
                auto* sending=point?point->begin("native.ticket.send"):nullptr;
                const bool ok=ticket.send(c,r.a,peer.parent.get(),reply,[&](DWORD sequence,ULONGLONG expiry) {
                    diag.stage="search_pregrant";
                    checkProducts(peer,session,hostBorn,shellBorn,members);
                    require(sequence==r.a && !searchIssued && !early.qpc && c.shell_pid!=ASFW_ANY &&
                        exactWindow(c.target,GetCurrentProcessId(),GetCurrentThreadId(),box,true),
                        "unverified pregrant scope");
                    early.targetPid=c.shell_pid;
                    early.targetBirth=shellBorn;
                    early.ownerAnchor=reinterpret_cast<ULONG_PTR>(c.target);
                    early.prepareSequence=sequence;
                    // The scope census may consume the remaining ticket
                    // lifetime. Check the original absolute expiry again
                    // immediately before authorizing, not a new deadline.
                    require(pregrantBeforeExpiry(expiry,GetTickCount64()),"expired search pregrant");
                    SetLastError(ERROR_SUCCESS);
                    const auto granted=AllowSetForegroundWindow(c.shell_pid);
                    early.winerror=granted?0:GetLastError();
                    early.status=granted?0:2;
                    early.qpc=handoffQpc();
                    if(!granted) {
                        diag.deniedPregrant=early;
                        throw ProbeError("search_pregrant_denied",early.winerror);
                    }
                    diag.stage="send";
                });
                FocusTrace::finish(sending);
                if(ok && reply.action==1) {
                    require(validSearchPregrant(early,c.shell_pid,shellBorn,reinterpret_cast<ULONG_PTR>(c.target),
                                reply.prepareSeq,reply.sendBeginQpc),"unverified original search pregrant");
                    searchIssued=true;
                    // Input may revoke ASFW. Keep the original post-receipt
                    // grant (or corroborated natural focus), without retries.
                    auto* giving=point?point->begin("native.handoff"):nullptr;
                    searchHandoff=handoff(1,reply.receiptQpc);
                    FocusTrace::finish(giving);
                    searchHandoff->pregrant=early;
                }
                channel.respond(r.header,reply);
                require(ok,"native input or product receipt failed");
                break;
            }
            case Op::Handoff: {
                diag.stage="handoff";
                if(r.a==1) {
                    require(previous==WORD(Op::Send) && searchHandoff.has_value(),"no fresh search handoff");
                    channel.respond(r.header,*searchHandoff);
                    searchHandoff.reset();
                } else {
                    require(previous==WORD(Op::Focus) && ocrHandoffs<2,"not a fresh OCR foreground handoff");
                    ++ocrHandoffs;
                    const auto proof=handoff(2,0);
                    channel.respond(r.header,proof);
                }
                break;
            }
            case Op::Cancel:
                ticket.cancel();channel.respond(r.header,DWORD(0));break;
            case Op::Stop:
                diag.stage="stop";
                if(point) point->flush();
                ticket.cancel();
                session.stop();
                for(const auto& g:members.guards) members.verifyGuard(g,true);
                require(!c.events.empty() && c.events.back().id=="shutdown" && c.events.back().pass,"product shutdown unverified");
                releaseAnchor();
                channel.respond(r.header,DWORD(0));stopped=true;break;
            default: throw std::runtime_error("unknown native action");
            }
        }
    } catch(...) {
        diag.currentFailure(); // first failure survives even a stuck cleanup/pipe worker
        ticket.cancel();
        if(session.job) try {session.stop();} catch(...) {}
        throw;
    }
    return 0;
}
int runWu02Bridge(int argc,wchar_t** argv) {
    BridgeDiagnostic diag;
    try {return runVerifiedBridge(argc,argv,diag);}
    catch(...) {diag.currentFailure();}
    return 2;
}
}
