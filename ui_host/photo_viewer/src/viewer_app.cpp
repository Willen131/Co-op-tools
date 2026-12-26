// Purpose: Implements DeadlineWaker and ViewerApp window lifecycle.
// Entry: ViewerApp::run.
// Layer: L5 ui_host
// Thread: UI-Thread owns window & state; DeadlineWaker sleeps when idle.
// Ownership: RAII cleanup of menu, threads, COM and handles.
// License: GPL-3.0

#include "viewer_app.h"
#include "decoder_dispatch.h"
#include "decoder_wic.h"
#include "viewer_constants.h"
#include "viewer_folder.h"
#include "viewer_ipc.h"
#include "viewer_math.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace coop::viewer {

namespace {

bool detect_system_dark_mode() noexcept {
    return coop::ui_d2d::QuerySystemDarkMode();
}

std::wstring resolve_appearance_file(const ViewerOptions& opts) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!opts.appearanceFile.empty()) return opts.appearanceFile;
    if (const DWORD n = GetEnvironmentVariableW(L"COOP_PORTABLE_DIR", nullptr, 0); n > 1) {
        std::wstring envDir(n - 1, L'\0');
        if (GetEnvironmentVariableW(L"COOP_PORTABLE_DIR", envDir.data(), n) == n - 1) {
            const fs::path base(envDir);
            return (fs::is_regular_file(base / L"portable.flag", ec) ? (base / L"data") : base) / L"appearance.txt";
        }
    }
    wchar_t exeBuf[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exeBuf, static_cast<DWORD>(std::size(exeBuf))) > 0) {
        const fs::path exeDir = fs::path(exeBuf).parent_path();
        if (fs::is_regular_file(exeDir / L"portable.flag", ec)) {
            return exeDir / L"data" / L"appearance.txt";
        }
    }
    if (opts.smokeTest) return {};
    if (const DWORD n = GetEnvironmentVariableW(L"APPDATA", nullptr, 0); n > 1) {
        std::wstring appData(n - 1, L'\0');
        if (GetEnvironmentVariableW(L"APPDATA", appData.data(), n) == n - 1) {
            return (fs::path(appData) / L"CoopTools" / L"appearance.txt").wstring();
        }
    }
    return {};
}

UINT query_monitor_dpi(HMONITOR mon) noexcept {
    if (mon) {
        using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        if (HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            UINT dx = 0, dy = 0;
            const auto fn = reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"));
            const bool ok = fn && SUCCEEDED(fn(mon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0;
            FreeLibrary(shcore);
            if (ok) return dx;
        }
    }
    const UINT sys = GetDpiForSystem();
    return sys ? sys : 96u;
}

} // namespace

ViewerApp::ViewerApp(const ViewerOptions& opts) : opts_(opts) {
    accent_ = opts.accent;
    themeMode_ = opts.explicitMode
        ? (opts.darkMode ? coop::ui_d2d::ThemeMode::Dark : coop::ui_d2d::ThemeMode::Light)
        : coop::ui_d2d::ThemeMode::System;
    mode_ = opts.explicitMode
        ? (opts.darkMode ? coop::ui_d2d::ResolvedThemeMode::Dark : coop::ui_d2d::ResolvedThemeMode::Light)
        : (detect_system_dark_mode() ? coop::ui_d2d::ResolvedThemeMode::Dark : coop::ui_d2d::ResolvedThemeMode::Light);
    showInfo_ = opts.showInfo;
    isSlideshow_ = opts.slideshow;
}

ViewerApp::~ViewerApp() {
    vsyncHwnd_.store(nullptr, std::memory_order_release);
    pool_.set_notify_hwnd(nullptr);
    waker_.set_hwnd(nullptr);
    stop_appearance_sync();
    stop_ipc_worker();
    waker_.stop();
    vsync_.reset();
    pool_.stop();
    renderer_.reset();
    dwrite_.Reset();
}

int ViewerApp::run(HINSTANCE hInst, int showCmd) noexcept try {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &ViewerApp::wnd_proc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 1;

    POINT cursor{};
    HMONITOR mon = GetCursorPos(&cursor)
        ? MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST)
        : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    RECT workArea{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (mon && GetMonitorInfoW(mon, &mi)) workArea = mi.rcWork;
    const UINT targetDpi = query_monitor_dpi(mon);
    const InitialWindowRect initRc = compute_initial_window_rect(workArea, targetDpi);
    hwnd_ = CreateWindowExW(
        WS_EX_ACCEPTFILES, kWindowClass, kWindowTitle, WS_OVERLAPPEDWINDOW,
        initRc.x, initRc.y, initRc.width, initRc.height,
        nullptr, nullptr, hInst, this);
    if (!hwnd_) return 1;

    dpi_ = GetDpiForWindow(hwnd_);
    if (dpi_ == 0) dpi_ = targetDpi ? targetDpi : 96u;
    if (dpi_ != targetDpi) {
        const InitialWindowRect adj = compute_initial_window_rect(workArea, dpi_);
        SetWindowPos(hwnd_, nullptr, adj.x, adj.y, adj.width, adj.height, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    viewW_ = static_cast<float>(rc.right - rc.left) * 96.0f / static_cast<float>(dpi_);
    viewH_ = static_cast<float>(rc.bottom - rc.top) * 96.0f / static_cast<float>(dpi_);

    renderer_ = std::make_unique<ViewerRenderer>(hwnd_);
    vsyncHwnd_.store(hwnd_, std::memory_order_release);
    (void)pool_.start();
    (void)waker_.start();
    pool_.set_notify_hwnd(hwnd_);
    waker_.set_hwnd(hwnd_);
    vsync_ = std::make_unique<coop::platform_win::VSyncClock>(&ViewerApp::vsync_cb, this);
    start_appearance_sync();
    sync_theme_backdrop();
    update_layout();

    if (!opts_.windowed || opts_.slideshow) set_window_mode(true);
    ShowWindow(hwnd_, opts_.smokeTest ? SW_SHOWNOACTIVATE : (showCmd ? showCmd : SW_SHOW));
    UpdateWindow(hwnd_);

    if (!opts_.imagePath.empty()) {
        open_path(opts_.imagePath, true);
    } else if (opts_.smokeTest) {
        write_smoke_report(0);
        DestroyWindow(hwnd_);
    } else {
        show_toast(L"按 Ctrl+O 打开图片，或将图片拖入窗口");
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    vsyncHwnd_.store(nullptr, std::memory_order_release);
    pool_.set_notify_hwnd(nullptr);
    waker_.set_hwnd(nullptr);
    stop_appearance_sync();
    stop_ipc_worker();
    waker_.stop();
    vsync_.reset();
    pool_.stop();
    renderer_.reset();
    dwrite_.Reset();
    return static_cast<int>(msg.wParam);
} catch (...) {
    vsyncHwnd_.store(nullptr, std::memory_order_release);
    pool_.set_notify_hwnd(nullptr);
    waker_.set_hwnd(nullptr);
    stop_appearance_sync();
    stop_ipc_worker();
    waker_.stop();
    vsync_.reset();
    pool_.stop();
    renderer_.reset();
    dwrite_.Reset();
    return 1;
}

LRESULT CALLBACK ViewerApp::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    ViewerApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<ViewerApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<ViewerApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle_msg(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

void ViewerApp::vsync_cb(void* ctx) noexcept {
    auto* self = static_cast<ViewerApp*>(ctx);
    if (!self) return;
    if (HWND h = self->vsyncHwnd_.load(std::memory_order_acquire)) PostMessageW(h, kMsgVsync, 0, 0);
}

void ViewerApp::apply_appearance(const coop::ui_d2d::AppearanceState& ap) noexcept {
    accent_ = ap.accent;
    themeMode_ = ap.mode;
    mode_ = ap.resolvedMode;
    sync_theme_backdrop();
    update_layout();
    render_now();
}

void ViewerApp::start_appearance_sync() noexcept {
    if (!hwnd_) return;
    const std::wstring apPath = resolve_appearance_file(opts_);
    if (!apPath.empty()) {
        coop::ui_d2d::AppearanceState initial{};
        const bool hadFile = coop::ui_d2d::ReadAppearanceFile(apPath, &initial);
        if (hadFile) {
            // Initialise the translation catalog before the first layout, including CLI theme overrides.
            (void)coop::ui_d2d::PublishAppearance(initial);
            if (!opts_.explicitMode) {
                themeMode_ = initial.mode;
                mode_ = initial.resolvedMode;
            }
            if (!opts_.explicitMode && opts_.accent == coop::ui_d2d::ThemeAccent::Clay) {
                accent_ = initial.accent;
            } else if (!opts_.appearanceFile.empty()) {
                accent_ = initial.accent;
                themeMode_ = initial.mode;
                mode_ = initial.resolvedMode;
            }
        }
        appearanceSub_ = coop::ui_d2d::SubscribeAppearanceWindow(hwnd_, kMsgAppearanceChanged);
        (void)appearanceWatcher_.Start(apPath, /*syncImmediately=*/false);
    } else {
        appearanceSub_ = coop::ui_d2d::SubscribeAppearanceWindow(hwnd_, kMsgAppearanceChanged);
    }
}

void ViewerApp::stop_appearance_sync() noexcept {
    appearanceWatcher_.Stop();
    appearanceSub_.Reset();
}

void ViewerApp::sync_theme_backdrop() noexcept {
    if (!hwnd_) return;
    coop::ui_d2d::AcrylicWindowOptions opts{};
    opts.mode = mode_;
    opts.backdrop = coop::ui_d2d::BackdropMode::Auto;
    opts.corners = coop::ui_d2d::WindowCornerStyle::Round;
    opts.extendFrameIntoClient = false;
    opts.enableLayeredFallback = false;
    (void)coop::ui_d2d::ApplyWindowAcrylic(hwnd_, opts);
    const BOOL immDark = (mode_ == coop::ui_d2d::ResolvedThemeMode::Dark) ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &immDark, sizeof(immDark)))) {
        (void)DwmSetWindowAttribute(hwnd_, 19 /*Win10 1809-1909 fallback*/, &immDark, sizeof(immDark));
    }
}

IDWriteFactory* ViewerApp::ensure_dwrite_factory() noexcept {
    if (!dwrite_) {
        (void)DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()));
    }
    return dwrite_.Get();
}

