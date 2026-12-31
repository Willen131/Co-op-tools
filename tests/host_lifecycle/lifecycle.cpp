// Purpose: real portable host + GPUI lifecycle, adapted from coldverify
// Entry: run.ps1 -BuildId release [-Mode cold|tray|low]
// Scope: non-input desktop, isolated clipboard and portable files only.
// Thread: single observer, bounded waits, no input synthesis.
// Ownership: controller holds process handles and a kill-on-close Job.
// Failure: refuse ambiguous identity, desktop, IPC or sample evidence.
#include <windows.h>
#include <bcrypt.h>
#include <charconv>
#include <map>
#include <algorithm>
#include <tlhelp32.h>
#include <psapi.h>
#include <objbase.h>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <chrono>
#include <thread>
#include <vector>
#include <string>
#include <optional>
namespace fs = std::filesystem;
using namespace std::chrono;
using namespace std::chrono_literals;
using Clock = steady_clock;
using Str = std::wstring;
using J = nlohmann::json;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
const fs::path root = LR"(F:\Co-op tools)";
const auto out = root / LR"(.build\ux-life)";
const auto self = out / LR"(bin\ux_life.exe)";
const auto host = L"CoopTools.exe", shell = L"CoopTools_GpuiShell.exe";
const auto start = Clock::now();
fs::path run, app;
J report = {{"scope","hidden noninteractive only"},
            {"passed",false},{"cycles",J::array()}};
