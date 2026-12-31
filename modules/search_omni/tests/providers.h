// Purpose: Sandbox fixtures for full text and offline favicon queries
// Entry: providers
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#pragma once
#include <winsqlite/winsqlite3.h>
#include <wincrypt.h>
#include "../src/launcher_selection.h"

inline bool sameLauncherHit(const Hit& a,const Hit& b) {
    return std::tie(a.rank,a.name,a.path,a.kind,a.validate,a.icon,a.snippet,a.line,a.matchOffset,a.matchLen)==
           std::tie(b.rank,b.name,b.path,b.kind,b.validate,b.icon,b.snippet,b.line,b.matchOffset,b.matchLen);
}

inline Results launcherOracle(Results hits,size_t capacity,const Hit* after) {
    std::erase_if(hits,[&](const Hit& h){return after && !earlier(*after,h);});
    std::sort(hits.begin(),hits.end(),earlier);
    if(hits.size()>capacity) hits.erase(hits.begin()+static_cast<ptrdiff_t>(capacity),hits.end());
    return hits;
}

inline void launcherSelectionTests() {
    using namespace launcher_detail;
    CHECK(appRank(L"alpha",L"Alpha.EXE",4)==0);
    CHECK(appRank(L"alp",L"Alpha.EXE",4)==4);
    CHECK(appRank(L"pha",L"Alpha.EXE",4)==8);
    CHECK(appRank(L".exe",L"Alpha.EXE",4)==8);
    CHECK(!appRank(L"beta",L"Alpha.EXE",4));
    CHECK(appRank(L"",L"Alpha.EXE",4)==4);
    CHECK(appRank(L"\u4e2d\u6587",L"\u4e2d\u6587.EXE",1)==-3);
    CHECK(appRank(L"zw",L"\u4e2d\u6587",1)==5);
    CHECK(appRank(L"zhongwen",L"\u4e2d\u6587",1)==5);
    CHECK(appRank(L"coopzwtool",L"Coop\u4e2d\u6587Tool",1)==5);
    CHECK(appRank(L"coopzhongwentool",L"Coop\u4e2d\u6587Tool",1)==5);
    CHECK(appRank(L"p\u4e2d",L"Coop\u4e2d\u6587Tool",1)==5);
    CHECK(!appRank(L"unrelated",L"Coop\u4e2d\u6587Tool",1));
    Str ascii;
    for(wchar_t c=1;c<=0x7f;++c) ascii.push_back(c);
    CHECK(lower(ascii)==PinyinEngine::GetInitials(ascii));
    CHECK(lower(ascii)==PinyinEngine::GetFullPinyin(ascii));

    Results candidates{
        {L"cmd://same",L"Same",L"command"},
        {L"shell:AppsFolder\\same1",L"Same",L"app"},
        {L"shell:AppsFolder\\same0",L"Same",L"app"},
        {L"shell:AppsFolder\\same1",L"Same",L"file"},
        {L"shell:AppsFolder\\other",L"Alpha",L"app"},
        {L"https://example.invalid/",L"Zeta",L"bookmark"}
    };
    candidates[1].validate=true;
    candidates[1].icon=L"icon";
    candidates[4].rank=2;
    candidates[5].rank=-4;
    const auto ordered=launcherOracle(candidates,candidates.size(),nullptr);
    const Hit between{L"shell:AppsFolder\\same05",L"Same",L"app"};
    const Hit before{L"",L"",L""};
    for(const Hit* after:{static_cast<const Hit*>(nullptr),&between,&before,&ordered[2],&ordered[3],&ordered[4],&ordered.back()}) {
        for(size_t limit=0;limit<=candidates.size()+1;++limit) {
            auto actual=candidates;
            selectPage(actual,limit+1,after);
            std::sort(actual.begin(),actual.end(),earlier);
            const auto expected=launcherOracle(candidates,limit+1,after);
            CHECK(std::equal(actual.begin(),actual.end(),expected.begin(),expected.end(),sameLauncherHit));
        }
    }
    Results empty;
    selectPage(empty,1,nullptr);
    CHECK(empty.empty());
    selectPage(candidates,0,nullptr);
    CHECK(candidates.empty());

    fs::create_directories("data/launcher-browser");
    std::ofstream("data/launcher-browser/Bookmarks")<<R"json({"roots":{"bar":{"children":[
        {"name":"Scout","url":"https://scout.invalid/a"},
        {"name":"Scout","url":"https://scout.invalid/a"},
        {"name":"Scout","url":"https://scout.invalid/A"},
        {"name":"Scout reference","url":"https://scout.invalid/a"}
    ]}}})json";
    const auto profile=extended(fs::absolute("data/launcher-browser").native());
    Results seeds{
        {L"shell:AppsFolder\\scout",L"Scout",L"app"},
        {L"cmd://scout",L"Scout",L"command"},
        {L"shell:AppsFolder\\scout2",L"Scout local",L"app"}
    };
    seeds[0].rank=-4;
    seeds[2].rank=2;
    auto all=seeds;
    all.emplace_back(L"https://scout.invalid/a",L"Scout",L"bookmark").rank=0;
    all.emplace_back(L"https://scout.invalid/A",L"Scout",L"bookmark").rank=0;
    all.emplace_back(L"https://scout.invalid/a",L"Scout reference",L"bookmark").rank=2;
    std::sort(all.begin(),all.end(),earlier);
    for(size_t limit:{1u,2u,3u,8u}) {
        std::optional<Hit> cursor;
        size_t offset=0;
        do {
            Results page=seeds;
            const auto* after=cursor?&*cursor:nullptr;
            selectPage(page,limit+1,after);
            bookmarks(profile,L"scout",page,limit+1,{},false,after);
            std::sort(page.begin(),page.end(),earlier);
            const auto count=std::min(limit+1,all.size()-offset);
            CHECK(page.size()==count);
            CHECK(std::equal(page.begin(),page.end(),all.begin()+static_cast<ptrdiff_t>(offset),sameLauncherHit));
            if(page.empty()) break;
            const auto emitted=std::min(limit,page.size());
            offset+=emitted;
            cursor=page[emitted-1];
            if(page.size()<=limit) break;
        } while(offset<all.size());
        CHECK(offset==all.size());
    }
    bookmarks(profile,L"scout",empty,0,{},false);
    CHECK(empty.empty());

    fs::create_directories("data/launcher-browser-dedup");
    std::ofstream("data/launcher-browser-dedup/Bookmarks")<<R"json({"roots":{"bar":{"children":[
        {"name":"Scout","url":"https://scout.invalid/a"},
        {"name":"sCOUT","url":"HTTPS://SCOUT.INVALID/a"},
        {"name":"Scout","url":"https://scout.invalid/A"}
    ]}}})json";
    Results dedup;
    bookmarks(extended(fs::absolute("data/launcher-browser-dedup").native()),L"scout",dedup,8,{},false);
    CHECK(dedup.size()==2);
    CHECK(std::any_of(dedup.begin(),dedup.end(),[](const Hit& h){return h.path==L"https://scout.invalid/a" && h.name==L"Scout";}));
    CHECK(std::any_of(dedup.begin(),dedup.end(),[](const Hit& h){return h.path==L"https://scout.invalid/A" && h.name==L"Scout";}));
}

