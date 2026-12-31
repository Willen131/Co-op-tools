// Purpose: Implements bounded LRU caches and zero-busy-wait decode pool.
// Entry: ViewerDecodePool methods.
// Layer: L5 ui_host
// Thread: mutex-protected cache & queues; PostMessageW notifies UI thread.
// Ownership: stops and joins all worker threads cleanly in destructor.
// License: GPL-3.0

#include "viewer_cache.h"
#include "decoder_dispatch.h"
#include "decoder_wic.h"
#include "viewer_constants.h"
#include "viewer_folder.h"

namespace coop::viewer {

ViewerDecodePool::ViewerDecodePool(HWND notifyHwnd) noexcept : hwnd_(notifyHwnd) {
    (void)start();
}

bool ViewerDecodePool::start() noexcept {
    try {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!workers_.empty()) return true;
        stopping_ = false;
        workers_.reserve(kWorkerThreadCount);
        for (size_t i = 0; i < kWorkerThreadCount; ++i) {
            workers_.emplace_back([this]() { worker_loop(); });
        }
        return true;
    } catch (...) {
        stop();
        return false;
    }
}

ViewerDecodePool::~ViewerDecodePool() { stop(); }

void ViewerDecodePool::set_notify_hwnd(HWND hwnd) noexcept { hwnd_.store(hwnd, std::memory_order_release); }

void ViewerDecodePool::stop() noexcept {
    std::vector<EcoWorkerThread> toJoin;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (stopping_ && workers_.empty()) return;
        stopping_ = true;
        highQueue_.clear();
        lowQueue_.clear();
        toJoin.swap(workers_);
    }
    cv_.notify_all();
    for (auto& t : toJoin) {
        if (t.joinable()) t.join();
    }
}

std::shared_ptr<DecodedImage> ViewerDecodePool::get_cached(const std::wstring& path) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = imgMap_.find(path);
    if (it == imgMap_.end()) return nullptr;
    imgLru_.splice(imgLru_.begin(), imgLru_, it->second);
    return it->second->img;
}

std::shared_ptr<ThumbnailBitmap> ViewerDecodePool::get_cached_thumb(const std::wstring& path) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = thumbMap_.find(path);
    if (it == thumbMap_.end()) return nullptr;
    thumbLru_.splice(thumbLru_.begin(), thumbLru_, it->second);
    return it->second->thumb;
}

void ViewerDecodePool::put_cached(const std::wstring& path, std::shared_ptr<DecodedImage> img, bool isPreload) {
    if (!img || !img->ok()) return;
    const size_t bytes = img->memoryBytes();
    if (isPreload && bytes > kMaxPreloadSingleBytes) return;
    std::lock_guard<std::mutex> lk(mtx_);
    if (bytes > kMaxDecodeCacheBytes) {
        if (!isPreload) {
            imgLru_.clear();
            imgMap_.clear();
            imgBytes_ = 0;
        }
        return;
    }
    if (auto it = imgMap_.find(path); it != imgMap_.end()) {
        imgBytes_ -= it->second->bytes;
        imgLru_.erase(it->second);
        imgMap_.erase(it);
    }
    while (!imgLru_.empty() && (imgLru_.size() >= kMaxDecodeCacheEntries ||
                               (imgBytes_ + bytes > kMaxDecodeCacheBytes && imgLru_.size() > 0))) {
        imgBytes_ -= imgLru_.back().bytes;
        imgMap_.erase(imgLru_.back().path);
        imgLru_.pop_back();
    }
    imgLru_.push_front(ImgEntry{path, std::move(img), bytes});
    imgMap_[path] = imgLru_.begin();
    imgBytes_ += bytes;
}

void ViewerDecodePool::put_cached_thumb(const std::wstring& path, std::shared_ptr<ThumbnailBitmap> thumb) {
    if (!thumb || thumb->bgraPremul.empty()) return;
    std::lock_guard<std::mutex> lk(mtx_);
    if (auto it = thumbMap_.find(path); it != thumbMap_.end()) {
        thumbLru_.erase(it->second);
        thumbMap_.erase(it);
    }
    while (thumbLru_.size() >= kMaxThumbCacheEntries) {
        thumbMap_.erase(thumbLru_.back().path);
        thumbLru_.pop_back();
    }
    thumbLru_.push_front(ThumbEntry{path, std::move(thumb)});
    thumbMap_[path] = thumbLru_.begin();
}

