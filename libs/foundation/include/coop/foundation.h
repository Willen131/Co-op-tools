// Purpose: Core storage, results and Windows diagnostics
// Layer: L0
// Thread: Caller confined except queues and diagnostics
// Ownership: RAII, pooled views expire on destruction
// Entry: coop::foundation
// Failure: Propagate errors without dependencies on higher layers

#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>

namespace coop::foundation {
using Microsoft::WRL::ComPtr;
using ErrorCode = DWORD;

template<class T, class E = ErrorCode>
class [[nodiscard]] Result {
    std::variant<T,E> data_;
    template<std::size_t I, class U>
    Result(std::in_place_index_t<I> index, U&& x) : data_(index, std::forward<U>(x)) {}
public:
    static Result ok(T value) { return {std::in_place_index<0>, std::move(value)}; }
    static Result fail(E e) { return {std::in_place_index<1>, std::move(e)}; }
    explicit operator bool() const noexcept { return data_.index() == 0; }
    T& value() & { return std::get<0>(data_); }
    const T& value() const & { return std::get<0>(data_); }
    T&& value() && { return std::get<0>(std::move(data_)); }
    const E& error() const { return std::get<1>(data_); }
};

class UniqueHandle {
    HANDLE h_{};
public:
    explicit UniqueHandle(HANDLE h = nullptr) noexcept : h_(h) {}
    ~UniqueHandle() { reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& src) noexcept : h_(src.release()) {}
    UniqueHandle& operator=(UniqueHandle&& src) noexcept {
        if (this != &src) reset(src.release());
        return *this;
    }
    HANDLE get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ && h_ != INVALID_HANDLE_VALUE; }
    HANDLE release() noexcept { return std::exchange(h_, nullptr); }
    void reset(HANDLE next = nullptr) noexcept {
        if (h_ != next && *this) CloseHandle(h_);
        h_ = next;
    }
};

using Arena = std::pmr::monotonic_buffer_resource;
template<std::size_t N>
class ScratchBuffer {
    alignas(std::max_align_t) std::array<std::byte,N> bytes_{};
    Arena arena_{bytes_.data(), N, std::pmr::null_memory_resource()};
public:
    Arena& arena() noexcept { return arena_; }
    void reset() noexcept {
        // MSVC release() can leave the initial block's cursor advanced.
        std::destroy_at(&arena_);
        std::construct_at(&arena_,bytes_.data(),N,std::pmr::null_memory_resource());
    }
};

struct GenerationalHandle {
    std::uint32_t index{}, generation{};
    bool operator==(const GenerationalHandle&) const = default;
    explicit operator bool() const noexcept { return generation != 0; }
    void invalidate() noexcept { if (!++generation) ++generation; }
};

class StringPool {
    Arena arena_;
    std::pmr::unordered_set<std::string_view> keys_{&arena_};
public:
    std::string_view intern(std::string_view key) {
        if (auto it = keys_.find(key); it != keys_.end()) return *it;
        auto* data = static_cast<char*>(arena_.allocate(key.size()+1, 1));
        key.copy(data, key.size());
        data[key.size()] = 0;
        return *keys_.emplace(data, key.size()).first;
    }
    std::size_t size() const noexcept { return keys_.size(); }
};

template<class T, std::size_t N>
class SpscQueue {
    static_assert(N >= 2 && (N & (N-1)) == 0);
    static_assert(std::atomic_size_t::is_always_lock_free && std::is_trivially_copyable_v<T>);
    std::array<T,N> slots_{};
    std::atomic_size_t write_{};
    [[maybe_unused]] std::byte separation_[64]{};
    std::atomic_size_t read_{};
public:
    bool try_push(const T& x) noexcept {
        const auto pos = write_.load(std::memory_order_relaxed);
        if (pos-read_.load(std::memory_order_acquire) == N) return false;
        slots_[pos & (N-1)] = x;
        write_.store(pos+1, std::memory_order_release);
        return true;
    }
    bool try_pop(T& x) noexcept {
        const auto pos = read_.load(std::memory_order_relaxed);
        if (pos == write_.load(std::memory_order_acquire)) return false;
        x = slots_[pos & (N-1)];
        read_.store(pos+1, std::memory_order_release);
        return true;
    }
};

// Bounded MPMC ring. Sequence numbers publish slots in FIFO order.
// A suspended reserver can cause a transient false return. Callers never wait on it.
template<class T, std::size_t N>
class MpmcQueue {
    static_assert(N >= 2 && (N & (N-1)) == 0);
    static_assert(std::atomic_size_t::is_always_lock_free && std::is_trivially_copyable_v<T>);
    struct Slot { std::atomic_size_t seq{}; T data{}; };
    std::array<Slot,N> slots_{};
    std::atomic_size_t write_{};
    [[maybe_unused]] std::byte separation_[64]{};
    std::atomic_size_t read_{};
    Slot* reserve(std::atomic_size_t& cursor, std::size_t& pos, std::size_t step) noexcept {
        pos = cursor.load(std::memory_order_relaxed);
        for (;;) {
            Slot& s = slots_[pos & (N-1)];
            const auto delta = static_cast<std::intptr_t>(s.seq.load(std::memory_order_acquire)-(pos+step));
            if (delta < 0) return nullptr;
            if (delta > 0) pos = cursor.load(std::memory_order_relaxed);
            else if (cursor.compare_exchange_weak(pos,pos+1,std::memory_order_relaxed)) return &s;
        }
    }
public:
    MpmcQueue() noexcept {
        for (std::size_t i=0; i<N; ++i) slots_[i].seq.store(i, std::memory_order_relaxed);
    }
    bool try_push(const T& x) noexcept {
        std::size_t pos;
        auto* s = reserve(write_,pos,0);
        if (!s) return false;
        s->data = x;
        s->seq.store(pos+1,std::memory_order_release);
        return true;
    }
    bool try_pop(T& x) noexcept {
        std::size_t pos;
        auto* s = reserve(read_,pos,1);
        if (!s) return false;
        x = s->data;
        s->seq.store(pos+N,std::memory_order_release);
        return true;
    }
};

inline int dip_to_px(int dip, UINT dpi) noexcept { return MulDiv(dip, static_cast<int>(dpi), 96); }
inline RECT scale_rect(RECT r, UINT dpi) noexcept {
    return {dip_to_px(r.left,dpi), dip_to_px(r.top,dpi), dip_to_px(r.right,dpi), dip_to_px(r.bottom,dpi)};
}
Result<std::wstring> long_path(std::wstring_view path);
struct Watermarks {
    DWORD handles{}, gdi{}, user{};
    SIZE_T working_set{}, peak_working_set{}, private_bytes{}, peak_commit{};
};
Result<Watermarks> probe() noexcept;

// Supply an existing, trusted local directory. Install once at process startup.
// Dump and stack names include PID, thread and timestamp. No upload.
// On stack overflow or heap corruption, return the exception code without
// attempting an in-process dump. The unhandled filter still chains as usual.
class CrashCapture {
public:
    static Result<bool> install(std::wstring_view directory);
    static DWORD capture(EXCEPTION_POINTERS* exception = nullptr) noexcept;
};

// Serialize OpenClipboard..CloseClipboard across UI and worker threads in-process.
inline std::recursive_mutex& process_clipboard_mutex() noexcept {
    static std::recursive_mutex mutex;
    return mutex;
}
}