void ViewerApp::update_layout() noexcept {
    LayoutState ls;
    ls.viewW = viewW_; ls.viewH = viewH_;
    ls.dpiScale = static_cast<float>(dpi_) / 96.0f;
    ls.siblingCount = siblings_.size();
    ls.currentIndex = currentIdx_;
    ls.isAnimated = image_ && image_->isAnimated;
    ls.animPlaying = animPlaying_;
    ls.animFrameIndex = animFrameIdx_;
    ls.animFrameCount = image_ ? image_->frames.size() : 0u;
    ls.animSpeed = animSpeed_;
    ls.isSlideshow = isSlideshow_;
    ls.isFullscreen = isFullscreen_;
    ls.isActualZoom = std::fabs(targetZoom_ - 1.0f) < 0.02f;
    ls.isFlippedH = targetFlipX_ < 0.0f;
    ls.isFlippedV = targetFlipY_ < 0.0f;
    ls.isPanorama = isPanorama_;
    ls.panoramaDetected = image_ && is_panorama(image_->panoramaKind);
    ls.showInfo = showInfo_;
    ls.hasSnapshotFallback = image_ && image_->isSnapshotFallback;
    ls.titleText = image_ ? file_name_of(image_->path) : std::wstring(kWindowTitle);
    const bool zh = coop::ui_d2d::CurrentAppearance().language.starts_with("zh");
    ls.statusText = image_ && image_->isSnapshotFallback ? (zh ? L"预览回退" : L"Preview") : L"";
    layout_ = compute_viewer_layout(ls, ensure_dwrite_factory(), coop::ui_d2d::GetThemeTokens(accent_, mode_));
}

