// Purpose: Modeless, cancellable File Locksmith results and actions
// Entry: LockWindow::show
// Layer: L4 file_dialog
// Thread: UI owns controls and decisions, pool performs read-only scans
// Ownership: One coalescing mailbox, no pointer payloads in posted messages
// License: GPL-3.0
#include "lock_window.h"
#include <coop/WindowIcon.h>
#include "lock_i18n.h"
#include <utility>
#include "dialog_ribbon.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <mutex>

namespace coop::file_dialog::detail {
namespace {
using LK = LockKey;
using namespace ui_d2d;
constexpr UINT ready = WM_APP + 270;
constexpr UINT kMsgAppearance = WM_APP + 271;
constexpr wchar_t windowClass[] = L"CoopTools.FileLocksmith";
constexpr wchar_t nodeClass[] = L"CoopTools.FileLocksmith.Node";
enum Control : int { Summary = 102, Owners, Refresh = 105, Unlock, Close };
constexpr int rowBase = 1000;
std::wstring reason(const FileLockProcessInfo& row) {
    std::wstring text;
    if (row.viaHandleScan) text = LockText(LK::Handle);
    if (row.viaModule) { if (!text.empty()) text += L" · "; text += LockText(LK::Module); }
    if (row.viaRestartManager) { if (!text.empty()) text += L" · "; text += LockText(LK::Restart); }
    if (row.exePath.empty() || !row.creationTicks) text += std::wstring(L"  /  ") + LockText(LK::Identity);
    else if (row.risk == LockProcessRisk::Explorer) text += std::wstring(L"  /  ") + LockText(LK::Explorer);
    else if (row.risk != LockProcessRisk::Normal || row.protectedOwner) text += std::wstring(L"  /  ") + LockText(LK::Protected);
    return text;
}

bool eligible(const FileLockProcessInfo& row) {
    return row.risk == LockProcessRisk::Normal && !row.protectedOwner && !row.lockedPaths.empty() &&
        row.creationTicks && !FileLocksmithEngine::isProtectedProcess(row.pid, row.exePath);
}

} // namespace

struct LockWindow::Mailbox {
    struct Request {
        HWND window;
        std::wstring path;
        DWORD pid;
        uint64_t generation;
        std::stop_token stop;
    };
    struct Result {
        uint64_t generation;
        FileLockScanResult scan;
    };
    std::mutex mutex;
    std::stop_source source;
    std::optional<Request> pending;
    std::optional<Result> result;
    bool active{};

    void invalidate() {
        std::lock_guard guard(mutex);
        source.request_stop();
        pending.reset();
        result.reset();
    }

    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void* context) noexcept {
        std::unique_ptr<std::shared_ptr<Mailbox>> keep(static_cast<std::shared_ptr<Mailbox>*>(context));
        auto& box = **keep;
        for (;;) {
            std::unique_lock guard(box.mutex);
            if (!box.pending) { box.active = false; return; }
            auto request = std::move(*box.pending);
            box.pending.reset();
            guard.unlock();
            FileLockScanResult reply;
            try {
                reply = FileLocksmithEngine::scanTargetLocks(request.path, 2500, request.pid, request.stop);
            } catch (...) { reply.error = ERROR_GEN_FAILURE; }
            guard.lock();
            if (!request.stop.stop_requested()) {
                box.result.emplace(Result{request.generation, std::move(reply)});
                PostMessageW(request.window, ready, static_cast<WPARAM>(request.generation), 0);
            }
        }
    }
    bool submit(const std::shared_ptr<Mailbox>& self, HWND window, const std::wstring& path, DWORD pid,
                uint64_t generation) {
        std::lock_guard guard(mutex);
        source.request_stop();
        result.reset();
        source = std::stop_source{};
        pending.emplace(Request{window, path, pid, generation, source.get_token()});
        if (active) return true;
        auto hold = std::make_unique<std::shared_ptr<Mailbox>>(self);
        auto* context = hold.release();
        active = TrySubmitThreadpoolCallback(run, context, nullptr) != FALSE;
        if (!active) { hold.reset(context); pending.reset(); }
        return active;
    }
};

LockWindow::~LockWindow() { dismiss(); }

