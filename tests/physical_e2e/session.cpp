// Purpose: own the verifier's job, host, shell and disposable data lifetime.
// Entry: Session::start and stop.
// Scope: only the pinned portable release on the active desktop.
// Thread: foreground controller.
// Ownership: assign job at creation and close only our own host.
// Failure: a forced stop, nonzero exit or archive issue fails the run.
#include "release_session.h"
#include <cstring>
#include "../../include/coop/PhysicalInput.h"

namespace physical {
namespace {
HWND control(DWORD pid) {
    DWORD owner{};
    HWND w=FindWindowW(L"CoopTools.Host.v1",nullptr);
    return pid && GetWindowThreadProcessId(w,&owner) && pid==owner ? w : nullptr;
}
bool live(HANDLE p) { return p && WaitForSingleObject(p,0)==WAIT_TIMEOUT; }
bool clean(HANDLE p) {
    DWORD code{};
    return p && WaitForSingleObject(p,2000)==WAIT_OBJECT_0 && GetExitCodeProcess(p,&code) && !code;
}
}

namespace {
using namespace coop::physical_input;

Handle inherit(HANDLE source,DWORD access) {
    HANDLE out{};
    require(DuplicateHandle(GetCurrentProcess(),source,GetCurrentProcess(),&out,access,TRUE,0)!=FALSE,
            "cannot restrict fixture handle");
    return take(out);
}
}
DWORD eventCode(const INPUT& event) {
    if (event.type==INPUT_KEYBOARD)
        return keyboardCode(event.ki.wVk,(event.ki.dwFlags&KEYEVENTF_KEYUP)!=0);
    if (event.type!=INPUT_MOUSE) return 0;
    const auto flags=event.mi.dwFlags;
    if(flags&MOUSEEVENTF_WHEEL) return WM_MOUSEWHEEL;
    if(flags&MOUSEEVENTF_RIGHTDOWN) return WM_RBUTTONDOWN;
    if(flags&MOUSEEVENTF_RIGHTUP) return WM_RBUTTONUP;
    if(flags&MOUSEEVENTF_LEFTDOWN) return WM_LBUTTONDOWN;
    if(flags&MOUSEEVENTF_LEFTUP) return WM_LBUTTONUP;
    if(flags&MOUSEEVENTF_MOVE) return WM_MOUSEMOVE;
    return 0;
}
Context* activeSession{};

void Session::start(const std::function<bool(DWORD)>& verifiedGuard,HANDLE pickerController,HANDLE pickerOuter) {
    job=take(CreateJobObjectW(nullptr,nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    require(SetInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&limit,sizeof(limit))!=0,
            "job policy");
    HANDLE h=job.get();
    ctx.job=h;
    STARTUPINFOEXW si{};
    si.StartupInfo.cb=sizeof(si);
    SIZE_T size{};
    constexpr DWORD attributes=2;
    InitializeProcThreadAttributeList(nullptr,attributes,0,&size);
    std::vector<BYTE> bytes(size);
    auto list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(bytes.data());
    require(InitializeProcThreadAttributeList(list,attributes,0,&size)!=0,"job list");
    std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST,decltype(&DeleteProcThreadAttributeList)>
        guard(list,DeleteProcThreadAttributeList);
    require(UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_JOB_LIST,&h,sizeof(h),nullptr,nullptr)!=0,
        "atomic job assignment");
    si.lpAttributeList=list;
    auto exe=ctx.release/L"CoopTools.exe";
    require(privateDesktop(GetCurrentThreadId()),"dedicated input desktop only");
    auto parent=inherit(GetCurrentProcess(),SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION);
    auto jobQuery=inherit(h,JOB_OBJECT_QUERY);
    require(bool(pickerController)==bool(pickerOuter),"partial picker capabilities");
    Handle controller{nullptr,CloseHandle},outer{nullptr,CloseHandle};
    std::vector<HANDLE> allowed{parent.get(),jobQuery.get()};
    if (pickerController) {
        controller=inherit(pickerController,SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION);
        outer=inherit(pickerOuter,JOB_OBJECT_QUERY);
        allowed.push_back(controller.get()); allowed.push_back(outer.get());
    }
    require(UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,allowed.data(),allowed.size()*sizeof(HANDLE),
                                      nullptr,nullptr)!=FALSE,"restrict inherited handles");
    auto line=L"\""+exe.native()+(pickerController?L"\" --wu02-picker-input=":L"\" --physical-input=")+
        std::to_wstring(reinterpret_cast<ULONG_PTR>(parent.get()))+L","+
        std::to_wstring(reinterpret_cast<ULONG_PTR>(jobQuery.get()))+L","+std::to_wstring(GetCurrentThreadId());
    if (pickerController) line+=L","+std::to_wstring(reinterpret_cast<ULONG_PTR>(controller.get()))+
        L","+std::to_wstring(reinterpret_cast<ULONG_PTR>(outer.get()));
    constexpr BOOL inheritHandles=TRUE;
    PROCESS_INFORMATION pi{};
    require(input_desktop() && CreateProcessW(exe.c_str(),line.data(),nullptr,nullptr,inheritHandles,
        EXTENDED_STARTUPINFO_PRESENT,nullptr,ctx.release.c_str(),&si.StartupInfo,&pi),"launch pinned host");
    CloseHandle(pi.hThread);
    host.reset(pi.hProcess);
    ctx.host_pid=pi.dwProcessId;
    auto deadline=GetTickCount64()+20000;
    do {
        require(live(host.get()) && input_desktop(),"host lost");
        alignas(8) BYTE block[2048]{};
        auto ids=reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(block);
        require(QueryInformationJobObject(job.get(),JobObjectBasicProcessIdList,block,sizeof(block),nullptr)
            && ids->NumberOfAssignedProcesses==ids->NumberOfProcessIdsInList &&
            ids->NumberOfProcessIdsInList<=(sizeof(block)-offsetof(JOBOBJECT_BASIC_PROCESS_ID_LIST,ProcessIdList))/sizeof(ULONG_PTR),"job members");
        const bool ready=control(ctx.host_pid)!=nullptr;
        if (ready || verifiedGuard) for (DWORD i=0;i<ids->NumberOfProcessIdsInList;++i) {
            DWORD id=DWORD(ids->ProcessIdList[i]);
            if (id==ctx.host_pid) continue;
            if (verifiedGuard && verifiedGuard(id)) continue;
            if (!ready || shell) continue;
            auto candidate=take(OpenProcess(PROCESS_QUERY_INFORMATION|SYNCHRONIZE,FALSE,id));
            DWORD n=32768;
            wchar_t path[32768]{};
            BOOL ours{};
            require(QueryFullProcessImageNameW(candidate.get(),0,path,&n) &&
                IsProcessInJob(candidate.get(),job.get(),&ours) && ours,"job process identity");
            if (_wcsicmp(path,(ctx.release/L"CoopTools_GpuiShell.exe").c_str())) continue;
            ctx.shell_pid=id;
            ctx.shellObservedAt=GetTickCount64();
            shell=std::move(candidate);
            if (!verifiedGuard) break; // original first-shell behavior for other fixtures
        }
        if (shell) {
            activeSession=&ctx;
            ctx.record("processes",true,"host="+std::to_string(ctx.host_pid)+" shell="+std::to_string(ctx.shell_pid));
            return;
        }
        pump(25);
    } while (GetTickCount64()<deadline);
    throw std::runtime_error("host and GPUI startup timeout");
}

