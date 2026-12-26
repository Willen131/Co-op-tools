// Purpose: isolated portable acceptance and crash recovery probes
// Entry: wmain launched by run.cmake
// Layer: L4 test only
// Thread: STA probe, MTA image writer, reply workers and isolated crash child
// Ownership: portable database, process-owned controls and scoped clipboard backup
// License: GPL-3.0
#include "../register.h"
#include "../src/native.h"
#include "../src/editor.h"
#include "../src/png.h"
#include "../src/summarizer.h"
#include "../src/thumb_wic.h"
#include <coop/platform_win.h>
#include <coop/KernelIpc.hpp>
#include <coop/ui_d2d/Acrylic.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <iostream>
#include <limits>
#include <mutex>
#include <set>
#include <thread>
#pragma comment(lib, "crypt32.lib")

namespace coop::clipboard_input {
bool evaluateUiaSafetyPolicy(bool verifiedNativeEdit,
                             const Target& target,
                             bool uiaSucceeded,
                             DWORD uiaPid,
                             bool uiaIsPassword,
                             long uiaControlType) noexcept;
}

namespace ci = coop::clipboard_input;
using namespace coop;
using namespace coop::clipboard_input;
namespace {
#define EXPECT(expr) do { if (!(expr)) throw std::runtime_error("failed at line " + std::to_string(__LINE__) + ": " #expr); } while (false)
template<class Fn> void rejects(Fn f) {
    try { f(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("invalid request accepted");
}
Clip textClip(std::string text) { return {"text",text.substr(0, 128),text}; }
Id scalar(sqlite3* db, const char* query) {
    Id n = -1;
    auto row = [](void* p, int, char** result, char**) {
        *static_cast<Id*>(p) = _strtoi64(result[0], nullptr, 10);
        return 0;
    };
    EXPECT(sqlite3_exec(db, query, row, &n, nullptr) == SQLITE_OK);
    return n;
}
void privacy() {
    PasteChord leftCtrl{true, false, true};
    EXPECT(!leftCtrl.update('V', true));
    EXPECT(!leftCtrl.update('V', false));
    EXPECT(!leftCtrl.update(VK_SHIFT, false));
    EXPECT(leftCtrl.update(VK_LCONTROL, false));
    PasteChord both{true, true, true};
    EXPECT(!both.update(VK_RCONTROL, false));
    EXPECT(!both.update(VK_LCONTROL, false));
    EXPECT(both.update('V', false));
    unsigned budgetMs{};
    for (unsigned i = 0; i < 7; ++i) budgetMs += restoreDelay(i);
    EXPECT(budgetMs == 4064 && restoreDelay(7) == 2048 && restoreDelay(~0u) == 2048);

    auto sink = CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
    EXPECT(sink);
    PasteWake wake;
    constexpr UINT ready = TemporaryPaste::ready;
    auto receive = [&](MSG& msg, DWORD timeout) {
        const auto until = GetTickCount64() + timeout;
        while (!PeekMessageW(&msg, sink, ready, ready, PM_REMOVE)) {
            const auto now = GetTickCount64();
            if (now >= until) return false;
            const DWORD result = MsgWaitForMultipleObjects(0,nullptr,FALSE,
                static_cast<DWORD>(until-now),QS_POSTMESSAGE);
            EXPECT(result == WAIT_OBJECT_0 || result == WAIT_TIMEOUT);
        }
        return true;
    };
    MSG first{}, second{};
    EXPECT(wake.arm(sink,ready,10) && receive(first,2000));
    EXPECT(!receive(second,60));
    EXPECT(wake.arm(sink,ready,10) && !wake.consume(first.wParam));
    EXPECT(receive(second,2000) && wake.consume(second.wParam) && !wake.consume(second.wParam));
    EXPECT(wake.arm(sink,ready,10) && receive(first,2000));
    wake.cancel();
    EXPECT(!wake.consume(first.wParam) && DestroyWindow(sink));

    RetryBudget budget;
    EXPECT(budget.nextDelay() == 16);
    const auto old = budget.ticket.load();
    EXPECT(!budget.nextDelay());
    budget.reset();
    for (unsigned attempt=1; attempt<=6; ++attempt) {
        EXPECT(budget.nextDelay() == attempt*16);
        EXPECT(!budget.consume(old));
        EXPECT(budget.consume(budget.ticket.load()));
        EXPECT(!budget.consume(budget.ticket.load()));
    }
    EXPECT(!budget.nextDelay());
    EXPECT(blocked(L"Proton Pass.exe") && blocked(L"NordPass.exe"));

    for (std::wstring_view name : {L"ExcludeClipboardContentFromMonitorProcessing",
                                  L"Clipboard Viewer Ignore", L"CoopTools.TextExpander.Nonce",
                                  L"application/x-kde-passwordManagerHint", L"Clipboard History Exclude"}) {
        bool read = false;
        EXPECT(!monitorAllowed([&](std::wstring_view format){ return format == name; },
            [&]{ read = true; return false; }, [&]{ read = true; return 1; }));
        EXPECT(!read);
    }
    auto history = [](std::wstring_view name){ return name == L"CanIncludeInClipboardHistory"; };
    EXPECT(!monitorAllowed(history,[]{return false;},[]{return 0;}));
    EXPECT(!monitorAllowed(history,[]{return true;},[]{return 1;}));
    EXPECT(monitorAllowed(history,[]{return false;},[]{return 1;}));
    EXPECT(blocked(L"C:\\sample\\KeePassXC.EXE") && blocked(L"1Password") && blocked(L"bitwarden.exe"));
    EXPECT(!blocked(L"MyBitwarden.exe"));
    auto edit = CreateWindowExW(WS_EX_NOACTIVATE, L"EDIT", L"before.txt", WS_POPUP | ES_AUTOHSCROLL,
                                0, 0, 200, 25, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    EXPECT(edit && ordinaryEdit(edit));
    SendMessageW(edit, EM_SETSEL, 0, 6);
    EXPECT(replaceSelection(edit, L"新名"));
    wchar_t buf[32]{};
    EXPECT(GetWindowTextW(edit, buf, 32) == 6 && std::wstring_view(buf) == L"新名.txt");
    EXPECT(SetWindowTextW(edit,L"；ＳＩＧ"));
    SendMessageW(edit,EM_SETSEL,4,4);
    const auto suffix = editSuffix(edit);
    EXPECT(suffix && suffix->suffix == L"；ＳＩＧ" && suffix->position == 4);
    SendMessageW(edit, EM_SETPASSWORDCHAR, L'*', 0);
    EXPECT(!ordinaryEdit(edit) && !editSuffix(edit) && !replaceSelection(edit, L"must not write"));
    DestroyWindow(edit);
    auto pass = CreateWindowExW(0, L"EDIT", L"", WS_POPUP | ES_PASSWORD, 0, 0, 50, 15,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    EXPECT(pass && !unmaskedEdit(pass) && !ordinaryEdit(pass));
    DestroyWindow(pass);
    foundation::ComPtr<IDataObject> obj;
    EXPECT(SUCCEEDED(dragData(textClip("sample 演示"), &obj)) && obj);
    FORMATETC fmt{CF_UNICODETEXT,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
    STGMEDIUM medium{};
    EXPECT(obj->QueryGetData(&fmt) == S_OK && obj->GetData(&fmt, &medium) == S_OK);
    auto p = static_cast<const wchar_t*>(GlobalLock(medium.hGlobal));
    EXPECT(p && std::wstring_view(p) == L"sample 演示");
    GlobalUnlock(medium.hGlobal);
    ReleaseStgMedium(&medium);
}
void phrases() {
    TextExpanderMatcher matcher;
    TextExpanderRule sig{"s",";sig","hello",""};
    TextExpanderRule strict{"strict","；only","exact",""};
    strict.fullwidthSensitive = true;
    TextExpanderRule word{"word","brb","back{{cursor}}",""};
    word.mode = TriggerMode::Delimiter;
    matcher.setRules({sig,strict,word,{"short","ig","short",""},{"ru",";пр","hello",""}});
    auto full = matcher.committed(L"；ＳＩＧ");
    EXPECT(full && full->eraseCount == 4 && full->rule.id == "s");
    EXPECT(!matcher.committed(L";only") && matcher.committed(L"；only"));
    for (int i=0;i<150;++i) EXPECT(!matcher.pushChar(L'w'));
    EXPECT(!matcher.pushChar(L';') && !matcher.pushChar(L's') && !matcher.pushChar(L'z'));
    matcher.backspace();
    EXPECT(!matcher.pushChar(L'i'));
    auto wrapped = matcher.pushChar(L'g');
    EXPECT(wrapped && wrapped->rule.id=="s");
    EXPECT(matcher.committed(L"；ПР") && !matcher.committed(L"abcbrb "));
    auto hit = matcher.committed(L"brb ");
    EXPECT(hit && hit->eraseCount == 4);
    TemplateExpansionContext ctx;
    ctx.now = {2026,11,30,17,8,9,-1,1796058489};
    ctx.clipboardText = L" A{{year}} ";
    ctx.userName = L"sample";
    ctx.localeCode = "ja-JP";
    ctx.uuidGenerator = []{ return L"fixed"; };
    auto out = TextExpanderMatcher::expandTemplateWithContext(
        L"{{date}}|{{date_compact}}|{{date_slash}}|{{time}}|{{time_sec}}|{{datetime}}|{{weekday}}|"
        L"{{date+1d}}|{{date-1d}}|{{clipboard}}|{{clipboard_trim}}|{{cursor}}|{{uuid}}|{{timestamp}}|{{user}}",ctx);
    EXPECT(out.text == L"2026-11-30|20261130|2026/11/30|17:08|17:08:09|2026-11-30 17:08|月曜日|"
                       L"2026-12-01|2026-11-29| A{{year}} |A{{year}}||fixed|1796058489|sample");
    EXPECT(out.moveLeftSteps == 24);
    auto keep = TextExpanderMatcher::expandTemplateWithContext(L"back{{cursor}}",ctx);
    TextExpanderMatcher::applyDelimiterRetention(keep,*hit);
    EXPECT(keep.text == L"back " && keep.moveLeftSteps == 1);
    EXPECT(TextExpanderMatcher::expandTemplateWithContext(L"{{date+1d:YYYY年M月D日}}|{{upper:clipboard_trim}}",ctx).text ==
           L"2026年12月1日|A{{YEAR}}");
}
void history() {
    {
        Store images(L":memory:");
        for (const char* kind : {"dib", "png"}) {
            Clip a{kind, kind, std::string(65536, '\0')};
            const auto id = images.add(a);
            const auto changes = sqlite3_total_changes(images.db());
            EXPECT(images.add(a) == id && sqlite3_total_changes(images.db()) == changes);
            auto b = a;
            b.bytes.back() = 1;
            EXPECT(images.add(b) != id);
            EXPECT(images.add(a) == id && scalar(images.db(),"SELECT id FROM clips ORDER BY seq DESC LIMIT 1") == id);
        }
    }
    Store st(dataPath());
    auto obj = [&](std::string_view s) { return Object(st.db(),s); };
    EXPECT(scalar(st.db(),"SELECT count(*) FROM clips") == 0);
    EXPECT(st.add(textClip("pin")) == 1);
    EXPECT(st.add(textClip("group")) == 2);
    st.update("pin",obj(R"({"id":1,"pinned":true})"));
    st.update("group",obj(R"({"id":2,"group":"g"})"));
    st.update("rename",obj(R"({"id":1,"name":"收藏"})"));
    EXPECT(st.add(textClip("pin")) == 1);
    st.exec("WITH RECURSIVE x(n) AS(SELECT 1 UNION ALL SELECT n+1 FROM x WHERE n<5000) "
            "INSERT INTO clips(seq,stamp,kind,preview,fingerprint,body) "
            "SELECT n+3,n,'text','test-'||n,n,CAST('test-'||n AS BLOB) FROM x");
    EXPECT(st.add(textClip("latest")) == 5003);
    EXPECT(scalar(st.db(),"SELECT count(*) FROM clips") == 5002);
    EXPECT(scalar(st.db(),"SELECT count(*) FROM clips WHERE id=3") == 0);
    EXPECT(st.get(1).bytes == "pin" && st.get(2).bytes == "group");
    const auto seeds = st.load();
    EXPECT(seeds.size()==3 && seeds[0].trigger==";date" && seeds[1].trigger==";time" && seeds[2].trigger==";uuid");
    {
        const auto empty = dataPath().parent_path()/L"empty.sqlite3";
        { Store first(empty); first.exec("DELETE FROM rules"); }
        Store reopened(empty);
        EXPECT(reopened.load().empty());
    }
    auto loop = st.queue(obj(R"({"ids":[1,2],"loop":true})"));
    EXPECT(loop.skip() && loop.ids.front()==2 && loop.skip() && loop.ids.front()==1);
    EXPECT(loop.back() && loop.ids.front()==2);
    EXPECT(loop.back() && loop.ids.front()==1);
    auto queue = st.queue(obj(R"({"ids":[2,1,2]})"));
    auto failed = queue.next([](Id) { return Status::Busy; });
    EXPECT(failed == Status::Busy && queue.ids.size() == 3);
    std::vector<Id> order;
    while (!queue.ids.empty()) EXPECT(queue.next([&](Id id) { order.push_back(id); return Status::Ok; }) == Status::Ok);
    EXPECT((order == std::vector<Id>{2,1,2}));
    // Evicted front item in paste queue must be skipped instead of permanently bricking next().
    Queue evictedQueue;
    evictedQueue.ids = {3, 1}; // id 3 was evicted by 5000-limit prune; id 1 is pinned and valid.
    std::vector<Id> deliveredAfterEvict;
    EXPECT(evictedQueue.next([&](Id id) {
        auto clip = st.get(id);
        deliveredAfterEvict.push_back(id);
        return Status::Ok;
    }) == Status::Ok);
    EXPECT((deliveredAfterEvict == std::vector<Id>{1}) && evictedQueue.ids.empty());
    rejects([&]{ st.queue(obj(R"({"ids":[2,3]})")); });
    rejects([&]{ st.page(obj(R"({"limit":101})"),{}); });
    rejects([&]{ obj(R"({"op":"next","op":"copy"})"); });
    rejects([&]{ obj(R"({"name":"x\u0000y"})"); });
    auto denyBlobs = [](void*,int op,const char* table,const char* col,const char*,const char*) -> int {
        if (op != SQLITE_READ || !table || !col) return SQLITE_OK;
        return (!strcmp(table,"clips") && !strcmp(col,"body")) ||
               (!strcmp(table,"thumbs") && !strcmp(col,"png")) ? SQLITE_DENY : SQLITE_OK;
    };
    rejects([&]{ st.page(obj(R"({"filter":"bogus"})"),{}); });
    rejects([&]{ st.page(obj(R"({"filter":1})"),{}); });
    rejects([&]{ st.page(obj(R"({"filter":""})"),{}); });
    const std::string boundary = std::string(509,'a') + "界";
    rejects([&]{ st.page(obj("{\"q\":\""+boundary+"x\"}"),{}); });
    st.exec("BEGIN; UPDATE clips SET kind='png' WHERE id=4963;"
            "UPDATE clips SET kind='dib' WHERE id=4961;"
            "UPDATE clips SET kind='files' WHERE id=4960;"
            "INSERT INTO thumbs VALUES(4963,640,320,x'01');"
            "INSERT INTO file_meta VALUES(4960,42,'Docs');");
    EXPECT(sqlite3_set_authorizer(st.db(),denyBlobs,nullptr)==SQLITE_OK);
    auto first40 = st.page(obj(R"({"limit":40})"),{});
    auto onlyPin = st.page(obj(R"({"limit":1})"),{});
    auto following = st.page(obj("{\"limit\":1,\"cursor\":"+std::to_string(obj(onlyPin).number("next"))+"}"),{});
    EXPECT(onlyPin.find("收藏")!=onlyPin.npos && following.find("latest")!=following.npos);
    EXPECT(first40.find("\"kind\":\"png\"")==first40.npos);
    EXPECT(first40.find("\"id\":1,") < first40.find("latest"));
    auto after40 = st.page(obj("{\"limit\":2,\"cursor\":"+std::to_string(obj(first40).number("next"))+"}"),{});
    EXPECT(after40.find("\"id\":4963,")!=after40.npos);
    auto images = st.page(obj(R"({"filter":"image","limit":1})"),{});
    EXPECT(images.find("\"id\":4963,")!=images.npos && obj(images).number("next")>0);
    EXPECT(images.find("\"hasThumb\":true")!=images.npos && images.find("\"width\":640")!=images.npos);
    auto lastImage = st.page(obj("{\"filter\":\"image\",\"limit\":1,\"cursor\":"+
                                 std::to_string(obj(images).number("next"))+"}"),{});
    EXPECT(lastImage.find("\"id\":4961,")!=lastImage.npos && obj(lastImage).number("next")==0);
    auto pinned = st.page(obj(R"({"filter":"pinned"})"),{});
    EXPECT(pinned.find("\"id\":1,")!=pinned.npos && pinned.find("\"pinned\":false")==pinned.npos);
    EXPECT(st.page(obj(R"({"filter":"files"})"),{}).find("\"id\":4960,")!=std::string::npos);
    EXPECT(st.page(obj(R"({"filter":"text","limit":50})"),{}).find("\"id\":4963,")==std::string::npos);
    EXPECT(sqlite3_exec(st.db(),"SELECT body FROM clips LIMIT 1",nullptr,nullptr,nullptr)==SQLITE_AUTH);
    EXPECT(sqlite3_exec(st.db(),"SELECT png FROM thumbs LIMIT 1",nullptr,nullptr,nullptr)==SQLITE_AUTH);
    EXPECT(st.page(obj(R"({"filter":"files"})"),{}).find("\"fileCount\":42")!=std::string::npos);
    LARGE_INTEGER start{}, finish{}, freq{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    Id position{}, pages{}, total{};
    do {
        auto result=st.page(obj("{\"limit\":100,\"cursor\":"+std::to_string(position)+"}"),{});
        for(size_t i=0;(i=result.find("\"preview\":",i))!=result.npos;++i) ++total;
        auto marker=result.find("],\"next\":");
        EXPECT(marker!=result.npos);
        Id nextPosition=std::stoll(result.substr(marker+9));
        EXPECT(!position || nextPosition<position);
        position=nextPosition;
        EXPECT(++pages<=51);
    } while(position);
    QueryPerformanceCounter(&finish);
    EXPECT(total==5002 && pages==51);
    EXPECT(sqlite3_set_authorizer(st.db(),nullptr,nullptr)==SQLITE_OK);
    std::cout<<"history 5002 rows / 51 pages (body and thumbnail data denied) ms="
             <<1000.0*(finish.QuadPart-start.QuadPart)/freq.QuadPart<<'\n';
    st.exec("UPDATE clips SET body=CAST('hidden-substring' AS BLOB) WHERE id IN (4963,4962)");
    auto hidden = st.page(obj(R"({"q":"den-sub"})"),{});
    EXPECT(hidden.find("\"id\":4962,")!=hidden.npos && hidden.find("\"id\":4963,")==hidden.npos);
    EXPECT(hidden.find("den-sub")==hidden.npos);
    EXPECT(st.page(obj(R"({"q":"den-sub","filter":"image"})"),{})==R"({"items":[],"next":0,"queue":[]})");
    EXPECT(st.page(obj(R"({"q":"收藏","filter":"pinned"})"),{}).find("\"id\":1,")!=std::string::npos);
    EXPECT(st.page(obj("{\"q\":\""+boundary+"\"}"),{})==R"({"items":[],"next":0,"queue":[]})");
    st.exec("ROLLBACK");
    std::cout<<"PASS pin first, image 42, filtered cursors, hidden substring, UTF-8 boundary\n";
    auto first = st.page(obj(R"({"limit":2})"),{});
    auto next = obj(first).number("next");
    EXPECT(next > 0 && first.find("latest") != first.npos);
    st.add(textClip("newer"));
    const auto second = st.page(obj("{\"limit\":2,\"cursor\":"+std::to_string(next)+"}"),{});
    EXPECT(second.find("test-4999") != second.npos && second.find("test-5000") != second.npos);
    EXPECT(second.find("latest") == second.npos && second.find("newer") == second.npos);
    EXPECT(st.page(obj(R"({"q":"收藏"})"),{}).find("\"pinned\":true") != std::string::npos);
    EXPECT(st.add(textClip("pin")) == 1);
    EXPECT(st.page(obj(R"({"limit":1})"),{}).find("收藏") != std::string::npos);
    st.update("group",obj(R"({"id":2,"group":""})"));
    EXPECT(scalar(st.db(),"SELECT count(*) FROM clips") == 5001);
    EXPECT(scalar(st.db(),"SELECT count(*) FROM clips WHERE pin=0 AND grp=''") == 5000);
}
void legacyUpgrade() {
    const auto path = dataPath().parent_path() / L"legacy.sqlite3";
    {
        sqlite3* db{};
        EXPECT(sqlite3_open16(path.c_str(), &db) == SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection(db, sqlite3_close);
        EXPECT(sqlite3_exec(db, R"sql(
            PRAGMA encoding='UTF-8';
            CREATE TABLE clips(id INTEGER PRIMARY KEY AUTOINCREMENT, seq INTEGER UNIQUE NOT NULL,
              stamp INTEGER NOT NULL, kind TEXT NOT NULL, preview TEXT NOT NULL, fingerprint INTEGER NOT NULL,
              body BLOB NOT NULL, name TEXT DEFAULT '' NOT NULL, pin INTEGER DEFAULT 0 NOT NULL,
              grp TEXT DEFAULT '' NOT NULL);
            CREATE TABLE rich(id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,
              html BLOB NOT NULL, rtf BLOB NOT NULL);
            INSERT INTO clips(id,seq,stamp,kind,preview,fingerprint,body,name,pin)
              VALUES(1,1,77,'text','old',0,x'6f6c64','kept',1);
            INSERT INTO rich VALUES(1,x'3c623e',x'7b7d');
        )sql", nullptr, nullptr, nullptr) == SQLITE_OK);
        EXPECT(scalar(db,"SELECT count(*) FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'")==2);
    }
    {
        Store upgrade(path);
        EXPECT(scalar(upgrade.db(),"SELECT count(*) FROM thumbs")==0);
        EXPECT(scalar(upgrade.db(),"SELECT count(*) FROM file_meta")==0);
    }
    Store st(path);
    auto db = st.db();
    const auto old = st.get(1);
    EXPECT(old.bytes=="old" && old.html=="<b>" && old.rtf=="{}");
    EXPECT(scalar(db,"SELECT stamp FROM clips WHERE name='kept' AND pin=1")==77);
    EXPECT(scalar(db,"PRAGMA foreign_keys")==1);
    st.exec(R"sql(
        WITH RECURSIVE x(n) AS (SELECT 2 UNION ALL SELECT n+1 FROM x WHERE n<5002)
        INSERT INTO clips(id,seq,stamp,kind,preview,fingerprint,body)
          SELECT n,n,n,CASE WHEN n%2=0 THEN 'png' ELSE 'files' END,'item',0,x'01' FROM x;
        INSERT INTO thumbs SELECT id,10,20,x'02' FROM clips WHERE kind='png';
        INSERT INTO file_meta SELECT id,2,'Docs' FROM clips WHERE kind='files';
    )sql");
    auto counts = [&](Id images, Id files) {
        EXPECT(scalar(db,"SELECT count(*) FROM thumbs")==images);
        EXPECT(scalar(db,"SELECT count(*) FROM file_meta")==files);
        EXPECT(scalar(db,"SELECT count(*) FROM pragma_foreign_key_check")==0);
    };
    counts(2501,2500);
    st.exec("DELETE FROM clips WHERE id=5002");
    counts(2500,2500);
    st.exec("DELETE FROM clips WHERE id=5001");
    counts(2500,2499);
    st.add(textClip("at cap"));
    counts(2500,2499);
    st.add(textClip("prune image"));
    counts(2499,2499);
    st.add(textClip("prune files"));
    counts(2499,2498);
    EXPECT(scalar(db,"SELECT count(*) FROM clips WHERE pin=0")==5000);
    EXPECT(scalar(db,"SELECT count(*) FROM clips WHERE id IN (2,3)")==0);
    EXPECT(st.get(1).html==old.html);
    st.exec("DELETE FROM clips");
    counts(0,0);
    EXPECT(scalar(db,"SELECT count(*) FROM rich")==0);
}
void crash() {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION pi{};
    wchar_t cmd[] = L"probe.exe --crash";
    const auto exe = std::filesystem::current_path() / L"probe.exe";
    EXPECT(CreateProcessW(exe.c_str(),cmd,nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&pi));
    foundation::UniqueHandle child(pi.hProcess), thread(pi.hThread);
    DWORD code{};
    EXPECT(WaitForSingleObject(child.get(), 20000) == WAIT_OBJECT_0 && GetExitCodeProcess(child.get(), &code) && code == 37);
    Store st(dataPath());
    EXPECT(st.get(1).bytes == "pin");
    EXPECT(st.page(Object(st.db(),R"({"limit":2})"),{}).find("checkpoint") != std::string::npos);
    EXPECT(scalar(st.db(),"SELECT count(*) FROM pragma_quick_check WHERE quick_check='ok'") == 1);
}
std::string receive(const std::wstring& id) {
    auto pipe = platform_win::open_user_pipe(L"Clipboard.v1."+id,false);
    EXPECT(pipe);
    auto read = [&](void* data, DWORD n) {
        DWORD got{};
        while (n) {
            EXPECT(ReadFile(pipe.value().get(),data,n,&got,nullptr) && got);
            n -= got;
            data = static_cast<char*>(data)+got;
        }
    };
    DWORD len{};
    read(&len,sizeof(len));
    EXPECT(len > 0 && len <= maxPayload);
    std::string result(len,0);
    read(result.data(),len);
    return result;
}
struct ScopedTempPath {
    const wchar_t* key;
    std::wstring previous;
    bool existed{};
    ScopedTempPath(const wchar_t* name, const std::filesystem::path& path) : key(name) {
        const DWORD length = GetEnvironmentVariableW(key, nullptr, 0);
        if (length) {
            existed = true;
            previous.resize(length);
            EXPECT(GetEnvironmentVariableW(key, previous.data(), length) == length - 1);
            previous.pop_back();
        }
        EXPECT(SetEnvironmentVariableW(key, path.c_str()));
    }
    ~ScopedTempPath() { SetEnvironmentVariableW(key, existed ? previous.c_str() : nullptr); }
};

struct DetailProbe {
    CommandBus bus;
    Store st{dataPath()};
    unsigned sequence{};
    DetailProbe() { EXPECT(ci::Register(bus) == Status::Ok); }
    Object read(Id id, std::string_view variant = {}) {
        auto token = std::to_string(GetCurrentProcessId()) + std::to_string(++sequence);
        token.insert(0, 32 - token.size(), 'd');
        auto request = R"({"op":"detail","id":)" + std::to_string(id) + R"(,"request":")" + token + '"';
        if (!variant.empty()) request += R"(,"variant":")" + std::string(variant) + '"';
        request += '}';
        EXPECT(bus.Dispatch(Summon{ToolId::Clipboard, request}) == Status::Ok);
        const auto frame = receive(std::wstring(token.begin(), token.end()));
        EXPECT(frame.size() + sizeof(DWORD) < 524288);
        Object result(st.db(), frame);
        if (result.flag("ok", true)) EXPECT(result.number("id") == id);
        return result;
    }
};

std::string dropBytes(int count) {
    DROPFILES header{};
    header.pFiles = sizeof(header);
    header.fWide = TRUE;
    std::string bytes(reinterpret_cast<const char*>(&header), sizeof(header));
    for (int i = 0; i < count; ++i) {
        auto path = L"F:\\Docs\\file" + std::to_wstring(i) + L".txt";
        bytes.append(reinterpret_cast<const char*>(path.c_str()), (path.size() + 1) * sizeof(wchar_t));
    }
    bytes.append(sizeof(wchar_t), '\0');
    return bytes;
}

void plainDetails(DetailProbe& probe) {
    constexpr size_t limit = 12288;
    const std::string prefix(limit - 1, 'x');
    for (std::string kind : {"text", "html", "rtf"}) {
        for (bool cut : {false, true}) {
            const auto expected = cut ? prefix : prefix + "y";
            auto body = cut ? prefix + "界extra" : expected;
            if (kind == "html") body = "<p>" + body + "</p>";
            if (kind == "rtf") body = "{\\rtf1 " + (cut ? prefix + "\\u30028?extra" : body) + "}";
            const auto reply = probe.read(probe.st.add({kind, kind, body}));
            EXPECT(reply.field("kind", 5) == kind);
            EXPECT(reply.field("text", limit) == expected);
            EXPECT(reply.flag("truncated", !cut) == cut);
        }
    }
    for (int count : {32, 39}) {
        const auto id = probe.st.add({"files", "Files", dropBytes(count)});
        const auto reply = probe.read(id);
        EXPECT(reply.field("kind", 5) == "files" && reply.number("fileCount") == count);
        EXPECT(reply.flag("truncated", count == 32) == (count > 32));
        EXPECT(reply.field("parentDir", 128) == "F:\\Docs");
        EXPECT(reply.field("firstFileName", 128) == "file0.txt");
        auto paths = reply.field("paths", 4096, true, "array");
        std::string expected = "[";
        for (int i = 0; i < 32; ++i) {
            if (i) expected += ',';
            expected += R"("F:\\Docs\\file)" + std::to_string(i) + ".txt\"";
        }
        EXPECT(paths == expected + "]");
        EXPECT(scalar(probe.st.db(),("SELECT fileCount FROM file_meta WHERE id="+std::to_string(id)).c_str())==count);
    }
}
std::string noisyDib() {
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = 640;
    header.biHeight = 608;
    header.biPlanes = 1;
    header.biBitCount = 24;
    header.biCompression = BI_RGB;
    header.biSizeImage = 640 * 608 * 3;
    std::string bytes(reinterpret_cast<const char*>(&header), sizeof(header));
    uint32_t state = 0x95b1aa23;
    for (DWORD i = 0; i < header.biSizeImage; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        bytes.push_back(static_cast<char>(state & 255));
    }
    return bytes;
}

std::string storedThumb(Store& st, Id id, Dimensions size) {
    sqlite3_stmt* raw{};
    EXPECT(sqlite3_prepare_v2(st.db(), "SELECT width,height,png FROM thumbs WHERE id=?", -1,
                              &raw, nullptr) == SQLITE_OK);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
    EXPECT(sqlite3_bind_int64(raw, 1, id) == SQLITE_OK && sqlite3_step(raw) == SQLITE_ROW);
    EXPECT(sqlite3_column_int64(raw, 0) == size.width && sqlite3_column_int64(raw, 1) == size.height);
    const auto* data = static_cast<const char*>(sqlite3_column_blob(raw, 2));
    const auto length = sqlite3_column_bytes(raw, 2);
    EXPECT(data && length >= 33 && length <= 131072);
    return {data, static_cast<size_t>(length)};
}

Dimensions verifyPng(const std::string& bytes) {
    const auto size = pngDimensions(bytes);
    EXPECT(size.width <= 480 && size.height <= 480);
    // Force a full WIC CopyPixels on an independent decode path, including the IDAT payload.
    const PngBitmaps decoded(bytes);
    EXPECT(decoded.dib.size() == sizeof(BITMAPINFOHEADER) + size.width * size.height * 4);
    return size;
}

std::string decodedImage(const Object& reply, const char* field) {
    const auto encoded = reply.field(field, 524288);
    const auto length = static_cast<DWORD>(encoded.size());
    DWORD size{};
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT;
    EXPECT(CryptStringToBinaryA(encoded.data(), length, flags, nullptr, &size, nullptr, nullptr));
    std::string bytes(size, '\0');
    EXPECT(CryptStringToBinaryA(encoded.data(), length, flags,
                                reinterpret_cast<BYTE*>(bytes.data()), &size, nullptr, nullptr));
    EXPECT(bytes.size() == size && encodeBase64(bytes) == encoded);
    return bytes;
}

Id recordAndRepair(Store& writer, Clip& item, Dimensions size) {
    writer.record(item, true);
    const auto id = scalar(writer.db(), "SELECT id FROM clips ORDER BY seq DESC LIMIT 1");
    EXPECT(writer.get(id).bytes == item.bytes);
    const auto before = storedThumb(writer, id, size);
    const auto dims = verifyPng(before);
    EXPECT(dims.width == 160 && dims.height == 152);
    // Simulate a pre-upgrade image. Any UPDATE, even with unchanged values, must be detected.
    writer.exec(("DELETE FROM thumbs WHERE id=" + std::to_string(id)).c_str());
    EXPECT(sqlite3_changes(writer.db()) == 1);
    const auto changes = sqlite3_total_changes(writer.db());
    writer.record(item, true);
    EXPECT(sqlite3_total_changes(writer.db()) == changes + 1);
    EXPECT(storedThumb(writer, id, size) == before);
    EXPECT(writer.get(id).bytes == item.bytes);
    writer.record(item, true);
    EXPECT(sqlite3_total_changes(writer.db()) == changes + 1);
    return id;
}
void imageDetails(DetailProbe& probe) {
    Id dibId{}, pngId{};
    std::exception_ptr failure;
    std::thread worker([&] {
        try {
            WorkerApartment apartment;
            EXPECT(SUCCEEDED(apartment.result));
            Store writer(dataPath());
            Clip dib{"dib", "DIB", noisyDib()};
            Clip png{"png", "PNG", {}};
            {
                ImageSlot slot(nullptr);
                png.bytes = PreviewImage(dib).png(480);
            }
            EXPECT(encodeBase64(png.bytes).size() >= 524288);
            dibId = recordAndRepair(writer, dib, {640,608});
            pngId = recordAndRepair(writer, png, {480,456});
        } catch (...) { failure = std::current_exception(); }
    });
    worker.join();
    if (failure) std::rethrow_exception(failure);
    EXPECT(dibId > 0 && pngId > dibId);
    for (Id id : {dibId, pngId}) {
        const Dimensions original = id == dibId ? Dimensions{640,608} : Dimensions{480,456};
        auto cached = storedThumb(probe.st, id, original);
        // Force the detail worker to regenerate one missing cache entry.
        if (id == pngId) probe.st.exec(("DELETE FROM thumbs WHERE id=" + std::to_string(id)).c_str());
        for (std::string_view variant : {"thumb", "preview", ""}) {
            const auto result = probe.read(id, variant);
            EXPECT(result.field("kind", 3) == (id == dibId ? "dib" : "png"));
            EXPECT(result.number("width") == original.width && result.number("height") == original.height);
            EXPECT(result.flag("hasThumb", false));
            EXPECT(result.values.contains("thumbBase64") == (variant != "preview"));
            EXPECT(result.values.contains("previewBase64") == (variant != "thumb"));
            if (variant != "preview") {
                const auto thumb = decodedImage(result, "thumbBase64");
                EXPECT(thumb == cached && verifyPng(thumb).width == 160);
            }
            if (variant != "thumb") {
                const auto size = verifyPng(decodedImage(result, "previewBase64"));
                EXPECT(size.width == 384 || size.width == 320 || size.width == 256);
                EXPECT(size.height == (size.width * 19 + 10) / 20);
            }
        }
        EXPECT(storedThumb(probe.st, id, original) == cached);
    }
    // Identical source geometry with compressible pixels must keep the largest tier.
    auto solid = probe.st.get(dibId);
    std::memset(solid.bytes.data() + sizeof(BITMAPINFOHEADER), 0,
                solid.bytes.size() - sizeof(BITMAPINFOHEADER));
    const auto full = probe.read(probe.st.add(solid), "preview");
    const auto dims = verifyPng(decodedImage(full, "previewBase64"));
    EXPECT(dims.width == 480 && dims.height == 456);
}

void malformedDetails(DetailProbe& probe) {
    auto invalid = [&](Clip clip) {
        const auto id = probe.st.add(clip);
        const auto response = probe.read(id);
        EXPECT(!response.flag("ok", true) && response.field("error", 32) == "invalid_data");
        EXPECT(scalar(probe.st.db(), ("SELECT count(*) FROM thumbs WHERE id=" + std::to_string(id)).c_str()) == 0);
        EXPECT(probe.st.get(id).bytes == clip.bytes);
    };
    for (const auto& rtf : {std::string("{\\rtf1 safe") + std::string(256, '{') + "hidden" + std::string(257, '}'),
                            std::string("{\\rtf1 safe\\bin999999 hidden}")}) {
        const auto result = probe.read(probe.st.add({"rtf","RTF",rtf}));
        EXPECT(result.field("text", 64) == "safe" && result.flag("truncated", false));
    }
    for (const char* offset : {"-1", "999999999999999999999999", "71x", "0", "999999"}) {
        const auto html = std::string("Version:1.0\r\nStartHTML:") + offset +
            "\r\nEndHTML:1\r\nStartFragment:" + offset + "\r\nEndFragment:2\r\n"
            "<p>safe &amp; sound</p><ScRiPt>hidden</scripture><p>hidden";
        const auto result = probe.read(probe.st.add({"html","HTML",html}));
        EXPECT(result.field("text", 64) == "safe & sound");
    }
    invalid({"html","HTML","<script>never visible"});
    invalid({"rtf","RTF","{\\rtf1\\bin999999 hidden}"});
    auto files = dropBytes(3);
    files.resize(files.size() - sizeof(wchar_t));
    rejects([&]{ summarizeFiles(files); });
    invalid({"files","Files",files});
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biPlanes = 1;
    header.biBitCount = 32;
    auto badDib = [&](LONG w, LONG h, size_t pixels) {
        header.biWidth = w;
        header.biHeight = h;
        std::string bytes(reinterpret_cast<const char*>(&header), sizeof(header));
        bytes.append(pixels, '\0');
        invalid({"dib","DIB",std::move(bytes)});
    };
    badDib(1, std::numeric_limits<LONG>::min(), 4);
    badDib(std::numeric_limits<LONG>::max(), std::numeric_limits<LONG>::max(), 4);
    badDib(16384, 16384, 4);
    badDib(4, -4, 63);
    // Sweep every truncation point of a 4x4 DIB and a single-path UTF-16 drop.
    ImageSlot slot(nullptr);
    Clip truncated{"dib","DIB",{reinterpret_cast<const char*>(&header),sizeof(header)}};
    truncated.bytes.append(64, '\0');
    while (!truncated.bytes.empty()) {
        truncated.bytes.pop_back();
        rejects([&]{ PreviewImage image(truncated); });
    }
    auto single = dropBytes(1);
    while (!single.empty()) {
        single.pop_back();
        rejects([&]{ summarizeFiles(single); });
    }
    for (size_t depth : {127u, 128u, 201u, 257u, 4096u, 65536u}) {
        const auto nested = "{\\rtf1 safe" + std::string(depth, '{') + "hidden";
        const auto summary = summarizeText("rtf", nested, nested.size());
        EXPECT(summary.truncated && summary.text == (depth == 127 ? "safehidden" : "safe"));
    }
    for (const std::string seed : {"safe<script>hidden</script>", "safe<!--hidden-->",
                                   "safe<style title='>'>hidden</style>"}) {
        for (size_t n = 4; n <= seed.size(); ++n) {
            auto piece = std::string_view(seed).substr(0, n);
            EXPECT(summarizeText("html", piece, n).text == "safe");
        }
    }
}

void detailTests() {
    namespace fs = std::filesystem;
    const auto temp = fs::current_path() / L"detail-temp";
    EXPECT(fs::create_directory(temp) && fs::is_empty(temp));
    ScopedTempPath tempDir(L"TEMP", temp), tmpDir(L"TMP", temp);
    wchar_t actual[32768]{};
    EXPECT(GetTempPathW(32768, actual) && fs::equivalent(actual, temp));
    EXPECT(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    struct ApartmentGuard { ~ApartmentGuard() { CoUninitialize(); } } apartment;
    // Catch create-then-delete too. SQLite and its WAL live outside this directory.
    const auto change = FindFirstChangeNotificationW(temp.c_str(), TRUE, FILE_NOTIFY_CHANGE_FILE_NAME);
    EXPECT(change != INVALID_HANDLE_VALUE);
    struct ChangeGuard {
        HANDLE handle;
        ~ChangeGuard() { FindCloseChangeNotification(handle); }
    } watch{change};
    {
        DetailProbe probe;
        plainDetails(probe);
        imageDetails(probe);
        malformedDetails(probe);
    }
    EXPECT(fs::is_empty(temp));
    EXPECT(WaitForSingleObject(change, 0) == WAIT_TIMEOUT);
    std::cout << "PASS clipboard migration, cascades, WIC, bounded detail frames, TEMP and malformed inputs\n";
}
struct OpenTestClipboard {
    explicit OpenTestClipboard(HWND window) { EXPECT(openForAction(window)); }
    ~OpenTestClipboard() { CloseClipboard(); }
};
struct DesktopFixture {
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Coop Edit probe",
        WS_POPUP, 30, 30, 280, 80, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND edit = CreateWindowExW(0, L"EDIT", L"before.txt", WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,
        0, 0, 260, 35, window, nullptr, GetModuleHandleW(nullptr), nullptr);
    ClipboardBackup original;
    DesktopFixture() {
        EXPECT(window && edit);
        ShowWindow(window, SW_SHOW);
        SetWindowPos(window,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW);
        if (GetForegroundWindow()!=window) {
            // Establish the probe as the last input source without typing into another application.
            INPUT move{};
            move.type = INPUT_MOUSE;
            move.mi.dwFlags = MOUSEEVENTF_MOVE;
            EXPECT(SendInput(1,&move,sizeof(move))==1);
        }
        for (int attempt=0; attempt<30 && GetForegroundWindow()!=window; ++attempt) {
            SetForegroundWindow(window);
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(15);
        }
        SetFocus(edit);
        if (GetForegroundWindow()!=window || GetFocus()!=edit) {
            DWORD pid{};
            GetWindowThreadProcessId(GetForegroundWindow(),&pid);
            std::cerr<<"foreground pid="<<pid<<" probe="<<GetCurrentProcessId()
                     <<" active="<<(GetActiveWindow()==window)<<" focus="<<(GetFocus()==edit)<<"\n";
        }
        EXPECT(GetForegroundWindow()==window && GetFocus()==edit);
        OpenTestClipboard open(window);
        EXPECT(original.save());
    }
    ~DesktopFixture() {
        for (int i=0; i<60; ++i) {
            if (OpenClipboard(window)) {
                if (GetClipboardOwner()==window && !original.put()) std::terminate();
                CloseClipboard();
                DestroyWindow(window);
                return;
            }
            Sleep(5);
        }
        std::terminate();
    }
    std::wstring read() const {
        wchar_t value[100]{};
        GetWindowTextW(edit, value, 100);
        return value;
    }
    void seed() {
        OpenTestClipboard open(window);
        EXPECT(EmptyClipboard());
        auto add = [](UINT format,const void* bytes,size_t size) {
            auto h = GlobalAlloc(GMEM_MOVEABLE|GMEM_ZEROINIT,size);
            auto p = GlobalLock(h);
            EXPECT(p);
            std::memcpy(p,bytes,size);
            GlobalUnlock(h);
            EXPECT(SetClipboardData(format,h));
        };
        constexpr wchar_t plain[] = L"原文";
        constexpr char html[] = "<b>test</b>";
        constexpr char rtf[] = "{\\rtf1 test}";
        add(CF_UNICODETEXT,plain,sizeof(plain));
        add(RegisterClipboardFormatW(L"HTML Format"),html,sizeof(html));
        add(RegisterClipboardFormatW(L"Rich Text Format"),rtf,sizeof(rtf));
        // Registered Chromium metadata is opaque. Only supported content
        // formats may enter the history, even when metadata has embedded NULs.
        constexpr unsigned char metadata[]{0, 255, 0, 129, 4, 0};
        add(RegisterClipboardFormatW(L"Chromium internal source RFH token"), metadata, sizeof(metadata));
        add(RegisterClipboardFormatW(L"Chromium internal source URL"), metadata, sizeof(metadata));
    }
};
void checkFormats(DesktopFixture& probe, Store& st) {
    probe.seed();
    const auto clip = capture(probe.window).clip;
    EXPECT(clip && clip->bytes=="原文" && clip->html.starts_with("<b>") && clip->rtf.starts_with("{\\rtf1"));
    const auto id = st.add(*clip);
    EXPECT(st.add(*clip)==id && st.add(textClip("原文"))!=id);
    const auto saved = st.get(id);
    EXPECT(saved.html==clip->html && saved.rtf==clip->rtf);
    EXPECT(deliver(probe.window,{},saved,"copy")==Status::Ok);
    const auto published = capture(probe.window, false, CaptureIntent::Monitor);
    EXPECT(!published.busy && !published.clip);
    EXPECT(IsClipboardFormatAvailable(RegisterClipboardFormatW(L"HTML Format")));
    EXPECT(IsClipboardFormatAvailable(RegisterClipboardFormatW(L"Rich Text Format")));
    constexpr unsigned char pixel[]{
        137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,8,4,0,0,0,181,28,12,2,
        0,0,0,11,73,68,65,84,120,218,99,100,248,15,0,1,5,1,1,39,24,227,102,0,0,0,0,73,69,78,68,174,66,96,130};
    Clip image{"png","PNG",{reinterpret_cast<const char*>(pixel),sizeof(pixel)}};
    EXPECT(deliver(probe.window,{},image,"copy")==Status::Ok);
    TemporaryPaste overImage;
    EXPECT(overImage.begin(probe.window,L"中文"));
    EXPECT(!IsClipboardFormatAvailable(CF_BITMAP));
    EXPECT(overImage.stop());
    OpenTestClipboard open(probe.window);
    EXPECT(GetClipboardData(RegisterClipboardFormatW(L"PNG")) && GetClipboardData(CF_DIBV5));
    BITMAP bitmap{};
    EXPECT(GetObjectW(GetClipboardData(CF_BITMAP),sizeof(bitmap),&bitmap) && bitmap.bmWidth==1);
    auto dib = GetClipboardData(CF_DIB);
    auto header = static_cast<const BITMAPINFOHEADER*>(GlobalLock(dib));
    EXPECT(header && header->biBitCount==32 && header->biHeight==1);
    GlobalUnlock(dib);
    std::cout<<"PASS HTML + RTF capture / SQLite / publish, PNG + DIBV5 + DIB32 + BITMAP restore\n";
}
constexpr auto drawerTitle = L"Co-op Tools · 剪贴板时间轴";
int drawerProcess() {
    HWND drawer = CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,L"STATIC",drawerTitle,
        WS_POPUP,350,30,80,25,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    EXPECT(drawer);
    ShowWindow(drawer,SW_SHOWNOACTIVATE);
    const auto end = GetTickCount64()+5000;
    while (IsWindow(drawer) && GetTickCount64()<end) {
        MSG msg{};
        while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(2);
    }
    return 0;
}
HWND observedDrawer{};
WNDPROC originalEdit{};
bool hiddenAtWrite{};
LRESULT CALLBACK inspectReplace(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg==EM_REPLACESEL) hiddenAtWrite = IsWindow(observedDrawer) && !IsWindowVisible(observedDrawer);
    return CallWindowProcW(originalEdit,hwnd,msg,w,l);
}
void drawerPaste(DesktopFixture& probe, Store& st) {
    CommandBus bus;
    EXPECT(ci::Register(bus)==Status::Ok);
    const auto id = st.add(textClip("新名"));
    const auto payload = "{\"op\":\"paste\",\"id\":"+std::to_string(id)+"}";
    SendMessageW(probe.edit,EM_SETSEL,0,6);
    EXPECT(bus.Dispatch(Summon{ToolId::Clipboard,"show"})==Status::Ok);
    const auto dir = std::filesystem::current_path();
    const auto exe = dir/L"CoopTools_GpuiShell.exe";
    EXPECT(std::filesystem::copy_file(dir/L"probe.exe",exe));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION pi{};
    wchar_t cmd[] = L"CoopTools_GpuiShell.exe --drawer";
    EXPECT(CreateProcessW(exe.c_str(),cmd,nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&pi));
    foundation::UniqueHandle child(pi.hProcess), thread(pi.hThread);
    for (int i=0; i<200 && !observedDrawer; ++i) {
        HWND candidate{};
        while ((candidate=FindWindowExW(nullptr,candidate,nullptr,drawerTitle))) {
            DWORD pid{};
            GetWindowThreadProcessId(candidate,&pid);
            if (pid==pi.dwProcessId && IsWindowVisible(candidate)) { observedDrawer=candidate; break; }
        }
        if (!observedDrawer) Sleep(10);
    }
    EXPECT(observedDrawer && GetForegroundWindow()==probe.window);
    originalEdit = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(probe.edit,GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(inspectReplace)));
    EXPECT(originalEdit);
    SetFocus(probe.window);
    const auto status = bus.Dispatch(Summon{ToolId::Clipboard,payload});
    SetWindowLongPtrW(probe.edit,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(originalEdit));
    PostMessageW(observedDrawer,WM_CLOSE,0,0);
    EXPECT(WaitForSingleObject(child.get(),2000)==WAIT_OBJECT_0);
    EXPECT(status==Status::Ok && hiddenAtWrite && probe.read()==L"新名.txt" && GetFocus()==probe.edit);
    std::cout<<"PASS CommandBus show / paste: external drawer hidden before EM_REPLACESEL\n";
}
void desktopTests() {
    Store st(dataPath());
    DesktopFixture probe;
    checkFormats(probe,st);
    drawerPaste(probe,st);
    probe.seed();
    const auto before = capture(probe.window).clip;
    EXPECT(before && !before->html.empty() && !before->rtf.empty());
    st.editRule("save",Object(st.db(),R"({"rule":{"id":"probe","trigger":";x","replacement":"中$|文"}})"));
    Expander expander;
    expander.configure(probe.window,st);
    TextExpanderMatcher matcher;
    matcher.setRules(st.load());
    auto hit = matcher.committed(L";x");
    EXPECT(hit && hit->eraseCount==2);
    auto typeTrigger = [&] {
        EXPECT(SetWindowTextW(probe.edit,L"prefix;x"));
        SendMessageW(probe.edit,EM_SETSEL,8,8);
        return platform_win::CaptureFocusSnapshot();
    };
    auto pump = [&](DWORD delay) {
        const auto deadline = GetTickCount64()+delay;
        do {
            MSG m{};
            while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) {
                if (m.message==TemporaryPaste::ready) expander.restore(m.wParam);
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            Sleep(1);
        } while (GetTickCount64()<deadline);
    };
    const auto nonce = RegisterClipboardFormatW(L"CoopTools.TextExpander.Nonce");
    EXPECT(expander.apply(*hit,typeTrigger()));
    EXPECT(IsClipboardFormatAvailable(nonce) && !capture(probe.window).clip);
    pump(240);
    EXPECT(probe.read()==L"prefix中文");
    EXPECT(LOWORD(SendMessageW(probe.edit,EM_GETSEL,0,0))==7);
    auto after = capture(probe.window).clip;
    EXPECT(after && after->bytes==before->bytes && after->html==before->html && after->rtf==before->rtf);
    EXPECT(!IsClipboardFormatAvailable(nonce));
    {
        OpenTestClipboard open(probe.window);
        for (const auto name : {L"Chromium internal source RFH token", L"Chromium internal source URL"}) {
            auto metadata = GetClipboardData(RegisterClipboardFormatW(name));
            constexpr unsigned char expected[]{0, 255, 0, 129, 4, 0};
            EXPECT(metadata && GlobalSize(metadata) >= sizeof(expected));
            auto data = GlobalLock(metadata);
            EXPECT(data && !std::memcmp(data, expected, sizeof(expected)));
            GlobalUnlock(metadata);
        }
    }
    hit->rule.replacement = "ABC{{cursor}}!";
    auto seq = GetClipboardSequenceNumber();
    EXPECT(expander.apply(*hit,typeTrigger()));
    pump(100);
    EXPECT(probe.read()==L"prefixABC!" && GetClipboardSequenceNumber()==seq);
    EXPECT(LOWORD(SendMessageW(probe.edit,EM_GETSEL,0,0))==9);
    EXPECT(st.load().back().hitCount==2);
    SendMessageW(probe.edit,EM_SETPASSWORDCHAR,L'*',0);
    EXPECT(!expander.apply(*hit,platform_win::CaptureFocusSnapshot()));
    SendMessageW(probe.edit,EM_SETPASSWORDCHAR,0,0);
    TemporaryPaste race;
    EXPECT(race.begin(probe.window,L"test"));
    EXPECT(deliver(probe.window,{},textClip("new copy"),"copy")==Status::Ok);
    EXPECT(race.stop());
    {
        OpenTestClipboard open(probe.window);
        auto h = GetClipboardData(CF_UNICODETEXT);
        auto p = static_cast<const wchar_t*>(GlobalLock(h));
        EXPECT(p && std::wstring_view(p)==L"new copy");
        GlobalUnlock(h);
    }
    {
        TemporaryPaste locked;
        EXPECT(locked.begin(probe.window, L"blocked") && locked.active() && locked.backupParts() > 0);
        std::mutex m;
        std::condition_variable cv;
        bool ready = false, opened = false, release = false;
        std::thread blocker([&] {
            auto w = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
            if (w && openForAction(w)) {
                {
                    std::lock_guard g(m);
                    opened = ready = true;
                }
                cv.notify_one();
                std::unique_lock g(m);
                cv.wait(g, [&] { return release; });
                CloseClipboard();
            } else {
                {
                    std::lock_guard g(m);
                    ready = true;
                }
                cv.notify_one();
            }
            if (w) DestroyWindow(w);
        });
        struct ReleaseBlocker {
            std::mutex& m;
            std::condition_variable& cv;
            bool& release;
            std::thread& blocker;
            void done() {
                {
                    std::lock_guard g(m);
                    release = true;
                }
                cv.notify_one();
                if (blocker.joinable()) blocker.join();
            }
            ~ReleaseBlocker() { done(); }
        } guard{m, cv, release, blocker};
        {
            std::unique_lock g(m);
            cv.wait(g, [&] { return ready; });
        }
        EXPECT(opened);
        EXPECT(!locked.stop());
        EXPECT(!locked.active() && locked.backupParts() == 0);
        guard.done();
        MSG stale{};
        EXPECT(!PeekMessageW(&stale, probe.window, TemporaryPaste::ready, TemporaryPaste::ready, PM_REMOVE));
    }
    std::cout<<"PASS Win32 Edit focus / paste, VK_BACK + Unicode + Ctrl+V, cursor, password, "
                "160ms nonce restore (text, HTML, RTF), stop contention abandon, newer copy wins, hitCount\n";
}
void regressionGuards() {
    EXPECT(!restoreBudgetExceeded(0, 0));
    EXPECT(!restoreBudgetExceeded(8, 4300));
    EXPECT(!restoreBudgetExceeded(maxRestoreAttempts - 1, maxRestoreElapsedMs - 1));
    EXPECT(restoreBudgetExceeded(maxRestoreAttempts, 1000));
    EXPECT(restoreBudgetExceeded(1, maxRestoreElapsedMs));
    Target terminal{};
    terminal.process = terminal.focus_process = 100;
    wcscpy_s(terminal.window_class, L"CASCADIA_HOSTING_WINDOW_CLASS");
    EXPECT(!evaluateUiaSafetyPolicy(false, terminal, false, 0, false, 0));
    EXPECT(!evaluateUiaSafetyPolicy(false, terminal, true, 100, true, 50004));
    EXPECT(!evaluateUiaSafetyPolicy(false, terminal, true, 999, false, 50004));
    EXPECT(evaluateUiaSafetyPolicy(false, terminal, true, 100, false, 50004));
    Target conhost{};
    conhost.process = conhost.focus_process = 101;
    wcscpy_s(conhost.window_class, L"ConsoleWindowClass");
    EXPECT(!evaluateUiaSafetyPolicy(false, conhost, false, 0, false, 0));
    Target browser{};
    browser.process = 200;
    browser.focus_process = 201;
    wcscpy_s(browser.window_class, L"Chrome_WidgetWin_1");
    EXPECT(!evaluateUiaSafetyPolicy(false, browser, false, 0, false, 0));
    EXPECT(!evaluateUiaSafetyPolicy(false, browser, true, 200, true, 50004));
    EXPECT(!evaluateUiaSafetyPolicy(false, browser, true, 200, false, 50033));
    EXPECT(!evaluateUiaSafetyPolicy(false, browser, true, 200, false, 50032));
    EXPECT(evaluateUiaSafetyPolicy(false, browser, true, 201, false, 50004));
    EXPECT(evaluateUiaSafetyPolicy(true, terminal, false, 0, false, 0));
    EXPECT(!evaluateUiaSafetyPolicy(true, terminal, true, 100, true, 50004));
}
void busTests(bool headless) {
    CommandBus bus;
    EXPECT(ci::Register(bus) == Status::Ok && ci::Register(bus) == Status::AlreadyRegistered);
    constexpr auto clip = ToolId::Clipboard, phrase = ToolId::TextExpander;
    auto call = [&](ToolId id, std::string_view s) {
        std::vector<std::uint8_t> request(COOP_HEADER_BYTES + s.size());
        std::array<std::uint8_t,COOP_HEADER_BYTES> ack{};
        EXPECT(EncodeCommand(Request{41,Summon{id,s}},request) == request.size());
        EXPECT(coop_dispatch_frame_v1(&bus,request.data(),request.size(),ack.data(),ack.size()) == ack.size());
        EXPECT(ack[6] == 0 && ack[7] == 128 && ack[12] == 41);
        return static_cast<Status>(ack[10]);
    };
    EXPECT(call(clip,R"({"op":"page","request":"bad"})") == Status::InvalidArgument);
    EXPECT(call(clip,"ignore_sequence ") == Status::InvalidArgument);
    EXPECT(call(clip,"ignore_sequence 0") == Status::InvalidArgument);
    EXPECT(call(clip,"ignore_sequence -1") == Status::InvalidArgument);
    EXPECT(call(clip,"ignore_sequence 12abc") == Status::InvalidArgument);
    EXPECT(call(clip,"ignore_sequence 4294967296") == Status::InvalidArgument);
    EXPECT(call(clip,"ignore_sequence 12345") == Status::Ok);
    EXPECT(call(clip,R"({"op":"queue","ids":[1,1]})") == Status::Ok);
    EXPECT(call(clip,R"({"op":"page","request":"abcdef0123456789abcdef0123456789","limit":2})") == Status::Ok);
    auto page = receive(L"abcdef0123456789abcdef0123456789");
    EXPECT(page.find("checkpoint") != page.npos && page.find("\"queue\":[1,1]") != page.npos);
    EXPECT(call(clip,"skip")==Status::Ok && call(clip,"back")==Status::Ok);
    EXPECT(call(clip,R"({"op":"loop","enabled":true})")==Status::Ok);
    EXPECT(call(clip,R"({"op":"enqueue","id":1})")==Status::Ok);
    EXPECT(call(clip,R"({"op":"queue","ids":[]})")==Status::Ok);
    EXPECT(call(clip,"back")==Status::InvalidArgument);
    EXPECT(call(phrase,"start")==Status::Ok && call(phrase,"stop")==Status::Ok);
    EXPECT(call(clip,R"({"op":"page","filter":"pinned","request":"00000000000000000000000000000000"})")==Status::Ok);
    auto pin = receive(L"00000000000000000000000000000000");
    EXPECT(pin.find("\"id\":1,")!=pin.npos && pin.find("checkpoint")==pin.npos);
    if (headless) {
        // Force a worker-side SQL failure after a valid ACK, in the isolated fixture only.
        Store fixture(dataPath());
        fixture.exec("ALTER TABLE clips RENAME TO unavailable_clips");
        EXPECT(call(clip,R"({"op":"page","request":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"})")==Status::Ok);
        auto error = receive(L"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
        fixture.exec("ALTER TABLE unavailable_clips RENAME TO clips");
        EXPECT(error==R"({"ok":false,"error":"read_failed"})");
        std::cout<<"PASS worker SQL failure after ACK returned read_failed via SID pipe\n";
    }
    EXPECT(call(phrase,R"({"op":"save","rule":{"id":"a","trigger":";x","replacement":"{{clipboard}}"}})") == Status::Ok);
    EXPECT(call(phrase,R"({"op":"save","rule":{"id":"b","trigger":";x","replacement":"duplicate"}})") == Status::InvalidArgument);
    EXPECT(call(phrase,R"({"op":"rules","request":"1234567890abcdef1234567890abcdef"})") == Status::Ok);
    auto rules = receive(L"1234567890abcdef1234567890abcdef");
    EXPECT(rules.find("{{cursor}}") != rules.npos && rules.find(";x") != rules.npos);
    EXPECT(call(phrase,R"({"op":"preview","request":"11111111111111111111111111111111","replacement":"{{clipboard_trim}}{{cursor}}X","sample":" 示例 "})") == Status::Ok);
    EXPECT(receive(L"11111111111111111111111111111111") == R"({"text":"示例X","left":1})");
    EXPECT(call(phrase,R"({"op":"remove","id":"a"})") == Status::InvalidArgument);
    EXPECT(call(phrase,R"({"op":"remove","id":"a","confirm":true})") == Status::Ok);
    if (!headless) {
        // Queue operations publish a toast on a dedicated thread. Stop it
        // before comparing process-wide GDI counts across editor lifetimes.
        ui_d2d::GlobalToastHud().Shutdown();
        EXPECT(!ui_d2d::GlobalToastHud().Hwnd());
        Store st(dataPath());
        Editor editor(bus, st);
        auto hwnd = editor.open(false,false);
        EXPECT(hwnd && !IsWindowVisible(hwnd));
        SendMessageW(hwnd,WM_COMMAND,MAKEWPARAM(108,BN_CLICKED),0);
        SetDlgItemTextW(hwnd,102,L";demo");
        SetDlgItemTextW(hwnd,105,L"Sample");
        SendMessageW(hwnd,WM_COMMAND,MAKEWPARAM(209,BN_CLICKED),0);
        wchar_t preview[40]{};
        EXPECT(GetDlgItemTextW(hwnd,106,preview,40) && std::wstring_view(preview) == L"Sample");
        SendMessageW(hwnd,WM_COMMAND,MAKEWPARAM(107,BN_CLICKED),0);
        auto rulesSaved = st.load();
        EXPECT(rulesSaved.size() == 4 && rulesSaved.back().replacement == "{{clipboard}}");
        EXPECT(editor.hasLiveResources());
        DestroyWindow(hwnd);
        EXPECT(!editor.hasLiveResources());
        const DWORD gdiAfterFirstClose = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        for (int cycle = 0; cycle < 10; ++cycle) {
            auto reopened = editor.open(false, false);
            EXPECT(reopened != nullptr && editor.hasLiveResources());
            DestroyWindow(reopened);
            EXPECT(!editor.hasLiveResources());
        }
        const DWORD gdiAfter10 = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        std::printf("Phrase adapter GDI handles after close: %lu -> %lu\n", gdiAfterFirstClose, gdiAfter10);
        // 10 open/destroy cycles must show zero per-cycle GDI leak (tolerating <=2 one-time OS cache objects).
        EXPECT(gdiAfter10 <= gdiAfterFirstClose + 2);
    }
    // Evicted clip at front of sequential paste queue must be discarded instead of bricking the queue.
    {
        Store st(dataPath());
        const Id transientId = st.add(textClip("evict-me-soon"));
        const std::string qPayload = R"({"op":"queue","ids":[)" + std::to_string(transientId) + "]}";
        EXPECT(call(clip, qPayload) == Status::Ok);
        st.exec(("DELETE FROM clips WHERE id=" + std::to_string(transientId)).c_str());
        EXPECT(call(clip, "next") == Status::InvalidArgument);
        EXPECT(call(clip, R"({"op":"page","request":"cccccccccccccccccccccccccccccccc","limit":1})") == Status::Ok);
        const auto afterPage = receive(L"cccccccccccccccccccccccccccccccc");
        EXPECT(afterPage.find("\"queue\":[]") != afterPage.npos);
    }
    EXPECT(bus.Dispatch(PowerStateChange{PowerState::Suspend}) == Status::Ok);
    EXPECT(call(clip,"ignore_sequence 54321") == Status::Ok);
    EXPECT(call(clip,"next") == Status::Busy);
    EXPECT(bus.Dispatch(PowerStateChange{PowerState::Resume}) == Status::Ok);
    EXPECT(bus.Dispatch(Dismiss{clip}) == Status::Ok);
    EXPECT(bus.Dispatch(TrimMemory{TrimLevel::Critical}) == Status::Ok);
    EXPECT(call(clip,R"({"op":"page","request":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","limit":100})")==Status::Ok);
    auto start=GetTickCount64();
    EXPECT(bus.Unregister(clip) == Status::Ok);
    EXPECT(GetTickCount64()-start<1500);
    EXPECT(!platform_win::open_user_pipe(L"Clipboard.v1.aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",false));
    EXPECT(ci::Register(bus) == Status::AlreadyRegistered && !bus.Contains(clip));
}
}
int wmain(int argc,wchar_t** argv) {
    try {
        namespace fs = std::filesystem;
        wchar_t exe[32768]{};
        EXPECT(GetModuleFileNameW(nullptr,exe,32768));
        const auto dir = fs::path(exe).parent_path();
        EXPECT(dir == fs::current_path() && dir.filename().wstring().starts_with(L"case-"));
        EXPECT(fs::is_regular_file(dir/L"portable.flag"));
        if (argc == 2 && std::wstring_view(argv[1]) == L"--drawer") return drawerProcess();
        if (argc == 2 && std::wstring_view(argv[1]) == L"--crash") {
            Store st(dataPath());
            st.add(textClip("checkpoint"));
            st.exec("BEGIN IMMEDIATE; DELETE FROM clips; INSERT INTO clips(seq,stamp,kind,preview,fingerprint,body)"
                    " VALUES(1,0,'text','dirty',0,zeroblob(4194304))");
            ExitProcess(37);
        }
        EXPECT(!fs::exists(dir/L"data"));
        const bool headless = argc == 2 && std::wstring_view(argv[1]) == L"--headless";
        if (!headless) {
            EXPECT(SUCCEEDED(OleInitialize(nullptr)));
            privacy();
        }
        phrases();
        regressionGuards();
        legacyUpgrade();
        history();
        crash();
        busTests(headless);
        detailTests();
        if (!headless) {
            desktopTests();
            OleUninitialize();
            std::cout << "PASS privacy + Edit + OLE\n";
        }
        std::cout << "PASS macro + CJK, 5000 + cursor + queue, crash, CommandBus + SID replies\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
