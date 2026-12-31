// Purpose: Offline browser catalog, system command aliases and arithmetic
// Entry: launch, bookmarks
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#include "search.h"
#include "user_index.h"
#include <wincodec.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include "launcher_selection.h"
#include <winsqlite/winsqlite3.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <charconv>
#include <cmath>
#include <algorithm>
#include <list>
#include <unordered_map>
namespace coop::search_omni {
namespace {
using namespace winrt::Windows::Data::Json;
struct Calculator {
    View expr;
    int depth{};
    void skip(){while(!expr.empty() && iswspace(expr.front())) expr.remove_prefix(1);}
    bool eat(wchar_t c) {
        skip();if(expr.empty() || expr.front()!=c) return false;
        expr.remove_prefix(1);return true;
    }
    double value(int min=0) {
        if(++depth>32) throw 0;
        double x{};
        if(eat(L'(')) {
            x=value();
            if(!eat(L')')) throw 0;
        } else if(eat(L'-')) x=-value(3);
        else if(eat(L'+')) x=value(3);
        else {
            auto n=expr.find_first_not_of(L"0123456789.");
            auto s=utf8(expr.substr(0,n));
            const auto end=s.data()+s.size();
            auto [p,err]=std::from_chars(s.data(),end,x);
            if(err!=std::errc{} || p!=end) throw 0;
            expr.remove_prefix(s.size());
        }
        while(true) {
            skip();
            auto c=expr.empty()?L'\0':expr.front();
            int prec=(c==L'+'||c==L'-')?1:(c==L'*'||c==L'/'||c==L'%'||c==L'×'||c==L'÷')?2:c==L'^'?3:0;
            if(!prec || prec<min) break;
            expr.remove_prefix(1);
            double y=value(prec+(c!=L'^'));
            switch(c) {
            case L'+':x+=y;break;
            case L'-':x-=y;break;
            case L'*':case L'×':x*=y;break;
            case L'/':case L'÷':if(y==0) throw 0;x/=y;break;
            case L'%':if(y==0) throw 0;x=std::fmod(x,y);break;
            case L'^':x=std::pow(x,y);break;
            }
        }
        --depth;
        if(!std::isfinite(x)) throw 0;
        return x;
    }
};
struct CommandSpec { View id,en,zh,aliases; };
constexpr CommandSpec commands[]{
#include "commands.inc"
};
struct IndexedCommand {
    CommandSpec spec;
    Str aliases,en,zh;
    bool blocked;
};
const auto& commandIndex() {
    static const auto index=[] {
        std::vector<IndexedCommand> entries;
        entries.reserve(std::size(commands));
        for(const auto& cmd:commands) {
            const auto id=cmd.id;
            const bool blocked=id==L"env" || id==L"regedit" || id==L"cmd" || id==L"wt" ||
                               id==L"netplwiz" || id==L"hosts";
            entries.push_back({cmd,lower(cmd.aliases),lower(cmd.en),lower(cmd.zh),blocked});
        }
        return entries;
    }();
    return index;
}
struct ProfileStamp {
    DWORD volume,indexHigh,indexLow,sizeHigh,sizeLow,timeHigh,timeLow;
    bool operator==(const ProfileStamp&) const=default;
};
std::optional<ProfileStamp> stamp(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    if(!file || !GetFileInformationByHandle(file,&info)) return {};
    return ProfileStamp{info.dwVolumeSerialNumber,info.nFileIndexHigh,info.nFileIndexLow,
        info.nFileSizeHigh,info.nFileSizeLow,info.ftLastWriteTime.dwHighDateTime,info.ftLastWriteTime.dwLowDateTime};
}
// Serialize fills per cache. A hit still checks current access and identity, but
// reads no payload. Never publish an interrupted load or a replaced profile.
template<class T,size_t Budget>
class ProfileCache {
    struct Entry {
        Str path;
        ProfileStamp version;
        std::shared_ptr<const T> data;
        size_t cost;
        ULONGLONG retry;
    };
    std::mutex gate;
    std::list<Entry> lru;
    size_t bytes{};
public:
    template<class Load>
    std::shared_ptr<const T> get(const fs::path& path,Token token,Load load) {
        std::lock_guard guard(gate);
        if(token.cancelled()) return {};
        auto file=checkedFile(path.native(),true);
        const auto version=stamp(file.get());
        for(auto it=lru.begin();it!=lru.end();++it) {
            if(it->path!=path.native()) continue;
            if(version && it->version==*version && (it->data || GetTickCount64()<it->retry)) {
                lru.splice(lru.begin(),lru,it);
                return lru.front().data;
            }
            bytes-=it->cost;
            lru.erase(it);
            break;
        }
        if(!version) return {};
        auto data=load(file.get());
        if(token.cancelled() || stamp(checkedFile(path.native(),true).get())!=version) return {};
        const size_t cost=sizeof(Entry)+(path.native().size()+1)*sizeof(wchar_t)+(data?data->cost():0);
        if(cost<=Budget) {
            while(lru.size()>=64 || bytes+cost>Budget) {
                bytes-=lru.back().cost;
                lru.pop_back();
            }
            lru.push_front({path.native(),*version,data,cost,GetTickCount64()+5000});
            bytes+=cost;
        }
        return data;
    }
};
std::vector<BYTE> readProfile(HANDLE file,DWORD max) {
    LARGE_INTEGER len{};
    if(!GetFileSizeEx(file,&len) || len.QuadPart<=0 || len.QuadPart>max) return {};
    std::vector<BYTE> bytes(len.LowPart);
    DWORD n{};
    if(!ReadFile(file,bytes.data(),len.LowPart,&n,nullptr) || n!=len.LowPart) return {};
    return bytes;
}
struct OfflineDb {
    std::vector<BYTE> bytes;
    sqlite3* db{};
    sqlite3_stmt* query{};
    ~OfflineDb(){sqlite3_finalize(query);sqlite3_close(db);}
    void monitor(const Token* token) const {
        sqlite3_progress_handler(db,1000,[](void* t)->int{return static_cast<Token*>(t)->cancelled();},const_cast<Token*>(token));
    }
    bool open(HANDLE file,const char* sql,const Token* token) {
        bytes=readProfile(file,96*1024*1024);
        if(bytes.size()<100 || memcmp(bytes.data(),"SQLite format 3",16)) return false;
        // A private main-file snapshot ignores uncheckpointed WAL entries. Never open the live DB for writing.
        bytes[18]=bytes[19]=1;
        if(sqlite3_open_v2(":memory:",&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,nullptr)!=SQLITE_OK) return false;
        auto size=static_cast<sqlite3_int64>(bytes.size());
        if(sqlite3_deserialize(db,"main",bytes.data(),size,size,SQLITE_DESERIALIZE_READONLY)!=SQLITE_OK) return false;
        sqlite3_limit(db,SQLITE_LIMIT_LENGTH,1024*1024);
        sqlite3_exec(db,"PRAGMA trusted_schema=OFF; PRAGMA temp_store=MEMORY; PRAGMA query_only=ON",nullptr,nullptr,nullptr);
        monitor(token);
        const auto result=sqlite3_prepare_v2(db,sql,-1,&query,nullptr);
        sqlite3_progress_handler(db,0,nullptr,nullptr);
        return result==SQLITE_OK;
    }
    mutable std::mutex gate;
    size_t cost() const {return sizeof(*this)+bytes.capacity();}
    Str icon(const Str& url,Token token) const {
        std::lock_guard guard(gate);
        if(!query || token.cancelled()) return {};
        struct Cleanup {
            const OfflineDb& source;
            ~Cleanup(){
                sqlite3_progress_handler(source.db,0,nullptr,nullptr);
                sqlite3_reset(source.query);
                sqlite3_clear_bindings(source.query);
            }
        } cleanup{*this};
        monitor(&token);
        sqlite3_reset(query);
        if(sqlite3_bind_text16(query,1,url.c_str(),-1,SQLITE_TRANSIENT)!=SQLITE_OK || sqlite3_step(query)!=SQLITE_ROW) return {};
        auto data=static_cast<const BYTE*>(sqlite3_column_blob(query,0));
        auto len=sqlite3_column_bytes(query,0);
        if(!data || len<24 || len>49152 || memcmp(data,"\x89PNG\r\n\x1a\n",8)) return {};
        DWORD count{};
        constexpr DWORD flags=CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF;
        if(!CryptBinaryToStringW(data,len,flags,nullptr,&count)) return {};
        Str encoded(count,0);
        if(!CryptBinaryToStringW(data,len,flags,encoded.data(),&count)) return {};
        encoded.resize(count);
        return L"data:image/png;base64,"+encoded;
    }
};
struct BrowserApartment {
    std::optional<HRESULT> hr;
    bool ensure() {
        if(!hr) hr=RoInitialize(RO_INIT_MULTITHREADED);
        return SUCCEEDED(*hr) || *hr==RPC_E_CHANGED_MODE;
    }
    ~BrowserApartment() {
        if(hr && SUCCEEDED(*hr)) {
            if(*hr==S_OK) winrt::clear_factory_cache();
            RoUninitialize();
        }
    }
};
struct Bookmark {
    Str name,url,foldedName,foldedUrl;
    bool matchesQuery(View q) const {
        if(foldedName.find(q)!=Str::npos || foldedUrl.find(q)!=Str::npos) return true;
        return std::any_of(name.begin(),name.end(),[](wchar_t c){return c>127;}) &&
            (PinyinEngine::GetInitials(name).find(q)!=Str::npos || PinyinEngine::GetFullPinyin(name).find(q)!=Str::npos);
    }
};
constexpr size_t bookmarkBudget=64u<<20;
struct Snapshot {
    std::vector<Bookmark> rows;
    size_t strings{};
    size_t cost() const {return sizeof(*this)+rows.capacity()*sizeof(Bookmark)+strings;}
};
template<class Overflow>
std::shared_ptr<Snapshot> loadBookmarks(HANDLE file,bool firefox,Token token,BrowserApartment& apartment,Overflow overflow) {
    auto snapshot=std::make_shared<Snapshot>();
    auto add=[&](Str name,Str url){
        if(name.empty() || name.size()>1024 || url.size()>8192 || token.cancelled()) return;
        auto folded=lower(url);
        auto start=url.find(L"://");
        if(start==Str::npos) return;
        auto authority=View(url).substr(start+3);
        authority=authority.substr(0,authority.find_first_of(L"/?#"));
        if(!(folded.starts_with(L"https://") || folded.starts_with(L"http://")) ||
           url.find_first_of(L"\r\n\t \\")!=Str::npos || url.find(L'\0')!=Str::npos ||
           name.find(L'\0')!=Str::npos || authority.empty() || authority.find(L'@')!=View::npos) return;
        auto title=lower(name);
        // A join can expand a small database into many copies of long URLs.
        // Keep processing the tail as a bounded page, never cache a partial snapshot.
        if(snapshot->cost()>bookmarkBudget) {
            overflow(Bookmark{std::move(name),std::move(url),std::move(title),std::move(folded)});
            return;
        }
        snapshot->strings+=(name.capacity()+url.capacity()+title.capacity()+folded.capacity()+4)*sizeof(wchar_t);
        snapshot->rows.push_back({std::move(name),std::move(url),std::move(title),std::move(folded)});
    };
    if(firefox) {
        OfflineDb db;
        if(!db.open(file,"SELECT b.title,p.url FROM moz_bookmarks b JOIN moz_places p ON b.fk=p.id WHERE b.type=1 LIMIT 50000",&token))
            return {};
        db.monitor(&token);
        while(!token.cancelled()) {
            const int rc=sqlite3_step(db.query);
            if(rc==SQLITE_DONE) return snapshot;
            if(rc!=SQLITE_ROW) return {};
            auto title=static_cast<const wchar_t*>(sqlite3_column_text16(db.query,0));
            const auto titleBytes=sqlite3_column_bytes16(db.query,0);
            auto url=static_cast<const wchar_t*>(sqlite3_column_text16(db.query,1));
            const auto urlBytes=sqlite3_column_bytes16(db.query,1);
            if(title && url && titleBytes<=2048 && urlBytes<=16384)
                add(Str(title,static_cast<size_t>(titleBytes)/2),Str(url,static_cast<size_t>(urlBytes)/2));
        }
        return {};
    }
    auto bytes=readProfile(file,16*1024*1024);
    if(bytes.empty() || !apartment.ensure()) return {};
    try {
        auto s=wide({reinterpret_cast<const char*>(bytes.data()),bytes.size()});
        if(s.front()==0xfeff) s.erase(0,1);
        auto tree=JsonObject::Parse(s).GetNamedObject(L"roots");
        auto walk=[&](auto&& self,const JsonObject& obj,int depth)->void {
            if(depth>=48 || token.cancelled()) return;
            if(obj.HasKey(L"url")) add(Str(obj.GetNamedString(L"name")),Str(obj.GetNamedString(L"url")));
            if(obj.HasKey(L"children")) for(auto child:obj.GetNamedArray(L"children")) {
                if(token.cancelled()) break;
                if(child.ValueType()==JsonValueType::Object) self(self,child.GetObject(),depth+1);
            }
        };
        for(auto root:tree) if(root.Value().ValueType()==JsonValueType::Object) walk(walk,root.Value().GetObject(),0);
        return snapshot;
    } catch(const winrt::hresult_error&) {} catch(const std::invalid_argument&) {}
    return {};
}
Str bookmarkKey(const Hit& hit) {
    const auto& order=*hit.bookmarkOrder;
    Str key=order.path;
    key.push_back(L'\0');
    key+=order.name;
    return key;
}
struct BookmarkPage {
    Results& hits;
    size_t limit;
    Token token;
    const Hit* after;
    BrowserApartment apartment;
    struct Source { fs::path profile; bool firefox; };
    std::unordered_map<Str,const Source*> selected;
    std::list<Source> sources;

