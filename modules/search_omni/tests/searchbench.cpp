// Purpose: Measure synthetic USN and portable real-file requests separately
// Entry: coop_search_bench
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: one job-limited process owns the journal and replies
// License: GPL-3.0
#include "../src/mft.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <stdexcept>
using namespace coop::search_omni;
#define CHECK(x) do { if(!(x)) throw std::runtime_error(#x); } while(false)
#include "records.h"

namespace coop::search_omni {
struct MemoryFixture {
    Engine engine;
    SearchCancellation cancel;
    std::shared_ptr<Volumes::Drive> drive=std::make_shared<Volumes::Drive>();
    static inline size_t checks{};
    static inline SearchCancellation* interrupt{};
    static inline Journal* rebuild{};
    MemoryFixture() {
        drive->letter=L'Q';
        drive->ready=true;
        engine.volumes->drives.push_back(drive);
    }
    void build() {
        auto& journal=drive->journal;
        for(unsigned i=0;i<1000;++i)
            CHECK(journal.apply(record(i+10,5,L"folder"+std::to_wstring(i),0,FILE_ATTRIBUTE_DIRECTORY),false));
        constexpr const wchar_t* labels[]={L"项目计划",L"Report",L"invoice",L"notes",L"image",L"manual",
            L"video",L"asset",L"package",L"client",L"backup",L"record",L"log",L"server",L"archive",L"build"};
        for(unsigned i=0;i<999000;++i) {
            wchar_t name[64]{};
            auto label=i==734567?L"quartzledger":i==654321?L"罕见账册":labels[i%16];
            swprintf_s(name,L"%s-%06u.%s",label,i,i%16==0?L"docx":i%7?L"txt":L"pdf");
            CHECK(journal.apply(record(i+1010,i%1000+10,name),false));
        }
        journal.compact();
        CHECK(journal.nodes.size()==1000000);
    }
    std::string run(std::string_view input,Token token) {
        checks=0;
        auto request=parse(input,static_cast<coop::ToolId>(0));
        CHECK(request.op==L"files" && request.root.empty() && request.external);
        return engine.execute(request,token,[](const Request&){return std::vector<Str>{};},
            [](const Str& path,bool){
                CHECK(path.starts_with(LR"(\\?\Q:\)"));
                if(++checks==1 && interrupt) interrupt->next();
                if(checks==1 && rebuild) rebuild->compact();
                return !path.ends_with(L"denied.exe");
            });
    }
    std::string journalOnly(const Request& request,Token token,bool(*read)(const Str&,bool)) {
        CHECK(request.external && request.op==L"files" && request.root.empty());
        return engine.execute(request,token,[](const Request&){return std::vector<Str>{};},read);
    }
};
}

