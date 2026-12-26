// Purpose: round-trip a generated task and inspect two portable shortcuts.
// Entry: todo.
// Scope: new per-run directories passed explicitly to the release CLI and host.
// Thread: controller owns COM, child receives a synthetic passphrase via stdin.
// Ownership: retain the original data as evidence and restore into an empty store.
// Failure: require parsed task equality, encrypted envelope, targets and removal.
#include "suite_tail.h"
#include <shobjidl.h>
#include <wrl/client.h>
namespace physical::tail {
namespace {
using Microsoft::WRL::ComPtr;
bool pointsTo(const fs::path& file,const fs::path& exe) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persisted;
    wchar_t path[32768]{};
    return fs::is_regular_file(file) && fs::file_size(file)>0 &&
        SUCCEEDED(CoCreateInstance(CLSID_ShellLink,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&link))) &&
        SUCCEEDED(link.As(&persisted)) && SUCCEEDED(persisted->Load(file.c_str(),STGM_READ)) &&
        link->GetPath(path,32768,nullptr,SLGP_RAWPATH)==S_OK && !_wcsicmp(path,exe.c_str());
}
bool links(Context& c) {
    // Session exclusively created and pinned release/data, archived with the run on shutdown.
    auto data=c.release/L"data"/("shortcuts-"+guid());
    auto desktop=data/L"Desktop",programs=data/L"Programs";
    if(!fs::create_directory(data) || !fs::create_directory(desktop) || !fs::create_directory(programs))
        return false;
    J req={{"op","shortcuts_create"},{"data_dir",name(data)},{"desktop_dir",name(desktop)},
           {"programs_dir",name(programs)}};
    auto a=desktop/L"Co-op Tools.lnk",b=programs/L"Co-op Tools.lnk",exe=c.release/L"CoopTools.exe";
    bool created=summon(c,28,req.dump()) && pointsTo(a,exe) && pointsTo(b,exe);
    req["op"]="portable_clean";
    bool cleaned=summon(c,28,req.dump()) && !fs::exists(a) && !fs::exists(b) && !fs::exists(data/L"shortcuts.json");
    return created && cleaned;
}
J load(const fs::path& path) {
    if(!fs::is_regular_file(path) || fs::file_size(path)>1024*1024) return {};
    std::ifstream stream(path,std::ios::binary);
    auto doc=J::parse(stream,nullptr,false);
    return doc.is_object()?doc:J::object();
}
J cli(Context& c,const fs::path& data,std::wstring args,const std::string& secret={}) {
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
    HANDLE r{},w{};
    if(!CreatePipe(&r,&w,&sa,4096)) return J::object();
    auto input=own(r),write=own(w);
    DWORD n{};
    if(!secret.empty() && (!WriteFile(write.get(),secret.data(),DWORD(secret.size()),&n,nullptr) ||
        n!=secret.size())) return J::object();
    write.reset();
    auto output=c.work/("todo-"+guid()+".json");
    auto log=own(CreateFileW(output.c_str(),GENERIC_WRITE,0,&sa,CREATE_NEW,0,nullptr));
    args+=L" --json --data-dir \""+data.native()+L"\"";
    Child child;
    if(!log || !child.start(c,c.release/L"coop-tools-cli.exe",args,c.work,input.get(),log.get()) ||
       !until(16000,[&]{return child.exited();})) return J::object();
    DWORD code{};
    log.reset();
    if(!GetExitCodeProcess(child.process.get(),&code) || code) return J::object();
    return load(output);
}
}
Result todo(Context& c) {
    bool shortcuts=links(c);
    auto data=c.work/L"todo-source",blank=c.work/L"todo-cleared",pack=c.work/L"sample.ctpack";
    auto title=guid();
    if(!fs::create_directory(data) || !fs::create_directory(blank)) return {false,"todo directory collision"};
    J task={{"op","todo_add"},{"title",title},{"note","fixture"},{"data_dir",name(data)}};
    bool added=summon(c,28,task.dump());
    auto original=cli(c,data,L"todo tasks")["tasks"];
    bool one=added && original.is_array() && original.size()==1 && original[0]["title"]==title &&
             original[0]["note"]=="fixture";
    auto options=L"\""+pack.native()+L"\" --no-settings --no-scripts --offline --secrets-stdin";
    auto secret=J{{"passphrase",guid()}}.dump()+"\n";
    bool exported=one && cli(c,data,L"pack export --out "+options,secret).value("success",false);
    auto wire=exported?load(pack):J::object();
    bool encrypted=wire.value("encrypted",false) && wire.value("cipher","")=="aes-256-gcm" &&
        !wire.value("ciphertext","").empty() && wire.dump().find(title)==std::string::npos;
    auto empty=cli(c,blank,L"todo tasks")["tasks"];
    bool imported=encrypted && empty.is_array() && empty.empty() &&
        cli(c,blank,L"pack import --in "+options,secret).value("restoredTodoTasks",0)==1;
    bool equal=imported && cli(c,blank,L"todo tasks")["tasks"]==original;
    return {equal && shortcuts,std::format("task={} AES-256-GCM={} restored={} exact={} links verified+removed={}",
        one,encrypted,imported,equal,shortcuts)};
}
}
