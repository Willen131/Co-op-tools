// Purpose: Compare scoped disk searches and verify optimized journal pages by full sorting
// Entry: coop_search_bench --real / --diff
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: one portable fixture owns only the files it created
// License: GPL-3.0
#pragma once
#include "../src/SearchExpression.h"
#include "../src/SearchPathPrefixCoalescer.h"
#include "../src/PinyinEngine.h"
#include <random>
#include <future>

namespace {
struct PortableFiles {
    fs::path dir=fs::current_path()/(L"bench-files-"+std::to_wstring(GetCurrentProcessId()));
    std::vector<Str> paths;
    PortableFiles() {
        CHECK(dir.root_name().native().size()==2);
        CHECK(fs::create_directory(dir)); // Never reuse or remove a pre-existing directory.
    }
    void add(const Str& name) {
        auto path=extended((dir/name).native());
        CHECK(!path.empty());
        UniqueHandle file(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
        CHECK(file.get()!=INVALID_HANDLE_VALUE && file.get()!=nullptr);
        paths.push_back(std::move(path));
    }
    ~PortableFiles() {
        for(const auto& path:paths) DeleteFileW(path.c_str());
        RemoveDirectoryW(dir.c_str());
    }
};

static void realFiles() {
    PortableFiles files;
    files.add(L"portable.flag");
    const auto root=extended(files.dir.native());
    CHECK(!root.empty() && accessible(root));
    Engine scoped;
    SearchCancellation cancel;
    MemoryFixture indexed;
    auto& journal=indexed.drive->journal;
    indexed.drive->letter=root.at(4);
    uint64_t parent=5;
    uint64_t id=10;
    for(const auto& part:files.dir.relative_path()) {
        CHECK(journal.apply(record(id,parent,part.native(),0,FILE_ATTRIBUTE_DIRECTORY),false));
        parent=id++;
    }
    CHECK(journal.path(parent,indexed.drive->letter)==root);
    for(unsigned i=0;i<128;++i) {
        const Str name=L"benchitem"+std::to_wstring(1000+i)+L"-资料.txt";
        files.add(name);
        CHECK(journal.apply(record(id,parent,name),false));
        CHECK(journal.path(id++,indexed.drive->letter)==files.paths.back());
        CHECK(accessible(files.paths.back()));
    }
    // A stale entry would sort first. Only real access checks can reject it.
    CHECK(journal.apply(record(id,parent,L"benchitem0000.txt"),false));
    const auto missing=journal.path(id,indexed.drive->letter);
    CHECK(missing==root+L"\\benchitem0000.txt" && !accessible(missing));
    journal.compact();

    puts("REAL FILES: 128 known files, files limit=50, first call + 5 warmup + 101 samples, informational ms.");
    puts("Engine::run = explicit UserIndex root (root accessible). Engine::execute = synthetic journal + real per-hit accessible incl. stale row.");
    puts("Prepared Request through JSON reply, no parse, setup, IPC, service or real volume scan.");
    auto measureFiles=[&](const wchar_t* term,unsigned first,unsigned count,bool more,bool useJournal) {
        Request request;
        request.op=L"files";
        request.query=term;
        request.external=true;
        if(!useJournal) request.root=root; // Never allow roots() to select known folders.
        std::array<double,101> ms{};
        double firstMs{};
        std::string baseline;
        for(int i=-6;i<101;++i) {
            const auto token=cancel.next();
            const auto start=Clock::now();
            auto reply=useJournal?indexed.journalOnly(request,token,accessible):scoped.run(request,token);
            const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
            if(i>=0) ms[i]=elapsed;
            if(i!=-6) { CHECK(reply==baseline); continue; }
            firstMs=elapsed;
            baseline=reply;
            const auto obj=JsonObject::Parse(wide(reply));
            CHECK(obj.GetNamedBoolean(L"ok") && obj.GetNamedNumber(L"mftVolumes")==int(useJournal));
            auto rows=obj.GetNamedArray(L"results");
            CHECK(rows.Size()==count);
            for(unsigned k=0;k<count;++k) {
                auto row=rows.GetObjectAt(k);
                CHECK(View(row.GetNamedString(L"path"))==files.paths.at(1+first+k));
                CHECK(row.GetNamedString(L"kind")==L"file");
            }
            CHECK((obj.GetNamedValue(L"next").ValueType()==JsonValueType::Object)==more);
            if(more) CHECK(View(obj.GetNamedObject(L"next").GetNamedString(L"path"))==files.paths.at(first+count));
        }
        std::sort(ms.begin(),ms.end());
        printf("%-16s %-14ls hits=%u first=%.4f p50=%.4f p95=%.4f p99=%.4f\n",
               useJournal?"Engine::execute":"Engine::run",term,count,firstMs,ms[50],ms[95],ms[99]);
    };
    for(bool indexedPass:{false,true}) {
        measureFiles(L"benchitem",0,50,true,indexedPass);
        measureFiles(L"benchitem1097",97,1,false,indexedPass);
        measureFiles(L"benchitem0000",0,0,false,indexedPass);
    }
}

constexpr unsigned seed=0x519A73u;
struct Differential {
    struct Item {
        uint64_t id,parent;
        Str name,path;
        bool directory;
    };
    MemoryFixture fixture;
    Journal& journal=fixture.drive->journal;
    std::vector<Item> items;
    std::mt19937 random{seed};
    size_t pages{};

