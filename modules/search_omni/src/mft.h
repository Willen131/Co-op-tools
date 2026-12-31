// Purpose: Read-only NTFS journal state
// Entry: Volumes::start
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#pragma once
#include "search.h"
#include "journal_pool.h"
#include <unordered_set>
#include <shared_mutex>
#include <functional>
#include <array>
namespace coop::search_omni {
using Visitor=std::function<bool(const Str&,DWORD)>;
using DirVisitor=std::function<bool(const Str&,DWORD,uint64_t,bool)>;
// Offsets remain valid when the backing allocation grows. Names are length-prefixed UTF-16.
struct StringPool {
    std::vector<wchar_t> data;
    uint32_t append(View);
    View get(uint32_t offset) const noexcept {
        return {data.data()+offset+1,static_cast<size_t>(data[offset])};
    }
};
uint32_t nameMask(View) noexcept;
uint32_t characterMask(View) noexcept;
uint64_t namePrefixBits(View) noexcept;
uint32_t driveLetterBit(wchar_t letter) noexcept;
uint32_t pathDriveBit(View path) noexcept;
bool safePath(View path,Str& scratch);
bool applicationName(View name,bool directory);
struct PageBound {
    const Results& hits;
    size_t capacity;
};
struct Journal {
    static constexpr uint32_t none=UINT32_MAX;
    struct Node {
        uint64_t offset;
        uint32_t next;
        uint32_t sortedSlot=none;
    };
    static_assert(sizeof(Node)==16);
    std::vector<Node> nodes;
    std::vector<uint32_t> buckets,frnMasks;
    JournalPool names;
    std::shared_ptr<std::atomic_uint64_t> revision=std::make_shared<std::atomic_uint64_t>();
    size_t discarded{};
    uint32_t freeHead=none;
    void compact(std::stop_token stop={});
    bool needsCompact() const noexcept;
    bool apply(std::span<const std::byte> bytes,bool delta,std::stop_token stop={},bool autoCompact=true);
    Str path(uint64_t id,wchar_t drive) const;
    bool buildPath(uint64_t id,wchar_t drive,Str& path,DWORD& attributes,uint32_t leaf=none) const;
    struct Batch {
        std::array<uint64_t,256> ids;
        std::array<uint32_t,256> slots;
        size_t count{};
        void add(uint64_t id,uint32_t slot) noexcept {
            ids[count]=id;
            slots[count++]=slot;
        }
    };
    size_t candidates(size_t pos,View literal,uint32_t required,Token,Batch&,
                      View han={},bool filesOnly=false,bool dirsOnly=false) const;
    struct Cursor { size_t pos{}; bool remainder{}; uint64_t order{}; };
    bool rankedCandidates(Cursor&,View,uint32_t,Token,Batch&,const PageBound&) const;
    uint32_t find(uint64_t id) const noexcept;
private:
    static constexpr size_t blockSize=128;
    struct Block {
        uint64_t literal{},full{},initials{},stemLetters{};
        uint16_t shortest=UINT16_MAX;
        bool app{};
    };
public:
    struct CompactPlan {
        std::vector<uint32_t> order;
        std::vector<uint64_t> newOffsets;
        std::vector<Block> bounds;
        std::vector<uint32_t> masks;
        JournalPool fresh;
    };
    CompactPlan prepareCompact(std::stop_token stop={}) const;
    void commitCompact(CompactPlan&& plan) noexcept;
private:
    std::vector<Block> blocks;
    std::vector<uint32_t> sorted,sortedMasks;
    uint64_t orderVersion{};
    // Only needed for split rename pairs where a sibling name survives.
    std::unordered_set<uint64_t> renaming;
    void invalidate(Node&);
    void appendDelta(uint32_t);
    size_t bucket(uint64_t id) const noexcept;
    void grow();
    void update(uint64_t id,uint64_t parent,DWORD attributes,View name,DWORD reason);
};
struct JournalSource {
    virtual DWORD request(DWORD,void*,DWORD,void*,DWORD,DWORD&)=0;
    virtual void pause(std::stop_token,std::chrono::milliseconds);
    virtual ~JournalSource()=default;
};
class Volumes {
    friend struct MemoryFixture;
    struct Drive {
        wchar_t letter{};
        UniqueHandle device;
        mutable std::shared_mutex lock;
        Journal journal;
        std::atomic_uint64_t generation{};
        std::atomic_bool ready{};
        std::jthread reader;
        void watch(std::stop_token,JournalSource&);
        void follow(std::stop_token,JournalSource&,std::chrono::milliseconds&);
        void reset();
    };
    mutable std::mutex gate;
    std::vector<std::shared_ptr<Drive>> drives;
public:
    ~Volumes() { clear(); }
    bool start();
    void clear();
    size_t count() const;
    uint32_t ownedDriveMask() const noexcept;
    uint32_t readyDriveMask() const noexcept;
    bool visit(View simple,Token,const Visitor&,const PageBound* page=nullptr) const;
    bool visitPrefiltered(const IndexPrefilter& filter,Token,const Visitor&,const PageBound* page=nullptr) const;
};
}