Status LockWindow::show(std::wstring path) {
    if (prompting_) return Status::Busy;
    if (!mailbox_) mailbox_ = std::make_shared<Mailbox>();
    if (!window_) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = procedure;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hIcon = LoadIconW(cls.hInstance, MAKEINTRESOURCEW(101));
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = windowClass;
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return Status::Failed;
        dpi_ = static_cast<int>(GetDpiForSystem());
        POINT pt{};
        GetCursorPos(&pt);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (!GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &monitor)) return Status::Failed;
        const auto& work = monitor.rcWork;
        if (!CreateWindowExW(WS_EX_APPWINDOW, windowClass, (ResolveHudText("locksmith.title") + L"  ·  Co-op Tools").c_str(),
            WS_POPUP | WS_SYSMENU, work.left, work.top, px(720), px(340),
            nullptr, nullptr, cls.hInstance, this)) return Status::Failed;
        int width = std::min<int>(work.right-work.left, px(720));
        int height = std::min<int>(work.bottom-work.top, px(340));
        SetWindowPos(window_, nullptr, (work.left+work.right-width)/2, (work.top+work.bottom-height)/2,
                     width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    target_ = std::move(path);
    focus_ = Refresh;
    const bool started = start();
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
    SetFocus(window_);
    return started ? Status::Ok : Status::Failed;
}

void LockWindow::dismiss() noexcept {
    if (window_) DestroyWindow(window_);
}

void LockWindow::clear() {
    forceConfirmed_ = false;
    ++generation_;
    if (mailbox_) mailbox_->invalidate();
    working_ = false;
    confirmed_.reset();
    scan_ = {};
    selected_ = pressed_ = hover_ = -1;
    first_ = 0;
    if (unlock_) EnableWindow(unlock_, FALSE);
}

void LockWindow::status(const std::wstring& text) {
    statusText_ = text;
    SetWindowTextW(summary_, text.c_str());
    SetWindowTextW(refresh_, ResolveHudText(working_ ? "locksmith.cancel" : "locksmith.refresh").c_str());
    updateSelection();
}

void LockWindow::cancel() {
    clear();
    status(LockText(LK::Cancelled));
}

bool LockWindow::start(std::optional<ProcessIdentity> owner) {
    clear();
    confirmed_ = std::move(owner);
    working_ = mailbox_->submit(mailbox_, window_, target_, confirmed_ ? confirmed_->pid : onlyPid_, generation_);
    if (!working_) { confirmed_.reset(); status(LockText(LK::StartError)); return false; }
    status(confirmed_ ? LockText(LK::Checking) : LockText(LK::Scanning));
    return true;
}

