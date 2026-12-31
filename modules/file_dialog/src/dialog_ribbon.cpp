// Purpose: Acrylic Ghost-icon floating ribbon for file_dialog (4 themes, favorites, reverse jump)
// Entry: DialogRibbonOverlay
// Layer: L4 file_dialog (private)
// Thread: UI thread only (zero WM_TIMER polling)
// Ownership: Owns HWND, AppearanceSubscription, Tooltip, and D2D COM resources via ComPtr
// License: GPL-3.0
#include "dialog_ribbon.h"
#include "dialog_navigator.h"
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <utility>

namespace coop::file_dialog::detail {
namespace {
constexpr const wchar_t* kRibbonClass = L"CoopTools.DialogRibbon";
constexpr UINT_PTR kCheckInitialTarget = 1;
constexpr float kGapDip = 2.0f;
constexpr float kSepSlotDip = 9.0f;
constexpr float kPadX = 6.0f;
constexpr float kPadY = 3.0f;
constexpr float kShadowMarginDip = 0.0f;
constexpr float kBtnHeightDip = 28.0f;
constexpr float kIconBtnWidthDip = 32.0f;
constexpr float kMaxFavLabelW = 112.0f;
constexpr size_t kMaxFavorites = 5;
bool visibleFrame(HWND w, RECT& frame) noexcept {
    if (SUCCEEDED(DwmGetWindowAttribute(w,DWMWA_EXTENDED_FRAME_BOUNDS,&frame,sizeof(frame))) &&
        !IsRectEmpty(&frame)) return true;
    return GetWindowRect(w,&frame) != FALSE;
}

struct GdiDcGuard {
    HWND hwnd{nullptr};
    HDC dc{nullptr};
    explicit GdiDcGuard(HWND w) noexcept : hwnd(w), dc(GetDC(w)) {}
    ~GdiDcGuard() { if (dc) ReleaseDC(hwnd, dc); }
};

struct MemDcGuard {
    HDC dc{nullptr};
    explicit MemDcGuard(HDC src) noexcept : dc(CreateCompatibleDC(src)) {}
    ~MemDcGuard() { if (dc) DeleteDC(dc); }
};

struct BitmapGuard {
    HBITMAP bmp{nullptr};
    explicit BitmapGuard(HBITMAP b) noexcept : bmp(b) {}
    ~BitmapGuard() { if (bmp) DeleteObject(bmp); }
};

float getDpiScaleForWindow(HWND hwnd) noexcept {
    if (hwnd && IsWindow(hwnd)) {
        const UINT dpi = GetDpiForWindow(hwnd);
        if (dpi > 0) return static_cast<float>(dpi) / 96.0f;
    }
    return 1.0f;
}

std::wstring folderLeafLabel(std::string_view utf8Path) {
    if (utf8Path.empty()) return {};
    std::wstring wp = utf8ToWide(utf8Path);
    std::filesystem::path p(wp);
    std::wstring leaf = p.filename().wstring();
    if (leaf.empty()) leaf = wp;
    if (leaf.size() > 18) { leaf.resize(17); leaf.push_back(L'…'); }
    return leaf;
}

float measureSingleLineWidth(IDWriteFactory* dwrite, std::wstring_view text,
                             const coop::ui_d2d::ThemeTokens& theme, float fontSize) noexcept {
    if (!dwrite || text.empty()) return 0.0f;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt;
    if (FAILED(dwrite->CreateTextFormat(
            theme.typography.uiFontFamily.data(), nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            fontSize, L"", fmt.GetAddressOf()))) return 0.0f;
    (void)fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite->CreateTextLayout(
            text.data(), static_cast<UINT32>(text.size()), fmt.Get(), 4000.0f, 100.0f,
            layout.GetAddressOf()))) return 0.0f;
    DWRITE_TEXT_METRICS tm{};
    if (FAILED(layout->GetMetrics(&tm))) return 0.0f;
    return std::ceil(tm.widthIncludingTrailingWhitespace);
}
} // namespace

DialogRibbonOverlay::~DialogRibbonOverlay() {
    hide();
    releaseDeviceResources();
}

bool DialogRibbonOverlay::querySystemDarkMode() noexcept {
    return coop::ui_d2d::QuerySystemDarkMode();
}