    void add(uint64_t parent,const Str& prefix,Str name,bool directory=false) {
        const auto id=10000+items.size();
        CHECK(journal.apply(record(id,parent,name,0,directory?FILE_ATTRIBUTE_DIRECTORY:0),false));
        items.push_back({id,parent,name,prefix+name,directory});
    }
    void build() {
        const Str root=LR"(\\?\Q:\)";
        Str deep=root;
        uint64_t parent=5;
        for(unsigned i=0;i<36;++i) {
            add(parent,deep,L"层级😀-000"+std::to_wstring(i),true);
            parent=items.back().id;
            deep=items.back().path+L"\\";
        }
        CHECK(deep.size()>260);
        add(parent,deep,L"deepmarker-项目😀.txt");
        for(unsigned i=0;i<320;++i) {
            add(5,root,L"d"+std::to_wstring(999-i),true);
            const auto dir=items.back();
            add(dir.id,dir.path+L"\\",L"same.txt");
            if(i<2) add(dir.id,dir.path+L"\\",L"app.exe");
        }
        // Contiguous matching blocks remain after the heap fills. A later
        // application prefix must beat the earlier plain files by one rank.
        for(unsigned i=0;i<640;++i) add(5,root,L"rep"+std::to_wstring(1000+i)+L".txt");
        add(5,root,L"repz.lnk");
        add(5,root,L"app-1.exe");
        constexpr View labels[]={L"项目计划",L"文档",L"计划",L"piñata",L"Report",L"Xrep",L"X项目",
                                 L"résumé",L"资料😀",L"XiangMu",L"日志",L"数据",L"alpha",L"ZETA"};
        constexpr View suffix[]={L".exe",L".txt",L".url",L".docx",L".appref-ms",L".log"};
        while(items.size()<2304) {
            const auto a=random()%std::size(labels),b=random()%std::size(suffix);
            const auto name=Str(labels[a])+std::to_wstring(items.size())+Str(suffix[b]);
            if(random()%7==0) add(parent,deep,name);
            else add(5,root,name);
        }
        add(5,root,L"Ａtailmarker.txt"); // lexical maximum, the only row in block 19
        journal.compact();
        CHECK(journal.nodes.at(journal.find(items.back().id)).sortedSlot==2304);
    }