LRESULT ViewerApp::handle_msg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept try {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_GETMINMAXINFO: {
            if (!hwnd_ || isFullscreen_) return DefWindowProcW(hwnd, msg, wp, lp);
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            const float scale = static_cast<float>(dpi_ ? dpi_ : 96u) / 96.0f;
            int minW = static_cast<int>(std::lround(kWindowedMinWidthDip * scale));
            int minH = static_cast<int>(std::lround(kWindowedMinHeightDip * scale));
            MONITORINFO mi{sizeof(mi)};
            if (HMONITOR m = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST); m && GetMonitorInfoW(m, &mi)) {
                minW = (std::min)(minW, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
                minH = (std::min)(minH, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));
            }
            mmi->ptMinTrackSize.x = (std::max)(1, minW);
            mmi->ptMinTrackSize.y = (std::max)(1, minH);
            return 0;
        }
        case WM_SHOWWINDOW:
            if (lp == 0) {
                if (wp == FALSE) { isHidden_ = true; enter_suspended(); }
                else { const bool wasHid = isHidden_; isHidden_ = false; if (wasHid) { exit_suspended(); render_now(); } }
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_SIZE: {
            if (wp == SIZE_MINIMIZED) {
                isMinimized_ = true;
                enter_suspended();
                return 0;
            }
            const bool wasMin = isMinimized_;
            isMinimized_ = false;
            const UINT w = LOWORD(lp), h = HIWORD(lp);
            if (w > 0 && h > 0) {
                viewW_ = static_cast<float>(w) * 96.0f / static_cast<float>(dpi_);
                viewH_ = static_cast<float>(h) * 96.0f / static_cast<float>(dpi_);
                if (image_ && image_->ok()) fit_image_to_view(true);
                update_layout();
                render_now();
            }
            if (wasMin) exit_suspended();
            return 0;
        }
        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wp) ? HIWORD(wp) : LOWORD(wp);
            dpi_ = newDpi ? newDpi : 96u;
            if (const auto* r = reinterpret_cast<const RECT*>(lp)) {
                SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            RECT rc{};
            if (hwnd && GetClientRect(hwnd, &rc)) {
                const int cw = rc.right - rc.left;
                const int ch = rc.bottom - rc.top;
                if (cw > 0 && ch > 0) {
                    viewW_ = static_cast<float>(cw) * 96.0f / static_cast<float>(dpi_);
                    viewH_ = static_cast<float>(ch) * 96.0f / static_cast<float>(dpi_);
                    if (image_ && image_->ok()) fit_image_to_view(true);
                }
            }
            update_layout();
            render_now();
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            render_now();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_COPYDATA: {
            const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
            if (cds && cds->dwData == kIpcCopyDataMagic && cds->lpData && cds->cbData >= sizeof(wchar_t)) {
                const size_t chars = cds->cbData / sizeof(wchar_t);
                std::wstring path(static_cast<const wchar_t*>(cds->lpData), chars);
                while (!path.empty() && path.back() == L'\0') path.pop_back();
                if (!path.empty()) open_path(path, true);
                return 1;
            }
            return 0;
        }
        case WM_DROPFILES: {
            HDROP drop = reinterpret_cast<HDROP>(wp);
            wchar_t buf[32768]{};
            if (DragQueryFileW(drop, 0, buf, static_cast<UINT>(std::size(buf))) > 0) open_path(buf, true);
            DragFinish(drop);
            return 0;
        }
        case WM_KILLFOCUS:
            dragging_ = false;
            velocityX_ = velocityY_ = 0.0f;
            if (renderer_) {
                renderer_->hud.focused = renderer_->hud.pressed = ToolbarAction::None;
                if (GetCapture() == hwnd) ReleaseCapture();
                schedule_next_wake();
                render_now();
            } else if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            return 0;
        case WM_KEYDOWN:
            if ((wp == VK_RETURN || wp == VK_SPACE) && (lp & (1LL << 30))) return 0;
            if (renderer_ && hudVisible_ && !isSlideshow_ && !layout_.buttons.empty()) {
                auto& hud = renderer_->hud;
                if (wp == VK_TAB) {
                    const auto& buttons = layout_.buttons;
                    const auto it = std::find_if(buttons.begin(), buttons.end(),
                        [&](const auto& b) { return b.action == hud.focused; });
                    const size_t n = buttons.size(), current = size_t(it - buttons.begin());
                    const bool back = GetKeyState(VK_SHIFT) < 0;
                    const size_t next = back ? (current + n - 1) % n : current == n ? 0 : (current + 1) % n;
                    hud.focused = buttons[next].action;
                    hoveredAction_ = ToolbarAction::None;
                    hud.reveal();
                    render_now();
                    return 0;
                }
                if (hud.focused != ToolbarAction::None) {
                    const auto action = hud.focused;
                    hud.focused = ToolbarAction::None;
                    hud.reveal();
                    schedule_next_wake();
                    render_now();
                    if (wp == VK_ESCAPE) return 0;
                    if (wp == VK_RETURN || wp == VK_SPACE) {
                        execute_action(action);
                        return 0;
                    }
                }
            }
            if (wp == 'O' && (lp & (1LL << 30))) return 0;
            handle_keydown(static_cast<UINT>(wp));
            return 0;
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            handle_wheel(GET_WHEEL_DELTA_WPARAM(wp), pt);
            return 0;
        }
        case WM_MOUSEMOVE: {
            const bool focused = renderer_ && renderer_->hud.focused != ToolbarAction::None;
            if (focused) renderer_->hud.focused = ToolbarAction::None;
            const bool reveal = renderer_ && hudVisible_ && !isSlideshow_ && (renderer_->hud.reveal() || focused);
            if (reveal) schedule_next_wake();
            if (!trackingMouse_) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                trackingMouse_ = true;
            }
            const float x = static_cast<float>(GET_X_LPARAM(lp)) * 96.0f / static_cast<float>(dpi_);
            const float y = static_cast<float>(GET_Y_LPARAM(lp)) * 96.0f / static_cast<float>(dpi_);
            if (dragging_) {
                const float dx = static_cast<float>(GET_X_LPARAM(lp) - dragLast_.x) * 96.0f / static_cast<float>(dpi_);
                const float dy = static_cast<float>(GET_Y_LPARAM(lp) - dragLast_.y) * 96.0f / static_cast<float>(dpi_);
                dragLast_ = POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (isPanorama_) {
                    panoYaw_ -= dx * 0.005f;
                    panoPitch_ = std::clamp(panoPitch_ + dy * 0.005f, -1.48f, 1.48f);
                } else if (dx != 0.0f || dy != 0.0f) {
                    const auto now = Clock::now();
                    const float elapsed = std::chrono::duration<float>(now - dragSample_).count();
                    dragSample_ = now;
                    const float dt = std::clamp(elapsed, 0.002f, 0.05f);
                    const auto sample = [dt](float v, float distance) {
                        return 0.35f * v + 0.65f * std::clamp(distance / dt, -4800.0f, 4800.0f);
                    };
                    velocityX_ = sample(velocityX_, dx);
                    velocityY_ = sample(velocityY_, dy);
                    move_canvas(dx, dy);
                }
                render_now();
                return 0;
            }
            const auto hit = hit_test_viewer_ui(layout_, x, y, hudVisible_ && !isSlideshow_);
            const ToolbarAction ha = (hit.kind == HitKind::Button) ? hit.action : ToolbarAction::None;
            const bool hc = (hit.kind == HitKind::CloseCorner);
            if (reveal || ha != hoveredAction_ || hc != hoveredClose_) {
                hoveredAction_ = ha; hoveredClose_ = hc;
                render_now();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingMouse_ = false;
            if (hoveredAction_ != ToolbarAction::None || hoveredClose_) {
                hoveredAction_ = ToolbarAction::None; hoveredClose_ = false; render_now();
            }
            return 0;
        case WM_LBUTTONDOWN: {
            const float x = static_cast<float>(GET_X_LPARAM(lp)) * 96.0f / static_cast<float>(dpi_);
            const float y = static_cast<float>(GET_Y_LPARAM(lp)) * 96.0f / static_cast<float>(dpi_);
            const bool visible = hudVisible_ && !isSlideshow_ && renderer_ && renderer_->hud.opacity > 0.f;
            const auto hit = hit_test_viewer_ui(layout_, x, y, visible);
            if (renderer_ && hudVisible_ && !isSlideshow_) {
                renderer_->hud.focused = ToolbarAction::None;
                if (renderer_->hud.reveal()) render_now();
                schedule_next_wake();
            }
            if (hit.kind == HitKind::CloseCorner) { begin_close(); return 0; }
            if (hit.kind == HitKind::Button && renderer_) {
                renderer_->hud.pressed = hoveredAction_ = hit.action;
                SetCapture(hwnd);
                render_now();
                return 0;
            }
            if (hit.kind == HitKind::FilmstripItem) { navigate_to(hit.index, false); return 0; }
            if (hit.kind == HitKind::AnimScrubber && image_ && !image_->frames.empty()) {
                animFrameIdx_ = static_cast<size_t>(std::lround(hit.scrubberRatio * float(image_->frames.size() - 1)));
                render_now();
                return 0;
            }
            if (hit.kind == HitKind::Canvas && image_ && image_->ok()) {
                dragging_ = true;
                dragSample_ = Clock::now();
                velocityX_ = velocityY_ = 0.0f;
                targetZoom_ = zoom_;
                targetPanX_ = panX_;
                targetPanY_ = panY_;
                dragLast_ = POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                SetCapture(hwnd);
            }
            return 0;
        }
        case WM_LBUTTONUP:
            if (renderer_ && renderer_->hud.pressed != ToolbarAction::None) {
                const auto action = renderer_->hud.pressed;
                renderer_->hud.pressed = ToolbarAction::None;
                if (GetCapture() == hwnd) ReleaseCapture();
                const auto hit = hit_test_viewer_ui(layout_, GET_X_LPARAM(lp) * 96.f / dpi_,
                                                    GET_Y_LPARAM(lp) * 96.f / dpi_, hudVisible_ && !isSlideshow_);
                renderer_->hud.reveal();
                schedule_next_wake();
                render_now();
                if (hit.kind == HitKind::Button && hit.action == action) execute_action(action);
                return 0;
            }
            if (dragging_) {
                dragging_ = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                const auto now = Clock::now();
                if (now - dragSample_ > std::chrono::milliseconds(45) ||
                    std::hypot(velocityX_, velocityY_) < 45.0f) {
                    velocityX_ = velocityY_ = 0.0f;
                } else {
                    lastTick_ = now;
                    animActive_ = true;
                    if (vsync_) vsync_->request();
                }
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (renderer_ && renderer_->hud.pressed != ToolbarAction::None) {
                renderer_->hud.pressed = ToolbarAction::None;
                schedule_next_wake();
                render_now();
            }
            if (dragging_) {
                dragging_ = false;
                velocityX_ = velocityY_ = 0.0f;
            }
            return 0;
        case WM_LBUTTONDBLCLK:
            if (hoveredAction_ != ToolbarAction::None) return 0;
            execute_action(std::fabs(targetZoom_ - 1.f) < .02f ? ToolbarAction::FitToWindow :
                           ToolbarAction::ToggleActualSize);
            return 0;
        case WM_RBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(hwnd, &pt);
            handle_context_menu(pt);
            return 0;
        }
        case kMsgVsync: on_vsync(); return 0;
        case kMsgWake: on_wake(); return 0;
        case kMsgIpcStatus: {
            IpcDispatchResult r;
            for (;;) {
                {
                    std::lock_guard<std::mutex> lk(ipcMtx_);
                    if (ipcResults_.empty()) break;
                    r = std::move(ipcResults_.front());
                    ipcResults_.pop_front();
                }
                if (!r.message.empty()) show_toast(std::move(r.message));
            }
            return 0;
        }
        case kMsgAppearanceChanged:
            apply_appearance(coop::ui_d2d::CurrentAppearance());
            return 0;
        case WM_SETTINGCHANGE:
            if (themeMode_ == coop::ui_d2d::ThemeMode::System) {
                const bool sysDark = coop::ui_d2d::QuerySystemDarkMode();
                const auto nextMode = sysDark ? coop::ui_d2d::ResolvedThemeMode::Dark
                                              : coop::ui_d2d::ResolvedThemeMode::Light;
                if (nextMode != mode_) {
                    mode_ = nextMode;
                    sync_theme_backdrop();
                    update_layout();
                    render_now();
                }
            }
            return 0;
        case kMsgDecodeDone: {
            DecodeResultMsg res;
            while (pool_.pop_image_result(res)) {
                if (res.generation != activeGen_) continue;
                isLoading_ = false;
                loadingAlpha_ = 0.0f;
                loadingShowAfter_ = {};
                animFrameIdx_ = 0;
                animPlaying_ = true;
                if (res.image && res.image->ok()) {
                    prevImage_ = (image_ && image_->memoryBytes() <= kMaxDecodeCacheBytes) ? image_ : nullptr;
                    image_ = res.image;
                    errorTitle_.clear(); errorDetail_.clear();
                    isPanorama_ = false;
                    SetWindowTextW(hwnd, (file_name_of(image_->path) + L" - " + kWindowTitle).c_str());
                    fit_image_to_view(true);
                    crossfade_ = prevImage_ ? 0.0f : 1.0f;
                    if (image_->isAnimated && !image_->frames.empty()) {
                        nextAnimFrame_ = Clock::now() + std::chrono::milliseconds(image_->frames[0].delayMs);
                    }
                    if (isSlideshow_ && siblings_.size() > 1u) {
                        nextSlide_ = Clock::now() + std::chrono::milliseconds(kSlideshowIntervalMs);
                    }
                    animActive_ = (crossfade_ < 1.0f);
                    if (animActive_ && !is_suspended() && vsync_) vsync_->request();
                    schedule_next_wake();
                    update_layout();
                    render_now();
                    if (opts_.smokeTest && !smokeReported_) {
                        smokeReported_ = true;
                        write_smoke_report(0);
                        PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    }
                } else {
                    image_.reset();
                    prevImage_.reset();
                    if (renderer_) renderer_->reset_image_bitmap();
                    errorTitle_ = L"无法打开此图片";
                    errorDetail_ = res.image ? res.image->errorDetail : L"未知解码错误";
                    update_layout();
                    render_now();
                    if (opts_.smokeTest && !smokeReported_) {
                        smokeReported_ = true;
                        const int ec = (res.image && res.image->error == DecodeErrorCode::MissingCodec) ? 3 : 2;
                        write_smoke_report(ec);
                        PostQuitMessage(ec);
                    }
                }
            }
            return 0;
        }
        case kMsgThumbDone: {
            ThumbResultMsg tr;
            bool changed = false;
            while (pool_.pop_thumb_result(tr)) {
                if (!tr.thumb || tr.index>=siblings_.size() || siblings_[tr.index]!=tr.path ||
                    tr.index+10<currentIdx_ || tr.index>currentIdx_+10) continue;
                thumbs_[tr.path] = std::move(tr.thumb);
                changed = true;
            }
            if (changed) render_now();
            return 0;
        }
        case kMsgSiblingsDone: {
            SiblingScanResultMsg sr;
            while (pool_.pop_sibling_scan_result(sr)) {
                if (closing_ || sr.scanGen != siblingScanGen_) continue;
                if (!pendingTargetPath_.empty() && sr.targetPath != pendingTargetPath_) continue;
                siblings_ = std::move(sr.siblings);
                currentIdx_ = sr.index < siblings_.size() ? sr.index : 0u;
                request_thumbs_around(currentIdx_);
                if (!siblings_.empty()) {
                    if (currentIdx_ + 1u < siblings_.size()) pool_.request_image(currentIdx_ + 1u, siblings_[currentIdx_ + 1u], false, false);
                    if (currentIdx_ > 0) pool_.request_image(currentIdx_ - 1u, siblings_[currentIdx_ - 1u], false, false);
                }
                if (isSlideshow_ && siblings_.size() > 1u && nextSlide_.time_since_epoch().count() <= 0) {
                    nextSlide_ = Clock::now() + std::chrono::milliseconds(kSlideshowIntervalMs);
                    schedule_next_wake();
                }
                update_layout();
                render_now();
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            closing_ = true;
            vsyncHwnd_.store(nullptr, std::memory_order_release);
            pool_.set_notify_hwnd(nullptr);
            waker_.set_hwnd(nullptr);
            if (vsync_) vsync_->cancel();
            if (renderer_) renderer_->trim();
            waker_.clear();
            PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            hwnd_ = nullptr;
            return DefWindowProcW(hwnd, msg, wp, lp);
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
} catch (...) {
    return 0;
}

void ViewerApp::open_path(std::wstring_view path, bool rescanSiblings) noexcept try {
    if (renderer_) renderer_->hud.reveal();
    velocityX_ = velocityY_ = 0.0f;
    const std::wstring norm = normalize_full_path(path);
    pendingTargetPath_ = norm;
    if (rescanSiblings) {
        ++siblingScanGen_;
        siblings_.clear();
        if (!norm.empty()) siblings_.push_back(norm);
        currentIdx_ = 0;
        thumbs_.clear();
    }
    const bool allowShell = !opts_.smokeTest;
    // A cache hit also supersedes workers and completions already queued for the UI.
    activeGen_ = pool_.begin_navigation();
    auto cached = (image_ && image_->ok() && image_->path == norm) ? image_ : pool_.get_cached(norm);
    if (cached) {
        isLoading_ = false;
        loadingAlpha_ = 0.0f;
        loadingShowAfter_ = {};
        prevImage_.reset();
        crossfade_ = 1.0f;
        image_ = cached;
        animFrameIdx_ = 0;
        animPlaying_ = true;
        isPanorama_ = false;
        errorTitle_.clear(); errorDetail_.clear();
        if (image_->isAnimated && !image_->frames.empty()) {
            nextAnimFrame_ = Clock::now() + std::chrono::milliseconds(image_->frames[0].delayMs);
        } else {
            nextAnimFrame_ = {};
        }
        if (isSlideshow_ && siblings_.size() > 1u) {
            nextSlide_ = Clock::now() + std::chrono::milliseconds(kSlideshowIntervalMs);
        }
        if (hwnd_) SetWindowTextW(hwnd_, (file_name_of(norm) + L" - " + kWindowTitle).c_str());
        fit_image_to_view(true); schedule_next_wake(); update_layout(); render_now();
        if (rescanSiblings && !norm.empty() && !opts_.smokeTest) pool_.request_sibling_scan(siblingScanGen_, norm);
        else request_thumbs_around(currentIdx_);
        if (opts_.smokeTest && !smokeReported_) { smokeReported_ = true; write_smoke_report(0); PostMessageW(hwnd_, WM_CLOSE, 0, 0); }
        return;
    }
    if (!norm.empty()) {
        isLoading_ = true;
        loadingAlpha_ = 0.0f;
        loadingPhase_ = 0.0f;
        loadingShowAfter_ = Clock::now() + std::chrono::milliseconds(kLoadingDelayMs);
        schedule_next_wake();
    } else {
        isLoading_ = false;
        loadingAlpha_ = 0.0f;
        loadingShowAfter_ = {};
    }
    // Priority 1: submit current image decode before any directory enumeration.
    pool_.request_image(currentIdx_, norm, true, allowShell);
    if (rescanSiblings && !norm.empty() && !opts_.smokeTest) {
        pool_.request_sibling_scan(siblingScanGen_, norm);
    } else {
        request_thumbs_around(currentIdx_);
        if (!siblings_.empty()) {
            if (currentIdx_ + 1u < siblings_.size()) pool_.request_image(currentIdx_ + 1u, siblings_[currentIdx_ + 1u], false, false);
            if (currentIdx_ > 0) pool_.request_image(currentIdx_ - 1u, siblings_[currentIdx_ - 1u], false, false);
        }
    }
} catch (...) {}

void ViewerApp::navigate_to(size_t index, bool) noexcept {
    if (siblings_.empty()) return;
    currentIdx_ = index % siblings_.size();
    open_path(siblings_[currentIdx_], false);
}

void ViewerApp::request_thumbs_around(size_t center) noexcept {
    const size_t start = center > 10u ? center - 10u : 0u;
    const size_t end = (std::min)(siblings_.size(), center + 11u);
    const auto first=siblings_.begin()+static_cast<std::ptrdiff_t>((std::min)(start,end));
    const auto last=siblings_.begin()+static_cast<std::ptrdiff_t>(end);
    std::erase_if(thumbs_,[&](const auto& item){return std::find(first,last,item.first)==last;});
    for (size_t i = start; i < end; ++i) {
        if (thumbs_.find(siblings_[i]) != thumbs_.end()) continue;
        if (auto ct = pool_.get_cached_thumb(siblings_[i])) { thumbs_[siblings_[i]] = ct; continue; }
        pool_.request_thumb(i, siblings_[i]);
    }
}

void ViewerApp::fit_image_to_view(bool immediate) noexcept {
    velocityX_ = velocityY_ = 0.0f;
    if (!image_ || !image_->ok()) return;
    const bool swapped = rotation_swaps_axes(targetRotDeg_);
    const float iw = static_cast<float>(swapped ? image_->height : image_->width);
    const float ih = static_cast<float>(swapped ? image_->width : image_->height);
    const float top = (isSlideshow_ || !hudVisible_) ? 0.f :
        (std::max)(kFitTopSafePadDip, layout_.topBar.bottom + 4.f);
    const float bot = (isSlideshow_ || !hudVisible_) ? 0.0f : kFitBottomSafePadDip;
    targetZoom_ = compute_fit_zoom(viewW_, viewH_, iw, ih, top, bot, isSlideshow_ ? 1.0f : kFitMarginRatio);
    targetPanX_ = 0.0f; targetPanY_ = 0.0f;
    if (immediate) { zoom_ = targetZoom_; panX_ = 0.0f; panY_ = 0.0f; }
    else { animActive_ = true; if (!is_suspended() && vsync_) vsync_->request(); }
}

void ViewerApp::move_canvas(float dx, float dy) noexcept {
    if (!image_ || !image_->ok()) return;
    const bool swap = rotation_swaps_axes(rotDeg_);
    const float width = static_cast<float>(swap ? image_->height : image_->width) * zoom_;
    const float height = static_cast<float>(swap ? image_->width : image_->height) * zoom_;
    // Keep a grab area visible even after a fast flick of a small image.
    const auto move = [](float pos, float delta, float view, float size, float& velocity) {
        const float limit = 0.5f * (view + size) - std::min({32.0f, view, size}) * 0.5f;
        const float next = std::clamp(pos + delta, -limit, limit);
        if (next != pos + delta) velocity = 0.0f;
        return next;
    };
    panX_ = targetPanX_ = move(panX_, dx, viewW_, width, velocityX_);
    panY_ = targetPanY_ = move(panY_, dy, viewH_, height, velocityY_);
}

void ViewerApp::on_vsync() noexcept {
    if (is_suspended()) { if (vsync_) vsync_->cancel(); return; }
    const auto now = Clock::now();
    const float dt = std::clamp(std::chrono::duration<float>(now - lastTick_).count(), 0.001f, 0.05f);
    lastTick_ = now;
    if (!dragging_ && (velocityX_ != 0.0f || velocityY_ != 0.0f)) {
        const float decay = std::exp(-kKineticFrictionDamping * dt);
        const float travel = (1.0f - decay) / kKineticFrictionDamping;
        move_canvas(velocityX_ * travel, velocityY_ * travel);
        velocityX_ *= decay;
        velocityY_ *= decay;
        if (std::hypot(velocityX_, velocityY_) <= 2.0f) velocityX_ = velocityY_ = 0.0f;
    }
    // The same interpolation fraction keeps the cursor anchored on every frame.
    const float damping = isSlideshow_ ? kSlideshowZoomDamping : kZoomAnimDamping;
    zoom_ = exp_smooth(zoom_, targetZoom_, damping, dt);
    panX_ = exp_smooth(panX_, targetPanX_, damping, dt);
    panY_ = exp_smooth(panY_, targetPanY_, damping, dt);
    rotDeg_ = exp_smooth(rotDeg_, targetRotDeg_, kRotationAnimDamping, dt);
    flipX_ = exp_smooth(flipX_, targetFlipX_, kFlipAnimDamping, dt);
    flipY_ = exp_smooth(flipY_, targetFlipY_, kFlipAnimDamping, dt);
    if (crossfade_ < 1.0f) crossfade_ = (std::min)(1.0f, crossfade_ + dt / kSlideDurationSec);
    const bool loadingVisible = isLoading_ &&
        loadingShowAfter_.time_since_epoch().count() > 0 && now >= loadingShowAfter_;
    if (loadingVisible) {
        loadingAlpha_ = (std::min)(1.0f, loadingAlpha_ + dt / 0.14f);
        loadingPhase_ += dt * 1.15f;
        if (loadingPhase_ >= 1.0f) loadingPhase_ -= std::floor(loadingPhase_);
    }

    const bool settled =
        (dragging_ || (velocityX_ == 0.0f && velocityY_ == 0.0f)) &&
        !loadingVisible &&
        std::fabs(zoom_ - targetZoom_) < 0.001f &&
        std::fabs(panX_ - targetPanX_) < 0.25f &&
        std::fabs(panY_ - targetPanY_) < 0.25f &&
        std::fabs(rotDeg_ - targetRotDeg_) < 0.1f &&
        std::fabs(flipX_ - targetFlipX_) < 0.005f &&
        std::fabs(flipY_ - targetFlipY_) < 0.005f &&
        crossfade_ >= 0.999f;
    if (settled) {
        zoom_ = targetZoom_; panX_ = targetPanX_; panY_ = targetPanY_;
        rotDeg_ = targetRotDeg_; flipX_ = targetFlipX_; flipY_ = targetFlipY_;
        crossfade_ = 1.0f; prevImage_.reset(); animActive_ = false;
    } else if (vsync_) {
        vsync_->request();
    }
    render_now();
}

void ViewerApp::on_wake() noexcept {
    if (is_suspended()) { waker_.clear(); return; }
    const auto now = Clock::now();
    bool needRender = renderer_ && hudVisible_ && !isSlideshow_ && renderer_->hud.can_fade() && renderer_->hud.advance(now);
    if (image_ && image_->isAnimated && animPlaying_ && !image_->frames.empty() && now >= nextAnimFrame_) {
        animFrameIdx_ = (animFrameIdx_ + 1u) % image_->frames.size();
        const uint32_t d = static_cast<uint32_t>((std::max)(16.0f, float(image_->frames[animFrameIdx_].delayMs) / animSpeed_));
        nextAnimFrame_ = now + std::chrono::milliseconds(d);
        needRender = true;
    }
    if (isSlideshow_ && siblings_.size() > 1u && now >= nextSlide_) {
        nextSlide_ = now + std::chrono::milliseconds(kSlideshowIntervalMs);
        navigate_to((currentIdx_ + 1u) % siblings_.size(), true);
        needRender = true;
    }
    if (zoomBadgeUntil_.time_since_epoch().count() > 0 && now >= zoomBadgeUntil_) { zoomBadgeUntil_ = {}; needRender = true; }
    if (toastUntil_.time_since_epoch().count() > 0 && now >= toastUntil_) { toastUntil_ = {}; toastText_.clear(); needRender = true; }
    if (isLoading_ && loadingShowAfter_.time_since_epoch().count() > 0 && now >= loadingShowAfter_) {
        loadingAlpha_ = (std::max)(loadingAlpha_, 0.15f);
        lastTick_ = now;
        animActive_ = true;
        if (vsync_) vsync_->request();
        needRender = true;
    }
    schedule_next_wake();
    if (needRender) render_now();
}

void ViewerApp::schedule_next_wake() noexcept {
    if (is_suspended()) { waker_.clear(); return; }
    bool any = false;
    Clock::time_point earliest{};
    auto consider = [&](Clock::time_point tp) {
        if (tp.time_since_epoch().count() <= 0) return;
        if (!any || tp < earliest) { earliest = tp; any = true; }
    };
    if (image_ && image_->isAnimated && animPlaying_) consider(nextAnimFrame_);
    if (isSlideshow_ && siblings_.size() > 1u) consider(nextSlide_);
    if (isLoading_ && loadingAlpha_ < 0.01f) consider(loadingShowAfter_);
    if (renderer_ && hudVisible_ && !isSlideshow_ && renderer_->hud.can_fade() && renderer_->hud.opacity > 0.f) {
        const auto now = Clock::now();
        const auto deadline = renderer_->hud.fadeStart;
        consider(now < deadline ? deadline : now + std::chrono::milliseconds(16));
    }
    consider(zoomBadgeUntil_);
    consider(toastUntil_);
    if (any) waker_.schedule(earliest);
    else waker_.clear();
}

bool ViewerApp::is_suspended() const noexcept {
    return isMinimized_ || isHidden_ || (hwnd_ != nullptr && IsIconic(hwnd_));
}

void ViewerApp::enter_suspended() noexcept {
    velocityX_ = velocityY_ = 0.0f;
    if (suspendedAt_.time_since_epoch().count() <= 0) suspendedAt_ = Clock::now();
    waker_.clear();
    if (vsync_) vsync_->cancel();
    if (renderer_) renderer_->trim();
}

void ViewerApp::exit_suspended() noexcept {
    if (is_suspended()) return;
    if (suspendedAt_.time_since_epoch().count() > 0) {
        const auto now = Clock::now();
        const auto paused = now - suspendedAt_;
        suspendedAt_ = {};
        if (nextAnimFrame_.time_since_epoch().count() > 0) {
            nextAnimFrame_ = (std::max)(nextAnimFrame_ + paused, now + std::chrono::milliseconds(kMinFrameDelayMs));
        }
        if (nextSlide_.time_since_epoch().count() > 0) {
            nextSlide_ = (std::max)(nextSlide_ + paused, now + std::chrono::milliseconds(250));
        }
        if (zoomBadgeUntil_.time_since_epoch().count() > 0 && now >= zoomBadgeUntil_) zoomBadgeUntil_ = {};
        if (toastUntil_.time_since_epoch().count() > 0 && now >= toastUntil_) { toastUntil_ = {}; toastText_.clear(); }
        if (renderer_ && renderer_->hud.can_fade() && now >= renderer_->hud.fadeStart) renderer_->hud.opacity = 0.0f;
        lastTick_ = now;
        if ((animActive_ || (isLoading_ && loadingAlpha_ > 0.01f)) && vsync_) vsync_->request();
    }
    schedule_next_wake();
}

void ViewerApp::dispatch_ipc_async(ToolbarAction action, std::wstring path) noexcept {
    if (ipcInFlight_.exchange(true, std::memory_order_acq_rel)) {
        show_toast(L"上一条联动请求处理中，请稍候");
        return;
    }
    if (ipcThread_.joinable()) ipcThread_.join();
    if (!ipcCancelEvent_) ipcCancelEvent_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (ipcCancelEvent_) ResetEvent(ipcCancelEvent_.get());
    const HWND notifyHwnd = hwnd_;
    const HANDLE cancelEv = ipcCancelEvent_.get();
    try {
        ipcThread_ = std::thread([this, action, target = std::move(path), notifyHwnd, cancelEv]() noexcept {
            IpcDispatchResult r = (action == ToolbarAction::OcrImage)
                ? send_command_bus_ocr(target, cancelEv, kDefaultIpcTimeoutMs)
                : send_command_bus_pin(target, cancelEv, kDefaultIpcTimeoutMs);
            try {
                std::lock_guard<std::mutex> lk(ipcMtx_);
                ipcResults_.push_back(std::move(r));
            } catch (...) {}
            ipcInFlight_.store(false, std::memory_order_release);
            if (notifyHwnd) PostMessageW(notifyHwnd, kMsgIpcStatus, 0, 0);
        });
    } catch (...) {
        ipcInFlight_.store(false, std::memory_order_release);
        show_toast(L"联动任务启动失败");
    }
}

void ViewerApp::stop_ipc_worker() noexcept {
    if (ipcCancelEvent_) SetEvent(ipcCancelEvent_.get());
    if (ipcThread_.joinable()) ipcThread_.join();
    ipcInFlight_.store(false, std::memory_order_release);
}

void ViewerApp::execute_action(ToolbarAction action) noexcept {
    velocityX_ = velocityY_ = 0.0f;
    switch (action) {
        case ToolbarAction::PrevImage:
            if (siblings_.size() > 1u) navigate_to((currentIdx_ + siblings_.size() - 1u) % siblings_.size(), false);
            break;
        case ToolbarAction::NextImage:
            if (siblings_.size() > 1u) navigate_to((currentIdx_ + 1u) % siblings_.size(), false);
            break;
        case ToolbarAction::ToggleSlideshow:
            isSlideshow_ = !isSlideshow_;
            if (isSlideshow_) {
                set_window_mode(true);
                nextSlide_ = Clock::now() + std::chrono::milliseconds(kSlideshowIntervalMs);
                show_toast(L"幻灯片播放中（Space/F5 退出）");
            } else {
                if (renderer_) renderer_->hud.reveal();
                set_window_mode(false);
            }
            fit_image_to_view(false); schedule_next_wake(); update_layout(); render_now();
            break;
        case ToolbarAction::ZoomIn:
            targetZoom_ = std::clamp(targetZoom_ * kZoomStepFactor, kMinZoom, kMaxZoom);
            zoomBadgeUntil_ = Clock::now() + std::chrono::milliseconds(kZoomBadgeHoldMs);
            animActive_ = true; if (vsync_) vsync_->request(); schedule_next_wake();
            break;
        case ToolbarAction::ZoomOut:
            targetZoom_ = std::clamp(targetZoom_ / kZoomStepFactor, kMinZoom, kMaxZoom);
            zoomBadgeUntil_ = Clock::now() + std::chrono::milliseconds(kZoomBadgeHoldMs);
            animActive_ = true; if (vsync_) vsync_->request(); schedule_next_wake();
            break;
        case ToolbarAction::ToggleActualSize:
            targetZoom_ = 1.0f;
            targetPanX_ = targetPanY_ = 0.f;
            animActive_ = true;
            if (vsync_) vsync_->request();
            zoomBadgeUntil_ = Clock::now() + std::chrono::milliseconds(kZoomBadgeHoldMs);
            schedule_next_wake(); update_layout();
            break;
        case ToolbarAction::FitToWindow:
            fit_image_to_view(false);
            zoomBadgeUntil_ = Clock::now() + std::chrono::milliseconds(kZoomBadgeHoldMs);
            schedule_next_wake(); update_layout();
            break;
        case ToolbarAction::FitToWidth:
            if (image_ && image_->ok()) {
                const auto width = rotation_swaps_axes(targetRotDeg_) ? image_->height : image_->width;
                targetZoom_ = compute_fit_width_zoom(viewW_, static_cast<float>(width));
                targetPanX_ = 0.0f;
                animActive_ = true;
                if (vsync_) vsync_->request();
            }
            break;
        case ToolbarAction::RotateCcw: targetRotDeg_ -= 90.0f; animActive_ = true; if (vsync_) vsync_->request(); break;
        case ToolbarAction::RotateCw: targetRotDeg_ += 90.0f; animActive_ = true; if (vsync_) vsync_->request(); break;
        case ToolbarAction::FlipHorizontal: targetFlipX_ = -targetFlipX_; animActive_ = true; if (vsync_) vsync_->request(); update_layout(); break;
        case ToolbarAction::FlipVertical: targetFlipY_ = -targetFlipY_; animActive_ = true; if (vsync_) vsync_->request(); update_layout(); break;
        case ToolbarAction::TogglePanorama:
            if (image_ && image_->ok()) { isPanorama_ = !isPanorama_; panoYaw_ = 0.0f; panoPitch_ = 0.0f; panoFov_ = 75.0f; update_layout(); render_now(); }
            break;
        case ToolbarAction::ResetPanoramaView: panoYaw_ = 0.0f; panoPitch_ = 0.0f; panoFov_ = 75.0f; render_now(); break;
        case ToolbarAction::AnimTogglePlay: animPlaying_ = !animPlaying_; schedule_next_wake(); update_layout(); render_now(); break;
        case ToolbarAction::AnimPrevFrame:
            if (image_ && !image_->frames.empty()) { animPlaying_ = false; animFrameIdx_ = (animFrameIdx_ + image_->frames.size() - 1u) % image_->frames.size(); render_now(); }
            break;
        case ToolbarAction::AnimNextFrame:
            if (image_ && !image_->frames.empty()) { animPlaying_ = false; animFrameIdx_ = (animFrameIdx_ + 1u) % image_->frames.size(); render_now(); }
            break;
        case ToolbarAction::AnimCycleSpeed: {
            animSpeed_ = (animSpeed_ < 0.9f) ? 1.0f : ((animSpeed_ < 1.9f) ? 2.0f : 0.5f);
            const bool zh = coop::ui_d2d::CurrentAppearance().language.starts_with("zh");
            update_layout();
            show_toast((zh ? L"倍速: " : L"Speed: ") + std::wstring(animSpeed_ < 0.75f ? L"0.5x" : (animSpeed_ > 1.5f ? L"2x" : L"1x")));
            break;
        }
        case ToolbarAction::ToggleInfo: showInfo_ = !showInfo_; update_layout(); render_now(); break;
        case ToolbarAction::ToggleThemeMode:
            mode_ = (mode_ == coop::ui_d2d::ResolvedThemeMode::Dark) ? coop::ui_d2d::ResolvedThemeMode::Light : coop::ui_d2d::ResolvedThemeMode::Dark;
            themeMode_ = (mode_ == coop::ui_d2d::ResolvedThemeMode::Dark) ? coop::ui_d2d::ThemeMode::Dark : coop::ui_d2d::ThemeMode::Light;
            sync_theme_backdrop(); update_layout(); render_now();
            break;
        case ToolbarAction::ToggleThemeAccent:
            accent_ = (accent_ == coop::ui_d2d::ThemeAccent::Clay) ? coop::ui_d2d::ThemeAccent::Blue : coop::ui_d2d::ThemeAccent::Clay;
            update_layout(); render_now();
            break;
        case ToolbarAction::ToggleFullscreen: set_window_mode(!isFullscreen_); break;
        case ToolbarAction::CopyImage: copy_current_image(); break;
        case ToolbarAction::CopyPath:
            if (image_) {
                if (OpenClipboard(hwnd_)) {
                    EmptyClipboard();
                    const size_t cb = (image_->path.size() + 1u) * sizeof(wchar_t);
                    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, cb)) {
                        if (void* p = GlobalLock(g)) { std::memcpy(p, image_->path.c_str(), cb); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
                        else GlobalFree(g);
                    }
                    CloseClipboard();
                    show_toast(L"已复制文件路径");
                }
            }
            break;
        case ToolbarAction::SaveFramePng: save_current_frame(); break;
        case ToolbarAction::OpenImageFile: open_file_dialog(); break;
        case ToolbarAction::OcrImage:
        case ToolbarAction::PinToScreen:
            if (image_ && image_->ok()) dispatch_ipc_async(action, image_->path);
            break;
        case ToolbarAction::RevealInExplorer:
            if (image_) {
                const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                HRESULT result = E_FAIL;
                if (SUCCEEDED(init) || init == RPC_E_CHANGED_MODE) {
                    if (auto pidl = ILCreateFromPathW(image_->path.c_str())) {
                        // With zero children, Shell selects this absolute item in its parent.
                        result = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
                        ILFree(pidl);
                    }
                }
                if (SUCCEEDED(init)) CoUninitialize();
                if (FAILED(result)) show_toast(L"无法在资源管理器中定位图片");
            }
            break;
        case ToolbarAction::AssocNotice:
            show_toast(L"便携模式不修改系统文件关联/注册表");
            break;
        case ToolbarAction::DeleteToRecycleBin: delete_current_to_recycle_bin(); break;
        case ToolbarAction::CloseViewer: begin_close(); break;
        default: break;
    }
}

void ViewerApp::handle_keydown(UINT vk) noexcept {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (ctrl && shift && vk == 'O') { execute_action(ToolbarAction::OcrImage); return; }
    if (ctrl && shift && vk == 'P') { execute_action(ToolbarAction::PinToScreen); return; }
    if (ctrl && shift && vk == 'C') { execute_action(ToolbarAction::CopyPath); return; }
    if (ctrl && vk == 'C') { execute_action(ToolbarAction::CopyImage); return; }
    if (ctrl && vk == 'S') { execute_action(ToolbarAction::SaveFramePng); return; }
    switch (vk) {
        case VK_ESCAPE: if (isSlideshow_) execute_action(ToolbarAction::ToggleSlideshow); else begin_close(); break;
        case 'Q': begin_close(); break;
        case VK_LEFT: case 'A': case 'J':
            if (isPanorama_ && shift) { panoYaw_ -= 0.15f; render_now(); } else execute_action(ToolbarAction::PrevImage);
            break;
        case VK_RIGHT: case 'D': case 'K':
            if (isPanorama_ && shift) { panoYaw_ += 0.15f; render_now(); } else execute_action(ToolbarAction::NextImage);
            break;
        case VK_HOME: navigate_to(0, false); break;
        case VK_END: if (!siblings_.empty()) navigate_to(siblings_.size() - 1u, false); break;
        case VK_OEM_PLUS: case VK_ADD: case VK_UP: execute_action(ToolbarAction::ZoomIn); break;
        case VK_OEM_MINUS: case VK_SUBTRACT: case VK_DOWN: execute_action(ToolbarAction::ZoomOut); break;
        case '0': execute_action(ToolbarAction::FitToWindow); break;
        case '1': execute_action(ToolbarAction::ToggleActualSize); break;
        case 'W': execute_action(ToolbarAction::FitToWidth); break;
        case 'R': execute_action(shift ? ToolbarAction::RotateCcw : ToolbarAction::RotateCw); break;
        case VK_PRIOR: execute_action(ToolbarAction::RotateCcw); break;
        case VK_NEXT: execute_action(ToolbarAction::RotateCw); break;
        case 'H': execute_action(ToolbarAction::FlipHorizontal); break;
        case 'V': execute_action(ToolbarAction::FlipVertical); break;
        case 'P': execute_action(ToolbarAction::TogglePanorama); break;
        case 'I': execute_action(ToolbarAction::ToggleInfo); break;
        case 'T': execute_action(shift ? ToolbarAction::ToggleThemeAccent : ToolbarAction::ToggleThemeMode); break;
        case 'O':
            if (ctrl) execute_action(ToolbarAction::OpenImageFile);
            else if (!shift) execute_action(ToolbarAction::OcrImage);
            break;
        case 'S': execute_action(ToolbarAction::AnimCycleSpeed); break;
        case 'F':
            hudVisible_ = !hudVisible_;
            if (renderer_) renderer_->hud.reveal();
            schedule_next_wake(); fit_image_to_view(false); render_now(); break;
        case VK_F5: execute_action(ToolbarAction::ToggleSlideshow); break;
        case VK_F11: case VK_RETURN: execute_action(ToolbarAction::ToggleFullscreen); break;
        case VK_SPACE:
            if (image_ && image_->isAnimated) execute_action(ToolbarAction::AnimTogglePlay);
            else execute_action(ToolbarAction::ToggleSlideshow);
            break;
        case VK_OEM_COMMA: execute_action(ToolbarAction::AnimPrevFrame); break;
        case VK_OEM_PERIOD: execute_action(ToolbarAction::AnimNextFrame); break;
        case VK_DELETE: execute_action(ToolbarAction::DeleteToRecycleBin); break;
        default: break;
    }
}

void ViewerApp::handle_wheel(short delta, POINT cursorPt) noexcept {
    if (!delta) return;
    velocityX_ = velocityY_ = 0.0f;
    if (isPanorama_) {
        panoFov_ = std::clamp(panoFov_ * (delta > 0 ? 0.87f : 1.15f), 20.0f, 122.0f);
        render_now();
        return;
    }
    const float steps = static_cast<float>(delta) / WHEEL_DELTA;
    const float next = std::clamp(targetZoom_ * std::pow(kZoomStepFactor, steps), kMinZoom, kMaxZoom);
    if (next == targetZoom_ && next == zoom_) return;
    // Accumulate wheel steps, but anchor to the pixel currently displayed, even mid-animation.
    const float dip = 96.0f / static_cast<float>(dpi_);
    float x = static_cast<float>(cursorPt.x) * dip - viewW_ * 0.5f - panX_;
    float y = static_cast<float>(cursorPt.y) * dip - viewH_ * 0.5f - panY_;
    if (image_ && image_->ok()) {
        // In a blank margin, anchor the nearest image edge so it cannot fly offscreen.
        const bool swap = rotation_swaps_axes(rotDeg_);
        const float halfW = static_cast<float>(swap ? image_->height : image_->width) * zoom_ * 0.5f;
        const float halfH = static_cast<float>(swap ? image_->width : image_->height) * zoom_ * 0.5f;
        x = std::clamp(x, -halfW, halfW);
        y = std::clamp(y, -halfH, halfH);
    }
    const float ratio = next / zoom_;
    targetPanX_ = panX_ + x * (1.0f - ratio);
    targetPanY_ = panY_ + y * (1.0f - ratio);
    targetZoom_ = next;
    zoomBadgeUntil_ = Clock::now() + std::chrono::milliseconds(kZoomBadgeHoldMs);
    if (!animActive_) lastTick_ = Clock::now();
    animActive_ = true;
    if (vsync_) vsync_->request();
    schedule_next_wake();
    update_layout();
}

void ViewerApp::handle_context_menu(POINT ptScreen) noexcept {
    HMENU m = CreatePopupMenu();
    if (!m) return;
    const bool zh = coop::ui_d2d::CurrentAppearance().language.starts_with("zh");
    AppendMenuW(m, MF_STRING, 1, zh ? L"打开图片 (Ctrl+O)" : L"Open image (Ctrl+O)");
    AppendMenuW(m, MF_STRING, 2, (coop::ui_d2d::ResolveHudText("common.copy") + L" (Ctrl+C)").c_str());
    AppendMenuW(m, MF_STRING, 3, zh ? L"复制路径 (Ctrl+Shift+C)" : L"Copy path (Ctrl+Shift+C)");
    AppendMenuW(m, MF_STRING, 4, (coop::ui_d2d::ResolveHudText("common.save") + L" PNG (Ctrl+S)").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 5, (coop::ui_d2d::ResolveHudText("viewer.ocr") + L" (O / Ctrl+Shift+O)").c_str());
    AppendMenuW(m, MF_STRING, 6, (coop::ui_d2d::ResolveHudText("viewer.pin") + L" (Ctrl+Shift+P)").c_str());
    AppendMenuW(m, MF_STRING, 7, zh ? L"切换 360° 全景 (P)" : L"Toggle 360° panorama (P)");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 8, zh ? L"切换明暗主题 (T)" : L"Toggle light/dark theme (T)");
    AppendMenuW(m, MF_STRING, 9, zh ? L"切换陶土/原生蓝 (Shift+T)" : L"Toggle Clay/Blue accent (Shift+T)");
    AppendMenuW(m, MF_STRING, 10, zh ? L"在资源管理器中显示" : L"Show in File Explorer");
    AppendMenuW(m, MF_STRING, 11, zh ? L"文件关联说明..." : L"File association notice...");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 12, zh ? L"移至回收站 (Delete)" : L"Move to Recycle Bin (Delete)");
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, ptScreen.x, ptScreen.y, 0, hwnd_, nullptr));
    DestroyMenu(m);
    switch (cmd) {
        case 1: execute_action(ToolbarAction::OpenImageFile); break;
        case 2: execute_action(ToolbarAction::CopyImage); break;
        case 3: execute_action(ToolbarAction::CopyPath); break;
        case 4: execute_action(ToolbarAction::SaveFramePng); break;
        case 5: execute_action(ToolbarAction::OcrImage); break;
        case 6: execute_action(ToolbarAction::PinToScreen); break;
        case 7: execute_action(ToolbarAction::TogglePanorama); break;
        case 8: execute_action(ToolbarAction::ToggleThemeMode); break;
        case 9: execute_action(ToolbarAction::ToggleThemeAccent); break;
        case 10: execute_action(ToolbarAction::RevealInExplorer); break;
        case 11: execute_action(ToolbarAction::AssocNotice); break;
        case 12: execute_action(ToolbarAction::DeleteToRecycleBin); break;
        default: break;
    }
}