void Session::stop() {
    activeSession=nullptr;
    if (job) {
        const bool shellAlive=live(shell.get());
        const bool hostAlive=live(host.get());
        auto window=hostAlive?control(ctx.host_pid):nullptr;
        bool sent=window && PostMessageW(window,WM_CLOSE,0,0);
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        auto deadline=GetTickCount64()+12000;
        do {
            require(QueryInformationJobObject(job.get(),JobObjectBasicAccountingInformation,&info,sizeof(info),
                nullptr)!=0,"job accounting");
            if (!info.ActiveProcesses) break;
            Sleep(20);
        } while (GetTickCount64()<deadline);
        if (info.ActiveProcesses) TerminateJobObject(job.get(),125);
        job.reset();
        DWORD hostCode{},shellCode{};
        const bool haveHostCode=host && GetExitCodeProcess(host.get(),&hostCode);
        const bool haveShellCode=shell && GetExitCodeProcess(shell.get(),&shellCode);
        ctx.record("shutdown",sent && shellAlive && !info.ActiveProcesses && clean(host.get()) && clean(shell.get()),
                   "active="+std::to_string(info.ActiveProcesses)+" processes="+std::to_string(info.TotalProcesses)+
                   " shell_alive="+std::to_string(shellAlive)+" host_alive="+std::to_string(hostAlive)+
                   " host_exit="+(haveHostCode?std::to_string(hostCode):"unknown")+
                   " shell_exit="+(haveShellCode?std::to_string(shellCode):"unknown"));
    }
    pinned.clear();
    if (!created) return;
    check_tree(ctx.work);
    auto dest=(ctx.work/L"data").native();
    auto n=DWORD(dest.size()*sizeof(wchar_t));
    std::vector<BYTE> buf(sizeof(FILE_RENAME_INFO)+n);
    auto rename=reinterpret_cast<FILE_RENAME_INFO*>(buf.data());
    rename->FileNameLength=n;
    std::memcpy(rename->FileName,dest.data(),n);
    require(SetFileInformationByHandle(data_dir.get(),FileRenameInfo,rename,DWORD(buf.size()))!=0,"data archive");
    data_dir.reset();
    created=false;
}
}
