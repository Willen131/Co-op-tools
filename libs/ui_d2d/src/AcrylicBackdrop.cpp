// Purpose: Win11 DWM/DirectComposition acrylic backdrop, Win10 translucent fallback, and AcrylicSurface renderer.
// Entry: ApplyWindowAcrylic, AcrylicSurface::Initialize, AcrylicSurface::BeginDraw, AcrylicSurface::EndDraw.
// Layer: L2 libs/ui_d2d
// Thread: UI-Thread affine for HWND, D3D11, D2D1.1, DirectComposition, and GDI resources.
// Ownership: ComPtr for COM interfaces; RAII GDI HBITMAP/HDC cleanup on Reset()/destruction.
// License: GPL-3.0

#include "coop/ui_d2d/Acrylic.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <commctrl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <limits>

#pragma comment(lib, "comctl32.lib")

namespace coop::ui_d2d {
namespace {

using Microsoft::WRL::ComPtr;

bool ValidDimensions(uint32_t w, uint32_t h) noexcept {
    return w && h && w <= LONG_MAX && h <= LONG_MAX &&
           w <= (std::numeric_limits<size_t>::max)() / 4 / h;
}

UINT SurfaceMessage() noexcept {
    static const UINT msg = RegisterWindowMessageW(L"CoopTools.AcrylicSurface.v1");
    return msg;
}
enum SurfaceAction : WPARAM { Trim = 1, Dismiss = 2 };

// Only post under the registry lock. No COM calls or synchronous window dispatch.
struct TrimTarget {
    HWND window{};
    TrimTarget* next{};
};
SRWLOCK trimLock = SRWLOCK_INIT;
TrimTarget* trimTargets = nullptr;

void UnregisterTrim(TrimTarget& entry) noexcept {
    if (!entry.window) return;
    AcquireSRWLockExclusive(&trimLock);
    auto** p = &trimTargets;
    while (*p && *p != &entry) p = &(*p)->next;
    if (*p) *p = entry.next;
    entry = {};
    ReleaseSRWLockExclusive(&trimLock);
}

void RegisterTrim(TrimTarget& entry, HWND hwnd) noexcept {
    if (entry.window) UnregisterTrim(entry);
    AcquireSRWLockExclusive(&trimLock);
    entry = {hwnd, trimTargets};
    trimTargets = &entry;
    ReleaseSRWLockExclusive(&trimLock);
}

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
#else
constexpr DWORD kDwmwaUseImmersiveDarkMode = DWMWA_USE_IMMERSIVE_DARK_MODE;
#endif
constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
constexpr DWORD kDwmwaWindowCornerPreference = 33;
#else
constexpr DWORD kDwmwaWindowCornerPreference = DWMWA_WINDOW_CORNER_PREFERENCE;
#endif

#ifndef DWMWA_SYSTEMBACKDROP_TYPE
constexpr DWORD kDwmwaSystemBackdropType = 38;
#else
constexpr DWORD kDwmwaSystemBackdropType = DWMWA_SYSTEMBACKDROP_TYPE;
#endif

constexpr DWORD kDwmsbtTransientWindow = 3; // Win11 Acrylic backdrop

struct RtlOsVersionInfoW {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
};

enum AccentState : DWORD {
    kAccentDisabled = 0,
    kAccentEnableBlurBehind = 3,
    kAccentEnableAcrylicBlurBehind = 4,
};

struct AccentPolicy {
    DWORD accentState;
    DWORD accentFlags;
    DWORD gradientColor; // AABBGGRR
    DWORD animationId;
};

struct WindowCompositionAttribData {
    DWORD attrib;
    void* pvData;
    SIZE_T cbData;
};

constexpr DWORD kWcaAccentPolicy = 19;

using FnRtlGetVersion = LONG(WINAPI*)(RtlOsVersionInfoW*);
using FnSetWindowCompositionAttribute = BOOL(WINAPI*)(HWND, WindowCompositionAttribData*);

DWORD PackAbgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept {
    return (static_cast<DWORD>(a) << 24) |
           (static_cast<DWORD>(b) << 16) |
           (static_cast<DWORD>(g) << 8) |
           static_cast<DWORD>(r);
}

bool TryApplyWin10Accent(HWND hwnd, ResolvedThemeMode mode) noexcept {
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return false;
    const auto fn = reinterpret_cast<FnSetWindowCompositionAttribute>(
        GetProcAddress(user32, "SetWindowCompositionAttribute"));
    if (!fn) return false;

    const bool isDark = (mode == ResolvedThemeMode::Dark);
    AccentPolicy policy{};
    policy.accentState = kAccentEnableAcrylicBlurBehind;
    policy.accentFlags = 2; // Draw all borders cleanly
    policy.gradientColor = isDark
        ? PackAbgr(28, 28, 30, 194)    // ~0.76 alpha
        : PackAbgr(246, 245, 242, 204); // ~0.80 alpha
    WindowCompositionAttribData data{kWcaAccentPolicy, &policy, sizeof(policy)};
    if (fn(hwnd, &data)) {
        return true;
    }
    policy.accentState = kAccentEnableBlurBehind;
    return fn(hwnd, &data) != FALSE;
}

DWORD ToDwmCornerPreference(WindowCornerStyle style) noexcept {
    switch (style) {
        case WindowCornerStyle::None: return 1;       // DWMWCP_DONOTROUND
        case WindowCornerStyle::Round: return 2;      // DWMWCP_ROUND
        case WindowCornerStyle::RoundSmall: return 3; // DWMWCP_ROUNDSMALL
        case WindowCornerStyle::Default:
        default: return 0;                            // DWMWCP_DEFAULT
    }
}

} // namespace

void TrimGraphicsMemory() noexcept {
    const UINT msg = SurfaceMessage();
    if (!msg) return;
    AcquireSRWLockShared(&trimLock);
    for (auto* p = trimTargets; p; p = p->next) {
        PostMessageW(p->window, msg, Trim, reinterpret_cast<LPARAM>(p));
    }
    ReleaseSRWLockShared(&trimLock);
}

uint32_t QueryWindowsBuildNumber() noexcept {
    static const uint32_t cachedBuild = []() noexcept -> uint32_t {
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return 0;
        const auto fn = reinterpret_cast<FnRtlGetVersion>(GetProcAddress(ntdll, "RtlGetVersion"));
        if (!fn) return 0;
        RtlOsVersionInfoW info{};
        info.dwOSVersionInfoSize = sizeof(info);
        if (fn(&info) != 0) return 0;
        return static_cast<uint32_t>(info.dwBuildNumber);
    }();
    return cachedBuild;
}

WindowsBackdropTier DetectDefaultBackdropTier() noexcept {
    const uint32_t build = QueryWindowsBuildNumber();
    if (build >= 22621u) return WindowsBackdropTier::Win11DwmAcrylic;
    if (build >= 17134u) return WindowsBackdropTier::Win10AccentAcrylic;
    return WindowsBackdropTier::LayeredTranslucent;
}

AcrylicApplyResult ApplyWindowAcrylic(HWND hwnd, const AcrylicWindowOptions& options) noexcept {
    AcrylicApplyResult res{};
    res.osBuildNumber = QueryWindowsBuildNumber();
    if (!hwnd || !IsWindow(hwnd)) {
        res.dwmHr = E_INVALIDARG;
        return res;
    }

    const BOOL darkFlag = (options.mode == ResolvedThemeMode::Dark) ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &darkFlag, sizeof(darkFlag)))) {
        (void)DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &darkFlag, sizeof(darkFlag));
    }

    const DWORD cornerPref = ToDwmCornerPreference(options.corners);
    (void)DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &cornerPref, sizeof(cornerPref));
    const BOOL disableTransitions = TRUE;
    (void)DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disableTransitions, sizeof(disableTransitions));

    const bool forceWin10 = (options.backdrop == BackdropMode::Win10Fallback);
    const bool forceLayered = (options.backdrop == BackdropMode::LayeredTranslucent);
    const bool allowWin11 = !forceWin10 && !forceLayered &&
                            (options.backdrop == BackdropMode::Win11Acrylic ||
                             res.osBuildNumber >= 22621u);

    if (forceWin10) {
        res.simulatedWin10Fallback = (res.osBuildNumber >= 22621u);
    }

    if (allowWin11 && !IsHighContrastActive()) {
        if (options.extendFrameIntoClient) {
            const MARGINS margins{-1, -1, -1, -1};
            (void)DwmExtendFrameIntoClientArea(hwnd, &margins);
        }
        const DWORD backdrop = kDwmsbtTransientWindow;
        res.dwmHr = DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &backdrop, sizeof(backdrop));
        if (SUCCEEDED(res.dwmHr)) {
            res.dwmBackdropApplied = true;
            res.activeTier = WindowsBackdropTier::Win11DwmAcrylic;
            return res;
        }
    }

    if (!forceLayered && !IsHighContrastActive()) {
        if (options.extendFrameIntoClient) {
            const MARGINS margins{-1, -1, -1, -1};
            (void)DwmExtendFrameIntoClientArea(hwnd, &margins);
        }
        if (TryApplyWin10Accent(hwnd, options.mode)) {
            res.win10AccentApplied = true;
            res.activeTier = WindowsBackdropTier::Win10AccentAcrylic;
            if (options.enableLayeredFallback) {
                const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                if ((ex & WS_EX_LAYERED) == 0) {
                    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
                }
                res.layeredFallbackActive = true;
            }
            return res;
        }
    }

    if (options.enableLayeredFallback) {
        const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((ex & WS_EX_LAYERED) == 0) {
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        }
    }
    res.layeredFallbackActive = true;
    res.activeTier = WindowsBackdropTier::LayeredTranslucent;
    return res;
}

