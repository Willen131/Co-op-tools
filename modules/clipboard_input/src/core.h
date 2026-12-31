// Purpose: private storage, typed requests and ordered paste state
// Entry: Store, Object, Queue
// Layer: L4
// Thread: one connection per UI or worker thread
// Ownership: each Store owns one SQLite connection
// License: GPL-3.0
#pragma once
#include "matcher.h"
#include <coop/PluginSdk.h>
#include <windows.h>
#include <winsqlite/winsqlite3.h>
#include <deque>
#include <filesystem>
#include <map>
#include <stdexcept>

namespace coop::clipboard_input {
using Id = std::int64_t;
inline void require(bool ok) { if (!ok) throw std::invalid_argument("invalid clipboard request"); }
inline void check(bool ok) { if (!ok) throw std::runtime_error("clipboard operation failed"); }
constexpr size_t maxPayload = 1u << 20;
constexpr size_t maxBlob = 32u << 20;
struct Clip {
    std::string kind, preview, bytes;
    std::string html{}, rtf{};
    // Counted during native double-NUL validation, including entries beyond the preview window.
    uint32_t validatedFileCount{};
};
struct Object {
    struct Value { std::string type, data; };
    std::map<std::string, Value, std::less<>> values;
    Object(sqlite3*, std::string_view);
    std::string field(std::string_view key, size_t max, bool required = true, std::string_view type = "text") const;
    Id number(std::string_view key, Id fallback = -1) const;
    bool flag(std::string_view key, bool fallback) const;
};
struct Queue {
    std::deque<Id> ids, consumed;
    bool loop{};
    size_t total() const { return ids.size() + consumed.size(); }
    void forget(const std::vector<Id>& sortedIds) {
        const auto removed = [&](Id id) {
            return std::binary_search(sortedIds.begin(), sortedIds.end(), id);
        };
        std::erase_if(ids, removed);
        std::erase_if(consumed, removed);
        if (loop && ids.empty()) ids.swap(consumed);
        if (!total()) loop = false;
    }
    bool skip() {
        if (ids.empty()) return false;
        consumed.push_back(ids.front());
        ids.pop_front();
        if (loop && ids.empty()) ids.swap(consumed);
        return true;
    }
    bool back() {
        if (loop && consumed.empty()) ids.swap(consumed);
        if (consumed.empty()) return false;
        ids.push_front(consumed.back());
        consumed.pop_back();
        return true;
    }
    template<class Paste> Status next(Paste paste) {
        while (!ids.empty()) {
            try {
                const auto result = paste(ids.front());
                if (result == Status::Ok) skip();
                return result;
            } catch (const std::invalid_argument&) {
                // Evicted by retention cap; discard stale head and advance to the next item.
                ids.pop_front();
                if (loop && ids.empty()) ids.swap(consumed);
            }
        }
        return Status::InvalidArgument;
    }
};
struct Page {
    Id limit, cursor;
    std::string query, filter;
    explicit Page(const Object&);
    std::string render(sqlite3*, const Queue&) const;
    std::string read(const std::string& file, const Queue&, HANDLE cancel) const;
};
struct Detail {
    Id id;
    std::string variant;
    explicit Detail(const Object&);
    std::string read(const std::string& file, HANDLE cancel) const;
};
struct Store {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> handle{nullptr, sqlite3_close};
    explicit Store(const std::filesystem::path&);
    sqlite3* db() const { return handle.get(); }
    void exec(const char*) const;
    void reclaim(int maxPages = 64, bool checkpoint = false) noexcept;
    Id add(const Clip&);
    void record(Clip&, bool canDecode);
    Clip get(Id) const;
    void update(std::string_view, const Object&);
    std::vector<Id> remove(const Object&);
    void clear(const Object&);
    std::vector<Id> missing(const Queue&) const;
    std::string page(const Object&, const Queue&) const;
    Queue queue(const Object&) const;
    std::string rules() const;
    std::vector<std::wstring> macroList() const;
    std::string savePayload(const TextExpanderRule&) const;
    std::vector<TextExpanderRule> load() const;
    void editRule(std::string_view, const Object&);
    void recordHit(std::string_view id);
    std::string preview(const Object&) const;
};
std::filesystem::path dataPath();
ExpandedOutput expand(std::wstring_view pattern, std::wstring_view sample, bool preview);
}
