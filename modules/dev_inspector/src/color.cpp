// Purpose: sRGB to OKLCH, HSL and WCAG contrast with DXGI magnification
// Entry: picker
// Layer: L4 dev_inspector
// Thread: UI paints, thread pool opens DXGI and waits for frames.
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#include "color.h"
#include "hud.h"
#include "picker_diag.h"
#include <d3d11.h>
#include <dxgi1_3.h>
#include <cmath>
#include <numbers>
namespace coop::dev_inspector {
namespace {
struct Channels {
    double r, g, b;
};
Channels channels(unsigned rgb) {
    return {((rgb >> 16) & 255) / 255., ((rgb >> 8) & 255) / 255., (rgb & 255) / 255.};
}
Channels linear(Channels c) {
    auto channel = [](double x) { return x <= .04045 ? x / 12.92 : std::pow((x + .055) / 1.055, 2.4); };
    return {channel(c.r), channel(c.g), channel(c.b)};
}
double luminance(unsigned rgb) {
    auto [r, g, b] = linear(channels(rgb));
    return .2126 * r + .7152 * g + .0722 * b;
}
} // namespace
double contrast(unsigned a, unsigned b) {
    auto x = luminance(a), y = luminance(b);
    return (std::max(x, y) + .05) / (std::min(x, y) + .05);
}
std::wstring colorText(unsigned rgb, size_t format) {
    if (format == 0)
        return std::format(L"#{:06X}", rgb & 0xffffff);
    if (format == 1)
        return std::format(L"rgb({}, {}, {})", (rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
    auto c = channels(rgb);
    if (format == 2) {
        auto [r, g, b] = linear(c);
        const auto l = std::cbrt(.4122214708 * r + .5363325363 * g + .0514459929 * b);
        const auto m = std::cbrt(.2119034982 * r + .6806995451 * g + .1073969566 * b);
        const auto s = std::cbrt(.0883024619 * r + .2817188376 * g + .6299787005 * b);
        const double light = .2104542553 * l + .793617785 * m - .0040720468 * s;
        const double a = 1.9779984951 * l - 2.428592205 * m + .4505937099 * s;
        const double v = .0259040371 * l + .7827717662 * m - .808675766 * s;
        auto chroma = std::hypot(a, v);
        auto angle = chroma < 1e-6 ? 0. : std::fmod(std::atan2(v, a) * 180 / std::numbers::pi + 360, 360.);
        return std::format(L"oklch({:.2f}% {:.4f} {:.2f})", light * 100, chroma, angle);
    }
    auto [lo, hi] = std::minmax({c.r, c.g, c.b});
    const auto delta = hi - lo, mid = (hi + lo) * .5;
    const double sat = delta ? delta / (1 - std::abs(2 * mid - 1)) : 0;
    const double hue = !delta      ? 0
                       : hi == c.r ? (c.g - c.b) / delta
                       : hi == c.g ? 2 + (c.b - c.r) / delta
                                   : 4 + (c.r - c.g) / delta;
    return std::format(L"hsl({:.1f} {:.1f}% {:.1f}%)", std::fmod(hue * 60 + 360, 360.), sat * 100, mid * 100);
}
std::array<std::wstring, 4> describe(unsigned rgb) {
    return {colorText(rgb, 0), colorText(rgb, 1), colorText(rgb, 2), colorText(rgb, 3)};
}
POINT sourcePoint(POINT p, LONG w, LONG h, DXGI_MODE_ROTATION rotation) {
    switch (rotation) {
    case DXGI_MODE_ROTATION_ROTATE90:
        return {p.y, h - 1 - p.x};
    case DXGI_MODE_ROTATION_ROTATE180:
        return {w - 1 - p.x, h - 1 - p.y};
    case DXGI_MODE_ROTATION_ROTATE270:
        return {w - 1 - p.y, p.x};
    default:
        return p;
    }
}
namespace {
struct Desktop {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> stream;
    ComPtr<ID3D11Texture2D> image, staging;
    DXGI_OUTPUT_DESC output{};
    void reset() noexcept {
        ComPtr<IDXGIDevice3> dxgi;
        if (device)
            device.As(&dxgi);
        *this = {};
        if (dxgi)
            dxgi->Trim();
    }
    bool start(HMONITOR monitor) {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
            return false;
        for (UINT a = 0;; ++a) {
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(a, &adapter)))
                return false;
            for (UINT i = 0;; ++i) {
                ComPtr<IDXGIOutput> item;
                if (FAILED(adapter->EnumOutputs(i, &item)))
                    break;
                if (FAILED(item->GetDesc(&output)) || output.Monitor != monitor || !output.AttachedToDesktop)
                    continue;
                ComPtr<IDXGIOutput1> source;
                return SUCCEEDED(item.As(&source)) &&
                       SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                                   &device, nullptr, &context)) &&
                       SUCCEEDED(source->DuplicateOutput(device.Get(), &stream));
            }
        }
    }
    HRESULT consume(const DXGI_OUTDUPL_FRAME_INFO &info, const ComPtr<IDXGIResource> &resource) {
        struct Release {
            IDXGIOutputDuplication *p;
            ~Release() { p->ReleaseFrame(); }
        } release{stream.Get()};
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource.As(&texture)))
            return E_FAIL;
        if (!image) {
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            if ((desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
                 desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) ||
                desc.Width < 11 || desc.Height < 11)
                return E_FAIL;
            desc.BindFlags = 0;
            desc.MiscFlags = 0;
            desc.CPUAccessFlags = 0;
            desc.Usage = D3D11_USAGE_DEFAULT;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &image)))
                return E_FAIL;
            desc.Width = desc.Height = 11;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
                return E_FAIL;
        }
        if (info.LastPresentTime.QuadPart || !info.LastMouseUpdateTime.QuadPart || !ready) {
            context->CopyResource(image.Get(), texture.Get());
            ready = true;
        }
        return S_OK;
    }
    bool ready{};
};
double halfToDouble(uint16_t bits) noexcept {
    const uint32_t sign = (bits >> 15) & 1u;
    const uint32_t exp = (bits >> 10) & 0x1fu;
    const uint32_t mant = bits & 0x3ffu;
    double v{};
    if (exp == 0x1fu)
        v = mant ? 0.0 : (sign ? 0.0 : 1.0);
    else if (exp == 0)
        v = mant ? std::ldexp(static_cast<double>(mant), -24) : 0.0;
    else
        v = std::ldexp(static_cast<double>(mant | 0x400u), static_cast<int>(exp) - 25);
    return sign ? -v : v;
}
unsigned linearToSrgb8(double v) noexcept {
    if (!(v > 0.0))
        return 0u;
    const double x = std::min(v, 1.0);
    const double s = x <= 0.0031308 ? x * 12.92 : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055;
    return static_cast<unsigned>(std::lround(std::clamp(s, 0.0, 1.0) * 255.0));
}
unsigned fp16ToRgb(const uint16_t *px) noexcept {
    return (linearToSrgb8(halfToDouble(px[0])) << 16) |
           (linearToSrgb8(halfToDouble(px[1])) << 8) |
           linearToSrgb8(halfToDouble(px[2]));
}
} // namespace
HRESULT readGrid(ID3D11DeviceContext *context, ID3D11Texture2D *image, ID3D11Texture2D *staging, POINT local,
                 DXGI_MODE_ROTATION rotation, Grid &grid) {
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
        return E_INVALIDARG;
    const LONG width = static_cast<LONG>(desc.Width), height = static_cast<LONG>(desc.Height);
    if (width < 11 || height < 11)
        return E_INVALIDARG;
    const auto point = sourcePoint(local, width, height, rotation);
    if (point.x < 0 || point.y < 0 || point.x >= width || point.y >= height)
        return E_INVALIDARG;
    const LONG left = std::clamp(point.x - 5, 0L, width - 11), top = std::clamp(point.y - 5, 0L, height - 11);
    const auto x = static_cast<UINT>(left), y = static_cast<UINT>(top);
    D3D11_BOX box{x, y, 0, x + 11, y + 11, 1};
    context->CopySubresourceRegion(staging, 0, 0, 0, 0, image, 0, &box);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &map)))
        return E_FAIL;
    const bool fp16 = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    for (int j = -5; j <= 5; ++j)
        for (int i = -5; i <= 5; ++i) {
            auto p = sourcePoint({local.x + i, local.y + j}, width, height, rotation);
            const auto row = static_cast<const BYTE *>(map.pData) + std::clamp(p.y - top, 0L, 10L) * map.RowPitch;
            const auto col = std::clamp(p.x - left, 0L, 10L);
            grid[(j + 5) * 11 + i + 5] =
                fp16 ? fp16ToRgb(reinterpret_cast<const uint16_t *>(row) + col * 4)
                     : reinterpret_cast<const unsigned *>(row)[col] & 0xffffff;
        }
    context->Unmap(staging, 0);
    return S_OK;
}
namespace {
class Picker final : public Module, public Hud {
    // Only a user-triggered pick reads pixels. The first patch does not depend on
    // DXGI startup, a full-monitor texture copy, or a compositor frame deadline.
    struct Patch {
        HDC dc{};
        HBITMAP bitmap{};
        HGDIOBJ old{};
        void *bits{};
        ~Patch() { reset(); }
        void reset() noexcept {
            if (old)
                SelectObject(dc, old);
            if (bitmap)
                DeleteObject(bitmap);
            if (dc)
                DeleteDC(dc);
            dc = nullptr;
            bitmap = nullptr;
            old = bits = nullptr;
        }
        bool init() {
            if (old)
                return true;
            BITMAPINFO bmi{};
            bmi.bmiHeader = {sizeof(BITMAPINFOHEADER), 11, -11, 1, 32, BI_RGB};
            dc = CreateCompatibleDC(nullptr);
            if (dc && (bitmap = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0)))
                old = SelectObject(dc, bitmap);
            if (!old)
                reset();
            return old != nullptr;
        }
        bool tryCaptureUnobscuredStatic(POINT p, LONG x, LONG y, Grid &grid) {
            HWND target = WindowFromPoint(p);
            if (!target || target != GetAncestor(target, GA_ROOT) || !IsWindowVisible(target) || IsIconic(target))
                return false;
            const LONG_PTR ex = GetWindowLongPtrW(target, GWL_EXSTYLE);
            if (ex & (WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP))
                return false;
            wchar_t cls[32]{};
            if (!GetClassNameW(target, cls, 32) ||
                (std::wstring_view(cls) != L"Static" && std::wstring_view(cls) != L"STATIC") ||
                (GetWindowLongPtrW(target, GWL_STYLE) & SS_TYPEMASK) != SS_BITMAP)
                return false;
            RECT wr{};
            if (!GetWindowRect(target, &wr) || wr.left > x || wr.top > y || wr.right < x + 11 || wr.bottom < y + 11)
                return false;
            const RECT patchRect{x, y, x + 11, y + 11};
            for (HWND above = GetWindow(target, GW_HWNDPREV); above; above = GetWindow(above, GW_HWNDPREV)) {
                if (!IsWindowVisible(above))
                    continue;
                RECT ar{};
                if (!GetWindowRect(above, &ar))
                    return false;
                if (ar.right > patchRect.left && ar.bottom > patchRect.top &&
                    ar.left < patchRect.right && ar.top < patchRect.bottom)
                    return false;
            }
            const auto wdc = GetWindowDC(target);
            if (!wdc)
                return false;
            const bool copied = BitBlt(dc, 0, 0, 11, 11, wdc, x - wr.left, y - wr.top, SRCCOPY) && GdiFlush();
            ReleaseDC(target, wdc);
            if (!copied)
                return false;
            centerPatch(static_cast<const unsigned *>(bits), {p.x - x, p.y - y}, grid);
            return hasColor(grid);
        }
        bool capture(POINT p, Grid &grid) {
            MONITORINFO m{sizeof(MONITORINFO)};
            if (!GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONULL), &m))
                return false;
            const auto &r = m.rcMonitor;
            if (r.right - r.left < 11 || r.bottom - r.top < 11)
                return false;
            const auto x = std::clamp(p.x - 5, r.left, r.right - 11);
            const auto y = std::clamp(p.y - 5, r.top, r.bottom - 11);
            if (tryCaptureUnobscuredStatic(p, x, y, grid))
                return true;
            const auto screen = GetDC(nullptr);
            if (!screen)
                return false;
            const bool copied = BitBlt(dc, 0, 0, 11, 11, screen, x, y, SRCCOPY | CAPTUREBLT) && GdiFlush();
            if (copied)
                centerPatch(static_cast<const unsigned *>(bits), {p.x - x, p.y - y}, grid);
            // A solid black desktop is valid. Verify the center independently before accepting it.
            const bool valid = copied && (hasColor(grid) || GetPixel(screen, p.x, p.y) == RGB(0, 0, 0));
            ReleaseDC(nullptr, screen);
            return valid;
        }
    } patch;
  public:
    static bool sample(POINT point, Grid &grid) {
        Patch single;
        return single.init() && single.capture(point, grid);
    }
  private:
    Desktop desktop;
    HMONITOR opening{};
    ComPtr<IDWriteTextFormat> mainFont, helpFont;
    std::wstring help;
    uint64_t helpGeneration{UINT64_MAX};
    bool preparePicker() {
        if (!hwnd && !create(WS_EX_TOOLWINDOW | WS_EX_TOPMOST))
            return false;
        if (!excluded(hwnd))
            return false;
        if (!patch.init() || !warmSurface(284, 348) || !excluded(hwnd))
            return false;
        const auto gen = ui_d2d::CurrentAppearance().generation;
        if (help.empty() || helpGeneration != gen) {
            help = local("color.help", L"Tab 格式   Space 对比   Enter 复制   Esc 取消",
                         L"Tab format   Space compare   Enter copy   Esc");
            helpGeneration = gen;
        }
        auto prepareFont = [&](ComPtr<IDWriteTextFormat> &f, float size, bool mono) {
            if (f)
                return true;
            if (FAILED(ui_d2d::CreateHudTextFormat(write.Get(), mono ? L"#FFAA22" : help,
                                                   mono ? theme->typography.monoFontFamily : theme->typography.uiFontFamily,
                                                   size, DWRITE_FONT_WEIGHT_NORMAL, mono, &f)))
                return false;
            f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            return true;
        };
        return prepareFont(mainFont, 13, true) && prepareFont(helpFont, 11, false);
    }
    picker_diag::PickerDiag evidence;
    bool firstPatch(bool initial = false) {
        POINT p{};
        if (!GetCursorPos(&p))
            return false;
        const bool armed = initial && !IsWindowVisible(hwnd) && evidence.begin(p);
        LARGE_INTEGER sampled{}, submitted{};
        Grid sample{};
        if (!patch.capture(p, sample))
            return false;
        lastGdiSampleMs = GetTickCount64();
        if (!initial && IsWindowVisible(hwnd) && p.x == last.x && p.y == last.y && sample == pixels)
            return true;
        pixels = sample;
        if (armed)
            QueryPerformanceCounter(&sampled);
        last = p;
        const bool hidden = !IsWindowVisible(hwnd);
        if (!place(p, 284, 348, armed ? &submitted : nullptr))
            return false;
        if (armed)
            evidence.first(sampled, submitted);
        if (hidden)
            return true;
        InvalidateRect(hwnd, nullptr, FALSE);
        return UpdateWindow(hwnd) != FALSE;
    }
    static constexpr UINT reflow = WM_APP + 484;
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> frame;
    HRESULT result{};
    static void waitFrame(void *context, const std::atomic<bool> &stop) noexcept {
        auto &self = *static_cast<Picker *>(context);
        if (stop.load()) {
            self.result = E_ABORT;
            return;
        }
        if (self.opening && !self.desktop.start(self.opening)) {
            self.result = E_FAIL;
            return;
        }
        while (!stop.load()) {
            self.result = self.desktop.stream->AcquireNextFrame(25, &self.info, self.frame.ReleaseAndGetAddressOf());
            if (self.result != DXGI_ERROR_WAIT_TIMEOUT)
                break;
        }
    }
    FrameWork waiter{waitFrame, this};
    bool awaitFrame() {
        if (!active || (!opening && !desktop.stream))
            return false;
        result = S_FALSE;
        return waiter.submit(hwnd);
    }
    void releaseDesktop() noexcept {
        waiter.close();
        if (frame) {
            desktop.stream->ReleaseFrame();
            frame.Reset();
        }
        opening = nullptr;
        desktop.reset();
    }
    void retireDesktop() noexcept {
        waiter.cancel();
        if (!waiter.retiring())
            releaseDesktop();
    }
  public:
    ~Picker() override {
        OnDismiss();
        releaseClipboardAnchor();
    }
  private:
    Grid pixels{};
    POINT last{};
    unsigned reference = 0xffffff;
    size_t format{};
    bool active{}, entering{};
    HWND previous{};
    HHOOK mouse{}, keyboard{};
    static inline thread_local Picker *listener{};
    static constexpr UINT input = WM_APP + 490;
    static constexpr UINT postActivate = WM_APP + 491;
    static constexpr UINT deferredRewarm = WM_APP + 492;
    static constexpr UINT_PTR polling = 1;
    bool moving{}, gdiOnly{}, pendingFirstPatch{}, pendingActivate{}, keepWarmOnClose{}, pendingRewarm{};
    ULONGLONG lastGdiSampleMs{};
    LONGLONG postActivateQpc{};
    static LONGLONG qpcNow() noexcept {
        LARGE_INTEGER v{};
        QueryPerformanceCounter(&v);
        return v.QuadPart;
    }
    static double qpcElapsedMs(LONGLONG since) noexcept {
        if (since <= 0) return 1000.0;
        LARGE_INTEGER now{}, freq{};
        if (!QueryPerformanceCounter(&now) || !QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0)
            return 1000.0;
        return double(now.QuadPart - since) * 1000.0 / double(freq.QuadPart);
    }
    static LRESULT CALLBACK mouseEvent(int code, WPARAM msg, LPARAM data) noexcept {
        if (code == HC_ACTION && listener) {
            auto &self = *listener;
            if (msg == WM_MOUSEMOVE && !self.moving)
                self.moving = PostMessageW(self.hwnd, input, msg, 0) != FALSE;
            if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) {
                const auto point = reinterpret_cast<const MSLLHOOKSTRUCT *>(data)->pt;
                if (PostMessageW(self.hwnd, input, msg, MAKELPARAM(point.x, point.y)))
                    return 1;
            }
        }
        return CallNextHookEx(nullptr, code, msg, data);
    }
    static LRESULT CALLBACK keyEvent(int code, WPARAM msg, LPARAM data) noexcept {
        if (code == HC_ACTION && listener && (msg == WM_KEYDOWN || msg == WM_KEYUP)) {
            const auto key = reinterpret_cast<const KBDLLHOOKSTRUCT *>(data)->vkCode;
            if (key == 'C' || key == VK_TAB || key == VK_ESCAPE || key == VK_SPACE || key == VK_RETURN) {
                if (msg == WM_KEYUP || PostMessageW(listener->hwnd, input, WM_KEYDOWN, key))
                    return 1;
            }
        }
        return CallNextHookEx(nullptr, code, msg, data);
    }
    void OnUnhook() noexcept override {
        if (listener == this)
            listener = nullptr;
        if (mouse)
            UnhookWindowsHookEx(std::exchange(mouse, nullptr));
        if (keyboard)
            UnhookWindowsHookEx(std::exchange(keyboard, nullptr));
    }
    void installHooks() noexcept {
        if (!listener) {
            listener = this;
            const auto module = GetModuleHandleW(nullptr);
            mouse = SetWindowsHookExW(WH_MOUSE_LL, mouseEvent, module, 0);
            keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, keyEvent, module, 0);
        }
    }
    void unlisten() noexcept {
        OnUnhook();
        if (hwnd) {
            KillTimer(hwnd, polling);
            MSG stale{};
            while (PeekMessageW(&stale, hwnd, input, deferredRewarm, PM_REMOVE)) {}
        }
        moving = gdiOnly = false;
        lastGdiSampleMs = 0;
        postActivateQpc = 0;
        pendingFirstPatch = false;
        pendingActivate = false;
        pendingRewarm = false;
    }
    UINT_PTR expiry{}, timerSerial{100};
    HWND clipboardAnchor{};
    void releaseClipboardAnchor() noexcept {
        if (clipboardAnchor) {
            if (IsWindow(clipboardAnchor))
                DestroyWindow(clipboardAnchor);
            clipboardAnchor = nullptr;
        }
    }
    void cancelExpiry() noexcept {
        if (expiry && hwnd)
            KillTimer(hwnd, expiry);
        expiry = 0;
    }
    void releaseHiddenWindow() noexcept {
        cancelExpiry();
        // DestroyWindow synchronously drains any remaining callback in WM_DESTROY.
        clear();
        patch.reset();
        mainFont.Reset();
        helpFont.Reset();
    }
    void rewarmFresh() noexcept {
        releaseDesktop();
        if (clipboardAnchor && GetClipboardOwner() != clipboardAnchor)
            releaseClipboardAnchor();
        if (hwnd && GetClipboardOwner() == hwnd) {
            cancelExpiry();
            resetSurface();
            ShowWindow(hwnd, SW_HIDE);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            releaseClipboardAnchor();
            clipboardAnchor = hwnd;
            hwnd = nullptr;
            patch.reset();
            mainFont.Reset();
            helpFont.Reset();
        } else {
            releaseHiddenWindow();
        }
        try {
            if (preparePicker()) {
                primeHiddenFrame();
                scheduleExpiry();
            }
        } catch (...) {
            releaseHiddenWindow();
        }
    }
    void scheduleExpiry() noexcept {
        cancelExpiry();
        // The host does not always broadcast Idle after a tray-only warmup.
        if (hwnd && !active) {
            expiry = evidence.isArmed()
                ? SetTimer(hwnd, ++timerSerial, 25000u, nullptr)
                : SetTimer(hwnd, ++timerSerial, 2500u, nullptr);
            if (!expiry)
                releaseHiddenWindow();
        }
    }
    void OnDismiss() noexcept override {
        endPick(false);
        releaseHiddenWindow();
    }
    void endPick(bool reuse = true) noexcept {
        const bool rewarmSurface = reuse && (keepWarmOnClose || evidence.isArmed());
        evidence.reset();
        keepWarmOnClose = false;
        active = false;
        const bool restore = hwnd && GetForegroundWindow() == hwnd;
        unlisten();
        retireDesktop();
        if (hwnd && GetCapture() == hwnd)
            ReleaseCapture();
        if (hwnd && IsWindowVisible(hwnd))
            ShowWindow(hwnd, SW_HIDE);
        pixels.fill(0);
        if (patch.bits)
            SecureZeroMemory(patch.bits, sizeof(Grid));
        if (restore && previous && IsWindow(previous))
            SetForegroundWindow(previous);
        previous = nullptr;
        if (rewarmSurface && hwnd) {
            pendingRewarm = true;
            if (PostMessageW(hwnd, deferredRewarm, 0, 0))
                return;
            pendingRewarm = false;
            rewarmFresh();
            return;
        }
        if (reuse)
            scheduleExpiry();
    }
    void OnTrimMemory(TrimLevel level) noexcept override {
        if (active)
            return;
        // Drop the surface, hidden HWND, font COM references and scratch DIB
        // together: a remembered font alone can keep its shared factory alive.
        (void)level;
        OnDismiss();
        if (clipboardAnchor && GetClipboardOwner() != clipboardAnchor)
            releaseClipboardAnchor();
    }
    bool followCursor() {
        POINT p{};
        if (!GetCursorPos(&p))
            return false;
        auto monitor = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
        if (desktop.output.Monitor != monitor || !desktop.image) {
            desktop.reset();
            opening = monitor;
            return firstPatch();
        }
        Grid next{};
        POINT local{p.x - desktop.output.DesktopCoordinates.left, p.y - desktop.output.DesktopCoordinates.top};
        if (FAILED(readGrid(desktop.context.Get(), desktop.image.Get(), desktop.staging.Get(),
                            local, desktop.output.Rotation, next)) || !hasColor(next))
            return firstPatch();
        if (last.x != p.x || last.y != p.y || next != pixels) {
            last = p;
            pixels = next;
            if (!place(p, 284, 348))
                return false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return true;
    }
    void draw(ID2D1RenderTarget *canvas) override {
        ComPtr<ID2D1SolidColorBrush> brush;
        auto font = mainFont;
        if (!font || FAILED(canvas->CreateSolidColorBrush(theme->colors.text, &brush)))
            throw std::runtime_error("brush");
        for (int j = 0; j < 11; ++j)
            for (int i = 0; i < 11; ++i) {
                const float x = 21.f + i * 22.f, y = 16.f + j * 22.f;
                brush->SetColor(D2D1::ColorF(pixels[j * 11 + i]));
                canvas->FillRectangle(D2D1::RectF(x, y, x + 21, y + 21), brush.Get());
            }
        brush->SetColor(D2D1::ColorF(0u));
        canvas->DrawRectangle(D2D1::RectF(129, 124, 154, 149), brush.Get(), 2);
        brush->SetColor(D2D1::ColorF(0xffffffu));
        canvas->DrawRectangle(D2D1::RectF(131, 126, 152, 147), brush.Get(), 2);
        auto row = [&](const std::wstring &text, float y, D2D1_COLOR_F color) {
            brush->SetColor(color);
            canvas->DrawText(text.data(), static_cast<UINT32>(text.size()), font.Get(),
                             D2D1::RectF(3, y, 281, y + 24), brush.Get());
        };
        const auto displayed = pixels[60];
        const auto ratio = contrast(displayed, reference);
        row(colorText(displayed, format), 266, theme->colors.text);
        // Separate the grade from the sample. The small marker is the only
        // accent on this row, independent of the two colors under comparison.
        brush->SetColor(theme->colors.accent);
        canvas->FillRoundedRectangle(D2D1::RoundedRect({12,294,15,308},1.5f,1.5f),brush.Get());
        row(std::format(L"#{:06X}  {:.2f}:1  WCAG {}", reference, ratio, wcagGrade(ratio)),
            292, theme->colors.text2);
        font = helpFont;
        row(help, 318, theme->colors.text2);
        evidence.content(pixels, reference, format, help, *theme);
    }
    void fallback() {
        releaseDesktop();
        gdiOnly = true;
        // Cursor input samples immediately. Coalesce stationary GDI fallback timer ticks.
        if (!firstPatch() || !SetCoalescableTimer(hwnd, polling, 500, nullptr, 64)) {
            OnDismiss();
            failure();
        }
    }
    PickResult commit(UINT msg, WPARAM key, POINT point) {
        if (msg == WM_LBUTTONDOWN || (msg == WM_KEYDOWN && (key == VK_RETURN || key == VK_SPACE))) {
            // The final sample must correspond to the click, even with an outstanding DXGI wait.
            Grid finalSample{};
            if (!patch.capture(point, finalSample))
                return PickResult::Failed;
            pixels = finalSample;
        }
        return finishPick(msg, key, pixels[60], reference, format, point,
            [this](std::wstring_view value) { return copyText(hwnd, value); },
            [this](std::wstring_view summary, const ui_d2d::ToastOptions &options) {
                endPick();
                const std::wstring_view args[]{summary};
                ui_d2d::ShowGlobalToastKey("toast.color.copied", options, args);
            });
    }
    LRESULT message(UINT msg, WPARAM w, LPARAM l) override {
        if (msg == WM_TIMER && expiry && w == expiry) {
            if (!active)
                releaseHiddenWindow();
            return 0;
        }
        if (msg == WM_DESTROY) {
            cancelExpiry();
            if (active)
                endPick(false);
            releaseDesktop();
        }
        if (msg == FrameWork::arrived) {
            const bool discard = waiter.retiring();
            if (!waiter.complete(w))
                return 0;
            HRESULT hr = result;
            if (discard || !active) {
                releaseDesktop();
                if (!active)
                    return 0;
                // A new pick already presented its GDI patch. Never overlap
                // DuplicateOutput calls for the same output across sessions.
                opening = MonitorFromPoint(last, MONITOR_DEFAULTTONEAREST);
                if (awaitFrame())
                    return 0;
            } else {
                opening = nullptr;
                if (frame) {
                    hr = desktop.consume(info, frame);
                    frame.Reset();
                }
                if (SUCCEEDED(hr) && followCursor() && awaitFrame())
                    return 0;
            }
            fallback();
            return 0;
        }
        if (msg == postActivate) {
            if (active && !entering) {
                pendingFirstPatch = false;
                pendingActivate = false;
                postActivateQpc = 0;
                (void)finishActivate();
            }
            return 0;
        }
        if (msg == deferredRewarm) {
            if (!active && !entering && std::exchange(pendingRewarm, false))
                rewarmFresh();
            return 0;
        }
        if (msg == WM_SETCURSOR) {
            SetCursor(LoadCursorW(nullptr, IDC_CROSS));
            return TRUE;
        }
        if (!active && msg == WM_PAINT) {
            ValidateRect(hwnd, nullptr);
            return 0;
        }
        if (active) {
            POINT point = last;
            if (msg == input) {
                msg = static_cast<UINT>(w);
                w = static_cast<WPARAM>(l);
                if (msg == WM_MOUSEMOVE)
                    moving = false;
                if (msg == WM_LBUTTONDOWN)
                    point = {static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l))};
            } else if (msg == WM_LBUTTONDOWN)
                GetCursorPos(&point);
            if (msg == WM_KEYDOWN)
                GetCursorPos(&point);
            if (msg == WM_DISPLAYCHANGE || msg == WM_DWMCOMPOSITIONCHANGED || msg == WM_DPICHANGED) {
                if (!excluded(hwnd)) {
                    endPick(false);
                    releaseHiddenWindow();
                    failure();
                    return 0;
                }
                if (msg == WM_DWMCOMPOSITIONCHANGED) {
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
            if (gdiOnly && ((msg == WM_TIMER && w == polling) || msg == WM_MOUSEMOVE || msg == WM_DISPLAYCHANGE)) {
                if (msg == WM_TIMER && w == polling) {
                    POINT cur{};
                    const ULONGLONG nowMs = GetTickCount64();
                    if (GetCursorPos(&cur) && cur.x == last.x && cur.y == last.y &&
                        lastGdiSampleMs != 0 && nowMs >= lastGdiSampleMs && (nowMs - lastGdiSampleMs) < 500) {
                        return 0;
                    }
                }
                firstPatch();
                return 0;
            }
            if (msg == WM_DPICHANGED) {
                PostMessageW(hwnd, reflow, 0, 0);
                return Hud::message(msg, w, l);
            }
            if (msg == reflow) {
                if (!place(last, 284, 348))
                    OnDismiss();
                return 0;
            }
            if (msg == WM_MOUSEMOVE || msg == WM_DISPLAYCHANGE) {
                POINT p{};
                if (msg == WM_MOUSEMOVE && GetCursorPos(&p)) {
                    if (p.x == last.x && p.y == last.y)
                        return 0;
                    if (waiter.retiring() || opening) {
                        if (!firstPatch()) {
                            OnDismiss();
                            failure();
                        }
                        return 0;
                    }
                    // The waiter only acquires the next resource. Sampling the last
                    // completed texture on this monitor never blocks on that wait.
                    if (desktop.image && desktop.output.Monitor == MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST)) {
                        POINT local{p.x - desktop.output.DesktopCoordinates.left, p.y - desktop.output.DesktopCoordinates.top};
                        Grid next{};
                        if (SUCCEEDED(readGrid(desktop.context.Get(), desktop.image.Get(), desktop.staging.Get(),
                                               local, desktop.output.Rotation, next)) && hasColor(next)) {
                            pixels = next;
                            last = p;
                            if (!place(p, 284, 348))
                                OnDismiss();
                            else
                                InvalidateRect(hwnd, nullptr, FALSE);
                            return 0;
                        }
                        firstPatch();
                        return 0;
                    }
                }
                retireDesktop();
                if (!firstPatch()) {
                    OnDismiss();
                    failure();
                } else if (!waiter.retiring()) {
                    opening = MonitorFromPoint(last, MONITOR_DEFAULTTONEAREST);
                    if (!awaitFrame())
                        fallback();
                }
                return 0;
            }
            const auto pickResult = commit(msg, w, point);
            if (pickResult == PickResult::Failed)
                failure();
            if (pickResult == PickResult::Copied || pickResult == PickResult::Failed)
                return 0;
            if (msg == WM_KEYDOWN && (w == VK_TAB || w == 'C')) {
                format = (format + 1) % 4;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (msg == WM_KEYDOWN && w == VK_SPACE) {
                reference = pixels[60];
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (msg == WM_CLOSE || (!mouse && msg == WM_CAPTURECHANGED) || pickResult == PickResult::Cancelled ||
                (!keyboard && msg == WM_ACTIVATE && LOWORD(w) == WA_INACTIVE)) {
                if (msg == WM_ACTIVATE)
                    previous = nullptr;
                if (msg == WM_CLOSE) {
                    if (keepWarmOnClose) {
                        endPick();
                        return 0;
                    }
                    OnDismiss();
                    return 0;
                }
                endPick();
                cancelled();
                return 0;
            }
        }
        return Hud::message(msg, w, l);
    }
    void primeHiddenFrame() {
        if (!hwnd || IsWindowVisible(hwnd))
            return;
        const auto dpi = static_cast<int>(GetDpiForWindow(hwnd));
        pixels.fill(0);
        (void)paintWarmup(static_cast<UINT>(MulDiv(284, dpi, 96)), static_cast<UINT>(MulDiv(348, dpi, 96)));
    }
    Status run(View s) override {
        // Shell-backed startup: no input hooks, polling, sampling or expiry timer.
        // Host Idle/Pressure, dismissal and shutdown own teardown of this cache.
        if (s == "warm_shell") {
            if (active || entering) return Status::Busy;
            cancelExpiry();
            try {
                if (preparePicker()) {
                    primeHiddenFrame();
                    return ok;
                }
            } catch (...) {}
            OnDismiss();
            return fail;
        }
        if (s == "warmup") {
            if (active)
                return ok;
            cancelExpiry();
            try {
                if (preparePicker()) {
                    scheduleExpiry();
                    return ok;
                }
            } catch (...) {}
            OnDismiss();
            return fail;
        }
        if (s.starts_with("theme "))
            return update(s);
        if (s == "pick_now" || s.starts_with("pick_at ")) {
            if (entering)
                return Status::Busy;
            POINT point{};
            if (s == "pick_now") {
                if (!GetCursorPos(&point))
                    return failure();
            } else {
                s.remove_prefix(8);
                const auto space = s.find(' ');
                if (space == View::npos || !parse(s.substr(0, space), point.x) ||
                    !parse(s.substr(space + 1), point.y) || !MonitorFromPoint(point, MONITOR_DEFAULTTONULL))
                    return invalid;
            }
            if (!active) {
                format = 0;
                reference = 0xffffff;
            }
            if (patch.init() && (hwnd || create(WS_EX_TOOLWINDOW | WS_EX_TOPMOST)) &&
                commit(WM_LBUTTONDOWN, 0, point) == PickResult::Copied)
                return ok;
            OnDismiss();
            return failure();
        }
        if (s.empty() || s == "pick")
            s = "hex";
        constexpr View names[]{"hex", "rgb", "oklch", "hsl"};
        const auto pos = std::ranges::find(names, s);
        if (pos == std::end(names))
            return invalid;
        if (entering)
            return Status::Busy;
        if (active) {
            endPick();
            cancelled();
            return ok;
        }
        entering = true;
        struct EnterGuard {
            bool &flag;
            ~EnterGuard() { flag = false; }
        } guard{entering};
        cancelExpiry();
        if (std::exchange(pendingRewarm, false))
            rewarmFresh();
        format = pos - names;
        reference = 0xffffff;
        previous = GetForegroundWindow();
        try {
            active = preparePicker() && excluded(hwnd);
            if (active && firstPatch(true))
                return activate(false);
        } catch (...) {}
        OnDismiss();
        return failure();
    }
    Status activate(bool allowDefer = true) {
        // ShowWindow can synchronously deliver a dismissal.
        if (!active)
            return fail;
        const auto tid = GetCurrentThreadId();
        const auto other = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
        if (!SetForegroundWindow(hwnd) && other && other != tid && AttachThreadInput(tid, other, TRUE)) {
            SetForegroundWindow(hwnd);
            AttachThreadInput(tid, other, FALSE);
        }
        if (active && GetForegroundWindow() == hwnd) {
            SetFocus(hwnd);
            SetCapture(hwnd);
        }
        const bool directInput = active && GetCapture() == hwnd && GetFocus() == hwnd;
        if (!directInput)
            installHooks();
        if (!active || (!mouse && GetCapture() != hwnd) || (!keyboard && GetFocus() != hwnd)) {
            OnDismiss();
            return failure();
        }
        if (allowDefer && directInput && evidence.isPending()) {
            postActivateQpc = qpcNow();
            if (PostMessageW(hwnd, postActivate, 0, 0))
                return ok;
            postActivateQpc = 0;
        }
        return finishActivate();
    }
    Status finishActivate() {
        if (!active)
            return fail;
        keepWarmOnClose = evidence.isPending();
        evidence.publish(hwnd, last, renderedSurface(), [this](UINT width, UINT height, LARGE_INTEGER *stamp) {
            return paint(width, height, stamp, true);
        });
        if (active && !mouse && !keyboard)
            installHooks();
        if (!active || (!mouse && GetCapture() != hwnd) || (!keyboard && GetFocus() != hwnd)) {
            OnDismiss();
            return failure();
        }
        if (waiter.retiring())
            return ok;
        opening = MonitorFromPoint(last, MONITOR_DEFAULTTONEAREST);
        if (!awaitFrame())
            fallback();
        return active ? ok : fail;
    }
};
} // namespace
std::unique_ptr<IToolModule> picker() { return std::make_unique<Picker>(); }
bool sampleScreen(POINT point, Grid &grid) { return Picker::sample(point, grid); }
} // namespace coop::dev_inspector
