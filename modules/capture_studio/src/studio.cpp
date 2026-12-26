// Purpose: Dynamic recorder HUD, background staging, preview worker, and 4-layer editor controller
// Entry: Register, registerSession, Studio::summon
// Layer: L4 capture_studio
// Thread: Host UI thread; capture, preview, staging, and export workers post completion to UI
// Ownership: Bus adapters share one Studio instance; window owns no external references
// License: GPL-3.0
#include "studio_state.h"
#include "studio_editor.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <imm.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <thread>

namespace coop::capture_studio {
namespace {
using namespace coop::ui_d2d;
using Microsoft::WRL::ComPtr;

struct Labels {
    std::wstring_view lang, record, stop, close, cancel, done, clear, system, mic, cursor, zoom, flat, tilt, canvas, pause, resume;
};
constexpr Labels labels[]{
#include "labels.inc"
};
const Labels& language() {
    const auto lang = CurrentAppearance().language;
    const std::wstring key(lang.begin(), lang.end());
    for (auto& s : labels) if (s.lang == key) return s;
    for (auto& s : labels) if (s.lang == key.substr(0, key.find(L'-'))) return s;
    for (auto& s : labels) if (s.lang == L"en") return s;
    return labels[0];
}
void check(HRESULT result) { if (FAILED(result)) throw std::runtime_error("Windows graphics"); }
fs::path exeRoot() {
    wchar_t path[32768]{};
    DWORD size = GetModuleFileNameW(nullptr, path, 32768);
    if (!size || size >= 32768) throw std::runtime_error("module path");
    return fs::path(path).parent_path();
}
fs::path cacheDir() {
    auto root = exeRoot();
    std::error_code ec;
    if (fs::exists(root / L"portable.flag", ec)) return root / L"data" / L"studio";
    PWSTR folder = nullptr;
    check(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &folder));
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(folder, CoTaskMemFree);
    return fs::path(folder) / L"CoopTools" / L"studio";
}
fs::path makeTimestampMp4Path() {
    auto root = exeRoot();
    std::error_code ec;
    fs::path folder;
    if (fs::exists(root / L"portable.flag", ec)) {
        folder = root / L"data" / L"recordings";
    } else {
        PWSTR dir = nullptr;
        check(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &dir));
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(dir, CoTaskMemFree);
        folder = fs::path(dir) / L"Co-op Tools";
    }
    fs::create_directories(folder, ec);
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t name[80]{};
    swprintf_s(name, L"%04u%02u%02u-%02u%02u%02u-%03u.mp4", now.wYear, now.wMonth, now.wDay,
               now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    return folder / name;
}
bool inputDesktopAvailable() noexcept {
    BOOL input = TRUE;
    DWORD used{};
    return !(GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),
        UOI_IO, &input, sizeof(input), &used) && !input);
}

struct Studio : StudioState {
    bool editorWindowChrome = false;
    float timerRight = 172.f;
    explicit Studio(Source provider) : StudioState(provider) {}
    ~Studio() override { dismiss(); }

    const ThemeTokens& theme() const { return overrideTheme ? *overrideTheme : CurrentThemeTokens(); }
    const ThemeTokens& currentTheme() const override { return theme(); }
    void doInvalidate() const override { invalidate(); }
    void doAct(Action a) override { act(a); }
    void doRequestPreview(bool resetDec = false) override { requestPreview(resetDec); }
    void doPause() override { pause(); }
    void doDialog(Action a) override { dialog(a); }
    void doAccept(fs::path p = {}) override { accept(std::move(p), false); }
    void doDismiss() override { dismiss(); }
    void doTooltip(int btnIdx, bool deferred = true) override { tooltip(btnIdx, deferred); }
    void doUpdateTitle(bool force = false) override { updateTitle(force); }
    void doApplyPinTopmost() override { applyPinTopmost(); }
    void doMinimize() override { minimizeEditor(); }
    void doWaitStagingReady() override { waitStagingReady(); }
    fs::path doCacheDir() const override { return cacheDir(); }
    void doRequestThumbStrip() override { requestThumbStrip(); }

