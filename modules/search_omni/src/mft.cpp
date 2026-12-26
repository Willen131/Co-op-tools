// Purpose: Enumerate NTFS FRNs and maintain names from journal deltas
// Entry: Journal::apply, Volumes::Drive::watch
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#include "mft.h"
#include "thread_qos.h"
#include <winioctl.h>
#include <algorithm>
#include "PinyinEngine.h"
#include "SearchPathPrefixCoalescer.h"
#include <emmintrin.h>
#include <bit>
namespace coop::search_omni {
namespace {
constexpr DWORD excluded=FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_OFFLINE|
                         FILE_ATTRIBUTE_RECALL_ON_OPEN|FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
constexpr uint64_t rootMask=0xffffffffffffULL;
constexpr size_t header=offsetof(USN_RECORD_V2,FileName);
constexpr DWORD relevant=USN_REASON_FILE_CREATE|USN_REASON_FILE_DELETE|USN_REASON_RENAME_NEW_NAME|
    USN_REASON_RENAME_OLD_NAME|USN_REASON_HARD_LINK_CHANGE|USN_REASON_BASIC_INFO_CHANGE|USN_REASON_REPARSE_POINT_CHANGE;
struct Cancelled {};
struct Channel final : JournalSource {
    Channel(HANDLE handle,std::stop_token token):volume(handle),stop(token) {}
    HANDLE volume;
    std::stop_token stop;
    UniqueHandle event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    DWORD request(DWORD code,void* in,DWORD len,void* out,DWORD cap,DWORD& bytes) override {
        if(!event || stop.stop_requested()) return ERROR_OPERATION_ABORTED;
        OVERLAPPED ov{};
        ov.hEvent=event.get();
        ResetEvent(ov.hEvent);
        if(DeviceIoControl(volume,code,in,len,out,cap,&bytes,&ov)) return ERROR_SUCCESS;
        auto error=GetLastError();
        if(error!=ERROR_IO_PENDING) return error;
        std::stop_callback cancel(stop,[&]{ CancelIoEx(volume,&ov); });
        return GetOverlappedResult(volume,&ov,&bytes,TRUE)?ERROR_SUCCESS:GetLastError();
    }
};
}
uint32_t StringPool::append(View name) {
    if(name.size()>UINT16_MAX || data.size()+name.size()+1>=UINT32_MAX)
        throw std::length_error("name pool");
    auto offset=static_cast<uint32_t>(data.size());
    data.push_back(static_cast<wchar_t>(name.size()));
    data.insert(data.end(),name.begin(),name.end());
    return offset;
}
// Hash adjacent pairs, including the first pair of every possible substring.
// Full pinyin and initials are independent streams so syllable boundaries survive.
uint32_t nameMask(View text) noexcept {
    uint32_t bits{};
    unsigned full{},initials{};
    auto add=[&](unsigned& prev,unsigned c) {
        c=(c|32u)+1;
        if(prev) bits|=1u<<(((prev*131u+c)*2654435761u)>>27);
        prev=c;
    };
    for(auto ch:text) {
        if(ch<128) { add(full,ch); add(initials,ch); }
        else if(auto py=PinyinEngine::LookupSyllableAscii(ch)) {
            add(initials,static_cast<unsigned char>(*py));
            while(*py) add(full,static_cast<unsigned char>(*py++));
        } else return UINT32_MAX; // Unicode case folding can introduce ASCII.
    }
    return bits;
}
size_t Journal::bucket(uint64_t id) const noexcept {
    return static_cast<size_t>((id^(id>>32))&(buckets.size()-1));
}
uint32_t Journal::find(uint64_t id) const noexcept {
    if(!buckets.empty())
        for(auto k=buckets[bucket(id)];k!=none;k=nodes[k].next)
            if(names.id(nodes[k].offset)==id) return k;
    return none;
}
void Journal::grow() {
    buckets.assign(buckets.empty()?1024:buckets.size()*2,none);
    for(uint32_t k=0;k<nodes.size();++k) {
        auto& n=nodes[k];
        if(n.offset==JournalPool::missing) continue;
        auto& head=buckets[bucket(names.id(n.offset))];
        n.next=head;
        head=k;
    }
}
bool applicationName(View name,bool directory) {
    if(directory) return false;
    const auto dot=name.rfind(L'.');
    if(dot==View::npos || name.size()-dot>10) return false;
    auto ext=lower(name.substr(dot));
    return ext==L".lnk" || ext==L".exe" || ext==L".url" || ext==L".appref-ms";
}

uint32_t driveLetterBit(wchar_t letter) noexcept {
    if(letter>=L'a' && letter<=L'z') letter=static_cast<wchar_t>(letter-(L'a'-L'A'));
    return (letter>=L'A' && letter<=L'Z')?(1u<<static_cast<unsigned>(letter-L'A')):0u;
}
uint32_t pathDriveBit(View path) noexcept {
    if(path.size()>=6 && path.starts_with(LR"(\\?\)") && path[5]==L':') return driveLetterBit(path[4]);
    if(path.size()>=2 && path[1]==L':') return driveLetterBit(path[0]);
    return 0u;
}
uint64_t namePrefixBits(View text) noexcept {
    if(text.empty()) return 0;
    const uint32_t first=detail::fastTowLower(text.front());
    uint64_t bits=1ull<<((first*2654435761u)>>27);
    if(text.size()>1) {
        const uint32_t pair=first*131u+detail::fastTowLower(text[1]);
        bits|=1ull<<(32+((pair*2654435761u)>>27));
    }
    return bits;
}
namespace {

// Only letters can disprove a stem match here. Unsupported characters
// conservatively disable this bound for the entire block.
uint64_t letters(View text) noexcept {
    uint64_t bits{};
    for(auto c:text) {
        if(c>=0x4e00 && c<=0x9fff) continue;
        if(c>127) return UINT64_MAX;
        const unsigned folded=c|32u;
        if(folded>='a' && folded<='z') bits|=1ull<<(folded-'a');
    }
    return bits;
}
View stem(View name,bool directory) noexcept {
    const auto dot=name.rfind(L'.');
    return directory || dot==0 ? name : name.substr(0,dot);
}
unsigned matchLanes(const uint32_t* masks,__m128i wanted) noexcept {
    const auto word=_mm_loadu_si128(reinterpret_cast<const __m128i*>(masks));
    const auto equal=_mm_cmpeq_epi32(_mm_and_si128(word,wanted),wanted);
    return static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(equal)));
}
bool possibleAsciiLiteral(View text,View literal) noexcept {
    if(std::any_of(text.begin(),text.end(),[](auto c){return c>127;})) return true;
    return FindStringOrdinal(FIND_FROMSTART,text.data(),static_cast<int>(text.size()),
                             literal.data(),static_cast<int>(literal.size()),TRUE)>=0;
}
}