// Count actual work rather than wall-clock time, with unchanged ranking/output.
inline void launcherSelectionWorkTests() {
    using namespace launcher_detail;
    size_t foldCalls{},pinyinCalls{};
    auto fold=[&](View v){++foldCalls; return lower(v);};
    auto initials=[&](View v){++pinyinCalls; return PinyinEngine::GetInitials(v);};
    auto full=[&](View v){++pinyinCalls; return PinyinEngine::GetFullPinyin(v);};
    CHECK(!appRank(L"missing",L"SomeAsciiApplication.EXE",0,fold,initials,full));
    const size_t missPinyin=pinyinCalls,missFolds=foldCalls;
    foldCalls=pinyinCalls=0;
    CHECK(appRank(L"someasciiapplication",L"SomeAsciiApplication.EXE",0,fold,initials,full)==-4);
    const size_t hitFolds=foldCalls,hitPinyin=pinyinCalls;
    Results selected;
    for(unsigned i=0;i<4096;++i) {
        const unsigned j=(i*4051)%4096;
        selected.emplace_back(L"shell:AppsFolder\\"+std::to_wstring(j),
            L"Candidate "+std::to_wstring(j%23),L"app").rank=static_cast<int>(j%17);
    }
    auto sorted=selected;
    size_t selectComparisons{},sortComparisons{};
    selectPage(selected,5,nullptr,[&](const Hit& a,const Hit& b){++selectComparisons; return earlier(a,b);});
    std::sort(sorted.begin(),sorted.end(),[&](const Hit& a,const Hit& b){++sortComparisons; return earlier(a,b);});
    std::sort(selected.begin(),selected.end(),earlier);
    CHECK(selected.size()==5);
    CHECK(std::equal(selected.begin(),selected.end(),sorted.begin(),sameLauncherHit));
    size_t withinComparisons{};
    selectPage(selected,selected.size(),nullptr,[&](const Hit& a,const Hit& b){++withinComparisons; return earlier(a,b);});
    CHECK(withinComparisons==0);
    fprintf(stderr,"launcher work: miss pinyin=%zu fold=%zu; hit pinyin=%zu fold=%zu; select=%zu sort=%zu\n",
        missPinyin,missFolds,hitPinyin,hitFolds,selectComparisons,sortComparisons);
    CHECK(missPinyin==0 && missFolds==1 && hitPinyin==0 && hitFolds==1 && selectComparisons<sortComparisons);
}