uint64_t ViewerDecodePool::begin_navigation() noexcept {
    const uint64_t gen = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
    try {
        std::lock_guard<std::mutex> lk(mtx_);
        highQueue_.clear();
        std::erase_if(lowQueue_, [](const Job& j) { return j.kind == JobKind::Image; });
        std::erase_if(imgResults_, [gen](const DecodeResultMsg& r) { return r.generation != gen; });
    } catch (...) {}
    return gen;
}

void ViewerDecodePool::request_image(size_t index, std::wstring path, bool highPriority, bool allowShellFallback) {
    const auto gen = generation_.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (stopping_ || workers_.empty()) return;
        auto& q = highPriority ? highQueue_ : lowQueue_;
        for (const auto& existing : q) {
            if (existing.kind == JobKind::Image && existing.generation == gen && existing.path == path) return;
        }
        Job j{JobKind::Image, highPriority, allowShellFallback, gen, index, std::move(path)};
        if (highPriority) highQueue_.push_front(std::move(j));
        else lowQueue_.push_back(std::move(j));
    }
    cv_.notify_one();
}

void ViewerDecodePool::request_thumb(size_t index, std::wstring path) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (stopping_ || workers_.empty() || lowQueue_.size() > 64u) return;
        for (const auto& existing : lowQueue_) {
            if (existing.kind == JobKind::Thumb && existing.path == path) return;
        }
        lowQueue_.push_back(Job{JobKind::Thumb, false, false, 0, index, std::move(path)});
    }
    cv_.notify_one();
}

void ViewerDecodePool::request_sibling_scan(uint64_t scanGen, std::wstring targetPath) noexcept {
    siblingGen_.store(scanGen, std::memory_order_release);
    try {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (stopping_ || workers_.empty()) return;
            std::erase_if(lowQueue_, [](const Job& j) { return j.kind == JobKind::SiblingScan; });
            std::erase_if(siblingResults_, [scanGen](const SiblingScanResultMsg& r) { return r.scanGen != scanGen; });
            lowQueue_.push_front(Job{JobKind::SiblingScan, false, false, scanGen, 0, std::move(targetPath)});
        }
        cv_.notify_one();
    } catch (...) {}
}

bool ViewerDecodePool::pop_image_result(DecodeResultMsg& out) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (imgResults_.empty()) return false;
    out = std::move(imgResults_.front());
    imgResults_.pop_front();
    return true;
}

bool ViewerDecodePool::pop_thumb_result(ThumbResultMsg& out) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (thumbResults_.empty()) return false;
    out = std::move(thumbResults_.front());
    thumbResults_.pop_front();
    return true;
}

bool ViewerDecodePool::pop_sibling_scan_result(SiblingScanResultMsg& out) noexcept {
    std::lock_guard<std::mutex> lk(mtx_);
    if (siblingResults_.empty()) return false;
    out = std::move(siblingResults_.front());
    siblingResults_.pop_front();
    return true;
}

size_t ViewerDecodePool::image_cache_bytes() const noexcept {
    std::lock_guard<std::mutex> lk(mtx_);
    return imgBytes_;
}

size_t ViewerDecodePool::image_cache_count() const noexcept {
    std::lock_guard<std::mutex> lk(mtx_);
    return imgLru_.size();
}

size_t ViewerDecodePool::thumb_cache_count() const noexcept {
    std::lock_guard<std::mutex> lk(mtx_);
    return thumbLru_.size();
}