struct AcrylicSurface::Impl {
    HWND hwnd = nullptr;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    AcrylicWindowOptions options{};
    AcrylicApplyResult applyResult{};
    bool initialized = false;
    bool usingDcomp = false;
    bool drawing = false;
    bool trimPending = false;
    bool subclassed = false;
    bool dismissOutside = false;
    bool dcompRootAttached = false;
    uint32_t hiddenPresents = 0;
    uint32_t confirmInitialCount = 0;
    uint32_t confirmInitialRefresh = 0;
    uint64_t beginDrawQpc = 0;
    uint64_t confirmCommitQpc = 0;
    TrimTarget trimTarget{};
    AppearanceSubscription appearance;
    static inline thread_local Impl* panels = nullptr;
    static inline thread_local HHOOK mouseHook = nullptr;
    static inline thread_local UINT_PTR nextPanelId = 0;
    UINT_PTR panelId = 0;
    Impl* nextPanel = nullptr;

    static LRESULT CALLBACK OutsideMouse(int code, WPARAM wp, LPARAM lp) noexcept {
        if (code == HC_ACTION && (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN ||
                                 wp == WM_MBUTTONDOWN || wp == WM_XBUTTONDOWN)) {
            AcrylicSurface::NotifyPointerDown(reinterpret_cast<const MSLLHOOKSTRUCT*>(lp)->pt);
        }
        return CallNextHookEx(nullptr, code, wp, lp);
    }

