// Purpose: supervise ST-01 tray callbacks on Default, all input on a fresh desktop
// Entry: scripts/run_isolated_soak.ps1
// Scope: foreground desktop, station clipboard and a private nested job
// Thread: supervisor on Default, independent controller on the new desktop
// Ownership: only processes created by this invocation
// Failure: abort on input loss, drain job before returning to Default
#include <windows.h>
#include <ole2.h>
#include <string_view>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>
#include "public/clipboard_guard.h"
#include "public/desktop_restore.h"
#include "public/local_tsf_monitor.hpp"
#include "public/station_diagnostics.h"

namespace {
using Str = std::wstring;
using View = std::wstring_view;
struct Failure {};
[[noreturn]] void fail(const char* where, DWORD code = GetLastError()) {
    std::fprintf(stderr, "%s (code %lu)\n", where, code);
    throw Failure{};
}
void check(bool ok, const char* where) { if (!ok) fail(where); }
// Only after the original predicate refused: diagnostics cannot influence its decision.
void checkStation(bool ok, const char* where, station::MetaBaseline before, station::PendingMeta* pending=nullptr) {
    if (!ok) {
        const DWORD error=GetLastError();
        if (pending) { pending->capture(where,before,error,true); throw Failure{}; }
        station::logMetadata(where,before);
        fail(where,error);
    }
}
template<auto Close> struct Closer {
    template<typename T> void operator()(T* h) const noexcept { Close(h); }
};
using Handle = std::unique_ptr<void, Closer<CloseHandle>>;
using Desktop = std::unique_ptr<std::remove_pointer_t<HDESK>, Closer<CloseDesktop>>;
Handle valid(HANDLE h, const char* where) {
    check(h && h != INVALID_HANDLE_VALUE, where);
    return Handle(h);
}
Str number(HANDLE h) { return std::to_wstring(reinterpret_cast<ULONG_PTR>(h)); }
HANDLE parse(const wchar_t* s) { return reinterpret_cast<HANDLE>(std::wcstoull(s,nullptr,10)); }
Str quote(const Str& path) {
    check(!path.empty() && path.find(L'"') == Str::npos, "invalid executable");
    return L"\"" + path + L"\"";
}
Str executable() {
    wchar_t path[32768]{};
    DWORD n = GetModuleFileNameW(nullptr,path,32768);
    check(n && n < 32768, "GetModuleFileName");
    return path;
}
Str objectName(HANDLE h) {
    wchar_t name[256]{};
    check(GetUserObjectInformationW(h,UOI_NAME,name,sizeof name,nullptr)!=0,"user object name");
    return name;
}
bool same(HANDLE h, const wchar_t* expected) noexcept {
    wchar_t name[256]{};
    return h && GetUserObjectInformationW(h,UOI_NAME,name,sizeof name,nullptr)
        && !_wcsicmp(name,expected);
}
bool input(const Str& expected) noexcept {
    Desktop in(OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS));
    return same(in.get(),expected.c_str());
}
Desktop originalDesktop() {
    check(same(GetProcessWindowStation(),L"WinSta0"),"noninteractive station");
    Desktop d(OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS | DESKTOP_SWITCHDESKTOP));
    check(same(d.get(),L"Default"),"refusing non-Default or inaccessible input");
    return d;
}
bool restore(HDESK original, const Str& name) noexcept {
    // Never select another desktop if input moved to a lock screen, UAC or a third party.
    return station::restoreDesktop(GetTickCount64,[] { return input(L"Default"); },
        [&] { return input(name); },[&] { SwitchDesktop(original); },Sleep);
}
DWORD requireIdle(station::MetaBaseline before) {
    LASTINPUTINFO info{sizeof info,0};
    for (int i=0; i<300; ++i) {
        checkStation(GetLastInputInfo(&info)!=0,"input idle check",before);
        if (GetTickCount()-info.dwTime>=1500) return info.dwTime;
        Sleep(100);
    }
    station::logMetadata("active input, refusing desktop switch",before);
    fail("active input, refusing desktop switch",ERROR_BUSY);
}
Handle newJob() {
    Handle job = valid(CreateJobObjectW(nullptr,nullptr),"CreateJobObject");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    check(SetInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&info,sizeof info)!=0,
          "job limits");
    return job;
}
bool drain(HANDLE job, station::LocalTsfMonitor* monitor=nullptr) noexcept {
    if (!TerminateJobObject(job,125)) return false;
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION a{};
    const auto deadline=GetTickCount64()+3000;
    do {
        if (!QueryInformationJobObject(job,JobObjectBasicAccountingInformation,&a,sizeof a,nullptr))
            return false;
        if (!a.ActiveProcesses) return true;
        if (monitor && monitor->active()) monitor->wait(0,nullptr,10);
        else Sleep(10);
    } while (GetTickCount64()<deadline);
    return false;
}
struct Attributes {
    std::vector<unsigned char> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
    explicit Attributes(DWORD count) {
        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr,count,0,&size);
        storage.resize(size);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        check(InitializeProcThreadAttributeList(list,count,0,&size)!=0,"attribute list");
    }
    ~Attributes() { DeleteProcThreadAttributeList(list); }
    void add(DWORD_PTR kind, void* value, SIZE_T bytes) {
        check(UpdateProcThreadAttribute(list,0,kind,value,bytes,nullptr,nullptr)!=0,"process attributes");
    }
};
// The job is assigned by the kernel at creation. No live or suspended orphan on controller loss.
Handle launch(const Str& exe, const Str& args, Str desktop, HANDLE job,
              std::vector<HANDLE> pass, HANDLE log) {
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.lpDesktop = desktop.empty() ? nullptr : desktop.data();
    Handle in;
    if (log) {
        in = valid(CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,
                              OPEN_EXISTING,0,nullptr),"NUL");
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = log;
        si.StartupInfo.hStdInput = in.get();
        pass.push_back(log);
        pass.push_back(in.get());
    }
    Attributes attrs(job ? 2 : 1);
    for (auto h : pass)
        check(SetHandleInformation(h,HANDLE_FLAG_INHERIT,HANDLE_FLAG_INHERIT)!=0,"pass handle");
    attrs.add(PROC_THREAD_ATTRIBUTE_HANDLE_LIST,pass.data(),pass.size()*sizeof(HANDLE));
    if (job) attrs.add(PROC_THREAD_ATTRIBUTE_JOB_LIST,&job,sizeof job);
    si.lpAttributeList = attrs.list;
    PROCESS_INFORMATION pi{};
    Str cmd = quote(exe)+L" "+args;
    BOOL ok = CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,TRUE,
        EXTENDED_STARTUPINFO_PRESENT|CREATE_NO_WINDOW,nullptr,nullptr,&si.StartupInfo,&pi);
    DWORD error=GetLastError();
    for (auto h : pass) SetHandleInformation(h,HANDLE_FLAG_INHERIT,0);
    if (!ok) fail("CreateProcess",error);
    CloseHandle(pi.hThread);
    return Handle(pi.hProcess);
}
DWORD status(HANDLE process) {
    DWORD rc{};
    check(GetExitCodeProcess(process,&rc)!=0,"process status");
    return rc;
}
Handle eventHandle() { return valid(CreateEventW(nullptr,TRUE,FALSE,nullptr),"event"); }
bool signalled(HANDLE h) noexcept { return WaitForSingleObject(h,0)==WAIT_OBJECT_0; }