    void tooltip(int i, bool deferred = true) {
        if (i < 0 || i >= int(buttons.size()) || !IsWindowVisible(hwnd)) { tip.Hide(); return; }
        MONITORINFO m{sizeof(m)};
        RECT r{};
        if (!GetWindowRect(hwnd, &r) || !GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &m)) {
            tip.Hide(); return;
        }
        const auto& b = buttons[i];
        const auto box = b.box();
        TooltipSpec spec{};
        spec.label = (stage == Stage::Editor && b.action == Action::Delete && editorButtonDisabled(*this, Action::Delete))
            ? tr(Sid::SplitBeforeDelete)
            : (b.action == Action::Countdown ? tr(Sid::CountdownTip) : std::wstring_view(b.label));
        spec.shortcut = b.shortcut;
        spec.dpiScale = scale;
        spec.anchorRectPx = {r.left + box.left * scale, r.top + box.top * scale,
                             r.left + box.right * scale, r.top + box.bottom * scale};
        spec.toolbarRectPx = {float(r.left), float(r.top), float(r.right),
                              float(r.top) + (stage == Stage::Editor ? box.bottom + 8.f : height) * scale};
        spec.viewportRectPx = {float(m.rcWork.left), float(m.rcWork.top), float(m.rcWork.right), float(m.rcWork.bottom)};
        if (tip.Hwnd() || tip.Initialize()) {
            if (stage == Stage::Recording && !SetWindowDisplayAffinity(tip.Hwnd(), WDA_EXCLUDEFROMCAPTURE)) {
                tip.Hide(); return;
            }
            if (deferred) (void)tip.ShowDeferred(spec, 280);
            else (void)tip.Show(spec);
        }
    }
    void invalidate() const { if (hwnd) InvalidateRect(hwnd, nullptr, FALSE); }
    void silence() {
        if (speaker.joinable()) { speaker.request_stop(); speaker.join(); }
        audioClock.active.store(false, std::memory_order_release);
        audioClock.playedSamples.store(0, std::memory_order_release);
    }
    void waitStagingReady() {
        if (stagingWorker.joinable()) stagingWorker.join();
        stagingBusy.store(false, std::memory_order_release);
    }
    void trim() {
        preview.Reset();
        previewBitmapW = previewBitmapH = 0;
        thumbAtlas.Reset();
        thumbAtlasW = thumbAtlasH = 0;
        d2dCache.resetTarget();
        icons.Reset();
        surface.TrimGraphicsMemory();
        surface.Reset();
    }
    void release() {
        regionSelector.destroy(); selector = nullptr; borderOverlay.destroy();
        clock.close(); silence();
        ++generation; ++stagingGeneration; stagingFinished.store(0, std::memory_order_release);
        ++activePreviewToken; activeThumbToken = 0;
        pendingExport.reset(); previewWorker.shutdown();
        recordStop.request_stop();
        if (worker.joinable()) { worker.request_stop(); worker.join(); }
        waitStagingReady(); // Join stagingWorker BEFORE clip.reset() so cache empties cleanly.
        recordStop = std::stop_source{std::nostopstate};
        previewing = queued = stopping = playing = listen = false;
        captureExcluded = cursorEnabled = true;
        hiddenForCapture = countdown = appendingTake = false;
        renderer.reset(); failure = nullptr;
        appendBaseClip.reset(); appendBaseEdit = {}; clip.reset(); incoming.reset();
        Pixels{}.swap(rendered); Pixels{}.swap(display); displayW = displayH = 0;
        Pixels{}.swap(thumbPixels); thumbTileCount = thumbTileW = thumbTileH = thumbSrcFrames = 0;
        std::vector<float>{}.swap(bars); std::vector<float>{}.swap(levels);
        edit = {}; undoStack.clear(); redoStack.clear();
        trim(); d2dCache.resetAll();
        for (auto& format : choiceFonts) format.Reset();
        writer.Reset(); subscription.Reset(); tip.Shutdown();
        files = {}; exported.clear(); saved.clear(); buttons.clear();
        stage = Stage::Setup; activeDrawer = DrawerTab::None; editorDrag = EditorDrag::None;
        editorPlaced = editorPinned = editorWindowChrome = formatMenuOpen = speedMenuOpen = false;
        hasUnsavedEdits = confirmingClose = renamingTitle = editingSubtitle = previewHovered = false;
        exportedStale = true; syncingBorder = false; selectedClipIndex = 0;
        toggleFeedbackTick = 0; drag = 0; audio = Audio::Off; level = 0.f; lastMeterTick = 0; control.reset(); notice.clear();
    }
    void dismiss() { if (hwnd) DestroyWindow(hwnd); else release(); }
    void applyWindowMode(bool editorChrome) {
        if (!hwnd || editorChrome == editorWindowChrome) return;
        const bool wasVisible = IsWindowVisible(hwnd) != FALSE;
        const bool wasForeground = GetForegroundWindow() == hwnd;
        LONG_PTR sVal = GetWindowLongPtrW(hwnd, GWL_STYLE);
        LONG_PTR eVal = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (editorChrome) {
            sVal = (sVal & ~WS_CAPTION) | WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU;
            eVal = (eVal & ~(WS_EX_TOOLWINDOW | WS_EX_TOPMOST)) | WS_EX_APPWINDOW;
        } else {
            sVal = (sVal & ~(WS_MINIMIZEBOX | WS_SYSMENU)) | WS_POPUP;
            eVal = (eVal & ~WS_EX_APPWINDOW) | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
        }
        if (wasVisible) ShowWindow(hwnd, SW_HIDE);
        SetWindowLongPtrW(hwnd, GWL_STYLE, sVal);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, eVal);
        HWND zOrder = editorChrome ? (editorPinned ? HWND_TOPMOST : HWND_NOTOPMOST) : HWND_TOPMOST;
        SetWindowPos(hwnd, zOrder, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
        editorWindowChrome = editorChrome;
        if (wasVisible) {
            const bool activate = wasForeground && inputDesktopAvailable();
            ShowWindow(hwnd, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
            if (activate) SetForegroundWindow(hwnd);
        }
    }
    void applyPinTopmost() {
        if (hwnd && editorWindowChrome)
            SetWindowPos(hwnd, editorPinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    void minimizeEditor() { if (hwnd && stage == Stage::Editor) { pause(); ShowWindow(hwnd, SW_MINIMIZE); } }

    static void onBorderSetupAdjusted(void* user, RECT newCrop) {
        auto& s = *static_cast<Studio*>(user);
        if (s.stage != Stage::Setup) return;
        newCrop.right -= (newCrop.right - newCrop.left) % 2;
        newCrop.bottom -= (newCrop.bottom - newCrop.top) % 2;
        if (newCrop.right - newCrop.left < 16 || newCrop.bottom - newCrop.top < 16) return;
        s.monitor = newCrop;
        s.syncBorder();
        s.invalidate();
    }
    void syncBorder() {
        if (syncingBorder) return;
        syncingBorder = true;
        struct SyncGuard { bool& f; ~SyncGuard() { f = false; } } guard{syncingBorder};
        if (!hwnd || !IsWindowVisible(hwnd)) { borderOverlay.destroy(); return; }
        const bool isFull = EqualRect(&monitor, &full) != FALSE;
        if (stage == Stage::Setup)
            borderOverlay.sync(BorderStage::Setup, monitor, isFull, theme(), this, &Studio::onBorderSetupAdjusted);
        else if (stage == Stage::Countdown)
            borderOverlay.sync(BorderStage::Countdown, monitor, isFull, theme());
        else if (stage == Stage::Recording)
            borderOverlay.sync((control && control->paused) ? BorderStage::Paused : BorderStage::Recording,
                               monitor, isFull, theme());
        else borderOverlay.destroy();
    }
    template<class Job> void start(Job job) {
        auto token = ++generation;
        failure = nullptr;
        worker = std::jthread([this, job = std::move(job), token, window = hwnd](std::stop_token stop) {
            try { job(stop); } catch (...) { failure = std::current_exception(); }
            finished.store(token);
            PostMessageW(window, completed, token, 0);
        });
    }
    void startBackgroundStaging(const fs::path& targetPath) {
        waitStagingReady();
        const unsigned token = ++stagingGeneration;
        saved = targetPath;
        stagingBusy.store(true, std::memory_order_release);
        stagingOk.store(false, std::memory_order_release);
        stagingWorker = std::jthread([this, path = targetPath, token, window = hwnd](std::stop_token stop) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            bool ok = false;
            try {
                if (clip && clip->count() > 0) { clip->streamCopyMp4(stop, path, true); ok = !stop.stop_requested(); }
            } catch (...) { ok = false; }
            stagingOk.store(ok, std::memory_order_release);
            stagingFinished.store(token, std::memory_order_release);
            stagingBusy.store(false, std::memory_order_release);
            if (window) (void)PostMessageW(window, stagingReady, token, 0);
        });
    }
    void onStagingReady(WPARAM wp) {
        if (wp != stagingGeneration || wp != stagingFinished.load(std::memory_order_acquire)) return;
        waitStagingReady();
        if (!stagingOk.load(std::memory_order_acquire)) {
            saved.clear();
            notice = std::wstring(tr(Sid::CaptureFailed));
            if (IsWindowVisible(hwnd)) ShowGlobalToast(notice, {ToastTone::Error});
        } else if (IsWindowVisible(hwnd) && stage == Stage::Editor) {
            ShowGlobalToastKey("toast.studio.recording_saved", {ToastTone::Success});
        }
        invalidate();
    }
    void computePreviewTargetSize(int& outW, int& outH) const noexcept {
        outW = outH = 0;
        if (!clip) return;
        auto [edW, edH] = edit.outputDimensions(clip->width, clip->height);
        const float boxW = (previewVideoBox.right > previewVideoBox.left + 16.f)
            ? (previewVideoBox.right - previewVideoBox.left) : std::max(64.f, editorWidthDip - 32.f);
        const float boxH = (previewVideoBox.bottom > previewVideoBox.top + 16.f)
            ? (previewVideoBox.bottom - previewVideoBox.top) : std::max(64.f, editorPreviewHeightDip - 16.f);
        const int maxW = std::max(2, int(std::ceil(boxW * scale)) & ~1);
        const int maxH = std::max(2, int(std::ceil(boxH * scale)) & ~1);
        if (edW <= maxW && edH <= maxH) return;
        const double ratio = std::min(double(maxW) / double(edW), double(maxH) / double(edH));
        outW = std::max(2, int(std::lround(edW * ratio)) & ~1);
        outH = std::max(2, int(std::lround(edH * ratio)) & ~1);
    }
    void requestPreview(bool resetDec = false) {
        if (stage != Stage::Editor || !clip || clip->count() <= 0) return;
        int outW = 0, outH = 0;
        computePreviewTargetSize(outW, outH);
        const uint64_t token = ++activePreviewToken;
        previewing = true;
        previewWorker.setWindow(hwnd);
        previewWorker.enqueue(PreviewJob{token, clip.get(), edit, playhead, outW, outH, playing, resetDec || !playing});
    }
    void requestThumbStrip() {
        if (stage != Stage::Editor || !clip || clip->count() <= 0) return;
        const int tileW = std::clamp(int(std::lround(42.0 * double(clip->width) / double(std::max(1, clip->height)))), 32, 96) & ~1;
        previewWorker.setWindow(hwnd);
        previewWorker.enqueueThumbStrip(ThumbStripJob{++activeThumbToken, clip.get(), 14, tileW, 42});
    }
    void onThumbStripReady(WPARAM) {
        ThumbStripResult res{};
        while (previewWorker.takeThumbResult(res)) {
            if (res.token != activeThumbToken || res.pixels.empty()) continue;
            thumbPixels.swap(res.pixels);
            thumbTileCount = res.tileCount; thumbTileW = res.tileW; thumbTileH = res.tileH; thumbSrcFrames = res.srcFrameCount;
            thumbAtlas.Reset(); thumbAtlasW = thumbAtlasH = 0;
        }
        if (!previewWorker.isBusy() && pendingExport.has_value()) {
            auto pending = std::move(*pendingExport); pendingExport.reset();
            if (stage == Stage::Editor && clip && !pending.path.empty()) {
                launchAcceptedAction(pending.action, pending.path, pending.allowOverwrite);
                return;
            }
        }
        invalidate();
    }
    void onPreviewReady(WPARAM) {
        PreviewResult res{};
        while (previewWorker.takeResult(res)) {
            if (res.token != activePreviewToken) continue;
            if (res.error) { notice = std::wstring(tr(Sid::PreviewFailed)); if (playing) pause(); }
            else if (!res.pixels.empty() && res.width > 0 && res.height > 0) {
                display.swap(res.pixels); displayW = res.width; displayH = res.height;
                if (preview && previewBitmapW == displayW && previewBitmapH == displayH) {
                    if (FAILED(preview->CopyFromMemory(nullptr, display.data(), UINT32(displayW * 4)))) {
                        preview.Reset(); previewBitmapW = previewBitmapH = 0;
                    }
                } else { preview.Reset(); previewBitmapW = previewBitmapH = 0; }
            }
        }
        previewing = previewWorker.isPreviewBusy();
        if (!previewing && !previewWorker.isBusy() && pendingExport.has_value()) {
            auto pending = std::move(*pendingExport);
            pendingExport.reset();
            if (stage == Stage::Editor && clip && !pending.path.empty()) {
                launchAcceptedAction(pending.action, pending.path, pending.allowOverwrite);
                return;
            }
        }
        invalidate();
    }
    void stop() {
        if (stage == Stage::Recording) {
            stage = Stage::Stopping; clock.cancel(); level = 0.f; lastMeterTick = 0;
            recordStop.request_stop(); borderOverlay.destroy(); layout();
        } else if (stage == Stage::Export) { stopping = true; worker.request_stop(); }
    }

    void complete() {
        if (!worker.joinable()) {
            if (previewWorker.isBusy() || previewWorker.hasResult()) {
                previewWorker.drainSync();
                onPreviewReady(WPARAM(activePreviewToken));
            }
            return;
        }
        worker.join();
        clock.cancel(); level = 0.f; lastMeterTick = 0;
        recordStop = std::stop_source{std::nostopstate};
        control.reset();
        bool restoreVisible = false;
        if (stage != Stage::Export) {
            SetWindowDisplayAffinity(hwnd, WDA_NONE);
            captureExcluded = true;
            borderOverlay.destroy();
            restoreVisible = std::exchange(hiddenForCapture, false);
        }
        if (stage == Stage::Export) {
            stage = Stage::Editor; focus = 0; keyboard = false;
            if (!failure) {
                hasUnsavedEdits = confirmingClose = exportedStale = false;
                notice = std::wstring(tr(Sid::ExportDonePrefix)) + exported.filename().wstring();
            } else {
                notice = std::wstring(stopping ? tr(Sid::ExportCancelled) : errorText(classifyException(failure), false));
            }
            if (IsWindowVisible(hwnd))
                ShowGlobalToast(notice, {failure && !stopping ? ToastTone::Error : stopping ? ToastTone::Info : ToastTone::Success});
            stopping = false;
            layout();
        } else if (failure || !incoming || !incoming->count()) {
            const auto errMsg = std::wstring(errorText(classifyException(failure), true));
            if (appendingTake && appendBaseClip) {
                clip = std::move(appendBaseClip); edit = std::move(appendBaseEdit); appendingTake = false;
                stage = Stage::Editor; notice = failure ? errMsg : std::wstring{};
                if (failure && (IsWindowVisible(hwnd) || restoreVisible)) ShowGlobalToast(errMsg, {ToastTone::Error});
                layout(); requestPreview(true);
            } else {
                stage = Stage::Setup; notice = errMsg;
                if (IsWindowVisible(hwnd) || restoreVisible) ShowGlobalToast(notice, {ToastTone::Error});
                layout(); syncBorder();
            }
        } else if (appendingTake && appendBaseClip) {
            waitStagingReady();
            const int oldCount = appendBaseClip->count();
            appendBaseClip->appendRecording(*incoming);
            incoming.reset();
            clip = std::move(appendBaseClip); edit = std::move(appendBaseEdit); appendingTake = false;
            if (clip->count() > oldCount) {
                edit.clips.push_back(Segment{oldCount, clip->count(), 1});
                edit.end = edit.length();
                bars.clear(); levels.clear();
            }
            stage = Stage::Editor; focus = 0; keyboard = false; hasUnsavedEdits = exportedStale = true; confirmingClose = false;
            editorSyncSelectedClip(*this);
            try { startBackgroundStaging(saved.empty() ? makeTimestampMp4Path() : saved); } catch (...) {}
            layout(); requestPreview(true); requestThumbStrip();
        } else {
            clip = std::move(incoming);
            edit.frameRate = clip->frameRate;
            listen = clip->audio && audio != Audio::Off;
            stage = Stage::Editor; focus = 0; keyboard = false;
            hasUnsavedEdits = confirmingClose = editorPlaced = false; exportedStale = true;
            edit.clips.clear(); edit.trim(0, clip->count(), clip->count());
            playhead = 0; undoStack.clear(); redoStack.clear(); bars.clear(); levels.clear();
            fs::path autoPath;
            try { autoPath = makeTimestampMp4Path(); } catch (...) {}
            editorResetSession(*this, autoPath);
            if (!autoPath.empty()) startBackgroundStaging(autoPath);
            else { saved.clear(); stagingOk.store(false, std::memory_order_release); }
            layout(); requestPreview(true); requestThumbStrip();
        }
        if (restoreVisible && hwnd) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
    static void onSelectionCommitted(void* user, RECT rect) {
        auto& s = *static_cast<Studio*>(user);
        s.selector = nullptr;
        rect.right -= (rect.right - rect.left) % 2;
        rect.bottom -= (rect.bottom - rect.top) % 2;
        if (rect.right - rect.left >= 16 && rect.bottom - rect.top >= 16) {
            s.monitor = rect;
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(MonitorFromRect(&s.monitor, MONITOR_DEFAULTTONEAREST), &mi)) s.full = mi.rcMonitor;
        }
        s.selectRegion(false);
    }
    static void onSelectionCancelled(void* user) {
        auto& s = *static_cast<Studio*>(user);
        s.selector = nullptr;
        s.selectRegion(false);
    }
    void selectRegion(bool active) {
        if (!active) {
            regionSelector.destroy(); selector = nullptr; stage = Stage::Setup; layout();
            if (hwnd) { ShowWindow(hwnd, SW_SHOW); if (inputDesktopAvailable()) SetForegroundWindow(hwnd); }
            syncBorder();
            return;
        }
        borderOverlay.destroy(); tip.Hide(); ShowWindow(hwnd, SW_HIDE); stage = Stage::Selecting;
        const RECT initBox = EqualRect(&monitor, &full) ? RECT{} : monitor;
        SelectionCallbacks cb{this, &Studio::onSelectionCommitted, &Studio::onSelectionCancelled};
        if (!regionSelector.open(GetModuleHandleW(nullptr), hwnd, initBox, theme(), cb)) {
            selector = nullptr; stage = Stage::Setup; layout();
            ShowWindow(hwnd, SW_SHOW); if (inputDesktopAvailable()) SetForegroundWindow(hwnd);
            syncBorder(); throw std::runtime_error("selector creation");
        }
        selector = regionSelector.hwnd();
    }

    bool placeOutsideMonitor(const std::vector<MonitorWorkArea>& screens, int barW, int barH, POINT& out) const noexcept {
        const LONG w = barW, h = barH, pad = std::max<LONG>(8L, std::lround(8.f * scale));
        auto tryRect = [&](LONG left, LONG top, const RECT& wa) noexcept {
            if (left < wa.left || top < wa.top || left + w > wa.right || top + h > wa.bottom) return false;
            RECT cand{left, top, left + w, top + h}, ov{};
            if (IntersectRect(&ov, &cand, &monitor)) return false;
            out = {left, top};
            return true;
        };
        for (const auto& s : screens) {
            const RECT wa{LONG(std::ceil(s.workAreaPx.left)), LONG(std::ceil(s.workAreaPx.top)),
                          LONG(std::floor(s.workAreaPx.right)), LONG(std::floor(s.workAreaPx.bottom))};
            if (wa.right - wa.left < w || wa.bottom - wa.top < h) continue;
            const LONG cx = std::clamp<LONG>(monitor.left, wa.left, wa.right - w);
            const LONG cy = std::clamp<LONG>(monitor.top, wa.top, wa.bottom - h);
            if (tryRect(cx, monitor.bottom + pad, wa) || tryRect(cx, monitor.top - h - pad, wa) ||
                tryRect(monitor.right + pad, cy, wa) || tryRect(monitor.left - w - pad, cy, wa)) return true;
        }
        for (const auto& s : screens) {
            const RECT wa{LONG(std::ceil(s.workAreaPx.left)), LONG(std::ceil(s.workAreaPx.top)),
                          LONG(std::floor(s.workAreaPx.right)), LONG(std::floor(s.workAreaPx.bottom))};
            if (wa.right - wa.left < w || wa.bottom - wa.top < h) continue;
            if (tryRect(wa.left + (wa.right - wa.left - w) / 2, std::max<LONG>(wa.top, wa.bottom - h - pad), wa)) return true;
        }
        return false;
    }
    void layout() {
        if (stage == Stage::Selecting) return;
        style.dpiScale = scale = GetDpiForWindow(hwnd) / 96.f;
        if (stage == Stage::Editor) {
            applyWindowMode(true);
            editorRebuildControls(*this);
            editorSyncWindowSize(*this, !editorPlaced);
            updateTitle(true);
            invalidate();
            return;
        }
        applyWindowMode(false);
        buttons.clear(); tip.Hide(); hover = pressed = -1;
        const auto& t = language();
        auto tokens = theme();
        auto screens = HudAvoidanceEngine::EnumerateSystemMonitors();
        auto rect = RectF{float(monitor.left), float(monitor.top), float(monitor.right), float(monitor.bottom)};
        auto screen = HudAvoidanceEngine::SelectMonitorForAnchor(screens, rect);
        if (screen) style.dpiScale = scale = std::max(0.5f, screen->ScaleX());
        const float limit = screen ? screen->workAreaPx.Width() / scale - 32.f : 900.f;
        width = stage == Stage::Files ? std::min(limit, 560.f) : 0.f;
        if (timerBar()) {
            const auto lang = currentStudioLang();
            timerRight = lang == StudioLang::ZhCN || lang == StudioLang::ZhTW ? 172.f : 252.f;
        }
        float x = timerBar() ? timerRight + 12.f : 10.f, y = timerBar() ? 7.f : 10.f, row = 0.f;
        bool separator = false;
        auto add = [&](Action action, std::wstring_view text, bool active = false, std::wstring_view shortcut = {},
                       std::optional<IconId> icon = {}) {
            Button b{action, std::wstring(text), shortcut, icon, active, {}, {}};
            b.separator = separator; if (separator) x += 6.f; separator = false;
            check(MeasureDynamicPill(writer.Get(), {icon, b.label, {}}, style, tokens, &b.metrics));
            b.metrics.widthDip = std::max(36.f, b.metrics.widthDip);
            if (b.segmented()) b.metrics.widthDip = 132.f;
            b.metrics.heightDip = stage == Stage::Setup ? 36.f : 34.f;
            if (x > 10.f && x + b.metrics.widthDip + 10.f > limit) { y += std::max(row, 34.f) + 6.f; row = 0.f; x = 10.f; b.separator = false; }
            b.origin = {x, y}; row = std::max(row, b.metrics.heightDip); x += b.metrics.widthDip + 6.f;
            width = std::max(width, x + 4.f); buttons.push_back(std::move(b));
        };
        if (stage == Stage::Setup) {
            add(Action::Region, EqualRect(&full, &monitor) ? tr(Sid::CustomRegion) : tr(Sid::FullScreen), !EqualRect(&full, &monitor), {}, IconId::ActRect);
            add(Action::Countdown, countdown ? tr(Sid::Countdown3s) : tr(Sid::CountdownOff), countdown, {}, IconId::ActNumber);
            add(Action::Cursor, t.cursor, cursorEnabled, {}, IconId::ToolMouseGesture);
            separator = true;
            add(Action::FrameRate, L"30 fps / 60 fps", edit.frameRate == 60);
            add(Action::Sound, audio == Audio::Off ? tr(Sid::AudioOff) : audio == Audio::Loopback ? t.system :
                audio == Audio::Microphone ? t.mic : tr(Sid::SystemAndMic), audio != Audio::Off, {},
                audio == Audio::Off ? IconId::ActMicMute : IconId::ToolAudioSwitch);
            separator = true; add(Action::Zoom, t.zoom, edit.zoom, {}, IconId::ToolAutoZoom);
            separator = true; add(Action::Close, t.close, false, L"Esc", IconId::ActClose);
            separator = true; add(Action::Record, ResolveHudText("capture.start"), true, {}, IconId::ToolRecordStudio);
            std::rotate(buttons.begin(), buttons.end() - 1, buttons.end());
        } else if (stage == Stage::Files) {
            add(Action::Parent, tr(Sid::ParentFolder), false, {}, IconId::ActUndo);
            add(Action::Cancel, t.cancel, false, L"Esc", IconId::ActClose);
            separator = true;
            const std::wstring acceptText = !files.confirmOverwrite.empty() ? std::wstring(tr(Sid::AcceptOverwrite))
                : files.importing ? std::wstring(tr(Sid::ImportSrt)) : std::wstring(tr(Sid::ExportFile)) + L" " + files.extension.substr(1);
            add(Action::Accept, acceptText, true, L"Enter");
        } else if (stage == Stage::Countdown) {
            add(Action::Skip, ResolveHudText("capture.start"), true, {}, IconId::ToolRecordStudio);
            add(Action::Cancel, t.cancel, false, L"Esc", IconId::ActClose);
        } else if (stage == Stage::Recording || stage == Stage::Stopping) {
            if (stage == Stage::Recording)
                add(Action::Pause, control->paused ? ResolveHudText("capture.resume") : ResolveHudText("capture.pause"),
                    control->paused, {}, control->paused ? IconId::ActChevronRight : std::optional<IconId>{});
            add(Action::Stop, t.done, true, L"Esc", IconId::ActCheck);
        } else add(Action::Cancel, t.cancel, false, L"Esc", IconId::ActClose);
        width = std::max(width, 260.f);
        height = stage == Stage::Files ? 350.f : timerBar() ? y + row + 7.f : y + row + 38.f;
        focus = buttons.empty() ? 0 : std::clamp(focus, 0, int(buttons.size()) - 1);
        const int barW = int(std::ceil(width * scale)), barH = int(std::ceil(height * scale));
        HudPlacementRequest req{}; req.anchorRectPx = rect; req.hudWidthDip = width; req.hudHeightDip = height;
        if (stage == Stage::Setup) {
            POINT cp{}; if (GetCursorPos(&cp)) req.cursorPointPx = PointF{float(cp.x), float(cp.y)};
        }
        auto pos = HudAvoidanceEngine::ComputePlacement(screens, req).hudRectPx;
        int posX = int(pos.left), posY = int(pos.top);
        if (stage == Stage::Recording && !captureExcluded) {
            POINT avoided{};
            if (placeOutsideMonitor(screens, barW, barH, avoided)) {
                posX = avoided.x; posY = avoided.y;
                if (std::exchange(hiddenForCapture, false)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            } else {
                (void)SetWindowDisplayAffinity(hwnd, WDA_MONITOR);
                if (IsWindowVisible(hwnd)) { ShowWindow(hwnd, SW_HIDE); hiddenForCapture = true; }
            }
        }
        SetWindowPos(hwnd, HWND_TOPMOST, posX, posY, barW, barH, SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        syncBorder(); invalidate();
    }

    void updateTitle(bool force = false) {
        if (!hwnd || stage != Stage::Editor) return;
        const ULONGLONG now = GetTickCount64();
        if (!force && playing && now - lastTitleTick < 250) return;
        auto title = std::wstring(tr(Sid::StudioTitle)) + L"    " + timeLabel(edit.first, edit.frameRate) + L" – " +
                     timeLabel(edit.end, edit.frameRate) + L"     " + timeLabel(playhead, edit.frameRate);
        if (title != lastTitle) { SetWindowTextW(hwnd, title.c_str()); lastTitle = std::move(title); lastTitleTick = now; }
    }
    void pause() {
        if (!playing) return;
        clock.cancel(); silence(); playing = false;
        toggleFeedbackTick = GetTickCount64(); toggleFeedbackPlayState = false;
        if (IsWindowVisible(hwnd)) clock.arm(33);
        updateTitle(true); invalidate();
    }
    void tick() {
        if (!playing || !clip) return;
        if (audioFailed.exchange(false)) notice = std::wstring(tr(Sid::AudioNone));
        const int wallFrame = initialFrame + int((GetTickCount64() - started) * edit.frameRate / 1000);
        int frame = wallFrame;
        if (listen && clip->audio && audioClock.active.load(std::memory_order_acquire)) {
            const int64_t played = audioClock.playedSamples.load(std::memory_order_acquire);
            const int audioFrame = initialFrame + int((played * edit.frameRate + rate / 2) / rate);
            frame = (wallFrame - audioFrame > std::max(4, edit.frameRate / 4)) ? wallFrame : audioFrame;
        }
        if (frame >= edit.end) {
            playhead = std::max(edit.first, edit.end - 1);
            pause(); requestPreview(false); return;
        }
        if (frame != playhead) {
            playhead = frame;
            editorSyncSelectedClip(*this);
            requestPreview(false); updateTitle(false); invalidate();
        }
    }
    void paint() {
        if (stage == Stage::Selecting) return;
        const auto& tokens = theme();
        const auto& mat = GetAcrylicMaterial(tokens);
        RECT size{}; GetClientRect(hwnd, &size);
        if (size.right <= 0 || size.bottom <= 0) return;
        if (!surface.IsInitialized()) check(surface.Initialize(hwnd, size.right, size.bottom, {mat.mode}));
        else check(surface.Resize(size.right, size.bottom));
        if (!icons.IsInitialized()) check(icons.Initialize(surface.D2DFactory()));
        ID2D1RenderTarget* target{};
        check(surface.BeginDraw(&target));
        target->SetDpi(scale * 96.f, scale * 96.f);
        d2dCache.ensureFormats(writer.Get(), tokens);
        target->Clear(D2D1::ColorF(0, 0.f));
        if (stage == Stage::Editor) {
            if (display.empty() && !previewWorker.isPreviewBusy() && clip && clip->count() > 0) requestPreview(false);
            if (IsWindowVisible(hwnd) && thumbPixels.empty() && activeThumbToken == 0 && clip && clip->count() > 0) requestThumbStrip();
            const int bw = displayW > 0 ? displayW : (clip ? clip->width : 0);
            const int bh = displayH > 0 ? displayH : (clip ? clip->height : 0);
            if (!display.empty() && bw > 0 && bh > 0 && display.size() == size_t(bw) * size_t(bh) &&
                (!preview || previewBitmapW != bw || previewBitmapH != bh)) {
                preview.Reset();
                check(target->CreateBitmap(D2D1::SizeU(UINT32(bw), UINT32(bh)), display.data(), UINT32(bw * 4),
                    D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)), &preview));
                previewBitmapW = bw; previewBitmapH = bh;
            }
            editorPaint(*this, target);
            check(surface.EndDraw());
            updateTitle(false);
            return;
        }

        const auto& c = tokens.colors;
        auto* brush = d2dCache.solidBrush(target, c.text);
        std::wstring status;
        if (stage == Stage::Countdown) {
            auto now = GetTickCount64();
            status = tr(Sid::StartsIn);
            status.replace(status.find(L"{}"), 2, std::to_wstring(now < deadline ? (deadline - now + 999) / 1000 : 0));
        } else if (stage == Stage::Files) {
            status = files.error.empty() ? std::wstring(tr(Sid::FilesEnterPath)) + L" · " + std::wstring(tr(Sid::ConfirmEnter)) : files.error;
        } else if (stage == Stage::Recording || stage == Stage::Stopping) {
            status = tr(stage == Stage::Stopping ? Sid::Finalizing
                      : (control && control->paused) ? Sid::RecordingPaused
                      : (control && control->audioDegraded) ? Sid::AudioUnavailable : Sid::Recording);
            status += L"   " + ((stage == Stage::Recording && control)
                ? timeLabelMs(control->elapsed100ns() / 10000) : timeLabel(progress.load(), edit.frameRate));
        } else if (stage == Stage::Export) {
            status = tr(stopping ? Sid::Cancelling : Sid::Exporting);
            if (!stopping) status += L"   " + std::to_wstring(std::min(99, progress.load())) + L"%";
        } else {
            status = std::wstring(tr(edit.zoom ? Sid::AutoZoomShort : Sid::ScreenRecording)) + L"   " +
                     std::to_wstring(monitor.right - monitor.left) + L" × " + std::to_wstring(monitor.bottom - monitor.top);
        }
        if (!notice.empty() && !timerBar()) status += L"     " + notice;
        check(DrawAcrylicPanel(target, {1, 1, width - 1, height - 1}, mat, mat.cornerRadiusDip, nullptr, true,
                               surface.ActiveTier() != WindowsBackdropTier::Win11DwmAcrylic));
        if (timerBar()) {
            check(DrawAcrylicSeparator(target, {timerRight + 2, 6, timerRight + 8, 42}, true, mat));
            const float meterWidth = timerRight - 44.f;
            brush->SetColor(stage == Stage::Recording && control && !control->paused ? GetToastDotColor(mat, ToastTone::Error) : c.accent);
            target->FillEllipse({{18, 24}, 4, 4}, brush);
            if (stage == Stage::Recording && audio != Audio::Off && control) {
                if (control->paused) { level = 0.f; lastMeterTick = 0; }
                else level = decayAudioLevel(level, control->peak.exchange(0.f), lastMeterTick, GetTickCount64());
                brush->SetColor(mat.separator);
                target->FillRoundedRectangle({{32, 36, 32 + meterWidth, 39}, 1.5f, 1.5f}, brush);
                brush->SetColor(level > 0.95f ? GetToastDotColor(mat, ToastTone::Error) : c.accent);
                if (level > 0) target->FillRoundedRectangle({{32, 36, 32 + meterWidth * level, 39}, 1.5f, 1.5f}, brush);
            }
            if (stage == Stage::Export) {
                brush->SetColor(mat.separator);
                target->FillRoundedRectangle({{32, 35, 32 + meterWidth, 38}, 1.5f, 1.5f}, brush);
                brush->SetColor(c.accent);
                target->FillRoundedRectangle({{32, 35, 32 + meterWidth * std::clamp(progress.load(), 0, 99) * 0.01f, 38}, 1.5f, 1.5f}, brush);
            }
        }
        if (stage == Stage::Files) files.draw(target, d2dCache.ui13.Get(), brush, mat, width);
        auto btnMat = mat;
        if (stage == Stage::Setup) btnMat.selectedBar.a = 0.f;
        for (int i = 0; i < int(buttons.size()); ++i) {
            const auto& b = buttons[i];
            const auto r = b.box();
            if (b.separator) check(DrawAcrylicSeparator(target, {r.left - 12, r.top, r.left, r.bottom}, true, mat));
            if (b.segmented()) {
                const float rad = tokens.radii.control, mid = (r.left + r.right) * 0.5f;
                const auto track = D2D1::RoundedRect(r, rad, rad);
                brush->SetColor(c.tile); target->FillRoundedRectangle(track, brush);
                for (int n = 0; n < 2; ++n) {
                    const bool sec = n != 0, sel = sec == b.active, hot = i == hover && sec == hoverSecond;
                    const auto cell = D2D1::RectF(sec ? mid : r.left + 2, r.top + 2, sec ? r.right - 2 : mid, r.bottom - 2);
                    if (sel || hot) {
                        brush->SetColor(hot && i == pressed && sec == pressedSecond ? c.press : sel ? c.surface : c.hover);
                        target->FillRoundedRectangle(D2D1::RoundedRect(cell, rad - 1, rad - 1), brush);
                    }
                    const wchar_t* lbl = sec ? L"60 fps" : L"30 fps";
                    auto& ch = choiceFonts[sel ? 1 : 0];
                    if (!ch) {
                        check(CreateHudTextFormat(writer.Get(), lbl, tokens.typography.monoFontFamily, 12.f,
                            sel ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, true, &ch));
                        check(ch->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER));
                        check(ch->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
                        check(ch->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
                    }
                    brush->SetColor(sel ? c.text : c.text2);
                    target->DrawText(lbl, UINT32(std::char_traits<wchar_t>::length(lbl)), ch.Get(), cell, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
                if (keyboard && focus == i && GetFocus() == hwnd) { brush->SetColor(c.text2); target->DrawRoundedRectangle(track, brush, 1.5f); }
                continue;
            }
            using S = GhostButtonState;
            auto st = i == pressed ? S::Pressed : b.active ? (i == hover ? S::SelectedHovered : S::Selected) : i == hover ? S::Hovered : S::Normal;
            if (b.action == Action::Record || b.action == Action::Skip || b.action == Action::Stop || b.action == Action::Accept || b.action == Action::Mp4)
                st = i == pressed ? S::PrimaryPressed : i == hover ? S::PrimaryHovered : S::Primary;
            GhostButtonSpec spec{}; spec.icon = b.icon; spec.label = b.label; spec.focused = keyboard && focus == i && GetFocus() == hwnd;
            check(DrawGhostIconButton(target, writer.Get(), &icons, r, spec, btnMat, tokens, st));
        }
        brush->SetColor(c.text2);
        auto area = timerBar() ? D2D1::RectF(32, (stage == Stage::Export || (stage == Stage::Recording && audio != Audio::Off)) ? 10.f : 15.f, timerRight, 35)
                               : D2D1::RectF(16, height - 27, width - 10, height - 4);
        ComPtr<IDWriteTextLayout> line;
        check(writer->CreateTextLayout(status.data(), UINT32(status.size()), d2dCache.mono12_5.Get(),
                                       area.right - area.left, area.bottom - area.top, &line));
        ApplyTabularFigures(writer.Get(), line.Get(), UINT32(status.size()));
        target->DrawTextLayout({area.left, area.top}, line.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        check(surface.EndDraw());
    }

    static const wchar_t* extForAction(Action action, bool withDot) noexcept {
        if (action == Action::WebM) return withDot ? L".webm" : L"webm";
        if (action == Action::Srt || action == Action::SaveSrt) return withDot ? L".srt" : L"srt";
        if (action == Action::Mp4 || action == Action::Hevc) return withDot ? L".mp4" : L"mp4";
        if (action == Action::Gif || action == Action::ChatGif) return withDot ? L".gif" : L"gif";
        return withDot ? L".webp" : L"webp";
    }
    void openFilesStage(Action action) {
        previewWorker.cancelThumbStrip();
        auto folder = cacheDir() / L"导出"; // Existing on-disk directory shared by all locales.
        std::error_code ec;
        fs::create_directories(folder, ec);
        destination = action;
        const bool srt = action == Action::Srt;
        files.open(folder, extForAction(action, true), srt);
        if (!srt && !titleStem.empty()) files.set(titleStem + extForAction(action, true));
        stage = Stage::Files; keyboard = false; focus = 0;
        layout();
        ImmAssociateContextEx(hwnd, nullptr, IACE_DEFAULT);
    }
    void dialog(Action action) {
        const bool srt = action == Action::Srt;
        if (GetShellWindow()) {
            const wchar_t* ext = extForAction(action, false);
            const auto filter = std::wstring(L"*.") + ext;
            COMDLG_FILTERSPEC spec{ext, filter.c_str()};
            ComPtr<IFileDialog> dlg;
            const CLSID clsid = srt ? CLSID_FileOpenDialog : CLSID_FileSaveDialog;
            const IID iid = srt ? IID_IFileOpenDialog : IID_IFileSaveDialog;
            if (SUCCEEDED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, iid, reinterpret_cast<void**>(dlg.GetAddressOf())))) {
                check(dlg->SetFileTypes(1, &spec));
                if (!srt) {
                    check(dlg->SetDefaultExtension(ext));
                    if (!titleStem.empty()) (void)dlg->SetFileName(titleStem.c_str());
                }
                const DWORD opts = FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT |
                                   (srt ? FOS_FILEMUSTEXIST : FOS_OVERWRITEPROMPT);
                check(dlg->SetOptions(opts));
                const auto result = dlg->Show(hwnd);
                if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
                check(result);
                ComPtr<IShellItem> item;
                check(dlg->GetResult(&item));
                PWSTR path = nullptr;
                check(item->GetDisplayName(SIGDN_FILESYSPATH, &path));
                std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(path, CoTaskMemFree);
                destination = action;
                accept(fs::path(path), !srt);
                return;
            }
        }
        openFilesStage(action);
    }
    void leaveFiles() {
        ImmAssociateContextEx(hwnd, nullptr, 0);
        stage = Stage::Editor; focus = 0;
        layout();
        if (queued && !pendingExport.has_value() && !previewWorker.isBusy()) requestPreview(false);
    }
    void launchAcceptedAction(Action action, const fs::path& name, bool allowOverwrite) {
        if (name.empty() || (action != Action::Srt && !clip)) return;
        if (action == Action::Srt) {
            std::error_code ec;
            const auto sz = fs::file_size(name, ec);
            if (ec || sz > 4 * 1024 * 1024) throw std::runtime_error("SRT size");
            std::ifstream f(name, std::ios::binary);
            if (!f) throw std::runtime_error("SRT");
            auto cues = parseSrt({std::istreambuf_iterator<char>(f), {}});
            if (cues.empty()) { files.error = tr(Sid::NoUsableSubtitles); invalidate(); return; }
            pushUndo();
            edit.cues = std::move(cues); edit.subtitlesEnabled = true;
            if (stage == Stage::Files) leaveFiles(); else editorRebuildControls(*this);
            requestPreview(true); invalidate();
            return;
        }
        waitStagingReady();
        previewWorker.quiesce();
        exported = name;
        const Format format = action == Action::WebM ? Format::WebM : action == Action::SaveSrt ? Format::Srt
                            : action == Action::Hevc ? Format::Hevc : action == Action::ChatGif ? Format::ChatGif
                            : action == Action::Mp4 ? Format::Mp4 : action == Action::Gif ? Format::Gif : Format::WebP;
        progress = 0;
        start([this, name, format, allowOverwrite, settings = edit](std::stop_token stop) {
            exportClip(stop, *clip, settings, format, name, progress, allowOverwrite);
        });
        ImmAssociateContextEx(hwnd, nullptr, 0);
        stage = Stage::Export; clock.arm(200); layout();
    }
    void accept(fs::path name = {}, bool allowOverwrite = false) {
        const Action action = destination;
        if (name.empty()) {
            name = files.enter();
            allowOverwrite = files.overwriteConfirmed;
            if (name.empty()) { if (stage == Stage::Files) layout(); else invalidate(); return; }
        }
        previewWorker.cancelThumbStrip();
        if (previewWorker.isBusy() || previewing) {
            pendingExport = PendingExport{action, name, allowOverwrite};
            const bool stillRunning = previewWorker.cancelQueued();
            notice = std::wstring(tr(Sid::PreparingExport));
            if (stage == Stage::Files) leaveFiles();
            if (!stillRunning && hwnd)
                PostMessageW(hwnd, previewReady, static_cast<WPARAM>(activePreviewToken), 0);
            invalidate();
            return;
        }
        launchAcceptedAction(action, name, allowOverwrite);
    }

    void act(Action action) {
        notice.clear();
        if (action != Action::Play && action != Action::PinTop &&
            action != Action::ExportMenu && action != Action::CopyClip && action != Action::OpenFolder)
            pause();
        switch (action) {
        case Action::Play:
            if (playing) { pause(); return; }
            if (!clip || edit.length() <= 0) return;
            if (editorAnyFloatingOpen(*this)) { editorCloseFloatingOverlays(*this); editorRebuildControls(*this); }
            if (playhead >= edit.end - 1) playhead = edit.first;
            initialFrame = playhead;
            audioClock.playedSamples.store(0, std::memory_order_release);
            audioClock.active.store(false, std::memory_order_release);
            if (listen && clip->audio) {
                audioFailed = false;
                speaker = std::jthread([this, settings = edit, first = initialFrame](std::stop_token stop) {
                    try { previewAudio(stop, *clip, settings, first, &audioClock); } catch (...) { audioFailed = true; }
                });
            }
            started = GetTickCount64(); playing = true;
            toggleFeedbackTick = started; toggleFeedbackPlayState = true;
            clock.arm((1000 + edit.frameRate - 1) / edit.frameRate);
            updateTitle(false); invalidate();
            return;
        case Action::Region:
            if (EqualRect(&monitor, &full)) { selectRegion(true); return; }
            {
                POINT pt{}; GetCursorPos(&pt); MONITORINFO mi{sizeof(mi)};
                if (GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi)) full = mi.rcMonitor;
                monitor = full; borderOverlay.destroy();
            }
            layout(); return;
        case Action::Countdown: countdown = !countdown; layout(); return;
        case Action::Cursor: cursorEnabled = !cursorEnabled; layout(); return;
        case Action::FrameRate:
            if (appendingTake && appendBaseClip) { edit.frameRate = appendBaseClip->frameRate; return; }
            edit.frameRate = edit.frameRate == 60 ? 30 : 60; layout(); return;
        case Action::Sound: audio = Audio((int(audio) + 1) % 4); layout(); return;
        case Action::Record:
            if (countdown) { deadline = GetTickCount64() + 3000; clock.arm(1000); stage = Stage::Countdown; layout(); return; }
            [[fallthrough]];
        case Action::Skip:
            clock.cancel();
            if (stage == Stage::Countdown) { stage = Stage::Setup; layout(); }
            captureExcluded = SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE) != FALSE;
            hiddenForCapture = false; progress = 0; level = 0.f; lastMeterTick = GetTickCount64();
            control = std::make_unique<CaptureControl>();
            control->cursor = cursorEnabled;
            control->frameRate = (appendingTake && appendBaseClip) ? appendBaseClip->frameRate : edit.frameRate;
            stage = Stage::Recording; layout();
            if (!captureExcluded || !borderOverlay.captureExcluded()) (void)DwmFlush();
            try {
                recordStop = std::stop_source{};
                auto recToken = recordStop.get_token();
                start([this, dir = cacheDir(), rect = monitor, modeAudio = audio, recToken](std::stop_token) {
                    saved.clear();
                    incoming = source(recToken, dir, rect, modeAudio, progress, *control);
                });
            } catch (...) {
                SetWindowDisplayAffinity(hwnd, WDA_NONE); captureExcluded = true; borderOverlay.destroy();
                if (std::exchange(hiddenForCapture, false) && hwnd) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                stage = Stage::Setup; control.reset(); layout(); throw;
            }
            clock.arm(33); return;
        case Action::Parent: files.parent(); layout(); return;
        case Action::Accept: accept(); return;
        case Action::Cancel:
            if (stage == Stage::Files) { leaveFiles(); return; }
            if (stage == Stage::Countdown) { clock.cancel(); stage = Stage::Setup; layout(); return; }
            [[fallthrough]];
        case Action::Stop: stop(); return;
        case Action::Close:
            if (stage == Stage::Setup && appendingTake && appendBaseClip) {
                clip = std::move(appendBaseClip); edit = std::move(appendBaseEdit); appendingTake = false;
                stage = Stage::Editor; layout(); requestPreview(true); return;
            }
            if (stage == Stage::Editor && hasUnsavedEdits && !confirmingClose && IsWindowVisible(hwnd)) {
                confirmingClose = true; notice = std::wstring(tr(Sid::UnsavedEscConfirm));
                ShowGlobalToast(notice, {ToastTone::Warning}); invalidate(); return;
            }
            dismiss(); return;
        case Action::Pause:
            if (control) {
                control->set(!control->paused);
                if (control->paused) { clock.cancel(); level = 0.f; lastMeterTick = 0; }
                else { lastMeterTick = GetTickCount64(); clock.arm(33); }
                syncBorder(); layout();
            }
            return;
        case Action::Listen:
            if (clip && clip->audio) { listen = !listen; if (stage == Stage::Editor) { editorRebuildControls(*this); invalidate(); } }
            return;
        case Action::StepBack:
        case Action::StepFwd:
            if (stage == Stage::Editor && clip && edit.length() > 0) {
                const int step = std::max(1, int(std::lround(edit.frameRate * 0.2)));
                playhead = std::clamp(playhead + (action == Action::StepBack ? -step : step), edit.first, std::max(edit.first, edit.end - 1));
                editorSyncSelectedClip(*this); editorRebuildControls(*this);
                requestPreview(false); updateTitle(true); invalidate();
            }
            return;
        case Action::Undo:
        case Action::Redo:
            if (stage == Stage::Editor && (action == Action::Undo ? undo() : redo())) {
                editorRebuildControls(*this); requestPreview(true); updateTitle(true); invalidate();
            }
            return;

        case Action::CopyClip:
            if (stage == Stage::Editor) {
                waitStagingReady();
                if (editorCopyOutputFile(*this) && IsWindowVisible(hwnd)) ShowGlobalToast(tr(Sid::CopiedClip), {ToastTone::Success});
            }
            return;
        case Action::OpenFolder:
            if (stage == Stage::Editor) { waitStagingReady(); (void)editorOpenStagedFolder(*this); }
            return;
        case Action::ExportMenu:
            if (stage == Stage::Editor) { formatMenuOpen = !formatMenuOpen; speedMenuOpen = false; activeDrawer = DrawerTab::None; editorRebuildControls(*this); invalidate(); }
            return;
        case Action::SpeedMenu:
            if (stage == Stage::Editor) { speedMenuOpen = !speedMenuOpen; formatMenuOpen = false; activeDrawer = DrawerTab::None; editorRebuildControls(*this); invalidate(); }
            return;
        case Action::ChoosePath: if (stage == Stage::Editor) { editorCloseFloatingOverlays(*this); openFilesStage(primaryExportAction); } return;
        case Action::PinTop: if (stage == Stage::Editor) { editorPinned = !editorPinned; applyPinTopmost(); editorRebuildControls(*this); invalidate(); } return;
        case Action::MinimizeWin: minimizeEditor(); return;
        case Action::ToggleDrawerClip: case Action::ToggleDrawerCamera: case Action::ToggleDrawerCanvas:
        case Action::ToggleDrawerAspect: case Action::ToggleDrawerSub:
            if (stage == Stage::Editor) {
                const DrawerTab tab = action == Action::ToggleDrawerClip ? DrawerTab::Clip
                                    : action == Action::ToggleDrawerCamera ? DrawerTab::Camera
                                    : action == Action::ToggleDrawerCanvas ? DrawerTab::Canvas
                                    : action == Action::ToggleDrawerAspect ? DrawerTab::Aspect : DrawerTab::Subtitle;
                activeDrawer = (activeDrawer == tab) ? DrawerTab::None : tab;
                formatMenuOpen = speedMenuOpen = false;
                editorRebuildControls(*this); invalidate();
            }
            return;
        case Action::AppendRecord:
            if (stage == Stage::Editor && clip && !appendingTake) {
                pendingExport.reset(); previewWorker.quiesce(); waitStagingReady();
                appendBaseClip = std::move(clip); appendBaseEdit = edit;
                edit.frameRate = appendBaseClip->frameRate; appendingTake = true;
                stage = Stage::Setup; layout();
            }
            return;
        case Action::Zoom:
            if (stage == Stage::Setup) { edit.zoom = !edit.zoom; layout(); return; }
            pushUndo(); edit.zoom = !edit.zoom; break;
        case Action::Tilt: pushUndo(); edit.zoom = true; edit.tilt = !edit.tilt; break;
        case Action::Factor: pushUndo(); edit.zoom = true; edit.factor = edit.factor == 1.85 ? 2.2 : edit.factor == 2.2 ? 1.5 : 1.85; break;
        case Action::ZoomPresetGentle: pushUndo(); edit.zoom = true; edit.factor = 1.35; break;
        case Action::ZoomPresetStd: pushUndo(); edit.zoom = true; edit.factor = 1.85; break;
        case Action::ZoomPresetClose: pushUndo(); edit.zoom = true; edit.factor = 2.25; break;
        case Action::ToggleRipples: pushUndo(); edit.ripples = !edit.ripples; break;
        case Action::Canvas:
            pushUndo();
            if (!edit.canvas) { edit.canvas = true; edit.theme = 0; }
            else if (++edit.theme == 8) { edit.canvas = false; edit.theme = 0; }
            break;
        case Action::AspectAuto:
        case Action::Aspect16x9:
        case Action::Aspect4x3:
            pushUndo(); edit.aspectMode = action == Action::Aspect16x9 ? 1 : action == Action::Aspect4x3 ? 2 : 0; break;
        case Action::ResetCanvas:
            pushUndo(); edit.canvas = true; edit.theme = 0; edit.canvasInset = 1.0; edit.canvasScale = 1.0; edit.aspectMode = 0; break;
        case Action::ToggleSrtOverlay: pushUndo(); edit.subtitlesEnabled = !edit.subtitlesEnabled; break;
        case Action::ClearSrt: if (!edit.cues.empty()) { pushUndo(); edit.cues.clear(); } break;
        case Action::Split:
            if (clip) {
                pushUndo();
                if (!edit.split(playhead)) { undoStack.pop_back(); return; }
                editorSyncSelectedClip(*this); bars.clear(); levels.clear();
            }
            break;
        case Action::TrimHead:
        case Action::TrimTail:
            if (clip) {
                pushUndo();
                int nextPh = playhead;
                const bool ok = (action == Action::TrimHead) ? edit.trimHeadTo(playhead, &nextPh) : edit.trimTailTo(playhead, &nextPh);
                if (!ok) { undoStack.pop_back(); return; }
                playhead = nextPh; editorSyncSelectedClip(*this); bars.clear(); levels.clear();
            }
            break;
        case Action::Delete:
            if (clip) {
                if (edit.clips.size() <= 1 || edit.activeCount() <= 1) { notice = std::wstring(tr(Sid::SplitBeforeDelete)); invalidate(); return; }
                pushUndo();
                int spliceFrame = playhead, targetIdx = selectedClipIndex;
                if (targetIdx < 0 || targetIdx >= int(edit.clips.size()) || edit.clips[size_t(targetIdx)].deleted) targetIdx = edit.clipIndexAtOutput(playhead);
                const bool changed = (targetIdx >= 0) ? edit.rippleDelete(targetIdx, &spliceFrame) : edit.rippleDeleteAt(playhead, &spliceFrame);
                if (!changed) { undoStack.pop_back(); return; }
                playhead = std::clamp(spliceFrame, edit.first, std::max(edit.first, edit.end - 1));
                editorSyncSelectedClip(*this); bars.clear(); levels.clear();
            }
            break;
        case Action::Reset:
            if (clip) {
                pushUndo(); edit.clips.clear(); edit.trim(0, clip->count(), clip->count());
                playhead = std::clamp(playhead, edit.first, std::max(edit.first, edit.end - 1));
                selectedClipIndex = 0;
                bars.clear(); levels.clear();
            }
            break;
        case Action::Speed: case Action::Speed05: case Action::Speed10: case Action::Speed15: case Action::Speed20:
            if (clip) {
                speedMenuOpen = false;
                int idx = selectedClipIndex;
                if (idx < 0 || idx >= int(edit.clips.size()) || edit.clips[size_t(idx)].deleted)
                    idx = edit.clipIndexAtOutput(playhead);
                if (idx < 0 || idx >= int(edit.clips.size())) return;
                pushUndo();
                const int src = edit.source(playhead), s0 = edit.source(edit.first), s1 = edit.source(std::max(edit.first, edit.end - 1));
                auto& seg = edit.clips[size_t(idx)];
                if (action == Action::Speed05) seg.setSpeed(1, 2);
                else if (action == Action::Speed10) seg.setSpeed(1, 1);
                else if (action == Action::Speed15) seg.setSpeed(3, 2);
                else if (action == Action::Speed20) seg.setSpeed(2, 1);
                else {
                    const double cur = seg.speedFactor();
                    if (cur < 0.75) seg.setSpeed(1, 1); else if (cur < 1.25) seg.setSpeed(3, 2);
                    else if (cur < 1.75) seg.setSpeed(2, 1); else seg.setSpeed(1, 2);
                }
                edit.trim(edit.output(s0), edit.output(s1) + 1, clip->count());
                playhead = std::clamp(edit.output(src), edit.first, std::max(edit.first, edit.end - 1));
                editorSyncSelectedClip(*this);
                bars.clear(); levels.clear();
            }
            break;
        case Action::Mp4: case Action::Hevc: case Action::WebM: case Action::ChatGif: case Action::Gif: case Action::Webp:
            editorCloseFloatingOverlays(*this); primaryExportAction = action; dialog(action); return;
        case Action::SaveSrt: case Action::Srt: editorCloseFloatingOverlays(*this); dialog(action); return;
        default: return;
        }
        if (stage == Stage::Editor) { editorRebuildControls(*this); requestPreview(true); updateTitle(true); invalidate(); }
        else layout();
    }

    LRESULT message(UINT msg, WPARAM wp, LPARAM lp) {
        const float x = GET_X_LPARAM(lp) / scale, y = GET_Y_LPARAM(lp) / scale;
        LRESULT editorOut = 0;
        if (stage == Stage::Editor) {
            if ((msg == WM_IME_STARTCOMPOSITION || msg == WM_IME_COMPOSITION || msg == WM_IME_ENDCOMPOSITION) &&
                editorHandleIme(*this, msg, wp, lp, editorOut)) return editorOut;
            if ((msg == WM_NCHITTEST || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_RBUTTONDOWN ||
                 msg == WM_RBUTTONUP || msg == WM_LBUTTONDBLCLK || msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE ||
                 msg == WM_MOUSEWHEEL || msg == WM_CAPTURECHANGED) &&
                editorHandleMouse(*this, msg, wp, lp, editorOut)) return editorOut;
            if ((msg == WM_KEYDOWN || msg == WM_CHAR) && editorHandleKey(*this, msg, wp, lp, editorOut)) return editorOut;
        }
        switch (msg) {
        case WM_NCCALCSIZE: if (editorWindowChrome && wp == TRUE) return 0; break;
        case WM_SYSCOMMAND: if ((wp & 0xFFF0) == SC_MINIMIZE && stage == Stage::Editor) pause(); break;
        case WM_PAINT: {
            PAINTSTRUCT ps{}; BeginPaint(hwnd, &ps);
            bool retry = false;
            try { paint(); } catch (...) { trim(); retry = true; }
            EndPaint(hwnd, &ps);
            if (retry && !retried) invalidate();
            else if (retry && IsWindowVisible(hwnd)) ShowGlobalToast(tr(Sid::DrawFailed), {ToastTone::Error});
            retried = retry; return 0;
        }
        case refresh:
            if (!clock.current(wp)) return 0;
            if (stage == Stage::Countdown) {
                auto now = GetTickCount64();
                if (now >= deadline) act(Action::Skip);
                else { invalidate(); clock.arm(int64_t(std::min<ULONGLONG>(1000, deadline - now))); }
            } else if (playing) {
                tick();
                if (playing)
                    clock.arm((int64_t(playhead - initialFrame + 1) * 1000 + edit.frameRate - 1) / edit.frameRate -
                              int64_t(GetTickCount64() - started));
            } else if (stage == Stage::Editor && toggleFeedbackTick) {
                if (GetTickCount64() - toggleFeedbackTick >= 320) toggleFeedbackTick = 0;
                else clock.arm(33);
                invalidate();
            } else if (stage == Stage::Recording) {
                invalidate();
                if (control && !control->paused) clock.arm(33);
            } else if (stage == Stage::Export) {
                invalidate(); clock.arm(200);
            }
            return 0;
        case previewReady: onPreviewReady(wp); return 0;
        case stagingReady: onStagingReady(wp); return 0;
        case thumbStripReady: onThumbStripReady(wp); return 0;
        case WM_KILLFOCUS:
            tip.Hide(); files.hover = hover = pressed = -1; drag = 0; editorDrag = EditorDrag::None;
            if (renamingTitle || editingSubtitle) editorCancelInlineEdit(*this, false);
            if (GetCapture() == hwnd) ReleaseCapture();
            invalidate(); return 0;
        case WM_SETFOCUS: invalidate(); return 0;
        case appearance: case WM_SETTINGCHANGE: case WM_DPICHANGED:
            if (msg == appearance) overrideTheme = nullptr;
            if (msg == WM_SETTINGCHANGE) RefreshSystemThemeIfNeeded();
            d2dCache.resetFonts(); for (auto& f : choiceFonts) f.Reset();
            trim();
            if (writer) {
                if (stage == Stage::Editor && msg != WM_DPICHANGED) { editorRebuildControls(*this); invalidate(); }
                else layout();
                syncBorder();
            }
            return 0;
        case WM_NCHITTEST: {
            if (stage == Stage::Selecting) return HTCLIENT;
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; ScreenToClient(hwnd, &p);
            const float dipX = p.x / scale, dipY = p.y / scale;
            return (hit(dipX, dipY) < 0 && (timerBar() || dipY < 46.f || dipY > height - 30.f)) ? HTCAPTION : HTCLIENT;
        }
        case WM_ERASEBKGND: return 1;
        case WM_CLOSE:
            if (stage == Stage::Files) { leaveFiles(); return 0; }
            if (stage == Stage::Selecting) { selectRegion(false); return 0; }
            if (stage == Stage::Countdown) { act(Action::Cancel); return 0; }
            if (stage == Stage::Recording || stage == Stage::Export) stop();
            else if (stage != Stage::Stopping) act(Action::Close);
            return 0;
        case WM_DESTROY: release(); lastTitle.clear(); return 0;
        case WM_NCDESTROY: {
            auto window = hwnd; SetWindowLongPtrW(window, GWLP_USERDATA, 0); hwnd = nullptr;
            return DefWindowProcW(window, msg, wp, lp);
        }
        case completed: if (wp == generation && wp == finished.load()) complete(); return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && stage == Stage::Editor && editorHandleCursor(*this, lp)) return TRUE;
            if (stage == Stage::Selecting) { SetCursor(LoadCursorW(nullptr, IDC_CROSS)); return TRUE; }
            break;

        case WM_MOUSEWHEEL:
            if (stage == Stage::Files) { files.scroll(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -3 : 3); invalidate(); }
            return 0;
        case WM_CHAR:
            if (stage == Stage::Files) {
                const bool hadOv = !files.confirmOverwrite.empty();
                files.character(wchar_t(wp));
                if (hadOv && files.confirmOverwrite.empty()) layout(); else invalidate();
            }
            return 0;
        case WM_LBUTTONDOWN:
            keyboard = false; tip.Hide();
            if (stage == Stage::Files && y >= 62.f) {
                const bool hadOv = !files.confirmOverwrite.empty();
                if (y >= 273.f && y < 310.f) { files.replace = true; files.index = -1; }
                files.choose(files.row(y));
                if (hadOv && files.confirmOverwrite.empty()) layout(); else invalidate();
                return 0;
            }
            if ((pressed = hit(x, y)) >= 0) {
                focus = pressed; pressedSecond = buttons[pressed].second(x);
                SetCapture(hwnd); invalidate();
            }
            return 0;
        case WM_MOUSEMOVE: {
            if (stage == Stage::Files && files.hover != files.row(y)) { files.hover = files.row(y); invalidate(); }
            const int i = hit(x, y);
            const bool second = i >= 0 && buttons[i].segmented() && buttons[i].second(x);
            if (i != hover || second != hoverSecond) {
                hoverSecond = second; keyboard = false; hover = i; tooltip(i, true);
                TRACKMOUSEEVENT ev{sizeof(ev), TME_LEAVE, hwnd, 0}; TrackMouseEvent(&ev);
                invalidate();
            }
            return 0;
        }
        case WM_MOUSELEAVE: tip.Hide(); files.hover = hover = -1; invalidate(); return 0;
        case WM_CAPTURECHANGED: pressed = -1; drag = 0; invalidate(); return 0;
        case WM_LBUTTONUP: {
            const int i = pressed; drag = 0; pressed = -1;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (i >= 0 && i == hit(x, y)) {
                const auto& b = buttons[i];
                if (!b.segmented() || (pressedSecond == b.second(x) && pressedSecond != b.active)) act(b.action);
                else invalidate();
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) return (lp & (1LL << 30)) ? 0 : message(WM_CLOSE, 0, 0);
            if (buttons.empty()) return 0;
            if (stage == Stage::Files && wp != VK_TAB) {
                if (wp == VK_RETURN) {
                    if (!(lp & (1LL << 30))) act(keyboard ? buttons[focus].action : Action::Accept);
                } else {
                    const bool hadOv = !files.confirmOverwrite.empty();
                    keyboard = false; tip.Hide(); files.key(wp);
                    if (hadOv && files.confirmOverwrite.empty()) layout(); else invalidate();
                }
                return 0;
            }
            if (wp == VK_TAB) {
                const int n = int(buttons.size());
                focus = (focus + n + (GetKeyState(VK_SHIFT) < 0 ? -1 : 1)) % n;
                keyboard = true; tooltip(focus, false); invalidate();
            } else if ((wp == VK_RETURN || wp == VK_SPACE) && !(lp & (1LL << 30))) {
                act(buttons[focus].action);
            }
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    static LRESULT CALLBACK proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        auto* s = reinterpret_cast<Studio*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            s = static_cast<Studio*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            s->hwnd = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
        }
        if (!s) return DefWindowProcW(window, msg, wp, lp);
        try { return s->message(msg, wp, lp); }
        catch (...) { s->notice = tr(Sid::OperationFailed); s->invalidate(); return 0; }
    }

    Status summon(const Summon& cmd) {
        auto payload = cmd.payload;
        if (payload.starts_with("theme ")) {
            payload.remove_prefix(6);
            auto split = payload.find(' ');
            if (split == payload.npos) return Status::InvalidArgument;
            auto a = payload.substr(0, split), m = payload.substr(split + 1);
            if ((a != "clay" && a != "blue") || (m != "light" && m != "dark" && m != "system"))
                return Status::InvalidArgument;
            overrideTheme = &GetThemeTokens(a == "clay" ? ThemeAccent::Clay : ThemeAccent::Blue,
                m == "light" ? ThemeMode::Light : m == "dark" ? ThemeMode::Dark : ThemeMode::System, QuerySystemDarkMode());
            d2dCache.resetFonts(); for (auto& f : choiceFonts) f.Reset();
            trim();
            if (hwnd) {
                if (stage == Stage::Editor) { editorRebuildControls(*this); invalidate(); } else layout();
                syncBorder();
            }
            return Status::Ok;
        }
        if (payload == "pause" || payload == "resume") {
            if (stage != Stage::Recording) return Status::Busy;
            if (control && control->paused != (payload == "pause")) act(Action::Pause);
            return Status::Ok;
        }
        if (payload == "stop") { if (stage != Stage::Recording) return Status::Busy; stop(); return Status::Ok; }
        if (!payload.empty() && payload != "show") return Status::InvalidArgument;
        if (!hwnd) {
            WNDCLASSW wc{}; wc.style = CS_DBLCLKS; wc.lpfnWndProc = proc;
            wc.hInstance = GetModuleHandleW(nullptr); wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.lpszClassName = windowClass;
            if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return Status::Failed;
            POINT point{}; GetCursorPos(&point); MONITORINFO info{sizeof(info)};
            if (!GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTOPRIMARY), &info)) return Status::Failed;
            full = monitor = info.rcMonitor;
            check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(writer.GetAddressOf())));
            if (!CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, windowClass, tr(Sid::StudioTitle).data(), WS_POPUP,
                monitor.left, monitor.top, 1, 1, nullptr, nullptr, wc.hInstance, this)) { release(); return Status::Failed; }
            subscription = SubscribeAppearanceWindow(hwnd, appearance);
            ImmAssociateContextEx(hwnd, nullptr, 0);
            BOOL noAnim = TRUE;
            DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &noAnim, sizeof noAnim);
            try { clock.open(hwnd); } catch (...) { dismiss(); throw; }
        }
        owner = cmd.tool;
        if (stage == Stage::Setup) { edit.canvas = edit.zoom = owner == ToolId::AutoZoom; layout(); }
        else if (stage == Stage::Editor) {
            if (owner == ToolId::AutoZoom && !edit.zoom) {
                pushUndo(); edit.zoom = true; editorRebuildControls(*this); requestPreview(true); invalidate();
            }
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        } else layout();
        const bool inactive = !inputDesktopAvailable();
        ShowWindow(hwnd, inactive ? SW_SHOWNOACTIVATE : SW_SHOW);
        if (!inactive && hwnd) SetForegroundWindow(hwnd);
        syncBorder();
        return Status::Ok;
    }
};