double ms(Clock::time_point t) { return duration<double,std::milli>(Clock::now()-t).count(); }
void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
struct Options {
    Str id, mode;
    fs::path source() const { return root/L"bin"/L"release"; }
    fs::path baseline() const { return root/L".build"/L"integrated"/L"baseline-release.json"; }
};
uint64_t stamp(FILETIME f) { return (uint64_t(f.dwHighDateTime)<<32)|f.dwLowDateTime; }
uint64_t birth(HANDLE h) {
    FILETIME a{},b{},k{},u{};
    check(GetProcessTimes(h,&a,&b,&k,&u)!=0,"process time");
    return stamp(a);
}
uint64_t qpc() {
    LARGE_INTEGER q{};
    check(QueryPerformanceCounter(&q)!=0,"QPC");
    return q.QuadPart;
}
uint64_t frequency{};
double elapsed(uint64_t a,uint64_t b) { return (b-a)*1000.0/frequency; }
void win(BOOL ok, const char* what) {
    if (!ok) {
        const auto error = GetLastError();
        throw std::runtime_error(std::string(what)+" ("+std::to_string(error)+")");
    }
}
Handle take(HANDLE h,const char* reason) {
    win(h && h!=INVALID_HANDLE_VALUE,reason);
    return {h,CloseHandle};
}
void statistics() {
    for(auto key:{"visible_ms","pixel_ms"}) {
        std::map<std::string,std::vector<double>> groups;
        for(const auto& row:report.at("cycles")) {
            auto name=row.at("name").get<std::string>();
            auto& values=groups[name.starts_with("home")?"home":name];
            if(row.contains(key) && row.at(key).is_number()) values.push_back(row.at(key).get<double>());
        }
        for(auto& [group,values]:groups) {
            auto& stats=report["stats"][group][key];
            std::sort(values.begin(),values.end());
            size_t n=values.size();
            stats["count"]=n;
            if(n) {
                stats["p50"]=values[(n-1)/2];
                stats["p95"]=values[(95*n-1)/100];
                stats["max"]=values.back();
            }
        }
    }
}
void save() {
    statistics();
    report["elapsed_ms"]=ms(start);
    std::ofstream file(run / L"result.json");
    file << report.dump(2,' ',false,J::error_handler_t::replace) << '\n';
    file.close();
    check(file.good(),"result write failed");
}
Str variable(const wchar_t* key) {
    wchar_t value[32768]{};
    auto n=GetEnvironmentVariableW(key,value,32768);
    check(n && n<32768,"missing environment");
    return value;
}
void plain(const fs::path& path,bool dir) {
    auto attrs=GetFileAttributesW(path.c_str());
    check(attrs!=INVALID_FILE_ATTRIBUTES && !(attrs&FILE_ATTRIBUTE_REPARSE_POINT) &&
          !!(attrs&FILE_ATTRIBUTE_DIRECTORY)==dir,"invalid file, directory or reparse point");
}
void copyTree(const fs::path& from,const fs::path& to,bool dir) {
    plain(from,dir);
    if (dir) {
        check(fs::create_directory(to),"directory collision");
        for (const auto& e: fs::directory_iterator(from))
            copyTree(e.path(),to/e.path().filename(),fs::is_directory(e.symlink_status()));
    } else {
        check(fs::copy_file(from,to),"file copy");
        check(fs::file_size(from)==fs::file_size(to),"copy length");
    }
}
Handle pin(const fs::path& path) {
    plain(path,false);
    return take(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT,nullptr),"lock image");
}
std::map<fs::path,Handle> pins;
HANDLE pinned(const fs::path& path) {
    if (!pins.contains(path)) pins.emplace(path,pin(path));
    return pins.at(path).get();
}
std::string hexBytes(const UCHAR* bytes,size_t n) {
    constexpr char digits[]="0123456789abcdef";
    std::string value;
    for(size_t i=0;i<n;++i) {
        value+=digits[bytes[i]>>4];
        value+=digits[bytes[i]&15];
    }
    return value;
}
std::string sha256(HANDLE file) {
    BCRYPT_HASH_HANDLE h{};
    check(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE,&h,nullptr,0,nullptr,0,0)>=0,"SHA256 init");
    std::unique_ptr<void,decltype(&BCryptDestroyHash)> guard(h,BCryptDestroyHash);
    std::vector<UCHAR> buf(256*1024);
    DWORD n{};
    for(;;) {
        win(ReadFile(file,buf.data(),static_cast<DWORD>(buf.size()),&n,nullptr),"read image");
        if (!n) break;
        check(BCryptHashData(h,buf.data(),n,0)>=0,"SHA256 update");
    }
    UCHAR digest[32]{};
    check(BCryptFinishHash(h,digest,sizeof(digest),0)>=0,"SHA256 finish");
    return hexBytes(digest,sizeof(digest));
}
void fixture(const Options& opts) {
    const auto source=opts.source();
    plain(source.parent_path(),true);
    plain(source,true);
    const auto baseline=opts.baseline();
    plain(baseline.parent_path(),true);
    pinned(baseline);
    const auto rows=J::parse(std::ifstream(baseline));
    check(rows.is_array() && rows.size()==6,"baseline count");
    check(fs::create_directory(app),"app collision");
    for (auto file:{host,shell,L"CoopTools_SearchService.exe",L"CoopTools_PhotoViewer.exe",
                    L"CoopTools_KeyGuard.exe",L"coop-tools-cli.exe"}) {
        const auto name=fs::path(file).string();
        auto row=std::find_if(rows.begin(),rows.end(),[&](const J& r){return r.at("name")==name;});
        check(row!=rows.end(),"baseline roster");
        auto hash=sha256(pinned(source/file));
        check(row->at("size")==fs::file_size(source/file) && row->at("sha256")==hash,"source identity");
        copyTree(source/file,app/file,false);
        check(sha256(pinned(app/file))==hash,"fixture identity");
        report["portable_files"][name]=fs::file_size(app/file);
        report["baseline_sha256"][name]=hash;
    }
    copyTree(source/L"portable.flag",app/L"portable.flag",false);
    pinned(app/L"portable.flag");
    check(fs::file_size(app/L"portable.flag")==0,"nonempty flag");
    report["portable_files"]["portable.flag"]=0;
    for (auto dir:{L"assets",L"resources"}) copyTree(source/dir,app/dir,true);
    const auto data=app/L"data";
    check(fs::create_directory(data) && fs::create_directory(data/L"search-fixtures"),"data collision");
    for (auto flag : {L"pure_offline.flag", L"search-fixture.flag"}) {
        check((std::ofstream(data/flag)<<"1").good(),"write guard");
        pinned(data/flag);
    }
    check((std::ofstream(data/L"search-fixtures"/L"synthetic.txt")<<"fixture").good(),"fixture");
    if(opts.mode==L"low") {
        check((std::ofstream(data/L"destroy_ui.flag")<<"1").good(),"low flag");
        pinned(data/L"destroy_ui.flag");
    }
}
void noHost(DWORD ours=0) {
    auto snap=take(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0),"process snapshot");
    PROCESSENTRY32W e{sizeof(e)};
    win(Process32FirstW(snap.get(),&e),"process list");
    do {
        check(_wcsicmp(e.szExeFile,host)!=0 || (ours && e.th32ProcessID==ours),"foreign host; refused");
    } while(Process32NextW(snap.get(),&e));
    check(GetLastError()==ERROR_NO_MORE_FILES,"partial process list");
    if (!ours) {
        Handle event(OpenEventW(SYNCHRONIZE,FALSE,L"Local\\CoopTools.Host.v1"),CloseHandle);
        check(!event && GetLastError()==ERROR_FILE_NOT_FOUND,"host event busy");
        check(!WaitNamedPipeW(LR"(\\.\pipe\CoopTools.Kernel.v1)",1) &&
              GetLastError()==ERROR_FILE_NOT_FOUND,"kernel endpoint busy");
    }
}
Str objectName(HANDLE h) {
    wchar_t buf[256]{};
    DWORD used{};
    win(GetUserObjectInformationW(h,UOI_NAME,buf,sizeof(buf),&used),"object name");
    return buf;
}
constexpr DWORD clipboardMask=JOB_OBJECT_UILIMIT_READCLIPBOARD|JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
void clipboardBarrier(HANDLE job) {
    JOBOBJECT_BASIC_UI_RESTRICTIONS policy{clipboardMask};
    win(SetInformationJobObject(job,JobObjectBasicUIRestrictions,&policy,sizeof(policy)),"protect clipboard");
    policy={};
    win(QueryInformationJobObject(job,JobObjectBasicUIRestrictions,&policy,sizeof(policy),nullptr),"verify clipboard barrier");
    check((policy.UIRestrictionsClass&clipboardMask)==clipboardMask,"missing clipboard restrictions");
}
void isolated(const Str& station,const Str& desktop) {
    auto w=GetProcessWindowStation();
    USEROBJECTFLAGS f{};
    DWORD used{};
    win(GetUserObjectInformationW(w,UOI_FLAGS,&f,sizeof(f),&used),"station flags");
    auto d=GetThreadDesktop(GetCurrentThreadId());
    BOOL receiving=TRUE;
    win(GetUserObjectInformationW(d,UOI_IO,&receiving,sizeof(receiving),&used),"desktop input status");
    check(!receiving && (station==L"WinSta0" || (!(f.dwFlags&WSF_VISIBLE) && station.starts_with(L"ColdStation-"))) &&
          desktop.starts_with(L"ColdDesktop-") && objectName(w)==station &&
          objectName(d)==desktop,"wrong or interactive desktop");
}
Handle newJob() {
    auto job=take(CreateJobObjectW(nullptr,nullptr),"job");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
    lim.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    win(SetInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&lim,sizeof(lim)),"job limit");
    return job;
}
Str nativePath(HANDLE file) {
    wchar_t path[32768]{};
    auto n=GetFinalPathNameByHandleW(file,path,32768,VOLUME_NAME_NT|FILE_NAME_NORMALIZED);
    check(n && n<32768,"canonical path");
    return Str(path,n);
}
FILE_ID_INFO fileId(HANDLE file) {
    FILE_ID_INFO id{};
    win(GetFileInformationByHandleEx(file,FileIdInfo,&id,sizeof(id)),"file ID");
    return id;
}
void owned(HANDLE process,HANDLE job,const fs::path& exe,DWORD expectedPid) {
    BOOL member{};
    win(IsProcessInJob(process,job,&member),"check job");
    check(member && WaitForSingleObject(process,0)==WAIT_TIMEOUT,"target outside job or dead");
    check(expectedPid && GetProcessId(process)==expectedPid,"PID mismatch");
    wchar_t image[32768]{};
    DWORD n=32768;
    win(QueryFullProcessImageNameW(process,0,image,&n),"image path");
    auto& evidence=report["identities"][std::to_string(expectedPid)];
    evidence={{"pid",expectedPid},{"expected",exe.string()},{"image",fs::path(image).string()}};
    auto reference=pinned(exe);
    auto path=nativePath(reference);
    wchar_t native[32768]{};
    n=32768;
    win(QueryFullProcessImageNameW(process,PROCESS_NAME_NATIVE,native,&n),"native image");
    check(!_wcsicmp(native,path.c_str()),"native image mismatch");
    auto actual=pin(image);
    check(nativePath(actual.get())==path,"canonical image mismatch");
    const auto a=fileId(reference),b=fileId(actual.get());
    check(a.VolumeSerialNumber==b.VolumeSerialNumber &&
          !memcmp(&a.FileId,&b.FileId,sizeof(a.FileId)),"file ID mismatch");
    evidence["volume"]=a.VolumeSerialNumber;
    evidence["file_id"]=hexBytes(a.FileId.Identifier,sizeof(a.FileId.Identifier));
    auto created=birth(process);
    check(created>=birth(GetCurrentProcess()),"preexisting process");
    evidence["creation_filetime"]=created;
    evidence["job"]=reinterpret_cast<uintptr_t>(job);
    evidence["canonical_match"]=true;
}
DWORD finish(HANDLE process,DWORD timeout) {
    check(WaitForSingleObject(process,timeout)==WAIT_OBJECT_0,"exit timeout");
    DWORD code{};
    win(GetExitCodeProcess(process,&code),"exit code");
    return code;
}
std::vector<wchar_t> environment() {
    auto profile=run/L"profile";
    auto sys=variable(L"SystemRoot");
    for (auto dir:{L"Local",L"Roaming",L"Public",L"ProgramData"})
        fs::create_directories(profile/dir);
    auto p=profile.native();
    std::vector<wchar_t> block;
    for (const auto& s:std::vector<Str>{
        L"ALLUSERSPROFILE="+p+L"\\ProgramData",L"APPDATA="+p+L"\\Roaming",
        L"CARGO_TARGET_DIR="+(root/L".cargo_target").native(),L"COMSPEC="+sys+L"\\System32\\cmd.exe",
        L"COOP_GPUI_STARTUP_TRACE=1",
        L"HOME="+p,L"HOMEDRIVE="+p.substr(0,2),L"HOMEPATH="+p.substr(2),L"LOCALAPPDATA="+p+L"\\Local",
        L"PATH="+sys+L"\\System32;"+sys,L"PROGRAMDATA="+p+L"\\ProgramData",L"PUBLIC="+p+L"\\Public",
        L"PYTHONNOUSERSITE=1",L"PYTHONSAFEPATH=1",L"SystemRoot="+sys,
        L"TEMP="+(root/L".build/tmp").make_preferred().native(),L"TMP="+(root/L".build/tmp").make_preferred().native(),
        L"USERPROFILE="+p,L"WINDIR="+sys}) {
        block.insert(block.end(),s.begin(),s.end());
        block.push_back(0);
    }
    block.push_back(0);
    return block;
}
Handle launch(HANDLE job,Str desk,const fs::path& exe,const Str& args,const fs::path& cwd,
              wchar_t* env,bool capture=false) {
    STARTUPINFOEXW si{};
    si.StartupInfo.cb=sizeof(si);
    si.StartupInfo.lpDesktop=desk.empty()?nullptr:desk.data();
    SIZE_T bytes{};
    DWORD count=capture?2:1;
    InitializeProcThreadAttributeList(nullptr,count,0,&bytes);
    std::vector<unsigned char> buf(bytes);
    auto list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buf.data());
    win(InitializeProcThreadAttributeList(list,count,0,&bytes),"attribute list");
    std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST,decltype(&DeleteProcThreadAttributeList)> guard(list,DeleteProcThreadAttributeList);
    si.lpAttributeList=list;
    win(UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_JOB_LIST,&job,sizeof(job),nullptr,nullptr),"atomic job");
    Handle log(nullptr,CloseHandle),err(nullptr,CloseHandle),input(nullptr,CloseHandle);
    HANDLE handles[3]{};
    if(capture) {
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        auto file=[&](const wchar_t* name) {
            return take(CreateFileW((run/name).c_str(),GENERIC_WRITE,FILE_SHARE_READ,&sa,CREATE_NEW,0,nullptr),"gate output");
        };
        log=file(L"measure.json");
        err=file(L"measure.stderr");
        input=take(CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr),"null input");
        si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        handles[0]=si.StartupInfo.hStdOutput=log.get();
        handles[1]=si.StartupInfo.hStdError=err.get();
        handles[2]=si.StartupInfo.hStdInput=input.get();
        win(UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,handles,sizeof(handles),nullptr,nullptr),"stdio list");
    }
    PROCESS_INFORMATION pi{};
    auto cmd=L"\""+exe.native()+L"\" "+args;
    pinned(exe);
    // CREATE_NO_WINDOW still adds conhost to console jobs, displacing the expected leaf.
    const DWORD console=exe==self?DETACHED_PROCESS:CREATE_NO_WINDOW;
    if(exe.filename()==host) report["start_qpc"]=qpc();
    win(CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,capture,
        EXTENDED_STARTUPINFO_PRESENT|CREATE_UNICODE_ENVIRONMENT|console|CREATE_SUSPENDED,
        env,cwd.c_str(),&si.StartupInfo,&pi),"launch");
    Handle child(pi.hProcess,CloseHandle),thread(pi.hThread,CloseHandle);
    owned(child.get(),job,exe,pi.dwProcessId);
    if(exe.filename()==host) noHost(pi.dwProcessId);
    check(ResumeThread(thread.get())==1,"resume");
    return child;
}