void DialogRibbonOverlay::setTheme(coop::ui_d2d::ThemeAccent accent, coop::ui_d2d::ThemeMode mode) noexcept {
    accent_ = accent;
    mode_ = mode;
    hasExplicitTheme_ = true;
    if (isVisible()) (void)render();
}

void DialogRibbonOverlay::setPosition(std::string_view posConfig) {
    posConfig_ = std::string(posConfig);
    hasLastDlgRect_ = false;
    if (isVisible()) reposition();
}

void DialogRibbonOverlay::setCallbacks(RibbonCallbacks callbacks) {
    callbacks_ = std::move(callbacks);
}

void DialogRibbonOverlay::setFavorites(std::vector<std::string> favorites) {
    favorites_ = std::move(favorites);
    if (favorites_.size() > kMaxFavorites) favorites_.resize(kMaxFavorites);
    if (isVisible()) (void)render();
}

void DialogRibbonOverlay::discardTargetResources() noexcept {
    noiseBrush_.Reset();
    dcTarget_.Reset();
}

void DialogRibbonOverlay::releaseDeviceResources() noexcept {
    discardTargetResources();
    iconCache_.Reset();
    dwriteFactory_.Reset();
    d2dFactory_.Reset();
}

bool DialogRibbonOverlay::ensureFactories() noexcept {
    if (!d2dFactory_) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf()))) {
            return false;
        }
    }
    if (!dwriteFactory_) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
            return false;
        }
    }
    if (!iconCache_.IsInitialized()) {
        if (FAILED(iconCache_.Initialize(d2dFactory_.Get()))) return false;
    }
    return true;
}

bool DialogRibbonOverlay::ensureWindow() noexcept {
    if (hwnd_ && IsWindow(hwnd_)) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    if (!GetClassInfoExW(inst, kRibbonClass, &wc)) {
        wc.lpfnWndProc = &DialogRibbonOverlay::wndProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
        wc.lpszClassName = kRibbonClass;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    }
    hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kRibbonClass, L"", WS_POPUP, 0, 0, 1, 1,
        nullptr, nullptr, inst, this);
    if (hwnd_) {
        appearanceSub_ = coop::ui_d2d::SubscribeAppearanceWindow(hwnd_, kMsgAppearance);
    }
    return hwnd_ != nullptr;
}

void DialogRibbonOverlay::stopWatching() noexcept {
    if (watching_ == this) watching_ = nullptr;
    if (lifetime_) { UnhookWinEvent(lifetime_); lifetime_ = nullptr; }
    if (location_) { UnhookWinEvent(location_); location_ = nullptr; }
    if (foreground_) { UnhookWinEvent(foreground_); foreground_ = nullptr; }
}

void CALLBACK DialogRibbonOverlay::onDialogEvent(HWINEVENTHOOK hook, DWORD event, HWND window,
                                                 LONG object, LONG child, DWORD, DWORD) noexcept {
    auto* self = watching_;
    if (!self) return;
    if (hook == self->lifetime_) {
        if (window == self->targetToken_.hwnd && object == OBJID_WINDOW && child == CHILDID_SELF &&
            (event == EVENT_OBJECT_DESTROY || event == EVENT_OBJECT_HIDE)) {
            self->hide();
        }
        return;
    }
    if (hook == self->location_) {
        if (window == self->targetToken_.hwnd && object == OBJID_WINDOW && child == CHILDID_SELF &&
            event == EVENT_OBJECT_LOCATIONCHANGE) {
            try { self->reposition(); } catch (...) { self->hide(); }
        }
        return;
    }
    if (hook == self->foreground_ && event == EVENT_SYSTEM_FOREGROUND) {
        if (window != self->targetToken_.hwnd && window != self->hwnd_) {
            self->hide();
        }
    }
}

