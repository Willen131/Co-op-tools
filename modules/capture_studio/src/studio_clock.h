// Purpose: Atomic playback clock, persistent coalesced preview worker, and D2D cache
// Entry: FrameClock, PreviewWorker, D2DResourceCache
// Layer: L4 capture_studio
// Thread: FrameClock/PreviewWorker synchronize UI and worker threads; D2DResourceCache is UI-thread affine
// Ownership: Owns waitable timer, single worker thread, and cached D2D/DWrite COM resources
// License: GPL-3.0
#pragma once
#include "media.h"
#include <coop/ui_d2d/Acrylic.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace coop::capture_studio {

inline constexpr UINT completed = WM_APP + 701;
inline constexpr UINT refresh = WM_APP + 702;
inline constexpr UINT appearance = WM_APP + 703;
inline constexpr UINT previewReady = WM_APP + 704;
inline constexpr UINT stagingReady = WM_APP + 705;
inline constexpr UINT thumbStripReady = WM_APP + 706;
inline constexpr UINT recoverOrphans = WM_APP + 708;

// Arm a single deadline. Only the UI re-arms it, so a stalled UI cannot
// accumulate frame messages. Cancel drains the callback before HWND reuse.
class FrameClock {
    HANDLE timer = nullptr;
    PTP_WAIT wait = nullptr;
    HWND window = nullptr;
    std::atomic<uint32_t> epoch{0};

    static void CALLBACK wake(PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) noexcept {
        auto& clock = *static_cast<FrameClock*>(context);
        PostMessageW(clock.window, refresh, clock.epoch.load(std::memory_order_acquire), 0);
    }

public:
    ~FrameClock() { close(); }

    void attach(HWND owner) noexcept {
        close();
        window = owner;
    }

    void open(HWND owner) {
        close();
        window = owner;
        timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        wait = CreateThreadpoolWait(wake, this, nullptr);
        if (!timer || !wait) {
            close();
            throw std::runtime_error("playback clock");
        }
    }

    void cancel() noexcept {
        if (!wait) return;
        SetThreadpoolWait(wait, nullptr, nullptr);
        WaitForThreadpoolWaitCallbacks(wait, TRUE);
        if (timer) CancelWaitableTimer(timer);
        epoch.fetch_add(1, std::memory_order_acq_rel);
    }

    void close() noexcept {
        cancel();
        if (wait) CloseThreadpoolWait(wait);
        if (timer) CloseHandle(timer);
        wait = nullptr;
        timer = nullptr;
        window = nullptr;
    }

    bool current(WPARAM id) const noexcept {
        return id == epoch.load(std::memory_order_acquire);
    }

    void arm(int64_t ms) {
        if (!timer || !wait) {
            if (!window) return;
            const HWND target = window;
            open(target);
        }
        LARGE_INTEGER due{};
        due.QuadPart = -10000 * std::max<int64_t>(1, ms);
        if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
            throw std::runtime_error("deadline");
        SetThreadpoolWait(wait, timer, nullptr);
    }
};

struct PreviewJob {
    uint64_t token = 0;
    Recording* clip = nullptr;
    Edit edit{};
    int playhead = 0;
    int outW = 0, outH = 0;
    bool playing = false;
    bool resetRenderer = false;
};

struct PreviewResult {
    uint64_t token = 0;
    Pixels pixels;
    int width = 0, height = 0;
    std::exception_ptr error;
};

struct ThumbStripJob {
    uint64_t token = 0;
    Recording* clip = nullptr;
    int tileCount = 14;
    int tileW = 64;
    int tileH = 42;
};

struct ThumbStripResult {
    uint64_t token = 0;
    Pixels pixels;
    int tileCount = 0;
    int tileW = 0;
    int tileH = 0;
    int srcFrameCount = 0;
};

class PreviewWorker {
    std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idleCv_;
    std::thread thread_;
    HWND notifyHwnd_ = nullptr;
    std::optional<PreviewJob> latest_;
    std::optional<PreviewResult> result_;
    std::optional<ThumbStripJob> pendingThumb_;
    std::optional<ThumbStripResult> thumbResult_;
    Renderer renderer_;
    Pixels scratch_;
    Pixels thumbTileScratch_;
    bool running_ = false;
    bool runningPreview_ = false;
    bool exiting_ = false;
    bool trimRequested_ = false;
    bool cancelThumb_ = false;