// A real cursor round trip must deduplicate a bookmark across pages, not only within a heap.
inline void launcherBookmarkPaginationTests() {
    const std::string canonical=R"({"name":"Scout","url":"https://scout.invalid/a"})";
    const std::string variant=R"({"name":"sCOUT","url":"HTTPS://SCOUT.INVALID/a"})";
    const std::string other=R"({"name":"Scout","url":"https://scout.invalid/b"})";
    auto makeProfile=[](const char* name,std::initializer_list<std::string> rows) {
        const auto dir=fs::path("data")/name;
        fs::create_directories(dir);
        std::ofstream out(dir/"Bookmarks");
        out<<R"({"roots":{"bar":{"children":[)";
        bool comma=false;
        for(const auto& row:rows) {
            if(comma) out<<',';
            out<<row;
            comma=true;
        }
        out<<R"(]}}})";
        out.close();
        return fs::path(extended(fs::absolute(dir).native()));
    };
    const auto forward=makeProfile("launcher-page-forward",{canonical,variant,other});
    const auto reverse=makeProfile("launcher-page-reverse",{other,variant,canonical});
    const auto first=makeProfile("launcher-page-first",{canonical,other});
    const auto second=makeProfile("launcher-page-second",{variant});
    // The representative's favicon must follow the selected raw URL and source.
    auto favicon=[](const char* dbPath,const char* url,const char* hex) {
        sqlite3* db{};
        CHECK(sqlite3_open(dbPath,&db)==SQLITE_OK);
        const std::string sql="DROP TABLE IF EXISTS icon_mapping;DROP TABLE IF EXISTS favicon_bitmaps;"
            "CREATE TABLE icon_mapping(page_url TEXT,icon_id INT);"
            "CREATE TABLE favicon_bitmaps(icon_id INT,width INT,image_data BLOB);"
            "INSERT INTO icon_mapping VALUES('"+std::string(url)+"',7);"
            "INSERT INTO favicon_bitmaps VALUES(7,1,x'"+hex+"');";
        CHECK(sqlite3_exec(db,sql.c_str(),nullptr,nullptr,nullptr)==SQLITE_OK);
        CHECK(sqlite3_close(db)==SQLITE_OK);
    };
    favicon("data/launcher-page-first/Favicons","https://scout.invalid/a",
        "89504E470D0A1A0A0000000D4948445200000001000000010804000000B51C0C02");
    favicon("data/launcher-page-second/Favicons","HTTPS://SCOUT.INVALID/a",
        "89504E470D0A1A0A0000000D4948445200000001000000010804000000B51C0C03");
    for(const auto& profiles:{std::vector<fs::path>{forward},std::vector<fs::path>{reverse},
                             std::vector<fs::path>{first,second},std::vector<fs::path>{second,first}}) {
        for(size_t limit:{1u,2u}) {
            Results emitted;
            std::optional<Hit> cursor;
            for(unsigned pageNumber=0;pageNumber<5;++pageNumber) {
                Results page;
                for(const auto& profile:profiles)
                    bookmarks(profile,L"scout",page,limit+1,{},false,cursor?&*cursor:nullptr);
                std::sort(page.begin(),page.end(),earlier);
                CHECK(page.size()<=limit+1);
                const auto count=std::min(limit,page.size());
                emitted.insert(emitted.end(),page.begin(),page.begin()+static_cast<ptrdiff_t>(count));
                if(page.size()<=limit) break;
                const auto& last=page[count-1];
                const auto json=LR"({"query":"scout","cursor":{"rank":)"+std::to_wstring(last.rank)+
                    LR"(,"name":")"+last.name+LR"(","path":")"+last.path+LR"(","kind":"bookmark"}})";
                const auto request=parse(utf8(json),ToolId::Launcher);
                cursor=request.cursor;
            }
            fprintf(stderr,"bookmark page: profiles=%zu limit=%zu rows=%zu\n",profiles.size(),limit,emitted.size());
            for(const auto& h:emitted) fprintf(stderr,"  %s\n",utf8(h.path).c_str());
            CHECK(emitted.size()==2);
            CHECK(emitted[0].name==L"Scout" && emitted[0].path==L"https://scout.invalid/a");
            CHECK(emitted[1].name==L"Scout" && emitted[1].path==L"https://scout.invalid/b");
            if(profiles.size()==2)
                CHECK(emitted[0].icon.starts_with(L"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwC"));
        }
    }
    // One total ordering must be consistent even when a bookmark and another kind interleave.
    const Hit a{L"https://scout.invalid/a",L"Scout",L"bookmark"};
    const Hit b{L"HTTPS://SCOUT.INVALID/a",L"sCOUT",L"bookmark"};
    const Hit app{L"shell:AppsFolder\\scout",L"SCout",L"app"};
    CHECK(!earlier(a,b) && !earlier(b,a));
    CHECK(earlier(a,app)==earlier(b,app) && earlier(app,a)==earlier(app,b));
    const Hit distinctPath{L"https://scout.invalid/A",L"Scout",L"bookmark"};
    const Hit query{L"https://scout.invalid/a?value=X",L"Scout",L"bookmark"};
    const Hit queryCase{L"https://scout.invalid/a?value=x",L"Scout",L"bookmark"};
    const Hit fragment{L"https://scout.invalid/a#X",L"Scout",L"bookmark"};
    const Hit fragmentCase{L"https://scout.invalid/a#x",L"Scout",L"bookmark"};
    CHECK(earlier(a,distinctPath)!=earlier(distinctPath,a));
    CHECK(earlier(query,queryCase)!=earlier(queryCase,query));
    CHECK(earlier(fragment,fragmentCase)!=earlier(fragmentCase,fragment));
}

