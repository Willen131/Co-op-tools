// Purpose: Isolated HU01 regression checks for user-mode auto-mount and priority pre-index
// Entry: main
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and sandbox-only synthetic data
// License: GPL-3.0
#include "../src/search.h"
#include "../src/user_index.h"
#include "../src/fixed_index.h"
#include <coop/platform_win.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <vector>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"FAILED(%d): %s\n",__LINE__,#x); throw std::runtime_error(#x); } } while(false)
using namespace coop;
using namespace coop::search_omni;
namespace coop::search_omni {
struct PreindexFixture {
    static void reportBlocks(UserIndex& users) {
        std::lock_guard guard(users.lock);
        const auto index=users.fixed;
        CHECK(index);
        std::shared_lock reader(index->gate);
        size_t visited{},total{};
        for(const auto& segment:index->segments) {
            auto selection=segment->previous.load();
            total+=segment->blocks.size();
            visited+=selection && selection->keys==index->recentKeys.load()?
                     selection->matches.size():segment->blocks.size();
        }
        printf("blocks=%zu surviving=%zu skipped=%.2f%%\n",total,visited,
               total?100.*static_cast<double>(total-visited)/static_cast<double>(total):0.);
    }
};
}
namespace {
struct EnvGuard {
    std::wstring saved;
    bool had{};
    explicit EnvGuard(const wchar_t* value) {
        const DWORD n=GetEnvironmentVariableW(L"PATH",nullptr,0);
        if(n) {
            saved.resize(n);
            const DWORD w=GetEnvironmentVariableW(L"PATH",saved.data(),n);
            if(w && w<n) { saved.resize(w); had=true; }
        }
        CHECK(SetEnvironmentVariableW(L"PATH",value));
    }
    ~EnvGuard() { SetEnvironmentVariableW(L"PATH",had?saved.c_str():nullptr); }
};
void writeFile(const fs::path& p,const char* content="inert") {
    fs::create_directories(p.parent_path());
    std::ofstream f(p,std::ios::binary);
    CHECK(f.is_open());
    f<<content;
}
std::string pipeCall(HANDLE h,const std::string& body,DWORD maxReply=1048576) {
    DWORD n=static_cast<DWORD>(body.size()),done{};
    CHECK(WriteFile(h,&n,4,&done,nullptr) && done==4);
    CHECK(WriteFile(h,body.data(),n,&done,nullptr) && done==n);
    CHECK(ReadFile(h,&n,4,&done,nullptr) && done==4 && n>0 && n<=maxReply);
    std::string reply(n,0);
    CHECK(ReadFile(h,reply.data(),n,&done,nullptr) && done==n);
    return reply;
}
struct Sandbox {
    fs::path root;
    fs::path desktop,startMenu,pathBin,docs,downloads,pics;
    Sandbox() {
        root=fs::absolute(fs::path(L"hu01_sandbox_"+std::to_wstring(GetCurrentProcessId())));
        std::error_code ec;
        fs::remove_all(root,ec);
        desktop=root/L"desktop";
        startMenu=root/L"startmenu";
        pathBin=root/L"path_bin";
        docs=root/L"documents";
        downloads=root/L"downloads";
        pics=root/L"pictures";
        for(int i=0;i<20;++i) writeFile(desktop/(L"App_"+std::to_wstring(i)+L".lnk"));
        writeFile(desktop/L"nested"/L"DeepTool.lnk");
        writeFile(desktop/L".ssh"/L"id_rsa","secret");
        writeFile(desktop/L".env.txt","secret");
        for(int i=0;i<30;++i) writeFile(startMenu/(L"StartApp_"+std::to_wstring(i)+L".lnk"));
        writeFile(startMenu/L"微信.lnk");
        writeFile(pathBin/L"mytool.exe");
        writeFile(pathBin/L"build.cmd");
        writeFile(pathBin/L"helper.bat");
        writeFile(pathBin/L"console.msc");
        writeFile(pathBin/L"noise.txt");
        writeFile(pathBin/L"sub"/L"nested.exe");
        for(int i=0;i<200;++i) writeFile(docs/(L"doc_"+std::to_wstring(i)+L".txt"),"synthetic");
        for(int i=0;i<100;++i) writeFile(downloads/(L"dl_"+std::to_wstring(i)+L".md"),"synthetic");
        for(int i=0;i<50;++i) writeFile(pics/(L"pic_"+std::to_wstring(i)+L".png"),"synthetic");
    }
    ~Sandbox() {
        std::error_code ec;
        fs::remove_all(root,ec);
    }
};
bool waitUntil(auto pred,DWORD timeoutMs) {
    const auto start=GetTickCount64();
    while(!pred()) {
        if(GetTickCount64()-start>=timeoutMs) return false;
        Sleep(10);
    }
    return true;
}
void testPathResolution(const Sandbox& sb) {
    const Str fakePath=sb.pathBin.native()+L";\""+sb.pathBin.native()+L"\\\";"+
        (sb.root/L"nonexistent").native()+LR"(;C:\.ssh;C:\Windows\System32\config)";
    EnvGuard env(fakePath.c_str());
    auto resolved=resolvePathRoots(true);
    CHECK(resolved.size()==1);
    CHECK(resolved[0].shallow && resolved[0].appsOnly && resolved[0].priority);
    CHECK(_wcsicmp(resolved[0].path.c_str(),extended(sb.pathBin.native()).c_str())==0);
    CHECK(isPathSoftware(L"tool.exe",false) && isPathSoftware(L"run.cmd",false));
    CHECK(isPathSoftware(L"svc.msc",false) && !isPathSoftware(L"notes.txt",false));
    CHECK(!isPathSoftware(L"folder.exe",true));
    // Compare drive roots only. Never walk the machine's files in this test.
    const auto defaults=resolveDefaultRoots(true,false);
    const DWORD drives=GetLogicalDrives();
    size_t expected=0,found=0;
    for(unsigned i=0;i<26;++i) {
        wchar_t path[]=L"A:\\";
        path[0]=static_cast<wchar_t>(L'A'+i);
        if(!(drives&(1u<<i)) || GetDriveTypeW(path)!=DRIVE_FIXED || !accessible(extended(path))) continue;
        ++expected;
        found+=std::count_if(defaults.begin(),defaults.end(),[&](const RootSpec& spec){
            return spec.path==extended(path) && !spec.shallow && !spec.appsOnly;
        });
    }
    printf("fixed roots expected=%zu found=%zu\n",expected,found);
    CHECK(expected && expected==found);
}
void testEvictionAndMultiRoot(const Sandbox& sb) {
    UserIndex idx;
    std::vector<RootSpec> many;
    for(int i=0;i<12;++i) {
        auto dir=sb.root/L"multi"/(L"r_"+std::to_wstring(i));
        writeFile(dir/L"item.txt");
        many.push_back({extended(dir.native()),false,false,i<4});
    }
    CHECK(idx.startPreindex(many));
    CHECK(waitUntil([&]{return idx.metrics().fullReady;},3000));
    // Regression check: old UserIndex cleared all cache once size >= 8.
    CHECK(idx.metrics().cachedRoots==12);
    idx.trim();
    CHECK(idx.metrics().cachedRoots==0 && idx.metrics().cachedEntries==0 && idx.metrics().cachedBytes==0);
}
}
static void testMaxRootsEviction(const Sandbox& sb) {
    UserIndex idx;
    std::vector<RootSpec> roots;
    for(int i=0;i<70;++i) {
        auto dir=sb.root/L"cap"/(L"c_"+std::to_wstring(i));
        writeFile(dir/L"x.lnk");
        roots.push_back({extended(dir.native()),false,false,i<10});
    }
    CHECK(idx.startPreindex(roots));
    CHECK(waitUntil([&]{return idx.metrics().fullReady;},5000));
    CHECK(idx.metrics().cachedRoots==UserIndex::maxRoots);
}
static void testBrokerAndLifecycle(const Sandbox& sb,const std::shared_ptr<Engine>& engine) {
    const auto endpoint=L"Search.HU01."+std::to_wstring(GetCurrentProcessId());
    {
        Broker broker;
        CHECK(broker.start(engine,endpoint));
        CHECK(broker.start(engine,endpoint)); // idempotent
        auto statusPipe=platform_win::open_user_pipe(endpoint,false);
        CHECK(statusPipe);
        auto statusJson=pipeCall(statusPipe.value().get(),R"({"op":"status"})",255);
        CHECK(statusJson.find("\"ok\":true")!=std::string::npos);
        CHECK(statusJson.find("\"mftVolumes\":0")!=std::string::npos);
        CHECK(statusJson.find("\"userReady\":true")!=std::string::npos);
        CHECK(statusJson.find("\"userRoots\":")!=std::string::npos);
        CHECK(statusJson.find("\"userEntries\":")!=std::string::npos);
        CHECK(statusJson.find("\"userWarmMs\":")!=std::string::npos);
        printf("status frame (%zu bytes): %s\n",statusJson.size(),statusJson.c_str());
        statusPipe.value().reset();
        const auto pipeName=LR"(\\.\pipe\CoopTools.)"+endpoint;

        const auto desktopEsc=fs::path(sb.desktop).generic_wstring();
        CHECK(WaitNamedPipeW(pipeName.c_str(),3000));
        auto cmdPipe=platform_win::open_user_pipe(endpoint,false);
        CHECK(cmdPipe);
        auto cmdReply=pipeCall(cmdPipe.value().get(),utf8(LR"({"op":"launcher","query":"devmgmt","root":")"+desktopEsc+L"\"}"));
        CHECK(cmdReply.find("cmd://devmgmt")!=std::string::npos);
        cmdPipe.value().reset();

        CHECK(WaitNamedPipeW(pipeName.c_str(),3000));
        auto calcPipe=platform_win::open_user_pipe(endpoint,false);
        CHECK(calcPipe);
        auto calcReply=pipeCall(calcPipe.value().get(),utf8(LR"({"op":"launcher","query":"=12*12","root":")"+desktopEsc+L"\"}"));
        CHECK(calcReply.find("\"144\"")!=std::string::npos);
        calcPipe.value().reset();
    }
    CHECK(!engine->users->isPreindexRunning());
    auto m=engine->users->metrics();
    CHECK(!m.started);
}
// Manual, opt-in hardware check. It logs counts/timing only and exercises the
// ordinary no-root files request over a private SID pipe without installing a service.
static int fixedDriveSmoke() {
    CHECK(!fixtureRoot() && fs::exists(L"portable.flag"));
    const auto endpoint=L"Search.FixedSmoke."+std::to_wstring(GetCurrentProcessId());
    const auto pipeName=LR"(\\.\pipe\CoopTools.)"+endpoint;
    auto engine=std::make_shared<Engine>();
    Broker broker;
    CHECK(broker.start(engine,endpoint));
    const auto start=GetTickCount64();
    CHECK(engine->users->startDefaultPreindex());
    std::string expected;
    for(char c:utf8(fs::absolute(fs::path(__FILE__)).lexically_normal().native())) {
        if(c=='\\') expected+='\\';
        expected+=c;
    }
    auto query=[&] {
        CHECK(WaitNamedPipeW(pipeName.c_str(),3000));
        auto pipe=platform_win::open_user_pipe(endpoint,false);
        CHECK(pipe);
        const auto result=pipeCall(pipe.value().get(),R"({"op":"files","query":"hu01_tests.cpp","limit":10})");
        CHECK(result.find(R"("ok":true)")!=result.npos);
        return result.find(expected)!=result.npos;
    };
    const bool found=query();
    CHECK(found);
    for(;;) {
        const auto metrics=engine->users->metrics();
        printf("elapsed_ms=%llu volumes=%zu entries=%zu index_MiB=%zu loaded=%d ready=%d workspace_hit=%d\n",
            GetTickCount64()-start,metrics.volumes,metrics.cachedEntries,metrics.cachedBytes>>20,
            metrics.restored,metrics.fullReady,found);
        fflush(stdout);
        if(metrics.fullReady) break;
        CHECK(GetTickCount64()-start<300000);
        Sleep(3000);
    }
    std::vector<double> timings;
    for(unsigned i=0;i<20;++i) {
        auto t=std::chrono::steady_clock::now();
        CHECK(query());
        timings.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count());
    }
    PreindexFixture::reportBlocks(*engine->users);
    std::sort(timings.begin(),timings.end());
    printf("no-root files IPC p50=%.2fms max=%.2fms\n",timings[10],timings.back());
    const auto stopped=GetTickCount64();
    engine->users->stopPreindex();
    printf("stop_ms=%llu\n",GetTickCount64()-stopped);
    return 0;
}
int main(int argc,char** argv) try {
    CHECK(fs::exists("portable.flag"));
    if(argc==2 && std::string_view(argv[1])=="--fixed-drive-smoke") return fixedDriveSmoke();
    if(argc==2 && std::string_view(argv[1])=="--app-smoke") {
        const auto apps=installedApps({});
        CHECK(apps && !apps->empty());
        size_t uwp{},registry{},weighted{};
        bool icon=false;
        for(const auto& app:*apps) {
            if(app.path.starts_with(L"shell:AppsFolder\\")) {
                ++uwp;
                if(!icon) icon=!systemIcon(app).empty();
            } else ++registry;
            if(app.rank<0) ++weighted;
        }
        printf("appsFolder=%zu appPaths=%zu weighted=%zu uwpIcon=%d\n",uwp,registry,weighted,icon);
        return 0;
    }
    CHECK(argc==1);
    Sandbox sb;
    testPathResolution(sb);
    testEvictionAndMultiRoot(sb);
    testMaxRootsEviction(sb);

    auto engine=std::make_shared<Engine>();
    std::vector<RootSpec> specs{
        {extended(sb.docs.native()),false,false,false},
        {extended(sb.downloads.native()),false,false,false},
        {extended(sb.pics.native()),false,false,false},
        {extended(sb.desktop.native()),false,false,true},
        {extended(sb.desktop.native())+L"\\",false,false,true}, // duplicate
        {extended(sb.startMenu.native()),false,false,true},
        {extended(sb.pathBin.native()),true,true,true},
    };
    const auto t0=std::chrono::steady_clock::now();
    CHECK(engine->users->startPreindex(specs));
    CHECK(engine->users->startPreindex(specs)); // idempotent
    CHECK(waitUntil([&]{return engine->users->metrics().priorityReady;},1000));
    const auto tWarm=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t0).count();
    CHECK(waitUntil([&]{return engine->users->metrics().fullReady;},3000));
    const auto tFull=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t0).count();
    const auto m=engine->users->metrics();
    printf("pre-check metrics: roots=%zu entries=%zu bytes=%zu warmMs=%llu fullMs=%llu\n",
           m.cachedRoots,m.cachedEntries,m.cachedBytes,
           static_cast<unsigned long long>(m.warmMs),static_cast<unsigned long long>(m.fullMs));
    CHECK(m.cachedRoots==6 && m.cachedEntries>=400 && m.warmMs<1000);

    // Verify shallow + appsOnly PATH scan excludes noise.txt and sub/nested.exe.
    std::vector<Str> pathHits;
    CHECK(engine->users->visit({extended(sb.pathBin.native()),true,true,true},{},
        [&](const Str& p,DWORD){ pathHits.push_back(p); return true; }));
    CHECK(pathHits.size()==4);
    for(const auto& h:pathHits) {
        CHECK(h.find(L"noise.txt")==Str::npos && h.find(L"nested.exe")==Str::npos);
    }
    // Verify sensitive path exclusion and pinyin search on warm cache.
    std::vector<Str> desktopHits;
    CHECK(engine->users->visit(extended(sb.desktop.native()),{},
        [&](const Str& p,DWORD){ desktopHits.push_back(p); return true; }));
    for(const auto& h:desktopHits) {
        CHECK(h.find(L".ssh")==Str::npos && h.find(L".env")==Str::npos);
    }
    auto wxReq=parse("wx",ToolId::Launcher);
    wxReq.root=extended(sb.startMenu.native());
    CHECK(engine->run(wxReq,{}).find(".lnk")!=std::string::npos);

    // Incremental invalidation check.
    const auto liveFile=sb.desktop/L"added_live.lnk";
    writeFile(liveFile);
    auto liveReq=parse("added_live",ToolId::FileSearch);
    liveReq.root=extended(sb.desktop.native());
    CHECK(engine->run(liveReq,{}).find("added_live.lnk")!=std::string::npos);
    fs::remove(liveFile);
    CHECK(engine->run(liveReq,{}).find("added_live.lnk")==std::string::npos);

    // Cancellation token check.
    SearchCancellation sc;
    auto oldTok=sc.next();
    sc.next();
    CHECK(!engine->users->visit(extended(sb.docs.native()),oldTok,[](const Str&,DWORD){return true;}));

    // Warm query latency benchmark (50 runs).
    std::vector<double> lat;
    for(int i=0;i<50;++i) {
        auto q=parse("App_12",ToolId::FileSearch);
        q.root=extended(sb.desktop.native());
        auto s=std::chrono::steady_clock::now();
        CHECK(engine->run(q,{}).find("App_12.lnk")!=std::string::npos);
        lat.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-s).count());
    }
    std::sort(lat.begin(),lat.end());
    printf("HU01 metrics: roots=%zu entries=%zu bytes=%zu warm=%.2fms (metric=%llums) full=%.2fms (metric=%llums) query_p50=%.3fms query_p99=%.3fms\n",
           m.cachedRoots,m.cachedEntries,m.cachedBytes,tWarm,static_cast<unsigned long long>(m.warmMs),
           tFull,static_cast<unsigned long long>(m.fullMs),lat[25],lat[49]);

    testBrokerAndLifecycle(sb,engine);
    engine->users->trim();
    puts("PASS: HU01 auto-mount priority pre-index PATH shallow incremental cancel eviction broker");
    return 0;
} catch(const std::exception& ex) { fprintf(stderr,"%s\n",ex.what()); return 1; }
catch(...) { return 2; }