bool recover(HANDLE job, HANDLE dirty, HDESK original, const Str& name,
             station::MetaBaseline before, station::Clipboard* clipboard=nullptr,
             bool switched=false, HANDLE log=nullptr, station::PendingMeta* pending=nullptr,
             station::LocalTsfMonitor* monitor=nullptr) noexcept {
    const bool empty=drain(job,monitor);
    if (monitor && monitor->active()) std::fprintf(stderr,"tsf_monitor stage=before_uninit job_drained=%d\n",empty);
    const bool released=!monitor || monitor->close();
    // A surviving supervisor has no clipboard write authority.
    const bool dirtyStation=signalled(dirty);
    const bool clean=!dirtyStation || (empty && clipboard &&
        clipboard->finish(dirty,[&] { return switched ? input(name) : input(L"Default"); }));
    const bool back=restore(original,name);
    if (pending) pending->flush();
    if (!clean) station::logMetadata(clipboard ? "controller_cleanup_after_restore_attempt" :
                                              "supervisor_cleanup_after_restore_attempt",before,log);
    char line[192]{};
    const int n=sprintf_s(line,"cleanup role=%s job_drained=%d default_desktop=%d clipboard_ok=%d snapshot=none receipt=%s recovery=%s\n",
        clipboard ? "controller" : "supervisor",empty,back,clean,
        clipboard ? clipboard->state() : "controller-only",
        !dirtyStation ? "untouched" : clean ? "verified-empty" : "failed-preserved");
    if (n<=0) return false;
    std::fputs(line,stderr);
    std::fflush(stderr);
    if (log) {
        DWORD written{};
        if (!WriteFile(log,line,static_cast<DWORD>(n),&written,nullptr) ||
            written!=static_cast<DWORD>(n)) return false;
    }
    return empty && released && back && clean;
}