    bool WatchOutside(bool watch) noexcept {
        auto** link = &panels;
        while (*link && *link != this) link = &(*link)->nextPanel;
        if (watch && !*link) {
            if (!mouseHook) mouseHook = SetWindowsHookExW(
                WH_MOUSE_LL, OutsideMouse, GetModuleHandleW(nullptr), 0);
            if (!mouseHook) return false;
            panelId = ++nextPanelId;
            *link = this;
        } else if (!watch && *link) {
            panelId = 0;
            *link = nextPanel;
            nextPanel = nullptr;
            if (!panels) AcrylicSurface::UnhookOutside();
        }
        return true;
    }

    void DetachWindow() noexcept {
        WatchOutside(false);
        dismissOutside = false;
        appearance.Reset();
        UnregisterTrim(trimTarget);
        if (subclassed) {
            RemoveWindowSubclass(hwnd, WindowProc, reinterpret_cast<UINT_PTR>(this));
            subclassed = false;
        }
    }

    static UINT ThemeMessage() noexcept {
        static const UINT msg = RegisterWindowMessageW(L"CoopTools.AcrylicSurface.Theme.v1");
        return msg;
    }

    static LRESULT CALLBACK WindowProc(HWND h, UINT msg, WPARAM wp, LPARAM lp,
                                       UINT_PTR, DWORD_PTR data) noexcept {
        auto* surface = reinterpret_cast<AcrylicSurface*>(data);
        auto& s = *surface->impl_;
        if (msg == WM_NCDESTROY) {
            surface->Reset();
        } else if (msg == WM_WINDOWPOSCHANGED) {
            const UINT flags = reinterpret_cast<const WINDOWPOS*>(lp)->flags;
            if (flags & SWP_HIDEWINDOW) {
                s.WatchOutside(false);
                surface->TrimGraphicsMemory();
            } else if ((flags & SWP_SHOWWINDOW) && s.dismissOutside) {
                s.WatchOutside(true);
            }
        } else if (msg == SurfaceMessage()) {
            if (wp == Trim && lp == reinterpret_cast<LPARAM>(&s.trimTarget)) {
                surface->TrimGraphicsMemory();
                return 0;
            }
            if (wp == Dismiss && s.panelId && static_cast<UINT_PTR>(lp) == s.panelId) {
                ShowWindow(h, SW_HIDE);
                return 0;
            }
        } else if (msg == WM_SETTINGCHANGE || msg == WM_THEMECHANGED) {
            (void)RefreshSystemThemeIfNeeded();
        } else if (msg == ThemeMessage()) {
            auto opts = s.options;
            opts.mode = CurrentAppearance().resolvedMode;
            (void)surface->UpdateTheme(opts);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        return DefSubclassProc(h, msg, wp, lp);
    }

    // Win11 DirectComposition + D3D11 + DXGI + D2D1.1 pipeline
    ComPtr<ID2D1Factory1> d2dFactory1;
    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<ID3D11DeviceContext> d3dContext;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> d2dContext;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<ID2D1Bitmap1> targetBitmap;
    ComPtr<IDCompositionDevice> dcompDevice;
    ComPtr<IDCompositionTarget> dcompTarget;
    ComPtr<IDCompositionVisual> dcompVisual;
    ComPtr<ID3D11Texture2D> stagingTex;
    bool hasRenderedFrame = false;
    bool submitted = false;

    // Win10 / Layered 32bpp premultiplied BGRA DIB + D2D DC pipeline
    ComPtr<ID2D1DCRenderTarget> dcRenderTarget;
    HDC memDc = nullptr;
    HBITMAP dibBitmap = nullptr;
    HGDIOBJ oldObj = nullptr;
    void* dibBits = nullptr;

    void ReleaseLayered() noexcept {
        dcRenderTarget.Reset();
        if (memDc) {
            if (oldObj) {
                SelectObject(memDc, oldObj);
                oldObj = nullptr;
            }
            DeleteDC(memDc);
            memDc = nullptr;
        }
        if (dibBitmap) {
            DeleteObject(dibBitmap);
            dibBitmap = nullptr;
        }
        dibBits = nullptr;
    }

    void TrimDevice() noexcept {
        if (drawing) {
            trimPending = true;
            return;
        }
        trimPending = false;
        if (d2dDevice) d2dDevice->ClearResources(0);
        if (d3dContext) d3dContext->Flush();
        ComPtr<IDXGIDevice3> device;
        if (d3dDevice && SUCCEEDED(d3dDevice.As(&device))) device->Trim();
    }

    void ReleaseDcomp() noexcept {
        if (d2dContext) d2dContext->SetTarget(nullptr);
        targetBitmap.Reset();
        stagingTex.Reset();
        if (dcompVisual) (void)dcompVisual->SetContent(nullptr);
        if (dcompTarget) (void)dcompTarget->SetRoot(nullptr);
        if (dcompDevice) (void)dcompDevice->Commit();
        dcompVisual.Reset();
        dcompTarget.Reset();
        dcompDevice.Reset();
        swapChain.Reset();
        d2dContext.Reset();
        d2dDevice.Reset();
        if (d3dContext) d3dContext->ClearState();
        TrimDevice();
        d3dContext.Reset();
        d3dDevice.Reset();
        hasRenderedFrame = false;
        dcompRootAttached = false;
        hiddenPresents = 0;
        confirmInitialCount = 0;
        confirmInitialRefresh = 0;
        beginDrawQpc = 0;
        confirmCommitQpc = 0;
    }

    HRESULT EnsureFactory() noexcept {
        if (d2dFactory1) return S_OK;
        return D2D1CreateFactory(
            D2D1_FACTORY_TYPE_SINGLE_THREADED,
            __uuidof(ID2D1Factory1),
            nullptr,
            reinterpret_cast<void**>(d2dFactory1.GetAddressOf()));
    }

    HRESULT BindSwapChainTarget() noexcept {
        targetBitmap.Reset();
        stagingTex.Reset();
        if (!swapChain || !d2dContext) return E_UNEXPECTED;

        ComPtr<IDXGISurface> surface;
        HRESULT hr = swapChain->GetBuffer(0, IID_PPV_ARGS(&surface));
        if (FAILED(hr)) return hr;

        const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        hr = d2dContext->CreateBitmapFromDxgiSurface(surface.Get(), &props, &targetBitmap);
        if (FAILED(hr)) return hr;
        d2dContext->SetTarget(targetBitmap.Get());

        D3D11_TEXTURE2D_DESC td{};
        td.Width = widthPx;
        td.Height = heightPx;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        (void)d3dDevice->CreateTexture2D(&td, nullptr, &stagingTex);
        return S_OK;
    }

    HRESULT InitDcomp() noexcept {
        ReleaseDcomp();
        HRESULT hr = EnsureFactory();
        if (FAILED(hr)) return hr;

        const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            nullptr, 0, D3D11_SDK_VERSION, &d3dDevice, nullptr, &d3dContext);
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                nullptr, 0, D3D11_SDK_VERSION, &d3dDevice, nullptr, &d3dContext);
            if (FAILED(hr)) return hr;
        }

        ComPtr<IDXGIDevice> dxgiDevice;
        hr = d3dDevice.As(&dxgiDevice);
        if (FAILED(hr)) return hr;

        hr = d2dFactory1->CreateDevice(dxgiDevice.Get(), &d2dDevice);
        if (FAILED(hr)) return hr;
        hr = d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dContext);
        if (FAILED(hr)) return hr;

        ComPtr<IDXGIAdapter> adapter;
        hr = dxgiDevice->GetAdapter(&adapter);
        if (FAILED(hr)) return hr;
        ComPtr<IDXGIFactory2> dxgiFactory;
        hr = adapter->GetParent(IID_PPV_ARGS(&dxgiFactory));
        if (FAILED(hr)) return hr;

        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = widthPx;
        scDesc.Height = heightPx;
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.SampleDesc.Count = 1;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 3;
        scDesc.Scaling = DXGI_SCALING_STRETCH;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        hr = dxgiFactory->CreateSwapChainForComposition(d3dDevice.Get(), &scDesc, nullptr, &swapChain);
        if (FAILED(hr)) return hr;

        hr = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&dcompDevice));
        if (FAILED(hr)) return hr;
        hr = dcompDevice->CreateTargetForHwnd(hwnd, TRUE, &dcompTarget);
        if (FAILED(hr)) return hr;
        hr = dcompDevice->CreateVisual(&dcompVisual);
        if (FAILED(hr)) return hr;
        hr = dcompVisual->SetContent(swapChain.Get());
        if (FAILED(hr)) return hr;
        hr = dcompTarget->SetRoot(dcompVisual.Get());
        if (FAILED(hr)) return hr;
        hr = dcompDevice->Commit();
        if (FAILED(hr)) return hr;
        dcompRootAttached = true;

        return BindSwapChainTarget();
    }

    HRESULT InitLayered() noexcept {
        ReleaseLayered();
        HRESULT hr = EnsureFactory();
        if (FAILED(hr)) return hr;

        const D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
            // LayeredWindow consumes CPU pixels. Avoid a private GPU device/readback
            // for every short-lived HUD or resize of the DIB.
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        hr = d2dFactory1->CreateDCRenderTarget(&rtProps, &dcRenderTarget);
        if (FAILED(hr)) return hr;

        memDc = CreateCompatibleDC(nullptr);
        if (!memDc) return E_OUTOFMEMORY;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(widthPx);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(heightPx); // Top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        dibBitmap = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
        if (!dibBitmap || !dibBits) {
            ReleaseLayered();
            return E_OUTOFMEMORY;
        }
        oldObj = SelectObject(memDc, dibBitmap);
        if (!oldObj || oldObj == HGDI_ERROR) {
            oldObj = nullptr;
            ReleaseLayered();
            return E_FAIL;
        }
        std::memset(dibBits, 0, static_cast<size_t>(widthPx) * heightPx * 4u);
        return S_OK;
    }

    bool Recover(HRESULT error) noexcept {
        if (error != D2DERR_RECREATE_TARGET && error != DXGI_ERROR_DEVICE_REMOVED &&
            error != DXGI_ERROR_DEVICE_RESET && error != DXGI_ERROR_DEVICE_HUNG &&
            (!d3dDevice || SUCCEEDED(d3dDevice->GetDeviceRemovedReason()))) return false;
        hasRenderedFrame = submitted = false;
        if (usingDcomp && SUCCEEDED(InitDcomp())) {
            InvalidateRect(hwnd, nullptr, FALSE);
            return true;
        }
        if (usingDcomp) {
            ReleaseDcomp();
            UnregisterTrim(trimTarget);
            auto fallback = options;
            fallback.backdrop = BackdropMode::LayeredTranslucent;
            applyResult = ApplyWindowAcrylic(hwnd, fallback);
            usingDcomp = false;
        }
        if (FAILED(InitLayered())) {
            ReleaseLayered();
            initialized = false;
            return false;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return true;
    }

    void AttachWindow(AcrylicSurface* surface) noexcept {
        if (!SurfaceMessage() || !ThemeMessage()) return;
        subclassed = SetWindowSubclass(hwnd, WindowProc, reinterpret_cast<UINT_PTR>(this),
                                       reinterpret_cast<DWORD_PTR>(surface)) != FALSE;
        if (!subclassed) return;
        if (usingDcomp) RegisterTrim(trimTarget, hwnd);
        try {
            appearance = SubscribeAppearanceWindow(hwnd, ThemeMessage());
        } catch (...) {
            // Explicit UpdateTheme remains available without a subscription.
        }
    }
};