void LockWindow::complete(WPARAM generation) {
    if (static_cast<uint64_t>(generation) != generation_) return;
    {
        std::lock_guard guard(mailbox_->mutex);
        if (!working_ || !mailbox_->result || mailbox_->result->generation != generation_) return;
        scan_ = std::move(mailbox_->result->scan);
        mailbox_->result.reset();
    }
    working_ = false;
    if (confirmed_) {
        finishConfirmation();
        return;
    }
    if (!scan_.ok) {
        if (scan_.error == ERROR_FILE_NOT_FOUND || scan_.error == ERROR_PATH_NOT_FOUND)
            status(LockText(LK::Missing));
        else if (scan_.error == ERROR_ACCESS_DENIED) status(LockText(LK::Denied));
        else status(std::wstring(LockText(LK::ErrorCode)) + L" " + std::to_wstring(scan_.error));
        return;
    }
    if (!scan_.processes.empty()) selected_ = 0;
    // Leave room for two owners and grow to four before enabling scrolling.
    RECT bounds{};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (GetWindowRect(window_, &bounds) &&
        GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const int rows = std::clamp(static_cast<int>(scan_.processes.size()), 2, 4);
        const auto& work = monitor.rcWork;
        const int height = std::min<int>(work.bottom-work.top, px(192) + rows*px(74));
        const int top = std::clamp<int>((bounds.top+bounds.bottom-height)/2, work.top, work.bottom-height);
        SetWindowPos(window_, nullptr, bounds.left, top, bounds.right-bounds.left, height,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    std::wstring summary = scan_.processes.empty() ? LockText(LK::Free) :
        std::wstring(LockText(LK::Owners)) + L" " + std::to_wstring(scan_.processes.size());
    if (scan_.incomplete) summary += std::wstring(L"   ·   ") + LockText(LK::Incomplete);
    if (scan_.inaccessibleProcessCount)
        summary += std::wstring(L"   ·   ") + LockText(LK::Skipped) + L" " + std::to_wstring(scan_.inaccessibleProcessCount);
    status(summary + L"   ·   " + std::to_wstring(scan_.elapsedMs) + L" ms");
}

void LockWindow::updateSelection() {
    const auto index = static_cast<size_t>(selected_);
    const auto* row = index < scan_.processes.size() ? &scan_.processes[index] : nullptr;
    const bool allowed = row && eligible(*row);
    EnableWindow(unlock_, allowed);
    hint(!row ? LockText(LK::RefreshHint) :
        !allowed ? LockText(LK::ReadOnly) :
        scan_.isDirectory ? LockText(LK::FolderHint) :
        LockText(LK::ForceHint));
}


void LockWindow::hint(const std::wstring& text) {
    hintText_ = text;
    InvalidateRect(window_, nullptr, FALSE);
}

// Nonvisual nodes expose row captions and commands to existing automation.
// All pixels, hit tests, focus and keyboard navigation belong to the surface.
LRESULT CALLBACK LockWindow::automation(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    auto* self = reinterpret_cast<LockWindow*>(GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    const int id = GetDlgCtrlID(hwnd);
    try {
        if (id == Refresh && msg == BM_CLICK) { self->activate(Refresh); return 0; }
        if (id == Owners) {
            if (msg == WM_GETTEXT || msg == WM_GETTEXTLENGTH) {
                const auto& scan = self->scan_;
                if (self->working_ || !scan.ok || scan.incomplete || scan.processes.size() != 1) return 0;
                const auto& row = scan.processes.front();
                const auto line = row.displayName + L" · PID " + std::to_wstring(row.pid) + L" · " + reason(row);
                if (msg == WM_GETTEXTLENGTH) return static_cast<LRESULT>(line.size());
                if (!wp || !lp) return 0;
                auto* dst = reinterpret_cast<wchar_t*>(lp);
                const auto count = std::min<size_t>(wp-1,line.size());
                std::copy_n(line.data(), count, dst);
                dst[count] = 0;
                return static_cast<LRESULT>(count);
            }
            if (msg == LB_GETCOUNT) return static_cast<LRESULT>(self->scan_.processes.size());
            if (msg == LB_GETCURSEL) return self->selected_;
            if (msg == LB_GETTEXTLEN || msg == LB_GETTEXT) {
                if (wp >= self->scan_.processes.size()) return LB_ERR;
                const auto& row = self->scan_.processes[wp];
                const auto text = row.displayName + L" · PID " + std::to_wstring(row.pid) + L" · " + reason(row);
                if (msg == LB_GETTEXT && lp) std::copy_n(text.c_str(), text.size()+1, reinterpret_cast<wchar_t*>(lp));
                return static_cast<LRESULT>(text.size());
            }
        }
    } catch (...) { return LB_ERR; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool LockWindow::createControls() {
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(write_.GetAddressOf())))) return false;
    WNDCLASSW cls{};
    cls.lpfnWndProc = automation;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = nodeClass;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    auto node = [&](Control id) {
        return CreateWindowExW(0, nodeClass, nullptr, WS_CHILD, 0,0,0,0, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), cls.hInstance, nullptr);
    };
    summary_ = node(Summary);
    list_ = node(Owners);
    refresh_ = node(Refresh);
    unlock_ = node(Unlock);
    if (unlock_) SetWindowTextW(unlock_,ResolveHudText("locksmith.unlock").c_str());
    if (!summary_ || !list_ || !refresh_ || !unlock_) return false;
    appearanceSub_ = SubscribeAppearanceWindow(window_, kMsgAppearance);
    if (!hasExplicitTheme_) {
        const auto app = CurrentAppearance();
        accent_ = app.accent;
        mode_ = app.mode;
    }
    setTheme(accent_, mode_);
    return surface_.IsInitialized();
}

void LockWindow::setTheme(ThemeAccent accent, ThemeMode mode) noexcept {
    accent_ = accent;
    mode_ = mode;
    hasExplicitTheme_ = true;
    if (!window_ || !unlock_) return;
    theme_ = &GetThemeTokens(accent, mode, QuerySystemDarkMode());
    dpi_ = static_cast<int>(GetDpiForWindow(window_));
    if (surface_.IsInitialized()) (void)surface_.UpdateTheme({theme_->mode});
    layout();
}

void LockWindow::layout() {
    if (!theme_) return;
    RECT rc{};
    GetClientRect(window_, &rc);
    if (!rc.right || !rc.bottom) return;
    if (!surface_.IsInitialized()) (void)surface_.Initialize(window_, rc.right, rc.bottom, {theme_->mode});
    else if (FAILED(surface_.Resize(rc.right, rc.bottom))) surface_.Reset();
    minimumWidth_ = px(480);
    minimumHeight_ = px(305);
    closeRect_ = {rc.right-px(46),0,rc.right,px(44)};
    unlockRect_ = {rc.right-px(144),rc.bottom-px(54),rc.right-px(20),rc.bottom-px(18)};
    refreshRect_ = {unlockRect_.left-px(132),unlockRect_.top,unlockRect_.left-px(8),unlockRect_.bottom};
    rows_ = {px(20),px(96),rc.right-px(20),rc.bottom-px(94)};
    rowHeight_ = px(74);
    visible_ = std::max<int>(1,(rows_.bottom-rows_.top)/rowHeight_);
    first_ = std::clamp(first_,0,std::max<int>(0,static_cast<int>(scan_.processes.size())-visible_));
    auto place = [](HWND child, RECT rect) {
        MoveWindow(child, rect.left, rect.top, rect.right-rect.left, rect.bottom-rect.top, FALSE);
    };
    place(refresh_, refreshRect_);
    place(unlock_, unlockRect_);
    place(list_, rows_);
    InvalidateRect(window_, nullptr, FALSE);
}

int LockWindow::hit(POINT point) const noexcept {
    if (PtInRect(&closeRect_, point)) return Close;
    if (PtInRect(&refreshRect_, point)) return Refresh;
    if (PtInRect(&unlockRect_, point) && IsWindowEnabled(unlock_)) return Unlock;
    if (PtInRect(&rows_, point) && rowHeight_) {
        const int row = first_ + (point.y-rows_.top)/rowHeight_;
        if (row < first_+visible_ && row < static_cast<int>(scan_.processes.size())) return rowBase+row;
    }
    return -1;
}

void LockWindow::selectRow(int row) {
    const int count = static_cast<int>(scan_.processes.size());
    if (!count) return;
    selected_ = std::clamp(row,0,count-1);
    first_ = std::clamp(first_,std::max(0,selected_+1-visible_),selected_);
    focus_ = Owners;
    updateSelection();
}

void LockWindow::activate(int target) {
    if (prompting_) return;
    if (target >= rowBase) selectRow(target-rowBase);
    else if (target == Close) dismiss();
    else if (target == Refresh) {
        if (working_) cancel(); else start();
    } else if (target == Unlock && static_cast<size_t>(selected_) < scan_.processes.size()) {
        confirm(scan_.processes[selected_].pid, !scan_.isDirectory && GetKeyState(VK_SHIFT) < 0);
    }
}

bool LockWindow::draw() {
    using Microsoft::WRL::ComPtr;
    if (!theme_) return false;
    if (!surface_.IsInitialized()) layout();
    ID2D1RenderTarget* rt{};
    if (FAILED(surface_.BeginDraw(&rt))) return false;
    const float dpi = static_cast<float>(dpi_);
    rt->SetDpi(dpi,dpi);
    rt->Clear(D2D1::ColorF(0u,0.f));
    const auto& mat = GetAcrylicMaterial(*theme_);
    const auto& c = theme_->colors;
    const auto size = rt->GetSize();
    const float w = size.width, h = size.height, scale = 96.f / dpi;
    const auto rect = [scale](RECT r) {
        return D2D1::RectF(r.left*scale,r.top*scale,r.right*scale,r.bottom*scale);
    };
    const auto panel = DrawAcrylicPanel(rt, {0,0,w,h}, mat, mat.cornerRadiusDip, nullptr, false,
        surface_.ActiveTier() != WindowsBackdropTier::Win11DwmAcrylic);
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(panel) || FAILED(rt->CreateSolidColorBrush(c.text, &brush))) {
        (void)surface_.EndDraw();
        return false;
    }
    auto label = [&](std::wstring_view text, D2D1_RECT_F box, float font, D2D1_COLOR_F color, bool bold=false, bool trailing=false) {
        ComPtr<IDWriteTextFormat> fmt;
        if (text.empty() || FAILED(CreateHudTextFormat(write_.Get(),text,theme_->typography.uiFontFamily,font,
            bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,false,&fmt))) return;
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (trailing) fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(write_->CreateEllipsisTrimmingSign(fmt.Get(), &ellipsis))) {
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, L'\\', 1};
            fmt->SetTrimming(&trim, ellipsis.Get());
        }
        brush->SetColor(color);
        rt->DrawText(text.data(),static_cast<UINT32>(text.size()),fmt.Get(),box,brush.Get(),D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    label(ResolveHudText("locksmith.title"), {20,4,w-50,42},16,c.text,true);
    label(target_,{20,42,w-20,64},13,c.text);
    label(statusText_,{20,64,w-20,88},12,c.text2);
    const int count = static_cast<int>(scan_.processes.size());
    for (int i=first_; i<std::min(count,first_+visible_); ++i) {
        float y = (rows_.top + (i-first_)*rowHeight_)*scale;
        float bottom = y + rowHeight_*scale;
        const auto box = D2D1::RoundedRect({20,y,w-20,bottom},mat.controlRadiusDip,mat.controlRadiusDip);
        if (i == selected_ || hover_ == rowBase+i) {
            brush->SetColor(pressed_ == rowBase+i ? c.press : i == selected_ ? c.tile : c.hover);
            rt->FillRoundedRectangle(box,brush.Get());
            if (i == selected_ && focus_ == Owners) {
                brush->SetColor(c.text2);
                rt->DrawRoundedRectangle(box,brush.Get());
            }
        } else if (i != first_) {
            brush->SetColor(c.line);
            rt->DrawLine({36,y},{w-36,y},brush.Get());
        }
        const auto& row = scan_.processes[i];
        label(row.exeName.empty() ? row.displayName : row.exeName,{36,y+6,w-150,y+29},14,c.text,true);
        label(L"PID " + std::to_wstring(row.pid),{w-142,y+6,w-36,y+29},12,c.text2,false,true);
        label(row.exePath.empty() ? LockText(LK::NoPath) : row.exePath,{36,y+29,w-32,y+49},12,c.text2);
        label(reason(row), {36,y+49,w-32,y+69},12,c.text2);
    }
    if (count > visible_) {
        const float step = rowHeight_*scale*visible_/count;
        brush->SetColor(c.text3);
        rt->FillRoundedRectangle(D2D1::RoundedRect({w-14,96+step*first_,w-11,96+step*(first_+visible_)},1.5f,1.5f),brush.Get());
    }
    label(hintText_, {20,h-90,w-20,h-62},12,c.text2);
    auto button = [&](int id, RECT bounds, std::wstring_view text) {
        const auto area = rect(bounds);
        const bool primary = id == Unlock, enabled = !primary || IsWindowEnabled(unlock_);
        const bool hot = hover_ == id, down = hot && pressed_ == id;
        if (id == Refresh || !enabled) {
            const auto rr = D2D1::RoundedRect(area,mat.controlRadiusDip,mat.controlRadiusDip);
            brush->SetColor(c.surface);
            rt->FillRoundedRectangle(rr,brush.Get());
            brush->SetColor(c.btnBorder);
            rt->DrawRoundedRectangle(rr,brush.Get());
        }
        GhostButtonSpec spec{};
        spec.label = text;
        spec.focused = focus_ == id && GetFocus() == window_;
        auto material = mat;
        if (id == Refresh) material.accentColor = c.text2;
        if (id == Close && hot) {
            material.text = c.priText;
            material.hoverFill = material.pressFill = D2D1::ColorF(0xc42b1c);
        }
        using State = GhostButtonState;
        auto state = !enabled ? State::Disabled : primary ?
            (down ? State::PrimaryPressed : hot ? State::PrimaryHovered : State::Primary) :
            (down ? State::Pressed : hot ? State::Hovered : State::Normal);
        (void)DrawGhostIconButton(rt,write_.Get(),nullptr,area,spec,material,*theme_,state);
    };
    button(Close,closeRect_,L"×");
    button(Refresh,refreshRect_,ResolveHudText(working_ ? "locksmith.cancel" : "locksmith.refresh"));
    button(Unlock,unlockRect_,ResolveHudText("locksmith.unlock"));
    return SUCCEEDED(surface_.EndDraw());
}