int probe(const Str& name, HANDLE ready, HANDLE outer) {
    check(name.starts_with(L"CoopSoak-") && input(name) &&
          objectName(GetThreadDesktop(GetCurrentThreadId()))==name,"wrong probe desktop");
    BOOL inside{};
    check(IsProcessInJob(GetCurrentProcess(),nullptr,&inside) && inside,"probe outside job");
    HWND w=CreateWindowExW(0,L"STATIC",L"ST01 private probe",WS_POPUP,0,0,10,10,
                           nullptr,nullptr,nullptr,nullptr);
    check(w && DestroyWindow(w),"private window");
    if (!outer) {
        check(SetEvent(ready)!=0,"signal grandchild");
        Sleep(60000);
        return 98;
    }
    // Match win.isolate() and verify a grandchild with no lpDesktop inherits this desktop.
    Handle nested=valid(CreateJobObjectW(nullptr,nullptr),"nested job");
    check(AssignProcessToJobObject(nested.get(),GetCurrentProcess())!=0,"nested job assignment");
    auto child=launch(executable(),L"--leaf "+name+L" "+number(ready),L"",nullptr,
                      {ready},GetStdHandle(STD_OUTPUT_HANDLE));
    HANDLE waits[]{ready,child.get()};
    check(WaitForMultipleObjects(2,waits,FALSE,5000)==WAIT_OBJECT_0,"grandchild isolation");
    check(IsProcessInJob(child.get(),outer,&inside) && inside && !signalled(child.get()),
          "grandchild escaped outer job");
    return 0; // Leave the grandchild alive so the job drain is observable.
}