AcrylicSurface::AcrylicSurface() : impl_(std::make_unique<Impl>()) {}
AcrylicSurface::~AcrylicSurface() { Reset(); }

HRESULT AcrylicSurface::Initialize(
    HWND hwnd, uint32_t widthPx, uint32_t heightPx, const AcrylicWindowOptions& options) noexcept {
    Reset();
    if (!hwnd || !IsWindow(hwnd) || !ValidDimensions(widthPx, heightPx)) {
        return E_INVALIDARG;
    }
    impl_->hwnd = hwnd;
    impl_->widthPx = widthPx;
    impl_->heightPx = heightPx;
    impl_->options = options;

    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const bool alreadyLayered = (ex & WS_EX_LAYERED) != 0;

    AcrylicWindowOptions effectiveOpts = options;
    if (alreadyLayered && options.backdrop == BackdropMode::Auto) {
        effectiveOpts.backdrop = BackdropMode::LayeredTranslucent;
    }

    impl_->applyResult = ApplyWindowAcrylic(hwnd, effectiveOpts);
    if (impl_->applyResult.activeTier == WindowsBackdropTier::Win11DwmAcrylic && !alreadyLayered) {
        if (SUCCEEDED(impl_->InitDcomp())) {
            impl_->usingDcomp = true;
            impl_->initialized = true;
            impl_->AttachWindow(this);
            return S_OK;
        }
        // Seamless degradation to Win10/Layered translucent surface if DComp fails.
        impl_->ReleaseDcomp();
        effectiveOpts.backdrop = BackdropMode::LayeredTranslucent;
        impl_->applyResult = ApplyWindowAcrylic(hwnd, effectiveOpts);
    }

    const HRESULT hr = impl_->InitLayered();
    if (FAILED(hr)) {
        Reset();
        return hr;
    }
    impl_->usingDcomp = false;
    impl_->initialized = true;
    impl_->AttachWindow(this);
    return S_OK;
}