bool DialogRibbonOverlay::showForDialog(HWND targetDialog, std::string_view quickJumpHotkey) {
    if (watching_ && watching_ != this) return false;
    if (hwnd_ && IsWindowVisible(hwnd_)) ShowWindow(hwnd_,SW_HIDE);
    stopWatching();
    hasLastDlgRect_ = false;
    lastDlgRect_ = {};
    lastMonitor_ = nullptr;
    lastWorkArea_ = {};
    lastMonScale_ = 1.0f;
    const auto tok = captureDialogToken(targetDialog);
    if (!validateDialogToken(tok)) { hide(); return false; }
    targetToken_ = tok;
    HWND address{};
    currentFolder_ = utf8ToWide(DialogNavigator::getCurrentDialogFolderFast(targetDialog,address));
    quickJumpShortcut_ = utf8ToWide(quickJumpHotkey);
    if (!hasExplicitTheme_) {
        const auto app = coop::ui_d2d::CurrentAppearance();
        accent_ = app.accent;
        mode_ = app.mode;
    }
    if (!ensureWindow() || !ensureFactories()) {
        hide();
        return false;
    }
    // Observe the dialog's own UI thread for close/hide/move and foreground changes to hide on switch.
    DWORD pid{};
    const DWORD tid = GetWindowThreadProcessId(targetDialog, &pid);
    wchar_t cls[32]{};
    if (tid && pid && pid == tok.pid && pid != GetCurrentProcessId() &&
        targetDialog == GetForegroundWindow() && IsWindowVisible(targetDialog) &&
        !IsIconic(targetDialog) &&
        GetClassNameW(targetDialog, cls, 32) && !wcscmp(cls, L"#32770")) {
        lifetime_ = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, nullptr,
                                    onDialogEvent, pid, tid, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        location_ = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                                    onDialogEvent, pid, tid, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        foreground_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                      onDialogEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    }
    if (!lifetime_ || !location_ || !foreground_) { hide(); return false; }
    watching_ = this;
    reposition();
    if (!hwnd_ || targetDialog != GetForegroundWindow() || !IsWindowVisible(targetDialog) ||
        IsIconic(targetDialog) || !validateDialogToken(targetToken_)) {
        hide();
        return false;
    }
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    // A shell dialog can close in the same dispatch as the initial show.
    // Recheck once after the transition, then rely solely on WinEvents.
    if (!SetTimer(hwnd_, kCheckInitialTarget, 150, nullptr)) {
        hide();
        return false;
    }
    return true;
}

void DialogRibbonOverlay::hide() noexcept {
    pressedIndex_ = -1;
    if (hwnd_ && IsWindow(hwnd_)) {
        if (GetCapture() == hwnd_) ReleaseCapture();
        KillTimer(hwnd_, kCheckInitialTarget);
        ShowWindow(hwnd_, SW_HIDE);
    }
    stopWatching();
    tooltip_.Shutdown();
    appearanceSub_.Reset();
    if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    targetToken_ = {};
    hasLastDlgRect_ = false;
    lastDlgRect_ = {};
    lastMonitor_ = nullptr;
    lastWorkArea_ = {};
    lastMonScale_ = 1.0f;
    items_.clear();
    hoverIndex_ = -1;
    pressedIndex_ = -1;
    trackingLeave_ = false;
}

void DialogRibbonOverlay::reposition() {
    if (!hwnd_ || !IsWindow(hwnd_) || !validateDialogToken(targetToken_) ||
        !IsWindowVisible(targetToken_.hwnd) || IsIconic(targetToken_.hwnd) ||
        GetForegroundWindow() != targetToken_.hwnd) {
        hide();
        return;
    }
    RECT dlgRect{};
    if (!visibleFrame(targetToken_.hwnd,dlgRect)) { hide(); return; }
    const bool moved = hasLastDlgRect_;
    const bool resized = !moved || dlgRect.right-dlgRect.left != lastDlgRect_.right-lastDlgRect_.left;
    lastDlgRect_ = dlgRect;
    hasLastDlgRect_ = true;
    if (moved && isVisible()) tooltip_.Hide();

    const HMONITOR hmon = MonitorFromWindow(targetToken_.hwnd, MONITOR_DEFAULTTONEAREST);
    {
        lastMonitor_ = hmon;
        lastWorkArea_ = dlgRect;
        lastMonScale_ = 1.0f;
        if (hmon) {
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(hmon, &mi)) lastWorkArea_ = mi.rcWork;
        }
        const auto monitors = coop::ui_d2d::HudAvoidanceEngine::EnumerateSystemMonitors();
        const coop::ui_d2d::RectF anchor{
            static_cast<float>(dlgRect.left), static_cast<float>(dlgRect.top),
            static_cast<float>(dlgRect.right), static_cast<float>(dlgRect.bottom)};
        if (const auto* mon = coop::ui_d2d::HudAvoidanceEngine::SelectMonitorForAnchor(monitors, anchor)) {
            lastWorkArea_ = {static_cast<LONG>(mon->workAreaPx.left), static_cast<LONG>(mon->workAreaPx.top),
                             static_cast<LONG>(mon->workAreaPx.right), static_cast<LONG>(mon->workAreaPx.bottom)};
            lastMonScale_ = mon->ScaleX();
        }
    }
    const float newScale = computeEffectiveDialogDpiScale(getDpiScaleForWindow(targetToken_.hwnd), lastMonScale_);
    if (resized || std::fabs(newScale - dpiScale_) > 0.01f) {
        dpiScale_ = newScale;
        if (!render()) { hide(); return; }
    }
    int x = 0, y = 0, avail = 0;
    if (!computeSafeRibbonPlacement(dlgRect, lastWorkArea_, dpiScale_, widthPx_, heightPx_, posConfig_, x, y, avail)) {
        hide();
        return;
    }
    HWND above=GetWindow(targetToken_.hwnd,GW_HWNDPREV);
    UINT flags=SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (above==hwnd_) flags |= SWP_NOZORDER;
    if (!SetWindowPos(hwnd_,above ? above : HWND_TOP,x,y,widthPx_,heightPx_,flags)) hide();
}

