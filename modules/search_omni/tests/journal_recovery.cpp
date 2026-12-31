// Purpose: Synthetic USN recovery, multi-name identity and paging regressions
// Entry: coop_journal_recovery
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: isolated memory fixtures, no volume or service handles
// License: GPL-3.0
#include "../src/mft.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <cstdio>
using namespace coop::search_omni;
struct Failure { const char* expression; int line; };
#define CHECK(x) do { if(!(x)) throw Failure{#x,__LINE__}; } while(false)
#include "records.h"

namespace coop::search_omni {
struct MemoryFixture {
    Engine engine;
    std::shared_ptr<Volumes::Drive> drive=std::make_shared<Volumes::Drive>();
    Journal& j=drive->journal;
    MemoryFixture() {
        drive->letter=L'Q';
        drive->ready=true;
        engine.volumes->drives.push_back(drive);
    }
    std::vector<Str> paths(View term={}) {
        std::vector<Str> result;
        CHECK(engine.volumes->visit(term,{},[&](const Str& path,DWORD) {
            result.push_back(path.substr(7));
            return true;
        }));
        std::sort(result.begin(),result.end());
        return result;
    }
    static constexpr uint64_t left=0xfffe000000000007ULL,right=0xfffd000000000007ULL;
    static constexpr uint64_t file=UINT64_MAX;
    void names() {
        CHECK(j.apply(record(left,5,L"a",0,FILE_ATTRIBUTE_DIRECTORY),false));
        CHECK(j.apply(record(right,5,L"b",0,FILE_ATTRIBUTE_DIRECTORY),false));
        CHECK(j.apply(record(file,left,L"alpha.txt"),false));
        CHECK(j.apply(record(file,right,L"alpha.txt"),false));
        CHECK(j.apply(record(file,right,L"alpha.txt",USN_REASON_HARD_LINK_CHANGE),true));
        CHECK(j.apply(record(file,left,L"beta.txt",USN_REASON_HARD_LINK_CHANGE),true));
        CHECK(j.apply(record(file,right,L".env.secret",USN_REASON_FILE_CREATE),true));
        CHECK(j.nodes.size()==6);
        j.compact();
        CHECK((paths(L"alpha")==std::vector<Str>{L"a\\alpha.txt",L"b\\alpha.txt"}));
        CHECK((paths(L"beta")==std::vector<Str>{L"a\\beta.txt"}));
        CHECK(paths(L"secret").empty());
        CHECK(j.apply(record(file,right,L".env.secret",USN_REASON_FILE_DELETE),true));
        CHECK(j.apply(record(file,left,L"alpha.txt",USN_REASON_FILE_DELETE,FILE_ATTRIBUTE_OFFLINE),true));
        CHECK(j.apply(record(file,left,L"alpha.txt",USN_REASON_FILE_DELETE),true));
        CHECK(j.apply(record(file,right,L"beta.txt",USN_REASON_RENAME_OLD_NAME),true));
        CHECK((paths(L"txt")==std::vector<Str>{L"a\\beta.txt",L"b\\alpha.txt"}));
        CHECK(j.apply(record(file,left,L"beta.txt",USN_REASON_RENAME_OLD_NAME),true));
        j.compact();
        CHECK(j.apply(record(file,right,L"renamed.txt",USN_REASON_RENAME_NEW_NAME),true));
        CHECK(j.apply(record(file,left,L"beta.txt",USN_REASON_RENAME_OLD_NAME),true));
        CHECK((paths(L"txt")==std::vector<Str>{L"b\\alpha.txt",L"b\\renamed.txt"}));
        CHECK(j.apply(record(file,right,L"renamed.txt",USN_REASON_FILE_DELETE),true));
        CHECK(j.apply(record(file,left,L"unknown",USN_REASON_RENAME_OLD_NAME),true));
        CHECK(j.apply(record(file,left,L"new.txt",USN_REASON_RENAME_NEW_NAME),true));
        CHECK((paths(L"txt")==std::vector<Str>{L"a\\new.txt",L"b\\alpha.txt"}));
        Journal::Batch batch;
        j.candidates(0,L"new",nameMask(L"new"),{},batch);
        CHECK(batch.count==1 && batch.ids[0]==file);
        CHECK(j.apply(record(file,left,L"new.txt",USN_REASON_FILE_DELETE),true));
        CHECK(j.apply(record(file-1,left,L"new.txt",USN_REASON_FILE_CREATE),true));
        DWORD attributes{};
        Str path;
        CHECK(!j.buildPath(file,L'Q',path,attributes,batch.slots[0]));
        CHECK(j.apply(record(file,left,L"link.txt",USN_REASON_HARD_LINK_CHANGE),true));
        CHECK(j.apply(record(file,left,L"link.txt",USN_REASON_BASIC_INFO_CHANGE,FILE_ATTRIBUTE_OFFLINE),true));
        CHECK(j.find(file)==Journal::none);
        CHECK((paths(L"txt")==std::vector<Str>{L"a\\new.txt"}));
    }
    void recycle() {
        CHECK(j.apply(record(file,5,L"hit-one"),false));
        CHECK(j.apply(record(file,5,L"hit-two"),false));
        j.compact();
        unsigned calls{};
        CHECK(engine.volumes->visit(L"hit",{},[&](const Str& path,DWORD) {
            CHECK(++calls==1 && path.ends_with(L"hit-one"));
            std::unique_lock guard(drive->lock);
            CHECK(j.apply(record(file,5,L"hit-two",USN_REASON_RENAME_OLD_NAME),true));
            CHECK(j.apply(record(file,5,L"other",USN_REASON_RENAME_NEW_NAME),true));
            return true;
        }));
        CHECK(calls==1);
        CHECK((paths()==std::vector<Str>{L"hit-one",L"other"}));
        calls=0;
        CHECK(engine.volumes->visit({}, {},[&](const Str&,DWORD) {
            CHECK(++calls==1);
            drive->reset();
            std::unique_lock guard(drive->lock);
            CHECK(j.apply(record(file,5,L"replacement-one"),false));
            CHECK(j.apply(record(file,5,L"replacement-two"),false));
            drive->ready=true;
            return true;
        }));
        CHECK(calls==1 && paths().size()==2);
    }
    std::vector<Str> pages() {
        using namespace winrt::Windows::Data::Json;
        Str cursor=L"null";
        std::vector<Str> result;
        do {
            const auto text=utf8(LR"({"op":"files","query":"entry","limit":17,"cursor":)"+cursor+L"}");
            auto req=parse(text,static_cast<ToolId>(0));
            const auto response=engine.execute(req,{},[](const Request&){return std::vector<Str>{};},
                [](const Str& path,bool) {
                    CHECK(path.starts_with(LR"(\\?\Q:\)"));
                    return !path.ends_with(L"denied.exe");
                });
            auto obj=JsonObject::Parse(wide(response));
            CHECK(obj.GetNamedBoolean(L"ok"));
            for(const auto& item:obj.GetNamedArray(L"results")) {
                result.emplace_back(item.GetObject().GetNamedString(L"path"));
                CHECK(result.size()<=301);
            }
            cursor=Str(obj.GetNamedValue(L"next").Stringify());
        } while(cursor!=L"null");
        return result;
    }
    void paging() {
        for(unsigned i=0;i<300;++i) {
            CHECK(j.apply(record(i+10,5,L"d"+std::to_wstring(i),0,FILE_ATTRIBUTE_DIRECTORY),false));
            CHECK(j.apply(record(file,i+10,L"entry.dat"),false));
        }
        CHECK(j.apply(record(file,5,L"entry-denied.exe"),false));
        CHECK(j.apply(record(file,5,L".env.entry"),false));
        auto reference=pages();
        CHECK(reference.size()==300 && std::is_sorted(reference.begin(),reference.end()));
        CHECK(std::adjacent_find(reference.begin(),reference.end())==reference.end());
        j.compact();
        CHECK(reference==pages());
        CHECK(j.apply(record(file,10,L"entry.dat",USN_REASON_RENAME_OLD_NAME),true));
        CHECK(j.apply(record(file,11,L"entry.renamed",USN_REASON_RENAME_NEW_NAME),true));
        auto updated=pages();
        CHECK(updated.size()==300 && updated!=reference);
        j.compact();
        CHECK(updated==pages());
    }
    struct Script final : JournalSource {
        MemoryFixture& fixture;
        std::stop_source stop;
        unsigned attempt{},queries{},live{};
        explicit Script(MemoryFixture& f):fixture(f) {}
        void pause(std::stop_token token,std::chrono::milliseconds delay) override {
            CHECK(!token.stop_requested());
            CHECK(delay==std::min(30000ms,250ms*(1<<attempt)));
            CHECK(!fixture.drive->ready && fixture.j.nodes.empty() && fixture.j.names.size()==0);
            CHECK(fixture.engine.volumes->count()==0 && fixture.paths().empty());
            queries=0;
            CHECK(++attempt<=10);
        }
        DWORD request(DWORD code,void* in,DWORD,void* out,DWORD cap,DWORD& done) override {
            done=0;
            auto packet=[&](uint64_t cursor,const std::vector<std::byte>& data) {
                CHECK(data.size()+8<=cap);
                done=static_cast<DWORD>(data.size()+8);
                memcpy(out,&cursor,8);
                if(!data.empty()) memcpy(static_cast<std::byte*>(out)+8,data.data(),data.size());
                return DWORD{ERROR_SUCCESS};
            };
            if(code==FSCTL_QUERY_USN_JOURNAL) {
                CHECK(!fixture.drive->ready);
                if(!attempt) return ERROR_JOURNAL_NOT_ACTIVE;
                auto& info=*static_cast<USN_JOURNAL_DATA_V0*>(out);
                const bool fence=++queries==2;
                info.UsnJournalID=attempt+(fence && attempt==2?100:0);
                info.NextUsn=fence?200:100;
                if(fence && attempt==3) info.FirstUsn=101;
                done=sizeof(info);
                return ERROR_SUCCESS;
            }
            if(code==FSCTL_ENUM_USN_DATA) {
                CHECK(!fixture.drive->ready);
                auto& scan=*static_cast<MFT_ENUM_DATA_V0*>(in);
                CHECK(scan.HighUsn==100);
                if(!scan.StartFileReferenceNumber) return packet(42,record(file,5,L"before"));
                return attempt==1?ERROR_READ_FAULT:ERROR_HANDLE_EOF;
            }
            CHECK(code==FSCTL_READ_USN_JOURNAL && attempt>=4);
            auto& read=*static_cast<READ_USN_JOURNAL_DATA_V0*>(in);
            CHECK(read.UsnJournalID==attempt);
            if(!read.BytesToWaitFor) {
                CHECK(!fixture.drive->ready && read.StartUsn==100);
                if(attempt==4) return ERROR_JOURNAL_ENTRY_DELETED;
                return packet(200,record(file,5,L"after",USN_REASON_RENAME_NEW_NAME));
            }
            CHECK(fixture.drive->ready && fixture.engine.volumes->count()==1);
            if(read.StartUsn==200) {
                CHECK(fixture.j.path(file,L'Q')==LR"(\\?\Q:\after)");
                switch(attempt) {
                case 5: return ERROR_INVALID_PARAMETER;
                case 6: return ERROR_READ_FAULT;
                case 7: return ERROR_JOURNAL_DELETE_IN_PROGRESS;
                case 8: return packet(200,{});
                case 9: {
                    auto bytes=record(file,5,L"after",USN_REASON_FILE_DELETE);
                    bytes.push_back(std::byte{});
                    return packet(201,bytes);
                }
                default: CHECK(attempt==10);
                }
                return packet(201,record(file,5,L"live",USN_REASON_RENAME_NEW_NAME));
            }
            CHECK(read.StartUsn==201 && fixture.j.path(file,L'Q')==LR"(\\?\Q:\live)");
            ++live;
            stop.request_stop();
            return ERROR_OPERATION_ABORTED;
        }
    };
    void recovery() {
        CHECK(j.apply(record(file,5,L"stale"),false));
        Script script(*this);
        drive->watch(script.stop.get_token(),script);
        CHECK(script.attempt==10 && script.live==1 && !drive->ready && j.nodes.empty());
        std::atomic_bool started{};
        std::jthread waiter([&](std::stop_token stop) {
            started=true;
            started.notify_one();
            script.JournalSource::pause(stop,30s);
        });
        started.wait(false);
        waiter.request_stop();
        waiter.join();
    }
};
}
int main() try {
    CHECK(fs::exists(L"portable.flag"));
    winrt::init_apartment();
    MemoryFixture{}.recovery();
    MemoryFixture{}.names();
    MemoryFixture{}.recycle();
    MemoryFixture{}.paging();
    puts("journal recovery, cancellation, shared names and pagination PASS");
    return 0;
} catch(const Failure& error) {
    fprintf(stderr,"journal_recovery.cpp:%d %s\n",error.line,error.expression);
    return 1;
} catch(const std::exception& error) {
    fprintf(stderr,"%s\n",error.what());
    return 1;
}
