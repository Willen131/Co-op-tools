#pragma once
// Purpose: Event-driven Win32 PhotoViewer app controller (zero WM_TIMER).
// Entry: ViewerApp::run.
// Layer: L5 ui_host
// Thread: UI-Thread owns HWND, D2D renderer and state; worker pool & waker post back.
// Ownership: RAII VSyncClock, DeadlineWaker, ViewerDecodePool and ComPtr.
// License: GPL-3.0

#include <windows.h>
#include <shellapi.h>
#include <coop/platform_win.h>
#include <coop/ui_d2d/Acrylic.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "viewer_cache.h"
#include "viewer_constants.h"
#include "viewer_ipc.h"
#include "viewer_renderer.h"
#include "viewer_types.h"

namespace coop::viewer {

struct InitialWindowRect {
    int x = 0;
    int y = 0;
    int width = 1040;
    int height = 680;
};

[[nodiscard]] inline InitialWindowRect compute_initial_window_rect(const RECT& workAreaPx, UINT dpi) noexcept {
    const UINT safeDpi = (dpi >= 48u && dpi <= 480u) ? dpi : 96u;
    const float scale = static_cast<float>(safeDpi) / 96.0f;
    const int workW = (std::max)(1, static_cast<int>(workAreaPx.right - workAreaPx.left));
    const int workH = (std::max)(1, static_cast<int>(workAreaPx.bottom - workAreaPx.top));
    const int wantW = static_cast<int>(std::lround(1040.0f * scale));
    const int wantH = static_cast<int>(std::lround(680.0f * scale));
    const int minW = (std::min)(workW, static_cast<int>(std::lround(kWindowedMinWidthDip * scale)));
    const int minH = (std::min)(workH, static_cast<int>(std::lround(kWindowedMinHeightDip * scale)));
    const int capW = (std::min)(workW, (std::max)(minW, static_cast<int>(std::floor(float(workW) * kWindowedMaxWorkareaRatio))));
    const int capH = (std::min)(workH, (std::max)(minH, static_cast<int>(std::floor(float(workH) * kWindowedMaxWorkareaRatio))));
    const int winW = std::clamp(wantW, minW, capW);
    const int winH = std::clamp(wantH, minH, capH);
    return InitialWindowRect{workAreaPx.left + (workW - winW) / 2, workAreaPx.top + (workH - winH) / 2, winW, winH};
}

class ViewerApp {
public:
    explicit ViewerApp(const ViewerOptions& opts);
    ~ViewerApp();
    ViewerApp(const ViewerApp&) = delete;
    ViewerApp& operator=(const ViewerApp&) = delete;

    [[nodiscard]] int run(HINSTANCE hInst, int showCmd) noexcept;

private:
    friend struct ViewerAppTests;
    using Clock = std::chrono::steady_clock;
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept;
    static void vsync_cb(void* ctx) noexcept;

    void release_runtime() noexcept;
    LRESULT handle_msg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept;
    void open_path(std::wstring_view path, bool rescanSiblings) noexcept;
    void navigate_to(size_t index, bool isCrossfade) noexcept;
    void request_thumbs_around(size_t center) noexcept;
    void execute_action(ToolbarAction action) noexcept;
    void handle_keydown(UINT vk) noexcept;
    void handle_wheel(short delta, POINT ptClient) noexcept;
    void move_canvas(float dx, float dy) noexcept;
    void handle_context_menu(POINT ptScreen) noexcept;
    void on_vsync() noexcept;
    void on_wake() noexcept;
    void schedule_next_wake() noexcept;
    [[nodiscard]] bool is_suspended() const noexcept;
    void enter_suspended() noexcept;
    void exit_suspended() noexcept;
    [[nodiscard]] IDWriteFactory* ensure_dwrite_factory() noexcept;
    void dispatch_ipc_async(ToolbarAction action, std::wstring path) noexcept;
    void stop_ipc_worker() noexcept;
    void apply_appearance(const coop::ui_d2d::AppearanceState& ap) noexcept;
    void start_appearance_sync() noexcept;
    void stop_appearance_sync() noexcept;
    void sync_theme_backdrop() noexcept;
    void render_now() noexcept;
    void show_toast(std::wstring msg) noexcept;
    void update_layout() noexcept;
    void write_smoke_report(int exitCode) const noexcept;
    void set_window_mode(bool fullscreen) noexcept;
    void fit_image_to_view(bool immediate) noexcept;
    [[nodiscard]] bool current_image_matches(const std::shared_ptr<DecodedImage>& target,
                                              std::wstring_view path, uint64_t generation) const noexcept;
    void copy_current_image() noexcept;
    struct ClipboardOps {
        decltype(&::OpenClipboard) open = &::OpenClipboard;
        decltype(&::EmptyClipboard) empty = &::EmptyClipboard;
        decltype(&::SetClipboardData) set = &::SetClipboardData;
        decltype(&::CloseClipboard) close = &::CloseClipboard;
        decltype(&::GlobalAlloc) alloc = &::GlobalAlloc;
        decltype(&::GlobalLock) lock = &::GlobalLock;
    };
    void copy_current_path(const ClipboardOps& clipboard) noexcept;
    using SaveDialog = std::function<bool(HWND, wchar_t*, DWORD)>;
    using PngWriter = std::function<bool(std::wstring_view, const ImageFrame&)>;
    using ConfirmDialog = std::function<coop::ui_d2d::AcrylicConfirmResult(const coop::ui_d2d::AcrylicConfirmRequest&)>;
    using Recycler = std::function<int(SHFILEOPSTRUCTW&)>;
    using FileStampProbe = std::function<std::optional<FileStamp>(std::wstring_view)>;
    void save_current_frame() noexcept;
    void save_current_frame(const SaveDialog& dialog, const PngWriter& write) noexcept;
    void delete_current_to_recycle_bin() noexcept;
    void delete_current_to_recycle_bin(const ConfirmDialog& confirm, const Recycler& recycle,
                                       const FileStampProbe& probe) noexcept;
    void open_file_dialog() noexcept;
    void begin_close() noexcept;