    // Model paths come from construction, never from Journal. Share the
    // expression semantics only: no masks, block bounds, heap or cursor skip.
    Results fullSort(const Str& query) const {
        auto plan=SearchExpression::buildContentPlan(query,false);
        const auto& expr=plan.fileFilterExpr;
        Results all;
        for(const auto& item:items) {
            const auto& name=item.name;
            const auto norm=coop::search_omni::detail::toLowerWide(name);
            Str initials,full;
            std::string ai,af;
            if(std::any_of(name.begin(),name.end(),[](wchar_t c){return c>127;}))
                PinyinEngine::BuildNormalizedPinyin(name,ai,af,initials,full);
            FileRecord row{item.id,item.parent,name,norm,initials,full,item.directory,
                           item.directory?FILE_ATTRIBUTE_DIRECTORY:0u};
            if(!expr.matches(row,L'Q',item.path)) continue;
            const bool app=!item.directory && (name.ends_with(L".exe") || name.ends_with(L".url") ||
                            name.ends_with(L".lnk") || name.ends_with(L".appref-ms"));
            all.emplace_back(item.path,name,item.directory?L"folder":app?L"app":L"file");
            all.back().rank=expr.calculateRank(row)-int(app);
        }
        std::sort(all.begin(),all.end(),earlier);
        return all;
    }
    Str verify(const std::string& reply,const Results& all,size_t start,size_t limit) {
        ++pages;
        const auto obj=JsonObject::Parse(wide(reply));
        CHECK(obj.GetNamedBoolean(L"ok") && obj.GetNamedNumber(L"mftVolumes")==1);
        const auto rows=obj.GetNamedArray(L"results");
        const auto count=std::min(all.size()-start,limit);
        CHECK(rows.Size()==count);
        auto same=[](const JsonObject& row,const Hit& expected) {
            CHECK(View(row.GetNamedString(L"name"))==expected.name);
            CHECK(View(row.GetNamedString(L"path"))==expected.path);
            CHECK(View(row.GetNamedString(L"kind"))==expected.kind);
        };
        for(unsigned k=0;k<count;++k) same(rows.GetObjectAt(k),all[start+k]);
        auto next=obj.GetNamedValue(L"next");
        if(start+count==all.size()) CHECK(next.ValueType()==JsonValueType::Null);
        else {
            auto anchor=next.GetObject();
            const auto& last=all[start+count-1];
            same(anchor,last);
            CHECK(anchor.GetNamedNumber(L"rank")==last.rank);
        }
        return Str(next.Stringify());
    }
    Str page(const Str& query,const Results& all,size_t start,size_t limit,const Str& cursor=L"null") {
        const auto request=utf8(LR"({"op":"files","query":")"+query+LR"(","limit":)"+
                                std::to_wstring(limit)+LR"(,"cursor":)"+cursor+L"}");
        try {
            return verify(fixture.run(request,fixture.cancel.next()),all,start,limit);
        } catch(...) {
            fprintf(stderr,"diff seed=%u request=%s start=%zu\n",seed,request.c_str(),start);
            throw;
        }
    }
    void compare(const Str& query,size_t limit,unsigned maxPages) {
        const auto all=fullSort(query);
        Str cursor=L"null";
        for(unsigned i=0;i<maxPages;++i) {
            cursor=page(query,all,i*limit,limit,cursor);
            if(cursor==L"null") return;
        }
    }
    void pruning() {
        auto all=fullSort(L"rep");
        CHECK(all.size()>640 && all[0].rank==0);
        Results heap(all.begin(),all.begin()+51);
        std::make_heap(heap.begin(),heap.end(),earlier);
        auto emitted=[&](size_t capacity) {
            Journal::Cursor cursor;
            Journal::Batch batch;
            size_t n{};
            while(journal.rankedCandidates(cursor,L"rep",nameMask(L"rep"),{},batch,{heap,capacity}))
                n+=batch.count;
            return n;
        };
        const auto bounded=emitted(heap.size()),open=emitted(heap.size()+1);
        CHECK(open>=all.size() && bounded<open);
        printf("rankedCandidates rep: full heap=%zu spare capacity=%zu\n",bounded,open);
        compare(L"rep",50,20);
    }
    void deltas() {
        auto all=fullSort(L"same");
        CHECK(all.size()==320);
        const auto anchor=page(L"same",all,0,17);
        auto it=std::find_if(items.begin(),items.end(),[&](const Item& item){return item.path==all[16].path;});
        CHECK(it!=items.end());
        CHECK(journal.apply(record(it->id,it->parent,it->name,USN_REASON_FILE_DELETE),true));
        items.erase(it);
        all=fullSort(L"same");
        CHECK(all.size()==319);
        page(L"same",all,16,17,anchor); // lower bound of the removed key
        for(unsigned i=0;i<64;++i) {
            auto& item=items[1400+random()%800];
            const Str name=(i%2?L"rep":L"项目")+std::to_wstring(i)+L".url";
            CHECK(journal.apply(record(item.id,item.parent,item.name,USN_REASON_RENAME_OLD_NAME),true));
            CHECK(journal.apply(record(item.id,5,name,USN_REASON_RENAME_NEW_NAME),true));
            item.parent=5;
            item.name=name;
            item.path=LR"(\\?\Q:\)"+name;
        }
        for(bool compact:{false,true}) {
            if(compact) journal.compact();
            for(auto term:{L"rep",L"xm",L"项目",L"same",L"tailmarker",L"url"}) compare(term,31,3);
        }
    }

