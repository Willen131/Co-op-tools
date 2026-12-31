// Purpose: run the unchanged interactive clipboard suite away from Default
// Entry: supervise, authenticate and spawnMember
// Layer: test-only WinSta0 fixture; desktops do not isolate the clipboard
// Thread: independent Default supervisor; worker starts on its named desktop
// Ownership: one per-run Job, desktop, case directory and synthetic owner
// Failure: preserve unknown clipboard data, drain the Job, verify handback
#pragma once
#include "../../../tests/stability_soak/runner/public/clipboard_guard.h"
#include "../../../tests/stability_soak/runner/public/desktop_restore.h"
#include <coop/foundation.h>
#include <objbase.h>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace clipstation {
using Handle = coop::foundation::UniqueHandle;
struct CloseDesk { void operator()(HDESK p) const noexcept { CloseDesktop(p); } };
using Desk = std::unique_ptr<std::remove_pointer_t<HDESK>,CloseDesk>;
inline std::wstring desktop;
inline DWORD baseline{}, cleanupSequence{};
struct CleanupReceipt { DWORD pid, sequence; wchar_t desktop[128]; };
inline Handle cleanupWriter;

inline bool headless=false;
inline void require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
inline bool sendCleanup(const wchar_t* token) {
    wchar_t* end{};
    const auto v=std::wcstoull(token,&end,10);
    require(v && !*end && std::to_wstring(v)==token,"invalid cleanup pipe token");
    cleanupWriter.reset(reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(v)));
    require(GetFileType(cleanupWriter.get())==FILE_TYPE_PIPE && cleanupSequence,"invalid cleanup receipt");
    CleanupReceipt receipt{GetCurrentProcessId(),cleanupSequence,{}};
    require(desktop.size()<std::size(receipt.desktop),"cleanup desktop name too long");
    std::wmemcpy(receipt.desktop,desktop.c_str(),desktop.size()+1);
    DWORD n{};
    return WriteFile(cleanupWriter.get(),&receipt,sizeof receipt,&n,nullptr) && n==sizeof receipt;
}
inline bool named(HANDLE h, const wchar_t* expected) noexcept {
    wchar_t name[128]{};
    return h && GetUserObjectInformationW(h,UOI_NAME,name,sizeof name,nullptr) && !_wcsicmp(name,expected);
}
inline bool input(const wchar_t* name) noexcept {
    Desk d(OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS));
    return named(d.get(),name);
}
inline bool local() noexcept {
    return !desktop.empty() && named(GetProcessWindowStation(),L"WinSta0") &&
        named(GetThreadDesktop(GetCurrentThreadId()),desktop.c_str()) && input(desktop.c_str());
}
inline void checkLocal() { require(local(),"refusing clipboard test outside its private input desktop"); }
inline bool vacantLocked() noexcept {
    SetLastError(ERROR_SUCCESS);
    if (EnumClipboardFormats(0) || GetLastError()!=ERROR_SUCCESS) return false;
    SetLastError(ERROR_SUCCESS);
    if (CountClipboardFormats()!=0 || GetLastError()!=ERROR_SUCCESS) return false;
    SetLastError(ERROR_SUCCESS);
    return !GetClipboardOwner() && GetLastError()==ERROR_SUCCESS;
}
inline bool ownedLocked(HWND window) noexcept {
    DWORD pid{};
    return window && GetClipboardOwner()==window && GetWindowThreadProcessId(window,&pid) &&
           pid==GetCurrentProcessId();
}
inline bool member(HANDLE job, HANDLE process) noexcept {
    BOOL inside{};
    return job && IsProcessInJob(process,job,&inside) && inside;
}
inline std::wstring jobName(const std::wstring& name) { return L"Local\\"+name+L"-Job"; }
inline bool validName(const std::wstring& name) {
    constexpr std::wstring_view prefix=L"CoopSoak-ClipInput-";
    if (!name.starts_with(prefix)) return false;
    const auto sep=name.find(L'-',prefix.size());
    if (sep==name.npos || sep==prefix.size() || sep-prefix.size()>10 ||
        name.find_first_not_of(L"0123456789",prefix.size())!=sep) return false;
    const auto guid=name.substr(sep+1);
    GUID g{};
    wchar_t canonical[40]{};
    return guid.size()==38 && SUCCEEDED(CLSIDFromString(guid.c_str(),&g)) &&
           StringFromGUID2(g,canonical,40)==39 && !wcscmp(guid.c_str(),canonical);
}
inline Handle parentIdentity(const wchar_t* parentValue) {
    wchar_t* handleEnd{};
    const auto value=std::wcstoull(parentValue,&handleEnd,10);
    require(value && handleEnd && !*handleEnd && std::to_wstring(value)==parentValue,"invalid parent handle");
    Handle parent(reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(value)));
    const DWORD pid=GetProcessId(parent.get());
    wchar_t path[32768]{};
    DWORD length=32768;
    require(pid && WaitForSingleObject(parent.get(),0)==WAIT_TIMEOUT &&
        QueryFullProcessImageNameW(parent.get(),0,path,&length) &&
        std::filesystem::path(path)==std::filesystem::current_path()/L"probe.exe","invalid fixture parent");
    return parent;
}
inline void authenticate(const wchar_t* name, const wchar_t* stamp, const wchar_t* parentValue, bool initial) {
    desktop=name;
    require(validName(desktop),"invalid private desktop token");
    wchar_t* end{};
    baseline=wcstoul(stamp,&end,10);
    require(baseline && *stamp && !*end && std::to_wstring(baseline)==stamp,"invalid clipboard sequence");
    checkLocal();
    Handle job(OpenJobObjectW(JOB_OBJECT_QUERY,FALSE,jobName(desktop).c_str()));
    require(member(job.get(),GetCurrentProcess()),"worker not in matching private Job");
    auto parent=parentIdentity(parentValue);
    const auto pid=GetProcessId(parent.get());
    const auto prefix=L"CoopSoak-ClipInput-"+std::to_wstring(pid)+L"-";
    require(initial ? desktop.starts_with(prefix) : member(job.get(),parent.get()),"invalid parent role");
    if (initial) {
        station::Lock lock(nullptr);
        require(lock.held && lock.vacant() && GetClipboardSequenceNumber()==baseline && lock.close(),
                "clipboard changed before interactive suite; preserved");
    }
}
inline Handle duplicateStd(DWORD id) {
    HANDLE h{};
    require(DuplicateHandle(GetCurrentProcess(),GetStdHandle(id),GetCurrentProcess(),&h,0,TRUE,
                            DUPLICATE_SAME_ACCESS)!=FALSE,"cannot pass CTest diagnostics");
    return Handle(h);
}
struct Attributes {
    std::vector<unsigned char> bytes;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
    explicit Attributes(DWORD count) {
        SIZE_T n{};
        InitializeProcThreadAttributeList(nullptr,count,0,&n);
        require(n!=0,"process attributes size");
        bytes.resize(n);
        list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(bytes.data());
        require(InitializeProcThreadAttributeList(list,count,0,&n)!=FALSE,"process attributes");
    }
    ~Attributes() { DeleteProcThreadAttributeList(list); }
    void add(DWORD_PTR key,void* p,SIZE_T n) {
        require(UpdateProcThreadAttribute(list,0,key,p,n,nullptr,nullptr)!=FALSE,"process attribute");
    }
};
// Only fixed fixture modes/executables in the current case; never run a caller-supplied executable.
// Crash/drawer children inherit the worker's non-breakaway Job; the supervisor assigns the worker atomically.
inline Handle spawnMember(const std::filesystem::path& exe, const wchar_t* mode,HANDLE assign=nullptr,HANDLE writer=nullptr) {
    const std::wstring_view role(mode);
    const bool drawer=role==L"--drawer";
    const auto allowed=std::filesystem::current_path()/(drawer?L"CoopTools_GpuiShell.exe":L"probe.exe");
    const bool dbOnly=role==L"--headless-crash";
    require(exe==allowed && (drawer || role==L"--crash" || role==L"--private-worker" || dbOnly),
            "invalid case child");
    require(dbOnly ? (headless && assign && desktop.empty()) : (!assign ? local() : validName(desktop)),
            "invalid child desktop");
    std::wstring qualified=L"WinSta0\\"+desktop;
    std::wstring cmd=L"\""+exe.wstring()+L"\" "+mode+L" "+desktop+L" "+std::to_wstring(baseline);
    if (dbOnly) cmd=L"\""+exe.wstring()+L"\" --headless-crash";
    HANDLE copied{};
    require(DuplicateHandle(GetCurrentProcess(),GetCurrentProcess(),GetCurrentProcess(),&copied,
        SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,TRUE,0)!=FALSE,"parent identity handle");
    Handle parent(copied);
    cmd+=L" "+std::to_wstring(reinterpret_cast<ULONG_PTR>(parent.get()));
    auto out=duplicateStd(STD_OUTPUT_HANDLE), err=duplicateStd(STD_ERROR_HANDLE);
    SECURITY_ATTRIBUTES sa{sizeof sa,nullptr,TRUE};
    Handle in(CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr));
    require(bool(in),"child stdin");
    require((role==L"--private-worker")==!!writer,"cleanup receipt only for private worker");
    if (writer) cmd+=L" "+std::to_wstring(reinterpret_cast<ULONG_PTR>(writer));
    std::vector<HANDLE> pass{in.get(),out.get(),err.get(),parent.get()};
    if (writer) pass.push_back(writer);
    Attributes attrs(assign?2:1);
    attrs.add(PROC_THREAD_ATTRIBUTE_HANDLE_LIST,pass.data(),pass.size()*sizeof(HANDLE));
    if (assign) attrs.add(PROC_THREAD_ATTRIBUTE_JOB_LIST,&assign,sizeof assign);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb=sizeof si;
    si.StartupInfo.lpDesktop=dbOnly ? nullptr : qualified.data();
    si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput=in.get();
    si.StartupInfo.hStdOutput=out.get();
    si.StartupInfo.hStdError=err.get();
    si.lpAttributeList=attrs.list;
    PROCESS_INFORMATION pi{};
    require(CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,TRUE,
        EXTENDED_STARTUPINFO_PRESENT|CREATE_NO_WINDOW|CREATE_SUSPENDED,nullptr,nullptr,&si.StartupInfo,&pi)!=FALSE,
        "cannot launch private case child");
    Handle process(pi.hProcess), thread(pi.hThread);
    Handle inherited(assign ? nullptr : OpenJobObjectW(JOB_OBJECT_QUERY,FALSE,jobName(desktop).c_str()));
    if (!member(assign?assign:inherited.get(),process.get()) || ResumeThread(thread.get())!=1) {
        // Exact process handle from this successful CREATE_SUSPENDED only, never a PID scan.
        const bool stopped=TerminateProcess(process.get(),125) &&
                           WaitForSingleObject(process.get(),2000)==WAIT_OBJECT_0;
        require(stopped,"new suspended fixture child cleanup failed");
        throw std::runtime_error("new fixture child Job/resume failed");
    }
    return process;
}
inline bool count(HANDLE job,DWORD& n) noexcept {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
    if (!QueryInformationJobObject(job,JobObjectBasicAccountingInformation,&info,sizeof info,nullptr)) return false;
    n=info.ActiveProcesses;
    return true;
}
inline bool drain(HANDLE job) noexcept {
    DWORD n{};
    if (count(job,n) && !n) return true;
    if (!TerminateJobObject(job,125)) return false;
    const auto until=GetTickCount64()+2000;
    do { if (count(job,n) && !n) return true; Sleep(10); } while (GetTickCount64()<until);
    return false;
}
inline Handle newJob(const wchar_t* name) {
    SetLastError(ERROR_SUCCESS);
    Handle job(CreateJobObjectW(nullptr,name));
    const auto creation=GetLastError();
    require(bool(job) && creation!=ERROR_ALREADY_EXISTS,"Job creation/collision");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
    lim.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    require(SetInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&lim,sizeof lim)!=FALSE,"Job limits");
    return job;
}
struct Enumeration { const wchar_t* target; bool found{}; };
inline BOOL CALLBACK inspectName(LPWSTR name,LPARAM state) noexcept {
    auto& e=*reinterpret_cast<Enumeration*>(state);
    if (!_wcsicmp(name,e.target)) e.found=true;
    return TRUE;
}
inline int supervise(const std::filesystem::path& exe) {
    require(station::standardUser() && named(GetProcessWindowStation(),L"WinSta0"),"noninteractive or elevated");
    Desk original(OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS|DESKTOP_SWITCHDESKTOP));
    require(named(original.get(),L"Default") && named(GetThreadDesktop(GetCurrentThreadId()),L"Default"),
            "supervisor/input desktop is not Default");
    station::Stamp before{};
    {
        station::Lock lock(nullptr);
        before=lock.current();
        require(lock.vacant() && before.sequence && lock.close(),"nonempty/busy clipboard; preserved");
    }
    GUID id{};
    wchar_t token[40]{};
    require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id,token,40)==39,"create desktop token");
    desktop=L"CoopSoak-ClipInput-"+std::to_wstring(GetCurrentProcessId())+L"-"+token;
    baseline=before.sequence;
    auto job=newJob(jobName(desktop).c_str());
    Enumeration check{desktop.c_str()};
    require(EnumDesktopsW(GetProcessWindowStation(),inspectName,reinterpret_cast<LPARAM>(&check)) && !check.found,
            "private desktop name already exists or cannot be verified");
    SetLastError(ERROR_SUCCESS);
    Desk owned(CreateDesktopW(desktop.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr));
    const auto created=GetLastError();
    require(bool(owned) && created!=ERROR_ALREADY_EXISTS,"create private input desktop or collision");
    SECURITY_ATTRIBUTES pipeAttrs{sizeof pipeAttrs,nullptr,TRUE};
    HANDLE readerRaw{},writerRaw{};
    require(CreatePipe(&readerRaw,&writerRaw,&pipeAttrs,sizeof(CleanupReceipt))!=FALSE,"fixture cleanup pipe");
    Handle reader(readerRaw), writer(writerRaw);
    require(SetHandleInformation(reader.get(),HANDLE_FLAG_INHERIT,0)!=FALSE,"fixture cleanup reader");
    DWORD code=125, workerPid{};
    CleanupReceipt receipt{};
    bool cleanExit=false;
    try {
        require(input(L"Default") && station::quiet(before.tick) && station::preflight(before),
                "input/clipboard changed before desktop switch; preserved");
        require(SwitchDesktop(owned.get()) && input(desktop.c_str()),"private desktop switch failed");
        auto worker=spawnMember(exe,L"--private-worker",job.get(),writer.get());
        writer.reset();
        workerPid=GetProcessId(worker.get());
        const auto deadline=GetTickCount64()+72000;
        for (;;) {
            require(input(desktop.c_str()),"private input desktop lost");
            const auto wait=WaitForSingleObject(worker.get(),20);
            if (wait==WAIT_OBJECT_0) break;
            require(wait==WAIT_TIMEOUT && GetTickCount64()<deadline,"worker timeout/wait failure");
        }
        DWORD n{};
        cleanExit=GetExitCodeProcess(worker.get(),&code) && count(job.get(),n) && !n;
        DWORD bytes{},read{};
        if (cleanExit && code==0) {
            cleanExit=PeekNamedPipe(reader.get(),nullptr,0,nullptr,&bytes,nullptr) &&
                bytes==sizeof receipt && ReadFile(reader.get(),&receipt,sizeof receipt,&read,nullptr) &&
                read==sizeof receipt && receipt.pid==workerPid && receipt.sequence &&
                receipt.desktop[127]==L'\0' && desktop==receipt.desktop;
        }
    } catch (const std::exception& e) { std::fprintf(stderr,"clipboard suite: %s\n",e.what()); }
    const bool drained=drain(job.get());
    const bool back=station::restoreDesktop(GetTickCount64,[]{return input(L"Default");},
        [&]{return input(desktop.c_str());},[&]{SwitchDesktop(original.get());},Sleep);
    station::Lock final(nullptr);
    const bool empty=final.vacant() && receipt.sequence &&
        GetClipboardSequenceNumber()==receipt.sequence && final.close();
    std::fprintf(stderr,"clipboard suite: child=%lu drained=%d Default=%d vacant=%d\n",code,drained,back,empty);
    return cleanExit && drained && back && empty && code==0 ? 0 : 125;
}
} // namespace clipstation