    ViewerOptions opts_;
    HWND hwnd_ = nullptr;
    std::atomic<HWND> vsyncHwnd_{nullptr};
    bool closing_ = false;
    std::unique_ptr<ViewerRenderer> renderer_;
    std::unique_ptr<coop::platform_win::VSyncClock> vsync_;
    ViewerDecodePool pool_;
    DeadlineWaker waker_;

    UINT dpi_ = 96;
    float viewW_ = 960.0f;
    float viewH_ = 640.0f;
    bool isFullscreen_ = false;
    WINDOWPLACEMENT savedPlacement_{sizeof(WINDOWPLACEMENT)};
    coop::ui_d2d::ThemeAccent accent_ = coop::ui_d2d::ThemeAccent::Clay;
    coop::ui_d2d::ThemeMode themeMode_ = coop::ui_d2d::ThemeMode::System;
    coop::ui_d2d::ResolvedThemeMode mode_ = coop::ui_d2d::ResolvedThemeMode::Light;
    coop::ui_d2d::AppearanceSubscription appearanceSub_;
    coop::ui_d2d::AppearanceFileWatcher appearanceWatcher_;
    bool isLoading_ = false;
    float loadingAlpha_ = 0.0f;
    float loadingPhase_ = 0.0f;
    Clock::time_point loadingShowAfter_{};
    bool hudVisible_ = true;
    bool showInfo_ = false;
    bool isSlideshow_ = false;
    bool isPanorama_ = false;
    bool animPlaying_ = true;
    float animSpeed_ = 1.0f;
    size_t animFrameIdx_ = 0;

    std::vector<std::wstring> siblings_;
    size_t currentIdx_ = 0;
    uint64_t activeGen_ = 0;
    uint64_t siblingScanGen_ = 0;
    std::wstring pendingTargetPath_;
    std::shared_ptr<DecodedImage> image_;
    std::shared_ptr<DecodedImage> prevImage_;
    std::unordered_map<std::wstring, std::shared_ptr<ThumbnailBitmap>> thumbs_;

    float zoom_ = 1.0f, targetZoom_ = 1.0f;
    float panX_ = 0.0f, panY_ = 0.0f, targetPanX_ = 0.0f, targetPanY_ = 0.0f;
    float rotDeg_ = 0.0f, targetRotDeg_ = 0.0f;
    float flipX_ = 1.0f, targetFlipX_ = 1.0f;
    float flipY_ = 1.0f, targetFlipY_ = 1.0f;
    float openAlpha_ = 1.0f, openScale_ = 1.0f;
    float crossfade_ = 1.0f;
    float panoYaw_ = 0.0f, panoPitch_ = 0.0f, panoFov_ = 75.0f;
    bool dragging_ = false;
    POINT dragLast_{};
    Clock::time_point dragSample_{};
    float velocityX_ = 0.0f, velocityY_ = 0.0f; // DIP/s
    bool trackingMouse_ = false;
    ToolbarAction hoveredAction_ = ToolbarAction::None;
    bool hoveredClose_ = false;
    ViewerLayout layout_;
    std::wstring errorTitle_, errorDetail_, toastText_;
    Clock::time_point lastTick_{Clock::now()};
    Clock::time_point zoomBadgeUntil_{};
    Clock::time_point toastUntil_{};
    Clock::time_point nextAnimFrame_{};
    Clock::time_point nextSlide_{};
    bool animActive_ = false;
    bool smokeReported_ = false;
    bool isMinimized_ = false;
    bool isHidden_ = false;
    Clock::time_point suspendedAt_{};
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    coop::foundation::UniqueHandle ipcCancelEvent_;
    std::thread ipcThread_;
    std::atomic<bool> ipcInFlight_{false};
    std::mutex ipcMtx_;
    std::deque<IpcDispatchResult> ipcResults_;
};

} // namespace coop::viewer