LRESULT CALLBACK LockWindow::procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    if (msg == WM_CREATE || msg == WM_DPICHANGED) coop::ApplyWindowIcons(hwnd);
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<LockWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<LockWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    try {
        switch (msg) {
        case WM_CREATE: return self->createControls() ? 0 : -1;
        case WM_GETMINMAXINFO:
            if (self->minimumWidth_) reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize =
                POINT{self->minimumWidth_, self->minimumHeight_};
            return 0;
        case WM_SIZE: if (wp != SIZE_MINIMIZED) self->layout(); return 0;
        case WM_DPICHANGED: {
            auto& r = *reinterpret_cast<RECT*>(lp);
            self->setTheme(self->accent_, self->mode_);
            SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SETTINGCHANGE: self->setTheme(self->accent_, self->mode_); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            BeginPaint(hwnd, &paint);
            bool ok = false;
            try { ok = self->draw(); } catch (...) {}
            EndPaint(hwnd, &paint);
            if (!ok) {
                self->surface_.Reset();
                if (self->retry_) PostMessageW(hwnd, WM_CLOSE, 0, 0);
                else InvalidateRect(hwnd,nullptr,FALSE);
            }
            self->retry_ = !ok;
            return 0;
        }
        case WM_NCHITTEST: {
            POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd,&p);
            if (PtInRect(&self->closeRect_,p)) return HTCLIENT;
            RECT rect{};
            GetClientRect(hwnd,&rect);
            int edge = self->px(5);
            if (p.x < edge) return p.y < edge ? HTTOPLEFT : p.y > rect.bottom-edge ? HTBOTTOMLEFT : HTLEFT;
            if (p.x > rect.right-edge) return p.y < edge ? HTTOPRIGHT : p.y > rect.bottom-edge ? HTBOTTOMRIGHT : HTRIGHT;
            if (p.y < edge) return HTTOP;
            if (p.y > rect.bottom-edge) return HTBOTTOM;
            return p.y < self->px(44) ? HTCAPTION : HTCLIENT;
        }
        case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: {
            if (self->prompting_) return 0;
            int hit = self->hit({GET_X_LPARAM(lp),GET_Y_LPARAM(lp)});
            if (msg == WM_MOUSEMOVE) {
                TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,hwnd,0};
                TrackMouseEvent(&track);
                if (self->hover_ == hit) return 0;
            }
            self->hover_ = hit;
            InvalidateRect(hwnd,nullptr,FALSE);
            if (msg == WM_LBUTTONDOWN && hit >= 0) {
                SetFocus(hwnd);
                self->focus_ = hit >= rowBase ? Owners : hit;
                self->pressed_ = hit;
                SetCapture(hwnd);
            } else if (msg == WM_LBUTTONUP && GetCapture() == hwnd) {
                const auto pressed = std::exchange(self->pressed_,-1);
                ReleaseCapture();
                if (hit >= 0 && hit == pressed) self->activate(hit);
            }
            return 0;
        }
        case WM_MOUSELEAVE: self->hover_ = -1; InvalidateRect(hwnd,nullptr,FALSE); return 0;
        case WM_CAPTURECHANGED: self->pressed_ = -1; InvalidateRect(hwnd,nullptr,FALSE); return 0;
        case WM_SETFOCUS: case WM_KILLFOCUS: InvalidateRect(hwnd,nullptr,FALSE); return 0;
        case WM_MOUSEWHEEL: {
            const int limit = std::max(0,static_cast<int>(self->scan_.processes.size())-self->visible_);
            self->first_ = std::clamp(self->first_+(GET_WHEEL_DELTA_WPARAM(wp)>0 ? -1 : 1),0,limit);
            self->hover_ = -1;
            InvalidateRect(hwnd,nullptr,FALSE);
            return 0;
        }
        case WM_KEYDOWN:
            if (self->prompting_) return 0;
            if (wp == VK_ESCAPE) {
                if (self->working_) self->cancel(); else self->dismiss();
            } else if (wp == VK_F5 && !self->working_) self->start();
            else if (wp == VK_TAB) {
                constexpr int stops[]{Owners,Refresh,Unlock,Close};
                int i = 0;
                while (i<4 && stops[i] != self->focus_) ++i;
                do { i = (i+(GetKeyState(VK_SHIFT)<0 ? 3 : 1))%4; }
                while ((stops[i] == Unlock && !IsWindowEnabled(self->unlock_)) ||
                       (stops[i] == Owners && self->scan_.processes.empty()));
                self->focus_ = stops[i];
                if (self->focus_ == Owners) self->selectRow(self->selected_);
                InvalidateRect(hwnd,nullptr,FALSE);
            } else if (wp == VK_UP || wp == VK_DOWN) self->selectRow(self->selected_+(wp == VK_UP ? -1 : 1));
            else if (wp == VK_PRIOR || wp == VK_NEXT)
                self->selectRow(self->selected_+(wp == VK_PRIOR ? -self->visible_ : self->visible_));
            else if (wp == VK_HOME || wp == VK_END)
                self->selectRow(wp == VK_HOME ? 0 : static_cast<int>(self->scan_.processes.size())-1);
            else if ((wp == VK_RETURN || wp == VK_SPACE) && !(lp & (1LL<<30))) self->activate(self->focus_);
            return 0;
        case ready: self->complete(wp); return 0;
        case kMsgAppearance: {
            SetWindowTextW(hwnd,(ResolveHudText("locksmith.title")+L"  ·  Co-op Tools").c_str());
            SetWindowTextW(self->unlock_,ResolveHudText("locksmith.unlock").c_str());
            SetWindowTextW(self->refresh_,ResolveHudText(self->working_?"locksmith.cancel":"locksmith.refresh").c_str());
            self->updateSelection();
            const auto app = CurrentAppearance();
            self->hasExplicitTheme_ = false;
            self->accent_ = app.accent;
            self->mode_ = app.mode;
            self->setTheme(app.accent, app.mode);
            self->hasExplicitTheme_ = false;
            return 0;
        }
        case WM_NCDESTROY:
            self->appearanceSub_.Reset();
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->mailbox_->invalidate();
            ++self->generation_;
            self->window_ = self->unlock_ = self->refresh_ = self->list_ = nullptr;
            self->summary_ = nullptr;
            self->theme_ = nullptr;
            self->working_ = false;
            self->confirmed_.reset();
            self->scan_ = {};
            self->target_.clear();
            self->write_.Reset();
            self->surface_.Reset();
            break;
        }
    } catch (...) {
        if (msg == WM_CREATE) return -1;
        self->clear();
        if (self->window_) PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}