HRESULT AcrylicSurface::Resize(uint32_t widthPx, uint32_t heightPx) noexcept {
    if (!impl_->initialized || !ValidDimensions(widthPx, heightPx)) return E_INVALIDARG;
    if (impl_->widthPx == widthPx && impl_->heightPx == heightPx) return S_OK;
    if (impl_->drawing) return D2DERR_WRONG_STATE;
    impl_->hasRenderedFrame = false;
    impl_->submitted = false;
    impl_->widthPx = widthPx;
    impl_->heightPx = heightPx;
    HRESULT hr;
    if (impl_->usingDcomp) {
        impl_->d2dContext->SetTarget(nullptr);
        impl_->targetBitmap.Reset();
        impl_->stagingTex.Reset();
        hr = impl_->swapChain->ResizeBuffers(0, widthPx, heightPx, DXGI_FORMAT_UNKNOWN, 0);
        if (SUCCEEDED(hr)) hr = impl_->BindSwapChainTarget();
    } else hr = impl_->InitLayered();
    // Both paths discard the previous target before allocating its replacement.
    if (FAILED(hr)) {
        if (impl_->Recover(hr)) return S_OK;
        Reset();
    }
    return hr;
}

HRESULT AcrylicSurface::UpdateTheme(const AcrylicWindowOptions& options) noexcept {
    if (!impl_->initialized || !impl_->hwnd) return E_UNEXPECTED;
    impl_->options = options;
    if (!impl_->usingDcomp && options.backdrop == BackdropMode::Auto &&
        impl_->applyResult.activeTier != WindowsBackdropTier::Win10AccentAcrylic) {
        AcrylicWindowOptions layeredOpts = options;
        layeredOpts.backdrop = BackdropMode::LayeredTranslucent;
        impl_->applyResult = ApplyWindowAcrylic(impl_->hwnd, layeredOpts);
    } else {
        impl_->applyResult = ApplyWindowAcrylic(impl_->hwnd, options);
    }
    return S_OK;
}