void ViewerApp::render_now() noexcept {
    if (!renderer_ || !hwnd_ || is_suspended()) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const UINT w = static_cast<UINT>((std::max)(1L, rc.right - rc.left));
    const UINT h = static_cast<UINT>((std::max)(1L, rc.bottom - rc.top));
    RenderFrameState st(siblings_,thumbs_);
    st.viewW = viewW_; st.viewH = viewH_; st.dpiScale = static_cast<float>(dpi_) / 96.0f;
    st.accent = accent_; st.mode = mode_; st.hudVisible = hudVisible_;
    st.hudOpacity = renderer_->hud.opacity;
    st.isFullscreen = isFullscreen_; st.isSlideshow = isSlideshow_;
    st.isPanorama = isPanorama_; st.panoYawRad = panoYaw_; st.panoPitchRad = panoPitch_; st.panoFovDeg = panoFov_;
    st.zoom = zoom_; st.panX = panX_; st.panY = panY_; st.rotDeg = rotDeg_;
    st.flipScaleX = flipX_; st.flipScaleY = flipY_;
    st.openAlpha = openAlpha_; st.openScale = openScale_;
    st.showInfo = showInfo_; st.isLoading = isLoading_;
    st.loadingAlpha = loadingAlpha_; st.loadingPhase = loadingPhase_;
    st.image = image_; st.prevImage = prevImage_; st.crossfade = crossfade_;
    st.animFrameIdx = animFrameIdx_; st.currentIndex = currentIdx_;
    st.layout = layout_;
    st.hoveredAction = hoveredAction_; st.hoveredClose = hoveredClose_;
    st.errorTitle = errorTitle_; st.errorDetail = errorDetail_;
    const auto now = Clock::now();
    st.zoomBadgeAlpha = (zoomBadgeUntil_.time_since_epoch().count() > 0 && now < zoomBadgeUntil_) ? 1.0f : 0.0f;
    if (toastUntil_.time_since_epoch().count() > 0 && now < toastUntil_) { st.toastText = toastText_; st.toastAlpha = 1.0f; }
    (void)renderer_->render(w, h, dpi_, st);
}