using namespace winrt::Windows::Data::Json;
using Clock=std::chrono::steady_clock;
static unsigned misses{};
static void measure(MemoryFixture& fixture,const char* label,View query,size_t count,View first,
                    bool more=false,bool interrupt=false) {
    auto input=utf8(LR"({"op":"files","query":")"+Str(query)+LR"(","limit":50})");
    std::array<double,101> samples{};
    std::string expected;
    fixture.interrupt=interrupt?&fixture.cancel:nullptr;
    for(int i=-5;i<101;++i) {
        auto token=fixture.cancel.next();
        auto start=Clock::now();
        auto result=fixture.run(input,token);
        auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        if(i>=0) samples[i]=elapsed;
        if(i==-5) {
            expected=result;
            auto obj=JsonObject::Parse(wide(result));
            if(interrupt) {
                CHECK(!obj.GetNamedBoolean(L"ok") && obj.GetNamedString(L"error")==L"cancelled");
                CHECK(token.cancelled() && fixture.checks==1);
            } else {
                CHECK(obj.GetNamedBoolean(L"ok") && obj.GetNamedNumber(L"mftVolumes")==1);
                auto rows=obj.GetNamedArray(L"results");
                CHECK(rows.Size()==count);
                if(count) CHECK(View(rows.GetObjectAt(0).GetNamedString(L"name")).starts_with(first));
                CHECK((obj.GetNamedValue(L"next").ValueType()==JsonValueType::Object)==more);
            }
        } else CHECK(expected==result);
    }
    fixture.interrupt=nullptr;
    std::sort(samples.begin(),samples.end());
    if(samples[99]>=3) ++misses;
    printf("%-12s hits=%zu checks=%zu bytes=%zu p50=%.4f p95=%.4f p99=%.4f ms %s\n",
        label,count,fixture.checks,expected.size(),samples[50],samples[95],samples[99],samples[99]<3?"PASS":"MISS");
    fflush(stdout);
}
// Compare byte-for-byte against the original FRN scan (uncompacted journal).
// Invalidate slots, reuse them and change attributes before a second pass.
static void comparePages() {
    MemoryFixture ordered,reference;
    auto apply=[&](const auto& bytes,bool delta=false) {
        CHECK(ordered.drive->journal.apply(bytes,delta));
        CHECK(reference.drive->journal.apply(bytes,delta));
    };
    for(unsigned i=0;i<300;++i)
        apply(record(i+10,5,L"dir"+std::to_wstring(i),0,FILE_ATTRIBUTE_DIRECTORY));
    for(unsigned i=0;i<4097;++i) {
        constexpr const wchar_t* labels[]={L"Report",L"rep",L"项目计划",L"xMy",L"X项目",L"xrep",
            L"文档",L"文件",L"文😀",L"piñata",L".txt",L"sub.report",L"report",L"a",L"z",L"Xiangmu"};
        auto name=Str(labels[i%16])+std::to_wstring(i)+(i%11?L".txt":L".exe");
        apply(record(i+1000,i%300+10,name));
    }
    for(unsigned i=0;i<300;++i) apply(record(i+6000,309-i,L"dup.txt"));
    apply(record(7000,5,L"rep"));
    apply(record(7001,5,L"Report.exe"));
    apply(record(7002,5,L"项目计划.lnk"));
    apply(record(7003,5,L".env.secret"));
    apply(record(7004,5,L"reptile.url"));
    apply(record(7005,5,L"rep.txt",0,FILE_ATTRIBUTE_DIRECTORY));
    apply(record(7006,5,L"report-denied.exe"));
    auto compare=[&] {
        for(View term:{L"rep",L"RePort",L"port",L"文",L"项目",L"计划",L"xiangmu",L"xmjh",L"xm",L"wd",
                       L"x",L"txt",L".txt",L"exe",L"dup",L"reptile",L"秘密",L"secret",L"不存在",
                       L"report ext:txt",L"rep !ext:exe",L"*.exe",L"rep | 项目",L"case:Report",
                       L"py:wd",L"nopy:wd",L"文😀",L"file:report",L"folder:dir",L"piñata"}) {
            Str cursor=L"null";
            for(unsigned page=0;page<3;++page) {
                const auto request=utf8(LR"({"op":"files","limit":11,"query":")"+Str(term)+LR"(","cursor":)"+cursor+L"}");
                const auto actual=ordered.run(request,ordered.cancel.next());
                const auto expected=reference.run(request,reference.cancel.next());
                CHECK(actual==expected);
                const auto obj=JsonObject::Parse(wide(actual));
                CHECK(obj.GetNamedBoolean(L"ok"));
                CHECK(actual.find(".env.secret")==std::string::npos);
                CHECK(actual.find("denied.exe")==std::string::npos);
                cursor=Str(obj.GetNamedValue(L"next").Stringify());
                if(cursor==L"null") break;
            }
        }
    };
    ordered.drive->journal.compact();
    compare();
    constexpr auto request=R"({"op":"files","query":"rep","limit":200})";
    const auto stale=ordered.cancel.next();
    ordered.cancel.next();
    CHECK(ordered.run(request,stale)==R"({"ok":false,"error":"cancelled"})");
    CHECK(ordered.checks==0);
    ordered.rebuild=&ordered.drive->journal;
    const auto rebuilt=ordered.run(request,ordered.cancel.next());
    ordered.rebuild=nullptr;
    CHECK(rebuilt==reference.run(request,reference.cancel.next()));
    apply(record(7000,5,L"rep",USN_REASON_FILE_DELETE),true);
    apply(record(8000,5,L"秘密",USN_REASON_FILE_CREATE),true);
    apply(record(7001,5,L"rep.lnk",USN_REASON_RENAME_NEW_NAME),true);
    apply(record(7005,5,L"rep.txt",USN_REASON_BASIC_INFO_CHANGE),true);
    for(unsigned i=0;i<300;++i)
        apply(record(i+1000,5,L"Report"+std::to_wstring(i)+L".url",USN_REASON_RENAME_NEW_NAME),true);
    compare();
    ordered.drive->journal.compact();
    compare();
    printf("ordered vs FRN: 30 queries x up to 3 pages x 3 snapshots PASS\n");
}
static void concurrentSnapshots() {
    MemoryFixture fixture;
    auto& drive=*fixture.drive;
    auto& j=drive.journal;
    for(unsigned i=0;i<700;++i)
        CHECK(j.apply(record(i+10,5,L"shared"+std::to_wstring(i)),false));
    j.compact();
    constexpr auto request=R"({"op":"files","query":"shared","limit":50})";
    const auto expected=fixture.run(request,fixture.cancel.next());
    std::atomic_bool start{},ok{true};
    std::jthread writer([&] {
        start.wait(false);
        for(unsigned i=0;i<32;++i) {
            const auto bytes=record(UINT64_MAX,5,i%2?L"other":L"测试",USN_REASON_RENAME_NEW_NAME);
            std::unique_lock guard(drive.lock);
            if(!j.apply(bytes,true)) ok=false;
            j.compact();
        }
    });
    start=true;
    start.notify_one();
    for(unsigned i=0;i<32;++i)
        CHECK(fixture.run(request,fixture.cancel.next())==expected);
    writer.join();
    CHECK(ok.load());
    puts("concurrent query and compact PASS");
}
#include "searchbench_extra.h"