struct Window {
    DWORD pid;
    bool gui;
    bool hiddenOk=false;
    const wchar_t* caption=L"Co-op Tools";
    HWND found{};
    unsigned matches{};
    bool visited{};
    bool valid(HWND h) const {
        DWORD actual{};
        if (!GetWindowThreadProcessId(h,&actual) || actual!=pid || GetWindow(h,GW_OWNER)) return false;
        wchar_t cls[128]{}, title[128]{};
        if(!GetClassNameW(h,cls,128) || !GetWindowTextW(h,title,128)) return false;
        return !wcscmp(cls,gui?L"Zed::Window":L"CoopTools.Host.v1") && !wcscmp(title,caption) &&
            (gui?(hiddenOk || IsWindowVisible(h)!=FALSE):GetWindowLongPtrW(h,GWLP_USERDATA)!=0);
    }
    static BOOL CALLBACK visit(HWND h,LPARAM param) {
        auto& state=*reinterpret_cast<Window*>(param);
        state.visited=true;
        if (state.valid(h)) {state.found=h; ++state.matches;}
        return TRUE;
    }
    HWND find(HDESK d) {
        matches=0; found=nullptr; visited=false;
        // A new desktop can be empty until the tray creates its first window.
        SetLastError(ERROR_SUCCESS);
        if (!EnumDesktopWindows(d,visit,reinterpret_cast<LPARAM>(this))) {
            if (!visited && GetLastError()==ERROR_SUCCESS) return nullptr;
            win(FALSE,"desktop enumeration");
        }
        check(matches<=1,"ambiguous main window");
        return found;
    }
};
struct Sample {
    Clock::time_point time;
    uint64_t ticks;
    SIZE_T bytes;
};
Sample sample(HANDLE h) {
    FILETIME a{},b{},k{},u{};
    win(GetProcessTimes(h,&a,&b,&k,&u),"CPU time");
    auto now=Clock::now();
    auto ticks=[](FILETIME f){return (uint64_t(f.dwHighDateTime)<<32) | f.dwLowDateTime;};
    PROCESS_MEMORY_COUNTERS_EX2 mem{};
    mem.cb=sizeof(mem);
    mem.PrivateWorkingSetSize=SIZE_MAX;
    win(GetProcessMemoryInfo(h,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof(mem)),"memory counters");
    check(mem.PrivateWorkingSetSize>0 && mem.PrivateWorkingSetSize<=mem.WorkingSetSize,"private WS unavailable");
    return {now,ticks(k)+ticks(u),mem.PrivateWorkingSetSize};
}
std::vector<DWORD> members(HANDLE job) {
    alignas(JOBOBJECT_BASIC_PROCESS_ID_LIST) unsigned char buf[512]{};
    auto ids=reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buf);
    win(QueryInformationJobObject(job,JobObjectBasicProcessIdList,ids,sizeof(buf),nullptr),"job members");
    check(ids->NumberOfAssignedProcesses==ids->NumberOfProcessIdsInList,"incomplete job list");
    std::vector<DWORD> result;
    for(DWORD i=0;i<ids->NumberOfProcessIdsInList;++i)
        result.push_back(static_cast<DWORD>(ids->ProcessIdList[i]));
    return result;
}
DWORD active(HANDLE job) {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION stats{};
    win(QueryInformationJobObject(job,JobObjectBasicAccountingInformation,&stats,sizeof(stats),nullptr),"job accounting");
    return stats.ActiveProcesses;
}
void drain(HANDLE job) {
    auto until=Clock::now()+1500ms;
    while(active(job) && Clock::now()<until) Sleep(10);
    check(!active(job),"job still active");
}