    void runThumbJob(const ThumbStripJob& thumbJob) noexcept {
        ThumbStripResult res{};
        res.token = thumbJob.token;
        bool preempted = false;
        bool aborted = false;
        const int totalFrames = thumbJob.clip ? thumbJob.clip->count() : 0;
        const int tiles = std::clamp(thumbJob.tileCount, 1, 24);
        const int tw = std::max(16, thumbJob.tileW & ~1);
        const int th = std::max(16, thumbJob.tileH & ~1);
        if (thumbJob.clip && totalFrames > 0 && tw <= INT_MAX / tiles) {
            const int atlasW = tiles * tw;
            try {
                if (size_t(atlasW) > res.pixels.max_size() / size_t(th)) aborted = true;
                else res.pixels.assign(size_t(atlasW) * size_t(th), 0xff121216u);
            } catch (...) {
                aborted = true;
            }
            res.tileCount = tiles;
            res.tileW = tw;
            res.tileH = th;
            res.srcFrameCount = totalFrames;
            for (int i = 0; !aborted && i < tiles; ++i) {
                {
                    std::lock_guard lock(mutex_);
                    if (exiting_ || cancelThumb_) { aborted = true; break; }
                    if (latest_.has_value() || trimRequested_) { preempted = true; break; }
                }
                const int srcIdx = std::clamp(
                    int(((int64_t(i) * 2 + 1) * int64_t(totalFrames)) / (int64_t(tiles) * 2)),
                    0, totalFrames - 1);
                try {
                    thumbJob.clip->decodeScaled(srcIdx, tw, th, thumbTileScratch_);
                    if (thumbTileScratch_.size() >= size_t(tw) * size_t(th)) {
                        for (int row = 0; row < th; ++row) {
                            const uint32_t* srcRow = thumbTileScratch_.data() + size_t(row) * size_t(tw);
                            uint32_t* dstRow = res.pixels.data() + size_t(row) * size_t(atlasW) + size_t(i * tw);
                            for (int col = 0; col < tw; ++col) dstRow[col] = 0xff000000u | srcRow[col];
                        }
                    }
                } catch (...) {
                    aborted = true;
                    break;
                }
            }
        } else {
            aborted = true;
        }
        HWND target = nullptr;
        bool shouldPost = false;
        {
            std::lock_guard lock(mutex_);
            target = notifyHwnd_;
            if (preempted && !exiting_ && !cancelThumb_ && !pendingThumb_.has_value()) {
                pendingThumb_ = thumbJob;
            } else if (!aborted && !preempted && !exiting_ && !cancelThumb_) {
                thumbResult_ = std::move(res);
                shouldPost = (target != nullptr);
            } else if ((aborted || cancelThumb_) && !exiting_) {
                shouldPost = (target != nullptr);
            }
            running_ = false;
            runningPreview_ = false;
        }
        idleCv_.notify_all();
        if (shouldPost) PostMessageW(target, thumbStripReady, static_cast<WPARAM>(thumbJob.token), 0);
    }

    void run() noexcept {
        for (;;) {
            PreviewJob job{};
            ThumbStripJob thumbJob{};
            bool doTrim = false;
            bool doThumb = false;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [&] {
                    return exiting_ || latest_.has_value() || trimRequested_ || pendingThumb_.has_value();
                });
                if (exiting_) return;
                if (latest_.has_value()) {
                    job = std::move(*latest_);
                    latest_.reset();
                    running_ = true;
                    runningPreview_ = true;
                } else if (trimRequested_) {
                    trimRequested_ = false;
                    running_ = true;
                    runningPreview_ = false;
                    doTrim = true;
                } else if (pendingThumb_.has_value()) {
                    thumbJob = std::move(*pendingThumb_);
                    pendingThumb_.reset();
                    cancelThumb_ = false;
                    running_ = true;
                    runningPreview_ = false;
                    doThumb = true;
                }
            }
            if (doThumb) {
                runThumbJob(thumbJob);
                continue;
            }
            if (doTrim) {
                renderer_.reset();
                Pixels{}.swap(scratch_);
                Pixels{}.swap(thumbTileScratch_);
                {
                    std::lock_guard lock(mutex_);
                    running_ = false;
                    runningPreview_ = false;
                }
                idleCv_.notify_all();
                continue;
            }
            PreviewResult res{};
            res.token = job.token;
            try {
                if (job.resetRenderer) renderer_.reset();
                if (job.clip && job.clip->count() > 0) {
                    const int targetW = job.outW >= 2 ? (job.outW & ~1) : 0;
                    const int targetH = job.outH >= 2 ? (job.outH & ~1) : 0;
                    renderer_.render(*job.clip, job.edit, job.playhead, scratch_, targetW, targetH);
                    auto [edW, edH] = job.edit.outputDimensions(job.clip->width, job.clip->height);
                    const int reqW = targetW >= 2 ? targetW : edW;
                    const int reqH = targetH >= 2 ? targetH : edH;
                    if (reqW > 0 && reqH > 0 && scratch_.size() == size_t(reqW) * size_t(reqH)) {
                        res.width = reqW;
                        res.height = reqH;
                    } else if (edW > 0 && edH > 0 && scratch_.size() == size_t(edW) * size_t(edH)) {
                        res.width = edW;
                        res.height = edH;
                    } else if (job.clip->width > 0 && job.clip->height > 0 &&
                               scratch_.size() == size_t(job.clip->width) * size_t(job.clip->height)) {
                        res.width = job.clip->width;
                        res.height = job.clip->height;
                    }
                    res.pixels.swap(scratch_);
                }
            } catch (...) {
                res.error = std::current_exception();
            }
            HWND target = nullptr;
            {
                std::lock_guard lock(mutex_);
                target = notifyHwnd_;
                if (!exiting_) {
                    if (result_) scratch_.swap(result_->pixels);
                    result_ = std::move(res);
                }
                running_ = false;
                runningPreview_ = false;
            }
            idleCv_.notify_all();
            if (target) PostMessageW(target, previewReady, static_cast<WPARAM>(job.token), 0);
        }
    }

