// Purpose: Verify portable isolation through real providers and a private SID pipe
// Entry: wmain via fixture.cmake
// Layer: L4 search
// Thread: test, pre-index and broker workers
// Ownership: fresh portable sandbox, no host or real profile
// License: GPL-3.0
#include "../src/user_index.h"
#include "../src/fixed_index.h"
#include "../src/SearchPathPrefixCoalescer.h"
#include <coop/platform_win.h>
#include <cstdio>
#include <fstream>
#include <set>
#include <stdexcept>

using namespace coop;
using namespace coop::search_omni;
#define CHECK(x) do { if(!(x)) throw std::runtime_error(#x); } while(false)
namespace coop::search_omni {
struct PreindexFixture {
    static void failedScan(UserIndex& users) {
        CHECK(users.launchPreindex([](std::stop_token){return false;}));
        users.preindexer.join();
        CHECK(!users.metrics().started && !users.isPreindexRunning());
        CHECK(users.launchPreindex([](std::stop_token)->bool{throw std::runtime_error("scan");}));
        users.preindexer.join();
        CHECK(!users.metrics().started && !users.isPreindexRunning());
    }
    static void interrupt(UserIndex& users) {
        // Wake the drive coordinator without a stop request. Its unexpected
        // return must release the start latch, even after reporting ready.
        CHECK(SetEvent(users.stopEvent.get()));
        const auto deadline=GetTickCount64()+5000;
        while(users.metrics().started && GetTickCount64()<deadline) Sleep(5);
        const auto state=users.metrics();
        CHECK(!state.started && !state.fullReady && !state.priorityReady);
        CHECK(!users.isPreindexRunning());
    }
    static void cacheLimits(const fs::path& cache) {
        FixedIndex::Folder folder;
        wchar_t scratch[255];
        for(const auto& leaf:{Str(L"abc\u00ff"),Str(L"\u6587\u4ef6\U0001F4C1"),Str(255,L'x')}) {
            folder.add(leaf,FILE_ATTRIBUTE_NORMAL);
            CHECK(folder.name(folder.rows.back().leaf,scratch)==leaf);
        }
        static_assert(FixedIndex::fitsCache(2'000'000,10'000'000,768ull<<20));
        static_assert(!FixedIndex::fitsCache(2'000'001,10'000'000,0));
        static_assert(!FixedIndex::fitsCache(1,10'000'001,0));
        static_assert(!FixedIndex::fitsCache(1,1,(768ull<<20)+1));
        FixedIndex oversized;
        oversized.compact({});
        oversized.entries=10'000'001;
        const auto originalSize=fs::file_size(cache);
        oversized.save(cache,{},{});
        CHECK(fs::file_size(cache)==originalSize);
    }
};
}
namespace {
void writeFixture(const fs::path& path,const char* bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream file(path,std::ios::binary);
    CHECK(file<<bytes);
}
void warm(Engine& engine,size_t roots,size_t entries) {
    CHECK(engine.users->startDefaultPreindex());
    const auto deadline=GetTickCount64()+5000;
    while(!engine.users->metrics().fullReady && GetTickCount64()<deadline) Sleep(5);
    const auto metrics=engine.users->metrics();
    CHECK(metrics.fullReady && metrics.priorityReady);
    CHECK(metrics.cachedRoots==roots && metrics.cachedEntries==entries);
}
std::string exchangeFrame(const Str& endpoint,const std::string& frame) {
    CHECK(WaitNamedPipeW((LR"(\\.\pipe\CoopTools.)"+endpoint).c_str(),3000));
    auto pipe=platform_win::open_user_pipe(endpoint,false);
    CHECK(pipe);
    const auto handle=pipe.value().get();
    DWORD size=static_cast<DWORD>(frame.size()),done{};
    CHECK(WriteFile(handle,&size,4,&done,nullptr) && done==4);
    CHECK(WriteFile(handle,frame.data(),size,&done,nullptr) && done==size);
    CHECK(ReadFile(handle,&size,4,&done,nullptr) && done==4 && size && size<=1048576);
    std::string result(size,0);
    CHECK(ReadFile(handle,result.data(),size,&done,nullptr) && done==size);
    return result;
}
void checkCommands() {
    auto request=parse("cmd:",ToolId::Launcher);
    request.limit=200;
    Results catalog;
    launch(request,catalog,{});
    CHECK(catalog.size()==121);
    CHECK(std::none_of(catalog.begin(),catalog.end(),[](const Hit& h){return h.path==L"cmd://powershell";}));
    std::set<Str> seen;
    for(const auto& item:catalog) {
        CHECK(item.kind==L"command" && item.path.starts_with(L"cmd://") && item.path.size()>6);
        CHECK(item.path.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789_",6)==Str::npos);
        CHECK(seen.insert(item.path).second);
        request.query=item.path;
        Results exact;
        launch(request,exact,{});
        CHECK(exact.size()==1 && exact.front().path==item.path && exact.front().rank==0);
    }
}
void emptyRoot(bool exists) {
    Engine engine;
    CHECK(resolveDefaultRoots(false,true).size()==static_cast<size_t>(exists));
    CHECK(resolveDefaultRoots(true,false).size()==static_cast<size_t>(exists));
    warm(engine,exists?1:0,0);
    for(auto id:{ToolId::FileSearch,ToolId::ContentSearch,ToolId::Launcher}) {
        auto reply=engine.run(parse("au03outside",id),{});
        CHECK(reply.find(R"("results":[])")!=reply.npos);
    }
    auto cmd=engine.run(parse("cmd://control",ToolId::Launcher),{});
    CHECK(cmd.find(R"("path":"cmd://control")")!=cmd.npos);
    CHECK(cmd.find(R"("kind":"command")")!=cmd.npos);
}
}
int wmain(int argc,wchar_t** argv) try {
    CHECK(argc==2 && fs::current_path().filename()==L"work");
    const auto base=fs::current_path().parent_path();
    CHECK(fs::is_regular_file(base/L"portable.flag"));
    if(View(argv[1])==L"--portable-only") {
        CHECK(!fixtureRoot());
        return 0; // Never invoke a provider without both markers.
    }
    const auto data=base/L"data";
    const auto root=data/L"search-fixtures";
    const auto outside=data/L"search-fixtures-other";
    CHECK(View(argv[1])==L"--fixture" && fs::is_regular_file(data/L"search-fixture.flag"));
    CHECK(fixtureRoot() && *fixtureRoot()==extended(root.native()));
    writeFixture(outside/L"au03outside.exe","inert");
    writeFixture(outside/L"au03outside.txt","au03needle");
    writeFixture(outside/L"Bookmarks",R"({"roots":{"bar":{"name":"au03outside","url":"https://example.invalid/"}}})");
    CHECK(SetEnvironmentVariableW(L"PATH",outside.c_str()));
    CHECK(resolvePathRoots(false).empty() && resolvePathRoots(true).empty());
    CHECK(!coop::search_omni::detail::isExistingWin32Directory(outside.native()));
    CHECK(coop::search_omni::detail::expandEnvStrings(L"%PATH%")==L"%PATH%");
    CHECK(!accessible(extended(outside.native()),true));
    Results marks;
    bookmarks(extended(outside.native()),L"au03outside",marks,20,{},false);
    CHECK(marks.empty());
    CHECK(!fs::exists(root));
    checkCommands();
    emptyRoot(false);
    CHECK(fs::create_directory(root));
    emptyRoot(true);

    writeFixture(root/L"nested"/L"au03fixture.txt","first\nau03needle");
    writeFixture(root/L"au03fixture.exe","inert");
    writeFixture(root/L".ssh"/L"au03hidden.txt","au03needle");
    writeFixture(root/L".env.txt","au03needle");
    auto engine=std::make_shared<Engine>();
    PreindexFixture::failedScan(*engine->users);
    warm(*engine,1,3);
    CHECK(fs::is_regular_file(data/L"file_index.bin"));
    PreindexFixture::interrupt(*engine->users);
    PreindexFixture::cacheLimits(data/L"file_index.bin");
    warm(*engine,1,3);
    CHECK(engine->users->metrics().restored);
    engine->users->trim();
    warm(*engine,1,3);
    CHECK(engine->users->metrics().restored);
    engine->users->trim();
    writeFixture(data/L"file_index.bin","corrupt");
    warm(*engine,1,3);
    CHECK(!engine->users->metrics().restored && fs::file_size(data/L"file_index.bin")>7);
    for(const auto& file:fs::directory_iterator(data))
        CHECK(!file.path().filename().native().starts_with(L"file_index.bin.tmp."));
    CHECK(!engine->volumes->start());
    auto direct=parse("au03outside",ToolId::FileSearch);
    direct.root=extended(outside.native());
    CHECK(engine->run(direct,{}).find(R"("results":[])")!=std::string::npos);
    CHECK(engine->run(parse("au03fixture",ToolId::Launcher),{}).find("au03fixture.exe")!=std::string::npos);
    CHECK(engine->run(parse("cmd://control/extra",ToolId::Launcher),{}).find("cmd://")==std::string::npos);
    const auto endpoint=L"Search.AU03."+std::to_wstring(GetCurrentProcessId());
    Broker broker;
    CHECK(broker.start(engine,endpoint));
    auto call=[&](const std::string& request){return exchangeFrame(endpoint,request);};
    const auto status=call(R"({"op":"status"})");
    CHECK(status.find(R"("userReady":true,"userEntries":3,"userRoots":1)")!=status.npos);
    CHECK(status.find(R"("userFullReady":true,"userVolumes":1)")!=status.npos);
    printf("%s\n",status.c_str());
    const auto files=call(R"({"op":"files","query":"au03","fixture":false})");
    CHECK(files.find("au03fixture.txt")!=files.npos && files.find("au03fixture.exe")!=files.npos);
    CHECK(files.find("outside")==files.npos && files.find("hidden")==files.npos);
    {
        // Simulate access revoked after indexing. A stale row must not escape via IPC.
        foundation::UniqueHandle lock(CreateFileW((root/L"au03fixture.exe").c_str(),GENERIC_READ,0,
            nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
        CHECK(lock);
        CHECK(call(R"({"op":"files","query":"au03fixture.exe"})").find("au03fixture.exe")==files.npos);
    }
    auto awaitName=[&](const Str& name,bool present) {
        auto query=utf8(LR"({"op":"files","query":")"+name+L"\"}");
        const auto deadline=GetTickCount64()+4000;
        do {
            const auto response=call(query);
            CHECK(response.find(R"("ok":true)")!=response.npos);
            if((response.find(R"("results":[])")==response.npos)==present) return true;
            Sleep(15);
        } while(GetTickCount64()<deadline);
        return false;
    };
    writeFixture(root/L"probe-ab12-cd34.cpp","int probe;");
    CHECK(awaitName(L"probe-ab12-cd34.cpp",true));
    const auto live=root/L"delta"/L"sub"/L"秒搜验证.txt";
    writeFixture(live,"inert");
    CHECK(awaitName(L"秒搜验证",true));
    CHECK(awaitName(L"msyz",true));
    CHECK(awaitName(L"miaosouyanzheng",true));
    fs::rename(root/L"delta",root/L"moved");
    CHECK(awaitName(L"moved",true));
    CHECK(awaitName(L"秒搜验证",true));
    fs::rename(root/L"moved"/L"sub"/live.filename(),root/L"moved"/L"sub"/L"after_delta.txt");
    CHECK(awaitName(L"after_delta",true) && awaitName(L"秒搜验证",false));
    fs::remove(root/L"moved"/L"sub"/L"after_delta.txt");
    CHECK(awaitName(L"after_delta",false));
    writeFixture(root/L"$Recycle.Bin"/L"hiddenprobe.txt","inert");
    writeFixture(root/L"lostprobe.txt","inert");
    CHECK(awaitName(L"lostprobe",true) && awaitName(L"hiddenprobe",false));
    puts("PASS: encrypted cache warm load, corruption recovery, IPC access checks and live pinyin changes");
    const auto content=call(R"({"op":"content","query":"au03needle"})");
    CHECK(content.find("au03fixture.txt")!=content.npos && content.find(R"("line":2)")!=content.npos);
    CHECK(content.find(".env")==content.npos && content.find("hidden")==content.npos && content.find("outside")==content.npos);
    CHECK(call(R"({"op":"launcher","query":"taskmgr"})").find("cmd://taskmgr")!=std::string::npos);
    CHECK(call(R"({"op":"launcher","query":"au03fixture"})").find("au03fixture.exe")!=std::string::npos);
    auto rooted=[&](const fs::path& folder) {
        return call(utf8(LR"({"op":"files","query":"au03","root":")"+folder.generic_wstring()+L"\"}"));
    };
    CHECK(rooted(outside).find("invalid_request")!=std::string::npos);
    CHECK(rooted(root/L".."/outside.filename()).find("invalid_request")!=std::string::npos);
    CHECK(rooted(root/L".ssh").find("invalid_request")!=std::string::npos);
    CHECK(rooted(root/L"nested").find("au03fixture.txt")!=std::string::npos);
    CHECK(CreateHardLinkW((root/L"linked.txt").c_str(),(outside/L"au03outside.txt").c_str(),nullptr));
    CHECK(!checkedFile(extended((root/L"linked.txt").native())));
    puts("Portable fixture checks passed");
    return 0;
} catch(const std::exception& e) {
    fprintf(stderr,"FAILED: %s\n",e.what());
    return 1;
}