// Capture the identified HWND into a private DIB. Never use a screen DC.
struct Frame {
    BITMAPINFO info{};
    int width,height;
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ previous{};
    DWORD* pixels{};
    Frame(int w,int h):width(w),height(h) {
        check(w>100 && h>100 && w<=8192 && h<=8192,"invalid GPUI dimensions");
        auto& header=info.bmiHeader;
        header.biSize=sizeof(header);
        header.biWidth=w;
        header.biHeight=-h;
        header.biPlanes=1;
        header.biBitCount=32;
        header.biSizeImage=w*h*4;
        dc=CreateCompatibleDC(nullptr);
        win(dc!=nullptr,"memory DC");
        bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,reinterpret_cast<void**>(&pixels),nullptr,0);
        win(bitmap!=nullptr,"DIB");
        previous=SelectObject(dc,bitmap);
        win(previous!=nullptr,"select DIB");
    }
    ~Frame() {
        SelectObject(dc,previous);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }
    void write(const std::string& name) {
        BITMAPFILEHEADER file{};
        auto& header=info.bmiHeader;
        file.bfType=0x4d42;
        file.bfOffBits=sizeof(file)+sizeof(header);
        file.bfSize=file.bfOffBits+header.biSizeImage;
        std::ofstream f(run/name,std::ios::binary);
        f.write(reinterpret_cast<char*>(&file),sizeof(file));
        f.write(reinterpret_cast<char*>(&header),sizeof(header));
        f.write(reinterpret_cast<char*>(pixels),header.biSizeImage);
        f.close();
        check(f.good(),"bitmap write failed");
    }
    bool capture(HWND h,J& row) {
        DWORD affinity{};
        win(GetWindowDisplayAffinity(h,&affinity),"window affinity");
        check(!affinity,"protected window");
        DWORD_PTR ignored{};
        win(SendMessageTimeoutW(h,WM_NULL,0,0,SMTO_ABORTIFHUNG,1500,&ignored)!=0,"hung UI");
        std::fill_n(pixels,width*height,0xffaa33eeu);
        BOOL printed=PrintWindow(h,dc,PW_RENDERFULLCONTENT);
        GdiFlush();
        auto t=qpc();
        // Require interior text-like edges spread across multiple rows and columns.
        int edges{},tiles{},untouched{};
        int grid[4][4]{};
        for(int y=height/12;y<height*11/12;y+=2) {
            for(int x=width/12;x<width*11/12;x+=2) {
                auto p=pixels+y*width+x;
                untouched+=*p==0xffaa33eeu;
                if(std::abs(int((p[0]>>8)&255)-int((p[1]>>8)&255))>=32) {
                    ++edges;
                    ++grid[y*4/height][x*4/width];
                }
            }
        }
        for(auto& line:grid) for(auto n:line) tiles+=n>=12;
        row["attempts"].push_back({{"qpc",t},{"print_ok",!!printed},{"edges",edges},
                                   {"tiles",tiles},{"untouched",untouched}});
        return printed && untouched<width*height/1000 && edges>=200 && tiles>=4;
    }
};

