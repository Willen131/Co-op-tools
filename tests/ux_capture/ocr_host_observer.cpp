// Purpose: Observe crashes only in the exact staged host retained by a WU02 diagnostic controller.
// Entry: Wu02OcrObserverStart / Wu02OcrObserverStop, called serially by controller.
// Scope: Same private Job, exact process handle/birth/image, diagnostic-only stage; never a product binary.
// Thread: A single dedicated debugger thread owns attach/events/detach. The caller never handles events.
// Ownership: Bounded metadata log; no dumps, symbol servers, strings or arbitrary memory contents.
// License: GPL-3.0
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#include <filesystem>
#include <memory>
#include <string>
#include <iterator>
#include <cstdarg>
#include <cstdio>
#include <atomic>

namespace {
namespace fs = std::filesystem;
using Str = std::wstring;
constexpr DWORD maxLogBytes=65536;
constexpr UINT32 maxFirstChanceStacks=2;
constexpr UINT32 maxFirstChanceEvents=12;
constexpr DWORD queryJob=JOB_OBJECT_QUERY;
bool validHandle(HANDLE h) noexcept { return h && h!=INVALID_HANDLE_VALUE; }
void close(HANDLE h) noexcept { if(validHandle(h)) CloseHandle(h); }
DWORD errorOr(DWORD fallback=ERROR_GEN_FAILURE) noexcept {
    const DWORD e=GetLastError();
    return e ? e : fallback;
}
bool same(const fs::path& a,const fs::path& b) noexcept {
    return _wcsicmp(a.c_str(),b.c_str())==0;
}
bool ordinary(const fs::path& p,bool dir) noexcept {
    const DWORD a=GetFileAttributesW(p.c_str());
    return a!=INVALID_FILE_ATTRIBUTES && !(a&FILE_ATTRIBUTE_REPARSE_POINT)
        && ((a&FILE_ATTRIBUTE_DIRECTORY)!=0)==dir;
}
bool localHierarchy(fs::path p) {
    if(!p.is_absolute() || p!=p.lexically_normal() ||
       !(same(p.root_name(),L"F:") || same(p.root_name(),L"D:")) ||
       !ordinary(p,false)) return false;
    p=p.parent_path();
    for(;;) {
        if(!ordinary(p,true)) return false;
        const auto parent=p.parent_path();
        if(parent==p) break;
        if(parent.empty()) return false;
        p=parent;
    }
    return true;
}
bool uuid(std::wstring_view s) noexcept {
    if(s.size()!=36) return false;
    for(size_t i=0;i<s.size();++i) {
        const auto n=s[i];
        const bool hyphen=i==8||i==13||i==18||i==23;
        if(hyphen ? n!=L'-' : !((n>=L'0'&&n<=L'9')||(n>=L'a'&&n<=L'f')||(n>=L'A'&&n<=L'F'))) return false;
    }
    return true;
}
bool stagePaths(const fs::path& exe,const fs::path& log) {
    const auto portable=exe.parent_path(),theme=portable.parent_path(),run=theme.parent_path();
    const auto wu=run.parent_path(),build=wu.parent_path();
    const auto palette=theme.filename().native();
    return localHierarchy(exe) && same(exe.filename(),L"CoopTools.exe") &&
        same(portable.filename(),L"portable") &&
        (palette==L"clay-light"||palette==L"clay-dark"||palette==L"blue-light"||palette==L"blue-dark") &&
        uuid(run.filename().native()) && same(wu.filename(),L"wu02") && same(build.filename(),L".build") &&
        ordinary(portable/L"portable.flag",false) && ordinary(portable/L"data",true) &&
        ordinary(portable/L"data"/L"pure_offline.flag",false) &&
        same(log,theme/L"ocr-host-exception.log");
}
bool privateDesktop() noexcept {
    const HDESK desk=GetThreadDesktop(GetCurrentThreadId());
    wchar_t name[256]{},inputName[256]{};
    const HDESK input=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    const bool sameInput=desk&&input&&GetUserObjectInformationW(desk,UOI_NAME,name,sizeof(name),nullptr)&&
        GetUserObjectInformationW(input,UOI_NAME,inputName,sizeof(inputName),nullptr)&&
        !_wcsicmp(name,inputName);
    if(input) CloseDesktop(input);
    if(!sameInput || !std::wstring_view(name).starts_with(L"CoopSoak-")) return false;
    auto suffix=std::wstring_view(name).substr(9);
    if(suffix.size()==38&&suffix.front()==L'{'&&suffix.back()==L'}') suffix=suffix.substr(1,36);
    return uuid(suffix);
}
ULONGLONG fileTime(FILETIME t) noexcept {
    return (static_cast<ULONGLONG>(t.dwHighDateTime)<<32)|t.dwLowDateTime;
}
ULONGLONG qpc() noexcept {
    LARGE_INTEGER now{};
    return QueryPerformanceCounter(&now) && now.QuadPart>0 ? static_cast<ULONGLONG>(now.QuadPart) : 0;
}
struct State {
    HANDLE host{},job{},log{},ready{},stop{},thread{};
    DWORD pid{};
    ULONGLONG birth{};
    fs::path exe;
    std::atomic<DWORD> startup{ERROR_IO_PENDING},result{ERROR_IO_PENDING};
    DWORD bytes{};
    DWORD logError{};
    ~State() {
        for(auto h:{thread,ready,stop,log,job,host}) close(h);
    }
    bool line(const char* format,...) noexcept {
        if(logError) return false;
        char buffer[8192]{};
        va_list args;
        va_start(args,format);
        const int length=std::vsnprintf(buffer,sizeof(buffer),format,args);
        va_end(args);
        if(length<=0 || length>=static_cast<int>(sizeof(buffer)) ||
           bytes>maxLogBytes || static_cast<DWORD>(length)>maxLogBytes-bytes) {
            logError=ERROR_BUFFER_OVERFLOW;
            return false;
        }
        DWORD written{};
        if(!WriteFile(log,buffer,static_cast<DWORD>(length),&written,nullptr) ||
           written!=static_cast<DWORD>(length) || !FlushFileBuffers(log)) {
            logError=ERROR_WRITE_FAULT;
            return false;
        }
        bytes+=written;
        return true;
    }
};
std::unique_ptr<State> active;
SRWLOCK lock=SRWLOCK_INIT;
struct ApiLock {
    ApiLock() noexcept { AcquireSRWLockExclusive(&lock); }
    ~ApiLock() { ReleaseSRWLockExclusive(&lock); }
};
bool verifyHost(const State& s) {
    FILETIME created{},exit{},kernel{},user{};
    wchar_t image[32768]{};
    DWORD n=static_cast<DWORD>(std::size(image));
    BOOL currentInside{},hostInside{};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    BOOL debugged{};
    return s.pid && s.pid!=GetCurrentProcessId() && s.birth &&
        GetProcessId(s.host)==s.pid && WaitForSingleObject(s.host,0)==WAIT_TIMEOUT &&
        GetProcessTimes(s.host,&created,&exit,&kernel,&user) && fileTime(created)==s.birth &&
        IsProcessInJob(GetCurrentProcess(),s.job,&currentInside) && currentInside &&
        IsProcessInJob(s.host,s.job,&hostInside) && hostInside &&
        QueryInformationJobObject(s.job,JobObjectExtendedLimitInformation,&limits,sizeof(limits),nullptr) &&
        (limits.BasicLimitInformation.LimitFlags&JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) &&
        QueryFullProcessImageNameW(s.host,0,image,&n) && n && same(s.exe,fs::path(image)) &&
        CheckRemoteDebuggerPresent(s.host,&debugged) && !debugged;
}
std::string plain(std::wstring_view value) {
    std::string text;
    text.reserve(value.size());
    for(const auto c:value) text+=c>=32 && c<=126 ? static_cast<char>(c) : '_';
    return text;
}
void frame(State& s,DWORD64 pc,unsigned index,bool symbols) {
    MEMORY_BASIC_INFORMATION info{};
    std::string module="unknown";
    DWORD64 rva{};
    if(VirtualQueryEx(s.host,reinterpret_cast<void*>(pc),&info,sizeof(info)) && info.AllocationBase &&
       info.Type==MEM_IMAGE) {
        wchar_t name[32768]{};
        const auto base=static_cast<HMODULE>(info.AllocationBase);
        const auto n=GetModuleFileNameExW(s.host,base,name,static_cast<DWORD>(std::size(name)));
        if(n && n<std::size(name)) {
            module=plain(fs::path(name).filename().native());
            rva=pc-reinterpret_cast<DWORD64>(base);
        }
    }
    alignas(SYMBOL_INFO) BYTE storage[sizeof(SYMBOL_INFO)+MAX_SYM_NAME]{};
    auto* sym=reinterpret_cast<SYMBOL_INFO*>(storage);
    sym->SizeOfStruct=sizeof(SYMBOL_INFO);
    sym->MaxNameLen=MAX_SYM_NAME;
    DWORD64 disp{};
    const bool has=symbols && SymFromAddr(s.host,pc,&disp,sym);
    std::string text=has ? std::string(sym->Name,sym->NameLen) : "-";
    for(auto& c:text) if(static_cast<unsigned char>(c)<32 || static_cast<unsigned char>(c)>126) c='_';
    s.line("frame=%u pc=0x%llx module=%s rva=0x%llx symbol=%s disp=0x%llx\n",
           index,pc,module.c_str(),rva,text.c_str(),disp);
}
void report(State& s,const DEBUG_EVENT& e,bool unwind) noexcept {
    const auto& ex=e.u.Exception;
    s.line("exception=0x%08lX chance=%lu tid=%lu qpc=%llu\n",ex.ExceptionRecord.ExceptionCode,
           ex.dwFirstChance?1ul:2ul,e.dwThreadId,qpc());
    // Always publish the fault PC/module/RVA before any slower optional local unwind.
    try {
        frame(s,reinterpret_cast<DWORD64>(ex.ExceptionRecord.ExceptionAddress),0,false);
    } catch (...) {
        s.line("stack_error code=%lu\n",static_cast<DWORD>(ERROR_GEN_FAILURE));
    }
    if(!unwind || s.logError) return;
    const HANDLE thread=OpenThread(THREAD_GET_CONTEXT|THREAD_QUERY_INFORMATION,FALSE,e.dwThreadId);
    if(!thread) { s.line("stack_error code=%lu\n",errorOr()); return; }
    CONTEXT ctx{};
    ctx.ContextFlags=CONTEXT_FULL;
    if(GetProcessIdOfThread(thread)!=s.pid || !GetThreadContext(thread,&ctx)) {
        s.line("stack_error code=%lu\n",errorOr(ERROR_ACCESS_DENIED));
        close(thread);
        return;
    }
    // DbgHelp reads only unwind/symbol information for this stopped target. Never use
    // inherited symbol paths, an embedded remote PDB path, a symbol server, or a dump.
    const DWORD oldOptions=SymGetOptions();
    SymSetOptions(SYMOPT_UNDNAME|SYMOPT_DEFERRED_LOADS|SYMOPT_FAIL_CRITICAL_ERRORS|
                  SYMOPT_NO_PROMPTS|SYMOPT_IGNORE_NT_SYMPATH|SYMOPT_DISABLE_SYMSRV_AUTODETECT|
                  SYMOPT_IGNORE_CVREC|SYMOPT_SECURE|SYMOPT_EXACT_SYMBOLS);
    bool symbols=false;
    try {
        const auto dir=s.exe.parent_path().wstring();
        symbols=SymInitializeW(s.host,dir.c_str(),TRUE)!=FALSE;
        if(symbols) {
            STACKFRAME64 f{};
            f.AddrPC={ctx.Rip,0,AddrModeFlat};
            f.AddrFrame={ctx.Rbp,0,AddrModeFlat};
            f.AddrStack={ctx.Rsp,0,AddrModeFlat};
            frame(s,f.AddrPC.Offset,0,true); // second frame 0 is the optional symbol resolution
            DWORD64 last=f.AddrPC.Offset,lastSp=f.AddrStack.Offset;
            for(unsigned i=1;i<=16&&!s.logError;++i) {
                if(!StackWalk64(IMAGE_FILE_MACHINE_AMD64,s.host,thread,&f,&ctx,nullptr,
                                 SymFunctionTableAccess64,SymGetModuleBase64,nullptr) || !f.AddrPC.Offset) break;
                if(last==f.AddrPC.Offset&&lastSp==f.AddrStack.Offset) {
                    if(i==1) continue;
                    break;
                }
                frame(s,f.AddrPC.Offset,i,true);
                last=f.AddrPC.Offset;
                lastSp=f.AddrStack.Offset;
            }
        } else s.line("stack_error code=%lu\n",errorOr());
    } catch (...) { s.line("stack_error code=%lu\n",static_cast<DWORD>(ERROR_GEN_FAILURE)); }
    if(symbols) SymCleanup(s.host);
    SymSetOptions(oldOptions);
    close(thread);
}
void markReady(State& s,DWORD status) noexcept {
    if(s.startup.load()!=ERROR_IO_PENDING) return;
    s.startup.store(status);
    SetEvent(s.ready);
}
DWORD WINAPI loop(void* param) noexcept {
    auto& s=*static_cast<State*>(param);
    DWORD status=ERROR_SUCCESS;
    bool attached=false,ended=false,initialBreak=false,processCreated=false;
    unsigned firstAvs=0;
    try {
        if(!verifyHost(s)) status=ERROR_ACCESS_DENIED;
        else if(!DebugActiveProcess(s.pid)) status=errorOr();
        else {
            attached=true;
            if(!DebugSetProcessKillOnExit(FALSE)) status=errorOr();
        }
        while(attached&&!status&&!ended) {
            // Drain already pending events on stop before detaching. A queued AV
            // must not be dropped merely because the controller saw the failure.
            const bool stopping=WaitForSingleObject(s.stop,0)==WAIT_OBJECT_0;
            DEBUG_EVENT e{};
            if(!WaitForDebugEvent(&e,stopping?0:50)) {
                const DWORD code=GetLastError();
                if(code==ERROR_SEM_TIMEOUT||code==WAIT_TIMEOUT||code==ERROR_TIMEOUT) {
                    if(stopping) break;
                    continue;
                }
                status=code?code:ERROR_GEN_FAILURE;
                break;
            }
            DWORD disposition=e.dwDebugEventCode==EXCEPTION_DEBUG_EVENT?DBG_EXCEPTION_NOT_HANDLED:DBG_CONTINUE;
            bool readyAfterContinue=false;
            if(e.dwProcessId!=s.pid) {
                // The API attached only the authenticated host. Refuse any inherited
                // event, do not inspect it, and report diagnostic failure.
                if(e.dwDebugEventCode==CREATE_PROCESS_DEBUG_EVENT) close(e.u.CreateProcessInfo.hFile);
                if(e.dwDebugEventCode==LOAD_DLL_DEBUG_EVENT) close(e.u.LoadDll.hFile);
                ContinueDebugEvent(e.dwProcessId,e.dwThreadId,disposition);
                if(e.dwDebugEventCode!=EXIT_PROCESS_DEBUG_EVENT) DebugActiveProcessStop(e.dwProcessId);
                status=ERROR_INVALID_DATA;
                break;
            }
            switch(e.dwDebugEventCode) {
            case CREATE_PROCESS_DEBUG_EVENT:
                close(e.u.CreateProcessInfo.hFile);
                if(processCreated || GetProcessId(e.u.CreateProcessInfo.hProcess)!=s.pid)
                    status=ERROR_INVALID_DATA;
                else processCreated=true;
                break;
            case LOAD_DLL_DEBUG_EVENT: close(e.u.LoadDll.hFile); break;
            case EXCEPTION_DEBUG_EVENT: {
                const auto& ex=e.u.Exception;
                const auto code=ex.ExceptionRecord.ExceptionCode;
                if(!initialBreak&&processCreated&&code==EXCEPTION_BREAKPOINT&&ex.dwFirstChance) {
                    initialBreak=true;
                    disposition=DBG_CONTINUE;
                    readyAfterContinue=true;
                } else if(code==EXCEPTION_ACCESS_VIOLATION) {
                    if(!ex.dwFirstChance) report(s,e,true);
                    else if(firstAvs++<maxFirstChanceEvents) report(s,e,firstAvs<=maxFirstChanceStacks);
                    else if(firstAvs==maxFirstChanceEvents+1) s.line("first_chance_limit=%u\n",maxFirstChanceEvents);
                }
                break;
            }
            case EXIT_PROCESS_DEBUG_EVENT:
                ended=true;
                if(!s.line("process_exit code=0x%08lX qpc=%llu\n",e.u.ExitProcess.dwExitCode,qpc()))
                    status=s.logError;
                break;
            default: break;
            }
            if(!ContinueDebugEvent(e.dwProcessId,e.dwThreadId,disposition)) { status=errorOr(); break; }
            if(readyAfterContinue) {
                if(!s.line("attach_ready pid=%lu birth=%llu qpc=%llu\n",s.pid,s.birth,qpc()))
                    status=s.logError;
                markReady(s,status);
            }
            if(!status&&s.logError) status=s.logError;
        }
    } catch (...) { status=ERROR_GEN_FAILURE; }
    if(attached&&!ended) {
        if(DebugActiveProcessStop(s.pid)) {
            s.line("detach status=0 qpc=%llu\n",qpc());
        } else if(WaitForSingleObject(s.host,0)==WAIT_OBJECT_0) {
            DWORD rc{};
            if(GetExitCodeProcess(s.host,&rc))
                s.line("process_exit code=0x%08lX qpc=%llu\n",rc,qpc());
            else if(!status) status=errorOr();
        } else if(!status) status=errorOr();
    }
    if(!status&&s.logError) status=s.logError;
    if(!initialBreak&&!status) status=ERROR_CANCELLED;
    if(status) s.line("observer_error code=%lu qpc=%llu\n",status,qpc());
    markReady(s,status?status:ERROR_CANCELLED);
    s.result.store(status);
    return status;
}
DWORD stopLocked(DWORD timeout) noexcept {
    if(!active) return ERROR_SUCCESS;
    if(!SetEvent(active->stop)) return errorOr();
    const DWORD wait=WaitForSingleObject(active->thread,timeout);
    if(wait==WAIT_TIMEOUT) return ERROR_TIMEOUT;
    if(wait!=WAIT_OBJECT_0) return errorOr();
    const DWORD result=active->result.load();
    active.reset();
    return result;
}
} // namespace

