// Purpose: Read fixed disks incrementally with ordinary user permissions
// Entry: FixedIndex::run
// Layer: L4 search
// Thread: preindex worker and up to four enumeration workers
// Ownership: local file, directory and change handles
// License: GPL-3.0
#include "fixed_index.h"
#include "thread_qos.h"
#include "SearchExpression.h"
#include "PinyinEngine.h"
#include <algorithm>
#include <shlobj.h>
#include <wincrypt.h>
#include <set>
#include <bit>
#include <cwctype>
#include <chrono>
#include <deque>

namespace coop::search_omni {
namespace {
constexpr DWORD excluded=FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE|
    FILE_ATTRIBUTE_RECALL_ON_OPEN|FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
constexpr DWORD sharing=FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE;
constexpr size_t maxWorkers=4;
Str prefixOf(Str path) {
    if(!path.ends_with(L'\\')) path+=L'\\';
    return path;
}
bool ignored(View name) {
    if(name.empty() || name==L"." || name==L"..") return true;
    const auto key=lower(name);
    return key==L"$recycle.bin" || key==L"system volume information" || key==L"$extend" ||
           key==L"pagefile.sys" || key==L"hiberfil.sys" || key==L"swapfile.sys" ||
           key==L"desktop.ini" || key==L"thumbs.db" || key==L"file_index.bin" ||
           key.starts_with(L"file_index.bin.tmp.");
}
bool excludedFolder(View path) {
    // Keep regular files (including hidden ones) in user and data directories.
    if(path.size()<7) return false;
    const auto key=lower(path.substr(7));
    for(auto part:{L"windows\\"sv,L"recovery\\"sv,L"boot\\"sv,L"config.msi\\"sv,
                   L"program files\\windowsapps\\"sv,L"programdata\\microsoft\\search\\"sv})
        if(key.starts_with(part)) return true;
    return key.find(L"\\appdata\\local\\temp\\")!=Str::npos ||
           key.find(L"\\appdata\\local\\microsoft\\windows\\inetcache\\")!=Str::npos;
}
struct Find {
    HANDLE handle;
    ~Find(){if(handle!=INVALID_HANDLE_VALUE) FindClose(handle);}
};
struct DirMaskCache {
    Str lastPrefix;
    std::vector<std::pair<size_t,uint64_t>> segEnds;
    Str pyInit,pyFull;
    std::string asciiInit,asciiFull;
    uint64_t compute(View prefix,const SearchExpression& expr) {
        size_t pos=0;
        if(prefix.starts_with(LR"(\\?\UNC\)") || prefix.starts_with(LR"(\\?\unc\)")) pos=8;
        else if(prefix.starts_with(LR"(\\?\)")) pos=4;
        size_t keep=0;
        uint64_t mask=0;
        if(!lastPrefix.empty()) {
            while(keep<segEnds.size()) {
                const size_t endPos=segEnds[keep].first;
                if(endPos>prefix.size() || View(lastPrefix).substr(0,endPos)!=prefix.substr(0,endPos)) break;
                mask=segEnds[keep].second;
                pos=endPos;
                ++keep;
            }
        }
        segEnds.resize(keep);
        lastPrefix.assign(prefix);
        while(pos<prefix.size()) {
            const size_t slash=prefix.find(L'\\',pos);
            const size_t segEnd=slash==View::npos?prefix.size():slash;
            const View seg=prefix.substr(pos,segEnd-pos);
            if(!seg.empty()) {
                const bool nonAscii=std::any_of(seg.begin(),seg.end(),[](wchar_t c){return c>127;});
                if(nonAscii) {
                    PinyinEngine::BuildNormalizedPinyin(seg,asciiInit,asciiFull,pyInit,pyFull);
                    mask|=expr.computeDirectorySegmentMask(seg,pyInit,pyFull);
                } else {
                    mask|=expr.computeDirectorySegmentMask(seg);
                }
            }
            pos=slash==View::npos?prefix.size():slash+1;
            segEnds.emplace_back(pos,mask);
        }
        return mask;
    }
};
}

// A letter missing from the full spelling is also missing from the initials.
// Keep this independent of the adjacent-pair filter, which saturates on long
// file names. Digits and Han share six conservative bits.
uint32_t characterMask(View text) noexcept {
    uint32_t result{};
    auto add=[&](unsigned c) {
        if(c>='0' && c<='9') result|=1u<<(26+c%6);
        c|=32u;
        if(c>='a' && c<='z') result|=1u<<(c-'a');
    };
    for(auto ch:text) {
        if(ch<128) {add(ch);continue;}
        if(ch>=0x4e00 && ch<=0x9fff) result|=1u<<(26+ch%6);
        if(auto py=PinyinEngine::LookupSyllableAscii(ch)) {
            while(*py) add(static_cast<unsigned char>(*py++));
        } else add(std::towlower(ch));
    }
    return result;
}

size_t FixedIndex::Folder::bytes() const noexcept {
    return sizeof(Folder)+sizeof(wchar_t)*prefix.capacity()+names.capacity()+sizeof(Row)*rows.capacity();
}
void FixedIndex::Folder::add(View name,DWORD attrs) {
    if(name.empty() || name.size()>255 || names.size()>UINT32_MAX-512) throw std::length_error("index leaf");
    rows.push_back({static_cast<uint32_t>(names.size()),attrs});
    const bool wide=std::any_of(name.begin(),name.end(),[](wchar_t ch){return ch>255;});
    names.push_back(static_cast<uint8_t>(name.size()));
    names.push_back(static_cast<uint8_t>(wide));
    if(wide) {
        auto p=reinterpret_cast<const uint8_t*>(name.data());
        names.insert(names.end(),p,p+name.size()*sizeof(wchar_t));
    } else for(auto ch:name) names.push_back(static_cast<uint8_t>(ch));
}
View FixedIndex::Folder::name(uint32_t offset,wchar_t (&scratch)[255]) const noexcept {
    const auto* p=names.data()+offset;
    const size_t n=p[0];
    if(p[1]) std::memcpy(scratch,p+2,n*sizeof(wchar_t));
    else std::copy_n(p+2,n,scratch);
    return {scratch,n};
}
void FixedIndex::QueryIndex::add(const Directory& folder) {
    wchar_t scratch[255];
    for(size_t i=0;i<folder->rows.size();++i,++size) {
        if(size%(stride*8)==0) {
            tiles.emplace_back();
            summaries.emplace_back();
        }
        if(size%stride==0) blocks.push_back({directories.size(),i});
        const auto& row=folder->rows[i];
        const auto leaf=folder->name(row.leaf,scratch);
        auto& summary=summaries.back();
        summary.prefixBits|=namePrefixBits(leaf);
        summary.minLen=std::min(summary.minLen,static_cast<uint16_t>(leaf.size()));
        const bool isDir=(row.attrs&FILE_ATTRIBUTE_DIRECTORY)!=0;
        if(applicationName(leaf,isDir)) summary.hasApp=1;
        if(!summary.hasNonAscii && std::any_of(leaf.begin(),leaf.end(),[](wchar_t c){return c>127;}))
            summary.hasNonAscii=1;
        auto keys=(uint64_t{nameMask(leaf)}<<32)|characterMask(leaf);
        const auto lane=uint64_t{1}<<(size%stride);
        while(keys) {
            tiles.back().columns[std::countr_zero(keys)][(size/stride)%8]|=lane;
            keys&=keys-1;
        }
    }
    directories.push_back(folder);
}
void FixedIndex::QueryIndex::intersect(size_t tile,uint64_t keys,uint64_t (&active)[8]) const {
    std::fill_n(active,8,UINT64_MAX);
    for(auto bits=keys;bits;bits&=bits-1) {
        const auto& col=tiles[tile].columns[std::countr_zero(bits)];
        for(unsigned j=0;j<8;++j) active[j]&=col[j];
    }
}
// As new rows arrive, extend the last selective query's bit set on the
// producer. No strings, paths, ACL decisions or client identity are retained.
void FixedIndex::QueryIndex::prime(uint64_t keys) const {
    if(std::popcount(keys)<5) return;
    auto selected=std::make_shared<Selection>();
    selected->keys=keys;
    uint64_t active[8]{};
    for(size_t i=0;i<tiles.size();++i) {
        intersect(i,keys,active);
        for(unsigned j=0;j<8;++j) if(active[j]) {
            if(selected->matches.size()>=4096) return;
            selected->matches.push_back({i*8+j,active[j]});
        }
    }
    previous.store(std::move(selected));
}
void FixedIndex::publish(std::shared_ptr<QueryIndex> segment) {
    if(segment->directories.empty()) return;
    segment->prime(recentKeys.load(std::memory_order_relaxed));
    std::unique_lock guard(gate);
    for(const auto& folder:segment->directories) {
        auto it=folders.find(folder->prefix);
        if(it!=folders.end()) {
            it->second->retired.store(true,std::memory_order_release);
            retiredBytes+=it->second->bytes();
            entries-=it->second->rows.size();
            memory-=it->second->bytes();
            folders.erase(it);
        }
        if(folder->rows.empty()) continue;
        entries+=folder->rows.size();
        memory+=folder->bytes();
        folders.emplace(folder->prefix,folder);
    }
    if(segment->size) segments.push_back(std::move(segment));
    mutations.fetch_add(1,std::memory_order_relaxed);
    published.notify_all();
}
void FixedIndex::prune(View prefix,uint64_t generation) {
    std::unique_lock guard(gate);
    bool changed=false;
    for(auto it=folders.lower_bound(prefix);it!=folders.end() && it->first.starts_with(prefix);) {
        if(it->second->generation==generation) {++it;continue;}
        it->second->retired.store(true,std::memory_order_release);
        retiredBytes+=it->second->bytes();
        entries-=it->second->rows.size();
        memory-=it->second->bytes();
        it=folders.erase(it);
        changed=true;
    }
    if(changed) mutations.fetch_add(1,std::memory_order_relaxed);
}
size_t FixedIndex::totalEstimatedBytesLocked() const noexcept {
    size_t total=memory+retiredBytes+folders.size()*96u;
    for(const auto& segment:segments) {
        total+=segment->tiles.capacity()*sizeof(QueryIndex::Tile)+
               segment->summaries.capacity()*sizeof(QueryIndex::TileSummary)+
               segment->directories.capacity()*sizeof(Directory)+
               segment->blocks.capacity()*sizeof(QueryIndex::Block);
    }
    return total;
}
void FixedIndex::compact(std::stop_token stop) {
    std::vector<Directory> snap;
    size_t estEntries{};
    {
        std::shared_lock guard(gate);
        estEntries=entries;
        snap.reserve(folders.size());
        for(const auto& [_,folder]:folders) snap.push_back(folder);
    }
    auto index=std::make_shared<QueryIndex>();
    index->directories.reserve(snap.size());
    index->blocks.reserve(estEntries/QueryIndex::stride+1);
    index->tiles.reserve(estEntries/(QueryIndex::stride*8)+1);
    index->summaries.reserve(estEntries/(QueryIndex::stride*8)+1);
    for(const auto& folder:snap) {
        if(stop.stop_requested()) return;
        index->add(folder);
    }
    index->prime(recentKeys.load(std::memory_order_relaxed));
    std::unique_lock guard(gate);
    segments.assign(1,std::move(index));
    retiredBytes=0;
    published.notify_all();
}
void FixedIndex::metrics(PreindexMetrics& out) const {
    std::shared_lock guard(gate);
    out.volumes=volumes;
    out.restored=restored;
    out.cachedRoots+=volumes;
    out.cachedEntries+=entries;
    out.cachedBytes+=totalEstimatedBytesLocked();
}
bool FixedIndex::visit(Token token,const Visitor& accept,View simple,const std::function<bool()>& waiting) const {
    IndexPrefilter filter;
    if(!simple.empty()) {
        const bool han=simple.front()>=0x4e00;
        const auto req=han?0u:nameMask(simple);
        filter.fixedKeys=(uint64_t{req}<<32)|characterMask(simple);
        filter.rankedTerm=simple;
        if(han) filter.fastHanNeedle.assign(simple);
        else filter.fastAsciiNeedle.assign(simple);
    }
    return visit(token,[&](const Str& p,DWORD attr,uint64_t,bool){return accept(p,attr);},filter,waiting,nullptr,0);
}
bool FixedIndex::visit(Token token,const DirVisitor& accept,const IndexPrefilter& filter,
                       const std::function<bool()>& waiting,const PageBound* page,uint32_t skipDriveMask) const {
    const uint64_t keys=filter.fixedKeys;
    const uint64_t qPrefixBits=!filter.rankedTerm.empty()?namePrefixBits(filter.rankedTerm):0;
    const bool rankedHan=!filter.rankedTerm.empty() && filter.rankedTerm.front()>=0x4e00;
    const bool useDirMask=filter.dirExpr && filter.dirExpr->hasSeparablePathGroups();
    const uint64_t negDirMask=useDirMask?filter.dirExpr->getNegatedSeparableGroupMask():0;
    const uint32_t requiredDriveBit=filter.requiredDrive?driveLetterBit(filter.requiredDrive):0u;
    Str path;
    DirMaskCache dirCache;
    auto canPruneTile=[&](const QueryIndex& idx,size_t tileIdx) noexcept {
        if(!page || filter.rankedTerm.empty() || page->hits.size()<page->capacity || tileIdx>=idx.summaries.size())
            return false;
        const auto& sum=idx.summaries[tileIdx];
        if(sum.hasNonAscii) return false;
        if(rankedHan) return true;
        int best=4;
        if((sum.prefixBits&qPrefixBits)==qPrefixBits)
            best=sum.minLen<=filter.rankedTerm.size()?0:1;
        if(sum.hasApp) --best;
        return best>page->hits.front().rank;
    };
    recentKeys.store(keys,std::memory_order_relaxed);
    size_t first{};
    std::vector<std::shared_ptr<const QueryIndex>> batch;
    for(;;) {
        std::shared_lock guard(gate);
        if(first==segments.size() && !complete && waiting && waiting()) {
            published.wait(guard,token.interrupt(),[&]{
                return token.cancelled() || first!=segments.size() || complete || !waiting();
            });
            if(token.cancelled()) return false;
        }
        const bool done=complete;
        if(first>segments.size()) first=0;
        batch.assign(segments.begin()+static_cast<ptrdiff_t>(first),segments.end());
        first=segments.size();
        guard.unlock();
        for(const auto& index:batch) {
            const auto& dirs=index->directories;
            const auto prior=index->previous.load();
            const bool subset=prior && (prior->keys&keys)==prior->keys;
            const auto extra=subset?keys&~prior->keys:keys;
            std::shared_ptr<QueryIndex::Selection> selected;
            if(extra && std::popcount(keys)>=5) {
                selected=std::make_shared<QueryIndex::Selection>();
                selected->keys=keys;
            }
            const Folder* cachedFolder{};
            bool cachedSkipped=false;
            uint64_t cachedMask=0;
            uint64_t active[8]{};
            const size_t count=subset?prior->matches.size():index->blocks.size();
            for(size_t i=0;i<count;++i) {
                if((i%8)==0 && token.cancelled()) return false;
                const auto b=subset?prior->matches[i].block:i;
                const size_t tileIdx=b/8;
                const auto& tile=index->tiles[tileIdx];
                uint64_t lanes{};
                if(subset) {
                    if(canPruneTile(*index,tileIdx)) { selected.reset(); continue; }
                    lanes=prior->matches[i].lanes;
                    for(auto bits=extra;bits && lanes;bits&=bits-1)
                        lanes&=tile.columns[std::countr_zero(bits)][b%8];
                } else {
                    if(b%8==0) {
                        if(canPruneTile(*index,tileIdx)) {
                            selected.reset();
                            i=std::min(count,(tileIdx+1)*8)-1;
                            continue;
                        }
                        index->intersect(tileIdx,keys,active);
                    }
                    lanes=active[b%8];
                    const auto remaining=index->size-b*64;
                    if(remaining<64) lanes&=(uint64_t{1}<<remaining)-1;
                }
                if(!lanes) continue;
                if(selected) {
                    if(selected->matches.size()>=4096) selected.reset();
                    else selected->matches.push_back({b,lanes});
                }
                const auto& block=index->blocks[b];
                size_t folder=block.folder,row=block.row,cursor{};
                while(lanes) {
                    const auto slot=static_cast<size_t>(std::countr_zero(lanes));
                    lanes&=lanes-1;
                    row+=slot-cursor;
                    cursor=slot;
                    while(row>=dirs[folder]->rows.size()) {
                        row-=dirs[folder]->rows.size();
                        ++folder;
                    }
                    const auto& dir=dirs[folder];
                    if(dir.get()!=cachedFolder) {
                        cachedFolder=dir.get();
                        cachedMask=0;
                        const uint32_t driveBit=(requiredDriveBit || skipDriveMask)?pathDriveBit(dir->prefix):0u;
                        cachedSkipped=dir->retired.load(std::memory_order_acquire) ||
                            (requiredDriveBit && driveBit!=requiredDriveBit) ||
                            (skipDriveMask && (driveBit&skipDriveMask)!=0);
                        if(!cachedSkipped && useDirMask) {
                            cachedMask=dirCache.compute(dir->prefix,*filter.dirExpr);
                            if((cachedMask&negDirMask)!=0) cachedSkipped=true;
                        }
                    }
                    if(cachedSkipped) continue;
                    const auto& entry=dir->rows[row];
                    const bool isDir=(entry.attrs&FILE_ATTRIBUTE_DIRECTORY)!=0;
                    if((filter.filesOnly && isDir) || (filter.dirsOnly && !isDir)) continue;
                    wchar_t scratch[255];
                    const auto name=dir->name(entry.leaf,scratch);
                    if(!filter.fastHanNeedle.empty() && name.find(filter.fastHanNeedle)==View::npos) continue;
                    if(!filter.fastAsciiNeedle.empty() && std::all_of(name.begin(),name.end(),[](auto c){return c<128;}) &&
                       FindStringOrdinal(FIND_FROMSTART,name.data(),static_cast<int>(name.size()),
                                         filter.fastAsciiNeedle.data(),static_cast<int>(filter.fastAsciiNeedle.size()),TRUE)<0)
                        continue;
                    path.assign(dir->prefix);
                    path.append(name);
                    if(!accept(path,entry.attrs,cachedMask,useDirMask)) return false;
                }
            }
            if(selected) index->previous.store(std::move(selected));
        }
        if(done || !waiting || !waiting()) return true;
    }
}

void FixedIndex::scan(Str root,bool recursive,std::stop_token stop,bool early) {
    auto pendingRows=std::make_shared<QueryIndex>();
    const auto generation=++epoch;
    // Breadth first so a deep dependency tree cannot starve other top-level folders.
    std::deque<Str> pending{root};
    const auto deadline=GetTickCount64()+1600;
    size_t visited{};
    Str check;
    while(!pending.empty()) {
        if(stop.stop_requested()) return;
        if(early && (visited++>=50000 || GetTickCount64()>=deadline)) break;
        auto folder=std::make_shared<Folder>();
        folder->prefix=std::move(pending.front());
        pending.pop_front();
        folder->generation=generation;
        const auto& prefix=folder->prefix;
        if(excludedFolder(prefix)) continue;
        auto path=prefix;
        if(path.size()>7) path.pop_back();
        {
            auto attrs=GetFileAttributesW(path.c_str());
            if((attrs&excluded) || !(attrs&FILE_ATTRIBUTE_DIRECTORY)) continue;
            WIN32_FIND_DATAW data{};
            Find find{FindFirstFileExW((prefix+L"*").c_str(),FindExInfoBasic,&data,FindExSearchNameMatch,
                                       nullptr,FIND_FIRST_EX_LARGE_FETCH)};
            if(find.handle!=INVALID_HANDLE_VALUE) do {
                if(stop.stop_requested()) return;
                const auto attr=data.dwFileAttributes;
                const View name=data.cFileName;
                if((attr&excluded) || ignored(name) || prefix.size()+name.size()>=32760) continue;
                path.assign(prefix);
                path.append(name);
                if(!safePath(path,check)) continue;
                if(attr&FILE_ATTRIBUTE_DIRECTORY) {
                    path+=L'\\';
                    if(excludedFolder(path)) continue;
                    if(recursive) pending.push_back(path);
                }
                folder->add(name,attr);
            } while(FindNextFileW(find.handle,&data));
        }
        folder->rows.shrink_to_fit();
        folder->names.shrink_to_fit();
        folder->prefix.shrink_to_fit();
        {
            std::shared_lock guard(gate);
            auto it=folders.find(prefix);
            if(it!=folders.end() && it->second->rows==folder->rows &&
               it->second->names==folder->names) {
                it->second->generation=generation;
                continue;
            }
            if(it==folders.end() && folder->rows.empty()) continue;
        }
        pendingRows->add(folder);
        if(pendingRows->size>=8192 || pendingRows->directories.size()>=1024) {
            publish(std::move(pendingRows));
            pendingRows=std::make_shared<QueryIndex>();
        }
    }
    if(!stop.stop_requested()) publish(std::move(pendingRows));
    if(!early && recursive && !stop.stop_requested()) prune(root,generation);
}
namespace {
// The caller owns the OVERLAPPED until completion, including when the app stops.
struct Watch {
    Str root;
    UniqueHandle dir,event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    OVERLAPPED ov{};
    alignas(DWORD) std::array<std::byte,64*1024> bytes{};
    bool pending{};
    explicit Watch(const Str& path):root(prefixOf(path)),
        dir(CreateFileW(path.c_str(),FILE_LIST_DIRECTORY,sharing,nullptr,OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OVERLAPPED,nullptr)) {}
    ~Watch() {
        if(!pending) return;
        CancelIoEx(dir.get(),&ov);
        DWORD ignoredBytes{};
        GetOverlappedResult(dir.get(),&ov,&ignoredBytes,TRUE);
    }
    bool arm() {
        if(!dir || !event) return false;
        ResetEvent(event.get());
        ov={};
        ov.hEvent=event.get();
        pending=ReadDirectoryChangesW(dir.get(),bytes.data(),static_cast<DWORD>(bytes.size()),TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_DIR_NAME|FILE_NOTIFY_CHANGE_ATTRIBUTES|
            FILE_NOTIFY_CHANGE_SECURITY,nullptr,&ov,nullptr)!=FALSE;
        return pending;
    }
    bool changes(std::set<Str>& changed) {
        DWORD total{};
        pending=false;
        if(!GetOverlappedResult(dir.get(),&ov,&total,FALSE) || !total || total>bytes.size()) return false;
        constexpr auto header=offsetof(FILE_NOTIFY_INFORMATION,FileName);
        for(size_t pos=0;pos+header<=total;) {
            auto& row=*reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(bytes.data()+pos);
            if(!row.FileNameLength || row.FileNameLength%sizeof(wchar_t) || row.FileNameLength>total-pos-header)
                return false;
            View relative(row.FileName,row.FileNameLength/sizeof(wchar_t));
            if(!ignored(relative.substr(relative.rfind(L'\\')+1))) {
                Str path=root;
                path.append(relative);
                if(path.size()<32760 && safe(path) && !excludedFolder(prefixOf(path))) changed.insert(std::move(path));
            }
            if(!row.NextEntryOffset) return true;
            if(row.NextEntryOffset%sizeof(DWORD) || row.NextEntryOffset>total-pos) return false;
            pos+=row.NextEntryOffset;
        }
        return false;
    }
};
fs::path cacheFile() {
    Str exe(32768,0);
    const auto n=GetModuleFileNameW(nullptr,exe.data(),static_cast<DWORD>(exe.size()));
    if(!n || n>=exe.size()) return {};
    exe.resize(n);
    const auto bin=fs::path(extended(exe)).parent_path();
    if(bin.empty()) return {};
    fs::path data;
    std::error_code ec;
    if(fs::is_regular_file(bin/L"portable.flag",ec)) data=bin/L"data";
    else {
        if(fixtureRoot() || (ec && ec!=std::errc::no_such_file_or_directory)) return {};
        PWSTR raw{};
        if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,KF_FLAG_DONT_VERIFY,nullptr,&raw))) return {};
        std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> owned(raw,CoTaskMemFree);
        data=fs::path(extended(raw))/L"CoopTools";
    }
    if(data.empty() || !data.is_absolute() || !safe(data.native())) return {};
    if(!CreateDirectoryW(data.c_str(),nullptr) && GetLastError()!=ERROR_ALREADY_EXISTS) return {};
    auto attrs=GetFileAttributesW(data.c_str());
    if((attrs&excluded) || !(attrs&FILE_ATTRIBUTE_DIRECTORY)) return {};
    return data/L"file_index.bin";
}
}