// Isolated paths model stale App Paths records, a readable registry app and a shell-only app.
inline void launcherStaleAppTests() {
    const auto dir=fs::path("data/launcher-stale");
    fs::create_directories(dir/"directory.exe");
    std::ofstream(dir/"valid-a.exe")<<"fixture";
    std::ofstream(dir/"valid-b.exe")<<"fixture";
    auto path=[&](const char* leaf){return extended(fs::absolute(dir/leaf).native());};
    Results candidates{
        {path("missing.exe"),L"Scout",L"app"},
        {path("directory.exe"),L"Scout",L"app"},
        {L"shell:AppsFolder\\scout",L"Scout",L"app"},
        {path("valid-a.exe"),L"Scout",L"app"},
        {path("valid-b.exe"),L"Scout",L"app"}
    };
    for(size_t i=0;i<candidates.size();++i) {
        candidates[i].rank=static_cast<int>(i)-8;
        candidates[i].validate=i!=2;
    }
    auto readable=[](const Hit& h){return accessible(h.path,false) && readableResult(h.path,false);};
    CHECK(!readable(candidates[0]) && !readable(candidates[1]));
    CHECK(readable(candidates[3]) && readable(candidates[4]));
    size_t checks{};
    auto verify=[&](const Hit& h) {
        CHECK(h.validate && h.kind==L"app");
        ++checks;
        return readable(h);
    };
    auto selected=candidates;
    launcher_detail::selectVerifiedPage(selected,2,nullptr,{},verify);
    // The existing final Engine check must remain authoritative.
    std::erase_if(selected,[&](const Hit& h){return h.validate && !readable(h);});
    std::sort(selected.begin(),selected.end(),earlier);
    fprintf(stderr,"stale app page: readable rows=%zu checks=%zu\n",selected.size(),checks);
    CHECK(selected.size()==2);
    CHECK(sameLauncherHit(selected[0],candidates[2]) && sameLauncherHit(selected[1],candidates[3]));
    CHECK(checks==3);

    // A valid first page must not probe a stale tail; shell rows never hit the file APIs.
    auto validFirst=candidates;
    validFirst[0].rank=4;
    validFirst[1].rank=5;
    checks=0;
    launcher_detail::selectVerifiedPage(validFirst,2,nullptr,{},verify);
    std::sort(validFirst.begin(),validFirst.end(),earlier);
    CHECK(validFirst.size()==2 && checks==1);
    CHECK(sameLauncherHit(validFirst[0],candidates[2]) && sameLauncherHit(validFirst[1],candidates[3]));

    // Cursor filtering must happen before verification/refill, and the tail remains ordered by earlier().
    auto after=candidates;
    checks=0;
    launcher_detail::selectVerifiedPage(after,2,&candidates[2],{},verify);
    std::sort(after.begin(),after.end(),earlier);
    CHECK(after.size()==2 && checks==2);
    CHECK(sameLauncherHit(after[0],candidates[3]) && sameLauncherHit(after[1],candidates[4]));

    Results none{candidates[0],candidates[1]};
    checks=0;
    launcher_detail::selectVerifiedPage(none,1,nullptr,{},verify);
    CHECK(none.empty() && checks==2);
    auto zero=candidates;
    checks=0;
    launcher_detail::selectVerifiedPage(zero,0,nullptr,{},verify);
    CHECK(zero.empty() && checks==0);
}