Status LockWindow::confirm(DWORD pid, bool force) {
    if (working_ || prompting_) return Status::Busy;
    const auto owner = std::find_if(scan_.processes.begin(), scan_.processes.end(),
        [pid](const auto& row) { return row.pid == pid && eligible(row); });
    if (!window_ || !scan_.ok || scan_.targetPath != target_ || (force && scan_.isDirectory) ||
        owner == scan_.processes.end()) return Status::Unsupported;
    if (!FileLocksmithEngine::isLocalConsole() || GetForegroundWindow() != window_) {
        hint(LockText(LK::Local));
        return Status::Unsupported;
    }
    const ProcessIdentity expected{pid, owner->creationTicks, owner->exePath};
    const auto live = FileLocksmithEngine::queryProcessIdentity(pid);
    if (!live || !live->matches(expected)) {
        clear();
        status(LockText(LK::Changed));
        (void)ShowGlobalToastKey("toast.process.denied", {ToastTone::Warning});
        return Status::Failed;
    }
    const auto generation = generation_;
    const auto keepAlive = shared_from_this(); // modal loop may dispatch unload or power events
    AcrylicConfirmRequest req{};
    req.ownerHwnd = window_;
    req.title = ResolveHudText("confirm.lock.title");
    req.message = ResolveHudText("confirm.lock.body");
    req.confirmLabel = ResolveHudText("confirm.lock.action");
    if (force) {
        req.title = LockText(LK::ForceTitle);
        req.message = LockText(LK::Warning);
        req.confirmLabel = LockText(LK::Force);
    }
    req.cancelLabel = ResolveHudText("common.cancel");
    req.icon = IconId::ToolLocksmith;
    req.destructive = true;
    req.cancelOnDeactivate = true;
    req.details.push_back({LockText(LK::Program), expected.imagePath});
    req.details.push_back({L"PID", std::to_wstring(pid)});
    req.details.push_back({LockText(LK::Target), target_});
    req.revalidateBeforeConfirm = [this, expected, generation]() noexcept -> bool {
        if (generation_ != generation || !window_ || !IsWindow(window_)) return false;
        if (!FileLocksmithEngine::isLocalConsole()) return false;
        const auto current = FileLocksmithEngine::queryProcessIdentity(expected.pid);
        return current && current->matches(expected);
    };
    prompting_ = true;
    struct PromptGuard {
        bool& flag;
        ~PromptGuard() { flag = false; }
    } promptGuard{prompting_};
    const AcrylicConfirmResult answer = ShowAcrylicConfirm(req);
    prompting_ = false;
    if (generation_ != generation || !window_) return Status::Busy;
    if (answer == AcrylicConfirmResult::RevalidationFailed) {
        clear();
        status(LockText(LK::Changed));
        (void)ShowGlobalToastKey("toast.process.denied", {ToastTone::Warning});
        return Status::Failed;
    }
    if (answer != AcrylicConfirmResult::Confirmed) {
        const bool isErr = (answer == AcrylicConfirmResult::Error);
        hint(isErr ? LockText(LK::DialogError) : LockText(LK::CancelUnlock));
        (void)ShowGlobalToastKey(isErr ? "common.failed" : "toast.lock.cancelled",
                                 {isErr ? ToastTone::Error : ToastTone::Info});
        return isErr ? Status::Failed : Status::Busy;
    }
    if (!FileLocksmithEngine::isLocalConsole() || GetForegroundWindow() != window_) {
        hint(LockText(LK::Focus));
        (void)ShowGlobalToastKey("toast.process.denied", {ToastTone::Warning});
        return Status::Unsupported;
    }
    if (!start(expected)) return Status::Failed;
    forceConfirmed_ = force;
    return Status::Ok;
}