HRESULT AcrylicSurface::BeginDraw(ID2D1RenderTarget** outRenderTarget) noexcept {
    if (outRenderTarget) *outRenderTarget = nullptr;
    if (!impl_->initialized || !outRenderTarget || impl_->drawing) return E_INVALIDARG;
    impl_->hasRenderedFrame = false;
    impl_->submitted = false;
    if (impl_->usingDcomp) {
        LARGE_INTEGER stamp{};
        impl_->beginDrawQpc = QueryPerformanceCounter(&stamp) ? static_cast<uint64_t>(stamp.QuadPart) : 0u;
        impl_->d2dContext->BeginDraw();
        impl_->drawing = true;
        *outRenderTarget = impl_->d2dContext.Get();
        return S_OK;
    }
    const RECT rc{0, 0, static_cast<LONG>(impl_->widthPx), static_cast<LONG>(impl_->heightPx)};
    HRESULT hr = impl_->dcRenderTarget->BindDC(impl_->memDc, &rc);
    if (FAILED(hr) && impl_->Recover(hr)) hr = impl_->dcRenderTarget->BindDC(impl_->memDc, &rc);
    if (FAILED(hr)) return hr;
    impl_->dcRenderTarget->BeginDraw();
    impl_->drawing = true;
    *outRenderTarget = impl_->dcRenderTarget.Get();
    return S_OK;
}

HRESULT AcrylicSurface::EndDraw(const POINT* windowPosPx, BYTE masterAlpha, bool confirmVisible) noexcept {
    if (!impl_->initialized || !impl_->drawing) return E_UNEXPECTED;
    impl_->drawing = false;
    const auto failedFrame = [this](HRESULT hr) noexcept {
        (void)impl_->Recover(hr);
        return hr; // The caller still owns the draw commands and must redraw.
    };

    if (impl_->usingDcomp) {
        HRESULT hr = impl_->d2dContext->EndDraw();
        if (impl_->trimPending) impl_->TrimDevice();
        if (FAILED(hr)) return failedFrame(hr);
        bool copied = false;
        if (impl_->stagingTex && impl_->d3dContext) {
            ComPtr<ID3D11Texture2D> backBuf;
            if (SUCCEEDED(impl_->swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf)))) {
                impl_->d3dContext->CopyResource(impl_->stagingTex.Get(), backBuf.Get());
                copied = true;
            }
        }
        const bool wasHidden = !IsWindowVisible(impl_->hwnd);
        if (confirmVisible) {
            if (wasHidden || IsIconic(impl_->hwnd)) return E_FAIL;
            // Prime the statistics epoch before the verified visible flip.
            // Initial/disjoint or stale statistics are never used as proof.
            DXGI_FRAME_STATISTICS initial{};
            const HRESULT initHr = impl_->swapChain->GetFrameStatistics(&initial);
            impl_->confirmInitialCount = (initHr == S_OK) ? initial.PresentCount : 0u;
            impl_->confirmInitialRefresh = (initHr == S_OK) ? initial.PresentRefreshCount : 0u;
            LARGE_INTEGER stamp{};
            impl_->confirmCommitQpc = impl_->beginDrawQpc
                ? impl_->beginDrawQpc
                : (QueryPerformanceCounter(&stamp) ? static_cast<uint64_t>(stamp.QuadPart) : 0u);
        }
        const HRESULT present = impl_->swapChain->Present(1u, 0);
        if (FAILED(present)) return failedFrame(present);
        if (windowPosPx) {
            SetWindowPos(
                impl_->hwnd, nullptr, windowPosPx->x, windowPosPx->y,
                static_cast<int>(impl_->widthPx), static_cast<int>(impl_->heightPx),
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        if (!impl_->dcompRootAttached) {
            hr = impl_->dcompTarget->SetRoot(impl_->dcompVisual.Get());
            if (FAILED(hr)) return failedFrame(hr);
            impl_->dcompRootAttached = true;
        }
        hr = impl_->dcompDevice->Commit();
        if (FAILED(hr)) return failedFrame(hr);
        if (!confirmVisible && !wasHidden && present == S_OK && hr == S_OK) {
            (void)impl_->dcompDevice->WaitForCommitCompletion();
        }
        if (!confirmVisible && present == S_OK && hr == S_OK) {
            ++impl_->hiddenPresents;
        } else if (confirmVisible && (present != S_OK || hr != S_OK)) {
            impl_->confirmCommitQpc = 0;
        }
        // A hidden render can have a valid backing image while DXGI reports
        // STATUS_OCCLUDED. Only an actual S_OK flip qualifies for a fence.
        impl_->hasRenderedFrame = copied && hr == S_OK;
        impl_->submitted = present == S_OK && hr == S_OK;
        return hr;
    }

    const HRESULT hr = impl_->dcRenderTarget->EndDraw();
    if (impl_->trimPending) impl_->TrimDevice();
    if (FAILED(hr)) return failedFrame(hr);
    if (confirmVisible && (!IsWindowVisible(impl_->hwnd) || IsIconic(impl_->hwnd))) return E_FAIL;

    POINT srcPt{0, 0};
    SIZE sz{static_cast<LONG>(impl_->widthPx), static_cast<LONG>(impl_->heightPx)};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = masterAlpha;
    bf.AlphaFormat = AC_SRC_ALPHA;
    POINT dstPos{};
    POINT* dstPtr = nullptr;
    if (windowPosPx) {
        dstPos = *windowPosPx;
        dstPtr = &dstPos;
    }
    const BOOL ok = UpdateLayeredWindow(
        impl_->hwnd, nullptr, dstPtr, &sz, impl_->memDc, &srcPt, 0, &bf, ULW_ALPHA);
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    impl_->hasRenderedFrame = ok != FALSE;
    impl_->submitted = ok != FALSE;
    return ok ? S_OK : (error ? HRESULT_FROM_WIN32(error) : E_FAIL);
}

