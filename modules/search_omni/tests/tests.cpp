// Purpose: Isolated search contract checks
// Entry: main
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#include "../src/search.h"
#include "../src/content_terms.h"
#include <filter.h>
#include <filterr.h>
#include <chrono>
#include "../src/user_index.h"
#include "../src/quicklook.h"
#include "../register.h"
#include <fstream>
#include <set>
#include <stdexcept>
#include <coop/platform_win.h>
#define CHECK(x) do { if(!(x)) {fprintf(stderr,"FAILED: %s\n",#x);throw std::runtime_error(#x);} } while(false)
using namespace coop;
using namespace coop::search_omni;
#include "records.h"
#include "providers.h"
struct Viewer final:IToolModule {
    Str seen;
    Status OnSummon(const Summon& cmd) noexcept override { seen=wide(cmd.payload);return Status::Ok; }
    void OnDismiss() noexcept override {}
    void OnPowerStateChange(PowerState) noexcept override {}
    void OnTrimMemory(TrimLevel) noexcept override {}
};
void pipeTest() {
    Broker broker;
    auto endpoint=L"Search.Test."+std::to_wstring(GetCurrentProcessId());
    CHECK(broker.start(std::make_shared<Engine>(),endpoint));
    auto pipe=platform_win::open_user_pipe(endpoint,false);
    CHECK(pipe);
    std::string body=R"({"op":"status"})";
    DWORD n=static_cast<DWORD>(body.size()),done{};
    auto h=pipe.value().get();
    CHECK(WriteFile(h,&n,4,&done,nullptr) && done==4);
    CHECK(WriteFile(h,body.data(),n,&done,nullptr) && done==n);
    CHECK(ReadFile(h,&n,4,&done,nullptr) && done==4 && n<256);
    body.resize(n);
    CHECK(ReadFile(h,body.data(),n,&done,nullptr) && done==n);
    CHECK(body.find("\"mftVolumes\":0")!=std::string::npos);
    pipe.value().reset();
    auto name=LR"(\\.\pipe\CoopTools.)"+endpoint;
    CHECK(WaitNamedPipeW(name.c_str(),3000));
    auto second=platform_win::open_user_pipe(endpoint,false);
    CHECK(second);
    h=second.value().get();
    body=R"({"op":"index.mft"})";
    n=static_cast<DWORD>(body.size());
    CHECK(WriteFile(h,&n,2,&done,nullptr) && done==2);
    CHECK(WriteFile(h,reinterpret_cast<const char*>(&n)+2,2,&done,nullptr) && done==2);
    CHECK(WriteFile(h,body.data(),n,&done,nullptr) && done==n);
    CHECK(ReadFile(h,&n,4,&done,nullptr) && done==4 && n<256);
    body.resize(n);
    CHECK(ReadFile(h,body.data(),n,&done,nullptr) && done==n);
    CHECK(body.find("invalid_request")!=std::string::npos);
}
void busQuery(CommandBus& bus,const Str& root) {
    auto key=std::to_wstring(GetCurrentProcessId());
    auto pipe=platform_win::create_user_pipe(L"Search.Reply."+key,false);
    CHECK(pipe);
    auto normal=fs::path(root.substr(4)).generic_wstring();
    auto json=utf8(LR"({"query":"report","root":")"+normal+LR"(","reply":")"+key+L"\"}");
    CHECK(bus.Dispatch(Summon{ToolId::FileSearch,json})==Status::Ok);
    auto h=pipe.value().get();
    CHECK(ConnectNamedPipe(h,nullptr) || GetLastError()==ERROR_PIPE_CONNECTED);
    DWORD n{},done{};
    CHECK(ReadFile(h,&n,4,&done,nullptr) && done==4 && n>0 && n<=1048576);
    std::string body(n,0);
    CHECK(ReadFile(h,body.data(),n,&done,nullptr) && done==n);
    CHECK(body.find("report.txt")!=std::string::npos);
}
void cursorTests(Engine& e) {
    fs::create_directories("data/pages");
    for(unsigned i=0;i<13;++i) {
        auto dir=fs::path("data/pages")/std::to_string(i);
        fs::create_directories(dir);
        std::ofstream(dir/"equal.txt")<<"paginationmarker";
    }
    for(auto tool:{ToolId::FileSearch,ToolId::ContentSearch}) {
        std::string query=tool==ToolId::FileSearch?"equal":"paginationmarker";
        std::string key="null";
        std::set<std::string> found;
        size_t pages{};
        do {
            auto request=parse("{\"query\":\""+query+"\",\"limit\":3,\"cursor\":"+key+"}",tool);
            request.root=extended(fs::absolute("data/pages").native());
            auto bytes=e.run(request,{});
            auto next=bytes.rfind("],\"next\":");
            CHECK(next!=bytes.npos && ++pages<=5);
            key=bytes.substr(next+9,bytes.size()-next-10);
            size_t n{};
            for(size_t i=0;(i=bytes.find("\"path\":\"",i))<next;) {
                i+=8;
                auto path=bytes.substr(i,bytes.find('"',i)-i);
                CHECK(found.insert(path).second);
                ++n;
            }
            CHECK(n==(pages==5?1u:3u));
        } while(key!="null");
        CHECK(found.size()==13 && pages==5);
    }
    bool rejected=false;
    try { (void)parse(R"({"query":"a","cursor":{"rank":1.5}})",ToolId::FileSearch); }
    catch(...) { rejected=true; }
    CHECK(rejected);
}
void blockedReply() {
    auto key=L"Stall"+std::to_wstring(GetCurrentProcessId());
    auto pipe=platform_win::create_user_pipe(L"Search.Reply."+key,false);
    CHECK(pipe);
    UniqueHandle stop(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    CHECK(stop);
    std::jthread writer([&]{ publish(stop.get(),key,std::string(1048576,'x')); });
    HANDLE h=pipe.value().get();
    CHECK(ConnectNamedPipe(h,nullptr) || GetLastError()==ERROR_PIPE_CONNECTED);
    DWORD len{},done{};
    CHECK(ReadFile(h,&len,4,&done,nullptr) && done==4 && len==1048576);
    auto start=GetTickCount64();
    SetEvent(stop.get());
    writer.join();
    CHECK(GetTickCount64()-start<1500);
}
namespace coop::search_omni {
bool scanWithFilter(Hit&,const ContentTerms&,Token,HRESULT(STDAPICALLTYPE*)(IStream*,IUnknown*,void**),DWORD);
}
namespace {
std::atomic_uint loads{};
UniqueHandle unblock,entered,workers[2];
class DocumentFilter final:public IFilter {
    ULONG refs=1;
    bool emitted=false;
    Str text;
public:
    explicit DocumentFilter(Str value):text(std::move(value)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
        if(!out) return E_POINTER;
        *out=nullptr;
        if(id!=__uuidof(IUnknown) && id!=__uuidof(IFilter)) return E_NOINTERFACE;
        *out=static_cast<IFilter*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override {
        auto left=--refs;
        if(!left) delete this;
        return left;
    }
    SCODE STDMETHODCALLTYPE Init(ULONG,ULONG,const FULLPROPSPEC*,ULONG* flags) override {
        *flags=0;
        return S_OK;
    }
    SCODE STDMETHODCALLTYPE GetChunk(STAT_CHUNK* chunk) override {
        if(emitted) return FILTER_E_END_OF_CHUNKS;
        emitted=true;
        if(text.starts_with(L"throw")) throw std::runtime_error("filter rejected input");
        if(text.starts_with(L"reject")) return FILTER_E_UNKNOWNFORMAT;
        if(text.starts_with(L"hold")) {
            auto& worker=workers[text.back()==L'1'?1:0];
            worker.reset(OpenThread(SYNCHRONIZE,FALSE,GetCurrentThreadId()));
            SetEvent(entered.get());
            if(WaitForSingleObject(unblock.get(),5000)!=WAIT_OBJECT_0) return E_ABORT;
        }
        chunk->flags=CHUNK_TEXT;
        return S_OK;
    }
    SCODE STDMETHODCALLTYPE GetText(ULONG* n,WCHAR* out) override {
        if(*n<text.size()) return E_INVALIDARG;
        *n=static_cast<ULONG>(text.size());
        std::copy(text.begin(),text.end(),out);
        return FILTER_S_LAST_TEXT;
    }
    SCODE STDMETHODCALLTYPE GetValue(PROPVARIANT**) override {return E_NOTIMPL;}
    SCODE STDMETHODCALLTYPE BindRegion(FILTERREGION,REFIID,void**) override {return E_NOTIMPL;}
};
HRESULT STDAPICALLTYPE openDocument(IStream* input,IUnknown*,void** out) {
    ++loads;
    char data[64]{};
    ULONG size{};
    if(FAILED(input->Read(data,sizeof(data),&size)) || !size) return E_INVALIDARG;
    *out=static_cast<IFilter*>(new DocumentFilter(wide(std::string_view(data,size))));
    return S_OK;
}
void filterTests() {
    const auto dir=fs::absolute("data/filter");
    fs::create_directories(dir);
    auto write=[&](const char* name,const char* content) {
        std::ofstream(dir/name,std::ios::binary)<<content;
        return Hit{extended((dir/name).native()),wide(name),L"file"};
    };
    const std::vector<Str> words{L"needle"};
    const ContentTerms query(words,false);
    auto read=[&](Hit& item,DWORD timeout=2000,Token token={}) {
        return scanWithFilter(item,query,token,openDocument,timeout);
    };
    auto empty=write("empty.doc","");
    auto valid=write("valid.doc","sample needle text");
    CHECK(!read(empty) && !read(valid,0) && loads==0);
    CHECK(read(valid) && valid.snippet.find(L"needle")!=Str::npos && loads==1);
    for(auto name:{"throw.doc","reject.doc"}) {
        auto item=write(name,name);
        auto before=loads.load();
        CHECK(!read(item) && !read(item) && loads==before+1);
        auto stamp=fs::last_write_time(dir/name);
        item=write(name,"new needle");
        fs::last_write_time(dir/name,stamp+std::chrono::seconds(5));
        CHECK(read(item) && loads==before+2);
    }
    auto pdf=write("fallback.pdf","%PDF-1.4\nstream\nBT (needle) Tj ET\nendstream");
    auto first=write("first.doc","hold needle 0");
    auto second=write("second.doc","hold needle 1");
    unblock.reset(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    entered.reset(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    CHECK(unblock && entered);
    auto before=loads.load();
    auto start=GetTickCount64();
    CHECK(!read(first,500) && GetTickCount64()-start<2500);
    CHECK(WaitForSingleObject(entered.get(),1000)==WAIT_OBJECT_0);
    CHECK(!read(first) && loads==before+1);
    {
        SearchCancellation cancellation;
        auto token=cancellation.next();
        std::jthread cancel([&] {
            if(WaitForSingleObject(entered.get(),2000)==WAIT_OBJECT_0) cancellation.next();
        });
        start=GetTickCount64();
        CHECK(!read(second,4000,token) && token.cancelled() && GetTickCount64()-start<2500);
    }
    // Both calls have returned but GetChunk is still blocked in both workers.
    CHECK(!read(valid) && loads==before+2);
    auto plain=write("plain.txt","needle");
    CHECK(scan(plain,words,false,{}));
    CHECK(read(pdf) && pdf.snippet.find(L"needle")!=Str::npos && loads==before+2);
    CHECK(SetEvent(unblock.get()));
    for(auto& worker:workers) CHECK(worker && WaitForSingleObject(worker.get(),3000)==WAIT_OBJECT_0);
    CHECK(!read(first) && loads==before+2);
    CHECK(read(second) && read(valid) && loads==before+4);
}
}
#include "ifilter_sandbox_tests.h"
int main(int argc,char** argv) try {
    if(argc==2) {
        const std::string_view mode=argv[1];
        if(mode=="--ifilter-worker" || mode=="--ifilter-worker-test-fault") {
            if(mode=="--ifilter-worker-test-fault") filter_sandbox::observeFilterWorkerStartup();
            return runIFilterWorkerMain(mode=="--ifilter-worker-test-fault");
        }
    }
    CHECK(fs::exists("portable.flag"));
    if(argc==2) {
        std::string_view mode=argv[1];
        CHECK(mode=="--previous" || mode=="--pool");
        return measureIndex(mode=="--previous");
    }
    fs::create_directories("data/docs");
    std::ofstream("data/docs/report.txt")<<"test";
    auto r=parse("report",ToolId::FileSearch);
    r.root=extended(fs::absolute("data/docs").native());
    Engine e;
    CHECK(e.run(r,{}).find("report.txt")!=std::string::npos);
    CHECK(e.run(r,{}).find("data:image/png;base64,iVBOR")!=std::string::npos);
    auto iconBatch=[](unsigned start) {
        for(unsigned i=start;i<start+64;++i) {
            const auto name=L"icon.a03"+std::to_wstring(i);
            Hit hit{extended(fs::absolute(name).native()),name,L"file"};
            CHECK(systemIcon(hit).starts_with(L"data:image/png;base64,"));
        }
    };
    iconBatch(0);
    const auto gdi=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
    const auto user=GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS);
    for(unsigned i=64;i<=320;i+=64) iconBatch(i);
    CHECK(GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS)<=gdi+2);
    CHECK(GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS)<=user+2);
    CHECK(previewText({'a','\n','b'})==L"a\r\nb");
    CHECK(directoryPreview(r.root,{}).find(L"report.txt")!=Str::npos);
    records();
    indexDeltas();
    cursorTests(e);
    blockedReply();
    filterTests();
    outOfProcessFilterTests();
    CHECK(!safe(LR"(C:\Windows\System32\config\software)"));
    CHECK(!safe(LR"(C:\sandbox\Vault.KDB)"));
    CHECK(safe(LR"(C:\sandbox\configuration.txt)"));
    providers(e,r);
    CHECK(!safe(LR"(C:\temp\..\x)"));
    CHECK(!safe(LR"(C:\.ssh\id_rsa)"));
    CHECK(!safe(LR"(C:\docs\a.txt:stream)"));
    CHECK(!safe(LR"(\\.\pipe\fake)"));
    CHECK(!safe(LR"(C:\users\demo\Microsoft\Protect\x)"));
    CHECK(!safe(LR"(C:\users\demo\AppData\Roaming\Microsoft\Credentials\cred)"));
    CHECK(!safe(LR"(C:\users\demo\AppData\Roaming\Microsoft\Vault\vault1)"));
    CHECK(!safe(LR"(C:\users\demo\AppData\Local\Google\Chrome\User Data\Default\Bookmarks)"));
    CHECK(!safe(LR"(C:\users\demo\AppData\Roaming\Mozilla\Firefox\Profiles\abc.default\places.sqlite)"));
    CHECK(!safe(LR"(\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy1)"));
    CHECK(!safe(LR"(C:\Login Data-wal)"));
    CHECK(safe(LR"(C:\workspace\src\crypto\sha256.cpp)"));
    CHECK(safe(LR"(C:\workspace\config\profiles\dev.json)"));
    CHECK(safe(LR"(C:\workspace\src\pipe\client.cpp)"));
    CHECK(safe(LR"(C:\workspace\src\security\policy.md)"));
    CHECK(safe(LR"(C:\workspace\pkg\vault\store.rs)"));
    CHECK(safe(LR"(F:\repos\Crypto\Profiles\Pipe\Security\Vault\mod.rs)"));
    CHECK(safe(LR"(\\?\F:\dev\vault\crypto\security\profiles\pipe\main.cpp)"));
    CHECK(!safe(LR"(\\?\C:\Windows\SYSTEM32\CONFIG)"));
    CHECK(!safe(LR"(\\host\pipe\server)"));
    CHECK(!safe(LR"(C:/Users/me/AppData/LocalLow/Browser/PROFILES)"));
    CHECK(!safe(LR"(C:\users\demo\AppData\Roaming\Microsoft\CRYPTO\keys)"));
    CHECK(!safe(LR"(\\?\UNC\host\share\.SSH\config)"));
    for(auto ext:{L".pem",L".key",L".p8",L".pk8",L".pkcs8",L".pfx",L".p12",L".ppk",
                  L".kdbx",L".kdb",L".psafe3",L".opvault",L".agilekeychain",L".jks",L".keystore"})
        CHECK(!safe(Str(LR"(C:\docs\file)")+ext));
    CHECK(safe(LR"(C:\workspace\Microsoft\cryptography\notes.md)"));
    CHECK(safe(LR"(C:\workspace\system32\configuration\example.json)"));
    CHECK(safe(LR"(C:\workspace\profiles\AppData\Local\sample.txt)"));
    CHECK(safe(LR"(\\host\share\src\pipe\example.h)"));
    auto unc=LR"(\\host\share\)"+Str(160,L'a')+L"\\"+Str(140,L'b');
    CHECK(safe(unc) && extended(unc).starts_with(LR"(\\?\UNC\host\share\)"));
    auto deep=fs::path(r.root)/Str(150,L'x')/Str(140,L'y');
    fs::create_directories(deep);
    std::ofstream(deep/L"长路径.lnk")<<"inert";
    r.query=L"长路径";r.op=L"launcher";
    CHECK(e.run(r,{}).find(".lnk")!=std::string::npos);
    r.query=L"clj";
    CHECK(e.run(r,{}).find(".lnk")!=std::string::npos);
    r.op=L"files";r.query=L"ext:txt report";
    CHECK(e.run(r,{}).find("report.txt")!=std::string::npos);
    r.query=L"regex:^rep.*txt$";
    CHECK(e.run(r,{}).find("report.txt")!=std::string::npos);
    r.query=L"report.txt | 长路径";
    const auto orReply=e.run(r,{});
    CHECK(orReply.find("report.txt")!=std::string::npos && orReply.find(".lnk")!=std::string::npos);
    pipeTest();
    CommandBus b;
    CHECK(Register(b)==Status::Ok);
    busQuery(b,r.root);
    CHECK(b.Dispatch(Summon{ToolId::FileSearch,""})==Status::InvalidArgument);
    CHECK(b.Dispatch(Dismiss{ToolId::FileSearch})==Status::Ok);
    auto image=utf8(fs::path(r.root).append(L"demo.png").native());
    // The shell handoff checks accessibility before invoking the preview callback.
    std::ofstream("data/docs/demo.png",std::ios::binary) << "preview-path-fixture";
    CHECK(b.Dispatch(Summon{ToolId::QuickLook,image})==Status::NotRegistered);
    auto viewer=std::make_unique<Viewer>();
    auto ptr=viewer.get();
    CHECK(b.Register(ToolId::PhotoViewer,std::move(viewer))==Status::Ok);
    CHECK(b.Dispatch(Summon{ToolId::QuickLook,image})==Status::Ok && ptr->seen==wide(image));
    CHECK(b.Dispatch(Summon{ToolId::QuickLook,"C:\\.ssh\\key.png"})==Status::InvalidArgument);
    static Str preview;
    SetPreviewLauncher([](std::wstring_view path) noexcept {
        try { preview.assign(path); return true; }
        catch (...) { return false; }
    });
    for(auto file:{L"notes.md",L"plain.pdf",L"report.txt",L"demo.png",L""}) {
        auto path=utf8(file[0]?(fs::path(r.root)/file).native():r.root);
        preview.clear();
        CHECK(b.Dispatch(Summon{ToolId::QuickLook,path})==Status::Ok);
        CHECK(preview==wide(path));
        CHECK(b.Dispatch(Dismiss{ToolId::QuickLook})==Status::Ok);
        CHECK(ptr->seen==wide(image));
    }
    SetPreviewLauncher(nullptr);
    CommandBus rollback;
    CHECK(rollback.Register(ToolId::Launcher,std::make_unique<Viewer>())==Status::Ok);
    CHECK(Register(rollback)==Status::AlreadyRegistered && !rollback.Contains(ToolId::FileSearch));
    puts("PASS: journal cancellation content OPC favicon commands paths pipe preview registration");
    return 0;
} catch(const std::exception& ex) {fprintf(stderr,"%s\n",ex.what());return 1;}
catch(...) {return 2;}
