// Purpose: User-mode index with priority pre-indexing and change invalidation
// Entry: UserIndex::visit, UserIndex::startPreindex
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#pragma once
#include "mft.h"
#include <atomic>
#include <functional>
#include <unordered_map>
namespace coop::search_omni {
struct RootSpec {
    Str path;
    bool shallow=false;
    bool appsOnly=false;
    bool priority=false;
    bool volume=false;
};
struct PreindexMetrics {
    bool started=false;
    bool priorityReady=false;
    bool fullReady=false;
    size_t cachedRoots=0;
    size_t cachedEntries=0;
    size_t cachedBytes=0;
    uint64_t warmMs=0;
    uint64_t fullMs=0;
    size_t volumes=0;
    bool restored=false;
};
// Never use the elevated process token to build or query a shared user cache.
class UserContext {
    bool active{};
public:
    bool enter();
    ~UserContext(){if(active && !RevertToSelf()) std::terminate();}
};
class FixedIndex;
bool isPathSoftware(View name,bool directory) noexcept;
std::shared_ptr<const Results> installedApps(Token);
Str systemIcon(const Hit&);
std::vector<RootSpec> normalizeRoots(std::vector<RootSpec> raw);
std::vector<RootSpec> resolvePathRoots(bool external);
std::vector<RootSpec> resolveDefaultRoots(bool external,bool includePath);
class UserIndex {
    friend struct PreindexFixture;
    struct Snapshot {
        HANDLE changed=INVALID_HANDLE_VALUE;
        struct Entry { uint32_t directory,leaf,mask; DWORD attributes; };
        StringPool names;
        std::vector<Entry> entries;
        size_t bytes{};
        bool shallow=false;
        bool appsOnly=false;
        bool priority=false;
        std::atomic_bool dirty{};
        ~Snapshot(){if(changed!=INVALID_HANDLE_VALUE) FindCloseChangeNotification(changed);}
        bool stale() const noexcept {
            return dirty.load(std::memory_order_acquire) || changed==INVALID_HANDLE_VALUE ||
                   WaitForSingleObject(changed,0)!=WAIT_TIMEOUT;
        }
        bool matches(const RootSpec& spec) const noexcept {
            return shallow==spec.shallow && appsOnly==spec.appsOnly;
        }
    };
    struct Cached {
        std::shared_ptr<Snapshot> snapshot;
        uint64_t order{};
    };
    mutable std::mutex lifecycle;
    UniqueHandle stopEvent;
    std::jthread preindexer;
    std::shared_ptr<FixedIndex> fixed;
    bool defaultsMode_{};
    bool start(std::vector<RootSpec>,bool defaults,bool automatic=false);
    bool startLocked(std::vector<RootSpec>,bool defaults,bool automatic=false);
    bool launchPreindex(std::function<bool(std::stop_token)> work);
    void stopLocked() noexcept;
    std::atomic_uint32_t excludedDriveMask_{};
    std::atomic_uint32_t activeFixedDriveMask_{};
    std::atomic_uint32_t priorityDriveMask_{};
    std::atomic_bool rootsResolved_{};
    std::atomic_bool startedFlag{};
    std::atomic_bool manualStop{};
    std::atomic_bool priorityReadyFlag{};
    std::atomic_bool fullReadyFlag{};
    std::atomic<uint64_t> warmMsValue{};
    std::atomic<uint64_t> fullMsValue{};
    std::condition_variable_any indexAvailable;
    void finishPreindex() noexcept;
    mutable std::mutex lock;
    std::unordered_map<Str,Cached> cache;
    std::vector<Str> knownRoots;
    size_t totalBytes{};
    uint64_t accessSeq{};
    static Str cacheKey(View path);
    void storeSnapshot(const Str& key,std::shared_ptr<Snapshot> snapshot);
    std::shared_ptr<Snapshot> lookupFresh(const Str& key,const RootSpec& spec);
    bool scanRoot(const RootSpec& spec,Token token,const std::stop_token* stop,
                  const Visitor* accept,View simple,bool* complete,bool cacheResult);
public:
    static constexpr size_t maxRoots=MAXIMUM_WAIT_OBJECTS-1;
    static constexpr size_t maxRootBytes=16*1024*1024;
    static constexpr size_t maxTotalBytes=32*1024*1024;
    ~UserIndex();
    void trim();
    bool startPreindex(std::vector<RootSpec> roots);
    bool startDefaultPreindex();
    void setExcludedDriveMask(uint32_t mask) noexcept;
    void syncExcludedDriveMask(uint32_t mask);
    bool isStarted() const noexcept {return startedFlag.load(std::memory_order_acquire);}
    bool rootsResolved() const noexcept {return rootsResolved_.load(std::memory_order_acquire);}
    bool hasFixedDrives() const noexcept {return activeFixedDriveMask_.load(std::memory_order_acquire)!=0;}
    uint32_t priorityDriveMask() const noexcept {return priorityDriveMask_.load(std::memory_order_acquire);}
    bool visitFiles(Token,const Visitor&,View simple,const std::function<bool()>& missing={});
    bool visitFiles(Token,const DirVisitor&,const IndexPrefilter&,const std::function<bool()>& missing={},
                    const PageBound* page=nullptr,uint32_t skipDriveMask=0);
    void stopPreindex(bool pause=false) noexcept;
    bool paused() const noexcept {return manualStop.load(std::memory_order_acquire);}
    bool isPreindexRunning() const noexcept;
    PreindexMetrics metrics() const;
    size_t refreshStale(const std::vector<RootSpec>& roots,Token token);
    bool visit(const RootSpec& spec,Token token,const Visitor& accept,View simple={},bool* complete=nullptr);
    bool visit(const Str& dir,Token token,const Visitor& accept,View simple={},bool* complete=nullptr);
    bool visitLive(const Str&,Token,const Visitor&,View,bool*);
};
}