public:
    PreviewWorker() = default;
    ~PreviewWorker() { shutdown(); }
    PreviewWorker(const PreviewWorker&) = delete;
    PreviewWorker& operator=(const PreviewWorker&) = delete;

    void setWindow(HWND hwnd) noexcept {
        std::lock_guard lock(mutex_);
        notifyHwnd_ = hwnd;
    }

    void enqueue(PreviewJob job) {
        {
            std::lock_guard lock(mutex_);
            if (!thread_.joinable()) {
                exiting_ = false;
                thread_ = std::thread(&PreviewWorker::run, this);
            }
            latest_ = std::move(job);
            trimRequested_ = false;
        }
        cv_.notify_one();
    }

    void enqueueThumbStrip(ThumbStripJob job) {
        {
            std::lock_guard lock(mutex_);
            if (!thread_.joinable()) {
                exiting_ = false;
                thread_ = std::thread(&PreviewWorker::run, this);
            }
            cancelThumb_ = false;
            pendingThumb_ = std::move(job);
            trimRequested_ = false;
        }
        cv_.notify_one();
    }

    void cancelThumbStrip() noexcept {
        {
            std::lock_guard lock(mutex_);
            cancelThumb_ = true;
            pendingThumb_.reset();
            thumbResult_.reset();
        }
        idleCv_.notify_all();
    }

    bool takeThumbResult(ThumbStripResult& out) noexcept {
        std::lock_guard lock(mutex_);
        if (!thumbResult_.has_value()) return false;
        out = std::move(*thumbResult_);
        thumbResult_.reset();
        return true;
    }

    bool cancelQueued() noexcept {
        bool busy = false;
        {
            std::lock_guard lock(mutex_);
            latest_.reset();
            pendingThumb_.reset();
            cancelThumb_ = true;
            busy = running_;
        }
        idleCv_.notify_all();
        return busy;
    }

    void quiesce() noexcept {
        std::unique_lock lock(mutex_);
        latest_.reset();
        pendingThumb_.reset();
        cancelThumb_ = true;
        idleCv_.wait(lock, [&] { return !running_ && !latest_.has_value() && !pendingThumb_.has_value(); });
    }

    void drainSync() noexcept {
        std::unique_lock lock(mutex_);
        idleCv_.wait(lock, [&] { return !running_ && !latest_.has_value(); });
    }

    bool takeResult(PreviewResult& out) noexcept {
        std::lock_guard lock(mutex_);
        if (!result_.has_value()) return false;
        out = std::move(*result_);
        result_.reset();
        return true;
    }

    bool isBusy() noexcept {
        std::lock_guard lock(mutex_);
        return running_ || latest_.has_value();
    }

    bool isPreviewBusy() noexcept {
        std::lock_guard lock(mutex_);
        return runningPreview_ || latest_.has_value();
    }

    bool hasResult() noexcept {
        std::lock_guard lock(mutex_);
        return result_.has_value();
    }

    void trimRenderer() noexcept {
        std::lock_guard lock(mutex_);
        if (!thread_.joinable()) {
            renderer_.reset();
            Pixels{}.swap(scratch_);
            Pixels{}.swap(thumbTileScratch_);
            return;
        }
        trimRequested_ = true;
        cv_.notify_one();
    }

    void shutdown() noexcept {
        {
            std::lock_guard lock(mutex_);
            latest_.reset();
            pendingThumb_.reset();
            cancelThumb_ = true;
            trimRequested_ = false;
            exiting_ = true;
            notifyHwnd_ = nullptr;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
        std::lock_guard lock(mutex_);
        running_ = false;
        runningPreview_ = false;
        exiting_ = false;
        result_.reset();
        thumbResult_.reset();
        renderer_.reset();
        Pixels{}.swap(scratch_);
        Pixels{}.swap(thumbTileScratch_);
    }
};

