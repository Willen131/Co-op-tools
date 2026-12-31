// Purpose: Contain document filter crashes and hangs in a one-shot job.
// Entry: ifilter::request and runIFilterWorkerMain.
// Layer: L4 search
// Thread: The query owns the deadline, a joined pipe pump handles blocking I/O.
// Ownership: The child inherits only the two pipe endpoints and a diagnostic sink.
// Failure: Reject bad frames, kill the job and discard incomplete output.
#include "search.h"
#include <algorithm>
#include <chrono>

namespace coop::search_omni {
namespace {
constexpr DWORD maxBytes=32*1024*1024;
constexpr DWORD maxChars=4*1024*1024;
using Clock=std::chrono::steady_clock;
struct Command { Str exe,args; };
std::mutex commandLock;
Command testCommand;

Command workerCommand() {
    {
        std::lock_guard lock(commandLock);
        if(!testCommand.exe.empty()) return testCommand;
    }
    Str path(32768,0);
    const auto count=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    if(!count || count>=path.size()) return {};
    path.resize(count);
    const auto exe=fs::path(path);
    const auto service=exe.parent_path()/L"CoopTools_SearchService.exe";
    if(exe.filename()==L"coop_search_tests.exe" && GetFileAttributesW(service.c_str())==INVALID_FILE_ATTRIBUTES)
        return {path,L"--ifilter-worker"};
    return {service.native(),L"--ifilter-worker"};
}

bool readAll(HANDLE pipe,void* buffer,DWORD bytes) noexcept {
    auto cursor=static_cast<BYTE*>(buffer);
    while(bytes) {
        DWORD done{};
        if(!ReadFile(pipe,cursor,std::min(bytes,65536UL),&done,nullptr) || !done) return false;
        bytes-=done;
        cursor+=done;
    }
    return true;
}

bool writeAll(HANDLE pipe,const void* buffer,DWORD bytes) noexcept {
    auto cursor=static_cast<const BYTE*>(buffer);
    while(bytes) {
        DWORD done{};
        if(!WriteFile(pipe,cursor,std::min(bytes,65536UL),&done,nullptr) || !done) return false;
        bytes-=done;
        cursor+=done;
    }
    return true;
}

bool serveDocument(bool faults) {
    const auto in=GetStdHandle(STD_INPUT_HANDLE);
    const auto out=GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD size{};
    if(GetFileType(in)!=FILE_TYPE_PIPE || GetFileType(out)!=FILE_TYPE_PIPE ||
       !readAll(in,&size,sizeof(size)) || !size || size>maxBytes) return false;
    std::vector<BYTE> bytes(size);
    if(!readAll(in,bytes.data(),size)) return false;
    if(faults) {
        std::string_view prefix(reinterpret_cast<const char*>(bytes.data()),bytes.size());
        if(prefix.starts_with("COOP_FAULT_CRASH")) return TerminateProcess(GetCurrentProcess(),0xC0000005u)!=0;
        if(prefix.starts_with("COOP_FAULT_HANG")) Sleep(60000);
    }
    Str text;
    if(FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)) ||
       !ifilter::extractInChild(bytes,text) || text.empty() || text.size()>maxChars) return false;
    constexpr BYTE ok=1;
    const DWORD chars=static_cast<DWORD>(text.size());
    return writeAll(out,&ok,sizeof(ok)) && writeAll(out,&chars,sizeof(chars)) &&
        writeAll(out,text.data(),static_cast<DWORD>(chars*sizeof(wchar_t))) && FlushFileBuffers(out);
}

struct Pipe {
    UniqueHandle reader,writer;
    bool create(bool childReads) {
        HANDLE r{},w{};
        if(!CreatePipe(&r,&w,nullptr,65536)) return false;
        reader.reset(r);
        writer.reset(w);
        return SetHandleInformation(childReads?r:w,HANDLE_FLAG_INHERIT,HANDLE_FLAG_INHERIT)!=FALSE;
    }
};

struct HandleList {
    std::vector<BYTE> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
    ~HandleList(){if(list) DeleteProcThreadAttributeList(list);}
    bool create(HANDLE (&handles)[3]) {
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr,1,0,&bytes);
        if(!bytes) return false;
        storage.resize(bytes);
        auto ptr=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if(!InitializeProcThreadAttributeList(ptr,1,0,&bytes)) return false;
        list=ptr;
        return UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles,sizeof(handles),nullptr,nullptr)!=FALSE;
    }
};

bool configureJob(HANDLE job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION | JOB_OBJECT_LIMIT_PROCESS_MEMORY |
        JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.BasicLimitInformation.ActiveProcessLimit=1;
    limits.ProcessMemoryLimit=256*1024*1024;
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
    ui.UIRestrictionsClass=JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
        JOB_OBJECT_UILIMIT_WRITECLIPBOARD | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS |
        JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_EXITWINDOWS;
    return SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits)) &&
        SetInformationJobObject(job,JobObjectBasicUIRestrictions,&ui,sizeof(ui));
}

