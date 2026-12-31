// Purpose: Per-output D3D11 readback and HDR conversion
// Entry: captureDesktop
// Layer: L4 capture_snip
// Thread: capture worker
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include "Image.h"
#include "CaptureTrace.h"
#include <d3d11.h>
#include <list>
#include <memory>
#include <d2d1_1.h>
#include <semaphore>
#include <chrono>
#include <stop_token>
#include <dxgi1_6.h>
#include <wrl/client.h>
namespace coop::capture_snip {
using Microsoft::WRL::ComPtr;
constexpr DWORD acquireLimit(bool single_sdr) noexcept { return single_sdr ? 12u : 48u; }
bool inputDesktopActive() noexcept;
bool queryOutputHdrState(IDXGIOutput *, float &) noexcept;
HRESULT createDevice(IDXGIAdapter *, ComPtr<ID3D11Device> &, ComPtr<ID3D11DeviceContext> &);
bool detectHdrHighlightsInFp16Surface(const uint8_t *, int, int, int, float) noexcept;
void toneMapScRgbFp16RowToBgra8(const uint16_t *, uint8_t *, int, float, bool) noexcept;
struct DeviceRelease {
    ComPtr<ID3D11Device> device;
    ~DeviceRelease() noexcept;
};
class ReadbackPool {
    std::list<ComPtr<ID3D11Texture2D>> items;
    size_t bytes{};
public:
    ComPtr<ID3D11Texture2D> acquire(ID3D11Device *, const D3D11_TEXTURE2D_DESC &);
    void shrinkTo(size_t maxItems) noexcept;
    void scrub() noexcept;
    size_t count() const noexcept { return items.size(); }
};
struct DisplayDevice {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    DXGI_OUTPUT_DESC desc{};
};
struct FrameBudget;
// The worker owns the D3D immediate context. A published lease borrows it
// exclusively through the selection phase, until a crop or cancellation.
struct FreezeRenderer {
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDXGIOutputDuplication> stream;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11Texture2D> sampleTexel;
    ReadbackPool uiStaging;
    std::binary_semaphore returned{0};
    bool presenterPrimed{};
    bool prepare(ID3D11Device *);
    void release(CaptureTrace);
};
struct WarmPresentation {
    ComPtr<ID3D11Device> device;
    ComPtr<IDXGIFactory2> factory;
    RECT bounds{};
};
struct FrozenFrame {
    FreezeRenderer &renderer;
    explicit FrozenFrame(FreezeRenderer &owner) : renderer(owner) {}
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<IDXGIFactory2> presentationFactory; // Same enumeration that supplied the duplicate.
    ~FrozenFrame() noexcept;
    POINT probe{-1, -1};
    Pixel probePixel{};
    bool readTexel(POINT, const Image &, CaptureTrace);
    bool readRegion(RECT, Image &);
    bool readPixels(Image &image, CaptureTrace trace);
    HRESULT attachDesktopSurface(HWND, ComPtr<ID2D1Bitmap> &background,
                                 ComPtr<IDXGISwapChain1> &prewarmedChain,
                                 ID3D11Device *prewarmedDevice = nullptr);
};
// Accessed only by the serial GPU worker. Never retain frames between requests.
class DeviceCache {
    struct Entry {
        LUID luid{};
        DeviceRelease owned;
    };
    std::list<Entry> devices;
    ComPtr<IDXGIFactory1> factory;
    std::vector<DisplayDevice> displays;
public:
    FreezeRenderer renderer;
    void discardFrameBuffers() noexcept;
    ReadbackPool staging;
    const std::vector<DisplayDevice> &outputs(std::stop_token, CaptureTrace);
    void warmup(const FrameBudget &);
    ID3D11Device *get(IDXGIAdapter *, CaptureTrace);
    void softTrim(CaptureTrace);
    void clear(CaptureTrace);
    WarmPresentation warmPresentation() const noexcept;
    IDXGIFactory1 *outputFactory() const noexcept { return factory.Get(); }
    bool empty() const noexcept { return devices.empty(); }
};
// One desktop shares the former single-output DXGI + WGC wait allowance.
// Synchronous driver calls (device creation, BitBlt, teardown) have no timeout.
struct FrameBudget {
    using Clock = std::chrono::steady_clock;
    std::stop_token stop;
    Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(192);
    CaptureTrace trace{};
    // Optional timing of the last output. No identifiers, pixels or coordinates.
    struct GdiTiming {
        Clock::time_point fallback{}, blit{}, flushed{};
    };
    GdiTiming *timing{};
    std::shared_ptr<FrozenFrame> *direct{};
    bool concurrentGdi{};
    // After Present the copy is fenced behind the compositor and no longer
    // races GDI. Wait for this texture, never recapture the visible overlay.
    bool presented{};
    DWORD remaining(DWORD cap, Clock::time_point now = Clock::now()) const noexcept {
        if (stop.stop_requested() || now >= deadline)
            return 0;
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        return static_cast<DWORD>(std::min<int64_t>(cap, ms));
    }
    // The caller owns a private event until the stop callback has unregistered.
    bool wait(HANDLE event, DWORD cap) const noexcept {
        std::stop_callback wake(stop, [event] { SetEvent(event); });
        return WaitForSingleObject(event, remaining(cap)) == WAIT_OBJECT_0 && !stop.stop_requested();
    }
};
bool readTexture(ID3D11Texture2D *, Image &, RECT, DXGI_MODE_ROTATION, float, ReadbackPool * = nullptr,
                 const FrameBudget & = {});
bool hasNonBlackSamples8x8(const Image &, RECT) noexcept;
bool singleSdrDesktop() noexcept;
Image captureDesktop(RECT, const FrameBudget &, DeviceCache &);
Image captureGdi(RECT, const FrameBudget &, DeviceCache &);
} // namespace coop::capture_snip
