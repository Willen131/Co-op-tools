// Purpose: Journal parser regression fixtures
// Entry: records
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#pragma once
#include "../src/mft.h"
#include <winioctl.h>
#include <psapi.h>
#include <algorithm>
#include <chrono>
inline std::vector<std::byte> record(uint64_t id,uint64_t parent,View name,DWORD reason=0,DWORD attr=0) {
    USN_RECORD_V2 row{};
    row.FileReferenceNumber=id;
    row.ParentFileReferenceNumber=parent;
    row.FileNameOffset=offsetof(USN_RECORD_V2,FileName);
    row.FileNameLength=static_cast<WORD>(name.size()*2);
    row.RecordLength=(row.FileNameOffset+row.FileNameLength+7)&~7u;
    row.MajorVersion=2;
    row.Reason=reason;
    row.FileAttributes=attr;
    std::vector<std::byte> bytes(row.RecordLength);
    memcpy(bytes.data(),&row,row.FileNameOffset);
    memcpy(bytes.data()+row.FileNameOffset,name.data(),row.FileNameLength);
    return bytes;
}
inline void records() {
    Journal j;
    CHECK(j.apply(record(7,5,L"alpha",0,FILE_ATTRIBUTE_DIRECTORY),false));
    CHECK(j.apply(record(8,7,L"file.txt"),false));
    CHECK(j.path(8,L'Q')==LR"(\\?\Q:\alpha\file.txt)");
    CHECK(j.apply(record(7,5,L"alpha",USN_REASON_RENAME_OLD_NAME),true));
    CHECK(j.path(8,L'Q').empty());
    CHECK(j.apply(record(7,5,L"beta",USN_REASON_RENAME_NEW_NAME,FILE_ATTRIBUTE_DIRECTORY),true));
    CHECK(j.path(8,L'Q')==LR"(\\?\Q:\beta\file.txt)");
    CHECK(j.apply(record(8,7,L"file.txt",USN_REASON_FILE_DELETE),true));
    CHECK(j.path(8,L'Q').empty());
    auto bad=record(9,7,L"corrupt");
    bad.pop_back();
    CHECK(!j.apply(bad,false));
    bad[0]=std::byte{0};
    CHECK(!j.apply(bad,false));
    CHECK(j.apply(record(10,11,L"cycle1",0,FILE_ATTRIBUTE_DIRECTORY),true));
    CHECK(j.apply(record(11,10,L"cycle2",0,FILE_ATTRIBUTE_DIRECTORY),true));
    CHECK(j.path(11,L'Q').empty());
    SearchCancellation a,b;
    auto keep=b.next(), old=a.next();
    std::jthread worker([&]{for(int i=0;i<100000;++i) a.next();});
    worker.join();
    CHECK(old.cancelled() && !keep.cancelled());
}

