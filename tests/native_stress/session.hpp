// Purpose: Own the job, desktop and portable data for one isolated run.
// Entry: coop_stress_runner --self-test or --run MODE.
// Scope: canonical portable build on an isolated desktop.
// Thread: controller thread owns each session.
// Ownership: session lifetime bounds all product processes and handles.
// Failure: reject missing evidence or an unsafe target.
// ST-01. Own an isolated portable session using the host_lifecycle launch contract.
// No global keyboard, clipboard, foreground or desktop switching APIs.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <bcrypt.h>
#include <objbase.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using J = nlohmann::json;
using W = std::wstring;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
const fs::path root = LR"(F:\Co-op tools)";
const auto out = root/L".build"/L"native_stress", bin = root/L"bin"/L"release", data = bin/L"data";
const auto host = bin/L"CoopTools.exe", shell = bin/L"CoopTools_GpuiShell.exe";
constexpr auto searchPipe = LR"(\\.\pipe\CoopTools.Search.v1)";
constexpr auto kernelPipe = LR"(\\.\pipe\CoopTools.Kernel.v1)";
struct Failure { const char* reason; };
void require(bool ok, const char* message) { if (!ok) throw Failure{message}; }
Handle take(HANDLE h) {
    require(h && h != INVALID_HANDLE_VALUE,"invalid handle");
    return {h,CloseHandle};
}
double elapsed(Clock::time_point t) {
    return std::chrono::duration<double,std::milli>(Clock::now()-t).count();
}
template<class Predicate>
bool until(DWORD ms, Predicate predicate) {
    const auto end = Clock::now()+std::chrono::milliseconds(ms);
    do {
        if (predicate()) return true;
        Sleep(1);
    } while (Clock::now()<end);
    return predicate();
}
W envValue(const wchar_t* name) {
    W value(32768,0);
    auto n=GetEnvironmentVariableW(name,value.data(),static_cast<DWORD>(value.size()));
    require(n && n<value.size(),"missing environment value");
    value.resize(n);
    return value;
}
std::string utf8(const fs::path& p) {
    const auto s=p.u8string();
    return {s.begin(),s.end()};
}
bool plain(const fs::path& p,bool directory) {
    const auto a=GetFileAttributesW(p.c_str());
    return a!=INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_REPARSE_POINT) &&
           bool(a & FILE_ATTRIBUTE_DIRECTORY)==directory;
}
void checkTree(const fs::path& p) {
    require(p.is_absolute() && p.lexically_normal()==p,"unsafe directory name");
    auto dir=p.root_path();
    for(const auto& part:p.relative_path()) {
        dir/=part;
        require(plain(dir,true),"directory missing or redirected");
    }
}
Handle pin(const fs::path& p) {
    require(plain(p,false),"candidate missing or redirected");
    return take(CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
}
std::string sha256(HANDLE file) {
    BCRYPT_HASH_HANDLE hash{};
    require(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE,&hash,nullptr,0,nullptr,0,0)>=0,"hash init");
    std::unique_ptr<void,decltype(&BCryptDestroyHash)> guard(hash,BCryptDestroyHash);
    std::vector<UCHAR> block(131072);
    DWORD count{};
    do {
        require(ReadFile(file,block.data(),static_cast<DWORD>(block.size()),&count,nullptr)!=0,"image read");
        require(!count || BCryptHashData(hash,block.data(),count,0)>=0,"hash update");
    } while(count);
    UCHAR bytes[32]{};
    require(BCryptFinishHash(hash,bytes,sizeof(bytes),0)>=0,"hash final");
    std::string hex;
    for(auto b:bytes) {
        hex+="0123456789abcdef"[b>>4];
        hex+="0123456789abcdef"[b&15];
    }
    return hex;
}
void createFile(const fs::path& p,std::string_view bytes) {
    auto h=take(CreateFileW(p.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    DWORD count{};
    require(WriteFile(h.get(),bytes.data(),static_cast<DWORD>(bytes.size()),&count,nullptr) &&
            count==bytes.size(),"fixture write");
}
W tag() {
    GUID guid{};
    wchar_t value[48]{};
    require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid,value,48)>0,"GUID");
    return W(value+1,36);
}
void noForeignHost(DWORD own=0) {
    auto snap=take(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
    PROCESSENTRY32W row{sizeof(row)};
    require(Process32FirstW(snap.get(),&row)!=0,"process list");
    do {
        require(_wcsicmp(row.szExeFile,L"CoopTools.exe") || (own && row.th32ProcessID==own),
                "existing CoopTools.exe");
    } while(Process32NextW(snap.get(),&row));
    require(GetLastError()==ERROR_NO_MORE_FILES,"partial process list");
    if(own) return;
    Handle event(OpenEventW(SYNCHRONIZE,FALSE,L"Local\\CoopTools.Host.v1"),CloseHandle);
    require(!event && GetLastError()==ERROR_FILE_NOT_FOUND,"host event busy");
    for(auto endpoint:{kernelPipe,searchPipe})
        require(!WaitNamedPipeW(endpoint,1) && GetLastError()==ERROR_FILE_NOT_FOUND,"endpoint busy");
}
Handle guardedJob() {
    auto job=take(CreateJobObjectW(nullptr,nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    require(SetInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&limit,sizeof(limit))!=0,
            "kill on close");
    constexpr DWORD barrier=JOB_OBJECT_UILIMIT_READCLIPBOARD|JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{barrier};
    require(SetInformationJobObject(job.get(),JobObjectBasicUIRestrictions,&ui,sizeof(ui))!=0,"clipboard barrier");
    ui={};
    require(QueryInformationJobObject(job.get(),JobObjectBasicUIRestrictions,&ui,sizeof(ui),nullptr) &&
            (ui.UIRestrictionsClass&barrier)==barrier,"clipboard barrier verification");
    return job;
}
std::vector<DWORD> members(HANDLE job) {
    alignas(JOBOBJECT_BASIC_PROCESS_ID_LIST) unsigned char buffer[1024]{};
    auto ids=reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buffer);
    require(QueryInformationJobObject(job,JobObjectBasicProcessIdList,ids,sizeof(buffer),nullptr) &&
            ids->NumberOfAssignedProcesses==ids->NumberOfProcessIdsInList,"job roster");
    std::vector<DWORD> outIds;
    for(DWORD i=0;i<ids->NumberOfProcessIdsInList;++i) outIds.push_back(static_cast<DWORD>(ids->ProcessIdList[i]));
    return outIds;
}
W objectName(HANDLE h) {
    wchar_t value[256]{};
    DWORD used{};
    require(GetUserObjectInformationW(h,UOI_NAME,value,sizeof(value),&used)!=0,"desktop name");
    return value;
}
void checkDesktop(HDESK d,const W& expected) {
    BOOL input=TRUE;
    DWORD bytes{};
    require(GetUserObjectInformationW(d,UOI_IO,&input,sizeof(input),&bytes) && !input &&
            objectName(GetThreadDesktop(GetCurrentThreadId()))==expected && objectName(d)==expected,
            "not on the isolated non-input desktop");
}
void identity(HANDLE h,HANDLE job,const fs::path& exe) {
    BOOL member{};
    wchar_t name[32768]{};
    DWORD size=32768;
    require(IsProcessInJob(h,job,&member) && member && WaitForSingleObject(h,0)==WAIT_TIMEOUT &&
            QueryFullProcessImageNameW(h,0,name,&size) && !_wcsicmp(name,exe.c_str()),"process identity");
}
std::vector<wchar_t> environment(const fs::path& run) {
    auto profile=run/L"profile";
    for(auto dir:{L"Local",L"Roaming",L"ProgramData",L"Public"}) fs::create_directories(profile/dir);
    auto sys=envValue(L"SystemRoot"), p=profile.native(), temp=(root/L".build/tmp").make_preferred().native();
    std::vector<wchar_t> env;
    for(const auto& s:std::vector<W>{
        L"ALLUSERSPROFILE="+p+L"\\ProgramData",L"APPDATA="+p+L"\\Roaming",
        L"CARGO_TARGET_DIR="+(root/L".cargo_target").native(),L"COMSPEC="+sys+L"\\System32\\cmd.exe",
        L"COOP_GPUI_PANIC_TRACE=1",L"COOP_HOTKEY_DIAG=1",L"HOME="+p,
        L"HOMEDRIVE="+p.substr(0,2),L"HOMEPATH="+p.substr(2),
        L"LOCALAPPDATA="+p+L"\\Local",L"PATH="+sys+L"\\System32;"+sys,L"PROGRAMDATA="+p+L"\\ProgramData",
        L"PUBLIC="+p+L"\\Public",L"SystemRoot="+sys,L"TEMP="+temp,L"TMP="+temp,L"USERPROFILE="+p,L"WINDIR="+sys}) {
        env.insert(env.end(),s.begin(),s.end());
        env.push_back(0);
    }
    env.push_back(0);
    return env;
}
void launch(HANDLE job,W desktop,const fs::path& run,Handle& process) {
    STARTUPINFOEXW si{};
    si.StartupInfo.cb=sizeof(si);
    si.StartupInfo.lpDesktop=desktop.data();
    SIZE_T n{};
    InitializeProcThreadAttributeList(nullptr,1,0,&n);
    std::vector<unsigned char> mem(n);
    auto list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(mem.data());
    require(InitializeProcThreadAttributeList(list,1,0,&n)!=0,"attribute list");
    std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST,decltype(&DeleteProcThreadAttributeList)> guard(list,DeleteProcThreadAttributeList);
    require(UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_JOB_LIST,&job,sizeof(job),nullptr,nullptr)!=0,
            "atomic job assignment");
    si.lpAttributeList=list;
    auto command=L"\""+host.native()+L"\" --tray";
    auto env=environment(run);
    PROCESS_INFORMATION pi{};
    require(CreateProcessW(host.c_str(),command.data(),nullptr,nullptr,FALSE,
            CREATE_SUSPENDED|EXTENDED_STARTUPINFO_PRESENT|CREATE_UNICODE_ENVIRONMENT,
            env.data(),bin.c_str(),&si.StartupInfo,&pi)!=0,"launch failed");
    process=take(pi.hProcess);
    auto thread=take(pi.hThread);
    identity(process.get(),job,host);
    noForeignHost(pi.dwProcessId);
    require(ResumeThread(thread.get())==1,"resume host");
}
// GPUI's portable panic hook writes only a source basename and numbered frames.
// Keep the file pinned through the rename. A matching PID alone can be stale.
bool archivePanic(HANDLE ui,const fs::path& run) {
    const auto name=L"gpui-panic-"+std::to_wstring(GetProcessId(ui))+L".log";
    Handle file(CreateFileW((bin/name).c_str(),GENERIC_READ|DELETE,0,nullptr,OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT,nullptr),CloseHandle);
    if(file.get()==INVALID_HANDLE_VALUE) {
        const auto error=GetLastError();
        file.release();
        require(error==ERROR_FILE_NOT_FOUND,"panic log unavailable");
        return false;
    }
    FILETIME start{},end{},kernel{},user{};
    BY_HANDLE_FILE_INFORMATION info{};
    char header[6]{};
    DWORD bytes{};
    require(GetProcessTimes(ui,&start,&end,&kernel,&user) &&
            GetFileInformationByHandle(file.get(),&info) && info.nNumberOfLinks==1 &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
            CompareFileTime(&info.ftCreationTime,&start)>=0 && CompareFileTime(&info.ftLastWriteTime,&end)<=0 &&
            ReadFile(file.get(),header,sizeof(header),&bytes,nullptr) &&
            std::string_view(header,bytes)=="panic ","unverified panic log");
    const auto destination=(run/name).native();
    const auto length=static_cast<DWORD>(destination.size()*sizeof(wchar_t));
    std::vector<unsigned char> storage(sizeof(FILE_RENAME_INFO)+length);
    auto rename=reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
    rename->ReplaceIfExists=FALSE;
    rename->FileNameLength=length;
    std::copy(destination.begin(),destination.end(),rename->FileName);
    require(SetFileInformationByHandle(file.get(),FileRenameInfo,rename,static_cast<DWORD>(storage.size())),
            "panic log archive failed");
    return true;
}
struct Target {
    DWORD pid{};
    const wchar_t* cls{};
    const wchar_t* title{};
    bool visible=true;
    HWND found{};
    unsigned count{};
    bool matches(HWND h) const {
        DWORD id{};
        if(!pid || !GetWindowThreadProcessId(h,&id) || id!=pid || (visible && !IsWindowVisible(h))) return false;
        wchar_t actual[256]{};
        if(!GetClassNameW(h,actual,256) || wcscmp(cls,actual)) return false;
        if(title && (!GetWindowTextW(h,actual,256) || wcscmp(title,actual))) return false;
        return visible || GetWindowLongPtrW(h,GWLP_USERDATA)!=0;
    }
    static BOOL CALLBACK visit(HWND h,LPARAM param) {
        auto& target=*reinterpret_cast<Target*>(param);
        if(target.matches(h)) {target.found=h; ++target.count;}
        return TRUE;
    }
    HWND find(HDESK desk) {
        count=0;
        found=nullptr;
        SetLastError(0);
        require(EnumDesktopWindows(desk,visit,reinterpret_cast<LPARAM>(this)) || !GetLastError(),"enumeration");
        require(count<=1,"ambiguous window");
        return found;
    }
};
struct Session {
    const W id=tag(), desktop=L"CoopStress-"+id;
    const fs::path run=out/(L"run-"+id);
    J report={{"complete",false},{"hardware_keyboard","unmeasured"},{"real_outside_click","unmeasured"},
              {"launch","bin/release/CoopTools.exe --tray"},{"failures",J::array()}};
    Handle job=guardedJob(), process{nullptr,CloseHandle}, ui{nullptr,CloseHandle};
    std::vector<Handle> pinned;
    HDESK desk{};
    HWND control{};
    DWORD pid{}, uid{};
    bool fixtureOwned{}, hadData{}, ready{};
    void save() const {
        const auto tmp=run/L"result.tmp";
        createFile(tmp,report.dump(2));
        require(MoveFileExW(tmp.c_str(),(run/L"result.json").c_str(),MOVEFILE_REPLACE_EXISTING)!=0,"report commit");
    }
    void failure(const char* why) { report["failures"].push_back(why); }
    void prepare(const std::string& mode) {
        checkTree(out);
        checkTree(bin);
        checkTree(root/L".build/tmp");
        noForeignHost();
        require(fs::create_directory(run),"run collision");
        std::wcout<<(run/L"result.json").native()<<std::endl;
        ready=true;
        report["mode"]=mode;
        // A reused PID must never append to an earlier log, including via a link.
        for(const auto& entry:fs::directory_iterator(bin)) {
            const auto name=entry.path().filename().native();
            if(!_wcsnicmp(name.c_str(),L"gpui-panic-",11) &&
               !_wcsicmp(entry.path().extension().c_str(),L".log"))
                pinned.push_back(pin(entry.path()));
        }
        for(const auto& p:{host,shell,bin/L"portable.flag"}) {
            pinned.push_back(pin(p));
            report["sha256"][utf8(p.filename())]=sha256(pinned.back().get());
        }
        require(!fs::file_size(bin/L"portable.flag"),"nonempty portable flag");
        require(objectName(GetProcessWindowStation())==L"WinSta0","unknown window station");
        desk=CreateDesktopW(desktop.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
        require(desk && SetThreadDesktop(desk),"private desktop");
        checkDesktop(desk,desktop);
        report["non_input_desktop"]=true;
        report["clipboard_job_barrier"]=true;
        hadData=fs::exists(data);
        if(hadData) require(plain(data,true) && fs::is_empty(data),"existing user data refused");
        else require(fs::create_directory(data),"data collision");
        fixtureOwned=true;
        createFile(data/L"pure_offline.flag","1");
        pinned.push_back(pin(data/L"pure_offline.flag"));
        if(mode!="search") {
            createFile(data/L"search-fixture.flag","1");
            pinned.push_back(pin(data/L"search-fixture.flag"));
            require(fs::create_directory(data/L"search-fixtures"),"fixture collision");
            for(auto name:{L"stprobeA.txt",L"stprobeB.txt",L"stprobeC.txt"})
                createFile(data/L"search-fixtures"/name,"ST synthetic preview");
        }
        report["fixture_only"]=mode!="search";
        save();
    }
    void alive() const {
        require(WaitForSingleObject(process.get(),0)==WAIT_TIMEOUT,"host exited unexpectedly");
        if(ui) require(WaitForSingleObject(ui.get(),0)==WAIT_TIMEOUT,"shell exited unexpectedly");
    }
    void validateWindow(HWND h) const {
        DWORD owner{};
        const auto tid=GetWindowThreadProcessId(h,&owner);
        require(tid && owner && (owner==pid || owner==uid) && objectName(GetThreadDesktop(tid))==desktop,
                "foreign window");
        checkDesktop(desk,desktop);
    }
    void validate(HWND h) const {
        alive();
        validateWindow(h);
    }
    void post(HWND h,UINT msg,WPARAM w=0,LPARAM l=0) const {
        validate(h);
        require(PostMessageW(h,msg,w,l)!=0,"PostMessage");
    }
    void send(HWND h,UINT msg,WPARAM w=0,LPARAM l=0) const {
        validate(h);
        DWORD_PTR ignored{};
        require(SendMessageTimeoutW(h,msg,w,l,SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,2000,&ignored)!=0,"window unresponsive");
    }
    void start() {
        noForeignHost();
        launch(job.get(),L"WinSta0\\"+desktop,run,process);
        pid=GetProcessId(process.get());
        report["host_pid"]=pid;
        Target target{pid,L"CoopTools.Host.v1",L"Co-op Tools",false};
        require(until(20000,[&] {
            alive();
            control=target.find(desk);
            return control!=nullptr;
        }),"host not ready");
        require(until(20000,[&] {
            alive();
            for(auto id2:members(job.get())) if(id2!=pid) {
                ui=take(OpenProcess(SYNCHRONIZE|PROCESS_QUERY_INFORMATION,FALSE,id2));
                identity(ui.get(),job.get(),shell);
                uid=id2;
                return true;
            }
            return false;
        }),"prewarmed GPUI not found");
        report["shell_pid"]=uid;
        send(control,WM_NULL);
        save();
    }
    void drain() {
        if(process && control && WaitForSingleObject(process.get(),0)==WAIT_TIMEOUT) {
            try {
                // The host can still shut down cleanly after a shell crash.
                identity(process.get(),job.get(),host);
                validateWindow(control);
                Target target{pid,L"CoopTools.Host.v1",L"Co-op Tools",false};
                require(target.find(desk)==control && PostMessageW(control,WM_CLOSE,0,0),"close request failed");
            } catch(...) { failure("close request failed"); }
        }
        if(!until(12000,[&] {return members(job.get()).empty();})) {
            failure("forced Job cleanup");
            require(TerminateJobObject(job.get(),125) && until(3000,[&] {return members(job.get()).empty();}),
                    "job drain failed");
        }
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        require(QueryInformationJobObject(job.get(),JobObjectBasicAccountingInformation,&info,sizeof(info),nullptr)!=0,
                "accounting unavailable");
        report["job_active_after_exit"]=info.ActiveProcesses;
        report["job_total_processes"]=info.TotalProcesses;
        require(!info.ActiveProcesses,"Job still active");
        if(info.TotalProcesses!=(process?2u:0u)) failure("unexpected Job process count");
        auto record=[&](HANDLE h,const char* key) {
            if(!h) return;
            // Job removal may precede process signaling and file handle release.
            require(WaitForSingleObject(h,3000)==WAIT_OBJECT_0,"process drain failed");
            DWORD code{};
            if(!GetExitCodeProcess(h,&code)) failure("exit code unavailable");
            else {
                report[key]=code;
                if(code) failure("nonzero exit code");
            }
        };
        record(process.get(),"host_exit");
        record(ui.get(),"shell_exit");
    }
    void shutdown() {
        drain();
        pinned.clear();
        checkTree(run);
        if(fixtureOwned) {
            checkTree(data);
            require(MoveFileW(data.c_str(),(run/L"data").c_str())!=0,"fixture archive failed");
            fixtureOwned=false;
            if(hadData) require(fs::create_directory(data),"restore empty data");
            report["data_archived"]=true;
        }
        if(uid && ui) {
            report["gpui_panic_archived"]=archivePanic(ui.get(),run);
            if(report.at("gpui_panic_archived")==true) failure("GPUI panic");
        }
        unsigned dumps{};
        for(const auto& entry:fs::recursive_directory_iterator(run)) {
            auto p=entry.path();
            require(plain(p,entry.is_directory()),"redirected output");
            if(!_wcsicmp(p.extension().c_str(),L".dmp")) ++dumps;
        }
        report["run_directory_dmp_count"]=dumps;
        if(dumps) failure("dump found");
    }
};
