// Purpose: diagnostic-only, independently supervised ST-01 tray stage on Default.
// Entry: desktop_runner --diagnose-tray-readonly, never a release pass.
// Scope: inherited job and immutable input/clipboard metadata for this station.
// Thread: independent supervisor and guard, no clipboard writer or desktop switch.
// Ownership: original host and its disposable descendants only.
// Failure: cancel, drain the job and preserve any unknown clipboard or desktop.
#pragma once
namespace tray_diag {
constexpr DWORD decide(DWORD code, bool stationOK, bool jobEmpty, bool completed) noexcept {
    return stationOK && jobEmpty && completed && code<=1 ? code : errorCode;
}
enum class Observation { hold, done, reject };
constexpr Observation classify(DWORD w, bool unchanged, bool inTime) noexcept {
    if (!unchanged || !inTime) return Observation::reject;
    return w==WAIT_OBJECT_0 ? Observation::done : w==WAIT_TIMEOUT ? Observation::hold : Observation::reject;
}
constexpr bool offline() {
    return classify(WAIT_OBJECT_0,true,true)==Observation::done &&
        classify(WAIT_TIMEOUT,true,true)==Observation::hold &&
        classify(WAIT_OBJECT_0,false,true)==Observation::reject &&
        classify(WAIT_TIMEOUT,false,true)==Observation::reject &&
        classify(WAIT_TIMEOUT,true,false)==Observation::reject &&
        classify(WAIT_OBJECT_0+1,true,true)==Observation::reject &&
        classify(WAIT_FAILED,true,true)==Observation::reject &&
        decide(0,true,true,true)==0 && decide(1,true,true,true)==1 &&
        decide(2,true,true,true)==errorCode && decide(0,false,true,true)==errorCode &&
        decide(0,true,false,true)==errorCode && decide(0,true,true,false)==errorCode;
}
static_assert(offline());
struct Metadata {
    DWORD sequence{},tick{};
    int formats{-1};
    bool checked{},owner{},opener{},active{},standard{},desktop{},quiet{};
};
constexpr bool clean(station::Stamp expected,Metadata p) noexcept {
    return expected.sequence && p.sequence==expected.sequence && p.tick==expected.tick &&
        p.checked && !p.owner && !p.opener && p.formats==0 && p.active && p.standard && p.desktop && p.quiet;
}
constexpr bool bracket(station::Stamp expected,Metadata a,Metadata b) noexcept {
    return clean(expected,a) && clean(expected,b);
}
constexpr bool offlineMetadata() noexcept {
    const station::Stamp stamp{9,10};
    const Metadata a{9,10,0,true,false,false,true,true,true,true};
    if (!bracket(stamp,a,a)) return false;
    for (int i=0;i<10;++i) {
        auto b=a;
        switch (i) {
            case 0: ++b.sequence; break;
            case 1: ++b.tick; break;
            case 2: b.formats=1; break;
            case 3: b.checked=false; break;
            case 4: b.owner=true; break;
            case 5: b.opener=true; break;
            case 6: b.active=false; break;
            case 7: b.standard=false; break;
            case 8: b.desktop=false; break;
            case 9: b.quiet=false; break;
        }
        if (bracket(stamp,b,a) || bracket(stamp,a,b)) return false;
    }
    return !bracket({0,10},a,a);
}
static_assert(offlineMetadata());
Metadata metadata() noexcept {
    Metadata m{};
    // Pure metadata, never open the clipboard, even transiently. A null-opener
    // HWND is not proof that no windowless process holds it; this non-atomic
    // two-read observation is diagnosis only, not a lease or release evidence.
    DWORD session{};
    m.active=ProcessIdToSessionId(GetCurrentProcessId(),&session)!=FALSE && session!=0 &&
             session==WTSGetActiveConsoleSessionId();
    m.standard=station::standardUser();
    m.desktop=same(GetProcessWindowStation(),L"WinSta0") &&
        same(GetThreadDesktop(GetCurrentThreadId()),L"Default") && input(L"Default");
    LASTINPUTINFO info{sizeof info,0};
    const bool inputOK=GetLastInputInfo(&info)!=FALSE;
    m.tick=info.dwTime;
    m.quiet=inputOK && GetTickCount()-m.tick>=1500;
    m.sequence=GetClipboardSequenceNumber();
    SetLastError(ERROR_SUCCESS);
    m.formats=CountClipboardFormats();
    const bool counted=m.formats>=0 && GetLastError()==ERROR_SUCCESS;
    SetLastError(ERROR_SUCCESS);
    m.owner=GetClipboardOwner()!=nullptr;
    const bool ownerOK=GetLastError()==ERROR_SUCCESS;
    SetLastError(ERROR_SUCCESS);
    m.opener=GetOpenClipboardWindow()!=nullptr;
    m.checked=counted && ownerOK && GetLastError()==ERROR_SUCCESS;
    return m;
}
bool observe(station::Stamp expected) noexcept {
    const auto first=metadata();
    return bracket(expected,first,metadata());
}
constexpr bool offlineAll() noexcept { return offline() && offlineMetadata(); }
bool emptyJob(HANDLE job) noexcept {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION a{};
    return QueryInformationJobObject(job,JobObjectBasicAccountingInformation,&a,sizeof a,nullptr) && !a.ActiveProcesses;
}
DWORD secondsOf(const Str& seconds) {
    DWORD n=std::wcstoul(seconds.c_str(),nullptr,10);
    check(n>=10 && n<=86400 && seconds==std::to_wstring(n),"invalid diagnostic budget");
    return n;
}
Str canonicalGuid(GUID id) {
    wchar_t guid[40]{};
    check(StringFromGUID2(id,guid,40)>0,"diagnostic GUID text");
    return L"CoopSoak-"+Str(guid);
}
Handle selfHandle(DWORD rights) {
    HANDLE h{};
    check(DuplicateHandle(GetCurrentProcess(),GetCurrentProcess(),GetCurrentProcess(),&h,
                          rights,FALSE,0)!=0,"diagnostic process handle");
    return Handle(h);
}
DWORD controller(wchar_t** av) {
    const Str name=av[2];
    GUID id{};
    check(name.starts_with(L"CoopSoak-{") && SUCCEEDED(CLSIDFromString(name.c_str()+9,&id)) &&
          canonicalGuid(id)==name,"invalid diagnostic run ID");
    const DWORD seconds=secondsOf(av[3]);
    HANDLE parent=parse(av[4]),job=parse(av[5]),cancel=parse(av[6]);
    const station::Stamp initial{std::wcstoul(av[9],nullptr,10),std::wcstoul(av[8],nullptr,10)};
    HANDLE stop[]{parent,cancel};
    const auto running=[&] { return WaitForMultipleObjects(2,stop,FALSE,0)==WAIT_TIMEOUT; };
    DWORD code=errorCode;
    bool done=false;
    try {
        check(running() && station::standardUser() && emptyJob(job) && observe(initial),
              "read-only tray controller preflight refused");
        auto self=selfHandle(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION);
        const Str cmd=L"-B -I \"..\\..\\..\\scripts\\run_chaos_soak.py\" --session "+name+
                      L" --diagnose-tray-stage "+number(self.get());
        auto child=launch(av[7],cmd,L"WinSta0\\Default",job,{self.get()},GetStdHandle(STD_OUTPUT_HANDLE));
        const auto deadline=GetTickCount64()+seconds*1000ull;
        HANDLE waits[]{child.get(),parent,cancel};
        for (;;) {
            const DWORD w=WaitForMultipleObjects(3,waits,FALSE,25);
            auto next=classify(w,running() && observe(initial),GetTickCount64()<deadline);
            if(next==Observation::reject) break;
            if(next==Observation::done) { code=status(child.get()); done=emptyJob(job); break; }
        }
    } catch (...) { done=false; }
    const bool drained=drain(job) && emptyJob(job);
    const bool stationOK=observe(initial) && running();
    const DWORD rc=decide(code,stationOK,drained,done);
    std::fprintf(stderr,"readonly-tray controller exit=%lu release_pass=false job_drained=%d station=%d completed=%d\n",
                 rc,drained,stationOK,done);
    return rc;
}
DWORD supervisor(const Str& seconds,const Str& python) {
    const DWORD budget=secondsOf(seconds);
    HANDLE lock=CreateMutexW(nullptr,FALSE,L"Local\\CoopTools.ST01.DesktopRunner");
    const DWORD lockStatus=GetLastError();
    auto mutex=valid(lock,"diagnostic station lock");
    check(lockStatus!=ERROR_ALREADY_EXISTS && station::standardUser(),"diagnostic station busy or elevated");
    const DWORD tick=requireIdle(station::observeClock());
    const station::Stamp initial{GetClipboardSequenceNumber(),tick};
    check(observe(initial),"read-only tray supervisor preflight refused");
    GUID id{};
    check(SUCCEEDED(CoCreateGuid(&id)),"diagnostic GUID");
    const Str name=canonicalGuid(id);
    auto job=newJob(),cancel=eventHandle(),parent=selfHandle(SYNCHRONIZE);
    auto log=valid(CreateFileW((name+L"-readonly-tray.log").c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,
                          CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr),"diagnostic log");
    const Str cmd=L"--guard-tray-readonly "+name+L" "+seconds+L" "+number(parent.get())+L" "+number(job.get())+
        L" "+number(cancel.get())+L" "+quote(python)+L" "+std::to_wstring(tick)+L" "+std::to_wstring(initial.sequence);
    interrupt=cancel.get();
    check(SetConsoleCtrlHandler(onInterrupt,TRUE)!=0,"diagnostic console cancellation");
    Handle guardProcess;
    DWORD code=errorCode;
    bool done=false;
    try {
        check(observe(initial),"diagnostic input changed before launch");
        guardProcess=launch(executable(),cmd,L"WinSta0\\Default",nullptr,
                            {parent.get(),job.get(),cancel.get(),mutex.get()},log.get());
        std::printf("Diagnostic only: .build/u4soak/runner/%ls-readonly-tray.log\n",name.c_str());
        std::fflush(stdout);
        HANDLE waits[]{guardProcess.get(),cancel.get()};
        const auto deadline=GetTickCount64()+budget*1000ull+10000;
        for (;;) {
            const DWORD w=WaitForMultipleObjects(2,waits,FALSE,25);
            auto next=classify(w,!signalled(cancel.get()) && observe(initial),GetTickCount64()<deadline);
            if(next==Observation::reject) break;
            if(next==Observation::done) { code=status(guardProcess.get()); done=emptyJob(job.get()); break; }
        }
    } catch (...) { done=false; }
    if (!done && guardProcess) {
        SetEvent(cancel.get());
        if (WaitForSingleObject(guardProcess.get(),5000)!=WAIT_OBJECT_0) {
            TerminateProcess(guardProcess.get(),errorCode);
            WaitForSingleObject(guardProcess.get(),3000);
        }
    }
    const bool drained=drain(job.get()) && emptyJob(job.get());
    const bool stationOK=observe(initial) && !signalled(cancel.get());
    SetConsoleCtrlHandler(onInterrupt,FALSE);
    interrupt=nullptr;
    const DWORD rc=decide(code,stationOK,drained,done);
    std::printf("readonly-tray supervisor exit=%lu release_pass=false job_drained=%d station=%d completed=%d\n",
                rc,drained,stationOK,done);
    return rc;
}
} // namespace tray_diag