struct Adapter final : IToolModule {
    std::shared_ptr<Studio> studio;
    ToolId id;
    Adapter(std::shared_ptr<Studio> s, ToolId key) : studio(std::move(s)), id(key) {}
    Status OnSummon(const Summon& cmd) noexcept override {
        try { return studio->summon(cmd); }
        catch (...) { if (!studio->hwnd) studio->release(); return Status::Failed; }
    }
    void OnDismiss() noexcept override { if (studio->owner == id) studio->dismiss(); }
    void OnTrimMemory(TrimLevel level) noexcept override {
        if (studio->owner != id) return;
        if (studio->control) { studio->control->trimRequested = true; SetEvent(studio->control->changed); }
        if (studio->stage == Stage::Recording || studio->stage == Stage::Stopping ||
            studio->stage == Stage::Export || studio->stage == Stage::Files ||
            studio->previewWorker.isBusy()) {
            studio->surface.TrimGraphicsMemory(); return;
        }
        if (studio->stage == Stage::Editor) {
            if (studio->playing || studio->previewWorker.isBusy()) { studio->surface.TrimGraphicsMemory(); return; }
            if (studio->clip) studio->clip->trimDecoder();
            studio->previewWorker.trimRenderer();
            studio->surface.TrimGraphicsMemory();
            if (level == TrimLevel::Critical && (!IsWindowVisible(studio->hwnd) || IsIconic(studio->hwnd))) {
                studio->trim(); Pixels{}.swap(studio->display); studio->displayW = studio->displayH = 0;
            }
            return;
        }
        studio->trim(); Pixels{}.swap(studio->display); studio->displayW = studio->displayH = 0;
        if (studio->clip && !studio->previewWorker.isBusy()) {
            studio->clip->trimDecoder();
            studio->previewWorker.trimRenderer();
        }
    }
    void OnPowerStateChange(PowerState state) noexcept override {
        if (state == PowerState::Suspend && studio->owner == id) {
            if (studio->playing) try { studio->pause(); } catch (...) { studio->dismiss(); }
            if (studio->stage == Stage::Countdown) try { studio->act(Action::Cancel); } catch (...) { studio->dismiss(); }
            if (studio->stage == Stage::Recording) try { studio->stop(); } catch (...) { studio->dismiss(); }
        }
    }
};
} // namespace

Status registerSession(CommandBus& bus, Source source) noexcept {
    try {
        if (!source) return Status::InvalidArgument;
        auto state = std::make_shared<Studio>(source);
        auto first = std::make_unique<Adapter>(state, ToolId::Recorder);
        auto second = std::make_unique<Adapter>(state, ToolId::AutoZoom);
        auto status = bus.Register(ToolId::Recorder, std::move(first));
        if (status != Status::Ok) return status;
        status = bus.Register(ToolId::AutoZoom, std::move(second));
        if (status != Status::Ok) (void)bus.Unregister(ToolId::Recorder);
        return status;
    } catch (...) { return Status::Failed; }
}
Status Register(CommandBus& bus) noexcept { return registerSession(bus, recordMonitor); }
} // namespace coop::capture_studio