void ViewerApp::show_toast(std::wstring msg) noexcept {
    toastText_ = std::move(msg);
    toastUntil_ = Clock::now() + std::chrono::milliseconds(kToastDurationMs);
    schedule_next_wake();
    render_now();
}

void ViewerApp::set_window_mode(bool fullscreen) noexcept {
    if (!hwnd_ || isFullscreen_ == fullscreen) return;
    isFullscreen_ = fullscreen;
    const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    if (fullscreen) {
        GetWindowPlacement(hwnd_, &savedPlacement_);
        HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(mon, &mi)) {
            SetWindowLongPtrW(hwnd_, GWL_STYLE, (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
            SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
    } else {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd_, &savedPlacement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    update_layout();
    fit_image_to_view(false);
}

void ViewerApp::copy_current_image() noexcept {
    if (!image_ || !image_->ok()) return;
    const size_t idx = (std::min)(animFrameIdx_, image_->frames.size() - 1u);
    show_toast(copy_frame_to_clipboard(hwnd_, image_->frames[idx]) ? L"已复制图像到剪贴板" : L"复制图像失败");
}

void ViewerApp::save_current_frame() noexcept {
    if (!image_ || !image_->ok()) return;
    wchar_t fileBuf[MAX_PATH] = L"frame.png";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"PNG 图像 (*.png)\0*.png\0";
    ofn.lpstrFile = fileBuf; ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"png"; ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn)) {
        const size_t idx = (std::min)(animFrameIdx_, image_->frames.size() - 1u);
        show_toast(save_frame_as_png(fileBuf, image_->frames[idx]) ? L"已保存 PNG" : L"保存 PNG 失败");
    }
}

void ViewerApp::delete_current_to_recycle_bin() noexcept {
    if (!image_ || opts_.smokeTest) return;
    coop::ui_d2d::AcrylicConfirmRequest req{};
    req.ownerHwnd = hwnd_;
    req.title = L"移至回收站";
    req.message = L"确定将当前图片移至回收站吗？";
    req.details.push_back({L"文件", file_name_of(image_->path)});
    req.confirmLabel = L"移至回收站";
    req.cancelLabel = L"取消";
    req.destructive = true;
    req.cancelOnDeactivate = false;
    if (coop::ui_d2d::ShowAcrylicConfirm(req) != coop::ui_d2d::AcrylicConfirmResult::Confirmed) {
        return;
    }
    std::wstring doubleNull = image_->path;
    doubleNull.push_back(L'\0'); doubleNull.push_back(L'\0');
    SHFILEOPSTRUCTW op{};
    op.hwnd = hwnd_; op.wFunc = FO_DELETE; op.pFrom = doubleNull.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_SILENT | FOF_NOCONFIRMATION;
    if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted) {
        open_path(siblings_.size() > 1u ? siblings_[(currentIdx_ + 1u) % siblings_.size()] : L"", true);
    }
}