enum class StudioFontSet { Bar, Files, Editor };

struct D2DResourceCache {
    ID2D1RenderTarget* boundTarget = nullptr;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    std::wstring cachedUiFont;
    std::wstring cachedMonoFont;
    std::string cachedLang;
    Microsoft::WRL::ComPtr<IDWriteFontCollection> systemFonts;
    Microsoft::WRL::ComPtr<IDWriteTypography> tabularFigures;
    std::wstring resolvedUiFamily;
    std::wstring resolvedMonoFamily;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> barMeasureFont[2];
    Microsoft::WRL::ComPtr<IDWriteTextFormat> barDrawFont[2];
    std::wstring barFontLocale[2];
    Microsoft::WRL::ComPtr<IDWriteTextFormat> ui11_5;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> ui12;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> uiSemi12;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> ui13;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> mono11_5;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> mono12;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> mono12_5;

    void resetTarget() noexcept { boundTarget = nullptr; brush.Reset(); }

    void resetFonts() noexcept {
        cachedUiFont.clear(); cachedMonoFont.clear(); cachedLang.clear();
        resolvedUiFamily.clear(); resolvedMonoFamily.clear();
        systemFonts.Reset(); tabularFigures.Reset();
        for (int i = 0; i < 2; ++i) {
            barMeasureFont[i].Reset(); barDrawFont[i].Reset(); barFontLocale[i].clear();
        }
        ui11_5.Reset(); ui12.Reset(); uiSemi12.Reset(); ui13.Reset();
        mono11_5.Reset(); mono12.Reset(); mono12_5.Reset();
    }

    void resetAll() noexcept { resetTarget(); resetFonts(); }

    ID2D1SolidColorBrush* solidBrush(ID2D1RenderTarget* rt, D2D1_COLOR_F color) {
        if (!rt) return nullptr;
        if (boundTarget != rt || !brush) {
            brush.Reset();
            boundTarget = rt;
            if (FAILED(rt->CreateSolidColorBrush(color, &brush))) {
                boundTarget = nullptr;
                throw std::runtime_error("D2D brush");
            }
        } else {
            brush->SetColor(color);
        }
        brush->SetOpacity(1.0f);
        return brush.Get();
    }

    void syncFontKeys(const coop::ui_d2d::ThemeTokens& tokens, std::string_view lang = {}) {
        const auto uiFont = tokens.typography.uiFontFamily;
        const auto monoFont = tokens.typography.monoFontFamily;
        const std::string langKey = lang.empty()
            ? coop::ui_d2d::CurrentAppearance().language : std::string(lang);
        if (cachedUiFont != uiFont || cachedMonoFont != monoFont || cachedLang != langKey) {
            resetFonts();
            cachedUiFont = uiFont; cachedMonoFont = monoFont; cachedLang = langKey;
        }
    }

    HRESULT resolveFamily(IDWriteFactory* writer, std::wstring_view preferred, bool mono, std::wstring& out) {
        if (!out.empty()) return S_OK;
        if (!writer) return E_INVALIDARG;
        if (!systemFonts) {
            const HRESULT hr = writer->GetSystemFontCollection(&systemFonts);
            if (FAILED(hr)) return hr;
        }
        const std::wstring first(preferred);
        const wchar_t* const body[]{first.c_str(), L"Segoe UI Variable Display", L"Segoe UI Variable Text", L"Segoe UI", L"Microsoft YaHei UI"};
        const wchar_t* const monoList[]{first.c_str(), L"Cascadia Mono", L"Segoe UI Mono", L"Consolas"};
        const auto* families = mono ? monoList : body;
        const size_t count = mono ? std::size(monoList) : std::size(body);
        for (size_t i = 0; i < count; ++i) {
            UINT32 index{}; BOOL found{};
            if (SUCCEEDED(systemFonts->FindFamilyName(families[i], &index, &found)) && found) {
                out = families[i]; return S_OK;
            }
        }
        return DWRITE_E_NOFONT;
    }