int DialogRibbonOverlay::hitTestItem(LPARAM lp) const noexcept {
    if (!std::isfinite(dpiScale_) || dpiScale_ <= 0.0f) return -1;
    const float dx = static_cast<float>(GET_X_LPARAM(lp)) / dpiScale_;
    const float dy = static_cast<float>(GET_Y_LPARAM(lp)) / dpiScale_;
    for (size_t i = 0; i < items_.size(); ++i) {
        const auto& r = items_[i].rect;
        if (dx >= r.left && dx <= r.right && dy >= r.top && dy <= r.bottom) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool DialogRibbonOverlay::isTargetDialogForeground() const noexcept {
    if (!targetToken_.hwnd) return false;
    const HWND fg = GetForegroundWindow();
    if (fg == targetToken_.hwnd) return true;
    return fg == nullptr && targetToken_.pid == GetCurrentProcessId() &&
           GetActiveWindow() == targetToken_.hwnd;
}

void DialogRibbonOverlay::updateTooltip(int hitIndex) noexcept {
    if (!hwnd_ || hitIndex < 0 || static_cast<size_t>(hitIndex) >= items_.size()) {
        tooltip_.Hide();
        return;
    }
    if (!tooltip_.IsInitialized() && !tooltip_.Initialize(GetModuleHandleW(nullptr))) return;
    RECT rc{};
    if (!GetWindowRect(hwnd_, &rc)) return;
    const auto& it = items_[static_cast<size_t>(hitIndex)];
    const auto monitors = coop::ui_d2d::HudAvoidanceEngine::EnumerateSystemMonitors();
    const coop::ui_d2d::RectF tb{static_cast<float>(rc.left), static_cast<float>(rc.top),
                                 static_cast<float>(rc.right), static_cast<float>(rc.bottom)};
    const auto* mon = coop::ui_d2d::HudAvoidanceEngine::SelectMonitorForAnchor(monitors, tb);
    const coop::ui_d2d::RectF vp = mon ? mon->workAreaPx : coop::ui_d2d::RectF{0, 0, 1920, 1040};
    coop::ui_d2d::TooltipSpec spec{};
    const auto fullPath = utf8ToWide(it.payload);
    spec.label = fullPath.empty() ? it.label : fullPath;
    spec.shortcut = it.shortcut;
    spec.anchorRectPx = {tb.left + it.rect.left * dpiScale_, tb.top + it.rect.top * dpiScale_,
                         tb.left + it.rect.right * dpiScale_, tb.top + it.rect.bottom * dpiScale_};
    spec.toolbarRectPx = tb;
    spec.viewportRectPx = vp;
    spec.dpiScale = dpiScale_;
    (void)tooltip_.Show(spec);
}

bool DialogRibbonOverlay::render() noexcept {
    if (!hwnd_ || !IsWindow(hwnd_) || !ensureFactories()) return false;
    // Match the target caption even when docked below the dialog.
    BOOL darkCaption{};
    const bool dark = SUCCEEDED(DwmGetWindowAttribute(targetToken_.hwnd,
        DWMWA_USE_IMMERSIVE_DARK_MODE, &darkCaption, sizeof(darkCaption))) && darkCaption;
    const auto& theme = coop::ui_d2d::GetThemeTokens(accent_,
        dark && !hasExplicitTheme_ ? coop::ui_d2d::ThemeMode::Dark : mode_, querySystemDarkMode());
    const auto& mat = coop::ui_d2d::GetAcrylicMaterial(theme);
    const bool useWin10Tint = (coop::ui_d2d::DetectDefaultBackdropTier() != coop::ui_d2d::WindowsBackdropTier::Win11DwmAcrylic);
    dpiScale_ = computeEffectiveDialogDpiScale(
        getDpiScaleForWindow(targetToken_.hwnd ? targetToken_.hwnd : hwnd_), lastMonScale_);

    items_.clear();
    const float m = kShadowMarginDip;
    float x = m + kPadX;
    const float y = m + kPadY;

    auto addAction = [&](RibbonItem::Kind kind, coop::ui_d2d::IconId icon, std::wstring label,
                         std::wstring shortcut, float w) {
        RibbonItem item{};
        item.kind = kind;
        item.icon = icon;
        item.label = std::move(label);
        item.shortcut = std::move(shortcut);
        item.rect = D2D1::RectF(x, y, x + w, y + kBtnHeightDip);
        items_.push_back(std::move(item));
        x += w + kGapDip;
    };

    addAction(RibbonItem::Kind::QuickJump, coop::ui_d2d::IconId::ToolFileDialog,
              coop::ui_d2d::ResolveHudText("ribbon.jump"), quickJumpShortcut_, kIconBtnWidthDip);
    addAction(RibbonItem::Kind::ReverseJump, coop::ui_d2d::IconId::ToolSync,
              coop::ui_d2d::ResolveHudText("ribbon.sync"), L"", kIconBtnWidthDip);
    addAction(RibbonItem::Kind::InlineSearch, coop::ui_d2d::IconId::ToolOmniSearch,
              coop::ui_d2d::ResolveHudText("ribbon.search"), L"", kIconBtnWidthDip);

    float sepCenterX = -1.0f;
    if (!favorites_.empty()) {
        sepCenterX = x + kSepSlotDip * 0.5f - kGapDip * 0.5f;
        x += kSepSlotDip;
        for (const auto& fav : favorites_) {
            std::wstring leaf = folderLeafLabel(fav);
            if (leaf.empty()) continue;
            while (leaf.size() > 1 && measureSingleLineWidth(dwriteFactory_.Get(),leaf,theme,12.f) > kMaxFavLabelW) {
                leaf.pop_back();
                if (leaf.size() > 1 && IS_LOW_SURROGATE(leaf.back())) leaf.pop_back();
                leaf.back() = L'…';
            }
            const float textW = measureSingleLineWidth(dwriteFactory_.Get(), leaf, theme, 12.f);
            const float w = 26.0f + textW + 10.0f;
            RibbonItem item{};
            item.kind = RibbonItem::Kind::Favorite;
            item.icon = coop::ui_d2d::IconId::ToolBookmarks;
            item.label = leaf;
            item.payload = fav;
            item.rect = D2D1::RectF(x, y, x + w, y + kBtnHeightDip);
            items_.push_back(std::move(item));
            x += w + kGapDip;
        }
    }

    RECT dialog{};
    if (!visibleFrame(targetToken_.hwnd,dialog)) return false;
    LONG usable=dialog.right-dialog.left;
    if (!IsRectEmpty(&lastWorkArea_)) usable=(std::min)(usable,lastWorkArea_.right-lastWorkArea_.left);
    const float available = static_cast<float>(usable)/dpiScale_ - 21.f;
    while (items_.size()>3 && items_.back().rect.right+kPadX+m>available)
        items_.pop_back();
    if (items_.size()==3) sepCenterX=-1.f;
    x=items_.back().rect.right+kGapDip;
    float expansion[3]{};
    float extra = 0.f;
    for (size_t i=0; i<3; ++i) {
        expansion[i] = 40.f + measureSingleLineWidth(dwriteFactory_.Get(),items_[i].label,theme,12.f)
                       - kIconBtnWidthDip;
        extra += expansion[i];
    }
    const bool expanded = x + kPadX + extra <= available;
    if (expanded) {
        float offset = 0.f;
        for (size_t i=0; i<items_.size(); ++i) {
            items_[i].rect.left += offset;
            if (i < 3) offset += expansion[i];
            items_[i].rect.right += offset;
        }
        if (sepCenterX > 0.f) sepCenterX += extra;
        x += extra;
    }
    const int itemCount = static_cast<int>(items_.size());
    if (hoverIndex_ < 0 || hoverIndex_ >= itemCount) hoverIndex_ = -1;
    if (pressedIndex_ < 0 || pressedIndex_ >= itemCount) pressedIndex_ = -1;
    const float panelW = (x - kGapDip) + kPadX - m;
    const float panelH = kBtnHeightDip + kPadY * 2.0f;
    const float totalDipW = panelW + m * 2.0f;
    const float totalDipH = panelH + m * 2.0f;
    widthPx_ = (std::max)(1, static_cast<int>(std::ceil(totalDipW * dpiScale_)));
    heightPx_ = (std::max)(1, static_cast<int>(std::ceil(totalDipH * dpiScale_)));

    GdiDcGuard screen(nullptr);
    MemDcGuard mem(screen.dc);
    if (!mem.dc) return false;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = widthPx_;
    bmi.bmiHeader.biHeight = -heightPx_;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    BitmapGuard bmp(CreateDIBSection(mem.dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
    if (!bmp.bmp) return false;
    HGDIOBJ oldObj = SelectObject(mem.dc, bmp.bmp);
    struct SelRestore { HDC dc; HGDIOBJ o; ~SelRestore() { if (dc && o) SelectObject(dc, o); } } sel{mem.dc, oldObj};

    if (!dcTarget_) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f * dpiScale_, 96.0f * dpiScale_);
        if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, dcTarget_.GetAddressOf()))) return false;
    }
    dcTarget_->SetDpi(96.0f * dpiScale_, 96.0f * dpiScale_);
    RECT bindRc{0, 0, widthPx_, heightPx_};
    if (FAILED(dcTarget_->BindDC(mem.dc, &bindRc))) { discardTargetResources(); return false; }

    dcTarget_->BeginDraw();
    dcTarget_->Clear(D2D1::ColorF(0, 0, 0, 0));
    const D2D1_RECT_F panelRc = D2D1::RectF(m, m, m + panelW, m + panelH);
    (void)coop::ui_d2d::DrawAcrylicPanel(dcTarget_.Get(), panelRc, mat, theme.radii.card, &noiseBrush_, false, useWin10Tint);
    if (sepCenterX > 0.0f) {
        (void)coop::ui_d2d::DrawAcrylicSeparator(
            dcTarget_.Get(), D2D1::RectF(sepCenterX - 1.0f, panelRc.top, sepCenterX + 1.0f, panelRc.bottom),
            true, mat, 7.0f);
    }
    for (size_t i = 0; i < items_.size(); ++i) {
        const auto& it = items_[i];
        coop::ui_d2d::GhostButtonSpec spec{};
        spec.icon = it.icon;
        spec.iconSizeDip = 15.0f;
        spec.fontSizeDip = 12.0f;
        if (expanded || it.kind == RibbonItem::Kind::Favorite) spec.label = it.label;
        if (!it.payload.empty() && !currentFolder_.empty() &&
            _wcsicmp(utf8ToWide(it.payload).c_str(), currentFolder_.c_str()) == 0) {
            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> fill;
            if (SUCCEEDED(dcTarget_->CreateSolidColorBrush(theme.colors.tile,&fill))) {
                const auto r = theme.radii.control;
                dcTarget_->FillRoundedRectangle(D2D1::RoundedRect(it.rect,r,r),fill.Get());
            }
        }
        using State = coop::ui_d2d::GhostButtonState;
        const auto st = pressedIndex_ >= 0
            ? ((static_cast<int>(i) == pressedIndex_ && hoverIndex_ == pressedIndex_) ? State::Pressed : State::Normal)
            : (static_cast<int>(i) == hoverIndex_ ? State::Hovered : State::Normal);
        (void)coop::ui_d2d::DrawGhostIconButton(
            dcTarget_.Get(), dwriteFactory_.Get(), &iconCache_, it.rect, spec, mat, theme, st);
    }

    const HRESULT endHr = dcTarget_->EndDraw();
    if (endHr == D2DERR_RECREATE_TARGET) { discardTargetResources(); return false; }
    if (FAILED(endHr)) return false;
    SIZE sz{widthPx_, heightPx_};
    POINT src{0, 0};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    return UpdateLayeredWindow(hwnd_,screen.dc,nullptr,&sz,mem.dc,&src,0,&bf,ULW_ALPHA)!=FALSE;
}