void ViewerDecodePool::worker_loop() noexcept {
    ScopedComApartment comScope(COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    struct WorkerTlsGuard {
        ~WorkerTlsGuard() noexcept {
            release_thread_wic_factory();
            release_thread_svg_context();
        }
    } tlsGuard;
    std::shared_ptr<DecodedImage> oomFallback;
    try {
        oomFallback = std::make_shared<DecodedImage>();
        oomFallback->error = DecodeErrorCode::OutOfMemory;
    } catch (...) {}
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lk(mtx_);
            cv_.wait(lk, [this]() { return stopping_ || !highQueue_.empty() || !lowQueue_.empty(); });
            if (stopping_) return;
            if (!highQueue_.empty()) {
                job = std::move(highQueue_.front()); highQueue_.pop_front();
            } else {
                job = std::move(lowQueue_.front()); lowQueue_.pop_front();
            }
        }
        try {
            if (job.kind == JobKind::Thumb) {
                if (get_cached_thumb(job.path)) continue;
                auto tb = std::make_shared<ThumbnailBitmap>();
                if (decode_thumbnail(job.path, kThumbTargetSize, *tb)) {
                    try { put_cached_thumb(job.path, tb); } catch (...) {}
                    {
                        std::lock_guard<std::mutex> lk(mtx_);
                        thumbResults_.push_back(ThumbResultMsg{job.index, std::move(job.path), std::move(tb)});
                    }
                    if (HWND h = hwnd_.load(std::memory_order_acquire)) PostMessageW(h, kMsgThumbDone, 0, 0);
                }
                continue;
            }
            if (job.kind == JobKind::SiblingScan) {
                if (job.generation != siblingGen_.load(std::memory_order_acquire)) continue;
                auto [list, idx] = scan_sibling_images(job.path);
                if (job.generation != siblingGen_.load(std::memory_order_acquire)) continue;
                {
                    std::lock_guard<std::mutex> lk(mtx_);
                    siblingResults_.push_back(SiblingScanResultMsg{job.generation, std::move(job.path), std::move(list), idx});
                }
                if (HWND h = hwnd_.load(std::memory_order_acquire)) PostMessageW(h, kMsgSiblingsDone, 0, 0);
                continue;
            }
            if (job.generation != generation_.load(std::memory_order_acquire)) continue;
            auto img = std::make_shared<DecodedImage>(decode_image_file(job.path, job.allowShell));
            if (job.generation != generation_.load(std::memory_order_acquire)) continue;
            if (img->ok()) {
                try { put_cached(job.path, img, !job.highPriority); } catch (...) {}
            }
            if (!job.highPriority) continue;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                imgResults_.push_back(DecodeResultMsg{job.generation, job.index, std::move(job.path), std::move(img)});
            }
            if (HWND h = hwnd_.load(std::memory_order_acquire)) PostMessageW(h, kMsgDecodeDone, 0, 0);
        } catch (...) {
            if (job.kind == JobKind::Image && job.highPriority &&
                job.generation == generation_.load(std::memory_order_acquire)) {
                try {
                    std::lock_guard<std::mutex> lk(mtx_);
                    imgResults_.push_back(DecodeResultMsg{job.generation, job.index, std::move(job.path), oomFallback});
                } catch (...) {}
                if (HWND h = hwnd_.load(std::memory_order_acquire)) PostMessageW(h, kMsgDecodeDone, 0, 0);
            }
        }
    }
}

DeadlineWaker::DeadlineWaker(HWND hwnd) noexcept : hwnd_(hwnd) {
    (void)start();
}

DeadlineWaker::~DeadlineWaker() { stop(); }

bool DeadlineWaker::start() noexcept {
    try {
        std::lock_guard<std::mutex> lk(mtx_);
        if (worker_.joinable()) return true;
        stopping_ = false;
        worker_ = std::thread([this]() { run(); });
        return true;
    } catch (...) {
        stop();
        return false;
    }
}

void DeadlineWaker::set_hwnd(HWND hwnd) noexcept {
    std::lock_guard<std::mutex> lk(mtx_);
    hwnd_ = hwnd;
}

void DeadlineWaker::schedule(Clock::time_point when) noexcept {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (stopping_ || !worker_.joinable()) return;
        if (!hasDeadline_ || when < deadline_) {
            hasDeadline_ = true;
            deadline_ = when;
        }
    }
    cv_.notify_one();
}

void DeadlineWaker::clear() noexcept {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        hasDeadline_ = false;
    }
    cv_.notify_one();
}

void DeadlineWaker::stop() noexcept {
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (stopping_ && !worker_.joinable()) return;
        stopping_ = true;
        hasDeadline_ = false;
        toJoin = std::move(worker_);
    }
    cv_.notify_all();
    if (toJoin.joinable()) toJoin.join();
}

void DeadlineWaker::run() noexcept {
    std::unique_lock<std::mutex> lk(mtx_);
    for (;;) {
        if (stopping_) return;
        if (!hasDeadline_) {
            cv_.wait(lk, [this]() { return stopping_ || hasDeadline_; });
            continue;
        }
        const auto target = deadline_;
        if (cv_.wait_until(lk, target, [this, target]() { return stopping_ || !hasDeadline_ || deadline_ < target; })) {
            continue;
        }
        hasDeadline_ = false;
        HWND h = hwnd_;
        lk.unlock();
        if (h) PostMessageW(h, kMsgWake, 0, 0);
        lk.lock();
    }
}

} // namespace coop::viewer