inline void providers(Engine& e,Request r) {
    launcherSelectionTests();
    launcherSelectionWorkTests();
    launcherBookmarkPaginationTests();
    launcherStaleAppTests();
    constexpr char encoded[]=
#include "document.inc"
    ;
    BYTE bytes[2048]{};
    DWORD size=sizeof(bytes);
    CHECK(CryptStringToBinaryA(encoded,0,CRYPT_STRING_BASE64,bytes,&size,nullptr,nullptr));
    std::ofstream("data/docs/valid.docx",std::ios::binary).write(reinterpret_cast<const char*>(bytes),size);
    std::ofstream("data/docs/bad.docx")<<"PK\x03\x04sandboxtoken";
    {
        // Zip bomb header claiming >64 MiB uncompressed size in Central Directory must be rejected.
        std::string bomb("PK\x03\x04",4);
        bomb.append(26,'\0');
        const uint32_t cdOff=static_cast<uint32_t>(bomb.size());
        bomb.append("PK\x01\x02",4);
        bomb.append(20,'\0');
        const uint32_t bigUncomp=70u*1024u*1024u;
        bomb.append(reinterpret_cast<const char*>(&bigUncomp),4);
        bomb.append(18,'\0');
        const uint32_t cdSize=static_cast<uint32_t>(bomb.size()-cdOff);
        bomb.append("PK\x05\x06\x00\x00\x00\x00\x01\x00\x01\x00",12);
        bomb.append(reinterpret_cast<const char*>(&cdSize),4);
        bomb.append(reinterpret_cast<const char*>(&cdOff),4);
        bomb.append("\x00\x00",2);
        std::ofstream("data/docs/bad_bomb.docx",std::ios::binary).write(bomb.data(),static_cast<std::streamsize>(bomb.size()));
    }
    std::ofstream("data/docs/bad.pdf")<<"sandboxtoken";
    std::ofstream("data/docs/bad_flate.pdf",std::ios::binary)
        <<"%PDF-1.5\n<< /Filter /FlateDecode >>\nstream\n\x78\x9c\xff\xff\xff\nendstream\n%%EOF";
    std::ofstream("data/docs/plain.pdf",std::ios::binary)
        <<"%PDF-1.4\n1 0 obj\n<<>>\nstream\nBT [(sand) -12 (box\\164oken)] TJ ET\nendstream\nendobj\n%%EOF";
    std::ofstream("data/docs/locked.pdf",std::ios::binary)
        <<"%PDF-1.4\n<< /Encrypt 1 0 R >>\nstream\nBT (sandboxtoken) Tj ET\nendstream";
#ifdef COOP_SEARCH_FLATE
    constexpr char compressed[]="\x78\x9c\x73\x0a\x51\x88\xd6\x28\x4e\xcc\x4b\xd1\x54\x30\x35\x50\xd0\x48\xca\xaf"
        "\x28\xc9\xcf\x4e\xcd\xd3\x8c\x55\x08\xf1\x52\x70\x0d\x01\x00\x92\x45\x09\x3d";
    std::ofstream("data/docs/flate.pdf",std::ios::binary)
        .write("%PDF-1.5\n",9)<<"<< /Filter /FlateDecode >>\nstream\n"
        <<std::string(compressed,sizeof(compressed)-1)<<"\nendstream\n%%EOF";
#endif
    constexpr wchar_t utf16[]=L"\ufefffirst\nMiXeD中文";
    std::ofstream("data/docs/utf16.txt",std::ios::binary)
        .write(reinterpret_cast<const char*>(utf16),sizeof(utf16)-2);
    std::ofstream("data/docs/notes.md")<<"title\nsecond sandboxtoken hit";
    std::ofstream("data/docs/gbk.txt",std::ios::binary)<<"\xd6\xd0\xce\xc4";
    std::ofstream("data/docs/.env.txt")<<"sandboxtoken";
    std::ofstream("data/docs/secrets.json")<<"sandboxtoken";
    fs::create_directories("data/docs/.ssh");
    std::ofstream("data/docs/.ssh/private.txt")<<"sandboxtoken";
    r.query=L"sandboxtoken"; r.op=L"content";
    auto result=e.run(r,{});
    CHECK(result.find("notes.md")!=std::string::npos && result.find("\"line\":2")!=std::string::npos);
    CHECK(result.find("valid.docx")!=std::string::npos);
    CHECK(result.find("bad.")==std::string::npos && result.find("bad_")==std::string::npos && result.find("private")==std::string::npos);
    CHECK(result.find("secrets.json")==std::string::npos && result.find(".env")==std::string::npos);
    CHECK(result.find("plain.pdf")!=result.npos && result.find("locked.pdf")==result.npos);
#ifdef COOP_SEARCH_FLATE
    CHECK(result.find("flate.pdf")!=result.npos);
#endif
    CHECK(result.find(R"("match_offset":7,"match_len":12)")!=result.npos);
    r.query=L"mixed中文";
    CHECK(e.run(r,{}).find("utf16.txt")!=result.npos);
    r.query=L"中文";
    CHECK(e.run(r,{}).find("gbk.txt")!=std::string::npos);
    r.op=L"launcher";r.query=L"=2*(3+4)^2";
    CHECK(e.run(r,{}).find("\"98\"")!=std::string::npos);
    r.query=L"1/0";
    CHECK(e.run(r,{}).find("calculation")==std::string::npos);
    r.query=L"devmgmt";
    CHECK(e.run(r,{}).find("devmgmt")!=std::string::npos);
    fs::create_directories("data/browser");
    std::ofstream("data/browser/Bookmarks")<<R"json({"roots":{"bar":{"children":[{"name":"Sandbox","url":"https://example.invalid/"},{"name":"Sandbox shell","url":"javascript:alert(0)"}]}}})json";
    sqlite3* db{};
    CHECK(sqlite3_open("data/browser/Favicons",&db)==SQLITE_OK);
    CHECK(sqlite3_exec(db,"DROP TABLE IF EXISTS icon_mapping;DROP TABLE IF EXISTS favicon_bitmaps;"
        "CREATE TABLE icon_mapping(page_url TEXT,icon_id INT);"
        "CREATE TABLE favicon_bitmaps(icon_id INT,width INT,image_data BLOB);"
        "INSERT INTO icon_mapping VALUES('https://example.invalid/',7);"
        "INSERT INTO favicon_bitmaps VALUES(7,1,x'89504E470D0A1A0A0000000D4948445200000001000000010804000000B51C0C020000000B4944415478DA6364F80F00010501012718E3660000000049454E44AE426082');",
        nullptr,nullptr,nullptr)==SQLITE_OK);
    CHECK(sqlite3_close(db)==SQLITE_OK);
    Results marks;
    bookmarks(extended(fs::absolute("data/browser").native()),L"sandbox",marks,20,{},false);
    CHECK(marks.size()==1 && marks.front().icon.starts_with(L"data:image/png;base64,iVBOR"));
}
