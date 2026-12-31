// Purpose: Verify document extraction, crash containment and worker reclamation.
// Entry: outOfProcessFilterTests and observeFilterWorkerStartup.
// Layer: search integration tests.
// Thread: Parent scan plus an observer waiting for each child startup.
// Ownership: Parent owns the observation mapping and process handles.
// License: GPL-3.0
#pragma once

namespace filter_sandbox {
using Timer=std::chrono::steady_clock;
constexpr auto observerKey=L"COOP_TEST_IFILTER_OBSERVER";
struct Observation {
    LONG pid,ack,launches;
};

void checkSandboxLimits() {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    CHECK(QueryInformationJobObject(nullptr,JobObjectExtendedLimitInformation,&limits,sizeof(limits),nullptr));
    constexpr DWORD required=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE|JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION|
                             JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    CHECK((limits.BasicLimitInformation.LimitFlags&required)==required);
    CHECK(limits.ProcessMemoryLimit==256u*1024u*1024u);
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
    CHECK(QueryInformationJobObject(nullptr,JobObjectBasicUIRestrictions,&ui,sizeof(ui),nullptr));
    CHECK(ui.UIRestrictionsClass&JOB_OBJECT_UILIMIT_HANDLES);
}

// Only the test executable sees this probe. It never touches the document or
// result pipes. Keep the worker alive until the parent has a process handle,
// so even an immediate crash can be distinguished from an ordinary rejection.
void observeFilterWorkerStartup() {
    wchar_t name[128]{};
    const DWORD length=GetEnvironmentVariableW(observerKey,name,128);
    if(!length || length>=128) return;
    checkSandboxLimits();
    // Reproduce a noisy filter. The parent must still receive a clean response.
    static constexpr char message[]="filter diagnostic";
    DWORD written{};
    CHECK(WriteFile(GetStdHandle(STD_ERROR_HANDLE),message,sizeof(message),&written,nullptr));
    CHECK(written==sizeof(message));
    UniqueHandle mapping(OpenFileMappingW(FILE_MAP_WRITE,FALSE,name));
    CHECK(mapping);
    auto* state=static_cast<Observation*>(MapViewOfFile(mapping.get(),FILE_MAP_WRITE,0,0,sizeof(Observation)));
    CHECK(state);
    InterlockedIncrement(&state->launches);
    InterlockedExchange(&state->pid,static_cast<LONG>(GetCurrentProcessId()));
    const auto limit=Timer::now()+std::chrono::seconds(3);
    while(!InterlockedCompareExchange(&state->ack,0,0) && Timer::now()<limit) Sleep(1);
    UnmapViewOfFile(state);
}

struct Observer {
    UniqueHandle mapping;
    Observation* state{};
    Observer() {
        const Str name=L"Local\\CoopFilterProbe."+std::to_wstring(GetCurrentProcessId());
        mapping.reset(CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Observation),name.c_str()));
        CHECK(mapping && GetLastError()!=ERROR_ALREADY_EXISTS);
        CHECK(!GetEnvironmentVariableW(observerKey,nullptr,0));
        state=static_cast<Observation*>(MapViewOfFile(mapping.get(),FILE_MAP_WRITE,0,0,sizeof(Observation)));
        CHECK(state);
        CHECK(SetEnvironmentVariableW(observerKey,name.c_str()));
    }
    ~Observer() {
        resetIFilterWorkerCommandForTests();
        SetEnvironmentVariableW(observerKey,nullptr);
        UnmapViewOfFile(state);
    }
    LONG launches() const {return InterlockedCompareExchange(&state->launches,0,0);}
    UniqueHandle observe(std::stop_token stop,bool pause) const {
        LONG pid{};
        while(!stop.stop_requested()) {
            pid=InterlockedCompareExchange(&state->pid,0,0);
            if(pid) break;
            Sleep(1);
        }
        if(!pid) return UniqueHandle{};
        UniqueHandle process(OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,static_cast<DWORD>(pid)));
        if(!pause) InterlockedExchange(&state->ack,1);
        return process;
    }
};

double elapsed(Timer::time_point start) {
    return std::chrono::duration<double,std::milli>(Timer::now()-start).count();
}

struct Result {
    bool matched;
    DWORD exitCode;
    double ms;
};

