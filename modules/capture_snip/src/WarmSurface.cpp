// Purpose: Manage the pixel-free hidden warmup Overlay HWND and DXGI swapchain
// Entry: Overlay::prepareWarmWindow, releaseWarmWindow, attachWarmSwapChain, finishAndRewarm
// Scope: capture_snip warmup window lifecycle; zero desktop pixel retention
// Thread: UI thread
// Ownership: Overlay owns warmWnd, warmChain and warmDevice
// Failure: gracefully degrades to on-demand window/swapchain creation on F1
// License: GPL-3.0
#include "Overlay.h"
#include "Backend.h"
#include <dwmapi.h>
#include <imm.h>
#include <utility>
namespace coop::capture_snip {
namespace {
constexpr wchar_t warmClassName[] = L"CoopTools.CaptureSnip";
} // namespace
void Overlay::finishAndRewarm() {
    const bool rewarm = !sandboxed && hud.lensPresented && !closing;
    close();
    if (rewarm) {
        prepareWarmWindow();
        if (warmWnd) capture.warmup(warmWnd, warmGen);
    }
}
void Overlay::prepareWarmWindow() {
    if (wnd || exporting || closing) return;
    DpiScope dpi;
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const RECT area{x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    if (width(area) <= 0 || height(area) <= 0) return;
    if (warmWnd && IsWindow(warmWnd) && !IsWindowVisible(warmWnd) && EqualRect(&warmDesktop, &area)) return;
    releaseWarmWindow();
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = warmClassName;
    wc.lpfnWndProc = proc;
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, warmClassName, L"Co-op Tools", WS_POPUP,
                             area.left, area.top, width(area), height(area), nullptr, nullptr, wc.hInstance, nullptr);
    if (!h) return;
    SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    ImmAssociateContextEx(h, nullptr, 0);
    const BOOL disableTransitions = TRUE;
    (void)DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &disableTransitions, sizeof(disableTransitions));
    warmWnd = h;
    warmDesktop = area;
    if (!++warmGen) ++warmGen;
}
void Overlay::releaseWarmWindow() noexcept {
    if (!++warmGen) ++warmGen;
    capture.clearWarmTarget();
    warmChain.Reset();
    warmDevice.Reset();
    warmDesktop = {};
    if (HWND old = std::exchange(warmWnd, nullptr)) {
        if (IsWindow(old)) {
            SetWindowLongPtrW(old, GWLP_USERDATA, 0);
            DestroyWindow(old);
        }
    }
}
void Overlay::attachWarmSwapChain() noexcept {
    auto ready = capture.takeWarmPresentation();
    if (wnd || closing || exporting || !warmWnd || warmChain || !ready || !ready->device || !ready->factory) return;
    if (!EqualRect(&ready->bounds, &warmDesktop) || width(warmDesktop) <= 0 || height(warmDesktop) <= 0) return;
    if (FAILED(ready->device->GetDeviceRemovedReason())) return;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = UINT(width(warmDesktop));
    desc.Height = UINT(height(warmDesktop));
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferCount = 2;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    ComPtr<IDXGISwapChain1> sc;
    if (FAILED(ready->factory->CreateSwapChainForHwnd(ready->device.Get(), warmWnd, &desc, nullptr, nullptr, &sc))) {
        desc.BufferCount = 1;
        desc.Scaling = DXGI_SCALING_NONE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        if (FAILED(ready->factory->CreateSwapChainForHwnd(ready->device.Get(), warmWnd, &desc, nullptr, nullptr, &sc)))
            return;
    }
    (void)ready->factory->MakeWindowAssociation(warmWnd, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    // Never Present a swap chain on a hidden HWND; DWM stalls the first visible Present.
    warmChain = std::move(sc);
    warmDevice = std::move(ready->device);
}
LRESULT Overlay::handleWarmMessage(HWND w, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    if (msg == warmReadyMessage) {
        if (wp == warmGen) attachWarmSwapChain();
        return 0;
    }
    if (msg == warmExpireMessage) {
        if (wp == warmGen) releaseWarmWindow();
        return 0;
    }
    if (msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED) {
        releaseWarmWindow();
        capture.trim(TrimMode::Hard, true);
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(w, GWLP_USERDATA, 0);
        warmChain.Reset();
        warmDevice.Reset();
        warmDesktop = {};
        warmWnd = nullptr;
        capture.clearWarmTarget();
    }
    return DefWindowProcW(w, msg, wp, lp);
}
} // namespace coop::capture_snip
