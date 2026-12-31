#pragma once
// Purpose: Bounded LRU image/thumbnail cache and 2-worker decode pool.
// Entry: ViewerDecodePool.
// Layer: L5 ui_host
// Thread: UI posts jobs; worker pool decodes and posts WM_APP messages back.
// Ownership: owns std::thread pool and shared_ptr<DecodedImage> cache entries.
// License: GPL-3.0

#include <windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include "viewer_types.h"

namespace coop::viewer {

struct DecodeResultMsg {
    uint64_t generation = 0;
    size_t index = 0;
    std::wstring path;
    std::shared_ptr<DecodedImage> image;
};

struct ThumbResultMsg {
    size_t index = 0;
    std::wstring path;
    std::shared_ptr<ThumbnailBitmap> thumb;
};

struct SiblingScanResultMsg {
    uint64_t scanGen = 0;
    std::wstring targetPath;
    std::vector<std::wstring> siblings;
    size_t index = 0;
};

class ViewerDecodePool {
public:
    explicit ViewerDecodePool(HWND notifyHwnd = nullptr) noexcept;
    ~ViewerDecodePool();
    ViewerDecodePool(const ViewerDecodePool&) = delete;
    ViewerDecodePool& operator=(const ViewerDecodePool&) = delete;

    [[nodiscard]] bool start() noexcept;
    void set_notify_hwnd(HWND hwnd) noexcept;
    void stop() noexcept;

    [[nodiscard]] std::shared_ptr<DecodedImage> get_cached(const std::wstring& path);
    [[nodiscard]] std::shared_ptr<ThumbnailBitmap> get_cached_thumb(const std::wstring& path);
    void put_cached(const std::wstring& path, std::shared_ptr<DecodedImage> img, bool isPreload);
    void put_cached_thumb(const std::wstring& path, std::shared_ptr<ThumbnailBitmap> thumb);

    [[nodiscard]] uint64_t begin_navigation() noexcept;
    void request_image(size_t index, std::wstring path, bool highPriority, bool allowShellFallback);
    void request_thumb(size_t index, std::wstring path);
    void request_sibling_scan(uint64_t scanGen, std::wstring targetPath) noexcept;

    [[nodiscard]] bool pop_image_result(DecodeResultMsg& out);
    [[nodiscard]] bool pop_thumb_result(ThumbResultMsg& out);
    [[nodiscard]] bool pop_sibling_scan_result(SiblingScanResultMsg& out) noexcept;
    [[nodiscard]] size_t image_cache_bytes() const noexcept;
    [[nodiscard]] size_t image_cache_count() const noexcept;
    [[nodiscard]] size_t thumb_cache_count() const noexcept;

private:
    enum class JobKind : uint8_t { Image = 0, Thumb = 1, SiblingScan = 2 };
    struct Job {
        JobKind kind = JobKind::Image;
        bool highPriority = false;
        bool allowShell = false;
        uint64_t generation = 0;
        size_t index = 0;
        std::wstring path;
    };
    static void enable_worker_eco_qos() noexcept {
        if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
            using SetThreadInfoFn = BOOL(WINAPI*)(HANDLE, THREAD_INFORMATION_CLASS, LPVOID, DWORD);
            if (auto setInfo = reinterpret_cast<SetThreadInfoFn>(
                    GetProcAddress(k32, "SetThreadInformation"))) {
                THREAD_POWER_THROTTLING_STATE state{};
                state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
                state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
                state.StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
                (void)setInfo(GetCurrentThread(), ThreadPowerThrottling,
                              &state, static_cast<DWORD>(sizeof(state)));
            }
        }
    }
    struct EcoWorkerThread {
        std::thread thread;
        template <class Fn>
            requires (!std::is_same_v<std::remove_cvref_t<Fn>, EcoWorkerThread>)
        explicit EcoWorkerThread(Fn&& fn)
            : thread([f = std::forward<Fn>(fn)]() mutable {
                  enable_worker_eco_qos();
                  f();
              }) {}
        EcoWorkerThread(const EcoWorkerThread&) = delete;
        EcoWorkerThread& operator=(const EcoWorkerThread&) = delete;
        EcoWorkerThread(EcoWorkerThread&&) noexcept = default;
        EcoWorkerThread& operator=(EcoWorkerThread&&) noexcept = default;
        [[nodiscard]] bool joinable() const noexcept { return thread.joinable(); }
        void join() { thread.join(); }
    };
    void worker_loop() noexcept;

    std::atomic<HWND> hwnd_{nullptr};
    std::atomic<uint64_t> generation_{0};
    std::atomic<uint64_t> siblingGen_{0};
    mutable std::mutex mtx_;
    std::condition_variable cv_;
    bool stopping_ = false;
    std::deque<Job> highQueue_;
    std::deque<Job> lowQueue_;
    std::vector<EcoWorkerThread> workers_;

    std::deque<DecodeResultMsg> imgResults_;
    std::deque<ThumbResultMsg> thumbResults_;
    std::deque<SiblingScanResultMsg> siblingResults_;

    struct ImgEntry { std::wstring path; std::shared_ptr<DecodedImage> img; size_t bytes; };
    std::list<ImgEntry> imgLru_;
    std::unordered_map<std::wstring, std::list<ImgEntry>::iterator> imgMap_;
    size_t imgBytes_ = 0;

    struct ThumbEntry { std::wstring path; std::shared_ptr<ThumbnailBitmap> thumb; };
    std::list<ThumbEntry> thumbLru_;
    std::unordered_map<std::wstring, std::list<ThumbEntry>::iterator> thumbMap_;
};

class DeadlineWaker {
public:
    using Clock = std::chrono::steady_clock;
    explicit DeadlineWaker(HWND hwnd = nullptr) noexcept;
    ~DeadlineWaker();
    [[nodiscard]] bool start() noexcept;
    void set_hwnd(HWND hwnd) noexcept;
    void schedule(Clock::time_point when) noexcept;
    void clear() noexcept;
    void stop() noexcept;

private:
    void run() noexcept;
    std::mutex mtx_;
    std::condition_variable cv_;
    HWND hwnd_ = nullptr;
    bool stopping_ = false;
    bool hasDeadline_ = false;
    Clock::time_point deadline_{};
    std::thread worker_;
};

} // namespace coop::viewer
