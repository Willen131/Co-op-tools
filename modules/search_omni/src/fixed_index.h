// Purpose: Incremental user-mode index for fixed drives
// Entry: FixedIndex::run
// Layer: L4 search
// Thread: one coordinator, bounded scanners, concurrent readers
// Ownership: immutable directory batches own the strings borrowed by the directory map
// License: GPL-3.0
#pragma once
#include "user_index.h"
#include <map>

namespace coop::search_omni {
class FixedIndex {
    friend struct PreindexFixture;
    static constexpr bool fitsCache(size_t directories,uint64_t items,size_t bytes) noexcept {
        return directories<=2'000'000 && items<=10'000'000 && bytes<=maxCacheBytes;
    }
    struct Folder {
        struct Row {
            uint32_t leaf;
            DWORD attrs;
            bool operator==(const Row&) const=default;
        };
        Str prefix;
        // Latin-1 or verbatim UTF-16 code units. The on-disk format is unchanged.
        std::vector<uint8_t> names;
        View name(uint32_t offset,wchar_t (&scratch)[255]) const noexcept;
        std::vector<Row> rows;
        mutable uint64_t generation{}; // gate protects reconciliation stamps
        mutable std::atomic_bool retired{};
        size_t bytes() const noexcept;
        void add(View name,DWORD attrs);
    };
    using Directory=std::shared_ptr<const Folder>;
    using Tree=std::map<View,Directory>;
    struct QueryIndex {
        struct Block {
            size_t folder,row;
        };
        static constexpr size_t stride=64;
        std::vector<Directory> directories;
        std::vector<Block> blocks;
        // One cache line supplies a column for 512 names.
        struct Tile { uint64_t columns[64][8]{}; };
        struct TileSummary {
            uint64_t prefixBits{};
            uint16_t minLen{UINT16_MAX};
            uint8_t hasApp{};
            uint8_t hasNonAscii{};
        };
        static_assert(sizeof(TileSummary)==16);
        std::vector<Tile> tiles;
        std::vector<TileSummary> summaries;
        struct Selection {
            struct Match {size_t block;uint64_t lanes;};
            uint64_t keys{};
            std::vector<Match> matches;
        };
        // Only bit positions, never paths or permissions. A stricter query can
        // reuse this subset without touching the other blocks.
        mutable std::atomic<std::shared_ptr<const Selection>> previous;
        size_t size{};
        void add(const Directory&);
        void prime(uint64_t keys) const;
        void intersect(size_t tile,uint64_t keys,uint64_t (&active)[8]) const;
    };
    mutable std::shared_mutex gate;
    Tree folders;
    std::vector<std::shared_ptr<const QueryIndex>> segments;
    mutable std::condition_variable_any published;
    bool complete{};
    mutable std::atomic_uint64_t recentKeys{};
    size_t entries{},memory{},volumes{},retiredBytes{};
    bool restored{};
    std::atomic_uint64_t epoch{};
    std::atomic_uint64_t mutations{};
    size_t totalEstimatedBytesLocked() const noexcept;
    void publish(std::shared_ptr<QueryIndex>);
    void prune(View prefix,uint64_t generation);
    void scan(Str prefix,bool recursive,std::stop_token stop,bool early=false);
    bool load(const fs::path&,const std::vector<Str>&,std::stop_token);
    void save(const fs::path&,const std::vector<Str>&,std::stop_token) const;
    void compact(std::stop_token);

public:
    static constexpr uint64_t maxCacheBytes=768ull*1024*1024;
    void run(const std::vector<Str>& drives,std::stop_token stop,HANDLE stopEvent,
             const std::function<void()>& ready);
    bool visit(Token,const Visitor&,View simple,const std::function<bool()>& waiting={}) const;
    bool visit(Token,const DirVisitor&,const IndexPrefilter&,const std::function<bool()>& waiting={},
               const PageBound* page=nullptr,uint32_t skipDriveMask=0) const;
    void metrics(PreindexMetrics&) const;
};
}