HRESULT AcrylicSurface::EndDrawWarmup() noexcept {
    if (!impl_->initialized || !impl_->drawing) return E_UNEXPECTED;
    impl_->drawing = false;
    if (impl_->usingDcomp) {
        const HRESULT hr = impl_->d2dContext->EndDraw();
        if (impl_->trimPending) impl_->TrimDevice();
        if (FAILED(hr)) {
            (void)impl_->Recover(hr);
            return hr;
        }
        if (impl_->d3dContext) impl_->d3dContext->Flush();
        return S_OK;
    }
    const HRESULT hr = impl_->dcRenderTarget->EndDraw();
    if (impl_->trimPending) impl_->TrimDevice();
    if (FAILED(hr)) (void)impl_->Recover(hr);
    return hr;
}

HRESULT AcrylicSurface::WaitForSubmission(uint32_t* presentId) const noexcept {
    if (!presentId || !impl_->initialized || impl_->drawing || !impl_->submitted) return E_INVALIDARG;
    *presentId = 0;
    if (!impl_->usingDcomp) return impl_->hasRenderedFrame && GdiFlush() ? S_OK : E_FAIL;
    UINT id{};
    const auto hr = impl_->swapChain->GetLastPresentCount(&id);
    if (hr != S_OK) return hr;
    if (!id) return E_FAIL;
    *presentId = id;
    return impl_->dcompDevice->WaitForCommitCompletion();
}

HRESULT AcrylicSurface::RebindComposition() const noexcept {
    if (!impl_->initialized || !impl_->usingDcomp || impl_->drawing ||
        !impl_->dcompDevice || !impl_->dcompTarget || !impl_->dcompVisual || !impl_->swapChain)
        return E_UNEXPECTED;
    HRESULT hr = impl_->dcompTarget->SetRoot(nullptr);
    if (FAILED(hr)) return hr;
    hr = impl_->dcompVisual->SetContent(nullptr);
    if (FAILED(hr)) return hr;
    hr = impl_->dcompDevice->Commit();
    if (FAILED(hr)) return hr;
    hr = impl_->dcompVisual->SetContent(impl_->swapChain.Get());
    if (FAILED(hr)) return hr;
    hr = impl_->dcompTarget->SetRoot(impl_->dcompVisual.Get());
    if (FAILED(hr)) return hr;
    impl_->dcompRootAttached = true;
    UINT lastId{};
    if (SUCCEEDED(impl_->swapChain->GetLastPresentCount(&lastId)) && lastId > impl_->hiddenPresents) {
        impl_->hiddenPresents = lastId;
    }
    return S_OK;
}

HRESULT AcrylicSurface::CheckPresentation(uint32_t presentId, uint32_t* refresh,
                                          uint32_t* actualCount,
                                          bool allowCoalescedHidden) const noexcept {
    if (!refresh || !presentId || !impl_->initialized || !impl_->usingDcomp || impl_->drawing ||
        !impl_->submitted) return E_INVALIDARG;
    *refresh = 0;
    if (actualCount) *actualCount = 0;
    const auto acceptStats = [&](UINT count, UINT refreshCount, LONGLONG syncQpc) noexcept -> bool {
        if (actualCount) *actualCount = count;
        if (!refreshCount) return false;
        if (count == presentId) return true;
        return allowCoalescedHidden && impl_->hiddenPresents > 0 && impl_->confirmCommitQpc > 0 &&
               count > impl_->confirmInitialCount && count < presentId &&
               (presentId - count) <= impl_->hiddenPresents &&
               refreshCount > impl_->confirmInitialRefresh &&
               syncQpc > 0 && static_cast<uint64_t>(syncQpc) >= impl_->confirmCommitQpc;
    };
    DXGI_FRAME_STATISTICS stats{};
    const auto hr = impl_->swapChain->GetFrameStatistics(&stats);
    const bool zeroLegacyStats = (hr == S_OK && stats.PresentCount == 0u && stats.PresentRefreshCount == 0u);
    if (hr == S_OK) {
        if (acceptStats(stats.PresentCount, stats.PresentRefreshCount, stats.SyncQPCTime.QuadPart)) {
            *refresh = stats.PresentRefreshCount;
            return S_OK;
        }
        if (!zeroLegacyStats) return S_FALSE;
    }
    // Explicitly unsupported or uninitialized zero legacy statistics may be exposed by
    // the same composition swap chain's media interface. Never use this as a fallback
    // for stale/disjoint, conflicting non-zero count, device loss, or protection failure.
    if (!zeroLegacyStats && hr != DXGI_ERROR_UNSUPPORTED && hr != DXGI_ERROR_INVALID_CALL && hr != E_NOTIMPL)
        return hr;
    ComPtr<IDXGISwapChainMedia> media;
    if (FAILED(impl_->swapChain.As(&media))) return zeroLegacyStats ? S_FALSE : hr;
    DXGI_FRAME_STATISTICS_MEDIA mediaStats{};
    const auto mediaHr = media->GetFrameStatisticsMedia(&mediaStats);
    if (mediaHr != S_OK) return zeroLegacyStats ? S_FALSE : mediaHr;
    if (mediaStats.CompositionMode != DXGI_FRAME_PRESENTATION_MODE_COMPOSED ||
        !acceptStats(mediaStats.PresentCount, mediaStats.PresentRefreshCount, mediaStats.SyncQPCTime.QuadPart))
        return S_FALSE;
    *refresh = mediaStats.PresentRefreshCount;
    return S_OK;
}