void FixedIndex::run(const std::vector<Str>& drives,std::stop_token stop,HANDLE stopEvent,
                     const std::function<void()>& ready) {
    // Readers may still own this index after the worker fails or stops.
    struct Finish {
        FixedIndex& index;
        ~Finish() {
            std::unique_lock guard(index.gate);
            index.complete=true;
            index.published.notify_all();
        }
    } finish{*this};
    std::vector<std::unique_ptr<Watch>> watches;
    for(const auto& path:drives) {
        auto watch=std::make_unique<Watch>(path);
        watch->arm();
        watches.push_back(std::move(watch));
    }
    {
        std::unique_lock guard(gate);
        volumes=drives.size();
    }
    const auto cache=cacheFile();
    std::atomic_bool failed{};
    auto enumerate=[&](bool early) {
        std::atomic_size_t next{};
        std::vector<std::jthread> workers;
        const size_t limit=(!early && restored && !fixtureRoot())?2u:maxWorkers;
        for(size_t i=0;i<std::min(drives.size(),limit);++i) {
            workers.emplace_back([&,early]{
                try {
                    if(early || !restored) SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
                    else enableThreadEcoQoS();
                    UserContext user;
                    if(!user.enter()) {failed=true;return;}
                    while(!stop.stop_requested()) {
                        const size_t drive=next++;
                        if(drive>=drives.size()) break;
                        scan(prefixOf(drives[drive]),true,stop,early);
                    }
                } catch(...) {failed=true;}
            });
        }
    };
    bool headDiff=false;
    if(!cache.empty() && GetFileAttributesW(cache.c_str())!=INVALID_FILE_ATTRIBUTES) {
        // Start producing live rows even while a large protected snapshot is opening.
        std::jthread head([&]{
            try {enumerate(true);} catch(...) {failed=true;}
        });
        FixedIndex cached;
        bool loaded=cached.load(cache,drives,stop);
        head.join();
        if(loaded && !stop.stop_requested()) {
            // The current scan wins for directories published during restore.
            for(const auto& entry:folders) {
                auto it=cached.folders.find(entry.first);
                if(it!=cached.folders.end()) {
                    if(it->second->rows!=entry.second->rows || it->second->names!=entry.second->names)
                        headDiff=true;
                    cached.entries-=it->second->rows.size();
                    cached.memory-=it->second->bytes();
                    cached.folders.erase(it);
                } else headDiff=true;
            }
            cached.recentKeys.store(recentKeys.load(std::memory_order_relaxed));
            cached.compact(stop);
            if(stop.stop_requested()) return;
            for(const auto& [path,folder]:folders) cached.folders.emplace(path,folder);
            cached.entries+=entries;
            cached.memory+=memory;
            std::unique_lock guard(gate);
            folders.swap(cached.folders);
            entries=cached.entries;
            memory=cached.memory;
            restored=true;
            // Preserve the append cursor for an in-flight first query.
            segments.insert(segments.end(),cached.segments.begin(),cached.segments.end());
            published.notify_all();
        }
    }
    const uint64_t beforeReconcile=mutations.load(std::memory_order_relaxed);
    enumerate(false);
    if(stop.stop_requested() || failed) return;
    if(retiredBytes>=(16u<<20) || (restored && retiredBytes>0)) compact(stop);
    if(stop.stop_requested()) return;
    {
        std::unique_lock guard(gate);
        complete=true;
        published.notify_all();
    }
    if(!cache.empty() && (!restored || headDiff || mutations.load(std::memory_order_relaxed)!=beforeReconcile))
        save(cache,drives,stop);
    if(stop.stop_requested()) return;
    ready();
    enableThreadEcoQoS();
    // A single completion loop services every drive. Arm before applying the
    // batch so changes that happen during a repair enter the next batch.
    ULONGLONG checkpoint{};
    size_t unsavedBytes{};
    auto retry=GetTickCount64()+60000;
    // Overflow repairs can take minutes. Service other drives while the affected
    // drive is rescanned; its rearmed watch queues updates until reconciliation.
    std::map<Watch*,std::jthread> repairs;
    auto repair=[&](Watch& watch) {
        repairs.try_emplace(&watch,[&,root=watch.root]{
            try {
                enableThreadEcoQoS();
                UserContext user;
                if(user.enter()) scan(root,true,stop);
                else failed=true;
            } catch(...) {failed=true;}
        });
    };
    while(!stop.stop_requested()) {
        for(auto it=repairs.begin();it!=repairs.end();) {
            if(WaitForSingleObject(it->second.native_handle(),0)==WAIT_OBJECT_0) it=repairs.erase(it);
            else ++it;
        }
        if(failed) return;
        // Rapid churn in large folders may retire hundreds of snapshots before
        // the ten-minute disk checkpoint. Reclaim them without rewriting disk.
        if(repairs.empty() && retiredBytes>=(32u<<20)) {
            unsavedBytes+=retiredBytes;
            compact(stop);
        }
        std::vector<HANDLE> events{stopEvent};
        std::vector<Watch*> active;
        for(auto& watch:watches) if(watch->pending && !repairs.contains(watch.get())) {
            events.push_back(watch->event.get());
            active.push_back(watch.get());
        }
        for(auto& [_,worker]:repairs) events.push_back(worker.native_handle());
        const auto now=GetTickCount64();
        if(checkpoint && now>=checkpoint && repairs.empty()) {
            compact(stop);
            if(stop.stop_requested()) return;
            if(!cache.empty()) save(cache,drives,stop);
            checkpoint=0;
            unsavedBytes=0;
        }
        const bool disconnected=active.size()+repairs.size()!=watches.size();
        if(disconnected && now>=retry) {
            for(auto& watch:watches) if(!watch->pending && !repairs.contains(watch.get())) {
                auto replacement=std::make_unique<Watch>(watch->root);
                replacement->arm();
                watch=std::move(replacement);
                repair(*watch);
            }
            retry=GetTickCount64()+60000;
            unsavedBytes=(16u<<20);
            if(!checkpoint) checkpoint=now+600000;
            continue;
        }
        const auto limit=std::min(checkpoint && repairs.empty()?checkpoint:ULLONG_MAX,
                                  disconnected?retry:ULLONG_MAX);
        const auto timeout=limit==ULLONG_MAX?INFINITE:static_cast<DWORD>(limit>now?limit-now:0);
        const DWORD rc=WaitForMultipleObjects(static_cast<DWORD>(events.size()),events.data(),FALSE,timeout);
        if(rc==WAIT_TIMEOUT) continue;
        if(rc==WAIT_FAILED || rc==WAIT_OBJECT_0) return;
        if(rc-WAIT_OBJECT_0>active.size()) continue;
        auto& watch=*active.at(rc-WAIT_OBJECT_0-1);
        std::set<Str> changed;
        const bool received=watch.changes(changed);
        watch.arm();
        if(!received) {
            unsavedBytes=(16u<<20);
            repair(watch);
        } else {
            if(changed.empty()) continue;
            std::set<Str> parents;
            for(const auto& path:changed) {
                if(stop.stop_requested()) return;
                const auto parent=path.substr(0,path.rfind(L'\\')+1);
                if(!accessible(parent)) continue;
                parents.insert(parent);
                auto attrs=GetFileAttributesW(path.c_str());
                if(!(attrs&excluded) && (attrs&FILE_ATTRIBUTE_DIRECTORY)) scan(prefixOf(path),true,stop);
                else prune(prefixOf(path),UINT64_MAX);
            }
            for(const auto& parent:parents) scan(parent,false,stop);
        }
        const auto nextCheckpoint=GetTickCount64()+600000;
        if(!checkpoint || unsavedBytes+retiredBytes<(16u<<20)) checkpoint=nextCheckpoint;
    }
}

