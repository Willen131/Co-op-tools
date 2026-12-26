// Purpose: Private query and cancellation state
// Entry: Engine
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#pragma once
#include <coop/foundation.h>
#include <coop/PluginSdk.h>
#include <filesystem>
#include <thread>
#include <vector>
#include <mutex>
#include <optional>
#include <tuple>
#include <condition_variable>
#include <stop_token>
namespace coop::search_omni {
namespace fs = std::filesystem;
using foundation::UniqueHandle;
using Str = std::wstring;
using View = std::wstring_view;
using namespace std::literals;
struct SearchCancellation {
    static_assert(std::atomic_uint64_t::is_always_lock_free);
    std::atomic_uint64_t generation{};
    mutable std::mutex waitLock;
    mutable std::stop_source wake{std::nostopstate};
    struct Token {
        const SearchCancellation* owner{};
        uint64_t id{};
        bool cancelled() const noexcept {
            return owner && id!=owner->generation.load(std::memory_order_acquire);
        }
        // Only cold-index waiters need a stop state. Recheck cancelled() in
        // the wait predicate to cover a generation change before registration.
        std::stop_token interrupt() const {
            if(!owner) return {};
            std::lock_guard guard(owner->waitLock);
            if(cancelled()) return {};
            if(!owner->wake.stop_possible()) owner->wake=std::stop_source{};
            return owner->wake.get_token();
        }
    };
    Token next() noexcept {
        std::stop_source previous{std::nostopstate};
        uint64_t id{};
        {
            std::lock_guard guard(waitLock);
            id=++generation;
            previous.swap(wake);
        }
        previous.request_stop();
        return {this,id};
    }
};
using Token = SearchCancellation::Token;
struct Hit {
    Str path,name,kind,snippet,icon;
    unsigned line{},matchOffset{},matchLen{};
    bool validate{};
    int rank{};
    Hit(Str p,Str n,Str k): path(std::move(p)),name(std::move(n)),kind(std::move(k)) {}
};
inline bool earlier(const Hit& a,const Hit& b) noexcept {
    return std::tie(a.rank,a.name,a.path,a.kind)<std::tie(b.rank,b.name,b.path,b.kind);
}
struct Request {
    Str op, query, root, reply;
    size_t limit=50;
    bool external=false;
    std::optional<Hit> cursor;
};
using Results=std::vector<Hit>;
Str lower(View);
bool safe(View);
Str extended(View);
// Process-local policy. nullopt means production, an empty path denies all disk roots.
const std::optional<Str>& fixtureRoot();
bool fixtureAllows(View extendedPath);
Str wide(std::string_view);
std::string utf8(View);
Request parse(std::string_view,ToolId);
bool accessible(const Str&,bool browser=false);
bool readableResult(const Str&,bool directory);
UniqueHandle checkedFile(const Str&,bool browser=false);
bool scan(Hit&,const std::vector<Str>&,bool,Token);
enum class CommandScope { Catalog, Available };
void launch(const Request&,Results&,Token,CommandScope scope=CommandScope::Catalog);
void bookmarks(const fs::path&,View,Results&,size_t,Token,bool,const Hit* after=nullptr);
class Volumes;
class UserIndex;
class SearchExpression;
struct IndexPrefilter {
    uint64_t fixedKeys{};
    uint32_t mftMask{};
    View rankedTerm{};
    Str fastAsciiNeedle;
    Str fastHanNeedle;
    wchar_t requiredDrive{};
    bool filesOnly{};
    bool dirsOnly{};
    const SearchExpression* dirExpr{};
};
struct Engine {
    struct ValidatePool;
    std::shared_ptr<Volumes> volumes;
    std::shared_ptr<UserIndex> users;
    std::shared_ptr<ValidatePool> validator;
    Engine();
    std::string run(const Request&,Token);
private:
    friend struct MemoryFixture;
    std::string execute(const Request&,Token,std::vector<Str>(*)(const Request&),bool(*)(const Str&,bool));
};
struct Broker {
    UniqueHandle stop,pipe;
    SearchCancellation cancel;
    std::weak_ptr<UserIndex> users;
    std::jthread worker;
    bool start(std::shared_ptr<Engine>,View endpoint=L"Search.v1");
    ~Broker();
};
void publish(HANDLE,const Str&,std::string);
}