struct Event { HWND hwnd; DWORD pid, tick; uint64_t counter; };
std::vector<Event> events;
void CALLBACK shown(HWINEVENTHOOK,DWORD,HWND h,LONG obj,LONG child,DWORD,DWORD tick) {
    if(!h || obj!=OBJID_WINDOW || child!=CHILDID_SELF || GetAncestor(h,GA_ROOT)!=h) return;
    DWORD id{};
    GetWindowThreadProcessId(h,&id);
    events.push_back({h,id,tick,qpc()});
}
void pump() {
    MSG msg{};
    while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
}
bool success=true;
void expect(bool condition,const char* reason) {
    if(!condition) {
        report["failures"].push_back(reason);
        success=false;
    }
}
uintptr_t address(HWND h) { return reinterpret_cast<uintptr_t>(h); }

struct Trial {
    Str station,desktop;
    HDESK d;
    HANDLE job;
    wchar_t* env;
    Handle tray{nullptr,CloseHandle};
    DWORD pid{};
    Str full() const { return station+L"\\"+desktop; }
    uint64_t send(HANDLE process,HWND h,UINT msg,bool gui,WPARAM wp=0,LPARAM lp=0) const {
        isolated(station,desktop);
        noHost(pid);
        owned(tray.get(),job,app/host,pid);
        DWORD windowPid{};
        check(GetWindowThreadProcessId(h,&windowPid)!=0,"window PID");
        owned(process,job,app/(gui?shell:host),windowPid);
        Window target{windowPid,gui,false,gui?caption:L"Co-op Tools"};
        check(h && target.find(d)==h && target.valid(h),"window identity changed");
        auto t=qpc();
        win(PostMessageW(h,msg,wp,lp),"post");
        return t;
    }
    HWND waitWindow(HANDLE process,bool gui) const {
        Window w{GetProcessId(process),gui,false,gui?caption:L"Co-op Tools"};
        auto until=Clock::now()+15s;
        while(Clock::now()<until) {
            if (WaitForSingleObject(process,0)!=WAIT_TIMEOUT)
                throw std::runtime_error("early process exit "+std::to_string(finish(process,0)));
            if(auto h=w.find(d)) return h;
            pump(); Sleep(1);
        }
        throw std::runtime_error("main window timeout");
    }
    Handle waitShell() const {
        auto until=Clock::now()+12s;
        while(Clock::now()<until) {
            check(WaitForSingleObject(tray.get(),0)==WAIT_TIMEOUT,"early host exit");
            for(auto id:members(job)) if (id!=pid) {
                auto candidate=take(OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,id),"job child");
                owned(candidate.get(),job,app/shell,id);
                return candidate;
            }
            pump(); Sleep(1);
        }
        throw std::runtime_error("shell launch timeout");
    }
    void alone() const {
        noHost(pid);
        owned(tray.get(),job,app/host,pid);
        check(active(job)==1,"unexpected process in tray job");
    }

    const wchar_t* caption=L"Co-op Tools";
    HWND control{},home{};
    Handle child{nullptr,CloseHandle};
    DWORD ui{};
    void acquire() {
        child=waitShell();
        ui=GetProcessId(child.get());
        check(birth(child.get())>=birth(tray.get()),"stale GPUI");
        report["shell_pid"]=ui;
    }
    void both() {
        isolated(station,desktop);
        owned(tray.get(),job,app/host,pid);
        owned(child.get(),job,app/shell,ui);
        check(active(job)==2,"unexpected process in product job");
    }
    void memory(J& row) {
        both();
        auto a=sample(tray.get()),b=sample(child.get());
        row["memory"]={{"qpc",qpc()},{"host_bytes",a.bytes},{"shell_bytes",b.bytes},
                       {"combined_bytes",a.bytes+b.bytes}};
        expect(a.bytes+b.bytes<=70*1024*1024,"open/standby private WS >70 MiB");
    }
    void standby() {
        Window w{ui,true,true};
        auto deadline=Clock::now()+10s;
        while(!(home=w.find(d)) && Clock::now()<deadline) {pump(); Sleep(2);}
        check(home!=nullptr,"no prewarmed home HWND");
        auto& rec=report["prewarm"];
        rec["home_hwnd"]=address(home);
        rec["home_created_by_ms"]=elapsed(report.at("start_qpc"),qpc());
        int visible{},polls{};
        auto until=Clock::now()+1500ms;
        do {
            pump();
            ++polls;
            if(IsWindowVisible(home)) ++visible;
            Sleep(1);
        } while(Clock::now()<until);
        pump();
        rec["visible_polls"]=visible;
        rec["polls"]=polls;
        rec["show_events"]=J::array();
        for(auto e:events) if(e.pid==ui || e.pid==pid)
            rec["show_events"].push_back({{"hwnd",address(e.hwnd)},{"pid",e.pid},
                                           {"tick",e.tick},{"qpc",e.counter}});
        expect(!visible && rec["show_events"].empty(),"show during prewarm");
        memory(rec);
        save();
    }
    void observe(std::string name,uint64_t startTick,bool low=false,bool ocr=false) {
        auto& row=report["cycles"].emplace_back(J{{"name",name},{"start_qpc",startTick},{"pixel_ms",nullptr}});
        caption=ocr?L"Co-op Tools · 识字工作台":L"Co-op Tools";
        if(!child) acquire();
        auto h=waitWindow(child.get(),true);
        auto visible=qpc();
        row["visible_qpc"]=visible;
        row["visible_ms"]=elapsed(startTick,visible);
        row["foreground_hwnd"]=address(GetForegroundWindow());
        row["hwnd"]=address(h);
        row["pid"]=ui;
        row["dpi"]=GetDpiForWindow(h);
        if(!ocr) {
            if(home) check(home==h,"home HWND replaced");
            home=h;
        }
        both();
        Window w{ui,true,false,caption};
        RECT r{};
        win(GetWindowRect(h,&r),"GPUI window rectangle");
        row["rect"]={r.left,r.top,r.right,r.bottom};
        Frame frame(r.right-r.left,r.bottom-r.top);
        auto deadline=Clock::now()+1200ms;
        for(;;) {
            isolated(station,desktop);
            check(w.valid(h) && WaitForSingleObject(child.get(),0)==WAIT_TIMEOUT,"lost capture target");
            bool ok=frame.capture(h,row);
            check(w.valid(h),"window changed during capture");
            if(ok || Clock::now()>=deadline) {
                row["bitmap"]=name+".bmp";
                frame.write(name+".bmp");
                if(ok) {
                    uint64_t t=row["attempts"].back()["qpc"];
                    row["pixel_ms"]=elapsed(startTick,t);
                    row["pixel_qpc"]=t;
                    const double limit=low || name=="cold"?600.0:ocr?20.0:35.0;
                    row["target_ms"]=limit;
                    expect(elapsed(startTick,t)<=limit,"pixel deadline missed");
                } else {
                    row["pixel_timeout"]=true;
                    expect(false,"no valid PrintWindow pixels");
                }
                break;
            }
            Sleep(row["attempts"].size()<8?1:40);
        }
        Sleep(300);
        if(name=="cold" || name=="rebound" || name=="home1") {
            isolated(station,desktop);
            both();
            check(w.valid(h),"lost settled window");
            auto& settled=row["settled"];
            bool ok=frame.capture(h,settled);
            check(w.valid(h),"settled window changed");
            settled["valid"]=ok;
            settled["bitmap"]=name+"-settled.bmp";
            frame.write(name+"-settled.bmp");
            expect(ok,"settled frame missing");
        }
        memory(row);
        uint64_t t=send(child.get(),h,WM_CLOSE,true);
        row["close_qpc"]=t;
        auto until=Clock::now()+5s;
        while(IsWindowVisible(h) && Clock::now()<until) Sleep(1);
        check(!IsWindowVisible(h),"close timeout");
        row["close_to_invisible_ms"]=elapsed(t,qpc());
        if(low) {
            DWORD code=finish(child.get(),10000);
            row["exit_code"]=code;
            row["close_to_exit_ms"]=elapsed(t,qpc());
            check(!code,"low mode shell exit failed");
            alone();
        } else {
            Sleep(150);
            both();
            w.hiddenOk=true;
            check(w.find(d)==h && !IsWindowVisible(h),"window not retained hidden");
            row["retained"]=true;
        }
        caption=L"Co-op Tools";
        save();
    }
    bool freeKey(UINT mods,UINT key) {
        isolated(station,desktop);
        if(!RegisterHotKey(nullptr,43,mods|MOD_NOREPEAT,key)) {
            check(GetLastError()==ERROR_HOTKEY_ALREADY_REGISTERED,"unexpected hotkey probe error");
            return false;
        }
        win(UnregisterHotKey(nullptr,43),"release probe hotkey");
        return true;
    }
    void bindings(bool changed,bool conflict) {
        auto file=app/L"data/hotkeys.effective.json";
        auto t=qpc();
        if(changed) {
            auto tmp=app/L"data/next.ini";
            check((std::ofstream(tmp)<<"[ocr]\nkey=75\nmods=7\n").good(),"ini write");
            t=qpc();
            win(MoveFileExW(tmp.c_str(),(app/L"data/hotkeys.ini").c_str(),MOVEFILE_REPLACE_EXISTING),"ini replace");
        }
        J desired=changed?J{"Ctrl","Alt","Shift","K"}:J{"Alt","O"};
        J picker=conflict?J{"Ctrl","Alt","Shift","C"}:J{"Shift","Win","C"};
        J keys;
        auto until=Clock::now()+3s;
        do {
            // Never prevent the host's MoveFileExW(REPLACE_EXISTING).
            Handle f(CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                 nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr),CloseHandle);
            if(f.get()!=INVALID_HANDLE_VALUE) {
                char bytes[4096];
                DWORD n{};
                win(ReadFile(f.get(),bytes,sizeof(bytes),&n,nullptr),"read effective keys");
                f.reset();
                keys=J::parse(bytes,bytes+n,nullptr,false);
            } else {
                check(GetLastError()==ERROR_FILE_NOT_FOUND,"effective file open failed");
                f.release();
            }
            if(keys.is_object() && keys.value("ocr",J{})==desired) break;
            Sleep(2);
        } while(Clock::now()<until);
        auto& rec=report["bindings"][changed?"modified":"initial"];
        rec={{"effective",keys},{"qpc",qpc()},{"start_qpc",t},{"elapsed_ms",elapsed(t,qpc())},
             {"alt_o_free",freeKey(MOD_ALT,'O')},{"ctrl_alt_shift_k_free",freeKey(7,'K')},
             {"ctrl_alt_shift_c_free",freeKey(7,'C')}};
        if(!conflict) rec["win_shift_c_free"]=freeKey(MOD_WIN|MOD_SHIFT,'C');
        expect(keys.is_object() && keys.value("ocr",J{})==desired && keys.value("color_picker",J{})==picker,
               "effective keys mismatch");
        expect(rec["alt_o_free"]==changed && rec["ctrl_alt_shift_k_free"]!=changed &&
               rec["ctrl_alt_shift_c_free"]!=conflict && (conflict || rec["win_shift_c_free"]==false),
               "hotkey registration mismatch");
        save();
    }


    void measure(bool low) {
        Sleep(4000);
        if(low) alone(); else both();
        auto meterJob=newJob();
        clipboardBarrier(meterJob.get());
        auto script=root/LR"(scripts\gates\measure_idle.py)";
        plain(script,false);
        auto args=L"-B \""+script.native()+L"\" --pid "+std::to_wstring(pid);
        if(!low) args+=L" --pid "+std::to_wstring(ui);
        auto meter=launch(meterJob.get(),full(),variable(L"COLD_PY"),args,root,env,true);
        auto code=finish(meter.get(),30000);
        drain(meterJob.get());
        if(low) alone(); else both();
        J data=J::parse(std::ifstream(run/L"measure.json"));
        auto& rec=report["idle"];
        rec={{"exit",code},{"meter_job_active",active(meterJob.get())}};
        check(data.at("exit_code")==code && code<=1,"gate incomplete");
        auto& targets=data.at("targets");
        check(targets.size()==(low?1:2) && targets[0].at("pid")==pid &&
              (low || targets[1].at("pid")==ui),"gate PID mismatch");
        for(auto key:{"gpu_state","combined_gpu_percent","combined_cpu_percent","combined_peak_private_ws_bytes","checks"})
            rec[key]=data.at(key);
        rec["budget_mib"]=low?15:70;
        expect(data["checks"]["cpu"] && data["checks"]["gpu"] &&
               data["combined_peak_private_ws_bytes"]<=(low?15:70)*1024*1024,"idle metric exceeded");
        save();
    }
    void execute(const Str& mode) {
        bool low=mode==L"low",cold=mode==L"cold",conflict=mode==L"tray";
        noHost();
        isolated(station,desktop);
        const bool pickerFree=freeKey(MOD_WIN|MOD_SHIFT,'C');
        J before={{"alt_o_free",freeKey(MOD_ALT,'O')},{"ctrl_alt_shift_k_free",freeKey(7,'K')},
                  {"ctrl_alt_shift_c_free",freeKey(7,'C')},{"win_shift_c_free",pickerFree}};
        report["before"]=before;
        const bool reserve=conflict && pickerFree;
        report["simulated_conflict"]=reserve;
        if(reserve) win(RegisterHotKey(nullptr,42,MOD_WIN|MOD_SHIFT|MOD_NOREPEAT,'C'),"reserve picker");
        auto hook=SetWinEventHook(EVENT_OBJECT_SHOW,EVENT_OBJECT_SHOW,nullptr,shown,0,0,
                                  WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
        win(hook!=nullptr,"show event hook");
        report["product_job"]=reinterpret_cast<uintptr_t>(job);
        report["conflict"]=reserve || !pickerFree;
        tray=launch(job,full(),app/host,cold?L"":L"--tray",app,env);
        pid=GetProcessId(tray.get());
        report["host_pid"]=pid;
        control=waitWindow(tray.get(),false);
        report["host_hwnd"]=address(control);
        report["host_ready_ms"]=elapsed(report.at("start_qpc"),qpc());
        if(cold) observe("cold",report.at("start_qpc"));
        else if(low) {
            Sleep(1350);
            alone();
            report["tray_only_before"]=true;
            observe("low",send(tray.get(),control,WM_APP+11,false),true);
            measure(true);
        } else {
            acquire();
            standby();
            for(int i=1;i<=5;++i) observe("home"+std::to_string(i),send(tray.get(),control,WM_APP+11,false));
            pump();
            auto matched=std::count_if(events.begin(),events.end(),[&](auto e){return e.pid==ui && e.hwnd==home;});
            report["home_show_events"]=matched;
            expect(matched>=5,"missing home show event control");
        }
        win(UnhookWinEvent(hook),"release hook");
        bindings(false,conflict || !pickerFree);
        if(conflict) {
            observe("ocr_default",send(tray.get(),control,WM_HOTKEY,false,10,MAKELPARAM(MOD_ALT,'O')),false,true);
            bindings(true,true);
            observe("rebound",send(tray.get(),control,WM_APP+11,false));
            observe("ocr_changed",send(tray.get(),control,WM_HOTKEY,false,10,MAKELPARAM(7,'K')),false,true);
            measure(false);
        }
        send(tray.get(),control,WM_CLOSE,false);
        report["host_exit"]=finish(tray.get(),10000);
        if(child) report["shell_exit"]=finish(child.get(),8000);
        drain(job);
        expect(report["host_exit"]==0 && (!child || report["shell_exit"]==0),"abnormal exit");
        if(reserve) win(UnregisterHotKey(nullptr,42),"release picker");
        expect(before["alt_o_free"]==freeKey(MOD_ALT,'O') && before["ctrl_alt_shift_k_free"]==freeKey(7,'K') &&
               before["ctrl_alt_shift_c_free"]==freeKey(7,'C') &&
               pickerFree==freeKey(MOD_WIN|MOD_SHIFT,'C'),"binding changed after shutdown");
        report["lifecycle_complete"]=true;
    }
};