constexpr DWORD timeoutCode=124, errorCode=125, crashCode=126;
bool testMode(View mode) {
    return mode==L"--self-test" || mode==L"--test-timeout" || mode==L"--test-crash";
}
bool runMode(View mode) { return mode==L"--run" || mode==L"--run-with-clipboard"; }
DWORD guard(wchar_t** av) {
    Str mode=av[2], name=av[3];
    DWORD budget=std::wcstoul(av[4],nullptr,10)*1000;
    HANDLE parent=parse(av[5]), job=parse(av[6]), dirty=parse(av[7]), cancel=parse(av[8]);
    bool test=testMode(mode);
    check((test || runMode(mode)) && station::privateDesktopName(name) &&
        objectName(GetThreadDesktop(GetCurrentThreadId()))==name,"invalid guard desktop");
    auto original=originalDesktop();
    auto ready=eventHandle();
    station::Clipboard clipboard;
    station::LocalTsfMonitor monitor;
    bool switched=false;
    const DWORD tick=test ? 0 : std::wcstoul(av[10],nullptr,10);
    const DWORD initial=test ? 0 : std::wcstoul(av[11],nullptr,10);
    const station::MetaBaseline before{tick,initial,!test};
    station::PendingMeta pending{};
    DWORD result=errorCode;
    try {
        ULONGLONG deadline=GetTickCount64()+budget;
        HANDLE stop[]{parent,cancel};
        check(WaitForMultipleObjects(2,stop,FALSE,0)==WAIT_TIMEOUT,"supervisor unavailable");
        const auto active=[&] {
            return station::quiet(tick) && (switched ? input(name) : input(L"Default")) &&
                   WaitForMultipleObjects(2,stop,FALSE,0)==WAIT_TIMEOUT;
        };
        const Str command=L"\"..\\..\\..\\scripts\\run_chaos_soak.py\" --session "+name;
        if (!test) {
            checkStation(station::standardUser() && clipboard.prepare(dirty,{initial,tick},active),
                  "requires an empty, unowned disposable station, no snapshot or overwrite",before,&pending);
            const DWORD seq=clipboard.sequence();
            checkStation(active() && clipboard.readyForPayload(),"input changed before tray",before,&pending);
            auto tray=launch(av[9],L"-B -I "+command+L" --tray-stage",L"WinSta0\\Default",job,{},
                             GetStdHandle(STD_OUTPUT_HANDLE));
            HANDLE waits[]{parent,cancel,tray.get()};
            for (;;) {
                DWORD w=WaitForMultipleObjects(3,waits,FALSE,25);
                checkStation(input(L"Default") && seq && GetClipboardSequenceNumber()==seq,
                      "tray desktop or clipboard changed",before,&pending);
                checkStation(station::quiet(tick),"external input during tray",before,&pending);
                if (w==WAIT_OBJECT_0+2) break;
                check(w==WAIT_TIMEOUT && GetTickCount64()<deadline,"tray supervisor stopped or timed out");
            }
            DWORD code=status(tray.get());
            std::fprintf(stderr,"tray stage exit %lu\n",code);
            check(drain(job),"tray descendants still running");
            // A normal test failure is also audited in the private report. Keep collecting evidence.
            check(code==0 || code==1,"tray controller crashed");
            checkStation(active() && clipboard.readyForPayload(),"interference after tray",before,&pending);
        }
        checkStation(input(L"Default") && WaitForMultipleObjects(2,stop,FALSE,0)==WAIT_TIMEOUT,
              "input changed before switch",before,&pending);
        check(SwitchDesktop(GetThreadDesktop(GetCurrentThreadId())) && input(name),"activate private desktop");
        switched=true;
        const Str expected=name;
        if (!test) {
            check(monitor.open(name.c_str(),[&] {
                return active() && same(GetThreadDesktop(GetCurrentThreadId()),name.c_str());
            }),"private desktop TSF monitor setup");
            check(GetTickCount64()<deadline,"timeout during private desktop TSF setup");
        }
        checkStation(input(expected) && WaitForMultipleObjects(2,stop,FALSE,0)==WAIT_TIMEOUT &&
              (test || (active() && clipboard.readyForPayload())),"input changed before payload",before,&pending);
        Str exe=test ? executable() : Str(av[9]);
        Str args=test ? L"--probe "+name+L" "+number(ready.get())+L" "+number(job)
                      : L"-B -I -u \"..\\..\\..\\tests\\stability_soak\\runner\\clipboard_receipt.py\" "+
                        number(clipboard.pipe())+L" "+std::to_wstring(clipboard.sequence())+L" "+
                        std::to_wstring(tick)+L" "+command+L" --run --isolated-desktop";
        std::vector<HANDLE> pass;
        if (test) pass={ready.get(),job};
        else pass={clipboard.pipe()};
        auto child=launch(exe,args,L"WinSta0\\"+name,job,pass,GetStdHandle(STD_OUTPUT_HANDLE));
        check(test || clipboard.identifyWriter(child.get()),"clipboard receipt writer PID");
        HANDLE waiters[]{parent,cancel,child.get()};
        bool stalled=false;
        for (;;) {
            DWORD w=monitor.wait(stalled ? 2 : 3,waiters,25);
            checkStation(input(expected),"private desktop lost input",before,&pending);
            checkStation(test || clipboard.poll(),"invalid clipboard receipt",before,&pending);
            if (w==WAIT_OBJECT_0+2) {
                result=status(child.get());
                if (!test && result) pending.capture("payload_exit_after_failure",before,0,false);
                if (!test || result) break;
                JOBOBJECT_BASIC_ACCOUNTING_INFORMATION a{};
                check(QueryInformationJobObject(job,JobObjectBasicAccountingInformation,
                      &a,sizeof a,nullptr)!=0,"job accounting");
                std::fprintf(stderr,"ready=%d total=%lu active=%lu\n",signalled(ready.get()),
                             a.TotalProcesses,a.ActiveProcesses);
                check(signalled(ready.get()) && a.TotalProcesses>=2 && a.ActiveProcesses>=1,
                      "missing live grandchild");
                if (mode==L"--test-crash") ExitProcess(crashCode);
                if (mode==L"--self-test") break;
                stalled=true;
                deadline=GetTickCount64()+100;
            } else if (w!=WAIT_TIMEOUT) {
                fail("supervisor stopped",w);
            }
            if (GetTickCount64()>=deadline) {
                result=stalled || !test ? timeoutCode : errorCode;
                break;
            }
        }
    } catch (...) {
        result=errorCode;
    }
    if (!recover(job,dirty,original.get(),name,before,&clipboard,switched,nullptr,&pending,&monitor)) return errorCode;
    return result;
}