int main(int argc,char** argv) try {
    CHECK(fs::exists(L"portable.flag"));
    UniqueHandle job(CreateJobObjectW(nullptr,nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.ProcessMemoryLimit=1ull<<30;
    CHECK(SetInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&limits,sizeof(limits)));
    CHECK(AssignProcessToJobObject(job.get(),GetCurrentProcess()));
    winrt::init_apartment();
    if(argc==2 && std::string_view(argv[1])=="--real") { realFiles(); return 0; }
    if(argc==2 && std::string_view(argv[1])=="--diff") { differential(); return 0; }
    CHECK(argc==1);
    puts("MEMORY ONLY: parse + Engine::execute, synthetic USN, mock access, no disk or IPC. p99 < 3 ms gate.");
    records();
    indexDeltas();
    MemoryFixture fixture;
    auto before=privateBytes();
    auto start=Clock::now();
    fixture.build();
    printf("rows=1000000 build_s=%.3f private_delta_MiB=%.2f private_MiB=%.2f warmup=5 samples=101 limit=50\n",
        std::chrono::duration<double>(Clock::now()-start).count(),
        static_cast<double>(privateBytes()-before)/1048576.,static_cast<double>(privateBytes())/1048576.);
    measure(fixture,"selective",L"quartzledger",1,L"quartzledger-734567");
    measure(fixture,"miss",L"zvxqnosuch",0,L"");
    measure(fixture,"cancel",L"report",0,L"",false,true);
    measure(fixture,"prefix",L"rep",50,L"Report-000001",true);
    measure(fixture,"initials",L"xmjh",50,L"项目计划-000000",true);
    measure(fixture,"chinese",L"罕见账册",1,L"罕见账册-654321");
    measure(fixture,"han-prefix",L"项目",50,L"项目计划-000000",true);
    measure(fixture,"substring",L"port",50,L"Report-000001",true);
    measure(fixture,"extension",L"txt",50,L"Report-000001",true);
    CHECK(QueryInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&limits,sizeof(limits),nullptr));
    printf("peak_commit_MiB=%.2f\n",static_cast<double>(limits.PeakProcessMemoryUsed)/1048576.);
    comparePages();
    compactRecords();
    concurrentSnapshots();
    printf("compact records: full FRNs, parent changes, Unicode, slot reuse and limits PASS\n");
    differential();
    realFiles();
    return misses?2:0;
} catch(const std::exception& ex) {
    fprintf(stderr,"FAIL %s\n",ex.what());
    return 1;
}