inline size_t privateBytes() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),sizeof(counters)));
    return counters.PrivateUsage;
}
// Run each layout in a fresh portable test process. Compare committed private bytes after construction.
inline int measureIndex(bool baseline) {
    struct Previous { uint64_t parent; DWORD attributes; uint32_t letters; Str name; };
    std::unordered_map<uint64_t,Previous> previous;
    Journal j;
    const auto start=privateBytes();
    for(unsigned i=0;i<1000000;++i) {
        wchar_t name[64]{};
        swprintf_s(name,i==734567?L"quartzledger-%06u.txt":i%8?L"report-%06u.txt":L"项目计划-%06u.docx",i);
        if(baseline) previous.emplace(i+10,Previous{5,0,0,Str(name)});
        else CHECK(j.apply(record(i+10,5,name),false));
    }
    if(!baseline) j.compact();
    printf("%s private delta %.2f MiB\n",baseline?"previous":"pool",
           static_cast<double>(privateBytes()-start)/1048576.0);
    if(baseline) { CHECK(previous.size()==1000000); return 0; }
    CHECK(j.nodes.size()==1000000);
    using Clock=std::chrono::steady_clock;
    std::array<double,101> ms{};
    for(auto& sample:ms) {
        auto begin=Clock::now();
        const View query=L"quartzledger";
        auto required=nameMask(query);
        Journal::Batch batch;
        size_t matches{};
        for(size_t pos=0;pos<j.nodes.size();) {
            pos=j.candidates(pos,query,required,{},batch);
            for(size_t i=0;i<batch.count;++i) {
                const auto k=j.find(batch.ids[i]);
                if(j.names.get(j.nodes[k].offset).starts_with(query)) {
                    CHECK(batch.ids[i]==734577);
                    ++matches;
                }
            }
        }
        CHECK(matches==1);
        sample=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
    }
    std::sort(ms.begin(),ms.end());
    printf("million selective scan 101 runs p50 %.3f ms p99 %.3f ms\n",ms[50],ms[99]);
    return 0;
}
inline void indexDeltas() {
    Journal j;
    for(unsigned i=0;i<1031;++i) CHECK(j.apply(record(i+10,5,L"文档.txt"),false));
    CHECK(j.apply(record(99,5,L"文档.txt",USN_REASON_FILE_DELETE),true));
    CHECK(j.apply(record(9000,5,L"other.txt",USN_REASON_FILE_CREATE),true));
    CHECK(j.apply(record(9000,5,L"Report.txt",USN_REASON_RENAME_NEW_NAME),true));
    j.compact();
    CHECK(j.nodes.size()==1031 && j.find(99)==Journal::none);
    CHECK(j.path(9000,L'Q')==LR"(\\?\Q:\Report.txt)");
    for(View q:{L"wendang",L"wd",L"txt",L"REPORT"}) {
        Journal::Batch batch;
        size_t total{};
        for(size_t pos=0;pos<j.nodes.size();) {
            pos=j.candidates(pos,q,nameMask(q),{},batch);
            for(size_t i=0;i<batch.count;++i)
                if(q==L"txt" || ((q==L"REPORT")==(batch.ids[i]==9000))) ++total;
        }
        CHECK(total==(q==L"txt"?1031u:q==L"REPORT"?1u:1030u));
    }
}

// Long and short shared spans, full-width FRNs and parent-only changes.
// The sorted group's first live record is removed before checking its peers.
inline void compactRecords() {
    Journal j;
    constexpr uint64_t left=0x8001000000000007ULL,right=0xfffe000000000007ULL;
    constexpr uint64_t base=0xfedcba9876543000ULL;
    CHECK(j.apply(record(left,5,L"left",0,FILE_ATTRIBUTE_DIRECTORY),false));
    CHECK(j.apply(record(right,5,L"right",0,FILE_ATTRIBUTE_DIRECTORY),false));
    std::vector<Str> names{Str(255,L'A'),Str(255,L'A'),Str(254,L'A')+L"中",
        Str(15,L'A')+L"b"+Str(15,L'A'),L"café",L"目录-😀.txt",L"目录-😃.txt",L"é"};
    for(unsigned i=0;i<160;++i)
        names.push_back(L"项目😀"+Str(i,L'乙')+std::to_wstring(i)+L".资料");
    for(size_t i=0;i<names.size();++i)
        CHECK(j.apply(record(base+i,left,names[i]),false));
    CHECK(!j.apply(record(100,left,Str(256,L'A')),false));
    auto verify=[&] {
        for(size_t i=1;i<names.size();++i)
            CHECK(j.path(base+i,L'Z')==LR"(\\?\Z:\left\)"+names[i]);
    };
    j.compact();
    verify();
    CHECK(j.apply(record(base,left,names[0],USN_REASON_FILE_DELETE),true));
    CHECK(j.apply(record(UINT64_MAX,right,L"重用",USN_REASON_FILE_CREATE),true));
    CHECK(j.find(base)==Journal::none);
    CHECK(j.path(UINT64_MAX,L'Z')==LR"(\\?\Z:\right\重用)");
    verify();
    j.compact();
    verify();
    CHECK(j.apply(record(UINT64_MAX,left,L"重用",USN_REASON_RENAME_NEW_NAME),true));
    CHECK(j.apply(record(UINT64_MAX,right,L"重用",USN_REASON_RENAME_OLD_NAME),true));
    CHECK(j.path(UINT64_MAX,L'Z')==LR"(\\?\Z:\left\重用)");
    // Exercise repeated automatic compaction with discarded records and
    // verify that the surviving rows still resolve through the same parents.
    for(unsigned i=0;i<1200;++i)
        CHECK(j.apply(record(UINT64_MAX,left,Str(255,i%2?L'猫':L'狗'),USN_REASON_RENAME_NEW_NAME),true));
    CHECK(j.path(UINT64_MAX,L'Z')==LR"(\\?\Z:\left\)"+Str(255,L'猫'));
    verify();
}