bool createSuspended(const Command& command,STARTUPINFOW& startup,PROCESS_INFORMATION& info) {
    if(command.exe.empty()) return false;
    auto args=L"\""+command.exe+L"\" "+command.args;
    constexpr DWORD flags=CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT;
    // An elevated indexer impersonates the medium-integrity user for searches.
    // CreateProcessW ignores impersonation, so preserve that identity explicitly.
    HANDLE raw{};
    if(OpenThreadToken(GetCurrentThread(),TOKEN_DUPLICATE|TOKEN_QUERY,TRUE,&raw)) {
        UniqueHandle identity(raw);
        if(!DuplicateTokenEx(identity.get(),TOKEN_ASSIGN_PRIMARY|TOKEN_DUPLICATE|TOKEN_QUERY,
                             nullptr,SecurityImpersonation,TokenPrimary,&raw)) return false;
        UniqueHandle primary(raw);
        return CreateProcessAsUserW(primary.get(),command.exe.c_str(),args.data(),nullptr,nullptr,
                                    TRUE,flags,nullptr,nullptr,&startup,&info)!=FALSE;
    }
    return GetLastError()==ERROR_NO_TOKEN && CreateProcessW(command.exe.c_str(),args.data(),
        nullptr,nullptr,TRUE,flags,nullptr,nullptr,&startup,&info);
}

struct Worker {
    Pipe input,output;
    UniqueHandle job{CreateJobObjectW(nullptr,nullptr)},process;

    bool launch() {
        if(!job || !configureJob(job.get()) || !input.create(true) || !output.create(false)) return false;
        // Third-party diagnostics must never precede or split a binary stdout frame.
        SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
        UniqueHandle sink(CreateFileW(L"NUL",GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
                                      &sa,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
        if(!sink) return false;
        HANDLE inherited[]{input.reader.get(),output.writer.get(),sink.get()};
        HandleList whitelist;
        if(!whitelist.create(inherited)) return false;
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb=sizeof(startup);
        startup.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput=inherited[0];
        startup.StartupInfo.hStdOutput=inherited[1];
        startup.StartupInfo.hStdError=inherited[2];
        startup.lpAttributeList=whitelist.list;
        PROCESS_INFORMATION info{};
        if(!createSuspended(workerCommand(),startup.StartupInfo,info)) return false;
        process.reset(info.hProcess);
        UniqueHandle thread(info.hThread);
        input.reader.reset();
        output.writer.reset();
        if(!AssignProcessToJobObject(job.get(),process.get()) || ResumeThread(thread.get())==DWORD(-1)) {
            TerminateProcess(process.get(),1);
            WaitForSingleObject(process.get(),200);
            return false;
        }
        return true;
    }

    bool exchange(std::span<const BYTE> bytes,Str& text) {
        const DWORD length=static_cast<DWORD>(bytes.size());
        if(!writeAll(input.writer.get(),&length,sizeof(length)) ||
           !writeAll(input.writer.get(),bytes.data(),length)) return false;
        input.writer.reset();
        BYTE ok{};
        DWORD count{};
        const auto pipe=output.reader.get();
        if(!readAll(pipe,&ok,sizeof(ok)) || ok!=1 ||
           !readAll(pipe,&count,sizeof(count)) || !count || count>maxChars) return false;
        text.resize(count);
        return readAll(pipe,text.data(),static_cast<DWORD>(count*sizeof(wchar_t)));
    }

    bool wait(Token token,Clock::time_point deadline) const {
        while(!token.cancelled()) {
            const auto left=deadline-Clock::now();
            if(left<=Clock::duration::zero()) return false;
            const auto ms=std::chrono::ceil<std::chrono::milliseconds>(left).count();
            const auto state=WaitForSingleObject(process.get(),static_cast<DWORD>(std::min<int64_t>(10,ms)));
            if(state==WAIT_TIMEOUT) continue;
            DWORD code{};
            return state==WAIT_OBJECT_0 && GetExitCodeProcess(process.get(),&code) && code==0;
        }
        return false;
    }
};
}

void setIFilterWorkerCommandForTests(std::wstring exePath,std::wstring argsPrefix) {
    std::lock_guard lock(commandLock);
    testCommand={std::move(exePath),std::move(argsPrefix)};
}
void resetIFilterWorkerCommandForTests() noexcept {
    std::lock_guard lock(commandLock);
    testCommand={};
}

int runIFilterWorkerMain(bool enableTestFaults) noexcept {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    (void)SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    int code=1;
    try {if(serveDocument(enableTestFaults)) code=0;} catch(...) {}
    // Avoid running third-party COM teardown and DLL detach handlers.
    TerminateProcess(GetCurrentProcess(),static_cast<UINT>(code));
    return code;
}

bool ifilter::request(std::span<const BYTE> input,Str& output,Token token,DWORD timeoutMs) noexcept try {
    if(input.empty() || input.size()>maxBytes || !timeoutMs || token.cancelled()) return false;
    const auto deadline=Clock::now()+std::chrono::milliseconds(timeoutMs);
    Worker worker;
    if(!worker.launch()) return false;
    Str text;
    bool complete=false;
    std::thread pump([&] {
        try {complete=worker.exchange(input,text);} catch(...) {}
    });
    const bool success=worker.wait(token,deadline);
    if(!success) {
        if(!TerminateJobObject(worker.job.get(),1)) TerminateProcess(worker.process.get(),1);
        if(WaitForSingleObject(worker.process.get(),200)!=WAIT_OBJECT_0) worker.job.reset();
        CancelSynchronousIo(pump.native_handle());
    }
    pump.join();
    if(!success || !complete || token.cancelled()) return false;
    output=std::move(text);
    return true;
} catch(...) {return false;}
}