extern "C" __declspec(dllexport) DWORD WINAPI Wu02OcrObserverStart(
    HANDLE retainedHost,HANDLE job,DWORD pid,ULONGLONG birth,LPCWSTR stageExe,LPCWSTR logPath,
    DWORD timeoutMs) noexcept {
    ApiLock guard;
    if(active) return ERROR_BUSY;
    if(!retainedHost||!job||!stageExe||!logPath||timeoutMs<100||timeoutMs>15000||!privateDesktop())
        return ERROR_INVALID_PARAMETER;
    try {
        auto s=std::make_unique<State>();
        s->exe=fs::path(stageExe).make_preferred();
        const auto log=fs::path(logPath).make_preferred();
        // The caller passes an actual process HANDLE, not a PID obtained by discovery.
        // Restrict retained copies to query/VM_READ/synchronize and Job query only.
        if(!stagePaths(s->exe,log)) return ERROR_ACCESS_DENIED;
        const HANDLE current=GetCurrentProcess();
        if(!DuplicateHandle(current,retainedHost,current,&s->host,
           PROCESS_QUERY_INFORMATION|PROCESS_VM_READ|SYNCHRONIZE,FALSE,0) ||
           !DuplicateHandle(current,job,current,&s->job,queryJob,FALSE,0)) return errorOr();
        s->pid=pid;
        s->birth=birth;
        if(!verifyHost(*s)) return ERROR_ACCESS_DENIED;
        s->log=CreateFileW(log.c_str(),GENERIC_WRITE|FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(!validHandle(s->log)) return errorOr();
        BY_HANDLE_FILE_INFORMATION info{};
        if(!GetFileInformationByHandle(s->log,&info)||info.nNumberOfLinks!=1||
           (info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))) return ERROR_ACCESS_DENIED;
        s->ready=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        s->stop=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if(!s->ready||!s->stop) return errorOr();
        // Never unload this diagnostic module while a timeout leaves its native
        // worker holding an active debug object. Process/Job cleanup owns that case.
        HMODULE pinned{};
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                             reinterpret_cast<LPCWSTR>(&active),&pinned)) return errorOr();
        s->thread=CreateThread(nullptr,0,loop,s.get(),0,nullptr);
        if(!s->thread) return errorOr();
        active=std::move(s);
        const DWORD wait=WaitForSingleObject(active->ready,timeoutMs);
        DWORD status=wait==WAIT_OBJECT_0?active->startup.load() :
            wait==WAIT_TIMEOUT?ERROR_TIMEOUT:errorOr();
        if(!status && WaitForSingleObject(active->thread,0)!=WAIT_TIMEOUT) status=ERROR_PROCESS_ABORTED;
        // Even on failure the caller must Stop before proceeding with normal cleanup.
        if(status) SetEvent(active->stop);
        return status;
    } catch (...) { return ERROR_GEN_FAILURE; }
}
extern "C" __declspec(dllexport) DWORD WINAPI Wu02OcrObserverStop(DWORD timeoutMs) noexcept {
    ApiLock guard;
    if(timeoutMs<100||timeoutMs>15000) return ERROR_INVALID_PARAMETER;
    return stopLocked(timeoutMs);
}