bool AcrylicSurface::Presented(uint32_t presentId, uint32_t* refresh) const noexcept {
    return CheckPresentation(presentId, refresh) == S_OK;
}

bool AcrylicSurface::ReadbackLastFrameBgra(
    std::vector<uint8_t>* outPixels, uint32_t* outWidth, uint32_t* outHeight) const {
    if (!impl_->initialized || !impl_->hasRenderedFrame || !outPixels || !outWidth || !outHeight) return false;
    const size_t byteCount = static_cast<size_t>(impl_->widthPx) * impl_->heightPx * 4u;
    if (!impl_->usingDcomp) {
        if (!impl_->dibBits || !GdiFlush()) return false;
        outPixels->resize(byteCount);
        std::memcpy(outPixels->data(), impl_->dibBits, byteCount);
        *outWidth = impl_->widthPx;
        *outHeight = impl_->heightPx;
        return true;
    }
    if (!impl_->stagingTex || !impl_->d3dContext) return false;
    outPixels->resize(byteCount); // Allocate before Map so bad_alloc cannot strand the mapping.
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(impl_->d3dContext->Map(impl_->stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
    }
    const size_t rowBytes = static_cast<size_t>(impl_->widthPx) * 4u;
    for (uint32_t y = 0; y < impl_->heightPx; ++y) {
        const auto* src = static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch;
        std::memcpy(outPixels->data() + static_cast<size_t>(y) * rowBytes, src, rowBytes);
    }
    impl_->d3dContext->Unmap(impl_->stagingTex.Get(), 0);
    *outWidth = impl_->widthPx;
    *outHeight = impl_->heightPx;
    return true;
}

void AcrylicSurface::TrimGraphicsMemory() noexcept {
    if (impl_->usingDcomp) impl_->TrimDevice();
}

bool AcrylicSurface::SetDismissOnOutsideClick(bool enabled) noexcept {
    if (!impl_->subclassed) return false;
    if (!impl_->WatchOutside(enabled && IsWindowVisible(impl_->hwnd))) return false;
    impl_->dismissOutside = enabled;
    return true;
}

void AcrylicSurface::UnhookOutside() noexcept {
    if (Impl::mouseHook) {
        UnhookWindowsHookEx(Impl::mouseHook);
        Impl::mouseHook = nullptr;
    }
}

void AcrylicSurface::NotifyPointerDown(POINT screenPx) noexcept {
    for (auto* p = Impl::panels; p; p = p->nextPanel) {
        RECT bounds{};
        if (GetWindowRect(p->hwnd, &bounds) && !PtInRect(&bounds, screenPx)) {
            // Never run host code inside the input hook or consume the click.
            PostMessageW(p->hwnd, SurfaceMessage(), Dismiss, static_cast<LPARAM>(p->panelId));
        }
    }
}

void AcrylicSurface::Reset() noexcept {
    if (!impl_) return;
    impl_->DetachWindow();
    if (impl_->drawing) {
        if (impl_->usingDcomp) (void)impl_->d2dContext->EndDraw();
        else (void)impl_->dcRenderTarget->EndDraw();
    }
    impl_->drawing = false;
    impl_->submitted = false;
    impl_->ReleaseDcomp();
    impl_->ReleaseLayered();
    impl_->d2dFactory1.Reset();
    impl_->initialized = false;
    impl_->usingDcomp = false;
    impl_->hwnd = nullptr;
    impl_->widthPx = 0;
    impl_->heightPx = 0;
}

bool AcrylicSurface::HasSubmittedFrame() const noexcept { return impl_->submitted; }
bool AcrylicSurface::IsInitialized() const noexcept { return impl_ && impl_->initialized; }
WindowsBackdropTier AcrylicSurface::ActiveTier() const noexcept { return impl_->applyResult.activeTier; }
const AcrylicApplyResult& AcrylicSurface::LastApplyResult() const noexcept { return impl_->applyResult; }
ID2D1Factory* AcrylicSurface::D2DFactory() const noexcept { return impl_->d2dFactory1.Get(); }

} // namespace coop::ui_d2d