    BookmarkPage(Results& page,size_t count,Token current,const Hit* cursor)
        :hits(page),limit(count),token(current),after(cursor) {
        std::make_heap(hits.begin(),hits.end(),earlier);
        selected.reserve(limit+1);
        for(const auto& hit:hits)
            if(hit.kind==L"bookmark") selected.emplace(bookmarkKey(hit),nullptr);
    }
    void offer(Hit hit,const Source* source) {
        if(!limit || (after && !earlier(*after,hit)) || (hits.size()>=limit && earlier(hits.front(),hit))) return;
        auto key=bookmarkKey(hit);
        if(auto it=selected.find(key);it!=selected.end()) {
            // Equal canonical keys can occur in another row, overflow tail or profile.
            // Pick a stable original representative instead of depending on enumeration order.
            const auto& order=*hit.bookmarkOrder;
            auto current=std::find_if(hits.begin(),hits.end(),[&](const Hit& h){
                return h.bookmarkOrder && h.bookmarkOrder->name==order.name && h.bookmarkOrder->path==order.path;
            });
            if(current!=hits.end() && (earlier(hit,*current) || (!earlier(*current,hit) &&
               std::tie(hit.name,hit.path)<std::tie(current->name,current->path)))) {
                const bool changedRank=hit.rank!=current->rank;
                *current=std::move(hit);
                it->second=source;
                if(changedRank) std::make_heap(hits.begin(),hits.end(),earlier);
            }
            return;
        }
        if(hits.size()>=limit && !earlier(hit,hits.front())) return;
        selected.emplace(std::move(key),source);
        if(hits.size()>=limit) {
            std::pop_heap(hits.begin(),hits.end(),earlier);
            if(hits.back().kind==L"bookmark") selected.erase(bookmarkKey(hits.back()));
            hits.pop_back();
        }
        hits.push_back(std::move(hit));
        std::push_heap(hits.begin(),hits.end(),earlier);
    }
    void collect(const fs::path& profile,View q,bool firefox) {
        static ProfileCache<Snapshot,bookmarkBudget> cache;
        if(!limit || token.cancelled()) return;
        const auto path=profile/(firefox?L"places.sqlite":L"Bookmarks");
        Results tail;
        auto snapshot=cache.get(path,token,[&](HANDLE file){
            std::unique_ptr<BookmarkPage> overflow;
            return loadBookmarks(file,firefox,token,apartment,[&](Bookmark row){
                if(!row.matchesQuery(q)) return;
                if(!overflow) overflow=std::make_unique<BookmarkPage>(tail,limit,token,after);
                Hit hit{std::move(row.url),std::move(row.name),L"bookmark"};
                hit.rank=row.foldedName==q?0:2;
                overflow->offer(std::move(hit),nullptr);
            });
        });
        if(!snapshot) return;
        const Source* source=nullptr;
        for(const auto& row:snapshot->rows) {
            if(token.cancelled()) return;
            if(!row.matchesQuery(q)) continue;
            Hit hit{row.url,row.name,L"bookmark"};
            hit.rank=row.foldedName==q?0:2;
            if(!source) source=&sources.emplace_back(Source{profile,firefox});
            offer(std::move(hit),source);
        }
        for(auto& hit:tail) {
            if(!source) source=&sources.emplace_back(Source{profile,firefox});
            offer(std::move(hit),source);
        }
    }
    void icons() {
        static ProfileCache<OfflineDb,128u<<20> cache;
        std::unordered_map<const Source*,std::vector<Hit*>> groups;
        for(auto& hit:hits) if(hit.kind==L"bookmark") {
            auto it=selected.find(bookmarkKey(hit));
            if(it!=selected.end() && it->second) groups[it->second].push_back(&hit);
        }
        for(const auto& [source,items]:groups) {
            if(token.cancelled()) return;
            const auto path=source->profile/(source->firefox?L"favicons.sqlite":L"Favicons");
            const auto sql=source->firefox?
                "SELECT i.data FROM moz_pages_w_icons p JOIN moz_icons_to_pages m ON p.id=m.page_id JOIN moz_icons i ON m.icon_id=i.id WHERE p.page_url=? ORDER BY abs(i.width-32) LIMIT 1":
                "SELECT b.image_data FROM icon_mapping m JOIN favicon_bitmaps b ON m.icon_id=b.icon_id WHERE m.page_url=? ORDER BY abs(b.width-32) LIMIT 1";
            auto iconDb=cache.get(path,token,[&](HANDLE file){
                auto db=std::make_shared<OfflineDb>();
                if(!db->open(file,sql,&token)) db.reset();
                return db;
            });
            if(iconDb) for(auto hit:items) {
                if(token.cancelled()) return;
                hit->icon=iconDb->icon(hit->path,token);
            }
        }
    }
};
Str pngIcon(View path,bool folder,bool actual) {
    using foundation::ComPtr;
    struct Apartment {
        HRESULT result=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        ~Apartment(){if(SUCCEEDED(result)) CoUninitialize();}
    } apartment;
    struct Icon {
        SHFILEINFOW info{};
        ~Icon(){if(info.hIcon) DestroyIcon(info.hIcon);}
    } icon;
    Str target(path);
    if(target.starts_with(LR"(\\?\)") && target.size()<MAX_PATH) target.erase(0,4);
    UINT flags=SHGFI_ICON|SHGFI_SMALLICON;
    if(!actual) flags|=SHGFI_USEFILEATTRIBUTES;
    const auto attrs=folder?FILE_ATTRIBUTE_DIRECTORY:FILE_ATTRIBUTE_NORMAL;
    if(target.starts_with(L"shell:AppsFolder\\")) {
        PIDLIST_ABSOLUTE pidl{};
        if(FAILED(SHParseDisplayName(target.c_str(),nullptr,&pidl,0,nullptr))) return {};
        struct Owner { PIDLIST_ABSOLUTE id; ~Owner(){ILFree(id);} } holder{pidl};
        if(!SHGetFileInfoW(reinterpret_cast<LPCWSTR>(reinterpret_cast<ULONG_PTR>(pidl)),0,&icon.info,sizeof(icon.info),flags|SHGFI_PIDL))
            return {};
    } else if(!SHGetFileInfoW(target.c_str(),attrs,&icon.info,sizeof(icon.info),flags)) return {};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(nullptr,0));
    if(!stream || !icon.info.hIcon ||
       FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))) ||
       FAILED(factory->CreateBitmapFromHICON(icon.info.hIcon,&bitmap)) ||
       FAILED(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder)) ||
       FAILED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache)) ||
       FAILED(encoder->CreateNewFrame(&frame,nullptr)) || FAILED(frame->Initialize(nullptr)) ||
       FAILED(frame->WriteSource(bitmap.Get(),nullptr)) || FAILED(frame->Commit()) ||
       FAILED(encoder->Commit())) return {};
    STATSTG stat{};
    if(FAILED(stream->Stat(&stat,STATFLAG_NONAME)) || !stat.cbSize.QuadPart ||
       stat.cbSize.QuadPart>16384 || FAILED(stream->Seek({},STREAM_SEEK_SET,nullptr))) return {};
    std::vector<BYTE> data(stat.cbSize.LowPart);
    ULONG n{};
    if(FAILED(stream->Read(data.data(),stat.cbSize.LowPart,&n)) || n!=stat.cbSize.LowPart) return {};
    DWORD count{};
    constexpr auto mode=CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF;
    if(!CryptBinaryToStringW(data.data(),n,mode,nullptr,&count)) return {};
    Str encoded(count,0);
    if(!CryptBinaryToStringW(data.data(),n,mode,encoded.data(),&count)) return {};
    encoded.resize(count);
    return L"data:image/png;base64,"+encoded;
}
}
void bookmarks(const fs::path& profile,View q,Results& hits,size_t limit,Token token,bool firefox,const Hit* after) {
    BookmarkPage page(hits,limit,token,after);
    page.collect(profile,q,firefox);
    page.icons();
}
Str systemIcon(const Hit& hit) {
    if(hit.kind!=L"file" && hit.kind!=L"content" && hit.kind!=L"app" && hit.kind!=L"folder") return {};
    const bool folder=hit.kind==L"folder";
    const bool actual=hit.kind==L"app" && (lower(hit.name).ends_with(L".exe") ||
        hit.path.starts_with(L"shell:AppsFolder\\"));
    const auto dot=hit.name.rfind(L'.');
    Str key=actual?lower(hit.path):folder?L"folder":dot==Str::npos?L"file":lower(View(hit.name).substr(dot));
    static std::mutex gate;
    using Entries=std::list<std::pair<Str,Str>>;
    static Entries lru;
    static std::unordered_map<Str,Entries::iterator> cache;
    {
        std::lock_guard guard(gate);
        if(auto it=cache.find(key);it!=cache.end()) {
            lru.splice(lru.begin(),lru,it->second);
            return it->second->second;
        }
    }
    auto data=pngIcon(hit.path,folder,actual);
    if(!data.empty()) {
        std::lock_guard guard(gate);
        if(auto it=cache.find(key);it!=cache.end()) {
            lru.splice(lru.begin(),lru,it->second);
            return it->second->second;
        }
        lru.emplace_front(std::move(key),data);
        try { cache.emplace(lru.front().first,lru.begin()); }
        catch(...) {lru.pop_front(); throw;}
        if(cache.size()>256) {
            cache.erase(lru.back().first);
            lru.pop_back();
        }
    }
    return data;
}
void launch(const Request& r,Results& hits,Token token,CommandScope scope) {
    auto q=lower(r.query);
    if(q.find_first_of(L"=+-*/^%×÷")!=Str::npos) try {
        Calculator calc{q};
        calc.eat(L'=');
        auto v=calc.value();
        if(calc.expr.empty()) {
            char buffer[80]{};
            auto [end,err]=std::to_chars(buffer,buffer+80,v,std::chars_format::general,15);
            if(err==std::errc{}) hits.emplace_back(L"",wide({buffer,static_cast<size_t>(end-buffer)}),L"calculation").rank=-1;
        }
    } catch(int) {}
    const bool commandUri=q.starts_with(L"cmd://");
    if(commandUri) q.erase(0,6);
    else if(q.starts_with(L"cmd:")) q.erase(0,4);
    const bool chinese=GetUserDefaultUILanguage()==0x804;
    for(const auto& entry:commandIndex()) {
        if(token.cancelled()) return;
        if(entry.blocked && scope==CommandScope::Available) continue;
        const auto& cmd=entry.spec;
        if(commandUri && cmd.id!=q) continue;
        if(cmd.id==q || entry.aliases.find(q)!=Str::npos || entry.en.find(q)!=Str::npos || entry.zh.find(q)!=Str::npos) {
            auto& h=hits.emplace_back(L"cmd://"+Str(cmd.id),Str(chinese?cmd.zh:cmd.en),L"command");
            h.rank=cmd.id==q?0:3;
        }
    }
    if(!commandUri && !r.query.starts_with(L"cmd:") && r.op==L"launcher" && r.root.empty()) {
        if(auto apps=installedApps(token)) for(const auto& app:*apps) {
            if(token.cancelled()) return;
            if(auto rank=launcher_detail::appRank(q,app.name,app.rank))
                hits.emplace_back(app).rank=*rank;
        }
    }
    if(r.external || !r.root.empty() || fixtureRoot()) return;
    launcher_detail::selectVerifiedPage(hits,r.limit+1,r.cursor?&*r.cursor:nullptr,token,[](const Hit& hit){
        return accessible(hit.path,false) && readableResult(hit.path,false);
    });
    BookmarkPage page(hits,r.limit+1,token,r.cursor?&*r.cursor:nullptr);
    for(bool firefox:{false,true}) {
        PWSTR p{};
        if(FAILED(SHGetKnownFolderPath(firefox?FOLDERID_RoamingAppData:FOLDERID_LocalAppData,KF_FLAG_DONT_VERIFY,nullptr,&p))) continue;
        fs::path base=extended(p);CoTaskMemFree(p);
        if(base.empty() || base.native()[5]!=L':' || GetDriveTypeW(base.native().substr(4,3).c_str())!=DRIVE_FIXED) continue;
        for(auto child:{L"Google/Chrome/User Data",L"Microsoft/Edge/User Data",L"BraveSoftware/Brave-Browser/User Data",
                        L"Vivaldi/User Data",L"Chromium/User Data",L"Mozilla/Firefox/Profiles"}) {
            if(firefox!=(View(child).starts_with(L"Mozilla"))) continue;
            auto dir=base/fs::path(child).make_preferred();
            if(!accessible(dir.native(),true)) continue;
            std::error_code ec;
            for(fs::directory_iterator it(dir,ec),end;!ec && it!=end;it.increment(ec)) {
                if(token.cancelled()) return;
                auto name=it->path().filename().native();
                if(!firefox && name!=L"Default" && !name.starts_with(L"Profile ")) continue;
                page.collect(it->path(),q,firefox);
            }
        }
    }
    page.icons();
}
}