namespace {
// File names can themselves be private. DPAPI binds each block to the current
// user even when a portable install lives in a shared, readable directory.
constexpr DWORD version=0x31494643; // CFI1
constexpr size_t blockSize=1024*1024;
struct Blob {
    DATA_BLOB value{};
    ~Blob(){LocalFree(value.pbData);}
};
struct Temporary {
    fs::path path;
    UniqueHandle file;
    ~Temporary(){if(file) {file.reset();DeleteFileW(path.c_str());}}
};
class Writer {
    HANDLE file;
    std::vector<BYTE> buffer;
    size_t total{};
    bool write(const void* data,DWORD n) {
        DWORD done{};
        total+=n;
        return total<=FixedIndex::maxCacheBytes && WriteFile(file,data,n,&done,nullptr) && done==n;
    }
public:
    explicit Writer(HANDLE h):file(h) {buffer.reserve(blockSize+65536);}
    void number(DWORD value) {
        const auto p=reinterpret_cast<const BYTE*>(&value);
        buffer.insert(buffer.end(),p,p+sizeof(value));
    }
    void string(View value) {
        number(static_cast<DWORD>(value.size()));
        auto p=reinterpret_cast<const BYTE*>(value.data());
        buffer.insert(buffer.end(),p,p+value.size()*sizeof(wchar_t));
    }
    bool flush(bool finish=false) {
        if(!finish && buffer.size()<blockSize) return true;
        if(buffer.empty()) return true;
        DATA_BLOB in{static_cast<DWORD>(buffer.size()),buffer.data()};
        Blob out;
        if(!CryptProtectData(&in,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out.value)) return false;
        buffer.clear();
        return write(&out.value.cbData,sizeof(DWORD)) && write(out.value.pbData,out.value.cbData);
    }
};
class Reader {
    HANDLE file;
    ULONGLONG remaining;
    std::vector<BYTE> encrypted;
    Blob plain;
    size_t pos{};
    bool read(void* data,DWORD n) {
        DWORD done{};
        if(n>remaining || !ReadFile(file,data,n,&done,nullptr) || done!=n) return false;
        remaining-=n;
        return true;
    }
    bool take(void* dest,size_t n) {
        if(pos==plain.value.cbData) {
            DWORD size{};
            if(!read(&size,sizeof(size)) || !size || size>blockSize*2) return false;
            encrypted.resize(size);
            if(!read(encrypted.data(),size)) return false;
            DATA_BLOB blob{size,encrypted.data()};
            LocalFree(plain.value.pbData);
            plain.value={};
            if(!CryptUnprotectData(&blob,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plain.value) ||
               plain.value.cbData>blockSize*2) return false;
            pos=0;
        }
        if(n>plain.value.cbData-pos) return false;
        memcpy(dest,plain.value.pbData+pos,n);
        pos+=n;
        return true;
    }
public:
    Reader(HANDLE h,ULONGLONG size):file(h),remaining(size){}
    bool number(DWORD& out){return take(&out,sizeof(out));}
    bool string(Str& out,DWORD limit) {
        DWORD n{};
        if(!number(n) || !n || n>limit) return false;
        out.resize(n);
        return take(out.data(),n*sizeof(wchar_t)) && out.find(L'\0')==Str::npos;
    }
    bool end() const {return !remaining && pos==plain.value.cbData;}
};
DWORD serial(const Str& root) {
    DWORD value{};
    GetVolumeInformationW(root.substr(4,3).c_str(),nullptr,0,&value,nullptr,nullptr,nullptr,0);
    return value;
}
}

