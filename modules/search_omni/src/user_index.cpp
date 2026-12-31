// Purpose: User-mode priority pre-indexing, PATH software discovery and cache eviction
// Entry: UserIndex::startPreindex, UserIndex::visit, resolveDefaultRoots
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#include "user_index.h"
#include "fixed_index.h"
#include "thread_qos.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <algorithm>
namespace coop::search_omni {
namespace {
constexpr DWORD kSkipDirAttrs=FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_REPARSE_POINT|
    FILE_ATTRIBUTE_RECALL_ON_OPEN|FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS|FILE_ATTRIBUTE_DEVICE;
bool isReadableDir(const Str& path) {
    if(!accessible(path)) return false;
    const DWORD attr=GetFileAttributesW(path.c_str());
    return attr!=INVALID_FILE_ATTRIBUTES && (attr&FILE_ATTRIBUTE_DIRECTORY) && !(attr&kSkipDirAttrs);
}
bool isFixedDrivePath(View path) noexcept {
    if(path.size()<7 || !path.starts_with(LR"(\\?\)") || path[5]!=L':') return false;
    wchar_t drive[]=L"A:\\";
    drive[0]=path[4];
    return GetDriveTypeW(drive)==DRIVE_FIXED;
}
Str stripTrailingSlash(View path) {
    Str out(path);
    while(out.size()>7 && out.back()==L'\\') out.pop_back();
    if(out.size()>3 && out.size()<7 && out.back()==L'\\') out.pop_back();
    return out;
}
Str expandEnv(View raw) {
    Str src(raw);
    if(src.find(L'%')==Str::npos) return src;
    const DWORD needed=ExpandEnvironmentStringsW(src.c_str(),nullptr,0);
    if(!needed || needed>32768) return {};
    Str out(needed,0);
    const DWORD written=ExpandEnvironmentStringsW(src.c_str(),out.data(),needed);
    if(!written || written>needed) return {};
    if(!out.empty() && out.back()==L'\0') out.pop_back();
    return out;
}
bool cancelledNow(Token token,const std::stop_token* stop) noexcept {
    return token.cancelled() || (stop && stop->stop_requested());
}
}
namespace {
int frequency(Str name) {
    // Explorer's UserAssist executable counters are keyed by ROT13 names.
    for(auto& c:name) {
        if(c>=L'a' && c<=L'z') c=static_cast<wchar_t>(L'a'+(c-L'a'+13)%26);
        else if(c>=L'A' && c<=L'Z') c=static_cast<wchar_t>(L'A'+(c-L'A'+13)%26);
    }
    DWORD record[32]{},size=sizeof(record);
    constexpr auto key=LR"(Software\Microsoft\Windows\CurrentVersion\Explorer\UserAssist\{CEBFF5CD-ACE2-4F4F-9178-9926F41749EA}\Count)";
    if(RegGetValueW(HKEY_CURRENT_USER,key,name.c_str(),RRF_RT_REG_BINARY,nullptr,record,&size)
        !=ERROR_SUCCESS || size<8) return 0;
    return record[1]>=20?3:record[1]>=5?2:record[1]?1:0;
}
Str shellName(IShellItem* item,SIGDN mode) {
    PWSTR value{};
    if(FAILED(item->GetDisplayName(mode,&value)) || !value) return {};
    std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> holder(value,CoTaskMemFree);
    return value;
}
}
std::shared_ptr<const Results> installedApps(Token token) {
    if(fixtureRoot() || token.cancelled()) return {};
    static std::mutex gate;
    static std::shared_ptr<const Results> cached;
    static ULONGLONG expires{};
    {
        std::lock_guard guard(gate);
        if(GetTickCount64()<expires) return cached;
    }
    auto list=std::make_shared<Results>();
    std::unordered_set<Str> seen;
    for(auto hive:{HKEY_CURRENT_USER,HKEY_LOCAL_MACHINE}) for(auto view:{KEY_WOW64_64KEY,KEY_WOW64_32KEY}) {
        HKEY raw{};
        if(RegOpenKeyExW(hive,LR"(SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths)",0,
                         KEY_READ|view,&raw)!=ERROR_SUCCESS) continue;
        std::unique_ptr<std::remove_pointer_t<HKEY>,decltype(&RegCloseKey)> key(raw,RegCloseKey);
        for(DWORD i=0;i<4096 && !token.cancelled();++i) {
            wchar_t name[256],buffer[4096];
            DWORD n=256,bytes=sizeof(buffer);
            auto rc=RegEnumKeyExW(raw,i,name,&n,nullptr,nullptr,nullptr,nullptr);
            if(rc==ERROR_NO_MORE_ITEMS) break;
            if(rc!=ERROR_SUCCESS || RegGetValueW(raw,name,nullptr,RRF_RT_REG_SZ|RRF_RT_REG_EXPAND_SZ,
                nullptr,buffer,&bytes)!=ERROR_SUCCESS) continue;
            Str file(buffer);
            if(file.size()>2 && file.front()=='"' && file.back()=='"') file=file.substr(1,file.size()-2);
            if(file.size()<4 || file[1]!=':' || !safe(file) || !lower(file).ends_with(L".exe")) continue;
            auto path=extended(file);
            if(!isFixedDrivePath(path) || !seen.insert(lower(path)).second) continue;
            auto& hit=list->emplace_back(path,name,L"app");
            hit.validate=true;
            hit.rank=-frequency(file);
        }
    }
    struct Apartment {
        HRESULT result=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        ~Apartment(){if(SUCCEEDED(result)) CoUninitialize();}
    } apartment;
    foundation::ComPtr<IShellItem> folder;
    foundation::ComPtr<IEnumShellItems> enumerator;
    if(SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder,KF_FLAG_DEFAULT,nullptr,IID_PPV_ARGS(&folder))) &&
       SUCCEEDED(folder->BindToHandler(nullptr,BHID_EnumItems,IID_PPV_ARGS(&enumerator)))) {
        for(unsigned i=0;i<4096 && !token.cancelled();++i) {
            foundation::ComPtr<IShellItem> item;
            if(enumerator->Next(1,&item,nullptr)!=S_OK) break;
            auto id=shellName(item.Get(),SIGDN_PARENTRELATIVEPARSING);
            if(id.size()>256 || id.find(L'!')==Str::npos ||
               id.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-!")!=Str::npos)
                continue;
            auto name=shellName(item.Get(),SIGDN_NORMALDISPLAY);
            if(name.empty() || !seen.insert(lower(id)).second) continue;
            auto& hit=list->emplace_back(L"shell:AppsFolder\\"+id,name,L"app");
            hit.rank=-frequency(id);
        }
    }
    if(token.cancelled()) return {};
    std::lock_guard guard(gate);
    expires=GetTickCount64()+60000;
    return cached=std::move(list);
}
bool isPathSoftware(View name,bool directory) noexcept {
    if(directory) return false;
    const auto dot=name.rfind(L'.');
    if(dot==View::npos || name.size()-dot>10) return false;
    const auto ext=lower(name.substr(dot));
    return ext==L".exe" || ext==L".lnk" || ext==L".cmd" || ext==L".bat" ||
           ext==L".com" || ext==L".msc" || ext==L".cpl" || ext==L".url" || ext==L".appref-ms";
}
Str UserIndex::cacheKey(View path) {
    return lower(stripTrailingSlash(path));
}
std::vector<RootSpec> normalizeRoots(std::vector<RootSpec> raw) {
    std::vector<RootSpec> out;
    std::unordered_map<Str,size_t> index;
    out.reserve(raw.size());
    for(auto& item:raw) {
        if(item.path.empty()) continue;
        auto normalized=stripTrailingSlash(item.path);
        auto key=lower(normalized);
        auto it=index.find(key);
        if(it!=index.end()) {
            auto& existing=out[it->second];
            existing.shallow=existing.shallow && item.shallow;
            existing.appsOnly=existing.appsOnly && item.appsOnly;
            existing.priority=existing.priority || item.priority;
            existing.volume=existing.volume || item.volume;
            continue;
        }
        index.emplace(std::move(key),out.size());
        item.path=std::move(normalized);
        out.push_back(std::move(item));
    }
    std::stable_partition(out.begin(),out.end(),[](const RootSpec& r){return r.priority;});
    return out;
}
std::vector<RootSpec> resolvePathRoots(bool external) {
    std::vector<RootSpec> out;
    if(fixtureRoot()) return out;
    const DWORD needed=GetEnvironmentVariableW(L"PATH",nullptr,0);
    if(!needed || needed>262144) return out;
    Str value(needed,0);
    const DWORD written=GetEnvironmentVariableW(L"PATH",value.data(),needed);
    if(!written || written>=needed) return out;
    value.resize(written);
    size_t pos=0;
    while(pos<value.size()) {
        auto end=value.find(L';',pos);
        auto seg=View(value).substr(pos,end==Str::npos?Str::npos:end-pos);
        while(!seg.empty() && (seg.front()==L' ' || seg.front()==L'"')) seg.remove_prefix(1);
        while(!seg.empty() && (seg.back()==L' ' || seg.back()==L'"')) seg.remove_suffix(1);
        if(!seg.empty() && seg.find(L'\0')==View::npos) {
            auto expanded=expandEnv(seg);
            if(!expanded.empty() && safe(expanded)) {
                auto extPath=extended(expanded);
                if(!extPath.empty() && safe(extPath) && (!external || isFixedDrivePath(extPath)) && isReadableDir(extPath))
                    out.push_back({std::move(extPath),true,true,true});
            }
        }
        if(end==Str::npos) break;
        pos=end+1;
    }
    return normalizeRoots(std::move(out));
}
std::vector<RootSpec> resolveDefaultRoots(bool external,bool includePath) {
    std::vector<RootSpec> out;
    if(const auto& fixture=fixtureRoot()) {
        if((!external || isFixedDrivePath(*fixture)) && isReadableDir(*fixture))
            out.push_back({*fixture,false,false,true,true});
        return out;
    }
    const KNOWNFOLDERID* const tier0[]{
        &FOLDERID_Desktop,&FOLDERID_PublicDesktop,&FOLDERID_Programs,&FOLDERID_CommonPrograms
    };
    const KNOWNFOLDERID* const tier1[]{
        &FOLDERID_Documents,&FOLDERID_Downloads,&FOLDERID_Pictures
    };
    auto addFolder=[&](const KNOWNFOLDERID* id,bool priority){
        PWSTR p{};
        if(SUCCEEDED(SHGetKnownFolderPath(*id,KF_FLAG_DONT_VERIFY,nullptr,&p))) {
            auto path=extended(p);
            CoTaskMemFree(p);
            if(!path.empty() && safe(path) && (!external || isFixedDrivePath(path)) && isReadableDir(path))
                out.push_back({std::move(path),false,false,priority});
        }
    };
    for(auto id:tier0) addFolder(id,true);
    if(includePath) {
        auto pathDirs=resolvePathRoots(external);
        out.insert(out.end(),std::make_move_iterator(pathDirs.begin()),std::make_move_iterator(pathDirs.end()));
    }
    for(auto id:tier1) addFolder(id,false);
    const auto drives=GetLogicalDrives();
    for(unsigned i=0;i<26;++i) {
        if(!(drives&(1u<<i))) continue;
        wchar_t drive[]=L"A:\\";
        drive[0]=static_cast<wchar_t>(L'A'+i);
        if(GetDriveTypeW(drive)!=DRIVE_FIXED) continue;
        auto path=extended(drive);
        if(isReadableDir(path)) out.push_back({std::move(path),false,false,false,true});
    }
    return normalizeRoots(std::move(out));
}
void UserIndex::storeSnapshot(const Str& key,std::shared_ptr<Snapshot> snapshot) {
    if(!snapshot || snapshot->stale() || snapshot->bytes>maxRootBytes) return;
    std::lock_guard guard(lock);
    auto existing=cache.find(key);
    if(existing!=cache.end()) {
        totalBytes-=existing->second.snapshot->bytes;
        cache.erase(existing);
    }
    for(auto it=cache.begin();it!=cache.end();) {
        if(it->second.snapshot->stale()) {
            totalBytes-=it->second.snapshot->bytes;
            it=cache.erase(it);
        } else ++it;
    }
    while(cache.size()>=maxRoots || totalBytes+snapshot->bytes>maxTotalBytes) {
        auto victim=cache.end();
        for(auto it=cache.begin();it!=cache.end();++it) {
            if(victim==cache.end()) { victim=it; continue; }
            const bool vPri=victim->second.snapshot->priority;
            const bool iPri=it->second.snapshot->priority;
            if(vPri && !iPri) victim=it;
            else if(vPri==iPri && it->second.order<victim->second.order) victim=it;
        }
        if(victim==cache.end()) break;
        if(!snapshot->priority && victim->second.snapshot->priority && totalBytes+snapshot->bytes>maxTotalBytes)
            return;
        totalBytes-=victim->second.snapshot->bytes;
        cache.erase(victim);
    }
    totalBytes+=snapshot->bytes;
    cache.insert_or_assign(key,Cached{std::move(snapshot),++accessSeq});
}
std::shared_ptr<UserIndex::Snapshot> UserIndex::lookupFresh(const Str& key,const RootSpec& spec) {
    std::lock_guard guard(lock);
    auto it=cache.find(key);
    if(it==cache.end()) return {};
    if(it->second.snapshot->stale()) {
        totalBytes-=it->second.snapshot->bytes;
        cache.erase(it);
        return {};
    }
    if(!it->second.snapshot->matches(spec)) return {};
    it->second.order=++accessSeq;
    return it->second.snapshot;
}
bool UserIndex::scanRoot(const RootSpec& spec,Token token,const std::stop_token* stop,
                         const Visitor* accept,View simple,bool* complete,bool cacheResult) {
    if(complete) *complete=false;
    if(cancelledNow(token,stop)) return false;
    if(!isReadableDir(spec.path)) return true;
    const auto key=cacheKey(spec.path);
    const auto required=nameMask(simple);
    auto cached=cacheResult?lookupFresh(key,spec):nullptr;
    if(cached) {
        if(accept) {
            Str path;
            for(const auto& entry:cached->entries) {
                if(cancelledNow(token,stop)) return false;
                if((entry.mask&required)!=required) continue;
                path.assign(cached->names.get(entry.directory));
                path.append(cached->names.get(entry.leaf));
                if(!(*accept)(path,entry.attributes)) return false;
            }
        }
        if(complete) *complete=true;
        return true;
    }
    auto snapshot=std::make_shared<Snapshot>();
    snapshot->shallow=spec.shallow;
    snapshot->appsOnly=spec.appsOnly;
    snapshot->priority=spec.priority;
    bool cacheable=cacheResult;
    if(cacheable) {
        snapshot->changed=FindFirstChangeNotificationW(spec.path.c_str(),spec.shallow?FALSE:TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_DIR_NAME|
            FILE_NOTIFY_CHANGE_ATTRIBUTES|FILE_NOTIFY_CHANGE_SECURITY);
        cacheable=snapshot->changed!=INVALID_HANDLE_VALUE;
    }
    std::vector<Str> stack{spec.path};
    bool enumerated=true;
    while(!stack.empty()) {
        if(!accept && !cacheable) return true;
        if(cancelledNow(token,stop)) return false;
        auto folder=std::move(stack.back());
        stack.pop_back();
        auto prefix=folder.ends_with(L'\\')?folder:folder+L"\\";
        uint32_t directory=0u;
        if(cacheable) {
            directory=snapshot->names.append(prefix);
            snapshot->bytes=sizeof(Snapshot::Entry)*snapshot->entries.size()+sizeof(wchar_t)*snapshot->names.data.size();
            if(snapshot->bytes>maxRootBytes) { cacheable=false; snapshot.reset(); }
        }
        WIN32_FIND_DATAW data{};
        struct Find { HANDLE h; ~Find(){if(h!=INVALID_HANDLE_VALUE) FindClose(h);} };
        Find search{FindFirstFileExW((prefix+L"*").c_str(),FindExInfoBasic,&data,FindExSearchNameMatch,nullptr,FIND_FIRST_EX_LARGE_FETCH)};
        if(search.h==INVALID_HANDLE_VALUE) {
            if(GetLastError()!=ERROR_FILE_NOT_FOUND) enumerated=false;
            continue;
        }
        do {
            if(!accept && !cacheable) return true;
            if(cancelledNow(token,stop)) return false;
            const auto attr=data.dwFileAttributes;
            if(attr&kSkipDirAttrs) continue;
            const View name=data.cFileName;
            if(name==L"." || name==L"..") continue;
            const bool isDir=(attr&FILE_ATTRIBUTE_DIRECTORY)!=0;
            auto path=prefix+data.cFileName;
            if(path.size()>=32760 || !safe(path)) continue;
            if(isDir && !spec.shallow) stack.push_back(path);
            if(spec.appsOnly && !isPathSoftware(name,isDir)) continue;
            const auto mask=nameMask(name);
            if(accept && (mask&required)==required && !(*accept)(path,attr)) return false;
            if(cacheable) {
                const auto leaf=snapshot->names.append(name);
                snapshot->entries.push_back({directory,leaf,mask,attr});
                snapshot->bytes=sizeof(Snapshot::Entry)*snapshot->entries.size()+sizeof(wchar_t)*snapshot->names.data.size();
                if(snapshot->bytes>maxRootBytes) { cacheable=false; snapshot.reset(); }
            }
        } while(FindNextFileW(search.h,&data));
        if(GetLastError()!=ERROR_NO_MORE_FILES) enumerated=false;
    }
    if(complete) *complete=enumerated;
    if(enumerated && cacheable && snapshot) storeSnapshot(key,std::move(snapshot));
    return true;
}
UserIndex::~UserIndex() {
    stopPreindex();
}
void UserIndex::trim() {
    std::lock_guard life(lifecycle);
    stopLocked();
    defaultsMode_=false;
    std::lock_guard guard(lock);
    cache.clear();
    knownRoots.clear();
    fixed.reset();
    totalBytes=0;
    activeFixedDriveMask_.store(0,std::memory_order_release);
    priorityDriveMask_.store(0,std::memory_order_release);
    rootsResolved_.store(false,std::memory_order_release);
    priorityReadyFlag.store(false,std::memory_order_release);
    fullReadyFlag.store(false,std::memory_order_release);
    warmMsValue.store(0,std::memory_order_release);
    fullMsValue.store(0,std::memory_order_release);
}
bool UserIndex::startPreindex(std::vector<RootSpec> roots) {
    return start(std::move(roots),false);
}
bool UserIndex::start(std::vector<RootSpec> roots,bool defaults,bool automatic) {
    auto normalized=normalizeRoots(std::move(roots));
    std::lock_guard guard(lifecycle);
    return startLocked(std::move(normalized),defaults,automatic);
}
bool UserIndex::startLocked(std::vector<RootSpec> normalized,bool defaults,bool automatic) {
    if(automatic && paused()) return false;
    manualStop.store(false,std::memory_order_release);
    if(startedFlag.load(std::memory_order_acquire)) return true;
    defaultsMode_=defaults;
    if(preindexer.joinable()) preindexer.join();
    if(!stopEvent) stopEvent.reset(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    if(!stopEvent || !ResetEvent(stopEvent.get())) return false;
    const HANDLE stopHandle=stopEvent.get();
    const auto startTick=std::chrono::steady_clock::now();
    return launchPreindex([this,list=std::move(normalized),startTick,stopHandle,defaults](std::stop_token stop) mutable {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
        UserContext user;
        if(!user.enter()) return false;
        std::vector<Str> drives;
        if(defaults) {
            list=resolveDefaultRoots(true,true);
            std::lock_guard cacheGuard(lock);
            const uint32_t excludedMask=fixtureRoot()?0u:excludedDriveMask_.load(std::memory_order_acquire);
            uint32_t fixedMask{},priMask{};
            for(const auto& spec:list) if(spec.volume) {
                const uint32_t bit=pathDriveBit(spec.path);
                if(bit && (bit&excludedMask)!=0) continue;
                drives.push_back(spec.path);
                fixedMask|=bit;
            }
            std::erase_if(list,[](const RootSpec& s){return s.volume;});
            knownRoots.clear();
            for(const auto& spec:list) {
                priMask|=pathDriveBit(spec.path);
                knownRoots.push_back(cacheKey(spec.path));
            }
            activeFixedDriveMask_.store(fixedMask,std::memory_order_release);
            priorityDriveMask_.store(priMask,std::memory_order_release);
            rootsResolved_.store(true,std::memory_order_release);
        } else {
            std::lock_guard cacheGuard(lock);
            uint32_t priMask{};
            for(const auto& spec:list) priMask|=pathDriveBit(spec.path);
            activeFixedDriveMask_.store(0,std::memory_order_release);
            priorityDriveMask_.store(priMask,std::memory_order_release);
            rootsResolved_.store(true,std::memory_order_release);
        }
        bool sawPriorityDone=false;
        auto elapsedMs=[startTick]{
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now()-startTick).count());
        };
        auto priorityScan=[&]{
            for(const auto& spec:list) {
                if(stop.stop_requested()) return;
                if(!sawPriorityDone && !spec.priority) {
                    sawPriorityDone=true;
                    warmMsValue.store(elapsedMs(),std::memory_order_release);
                    priorityReadyFlag.store(true,std::memory_order_release);
                }
                if(!spec.path.empty()) {
                    try { (void)scanRoot(spec,{},&stop,nullptr,{},nullptr,true); }
                    catch(...) { /* Isolate single-root scan failure from peer priority roots. */ }
                }
            }
            if(stop.stop_requested()) return;
            const auto elapsed=elapsedMs();
            if(!sawPriorityDone) {
                warmMsValue.store(elapsed,std::memory_order_release);
                priorityReadyFlag.store(true,std::memory_order_release);
            }
        };
        std::jthread priorityWorker;
        if(!drives.empty() && !list.empty()) {
            priorityWorker=std::jthread([&]{
                SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
                UserContext context;
                if(context.enter()) priorityScan();
            });
        } else priorityScan();
        if(stop.stop_requested()) return false;
        auto ready=[this,&elapsedMs,&priorityWorker]{
            if(priorityWorker.joinable()) priorityWorker.join();
            fullMsValue.store(elapsedMs(),std::memory_order_release);
            std::lock_guard guard(lock);
            fullReadyFlag.store(true,std::memory_order_release);
            indexAvailable.notify_all();
        };
        if(!drives.empty()) {
            auto index=std::make_shared<FixedIndex>();
            {
                std::lock_guard cacheGuard(lock);
                fixed=index;
                indexAvailable.notify_all();
            }
            index->run(drives,stop,stopHandle,ready);
            // Fixed drives stay watched until stop. Any other return is a failure.
            return false;
        }
        ready();
        // Stay parked on kernel change handles so pending FindFirstChangeNotificationW IRPs
        // are not cancelled by thread exit. Zero polling; wakes immediately on stop or change.
        std::vector<std::pair<Str,std::shared_ptr<Snapshot>>> watched;
        {
            std::lock_guard cacheGuard(lock);
            for(const auto& [key,item]:cache) {
                if(watched.size()>=maxRoots) break;
                if(item.snapshot && !item.snapshot->stale()) watched.emplace_back(key,item.snapshot);
            }
        }
        std::vector<HANDLE> waits;
        waits.reserve(1+watched.size());
        while(!stop.stop_requested() && !watched.empty()) {
            waits.clear();
            waits.push_back(stopHandle);
            for(const auto& [_,snap]:watched) waits.push_back(snap->changed);
            const DWORD rc=WaitForMultipleObjects(static_cast<DWORD>(waits.size()),waits.data(),FALSE,INFINITE);
            if(rc==WAIT_OBJECT_0 || rc==WAIT_FAILED) return false;
            if(rc>WAIT_OBJECT_0 && rc<WAIT_OBJECT_0+waits.size()) {
                const size_t idx=static_cast<size_t>(rc-WAIT_OBJECT_0-1);
                auto [key,snap]=std::move(watched[idx]);
                watched.erase(watched.begin()+static_cast<ptrdiff_t>(idx));
                snap->dirty.store(true,std::memory_order_release);
                std::lock_guard cacheGuard(lock);
                auto it=cache.find(key);
                if(it!=cache.end() && it->second.snapshot==snap) {
                    totalBytes-=it->second.snapshot->bytes;
                    cache.erase(it);
                }
            }
        }
        return true;
    });
}
bool UserIndex::launchPreindex(std::function<bool(std::stop_token)> work) {
    rootsResolved_.store(false,std::memory_order_release);
    priorityReadyFlag.store(false,std::memory_order_release);
    fullReadyFlag.store(false,std::memory_order_release);
    warmMsValue.store(0,std::memory_order_release);
    fullMsValue.store(0,std::memory_order_release);
    startedFlag.store(true,std::memory_order_release);
    try {
        preindexer=std::jthread([this,work=std::move(work)](std::stop_token stop) {
            try {
                if(work(stop)) return;
            } catch(...) { /* Release index state cleanly on unexpected worker exception. */ }
            if(stop.stop_requested()) return; // stopLocked owns the transition.
            // Never acquire lifecycle here. stopLocked may be joining this worker.
            {
                std::lock_guard guard(lock);
                fixed.reset();
                activeFixedDriveMask_.store(0,std::memory_order_release);
                rootsResolved_.store(false,std::memory_order_release);
            }
            priorityReadyFlag.store(false,std::memory_order_release);
            fullReadyFlag.store(false,std::memory_order_release);
            finishPreindex();
        });
    } catch(...) {
        finishPreindex();
        return false;
    }
    return true;
}
bool UserIndex::startDefaultPreindex() {
    return start({},true);
}
void UserIndex::setExcludedDriveMask(uint32_t mask) noexcept {
    excludedDriveMask_.store(mask,std::memory_order_release);
}
void UserIndex::syncExcludedDriveMask(uint32_t mask) {
    std::lock_guard guard(lifecycle);
    uint32_t previous{};
    uint32_t activeFixed{};
    bool resolved{};
    {
        std::lock_guard cacheGuard(lock);
        previous=excludedDriveMask_.exchange(mask,std::memory_order_acq_rel);
        activeFixed=activeFixedDriveMask_.load(std::memory_order_acquire);
        resolved=rootsResolved_.load(std::memory_order_acquire);
    }
    if(!defaultsMode_ || !startedFlag.load(std::memory_order_acquire) || !resolved) return;
    const bool overlap=(activeFixed&mask)!=0;
    const bool freed=(previous&~mask)!=0;
    if(!overlap && !freed) return;
    stopLocked();
    {
        std::lock_guard cacheGuard(lock);
        fixed.reset();
        activeFixedDriveMask_.store(0,std::memory_order_release);
        rootsResolved_.store(false,std::memory_order_release);
    }
    if(!paused()) (void)startLocked({},true,false);
}
bool UserIndex::visitFiles(Token token,const Visitor& accept,View simple,const std::function<bool()>& missing) {
    IndexPrefilter filter;
    if(!simple.empty()) {
        const bool han=simple.front()>=0x4e00;
        const auto req=han?0u:nameMask(simple);
        filter.fixedKeys=(uint64_t{req}<<32)|characterMask(simple);
        filter.mftMask=nameMask(simple);
        filter.rankedTerm=simple;
        if(han) filter.fastHanNeedle.assign(simple);
        else filter.fastAsciiNeedle.assign(simple);
    }
    return visitFiles(token,[&](const Str& p,DWORD attr,uint64_t,bool){return accept(p,attr);},
                      filter,missing,nullptr,0);
}
bool UserIndex::visitFiles(Token token,const DirVisitor& accept,const IndexPrefilter& filter,
                           const std::function<bool()>& missing,const PageBound* page,uint32_t skipDriveMask) {
    if(token.cancelled()) return false;
    if(!startedFlag.load(std::memory_order_acquire)) start({},true,true);
    const uint32_t requiredDriveBit=filter.requiredDrive?driveLetterBit(filter.requiredDrive):0u;
    std::shared_ptr<FixedIndex> index;
    std::vector<std::shared_ptr<Snapshot>> priority;
    {
        std::lock_guard guard(lock);
        index=fixed;
        if(!index || !fullReadyFlag.load(std::memory_order_acquire)) {
            for(const auto& key:knownRoots) {
                const uint32_t bit=(skipDriveMask || requiredDriveBit)?pathDriveBit(key):0u;
                if(skipDriveMask && (bit&skipDriveMask)!=0) continue;
                if(requiredDriveBit && bit!=requiredDriveBit) continue;
                auto it=cache.find(key);
                if(it!=cache.end() && !it->second.snapshot->stale()) priority.push_back(it->second.snapshot);
            }
        }
    }
    const auto required=filter.mftMask;
    Str path;
    for(const auto& snapshot:priority) for(const auto& entry:snapshot->entries) {
        if(token.cancelled()) return false;
        const bool isDir=(entry.attributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
        if((filter.filesOnly && isDir) || (filter.dirsOnly && !isDir)) continue;
        if((entry.mask&required)!=required) continue;
        const auto leaf=snapshot->names.get(entry.leaf);
        if(!filter.fastHanNeedle.empty() && leaf.find(filter.fastHanNeedle)==View::npos) continue;
        if(!filter.fastAsciiNeedle.empty() && std::all_of(leaf.begin(),leaf.end(),[](auto c){return c<128;}) &&
           FindStringOrdinal(FIND_FROMSTART,leaf.data(),static_cast<int>(leaf.size()),
                             filter.fastAsciiNeedle.data(),static_cast<int>(filter.fastAsciiNeedle.size()),TRUE)<0)
            continue;
        path.assign(snapshot->names.get(entry.directory));
        path.append(leaf);
        if(!accept(path,entry.attributes,0,false)) return false;
    }
    auto waitForHit=[&]{return isPreindexRunning() && missing && missing();};
    if(!index && waitForHit() && (!skipDriveMask || hasFixedDrives())) {
        std::unique_lock guard(lock);
        indexAvailable.wait(guard,token.interrupt(),[&]{
            return token.cancelled() || fixed || !waitForHit() || (skipDriveMask && !hasFixedDrives());
        });
        if(token.cancelled()) return false;
        index=fixed;
    }
    return !index || index->visit(token,accept,filter,waitForHit,page,skipDriveMask);
}
void UserIndex::finishPreindex() noexcept {
    std::lock_guard guard(lock);
    startedFlag.store(false,std::memory_order_release);
    indexAvailable.notify_all();
}
void UserIndex::stopLocked() noexcept {
    if(preindexer.joinable()) {
        preindexer.request_stop();
        if(stopEvent) SetEvent(stopEvent.get());
        preindexer.join();
    }
    rootsResolved_.store(false,std::memory_order_release);
    finishPreindex();
}
void UserIndex::stopPreindex(bool pause) noexcept {
    std::lock_guard guard(lifecycle);
    if(pause) manualStop.store(true,std::memory_order_release);
    stopLocked();
}
bool UserIndex::isPreindexRunning() const noexcept {
    return startedFlag.load(std::memory_order_acquire) && !fullReadyFlag.load(std::memory_order_acquire);
}
PreindexMetrics UserIndex::metrics() const {
    PreindexMetrics out;
    out.started=startedFlag.load(std::memory_order_acquire);
    out.priorityReady=priorityReadyFlag.load(std::memory_order_acquire);
    out.fullReady=fullReadyFlag.load(std::memory_order_acquire);
    out.warmMs=warmMsValue.load(std::memory_order_acquire);
    out.fullMs=fullMsValue.load(std::memory_order_acquire);
    std::lock_guard guard(lock);
    out.cachedRoots=cache.size();
    out.cachedBytes=totalBytes;
    for(const auto& [_,item]:cache) {
        if(!item.snapshot->stale()) out.cachedEntries+=item.snapshot->entries.size();
    }
    if(fixed) {
        // The drive scan already covers the priority and explicit-root snapshots.
        // They may still be retained as the launcher's hot set.
        out.cachedRoots=out.cachedEntries=0;
        fixed->metrics(out);
    }
    return out;
}
size_t UserIndex::refreshStale(const std::vector<RootSpec>& roots,Token token) {
    size_t refreshed=0;
    for(const auto& spec:normalizeRoots(roots)) {
        if(token.cancelled()) break;
        if(!isReadableDir(spec.path)) continue;
        if(lookupFresh(cacheKey(spec.path),spec)) continue;
        if(scanRoot(spec,token,nullptr,nullptr,{},nullptr,true)) ++refreshed;
    }
    return refreshed;
}
bool UserIndex::visit(const RootSpec& spec,Token token,const Visitor& accept,View simple,bool* complete) {
    return scanRoot(spec,token,nullptr,&accept,simple,complete,true);
}
bool UserIndex::visit(const Str& dir,Token token,const Visitor& accept,View simple,bool* complete) {
    return scanRoot({dir,false,false,false},token,nullptr,&accept,simple,complete,true);
}
bool UserIndex::visitLive(const Str& dir,Token token,const Visitor& accept,View simple,bool* complete) {
    // Explicit roots can be queried in the gap between CreateFile and the
    // asynchronous directory notification. Enumerate the requested tree now.
    return scanRoot({dir,false,false,false},token,nullptr,&accept,simple,complete,false);
}
}