    void concurrentChange() {
        // Rename a non-hit into the already scanned range during the first
        // access check. No previous hit becomes stale, so the final full sort
        // is unambiguous even though the search straddles a compaction.
        auto& item=items.back();
        const Str name=L"Rep000.exe";
        const auto bytes=record(item.id,5,name,USN_REASON_RENAME_NEW_NAME);
        static thread_local std::function<void()> change;
        change=[&] {
            auto writer=std::async(std::launch::async,[&] {
                std::unique_lock guard(fixture.drive->lock);
                CHECK(journal.apply(bytes,true));
                journal.compact();
            });
            writer.get();
        };
        Request r;
        r.op=L"files";
        r.query=L"rep";
        r.external=true;
        auto reply=fixture.journalOnly(r,fixture.cancel.next(),[](const Str& p,bool) {
            CHECK(p.starts_with(LR"(\\?\Q:\)"));
            if(change) { auto once=std::exchange(change,{}); once(); }
            return true;
        });
        CHECK(!change);
        item.name=name;
        item.path=LR"(\\?\Q:\)"+name;
        const auto all=fullSort(r.query);
        CHECK(all.front().name==name);
        verify(reply,all,0,r.limit);
    }
    void run() {
        build();
        CHECK(fullSort(L"deepmarker").size()==1 && fullSort(L"tailmarker").size()==1);
        const auto apps=fullSort(L"app.exe");
        CHECK(apps.size()==2 && apps.front().rank==-1);
        compare(L"app.exe",1,2);
        compare(L"same",16,20); // terminal full page with no next key
        pruning();
        for(auto term:{L"app-1",L"deepmarker",L"tailmarker",L"文档",L"xmjh",L"xiangmu",L"项目",
                       L"piñata",L"资料😀",L"rep",L"txt",L"exe",L"port",L"rep ext:txt"})
            compare(term,1+random()%50,3);
        for(unsigned i=0;i<64;++i) {
            const auto& name=items[1400+random()%800].name;
            const auto pos=random()%name.size();
            auto term=name.substr(pos,1+random()%6);
            // Keep random substrings well-formed UTF-16.
            if(IS_LOW_SURROGATE(term.front()) || IS_HIGH_SURROGATE(term.back())) term=name;
            compare(term,1+random()%200,2);
        }
        deltas();
        concurrentChange();
        printf("independent full sort seed=%u pages=%zu PASS\n",seed,pages);
    }
};

static void differential() {
    Differential test;
    test.run();
}
}