// Preserve FRN enumeration order for content cursors. Only single positive
// literals can use the secondary order and the single-term rank bounds below.
bool Journal::needsCompact() const noexcept {
    return (discarded>65536 && discarded>names.size()/3) ||
           (sorted.size()>nodes.size()+65536 && sorted.size()-nodes.size()>nodes.size()/3);
}
Journal::CompactPlan Journal::prepareCompact(std::stop_token stop) const {
    if(stop.stop_requested()) throw Cancelled{};
    struct SortKey { uint64_t prefix; uint32_t node; };
    std::vector<SortKey> keys;
    keys.reserve(nodes.size());
    JournalPool::Row scanRow;
    for(uint32_t k=0;k<nodes.size();++k) {
        if((k&4095u)==0 && stop.stop_requested()) throw Cancelled{};
        const auto off=nodes[k].offset;
        if(off==JournalPool::missing) continue;
        names.read(off,scanRow);
        const auto nm=scanRow.name();
        uint64_t prefix{};
        const size_t n=std::min<size_t>(nm.size(),4);
        for(size_t i=0;i<n;++i) prefix|=static_cast<uint64_t>(nm[i])<<(48u-i*16u);
        keys.push_back({prefix,k});
    }
    size_t comparisons{};
    std::sort(keys.begin(),keys.end(),[&](const SortKey& a,const SortKey& b) {
        if((++comparisons&16383u)==0 && stop.stop_requested()) throw Cancelled{};
        if(a.prefix!=b.prefix) return a.prefix<b.prefix;
        JournalPool::Row lhs,rhs;
        names.read(nodes[a.node].offset,lhs);
        names.read(nodes[b.node].offset,rhs);
        return lhs.name()==rhs.name()?a.node<b.node:lhs.name()<rhs.name();
    });
    CompactPlan plan;
    plan.order.reserve(keys.size()+keys.size()/64);
    for(const auto& item:keys) plan.order.push_back(item.node);
    std::vector<SortKey>{}.swap(keys);
    plan.newOffsets.resize(plan.order.size());
    plan.bounds.resize((plan.order.size()+blockSize-1)/blockSize);
    plan.masks.reserve(plan.order.capacity());
    Str initials,full;
    std::string asciiInitials,asciiFull;
    JournalPool::Row first,row;
    JournalPool::Anchor anchor;
    for(uint32_t slot=0;slot<plan.order.size();++slot) {
        if((slot&1023u)==0 && stop.stop_requested()) throw Cancelled{};
        const uint32_t k=plan.order[slot];
        const bool start=slot%32==0;
        if(start) anchor={};
        auto& current=start?first:row;
        names.read(nodes[k].offset,current);
        const auto name=current.name();
        plan.newOffsets[slot]=plan.fresh.append(current.id,current.parent,current.attributes,name,&anchor);
        plan.masks.push_back(frnMasks[k]);
        auto& block=plan.bounds[slot/blockSize];
        block.literal|=namePrefixBits(name);
        block.shortest=std::min(block.shortest,static_cast<uint16_t>(name.size()));
        const bool directory=(current.attributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
        block.app|=applicationName(name,directory);
        block.stemLetters|=letters(stem(name,directory));
        if(std::any_of(name.begin(),name.end(),[](auto c){return c>127;})) {
            PinyinEngine::BuildNormalizedPinyin(name,asciiInitials,asciiFull,initials,full);
            block.stemLetters|=letters(stem(initials,directory))|letters(stem(full,directory));
            block.initials|=namePrefixBits(initials);
            block.full|=namePrefixBits(full);
        }
    }
    // A partial last block may receive unsorted deltas. Never prune it.
    plan.bounds.resize(plan.order.size()/blockSize);
    plan.fresh.trim();
    return plan;
}
void Journal::commitCompact(CompactPlan&& plan) noexcept {
    for(uint32_t slot=0;slot<plan.order.size();++slot) {
        auto& n=nodes[plan.order[slot]];
        n.offset=plan.newOffsets[slot];
        n.sortedSlot=slot;
    }
    ++orderVersion;
    sorted.swap(plan.order);
    blocks.swap(plan.bounds);
    sortedMasks.swap(plan.masks);
    std::swap(names,plan.fresh);
    discarded=0;
}
void Journal::compact(std::stop_token stop) {
    auto plan=prepareCompact(stop);
    commitCompact(std::move(plan));
}
void Journal::invalidate(Node& n) {
    if(n.sortedSlot==none) return;
    sorted[n.sortedSlot]=none;
    sortedMasks[n.sortedSlot]=0;
    n.sortedSlot=none;
}
void Journal::appendDelta(uint32_t k) {
    if(sorted.empty()) return;
    nodes[k].sortedSlot=static_cast<uint32_t>(sorted.size());
    sorted.push_back(k);
    sortedMasks.push_back(frnMasks[k]);
}

bool Journal::rankedCandidates(Cursor& cursor,View query,uint32_t required,Token token,
                               Batch& out,const PageBound& page) const {
    // A compaction between batches can move unseen rows before the cursor.
    // Restart on the new order. The bounded heap already deduplicates paths.
    if(cursor.order!=orderVersion) cursor={0,false,orderVersion};
    auto& pos=cursor.pos;
    if(sorted.empty()) {
        if(pos>=nodes.size()) return false;
        // No compact snapshot yet. Let the expression evaluate every live row.
        pos=candidates(pos,{},0,token,out);
        return true;
    }
    const bool han=query.front()>=0x4e00;
    const auto bits=namePrefixBits(query);
    const auto requiredLetters=han?0:letters(query);
    const auto wanted=_mm_set1_epi32(static_cast<int>(required));
    bool pastWorstName=false;
    out.count=0;
    for(;;) {
        if(token.cancelled()) return false;
        if(pos>=sorted.size()) {
            if(cursor.remainder) return false;
            cursor.remainder=true;
            pastWorstName=false;
            pos=0;
        }
        const auto end=std::min(pos+blockSize,sorted.size());
        const auto index=pos/blockSize;
        if(index<blocks.size()) {
            const auto& block=blocks[index];
            // calculateRank: exact 0, stem prefix 1, full pinyin 2, initials 3,
            // all other hits >=4. Hash collisions only lower the bound.
            int best=4;
            if((block.literal&bits)==bits) best=block.shortest<=query.size()?0:1;
            else if(!han && (block.full&bits)==bits) best=2;
            else if(!han && (block.initials&bits)==bits) best=3;
            if((best==4)!=cursor.remainder) {pos=end;continue;}
            if(best==4 && (block.stemLetters&requiredLetters)!=requiredLetters) best=7;
            if(page.hits.size()==page.capacity) {
                const auto& worst=page.hits.front();
                if(block.app) --best;
                if(best>worst.rank) {pos=end;continue;}
                if(best==worst.rank) {
                    if(pastWorstName) {pos=end;continue;}
                    size_t first=pos;
                    while(first<end && sorted[first]==none) ++first;
                    if(first==end) {pos=end;continue;}
                    JournalPool::Row firstRow;
                    names.read(nodes[sorted[first]].offset,firstRow);
                    pastWorstName=firstRow.name()>worst.name;
                    if(pastWorstName) {pos=end;continue;}
                }
            }
        } else if(cursor.remainder) return false;
        // Emit at most one block before re-reading the result heap. No views
        // or iterators into mutable journal storage escape the shared lock.
        while(pos<end) {
            size_t width=1;
            unsigned lanes=1;
            if(pos+4<=end) {
                width=4;
                lanes=matchLanes(sortedMasks.data()+pos,wanted);
            }
            while(lanes) {
                const auto slot=pos+std::countr_zero(lanes);
                const auto k=sorted[slot];
                lanes&=lanes-1;
                if(k==none || (sortedMasks[slot]&required)!=required) continue;
                JournalPool::Row row;
                names.read(nodes[k].offset,row);
                const auto name=row.name();
                if(han ? name.find(query)==View::npos : !possibleAsciiLiteral(name,query)) continue;
                out.add(row.id,static_cast<uint32_t>(k));
            }
            pos+=width;
        }
        if(out.count) return true;
    }
}
void Journal::update(uint64_t id,uint64_t parent,DWORD attributes,View name,DWORD reason) {
    if(buckets.empty()) grow();
    const bool oldName=(reason&USN_REASON_RENAME_OLD_NAME) && !(reason&USN_REASON_RENAME_NEW_NAME);
    const bool deleting=(reason&USN_REASON_FILE_DELETE)!=0;
    // A stale delete/old record describes just that historical directory entry.
    const bool blocked=!oldName && !deleting && (attributes&excluded)!=0;
    const bool renamed=(reason&USN_REASON_RENAME_NEW_NAME)!=0;
    // The FRN describes a file. Its directory entries share one hash chain,
    // with independent slots, search masks and pool rows for observed names.
    auto link=&buckets[bucket(id)];
    uint32_t k=none;
    bool multiple=false;
    while(*link!=none) {
        auto& n=nodes[*link];
        if(names.id(n.offset)!=id) { link=&n.next; continue; }
        JournalPool::Row previous;
        names.read(n.offset,previous);
        const bool exact=previous.parent==parent && previous.name()==name;
        if(blocked || ((deleting || oldName) && exact)) {
            const auto removed=*link;
            *link=n.next;
            invalidate(n);
            discarded+=previous.used;
            n.offset=JournalPool::missing;
            frnMasks[removed]=0;
            n.next=freeHead;
            freeHead=removed;
            continue;
        }
        if(exact && !oldName && !deleting) {
            if(renamed) renaming.erase(id);
            if(previous.attributes!=attributes) {
                n.offset=names.append(id,parent,attributes,name);
                discarded+=previous.used;
                invalidate(n);
                appendDelta(*link);
            }
            return;
        }
        multiple=k!=none;
        k=*link;
        link=&n.next;
    }
    if(blocked || oldName || deleting) {
        if(k==none) renaming.erase(id);
        else if(oldName && !deleting) renaming.insert(id);
        return;
    }
    // OLD may be in the preceding read, or describe an unenumerated link.
    // Only a standalone NEW with a single unambiguous predecessor replaces it.
    const bool paired=renamed && renaming.erase(id)!=0;
    if(k!=none && !multiple && !paired && renamed && !(reason&USN_REASON_HARD_LINK_CHANGE)) {
        auto& n=nodes[k];
        JournalPool::Row previous;
        names.read(n.offset,previous);
        n.offset=names.append(id,parent,attributes,name);
        discarded+=previous.used;
        if(previous.name()!=name || previous.attributes!=attributes) {
            invalidate(n);
            frnMasks[k]=nameMask(name);
            appendDelta(k);
        }
        return;
    }
    // HARD_LINK_CHANGE does not identify a removed sibling or enumerate links.
    // Retain only reported candidates. Access is checked for each resolved path.
    // Keep chains short without reserving a hash head for every row.
    if(freeHead==none && nodes.size()>=buckets.size()*4) grow();
    auto& head=buckets[bucket(id)];
    Node n{names.append(id,parent,attributes,name),head};
    if(freeHead==none) {
        if(nodes.size()>=none) throw std::length_error("journal rows");
        k=static_cast<uint32_t>(nodes.size());
        nodes.push_back(n);
        frnMasks.push_back(nameMask(name));
    } else {
        k=freeHead;
        freeHead=nodes[k].next;
        nodes[k]=n;
        frnMasks[k]=nameMask(name);
    }
    head=k;
    appendDelta(k);
}
size_t Journal::candidates(size_t pos,View literal,uint32_t required,Token token,Batch& out,
                           View han,bool filesOnly,bool dirsOnly) const {
    out.count=0;
    const auto wanted=_mm_set1_epi32(static_cast<int>(required));
    const bool needRow=!literal.empty() || !han.empty() || filesOnly || dirsOnly;
    while(pos<nodes.size() && out.count+4<=out.ids.size()) {
        if((pos&1023)==0 && token.cancelled()) break;
        const auto width=pos+4<=nodes.size()?4u:1u;
        unsigned lanes=width==4?matchLanes(frnMasks.data()+pos,wanted):1;
        while(lanes) {
            const auto k=pos+std::countr_zero(lanes);
            lanes&=lanes-1;
            const auto& n=nodes[k];
            if(n.offset==JournalPool::missing || (frnMasks[k]&required)!=required) continue;
            if(!needRow) out.add(names.id(n.offset),static_cast<uint32_t>(k));
            else {
                JournalPool::Row row;
                names.read(n.offset,row);
                const bool isDir=(row.attributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
                if((filesOnly && isDir) || (dirsOnly && !isDir)) continue;
                const auto name=row.name();
                if(!han.empty() && name.find(han)==View::npos) continue;
                if(!literal.empty() && !possibleAsciiLiteral(name,literal)) continue;
                out.add(row.id,static_cast<uint32_t>(k));
            }
        }
        pos+=width;
    }
    return pos;
}
bool Journal::apply(std::span<const std::byte> bytes,bool delta,std::stop_token stop,bool autoCompact) {
    if(delta && !bytes.empty()) ++*revision;
    while(!bytes.empty()) {
        USN_RECORD_V2 row{};
        if(bytes.size()<header) return false;
        memcpy(&row,bytes.data(),header);
        if(row.MajorVersion!=2 || row.RecordLength>bytes.size() || row.RecordLength<header ||
           (row.RecordLength&7) || row.FileNameOffset<header || !row.FileNameLength ||
           (row.FileNameLength&1) || (row.FileNameOffset&1) ||
           size_t(row.FileNameOffset)+row.FileNameLength>row.RecordLength || row.FileNameLength>510) return false;
        auto id=row.FileReferenceNumber;
        auto reason=delta?row.Reason:0;
        if((id&rootMask)!=5) {
            wchar_t buffer[255];
            memcpy(buffer,bytes.data()+row.FileNameOffset,row.FileNameLength);
            View name(buffer,row.FileNameLength/2);
            if(name.find_first_of(L"\\/:")!=Str::npos || name.find(L'\0')!=Str::npos || name==L"." || name==L"..") return false;
            update(id,row.ParentFileReferenceNumber,row.FileAttributes,name,reason);
        }
        bytes=bytes.subspan(row.RecordLength);
    }
    if(delta && autoCompact && needsCompact()) compact(stop);
    return true;
}
Str Journal::path(uint64_t id,wchar_t drive) const {
    Str result;
    DWORD attributes{};
    buildPath(id,drive,result,attributes);
    return result;
}
bool Journal::buildPath(uint64_t id,wchar_t drive,Str& p,DWORD& attributes,uint32_t leaf) const {
    p.clear();
    std::array<uint64_t,1024> parts;
    JournalPool::Row row;
    size_t depth{};
    size_t length=7;
    while((id&rootMask)!=5) {
        const auto i=depth || leaf==none ? find(id) : leaf;
        if(i>=nodes.size() || depth>=parts.size()) return false;
        const auto offset=nodes[i].offset;
        if(offset==JournalPool::missing) return false;
        names.read(offset,row);
        if(row.id!=id) return false; // Batch slot recycled after releasing the read lock.
        if(row.parent==id || (depth && !(row.attributes&FILE_ATTRIBUTE_DIRECTORY))) return false;
        if(!depth) attributes=row.attributes;
        parts[depth++]=offset;
        length+=row.length+1;
        if(length>=32767) return false;
        id=row.parent;
    }
    p.reserve(length);
    p=LR"(\\?\)";
    p+=drive;
    p+=L':';
    while(depth) {
        names.read(parts[--depth],row);
        p+=L'\\';
        p+=row.name();
    }
    return true;
}
namespace {
constexpr auto initialDelay=250ms;
constexpr auto maximumDelay=30000ms;
}
void JournalSource::pause(std::stop_token stop,std::chrono::milliseconds delay) {
    std::condition_variable_any wake;
    std::mutex mutex;
    std::unique_lock guard(mutex);
    wake.wait_for(guard,stop,delay,[]{return false;});
}
void Volumes::Drive::reset() {
    ready=false;
    std::unique_lock guard(lock);
    ++generation;
    journal=Journal{};
}
void Volumes::Drive::watch(std::stop_token stop,JournalSource& io) {
    auto delay=initialDelay;
    reset();
    while(!stop.stop_requested()) {
        try {
            follow(stop,io,delay);
        } catch(const Cancelled&) {
            // The unpublished snapshot is discarded on unwind.
        } catch(const std::exception&) {
            // A failed allocation or pool rebuild may invalidate a partial batch.
        }
        reset();
        if(stop.stop_requested()) break;
        io.pause(stop,delay);
        delay=std::min(maximumDelay,delay*2);
    }
}
void Volumes::Drive::follow(std::stop_token stop,JournalSource& io,std::chrono::milliseconds& delay) {
    DWORD done{};
    auto query=[&](USN_JOURNAL_DATA_V0& info) {
        return !stop.stop_requested() &&
            !io.request(FSCTL_QUERY_USN_JOURNAL,nullptr,0,&info,sizeof(info),done) && done>=sizeof(info);
    };
    USN_JOURNAL_DATA_V0 info{};
    if(!query(info)) return;
    std::vector<std::byte> buf(1024*1024);
    const auto cap=static_cast<DWORD>(buf.size());
    MFT_ENUM_DATA_V0 scan{0,0,info.NextUsn};
    Journal snapshot;
    while(!stop.stop_requested()) {
        DWORD err=io.request(FSCTL_ENUM_USN_DATA,&scan,sizeof(scan),buf.data(),cap,done);
        if(err==ERROR_HANDLE_EOF) break;
        if(err || done<8 || done>cap || !snapshot.apply({buf.data()+8,done-8},false,stop)) return;
        uint64_t next{};
        memcpy(&next,buf.data(),8);
        if(next<=scan.StartFileReferenceNumber) return;
        scan.StartFileReferenceNumber=next;
    }
    if(stop.stop_requested()) return;
    snapshot.compact(stop);
    // Compaction may take long enough for wrap or journal recreation. Never
    // expose the snapshot until the pre-scan cursor has caught up to this fence.
    USN_JOURNAL_DATA_V0 fence{};
    if(!query(fence) || info.UsnJournalID!=fence.UsnJournalID ||
       info.NextUsn<std::max(fence.FirstUsn,fence.LowestValidUsn) || info.NextUsn>fence.NextUsn) return;
    READ_USN_JOURNAL_DATA_V0 read{info.NextUsn,relevant,FALSE,0,0,info.UsnJournalID};
    auto readNext=[&] {
        if(stop.stop_requested() ||
           io.request(FSCTL_READ_USN_JOURNAL,&read,sizeof(read),buf.data(),cap,done) ||
           done<8 || done>cap) return false;
        USN next{};
        memcpy(&next,buf.data(),8);
        if(next<=read.StartUsn) return false;
        read.StartUsn=next;
        return !stop.stop_requested();
    };
    while(read.StartUsn<fence.NextUsn) {
        if(!readNext() || !snapshot.apply({buf.data()+8,done-8},true,stop)) return;
    }
    {
        std::unique_lock guard(lock);
        if(stop.stop_requested()) return;
        journal=std::move(snapshot);
        ready=true;
    }
    // Block for journal activity. Repeated publish/read failures must still
    // back off, so reset the delay only after real forward progress.
    read.BytesToWaitFor=1;
    while(readNext()) {
        bool compactNeeded=false;
        {
            std::unique_lock guard(lock);
            try {
                if(!journal.apply({buf.data()+8,done-8},true,stop,false)) { ready=false; return; }
            } catch(...) { ready=false; throw; }
            compactNeeded=journal.needsCompact();
        }
        if(compactNeeded) {
            auto plan=journal.prepareCompact(stop);
            if(stop.stop_requested()) return;
            {
                std::unique_lock guard(lock);
                journal.commitCompact(std::move(plan));
            }
        }
        delay=initialDelay;
    }
    ready=false;
}
bool Volumes::start() {
    if(fixtureRoot()) return false;
    std::lock_guard guard(gate);
    if(!drives.empty()) return true;
    DWORD mask=GetLogicalDrives();
    for(unsigned i=0;i<26;++i) if(mask&(1u<<i)) {
        wchar_t root[]=L"A:\\",name[]=LR"(\\.\A:)";
        name[4]=root[0]=static_cast<wchar_t>(L'A'+i);
        wchar_t fsName[32]{};
        if(GetDriveTypeW(root)!=DRIVE_FIXED ||
           !GetVolumeInformationW(root,nullptr,0,nullptr,nullptr,nullptr,fsName,32) || _wcsicmp(fsName,L"NTFS")) continue;
        auto d=std::make_shared<Drive>();
        d->device.reset(CreateFileW(name,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                     nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr));
        if(!d->device) continue;
        d->letter=root[0];
        d->reader=std::jthread([p=d.get()](std::stop_token stop){
            enableThreadEcoQoS();
            Channel io{p->device.get(),stop};
            try {p->watch(stop,io);} catch(...) {p->ready=false;}
        });
        drives.push_back(std::move(d));
    }
    return !drives.empty();
}
void Volumes::clear() {
    std::vector<std::shared_ptr<Drive>> retiring;
    { std::lock_guard guard(gate); retiring.swap(drives); }
    for(auto& d:retiring) d->reader.request_stop();
}
size_t Volumes::count() const {
    std::lock_guard guard(gate);
    return static_cast<size_t>(std::count_if(drives.begin(),drives.end(),[](auto& d){return d->ready.load();}));
}
uint32_t Volumes::ownedDriveMask() const noexcept {
    std::lock_guard guard(gate);
    uint32_t mask{};
    for(const auto& d:drives) if(d) mask|=driveLetterBit(d->letter);
    return mask;
}
uint32_t Volumes::readyDriveMask() const noexcept {
    std::lock_guard guard(gate);
    uint32_t mask{};
    for(const auto& d:drives) if(d && d->ready.load(std::memory_order_acquire)) mask|=driveLetterBit(d->letter);
    return mask;
}
bool Volumes::visit(View simple,Token tok,const Visitor& accept,const PageBound* page) const {
    IndexPrefilter filter;
    if(!simple.empty()) {
        filter.rankedTerm=simple;
        filter.mftMask=nameMask(simple);
        if(simple.front()>=0x4e00) filter.fastHanNeedle.assign(simple);
        else filter.fastAsciiNeedle.assign(simple);
    }
    return visitPrefiltered(filter,tok,accept,page);
}
bool Volumes::visitPrefiltered(const IndexPrefilter& filter,Token tok,const Visitor& accept,const PageBound* page) const {
    std::array<std::shared_ptr<Drive>,26> copy;
    {std::lock_guard guard(gate); std::copy(drives.begin(),drives.end(),copy.begin());}
    const auto required=filter.mftMask;
    // Per-visit scratch is reused across candidates and never shared between
    // callers. The visitor borrows the path only until the callback returns.
    Str normalized;
    std::array<Str,256> paths;
    std::array<DWORD,256> attrs{};
    for(auto& d:copy) {
        if(!d || !d->ready) continue;
        if(filter.requiredDrive && driveLetterBit(d->letter)!=driveLetterBit(filter.requiredDrive)) continue;
        // Never retain iterators across a journal mutation or hold a volume lock during file I/O.
        Journal::Batch batch;
        size_t pos{};
        Journal::Cursor cursor;
        std::optional<uint64_t> generation;
        for(;;) {
            uint64_t revision{};
            std::shared_ptr<std::atomic_uint64_t> changes;
            {
                std::shared_lock guard(d->lock);
                if(!generation) generation=d->generation.load();
                if(!d->ready || *generation!=d->generation || pos>=d->journal.nodes.size()) break;
                changes=d->journal.revision;
                revision=changes->load();
                if(page && !filter.rankedTerm.empty()) {
                    if(!d->journal.rankedCandidates(cursor,filter.rankedTerm,required,tok,batch,*page)) break;
                } else pos=d->journal.candidates(pos,filter.fastAsciiNeedle,required,tok,batch,
                                                 filter.fastHanNeedle,filter.filesOnly,filter.dirsOnly);
                for(size_t i=0;i<batch.count;++i) {
                    if(tok.cancelled()) return false;
                    if(!d->journal.buildPath(batch.ids[i],d->letter,paths[i],attrs[i],batch.slots[i]))
                        paths[i].clear();
                }
            }
            if(tok.cancelled()) return false;
            for(size_t i=0;i<batch.count;++i) {
                if(tok.cancelled()) return false;
                if(!d->ready || *generation!=d->generation) break;
                auto& path=paths[i];
                auto& attributes=attrs[i];
                if(revision!=changes->load()) {
                    std::shared_lock guard(d->lock);
                    if(!d->ready || *generation!=d->generation) break;
                    if(!d->journal.buildPath(batch.ids[i],d->letter,path,attributes,batch.slots[i])) continue;
                    const bool isDir=(attributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
                    if((filter.filesOnly && isDir) || (filter.dirsOnly && !isDir)) continue;
                    const auto name=View(path).substr(path.rfind(L'\\')+1);
                    if(!filter.fastHanNeedle.empty() && name.find(filter.fastHanNeedle)==View::npos) continue;
                    if(!filter.fastAsciiNeedle.empty() && !possibleAsciiLiteral(name,filter.fastAsciiNeedle)) continue;
                }
                if(path.empty()) continue;
                if(safePath(path,normalized) && !accept(path,attributes)) return false;
            }
        }
    }
    return true;
}
}