struct Sandbox {
    Observer probe;
    const std::vector<Str> words{L"sandboxneedle"};
    const ContentTerms query{words,false};
    const fs::path dir=fs::absolute("data/ifilter-sandbox");
    Sandbox() {
        Str exe(32768,0);
        const DWORD length=GetModuleFileNameW(nullptr,exe.data(),static_cast<DWORD>(exe.size()));
        CHECK(length && length<exe.size());
        exe.resize(length);
        setIFilterWorkerCommandForTests(std::move(exe),L"--ifilter-worker-test-fault");
        fs::create_directories(dir);
    }
    Hit write(const char* name,std::string_view bytes) const {
        std::ofstream file(dir/name,std::ios::binary|std::ios::trunc);
        file<<bytes;
        file.close();
        CHECK(file);
        return Hit{extended((dir/name).native()),wide(name),L"file"};
    }
    Result run(const char* label,Hit& item,DWORD deadline=2000,bool pause=false,SearchCancellation* cancel=nullptr) {
        const LONG before=probe.launches();
        InterlockedExchange(&probe.state->pid,0);
        InterlockedExchange(&probe.state->ack,0);
        UniqueHandle child;
        const auto token=cancel?cancel->next():Token{};
        std::jthread observer([&](std::stop_token stop) {
            child=probe.observe(stop,pause);
            if(cancel && child) {
                Sleep(50);
                cancel->next();
            }
        });
        item.snippet.clear();
        const auto start=Timer::now();
        const bool matched=deadline==2000?scan(item,query,token):scanWithFilter(item,query,token,nullptr,deadline);
        const auto ms=elapsed(start);
        observer.request_stop();
        observer.join();
        CHECK(child && probe.launches()==before+1);
        CHECK(WaitForSingleObject(child.get(),0)==WAIT_OBJECT_0);
        DWORD code{};
        CHECK(GetExitCodeProcess(child.get(),&code));
        printf("IFilter %s %.3f ms pid=%lu exit=0x%08lX matched=%d\n",label,ms,GetProcessId(child.get()),code,int(matched));
        CHECK(!cancel || token.cancelled());
        CHECK(!matched || item.snippet.find(words.front())!=Str::npos);
        return {matched,code,ms};
    }
    double withoutWorker(const char* label,Hit& item,bool expected) const {
        const LONG before=probe.launches();
        item.snippet.clear();
        const auto start=Timer::now();
        const bool matched=scan(item,query,{});
        const auto ms=elapsed(start);
        printf("IFilter %s %.3f ms launches=%ld\n",label,ms,probe.launches()-before);
        CHECK(matched==expected && probe.launches()==before);
        CHECK(!matched || item.snippet.find(words.front())!=Str::npos);
        return ms;
    }
};

void checkCrash(Sandbox& test) {
    auto poison=test.write("crash.doc","COOP_FAULT_CRASH sandboxneedle");
    const auto crash=test.run("crash",poison);
    CHECK(!crash.matched && crash.exitCode==0xC0000005u);
    CHECK(test.withoutWorker("cached-crash",poison,false)<15.0);
    auto stamp=fs::last_write_time(test.dir/"crash.doc");
    fs::last_write_time(test.dir/"crash.doc",stamp+std::chrono::seconds(5));
    const auto retry=test.run("changed-mtime",poison);
    CHECK(!retry.matched && retry.exitCode==0xC0000005u);
}

void checkFallback(Sandbox& test) {
    // Retain the PDF signature required by scan. Stall this child at startup
    // to force a deadline even on machines with a working system PDF filter.
    auto pdf=test.write("fallback.pdf","%PDF-1.4\n1 0 obj\n<<>>\nstream\n"
        "BT [(sandbox) -10 (n\\145edle)] TJ ET\nendstream\nendobj\n%%EOF");
    const auto fallback=test.run("pdf-timeout",pdf,400,true);
    CHECK(fallback.matched && fallback.exitCode==1);
    test.withoutWorker("cached-pdf-fallback",pdf,true);
}

void checkReclamation(Sandbox& test,Hit& good) {
    auto first=test.write("first.doc","COOP_FAULT_HANG sandboxneedle");
    auto second=test.write("second.doc","COOP_FAULT_HANG sandboxneedle");
    SearchCancellation cancel;
    const auto cancelled=test.run("cancel",first,2000,false,&cancel);
    CHECK(!cancelled.matched && cancelled.exitCode==1 && cancelled.ms<1500.0);
    // The cancelled version is retried. Both subsequent timeouts must return
    // their slots before a third, fresh document can be extracted.
    for(auto* item:{&first,&second}) {
        const auto hung=test.run("hang",*item,400);
        CHECK(!hung.matched && hung.exitCode==1 && hung.ms>=380.0 && hung.ms<1400.0);
    }
    const auto next=test.run("after-hangs",good);
    CHECK(next.matched && next.exitCode==0 && next.ms<2000.0);
    test.withoutWorker("cached-timeout",first,false);
    test.withoutWorker("cached-timeout",second,false);
}
}

void outOfProcessFilterTests() {
    using namespace filter_sandbox;
    Sandbox test;
    auto empty=test.write("empty.doc","");
    test.withoutWorker("empty",empty,false);
    auto malformed=test.write("bad.pdf","COOP_FAULT_CRASH");
    test.withoutWorker("invalid-pdf",malformed,false);
    constexpr auto rtf=R"({\rtf1\ansi\deff0{\fonttbl{\f0\fnil Arial;}}\f0\fs24 example sandboxn\'65edle text\par})";
    auto valid=test.write("sample.rtf",rtf);
    const auto normal=test.run("rtf",valid);
    CHECK(normal.matched && normal.exitCode==0);
    // Exercise both directions beyond the pipe buffer. The only match is
    // at the end and requires RTF decoding, not a raw byte search.
    std::string large=R"({\rtf1\ansi )";
    for(int i=0;i<4096;++i) large+=R"(ordinary paragraph text\par )";
    large+=R"(sandboxn\'65edle\par})";
    auto multi=test.write("multi.rtf",large);
    const auto copied=test.run("multi-block-rtf",multi);
    CHECK(copied.matched && copied.exitCode==0);
    auto blocked=test.write("blocked.rtf",large);
    const auto stalled=test.run("blocked-stdin",blocked,400,true);
    CHECK(!stalled.matched && stalled.exitCode==1 && stalled.ms>=380 && stalled.ms<1400);
    checkCrash(test);
    checkFallback(test);
    auto fresh=test.write("fresh.rtf",rtf);
    checkReclamation(test,fresh);
}