void FixedIndex::save(const fs::path& cache,const std::vector<Str>& roots,std::stop_token stop) const {
    std::vector<Directory> snap;
    {
        std::shared_lock guard(gate);
        // Preserve the last readable cache if the new scan exceeds count or memory limits.
        if(!fitsCache(folders.size(),entries,totalEstimatedBytesLocked())) return;
        snap.reserve(folders.size());
        for(const auto& [_,folder]:folders) snap.push_back(folder);
    }
    const auto tmp=cache.native()+L".tmp."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(GetTickCount64());
    Temporary temp{tmp,UniqueHandle(CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr))};
    if(!temp.file) return;
    Writer out(temp.file.get());
    out.number(version);
    out.number(static_cast<DWORD>(roots.size()));
    for(const auto& root:roots) {
        out.string(root);
        out.number(serial(root));
    }
    out.number(static_cast<DWORD>(snap.size()));
    for(const auto& folder:snap) {
        if(stop.stop_requested()) return;
        out.string(folder->prefix);
        out.number(static_cast<DWORD>(folder->rows.size()));
        for(const auto& row:folder->rows) {
            if(stop.stop_requested()) return;
            wchar_t scratch[255];
            out.string(folder->name(row.leaf,scratch));
            out.number(row.attrs);
            if(!out.flush()) return;
        }
    }
    if(!out.flush(true) || stop.stop_requested() || !FlushFileBuffers(temp.file.get())) return;
    temp.file.reset();
    if(!MoveFileExW(tmp.c_str(),cache.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
        DeleteFileW(tmp.c_str());
}

bool FixedIndex::load(const fs::path& cache,const std::vector<Str>& roots,std::stop_token stop) {
    if(GetFileAttributesW(cache.c_str())&(excluded|FILE_ATTRIBUTE_DIRECTORY)) return false;
    UniqueHandle file(CreateFileW(cache.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,
        OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    LARGE_INTEGER length{};
    if(!file || GetFileType(file.get())!=FILE_TYPE_DISK || !GetFileSizeEx(file.get(),&length) ||
       length.QuadPart<=0 || static_cast<ULONGLONG>(length.QuadPart)>maxCacheBytes) return false;
    Reader in(file.get(),length.QuadPart);
    DWORD magic{},count{};
    if(!in.number(magic) || magic!=version || !in.number(count) || count!=roots.size()) return false;
    Str name;
    for(const auto& root:roots) {
        DWORD id{};
        if(!in.string(name,32760) || root!=name || !in.number(id) || id!=serial(root)) return false;
    }
    if(!in.number(count) || !fitsCache(count,0,0)) return false;
    Tree restoredTree;
    size_t bytes{},items{};
    for(DWORD i=0;i<count;++i) {
        auto folder=std::make_shared<Folder>();
        DWORD size{};
        if(stop.stop_requested() || !in.string(folder->prefix,32760) || !folder->prefix.ends_with(L'\\') ||
           !std::any_of(roots.begin(),roots.end(),[&](const Str& root){return folder->prefix.starts_with(prefixOf(root));}) ||
           !safe(folder->prefix) || excludedFolder(folder->prefix) || !in.number(size) || !size ||
           !fitsCache(count,uint64_t{items}+size,bytes)) return false;
        for(DWORD j=0;j<size;++j) {
            DWORD attrs{};
            // The DPAPI record already carries a checked, single-component name.
            // Validate the boundary here. Engine checks the current full path,
            // parent permissions and file handle again before exposing any row.
            if(stop.stop_requested() || !in.string(name,255) || ignored(name) ||
               name.find_first_of(L"\\/:*?\"<>|")!=Str::npos || folder->prefix.size()+name.size()>=32760 ||
               !in.number(attrs) || (attrs&excluded)) return false;
            folder->add(name,attrs);
        }
        folder->rows.shrink_to_fit();
        folder->names.shrink_to_fit();
        bytes+=folder->bytes();
        items+=size;
        if(bytes>maxCacheBytes || (restoredTree.size() && restoredTree.rbegin()->first>=folder->prefix)) return false;
        restoredTree.emplace_hint(restoredTree.end(),folder->prefix,folder);
    }
    if(!in.end()) return false;
    std::unique_lock guard(gate);
    folders.swap(restoredTree);
    entries=items;
    memory=bytes;
    restored=true;
    return true;
}
}