HANDLE interrupt{};
BOOL WINAPI onInterrupt(DWORD) {
    SetEvent(interrupt);
    return TRUE;
}
DWORD supervise(const Str& mode, const Str& seconds, const Str& python) {
    const bool test=testMode(mode);
    DWORD budget=std::wcstoul(seconds.c_str(),nullptr,10);
    check((test || runMode(mode)) && budget>=10 && budget<=86400 &&
          seconds==std::to_wstring(budget),"invalid supervisor arguments");
    HANDLE lock=CreateMutexW(nullptr,FALSE,L"Local\\CoopTools.ST01.DesktopRunner");
    DWORD lockStatus=GetLastError();
    auto mutex=valid(lock,"session lock");
    check(lockStatus!=ERROR_ALREADY_EXISTS,"another desktop runner is active");
    auto original=originalDesktop();
    check(same(GetThreadDesktop(GetCurrentThreadId()),L"Default"),"caller is outside Default");
    check(test || station::standardUser(),"live tests require a non-elevated session");
    const DWORD tick=requireIdle(station::observeClock());
    const DWORD seq=test ? 0 : GetClipboardSequenceNumber();
    const station::MetaBaseline before{tick,seq,true};
    checkStation(test || station::preflight({seq,tick}),
          "nonempty or unverifiable clipboard refused even with --run-with-clipboard",before);
    checkStation(input(L"Default"),"input changed while waiting for idle",before);
    GUID id{};
    check(SUCCEEDED(CoCreateGuid(&id)),"desktop GUID");
    wchar_t guid[40]{};
    check(StringFromGUID2(id,guid,40)>0,"GUID text");
    Str name=L"CoopSoak-"+Str(guid);
    Desktop desktop(CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr));
    check(desktop && objectName(desktop.get())==name,"CreateDesktop");
    auto job=newJob();
    auto dirty=eventHandle(), cancel=eventHandle();
    HANDLE self{};
    check(DuplicateHandle(GetCurrentProcess(),GetCurrentProcess(),GetCurrentProcess(),&self,
                          SYNCHRONIZE,FALSE,0)!=0,"supervisor handle");
    Handle parent(self);
    Str logPath=name+L".log";
    auto log=valid(CreateFileW(logPath.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL,nullptr),"run log");
    std::printf("Controller output: .build/u4soak/runner/%ls\n",logPath.c_str());
    std::fflush(stdout);
    interrupt=cancel.get();
    check(SetConsoleCtrlHandler(onInterrupt,TRUE)!=0,"console cancellation");
    Str args=L"--guard "+mode+L" "+name+L" "+seconds+L" "+number(self)+L" "+
             number(job.get())+L" "+number(dirty.get())+L" "+number(cancel.get());
    if (!test) args+=L" "+quote(python)+L" "+std::to_wstring(tick)+L" "+std::to_wstring(seq);
    auto controller=launch(executable(),args,L"WinSta0\\"+name,nullptr,
                           {self,job.get(),dirty.get(),cancel.get(),mutex.get()},log.get());
    HANDLE waits[]{controller.get(),cancel.get()};
    DWORD w=WaitForMultipleObjects(2,waits,FALSE,budget*1000+10000);
    if (w!=WAIT_OBJECT_0) {
        SetEvent(cancel.get());
        if (WaitForSingleObject(controller.get(),5000)!=WAIT_OBJECT_0) {
            TerminateProcess(controller.get(),errorCode);
            WaitForSingleObject(controller.get(),3000);
        }
    }
    // Independent recovery also runs after an abrupt controller exit.
    bool restored=recover(job.get(),dirty.get(),original.get(),name,before,nullptr,false,log.get());
    SetConsoleCtrlHandler(onInterrupt,FALSE);
    if (!restored || w!=WAIT_OBJECT_0 || signalled(cancel.get())) return errorCode;
    DWORD rc=status(controller.get());
    if (test) {
        DWORD expected=mode==L"--test-timeout" ? timeoutCode : mode==L"--test-crash" ? crashCode : 0;
        if (rc!=expected) fail("unexpected probe exit",rc);
        std::printf("%ls OK: private desktop, nested job drained, Default restored\n",
                    mode.c_str());
        return 0;
    }
    std::printf("ST-01 supervisor exit %lu\n",rc);
    return rc;
}
#include "tray_diagnostic.h"
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        static_assert(sizeof(void*)==8);
        SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
        check(GetFileAttributesW(L"portable.flag")!=INVALID_FILE_ATTRIBUTES,"missing portable.flag");
        View mode=argc>1 ? argv[1] : L"";
        if (argc==2 && mode==L"--readonly-tray-offline") return tray_diag::offlineAll() ? 0 : 1;
        if (argc==10 && mode==L"--guard-tray-readonly") return static_cast<int>(tray_diag::controller(argv));
        if (argc==4 && mode==L"--diagnose-tray-readonly") return static_cast<int>(tray_diag::supervisor(argv[2],argv[3]));
        if (argc==2 && mode==L"--station-metadata-offline") return station::offlineMetadata() ? 0 : 1;
        if (argc==2 && mode==L"--station-metadata") {
            // Standalone context only after an external launch preflight refused.
            const auto before=station::observeClock();
            Sleep(100);
            station::logMetadata("wrapper_probe_after_refusal",before);
            return 0; // observation only, not evidence that any gate passed
        }
        if (argc==2 && mode==L"--clipboard-offline")
            return station::offlineDesktop() && station::offlineMetadata() ? station::offlineTest() : 1;
        if (argc==4 && mode==L"--leaf") return probe(argv[2],parse(argv[3]),nullptr);
        if (argc==5 && mode==L"--probe") return probe(argv[2],parse(argv[3]),parse(argv[4]));
        if (mode==L"--guard" && ((argc==9 && testMode(argv[2])) ||
                                    (argc==12 && runMode(argv[2]))))
            return static_cast<int>(guard(argv));
        if ((argc==3 && testMode(mode)) || (argc==4 && runMode(mode)))
            return static_cast<int>(supervise(argv[1],argv[2],argc==4 ? argv[3] : L""));
        fail("use scripts/run_isolated_soak.ps1 -SelfTest or -Run",ERROR_BAD_ARGUMENTS);
    } catch (...) {
        return errorCode;
    }
}