void ViewerApp::open_file_dialog() noexcept {
    wchar_t fileBuf[4096]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = open_image_filter().c_str();
    ofn.lpstrFile = fileBuf; ofn.nMaxFile = 4096;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) open_path(fileBuf, true);
}

void ViewerApp::write_smoke_report(int exitCode) const noexcept {
    if (opts_.reportPath.empty()) return;
    try {
        std::ofstream ofs(opts_.reportPath, std::ios::binary | std::ios::trunc);
        if (!ofs) return;
        const bool ok = image_ && image_->ok();
        ofs << "{\"exit\":" << exitCode
            << ",\"ok\":" << (ok ? "true" : "false")
            << ",\"width\":" << (ok ? image_->width : 0)
            << ",\"height\":" << (ok ? image_->height : 0)
            << ",\"format\":\"" << (image_ ? image_->formatLabel : "") << "\""
            << ",\"decoder\":\"" << (image_ ? image_->decoderUsed : "") << "\""
            << ",\"fallback\":" << (image_ && image_->isSnapshotFallback ? "true" : "false")
            << ",\"errorCode\":" << (image_ ? static_cast<int>(image_->error) : 0)
            << "}\n";
    } catch (...) {}
}

void ViewerApp::begin_close() noexcept {
    if (hwnd_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

} // namespace coop::viewer