LRESULT CALLBACK DialogRibbonOverlay::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    auto* self = reinterpret_cast<DialogRibbonOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_TIMER && wp == kCheckInitialTarget) {
        KillTimer(hwnd, kCheckInitialTarget);
        if (!IsWindowVisible(self->targetToken_.hwnd) || IsIconic(self->targetToken_.hwnd) ||
            GetForegroundWindow() != self->targetToken_.hwnd || !validateDialogToken(self->targetToken_))
            self->hide();
        return 0;
    }
    if (msg == kMsgAppearance) {
        const auto app = coop::ui_d2d::CurrentAppearance();
        self->accent_ = app.accent;
        self->mode_ = app.mode;
        self->hasExplicitTheme_ = false;
        if (self->isVisible()) (void)self->render();
        return 0;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_MOUSEMOVE) {
        if (!self->trackingLeave_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            if (TrackMouseEvent(&tme)) self->trackingLeave_ = true;
        }
        const int hit = self->hitTestItem(lp);
        if (hit != self->hoverIndex_) {
            self->hoverIndex_ = hit;
            (void)self->render();
            if (self->pressedIndex_ < 0) self->updateTooltip(hit);
            else self->tooltip_.Hide();
        } else if (self->pressedIndex_ >= 0) {
            self->tooltip_.Hide();
        }
        return 0;
    }
    if (msg == WM_MOUSELEAVE) {
        self->trackingLeave_ = false;
        if (self->hoverIndex_ != -1) {
            self->hoverIndex_ = -1;
            self->updateTooltip(-1);
            (void)self->render();
        }
        return 0;
    }
    if (msg == WM_CAPTURECHANGED) {
        if (self->pressedIndex_ != -1) {
            self->pressedIndex_ = -1;
            (void)self->render();
        }
        return 0;
    }
    if (msg == WM_LBUTTONDOWN) {
        const int hit = self->hitTestItem(lp);
        self->hoverIndex_ = hit;
        self->pressedIndex_ = hit;
        self->tooltip_.Hide();
        if (hit >= 0) SetCapture(hwnd);
        (void)self->render();
        return 0;
    }
    if (msg == WM_LBUTTONUP) {
        const int pressed = std::exchange(self->pressedIndex_, -1);
        if (GetCapture() == hwnd) ReleaseCapture();
        const int hit = self->hitTestItem(lp);
        self->hoverIndex_ = hit;
        (void)self->render();
        if (pressed < 0 || pressed != hit || static_cast<size_t>(pressed) >= self->items_.size()) return 0;
        if (self->invokingCallback_ || !validateDialogToken(self->targetToken_) ||
            !self->isTargetDialogForeground()) return 0;
        const auto kind = self->items_[static_cast<size_t>(pressed)].kind;
        const std::string payload = self->items_[static_cast<size_t>(pressed)].payload;
        self->invokingCallback_ = true;
        struct Reset { bool& f; ~Reset() { f = false; } } guard{self->invokingCallback_};
        try {
            if (kind == RibbonItem::Kind::QuickJump && self->callbacks_.onQuickJump) self->callbacks_.onQuickJump();
            else if (kind == RibbonItem::Kind::ReverseJump && self->callbacks_.onReverseJump) self->callbacks_.onReverseJump();
            else if (kind == RibbonItem::Kind::InlineSearch && self->callbacks_.onInlineSearch) self->callbacks_.onInlineSearch();
            else if (kind == RibbonItem::Kind::Favorite && self->callbacks_.onSelectFavorite) self->callbacks_.onSelectFavorite(payload);
        } catch (...) {}
        return 0;
    }
    if (msg == WM_DPICHANGED) {
        self->hasLastDlgRect_ = false;
        self->lastMonitor_ = nullptr;
        self->reposition();
        (void)self->render();
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        self->stopWatching();
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->tooltip_.Shutdown();
        self->appearanceSub_.Reset();
        self->hwnd_ = nullptr;
        self->targetToken_ = {};
        self->hasLastDlgRect_ = false;
        self->lastDlgRect_ = {};
        self->lastMonitor_ = nullptr;
        self->lastWorkArea_ = {};
        self->lastMonScale_ = 1.0f;
        self->items_.clear();
        self->hoverIndex_ = self->pressedIndex_ = -1;
        self->trackingLeave_ = false;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace coop::file_dialog::detail