void LockWindow::finishConfirmation() {
    const auto expected = std::move(*confirmed_);
    const bool force = forceConfirmed_;
    forceConfirmed_ = false;
    confirmed_.reset();
    const bool held = scan_.ok && scan_.targetPath == target_ &&
        std::any_of(scan_.processes.begin(), scan_.processes.end(), [&](const auto& row) {
            return eligible(row) && expected.matches({row.pid, row.creationTicks, row.exePath});
        });
    scan_ = {};
    if (!held || GetForegroundWindow() != window_ || !FileLocksmithEngine::isLocalConsole()) {
        status(LockText(LK::Verify));
        (void)ShowGlobalToastKey("toast.process.denied", {ToastTone::Warning});
        return;
    }
    if (force) {
        const auto result = FileLocksmithEngine::unlockFile({expected, true, false, true, target_});
        status(result.ok ? LockText(LK::Writable) : LockText(LK::Locked));
        return;
    }
    const auto result = FileLocksmithEngine::unlockProcessSafely({expected, true, false});
    if (result.ok) {
        status(LockText(LK::Requested));
        (void)ShowGlobalToastKey("toast.lock.closed", {ToastTone::Success});
    } else if (result.errorCode == "no_visible_window") {
        status(LockText(LK::NoWindow));
        (void)ShowGlobalToastKey("common.failed", {ToastTone::Info});
    } else {
        status(LockText(LK::Refused));
        (void)ShowGlobalToastKey("toast.process.denied", {ToastTone::Warning});
    }
}
} // namespace coop::file_dialog::detail