    HRESULT createFormat(IDWriteFactory* writer, std::wstring_view preferred, float size, DWRITE_FONT_WEIGHT weight,
                         bool mono, const wchar_t* locale, Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
        auto& family = mono ? resolvedMonoFamily : resolvedUiFamily;
        HRESULT hr = resolveFamily(writer, preferred, mono, family);
        if (FAILED(hr)) return hr;
        Microsoft::WRL::ComPtr<IDWriteTextFormat> next;
        hr = writer->CreateTextFormat(family.c_str(), nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                      DWRITE_FONT_STRETCH_NORMAL, size, locale, &next);
        if (FAILED(hr)) return hr;
        if (std::wstring_view(locale) == L"ar-SA") {
            hr = next->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
            if (FAILED(hr)) return hr;
        }
        hr = next->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (FAILED(hr)) return hr;
        out = std::move(next);
        return S_OK;
    }

    void applyTabular(IDWriteFactory* writer, IDWriteTextLayout* layout, UINT32 length) noexcept {
        if (!writer || !layout || !length) return;
        if (!tabularFigures) {
            Microsoft::WRL::ComPtr<IDWriteTypography> next;
            if (SUCCEEDED(writer->CreateTypography(&next)) &&
                SUCCEEDED(next->AddFontFeature({DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1u}))) {
                tabularFigures = std::move(next);
            }
        }
        if (tabularFigures) (void)layout->SetTypography(tabularFigures.Get(), {0u, length});
    }

    HRESULT ensureBarFormat(IDWriteFactory* writer, const coop::ui_d2d::ThemeTokens& tokens,
                            std::wstring_view text, float sizeDip, bool forMeasure, IDWriteTextFormat** out) {
        if (!writer || !out) return E_INVALIDARG;
        *out = nullptr;
        syncFontKeys(tokens);
        const wchar_t* loc = coop::ui_d2d::IsRtlHudLanguage(cachedLang) ? L"ar-SA" : coop::ui_d2d::HudLocale(text);
        int slot = (barFontLocale[0].empty() || barFontLocale[0] == loc) ? 0 : 1;
        if (barFontLocale[slot] != loc) {
            barMeasureFont[slot].Reset(); barDrawFont[slot].Reset(); barFontLocale[slot] = loc;
        }
        auto& fmt = forMeasure ? barMeasureFont[slot] : barDrawFont[slot];
        if (!fmt) {
            const HRESULT hr = createFormat(writer, tokens.typography.uiFontFamily, sizeDip,
                static_cast<DWRITE_FONT_WEIGHT>(tokens.typography.controlWeight), false, loc, fmt);
            if (FAILED(hr)) return hr;
            if (fmt->GetReadingDirection() == DWRITE_READING_DIRECTION_RIGHT_TO_LEFT)
                (void)fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
        *out = fmt.Get();
        return S_OK;
    }

    void ensureFormats(IDWriteFactory* writer, const coop::ui_d2d::ThemeTokens& tokens,
                       std::string_view lang = {}, StudioFontSet need = StudioFontSet::Editor) {
        if (!writer) return;
        syncFontKeys(tokens, lang);
        if (mono12_5 && (need == StudioFontSet::Bar ||
            (ui13 && (need == StudioFontSet::Files || (ui11_5 && ui12 && uiSemi12 && mono11_5 && mono12))))) return;
        const wchar_t* locale = coop::ui_d2d::IsRtlHudLanguage(cachedLang) ? L"ar-SA"
                              : cachedLang.starts_with("ja") ? L"ja-JP"
                              : cachedLang.starts_with("ko") ? L"ko-KR"
                              : cachedLang.starts_with("zh") ? L"zh-CN" : L"en-US";
        auto make = [&](std::wstring_view preferred, float size, DWRITE_FONT_WEIGHT weight,
                        bool mono, Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
            if (out) return;
            if (FAILED(createFormat(writer, preferred, size, weight, mono, locale, out)))
                throw std::runtime_error("DWrite format");
        };
        make(tokens.typography.monoFontFamily, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, true, mono12_5);
        if (need == StudioFontSet::Bar) return;
        make(tokens.typography.uiFontFamily, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, false, ui13);
        if (need == StudioFontSet::Files) return;
        make(tokens.typography.uiFontFamily, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, false, ui11_5);
        make(tokens.typography.uiFontFamily, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, false, ui12);
        make(tokens.typography.uiFontFamily, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false, uiSemi12);
        make(tokens.typography.monoFontFamily, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, true, mono11_5);
        make(tokens.typography.monoFontFamily, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, true, mono12);
    }
};

} // namespace coop::capture_studio