int controller(const Options& opts) {
    plain(root,true); plain(root/L".build",true); plain(out,true);
    GUID guid{};
    wchar_t token[48]{};
    check(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid,token,48)>0,"GUID");
    auto tag=Str(token+1,36);
    const auto fresh=out/(L"run-"+tag);
    check(fs::create_directory(fresh),"run collision");
    run=fresh;
    app=run/L"portable";
    std::wcout << (run/L"result.json").native() << std::endl;
    report["lifecycle_complete"]=false;
    noHost();
    auto t=Clock::now();
    fixture(opts);
    report["copy_ms"]=ms(t);
    auto env=environment();
    Str station=objectName(GetProcessWindowStation()), desktop=L"ColdDesktop-"+tag;
    // The controller retains its station and desktop until process teardown.
    auto job=newJob();
    check(station==L"WinSta0","unknown station");
    clipboardBarrier(job.get());
    report["clipboard"]="job denies read and write";
    auto d=CreateDesktopW(desktop.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
    win(d!=nullptr,"private desktop");
    win(SetThreadDesktop(d),"bind desktop");
    isolated(station,desktop);
    report["private_station"]=false;
    report["desktop_input"]=false;
    report["desktop"]=fs::path(desktop).string();

    auto gate=take(CreateEventW(nullptr,TRUE,FALSE,(L"Local\\"+desktop).c_str()),"probe event");
    auto verifier=launch(job.get(),station+L"\\"+desktop,self,L"--parent "+station+L" "+desktop,app,env.data());
    auto deadline=Clock::now()+4s;
    bool inside=false;
    while(Clock::now()<deadline && WaitForSingleObject(verifier.get(),0)==WAIT_TIMEOUT) {
        if(active(job.get())==2) {
            auto list=members(job.get());
            check(list.size()==2 && list[0]!=list[1] &&
                  std::find(list.begin(),list.end(),GetProcessId(verifier.get()))!=list.end(),"unexpected probe child");
            for (auto id:list) {
                auto proc=take(OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,id),"probe identity");
                owned(proc.get(),job.get(),self,id);
            }
            inside=true;
            break;
        }
        Sleep(10);
    }
    report["nested_job_verified"]=inside;
    win(SetEvent(gate.get()),"release probe");
    auto result=finish(verifier.get(),8000);
    verifier.reset();
    report["inheritance_probe_exit"]=result;
    drain(job.get());
    noHost();
    report["probe_job_active_after_exit"]=active(job.get());
    check(!result && inside,"private desktop inheritance test failed");
    report["probe_passed"]=true;
    save();
    job=newJob();
    clipboardBarrier(job.get());
    Trial trial{station,desktop,d,job.get(),env.data()};
    try {
        trial.execute(opts.mode);
    } catch(...) {
        report["forced_cleanup"]=true;
        if(active(job.get())) win(TerminateJobObject(job.get(),3),"job cleanup");
        drain(job.get());
        report["job_active_after_exit"]=active(job.get());
        throw;
    }
    report["job_active_after_exit"]=active(job.get());
    return success?0:1;
}
int wmain(int argc,wchar_t** argv) try {
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX);
    Str mode=argc>1?argv[1]:L"";
    if(argc==4 && (mode==L"--parent" || mode==L"--leaf")) {
        isolated(argv[2],argv[3]);
        auto cwd=fs::current_path();
        check(cwd.filename()==L"portable" && cwd.parent_path().parent_path()==out &&
              variable(L"USERPROFILE")==cwd.parent_path()/L"profile" &&
              variable(L"APPDATA")==cwd.parent_path()/L"profile/Roaming" &&
              variable(L"LOCALAPPDATA")==cwd.parent_path()/L"profile/Local","profile redirect");
        check(fs::is_regular_file(cwd/L"portable.flag") && fs::is_regular_file(cwd/L"data/pure_offline.flag"),"portable flag");
        if(mode==L"--leaf") {
            auto gate=take(OpenEventW(SYNCHRONIZE,FALSE,(Str(L"Local\\")+argv[3]).c_str()),"leaf gate");
            check(WaitForSingleObject(gate.get(),5500)==WAIT_OBJECT_0,"probe timeout");
            return 0;
        }
        auto nested=newJob();
        auto child=launch(nested.get(),L"",self,Str(L"--leaf ")+argv[2]+L" "+argv[3],cwd,nullptr);
        auto code=finish(child.get(),6500);
        drain(nested.get());
        return static_cast<int>(code);
    }
    check(argc==3,"expected build and mode");
    Options opts{argv[1],argv[2]};
    check(opts.mode==L"tray" || opts.mode==L"cold" || opts.mode==L"low","invalid mode");
    check(opts.id==L"release","invalid build");
    LARGE_INTEGER f{};
    win(QueryPerformanceFrequency(&f),"frequency");
    frequency=f.QuadPart;
    report["qpc_frequency"]=frequency;
    report["mode"]=fs::path(opts.mode).string();
    report["source"]="PrintWindow(PW_RENDERFULLCONTENT), non-input desktop";
    win(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2),"DPI");
    report["build"]=opts.source().filename().string();
    report["baseline"]=opts.baseline().filename().string();
    int code=controller(opts);
    report["passed"]=code==0;
    save();
    return code;
} catch(const std::exception& e) {
    std::cerr << e.what()<<std::endl;
    if(!run.empty() && report.contains("mode")) {
        report["error"]=e.what();
        report["passed"]=false;
        try { save(); } catch(...) {}
    }
    return 2;
}
