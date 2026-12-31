// Purpose: Validate and execute bounded read-only requests
// Entry: Engine::run
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#include "search.h"
#include "mft.h"
#include "content_terms.h"
#include "user_index.h"
#include "SearchExpression.h"
#include "SearchPathPrefixCoalescer.h"
#include "SearchRequestLimits.h"
#include "PinyinEngine.h"
#include "launcher_selection.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <shlobj.h>
#include <algorithm>
#include <stdexcept>
#include <charconv>
#include <cwctype>

namespace coop::search_omni {
using namespace winrt::Windows::Data::Json;
struct Engine::ValidatePool {
    struct Context {
        std::atomic_size_t next{};
        Hit* items{};
        size_t count{};
        Token token{};
        bool (*canRead)(const Str&,bool){};
        HANDLE identity{};
        bool impersonating{};
    };
    std::mutex busy;
    Context* active{};
    PTP_WORK work{};
    static void CALLBACK run(PTP_CALLBACK_INSTANCE,void* param,PTP_WORK) noexcept {
        auto* self=static_cast<ValidatePool*>(param);
        auto* ctx=self->active;
        if(!ctx) return;
        if(ctx->impersonating && !SetThreadToken(nullptr,ctx->identity)) return;
        try {
            while(!ctx->token.cancelled()) {
                const auto i=ctx->next.fetch_add(1,std::memory_order_relaxed);
                if(i>=ctx->count) break;
                auto& hit=ctx->items[i];
                if(hit.validate && ctx->canRead(hit.path,false) &&
                   readableResult(hit.path,hit.kind==L"folder"))
                    hit.validate=false;
            }
        } catch(...) { /* Retry unverified hits on the caller thread. */ }
        if(ctx->impersonating && !RevertToSelf()) std::terminate();
    }
    ValidatePool() noexcept { work=CreateThreadpoolWork(run,this,nullptr); }
    ~ValidatePool() noexcept {
        if(work) {
            WaitForThreadpoolWorkCallbacks(work,TRUE);
            CloseThreadpoolWork(work);
        }
    }
    void validate(Hit* items,size_t count,Token token,bool(*canRead)(const Str&,bool)) {
        if(!work || count<=16 || token.cancelled()) return;
        size_t pending{};
        for(size_t i=0;i<count;++i) if(items[i].validate) ++pending;
        if(pending<=16) return;
        HANDLE raw{};
        const bool impersonating=OpenThreadToken(GetCurrentThread(),TOKEN_IMPERSONATE,TRUE,&raw)!=FALSE;
        if(!impersonating && GetLastError()!=ERROR_NO_TOKEN) return;
        UniqueHandle identity(raw);
        std::unique_lock lock(busy,std::try_to_lock);
        if(!lock.owns_lock()) return;
        Context ctx{};
        ctx.items=items;
        ctx.count=count;
        ctx.token=token;
        ctx.canRead=canRead;
        ctx.identity=identity.get();
        ctx.impersonating=impersonating;
        active=&ctx;
        const size_t lanes=std::min<size_t>(3,(pending-1)/16);
        for(size_t i=0;i<lanes;++i) SubmitThreadpoolWork(work);
        try {
            while(!ctx.token.cancelled()) {
                const auto i=ctx.next.fetch_add(1,std::memory_order_relaxed);
                if(i>=ctx.count) break;
                auto& hit=ctx.items[i];
                if(hit.validate && ctx.canRead(hit.path,false) &&
                   readableResult(hit.path,hit.kind==L"folder"))
                    hit.validate=false;
            }
        } catch(...) { /* Retry unverified hits serially below. */ }
        WaitForThreadpoolWorkCallbacks(work,FALSE);
        active=nullptr;
    }
};
Engine::Engine():volumes(std::make_shared<Volumes>()),users(std::make_shared<UserIndex>()),
                 validator(std::make_shared<ValidatePool>()) {
    (void)fixtureRoot(); // Resolve before starting workers or impersonating a pipe client.
}
struct Apartment {
    HRESULT hr=RoInitialize(RO_INIT_MULTITHREADED);
    ~Apartment(){
        if(SUCCEEDED(hr)) {
            // Standalone callers can release the process's last WinRT apartment between requests.
            if(hr==S_OK) winrt::clear_factory_cache();
            RoUninitialize();
        }
    }
};
Str wide(std::string_view s) {
    const auto n=static_cast<int>(s.size());
    int count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),n,nullptr,0);
    if (!count && n) throw std::invalid_argument("UTF8");
    Str v(count,0);
    if(count) MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),n,v.data(),count);
    return v;
}
static void writeUtf8(View s,std::string& v) {
    const auto n=static_cast<int>(s.size());
    int count=WideCharToMultiByte(CP_UTF8,0,s.data(),n,nullptr,0,nullptr,nullptr);
    v.resize(count);
    if(count) WideCharToMultiByte(CP_UTF8,0,s.data(),n,v.data(),count,nullptr,nullptr);
}
std::string utf8(View s) {
    std::string v;
    writeUtf8(s,v);
    return v;
}
static void lowerInto(View s,Str& out) {
    out.resize(s.size());
    bool nonAscii=false;
    wchar_t* dst=out.data();
    for(size_t i=0;i<s.size();++i) {
        const wchar_t c=s[i];
        nonAscii|=c>127;
        dst[i]=(c>=L'A' && c<=L'Z')?static_cast<wchar_t>(c+(L'a'-L'A')):c;
    }
    if(nonAscii) CharLowerBuffW(dst,static_cast<DWORD>(out.size()));
}
Str lower(View s) {
    Str out;
    lowerInto(s,out);
    return out;
}
Str extended(View path) {
    auto r=foundation::long_path(path);
    return r?std::move(r).value():Str{};
}
const std::optional<Str>& fixtureRoot() {
    // Markers belong to the running binary. A client, CWD change or deleted fixture
    // directory must never redirect discovery or switch a running sandbox to production.
    static const auto root=[]() -> std::optional<Str> {
        Str exe(32768,0);
        const DWORD n=GetModuleFileNameW(nullptr,exe.data(),static_cast<DWORD>(exe.size()));
        if(!n || n>=exe.size()) return Str{};
        exe.resize(n);
        const auto base=fs::path(extended(exe)).parent_path();
        if(base.empty()) return Str{};
        auto absent=[](const fs::path& path) {
            if(GetFileAttributesW(path.c_str())!=INVALID_FILE_ATTRIBUTES) return false;
            const DWORD error=GetLastError();
            return error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND;
        };
        if(absent(base/L"portable.flag")) return std::nullopt;
        const auto data=base/L"data";
        const DWORD attrs=GetFileAttributesW(data.c_str());
        if(attrs==INVALID_FILE_ATTRIBUTES) {
            const DWORD error=GetLastError();
            if(error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND) return std::nullopt;
            return Str{};
        }
        if(attrs&FILE_ATTRIBUTE_REPARSE_POINT) return Str{};
        if(absent(data/L"search-fixture.flag")) return std::nullopt;
        return (data/L"search-fixtures").native();
    }();
    return root;
}
bool fixtureAllows(View path) {
    const auto& root=fixtureRoot();
    if(!root) return true;
    // Use the trusted spelling even on case-sensitive Windows directories.
    return !root->empty() && path.starts_with(*root) &&
           (path.size()==root->size() || path[root->size()]==L'\\') && safe(path);
}
bool safe(View path) {
    Str scratch;
    return safePath(path,scratch);
}
bool safePath(View path,Str& s) {
    if(path.empty()) return false;
    s.resize(path.size());
    bool nonAscii=false;
    wchar_t* dst=s.data();
    for(size_t i=0;i<path.size();++i) {
        wchar_t c=path[i];
        if(c==L'\0') return false;
        if(c==L'/') c=L'\\';
        else if(c>=L'A' && c<=L'Z') c=static_cast<wchar_t>(c+(L'a'-L'A'));
        else if(c>127) nonAscii=true;
        dst[i]=c;
    }
    if(nonAscii) CharLowerBuffW(dst,static_cast<DWORD>(s.size()));
    View sv(s);
    bool unc=false;
    if(sv.starts_with(LR"(\\?\unc\)")) { sv.remove_prefix(8); unc=true; }
    else if(sv.starts_with(LR"(\\?\)")) sv.remove_prefix(4);
    const bool drive=!unc && sv.size()>=3 && sv[0]>=L'a' && sv[0]<=L'z' && sv[1]==L':' && sv[2]==L'\\';
    if(!drive) {
        if(!unc) {
            if(!sv.starts_with(L"\\\\") || sv.starts_with(L"\\\\.\\")) return false;
            sv.remove_prefix(2);
        } else if(sv.starts_with(L".\\")) return false;
    }
    if(sv.find_first_of(L":*?\"<>|",drive?2:0)!=View::npos) return false;
    static const std::unordered_set<View> blocked={
        L".ssh",L".gnupg",L".aws",L".azure",L".kube",L".gcloud",L".terraform.d",L"1password",L"bitwarden",L"keepass",L"keepassxc",L"proton pass",L"nordpass",
        L".git-credentials",L".npmrc",L".pypirc",L".netrc",L"_netrc",L"id_rsa",L"id_ed25519",L"id_ecdsa",L"id_dsa",
        L"authorized_keys",L"known_hosts",L"credentials.json",L"service-account.json",L"secrets.json",L"secrets.yaml",L"secrets.yml",
        L"local state",L"key4.db",L"key3.db",L"cert8.db",L"cert9.db",L"formhistory.sqlite",L"signons.sqlite",L"wand.dat",L"vault.db",
        L"tor browser",L"opera stable",L"opera gx stable",
        L"globalroot",L"system volume information",L"$recycle.bin"
    };
    static const std::unordered_set<View> blockedExt={
        L".pem",L".key",L".p8",L".pk8",L".pkcs8",L".p12",L".pfx",L".kdbx",L".kdb",
        L".psafe3",L".opvault",L".agilekeychain",L".jks",L".keystore",L".ppk",L".rdp"
    };
    // Walk complete components once. Only profile subtrees below AppData are private.
    View previous;
    bool inAppData=false;
    const auto uncShare=drive?View::npos:sv.find(L'\\');
    for(size_t pos=drive?3:0;pos<sv.size();) {
        const auto end=sv.find(L'\\',pos);
        const View part=sv.substr(pos,end-pos);
        if(part.empty() || part.back()==L'.' || part.back()==L' ' || blocked.contains(part) ||
           part.find(L'~')!=View::npos) return false;
        if(previous==L"system32" && part==L"config") return false;
        if(previous==L"microsoft" && (part==L"protect" || part==L"credentials" ||
           part==L"crypto" || part==L"vault")) return false;
        if(!drive && pos>0 && pos-1==uncShare && part==L"pipe") return false;
        if(previous==L"appdata" && (part==L"local" || part==L"roaming" || part==L"locallow")) inAppData=true;
        previous=part;
        if(inAppData && (part==L"user data" || part==L"profiles")) return false;
        switch(part.front()) {
        case L'.': if(part.starts_with(L".env")) return false; break;
        case L'l': if(part.starts_with(L"login data") || part.starts_with(L"logins")) return false; break;
        case L'c': if(part.starts_with(L"cookies")) return false; break;
        case L'w': if(part.starts_with(L"web data")) return false; break;
        case L'n': if(part.starts_with(L"ntuser.dat")) return false; break;
        case L'y': if(part.starts_with(L"ya passman data")) return false; break;
        default: break;
        }
        if(const auto dot=part.rfind(L'.'); dot!=View::npos && part.size()-dot<=14 && dot+1<part.size()) {
            const wchar_t e=part[dot+1];
            if((e==L'p' || e==L'k' || e==L'o' || e==L'a' || e==L'j' || e==L'r') &&
               blockedExt.contains(part.substr(dot))) return false;
        }
        if(end==View::npos) break;
        pos=end+1;
    }
    return true;
}
Request parse(std::string_view bytes,ToolId id) {
    Request r;
    r.external=static_cast<int>(id)==0;
    if(bytes.empty() || bytes.size()>65536 || bytes.find('\0')!=bytes.npos) throw std::invalid_argument("frame");
    Str s=wide(bytes);
    if(r.external || s.front()==L'{') {
        Apartment apartment;
        auto obj=JsonObject::Parse(s);
        auto field=[&](const wchar_t* k) -> Str {
            if(!obj.HasKey(k)) return {};
            auto value=obj.GetNamedString(k);
            if(View(value).find(L'\0')!=View::npos) throw std::invalid_argument("null");
            return Str(value);
        };
        r.op=field(L"op");
        r.query=field(id==ToolId::QuickLook?L"path":L"query");
        r.root=field(L"root");
        r.reply=field(L"reply");
        if(obj.HasKey(L"cursor") && obj.GetNamedValue(L"cursor").ValueType()!=JsonValueType::Null) {
            auto key=obj.GetNamedObject(L"cursor");
            auto rank=key.GetNamedNumber(L"rank");
            if(!(rank>=INT_MIN && rank<=INT_MAX) || rank!=floor(rank)) throw std::invalid_argument("cursor");
            r.cursor.emplace(Str(key.GetNamedString(L"path")),Str(key.GetNamedString(L"name")),Str(key.GetNamedString(L"kind")));
            r.cursor->rank=static_cast<int>(rank);
            for(auto v:{&r.cursor->name,&r.cursor->path,&r.cursor->kind})
                if(v->find(L'\0')!=Str::npos) throw std::invalid_argument("cursor");
        }
        if(obj.HasKey(L"limit")) {
            double n=obj.GetNamedNumber(L"limit");
            if(!(n>=1 && n<=200) || n!=floor(n)) throw std::invalid_argument("limit");
            r.limit=static_cast<size_t>(n);
        }
    } else r.query=std::move(s);
    if(!r.external) r.op=id==ToolId::FileSearch?L"files":id==ToolId::ContentSearch?L"content":id==ToolId::Launcher?L"launcher":L"preview";
    else if(r.op!=L"files" && r.op!=L"content" && r.op!=L"launcher" && r.op!=L"status") throw std::invalid_argument("operation");
    if(r.reply.size()>48 || r.reply.find_first_not_of(L"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")!=Str::npos ||
       (r.external && !r.reply.empty())) throw std::invalid_argument("reply");
    if(r.op!=L"status" && (r.query.empty() || r.query.size()>(id==ToolId::QuickLook?32760u:1024u))) throw std::invalid_argument("query");
    if(!r.root.empty()) {
        if(!safe(r.root)) throw std::invalid_argument("path");
        r.root=extended(r.root);
        if(!fixtureAllows(r.root) || r.root.size()<7 || (r.external && (r.root[5]!=L':' || GetDriveTypeW(r.root.substr(4,3).c_str())!=DRIVE_FIXED)))
            throw std::invalid_argument("drive");
    }
    return r;
}
static void appendQuoted(std::string& out,View value) {
    constexpr char hex[]="0123456789abcdef";
    out+='"';
    char chunk[128];
    size_t chunkLen=0;
    auto flush=[&]{ if(chunkLen) { out.append(chunk,chunkLen); chunkLen=0; } };
    for(size_t i=0;i<value.size();++i) {
        uint32_t c=value[i];
        if(c>=32 && c<128 && c!='"' && c!='\\') {
            chunk[chunkLen++]=static_cast<char>(c);
            if(chunkLen==sizeof(chunk)) flush();
            continue;
        }
        flush();
        if(c=='"' || c=='\\') out+='\\';
        if(c<32) {
            out+="\\u00";
            out+=hex[c>>4];
            out+=hex[c&15];
        } else if(c<128) out+=static_cast<char>(c);
        else {
            if(c>=0xd800 && c<=0xdfff) {
                if(c<0xdc00 && i+1<value.size() && IS_LOW_SURROGATE(value[i+1]))
                    c=0x10000+((c-0xd800)<<10)+(value[++i]-0xdc00);
                else c=0xfffd;
            }
            auto byte=[&](unsigned n){out+=static_cast<char>(n);};
            if(c>=65536) {
                byte(0xf0|(c>>18));
                byte(0x80|((c>>12)&63));
            } else if(c>=2048) byte(0xe0|(c>>12));
            if(c>=2048) byte(0x80|((c>>6)&63));
            else byte(0xc0|(c>>6));
            byte(0x80|(c&63));
        }
    }
    flush();
    out+='"';
}
template<class Integer>
static void number(std::string& out,Integer n) {
    char buf[24];
    out.append(buf,std::to_chars(buf,buf+sizeof buf,n).ptr);
}
static std::string encode(const Results& hits,size_t volumes,Token token,size_t limit=200,
                          const PreindexMetrics* metrics=nullptr) {
    std::string out;
    out.reserve(std::min(limit,hits.size())*256+256);
    out+=R"({"ok":true,"mftVolumes":)";
    number(out,volumes);
    if(metrics) {
        out+=",\"userReady\":";
        out+=metrics->priorityReady?"true":"false";
        out+=R"(,"userEntries":)"; number(out,metrics->cachedEntries);
        out+=R"(,"userRoots":)"; number(out,metrics->cachedRoots);
        out+=R"(,"userWarmMs":)"; number(out,metrics->warmMs);
        out+=",\"userFullReady\":";
        out+=metrics->fullReady?"true":"false";
        out+=R"(,"userVolumes":)"; number(out,metrics->volumes);
        out+=",\"userRestored\":";
        out+=metrics->restored?"true":"false";
    }
    out+=",\"results\":[";
    size_t emitted{};
    size_t cursorStart{},cursorLength{};
    for(const auto& h:hits) {
        if(emitted>=limit) break;
        if(token.cancelled()) return R"({"ok":false,"error":"cancelled"})";
        const auto rollback=out.size();
        if(emitted) out+=',';
        const auto start=out.size();
        out+=R"({"name":)"; appendQuoted(out,h.name);
        out+=R"(,"path":)"; appendQuoted(out,h.path);
        out+=R"(,"kind":)"; appendQuoted(out,h.kind);
        const auto len=out.size()-start;
        if(!h.snippet.empty()) {
            out+=R"(,"snippet":)"; appendQuoted(out,h.snippet);
            out+=R"(,"match_offset":)"; number(out,h.matchOffset);
            out+=R"(,"match_len":)"; number(out,h.matchLen);
        }
        if(!h.icon.empty()) {out+=R"(,"icon":)"; appendQuoted(out,h.icon);}
        if(h.line) {out+=R"(,"line":)"; number(out,h.line);}
        out+='}';
        if(out.size()+len+40>1048576) {
            out.resize(rollback);
            break;
        }
        cursorStart=start;
        cursorLength=len;
        ++emitted;
    }
    out+=R"(],"next":)";
    if(!emitted || emitted==hits.size()) out+="null";
    else {
        out.append(out,cursorStart,cursorLength);
        out+=R"(,"rank":)";
        number(out,hits[emitted-1].rank);
        out+='}';
    }
    out+='}';
    return out;
}
std::vector<Str> roots(const Request& r) {
    if(!r.root.empty()) return {r.root};
    std::vector<Str> out;
    if(fixtureRoot()) {
        for(auto& spec:resolveDefaultRoots(r.external,false)) out.push_back(std::move(spec.path));
        return out;
    }
    for(auto id:{&FOLDERID_Programs,&FOLDERID_CommonPrograms,&FOLDERID_Desktop,&FOLDERID_PublicDesktop,
                 &FOLDERID_Documents,&FOLDERID_Downloads,&FOLDERID_Pictures}) {
        PWSTR p{};
        if(SUCCEEDED(SHGetKnownFolderPath(*id,KF_FLAG_DONT_VERIFY,nullptr,&p))) {
            auto path=extended(p);
            CoTaskMemFree(p);
            if(safe(path) && (!r.external || (path.at(5)==L':' && GetDriveTypeW(path.substr(4,3).c_str())==DRIVE_FIXED))) out.push_back(path);
        }
    }
    return out;
}
namespace {
bool isPureAsciiToken(View v) noexcept {
    return !v.empty() && v.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789._-")==View::npos;
}
bool isPureHanToken(View v) noexcept {
    return !v.empty() && std::all_of(v.begin(),v.end(),[](wchar_t c){return c>=0x4e00 && c<=0x9fff;});
}
uint32_t safeHanMftMask(View v) noexcept {
    const auto m=nameMask(v);
    return m==UINT32_MAX?0u:m;
}
Str asciiLowerCopy(View v) {
    Str out;
    out.reserve(v.size());
    for(auto c:v) out.push_back((c>=L'A' && c<=L'Z')?static_cast<wchar_t>(c+(L'a'-L'A')):c);
    return out;
}
struct ClauseBits {
    uint64_t fixed{};
    uint32_t mft{};
    Str ascii,han;
    wchar_t drive{};
    bool filesOnly{},dirsOnly{};
};
void addLiteralRun(ClauseBits& cb,View rawRun) {
    auto run=asciiLowerCopy(rawRun);
    if(isPureAsciiToken(run)) {
        const auto m=nameMask(run);
        cb.mft|=m;
        cb.fixed|=(uint64_t{m}<<32)|characterMask(run);
        if(run.size()>cb.ascii.size()) cb.ascii=std::move(run);
    } else if(isPureHanToken(rawRun)) {
        cb.mft|=safeHanMftMask(rawRun);
        cb.fixed|=characterMask(rawRun);
        if(rawRun.size()>cb.han.size()) cb.han.assign(rawRun);
    }
}
void addWildcardRuns(ClauseBits& cb,View pat) {
    for(size_t i=0;i<pat.size();) {
        while(i<pat.size() && (pat[i]==L'*' || pat[i]==L'?')) ++i;
        const size_t start=i;
        while(i<pat.size() && pat[i]!=L'*' && pat[i]!=L'?') ++i;
        if(i>start) addLiteralRun(cb,pat.substr(start,i-start));
    }
}
ClauseBits extractClauseBits(const SearchClause& c) {
    ClauseBits cb;
    if(c.isNegated) return cb;
    auto extractLeaf=[&](View pat) {
        if(!c.matchFullPath && !pat.empty()) {
            if(c.hasWildcard) addWildcardRuns(cb,pat);
            else addLiteralRun(cb,pat);
        } else if(c.hasSlashPreFilter && !c.slashAllowBranchA && c.slashAllowBranchB && !c.slashLeafSuffix.empty()) {
            addLiteralRun(cb,c.slashLeafSuffix);
        }
    };
    switch(c.filterType) {
    case SearchFilterType::FileOnly: cb.filesOnly=true; extractLeaf(c.pattern); break;
    case SearchFilterType::FolderOnly: cb.dirsOnly=true; extractLeaf(c.pattern); break;
    case SearchFilterType::Extension:
        cb.filesOnly=true;
        if(!c.extList.empty()) {
            uint64_t allF=UINT64_MAX;
            uint32_t allM=UINT32_MAX;
            for(const auto& ext:c.extList) {
                Str dot=L"."+asciiLowerCopy(ext);
                if(!isPureAsciiToken(dot)) { allF=0; allM=0; break; }
                const auto m=nameMask(dot);
                allM&=m;
                allF&=(uint64_t{m}<<32)|characterMask(dot);
            }
            cb.fixed=allF;
            cb.mft=allM;
            if(c.extList.size()==1) {
                Str dot=L"."+asciiLowerCopy(c.extList[0]);
                if(isPureAsciiToken(dot)) cb.ascii=std::move(dot);
            }
        }
        break;
    case SearchFilterType::Drive: {
        const auto d=static_cast<wchar_t>(std::towupper(c.driveLetter));
        if(d>=L'A' && d<=L'Z') cb.drive=d;
        break;
    }
    case SearchFilterType::PinyinOnly:
        extractLeaf(c.pinyinPattern.empty()?View(c.pattern):View(c.pinyinPattern));
        break;
    case SearchFilterType::None:
    case SearchFilterType::Exact:
    case SearchFilterType::WholeWord:
    case SearchFilterType::StartsWith:
    case SearchFilterType::EndsWith:
    case SearchFilterType::CaseSensitive:
    case SearchFilterType::NoPinyin:
        extractLeaf(c.pattern);
        break;
    case SearchFilterType::Path:
        if(c.hasSlashPreFilter && !c.slashAllowBranchA && c.slashAllowBranchB && !c.slashLeafSuffix.empty())
            addLiteralRun(cb,c.slashLeafSuffix);
        break;
    default: break;
    }
    return cb;
}
IndexPrefilter extractPrefilter(const SearchExpression& expr,bool content) {
    IndexPrefilter out;
    if(expr.hasSeparablePathGroups()) out.dirExpr=&expr;
    if(content || expr.isEmpty()) return out;
    const auto& groups=expr.getOrGroups();
    if(groups.size()==1 && groups[0].clauses.size()==1) {
        const auto& term=groups[0].clauses.front();
        if(!term.matchFullPath && !term.isNegated && term.filterType==SearchFilterType::None && !term.hasWildcard &&
           (isPureAsciiToken(term.pattern) || isPureHanToken(term.pattern)))
            out.rankedTerm=term.pattern;
    }
    // SearchExpression stores CNF: m_orGroups are AND-ed, clauses inside each SearchOrGroup are OR-ed.
    for(const auto& group:groups) {
        if(group.clauses.empty()) continue;
        ClauseBits g=extractClauseBits(group.clauses[0]);
        for(size_t i=1;i<group.clauses.size();++i) {
            auto c=extractClauseBits(group.clauses[i]);
            g.fixed&=c.fixed;
            g.mft&=c.mft;
            g.filesOnly=g.filesOnly && c.filesOnly;
            g.dirsOnly=g.dirsOnly && c.dirsOnly;
            if(g.drive!=c.drive) g.drive=0;
            if(g.ascii!=c.ascii) g.ascii.clear();
            if(g.han!=c.han) g.han.clear();
        }
        out.fixedKeys|=g.fixed;
        out.mftMask|=g.mft;
        out.filesOnly=out.filesOnly || g.filesOnly;
        out.dirsOnly=out.dirsOnly || g.dirsOnly;
        if(g.drive && !out.requiredDrive) out.requiredDrive=g.drive;
        if(g.ascii.size()>out.fastAsciiNeedle.size()) out.fastAsciiNeedle=std::move(g.ascii);
        if(g.han.size()>out.fastHanNeedle.size()) out.fastHanNeedle=std::move(g.han);
    }
    return out;
}
bool alwaysRequiresDiskStat(const SearchExpression& expr) noexcept {
    for(const auto& group:expr.getOrGroups()) {
        if(group.clauses.empty()) continue;
        bool allDisk=true;
        for(const auto& c:group.clauses) {
            const bool isDisk=!c.isNegated &&
                (c.filterType==SearchFilterType::Size || c.filterType==SearchFilterType::Empty ||
                 ((c.filterType==SearchFilterType::DateModified || c.filterType==SearchFilterType::DateCreated) &&
                  c.hasValidDateRange));
            if(!isDisk) { allDisk=false; break; }
        }
        if(allDisk) return true;
    }
    return false;
}
bool exprNeedsPinyin(const SearchExpression& expr) noexcept {
    if(expr.isEmpty()) return false;
    for(const auto& group:expr.getOrGroups()) {
        for(const auto& c:group.clauses) {
            if(c.filterType==SearchFilterType::PinyinOnly) return true;
            if(expr.isPinyinEnabled() && (c.hasWildcard || c.filterType==SearchFilterType::Regex)) return true;
        }
    }
    if(!expr.isPinyinEnabled()) return false;
    for(wchar_t ch:expr.getNormalizedQuery()) {
        if((ch>=L'a' && ch<=L'z') || (ch>=L'A' && ch<=L'Z')) return true;
    }
    return false;
}
struct TransparentWHash {
    using is_transparent = void;
    size_t operator()(View v) const noexcept { return std::hash<View>{}(v); }
    size_t operator()(const Str& s) const noexcept { return std::hash<View>{}(s); }
};
struct TransparentWEqual {
    using is_transparent = void;
    bool operator()(View a,View b) const noexcept { return a==b; }
};
uint64_t computeDirMaskForPrefix(View prefix,const SearchExpression& expr,bool allowPinyin,Str& lastPrefix,uint64_t& lastMask,
                                 Str& pyInit,Str& pyFull,std::string& ai,std::string& af) {
    if(prefix==lastPrefix) return lastMask;
    size_t pos=0;
    if(prefix.starts_with(LR"(\\?\UNC\)") || prefix.starts_with(LR"(\\?\unc\)")) pos=8;
    else if(prefix.starts_with(LR"(\\?\)")) pos=4;
    uint64_t mask=0;
    while(pos<prefix.size()) {
        const size_t slash=prefix.find(L'\\',pos);
        const size_t segEnd=slash==View::npos?prefix.size():slash;
        const View seg=prefix.substr(pos,segEnd-pos);
        if(!seg.empty()) {
            if(allowPinyin && std::any_of(seg.begin(),seg.end(),[](wchar_t c){return c>127;})) {
                PinyinEngine::BuildNormalizedPinyin(seg,ai,af,pyInit,pyFull);
                mask|=expr.computeDirectorySegmentMask(seg,pyInit,pyFull);
            } else mask|=expr.computeDirectorySegmentMask(seg);
        }
        pos=slash==View::npos?prefix.size():slash+1;
    }
    lastPrefix.assign(prefix);
    lastMask=mask;
    return mask;
}
}
std::string Engine::run(const Request& r,Token token) {
    return execute(r,token,roots,accessible);
}
std::string Engine::execute(const Request& r,Token token,std::vector<Str>(*folders)(const Request&),
                            bool(*canRead)(const Str&,bool)) {
    Results hits;
    auto count=volumes->count();
    if(r.op==L"status") {
        const auto metrics=users->metrics();
        return encode(hits,count,token,r.limit,&metrics);
    }
    bool launcher=r.op==L"launcher";
    auto plan=SearchExpression::buildContentPlan(r.query,r.op==L"content");
    auto& expr=plan.fileFilterExpr;
    bool content=r.op==L"content" || plan.hasExplicitContentSyntax;
    const bool indexedFiles=folders==roots && r.root.empty() && !content && r.op==L"files" && !users->paused();
    if(content && plan.contentTerms.empty()) return R"({"ok":false,"error":"missing_terms"})";
    const ContentTerms queryTerms(plan.contentTerms,plan.caseSensitive);
    const uint32_t readyMftMask=(!launcher && r.root.empty() && !fixtureRoot())?volumes->readyDriveMask():0u;
    const size_t required=r.limit+1;
    const size_t slack=(!content && (indexedFiles || count))?std::min<size_t>(16,std::max<size_t>(4,r.limit/4)):0;
    const size_t fetchCap=required+slack;
    hits.reserve(fetchCap+1);
    if((launcher && !content) || (!r.external && r.op==L"files" && r.root.empty() && !content))
        launch(r,hits,token,CommandScope::Available);
    // External launcher requests do not collect browser bookmarks in launch(),
    // but their registry apps must be checked before this engine's own bounded heap.
    if(launcher && r.external && !content && r.root.empty() && !fixtureRoot())
        launcher_detail::selectVerifiedPage(hits,fetchCap,r.cursor?&*r.cursor:nullptr,token,[&](const Hit& hit){
            return canRead(hit.path,false) && (folders!=roots || readableResult(hit.path,false));
        });
    if(r.cursor) std::erase_if(hits,[&](const Hit& h){return !earlier(*r.cursor,h);});
    std::unordered_set<Str,TransparentWHash,TransparentWEqual> seen;
    seen.reserve(fetchCap+1);
    Str foldedScratch,eraseScratch;
    foldedScratch.reserve(256);
    eraseScratch.reserve(256);
    for(const auto& hit:hits) {
        lowerInto(hit.path,foldedScratch);
        seen.emplace(foldedScratch);
    }
    std::make_heap(hits.begin(),hits.end(),earlier);
    auto eraseSeen=[&](View path) {
        lowerInto(path,eraseScratch);
        if(const auto it=seen.find(View(eraseScratch)); it!=seen.end()) seen.erase(it);
    };
    auto dropWorst=[&] {
        std::pop_heap(hits.begin(),hits.end(),earlier);
        eraseSeen(hits.back().path);
        hits.pop_back();
    };
    while(hits.size()>fetchCap) dropWorst();
    bool mftPass=false;
    bool appsOnlyPass=false;
    const auto prefilter=extractPrefilter(expr,content);
    const bool useDirMask=expr.hasSeparablePathGroups();
    const bool needPinyin=exprNeedsPinyin(expr);
    const bool allNeedStat=alwaysRequiresDiskStat(expr);
    const View rootSimple=!prefilter.fastAsciiNeedle.empty()?View(prefilter.fastAsciiNeedle):
        (!prefilter.fastHanNeedle.empty() && safeHanMftMask(prefilter.fastHanNeedle)!=0?View(prefilter.fastHanNeedle):View{});
    bool seeking=content && r.cursor.has_value();
    std::vector<Str> covered;
    Str norm,initials,full,dirPyInit,dirPyFull,lastDirPrefix;
    norm.reserve(64);
    std::string asciiInitials,asciiFull,dirAsciiInit,dirAsciiFull;
    uint64_t lastDirMask{};
    size_t statCalls{};
    ULONGLONG statDeadline{};
    bool statBudgetExhausted=false;
    std::optional<Hit> boundary;
    constexpr View kContent=L"content",kFolder=L"folder",kApp=L"app",kFile=L"file";
    auto acceptWithDir=[&](const Str& p,DWORD attr,uint64_t dirMask,bool hasDirMask) {
        if(token.cancelled()) return false;
        // A known folder may be nested in another root, and also reappear in MFT.
        // Keep overlap suppression stable across page boundaries.
        if(content) for(const auto& prefix:covered) {
            if(p.size()>=prefix.size() && !_wcsnicmp(p.c_str(),prefix.c_str(),prefix.size())) return true;
        }
        if(seeking) {
            if(p==r.cursor->path && mftPass==(r.cursor->rank!=0)) seeking=false;
            return true;
        }
        const bool dir=(attr&FILE_ATTRIBUTE_DIRECTORY)!=0;
        if(content && dir) return true;
        if(!content) {
            if((prefilter.filesOnly && dir) || (prefilter.dirsOnly && !dir)) return true;
            if(prefilter.requiredDrive && pathDriveBit(p)!=driveLetterBit(prefilter.requiredDrive))
                return true;
        }
        const auto cut=p.rfind(L'\\');
        const View name=View(p).substr(cut+1);
        const bool app=appsOnlyPass?isPathSoftware(name,dir):applicationName(name,dir);
        if(launcher && !app && !dir) return true;
        norm.clear();
        initials.clear();
        full.clear();
        bool unicode=false;
        if(!expr.isEmpty()) {
            norm.reserve(name.size());
            for(auto ch:name) {
                unicode|=ch>127;
                norm.push_back(detail::fastTowLower(ch));
            }
            if(unicode && needPinyin) PinyinEngine::BuildNormalizedPinyin(name,asciiInitials,asciiFull,initials,full);
        }
        if(useDirMask && !hasDirMask) {
            dirMask=computeDirMaskForPrefix(View(p).substr(0,cut+1),expr,needPinyin,lastDirPrefix,lastDirMask,
                                            dirPyInit,dirPyFull,dirAsciiInit,dirAsciiFull);
        }
        FileRecord rec{0,0,name,norm,initials,full,dir,attr};
        const auto status=expr.evaluateInMemoryWithDirMask(rec,p[4],dirMask,false,[&]{return p;});
        if(status==SearchExpression::InMemoryMatchStatus::Rejected) return true;
        const int rank=content?int(mftPass):expr.calculateRank(rec)+(app?-1:0);
        const View kind=content?kContent:dir?kFolder:app?kApp:kFile;
        if(!content) {
            // Mirror earlier() with borrowed keys so skipped pages never copy the path or name.
            const HitOrderKey candidate{rank,name,p,kind};
            if(r.cursor && candidate<=orderKey(*r.cursor)) return true;
            if(boundary && candidate<=orderKey(*boundary)) return true;
            if(hits.size()==fetchCap && candidate>=orderKey(hits.front())) return true;
        }
        lowerInto(p,foldedScratch);
        if(seen.contains(View(foldedScratch))) return true;
        if(status==SearchExpression::InMemoryMatchStatus::NeedsDiskStat) {
            if(r.root.empty()) {
                if(statBudgetExhausted) return !allNeedStat;
                if(statCalls>=search_limits::kMaxDiskStatsPerQuery ||
                   ((statCalls&31u)==0 && statDeadline && GetTickCount64()>=statDeadline)) {
                    statBudgetExhausted=true;
                    return !allNeedStat;
                }
                if(statCalls==0) statDeadline=GetTickCount64()+search_limits::kDiskStatBudgetMs;
                ++statCalls;
            } else if((++statCalls&31u)==0 && token.cancelled()) return false;
            if(!expr.matchesWithDirMask(rec,p[4],dirMask,[&]{return p;})) return true;
        }
        Hit h{p,Str(name),Str(kind)};
        h.validate=!content && (mftPass || indexedFiles || r.external);
        h.rank=rank;
        if(content) {
            if(!scan(h,queryTerms,token)) return true;
            seen.emplace(foldedScratch);
            hits.push_back(std::move(h));
            return hits.size()<required;
        }
        if(hits.size()==fetchCap) dropWorst();
        seen.emplace(foldedScratch);
        hits.push_back(std::move(h));
        std::push_heap(hits.begin(),hits.end(),earlier);
        return true;
    };
    auto accept=[&](const Str& p,DWORD attr){return acceptWithDir(p,attr,0,false);};
    auto collect=[&]{
        bool more=true;
        mftPass=false;
        const PageBound page{hits,fetchCap};
        if(indexedFiles) {
            const bool skipUsers=readyMftMask!=0 && users->isStarted() && users->rootsResolved() &&
                                 !users->hasFixedDrives() && ((users->priorityDriveMask()&~readyMftMask)==0);
            if(!skipUsers) {
                more=users->visitFiles(token,acceptWithDir,prefilter,
                    [&]{return hits.empty() && !boundary && !r.cursor && !count;},&page,readyMftMask);
            }
        } else for(auto& root:folders(r)) {
            bool complete=false;
            more=folders==roots && !r.root.empty() ? users->visitLive(root,token,accept,rootSimple,&complete)
                                                   : users->visit(root,token,accept,rootSimple,&complete);
            if(!more) break;
            if(content && complete) covered.push_back(root.ends_with(L'\\')?root:root+L"\\");
        }
        if(more && folders==roots && r.root.empty() && !content && (launcher || (!r.external && r.op==L"files"))) {
            appsOnlyPass=true;
            for(auto& spec:resolvePathRoots(r.external)) {
                if(!(more=users->visit(spec,token,accept,rootSimple,nullptr))) break;
            }
            appsOnlyPass=false;
        }
        if(more && count && !launcher && r.root.empty() && !fixtureRoot()) {
            mftPass=true;
            volumes->visitPrefiltered(prefilter,token,accept,&page);
        }
    };
    bool sortedHits=false;
    for(;;) {
        collect();
        if(content || token.cancelled()) break;
        // Only touch disk for the final page. Over-fetch slack absorbs deleted
        // or denied rows without rescanning the full index.
        const bool fullFetch=hits.size()==fetchCap;
        if(fullFetch) boundary=hits.front();
        std::sort_heap(hits.begin(),hits.end(),earlier);
        const size_t primaryEnd=std::min(required,hits.size());
        if(indexedFiles && !token.cancelled())
            validator->validate(hits.data(),primaryEnd,token,canRead);
        size_t write{};
        for(size_t i=0;i<primaryEnd;++i) {
            if(token.cancelled()) break;
            auto& hit=hits[i];
            if(!hit.validate || (canRead(hit.path,false) && (folders!=roots || readableResult(hit.path,hit.kind==L"folder")))) {
                hit.validate=false;
                if(write!=i) hits[write]=std::move(hit);
                ++write;
            } else eraseSeen(hit.path);
        }
        for(size_t i=primaryEnd;i<hits.size() && write<required && !token.cancelled();++i) {
            auto& hit=hits[i];
            if(!hit.validate || (canRead(hit.path,false) && (folders!=roots || readableResult(hit.path,hit.kind==L"folder")))) {
                hit.validate=false;
                if(write!=i) hits[write]=std::move(hit);
                ++write;
            } else eraseSeen(hit.path);
        }
        if(token.cancelled()) break;
        hits.erase(hits.begin()+static_cast<ptrdiff_t>(write),hits.end());
        if(!fullFetch || hits.size()>=required || statBudgetExhausted) {
            if(hits.size()>required) hits.erase(hits.begin()+static_cast<ptrdiff_t>(required),hits.end());
            sortedHits=true;
            break;
        }
        std::make_heap(hits.begin(),hits.end(),earlier);
    }
    if(token.cancelled()) return R"({"ok":false,"error":"cancelled"})";
    if(seeking) return R"({"ok":false,"error":"stale_cursor"})";
    if(!content && !sortedHits) std::sort_heap(hits.begin(),hits.end(),earlier);
    if(folders==roots) for(size_t i=0;i<std::min(r.limit,hits.size()) && !token.cancelled();++i) {
        auto& hit=hits[i];
        if(hit.icon.empty()) hit.icon=systemIcon(hit);
    }
    return encode(hits,count,token,r.limit);
}
}
