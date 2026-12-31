// Purpose: Exercise BGRA lifetime with synthetic data and a hidden replay window
// Entry: main
// Layer: L4 capture_snip tests
// Thread: UI and synthetic capture worker
// Ownership: Synthetic frames in a portable sandbox
// License: GPL-3.0
#include "../src/Overlay.h"
#include "../src/Backend.h"
#include <atomic>
#include <semaphore>
#include <thread>
#include <wrl/wrappers/corewrappers.h>
#include <cstdio>
#include <filesystem>

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)
namespace {
using namespace coop::capture_snip;
using namespace std::chrono_literals;
std::binary_semaphore entered{0}, unblock{0};
std::atomic<int> calls{};
Image blocked(RECT, const FrameBudget &, DeviceCache &) {
    ++calls;
    entered.release();
    if (!unblock.try_acquire_for(2s))
        return {};
    return Image(1, 1);
}
Image fresh(RECT bounds, const FrameBudget &, DeviceCache &) {
    ++calls;
    return Image(width(bounds), 1);
}
int cancellation() {
    Overlay overlay;
    CHECK(overlay.open({}, Image(16, 16)) == coop::Status::Ok);
    overlay.capture.start(overlay.wnd, {}, blocked);
    CHECK(entered.try_acquire_for(2s));
    const auto start = FrameBudget::Clock::now();
    SendMessageW(overlay.wnd, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(!overlay.wnd && !overlay.screen.data.capacity());
    const auto elapsed = FrameBudget::Clock::now() - start;
    for (int i = 0; i < 64; ++i) {
        overlay.capture.start(nullptr, {0, 0, 2, 1}, fresh);
        overlay.close();
    }
    overlay.capture.start(nullptr, {0, 0, 3, 1}, fresh);
    unblock.release();
    auto result = overlay.capture.take();
    while (!result && FrameBudget::Clock::now() - start < 3s) {
        Sleep(1);
        result = overlay.capture.take();
    }
    std::printf("Esc %.3f ms, captures executed %d/66\n",
                std::chrono::duration<double, std::milli>(elapsed).count(), calls.load());
    CHECK(elapsed < 250ms);
    CHECK(calls == 2 && result && result->w == 3 && !overlay.capture.take());
    CHECK(overlay.open({}, Image(16, 16)) == coop::Status::Ok);
    overlay.capture.start(overlay.wnd, {}, blocked);
    CHECK(entered.try_acquire_for(2s));
    CHECK(DestroyWindow(overlay.wnd));
    CHECK(!overlay.wnd && !overlay.screen.data.capacity());
    unblock.release();
    // Wait for the GPU worker to finish the old job without starting another
    // capture (start() would itself cancel and mask a missing teardown).
    overlay.capture.warmup([](DeviceCache &, const FrameBudget &) { entered.release(); }, 2s);
    CHECK(entered.try_acquire_for(2s));
    CHECK(!overlay.capture.take());
    return 0;
}
Image failed(RECT, const FrameBudget &, DeviceCache &) { return {}; }
Image synthetic(RECT bounds, const FrameBudget &, DeviceCache &) {
    Image out(width(bounds), height(bounds));
    std::fill(out.data.begin(), out.data.end(), 0xffdc7514);
    return out;
}
int backup() {
    CaptureQueue queue;
    auto wait = [&]() -> std::optional<Image> {
        auto deadline = FrameBudget::Clock::now() + 1s;
        do {
            if (auto frame = queue.take()) return frame;
            Sleep(1);
        } while (FrameBudget::Clock::now() < deadline);
        return {};
    };
    const RECT bounds{-2, -1, 3, 2};
    const auto start = FrameBudget::Clock::now();
    queue.start(nullptr, bounds, blocked, synthetic, CaptureTrace::begin());
    CHECK(entered.try_acquire_for(1s));
    auto frame = wait();
    const auto elapsed = FrameBudget::Clock::now() - start;
    CHECK(frame && frame->w == 5 && frame->h == 3 && frame->data.back() == 0xffdc7514);
    CHECK(elapsed >= 60ms && elapsed < 1s);
    // Same GPU call is still stuck during a second request.
    queue.start(nullptr, {0, 0, 8, 1}, blocked, synthetic, CaptureTrace::begin());
    auto second = wait();
    CHECK(second && second->w == 8);
    unblock.release();
    queue.start(nullptr, bounds, failed, failed, CaptureTrace::begin());
    auto empty = wait();
    CHECK(empty && !empty->w && !queue.take());
    queue.start(nullptr, bounds, failed, synthetic, CaptureTrace::begin());
    auto recovered = wait();
    CHECK(recovered && recovered->w == 5);
    std::printf("Blocked primary, backup %.1f ms, next request and double failure passed\n",
                std::chrono::duration<double, std::milli>(elapsed).count());
    return 0;
}
// A device-only warmup has no staging texture. Observe actual destruction
// without polling the cache, submitting a frame, or closing the queue.
std::binary_semaphore prepared{0}, resumeWarmup{0}, released{0};
void WINAPI onRelease(void *context) { static_cast<std::binary_semaphore *>(context)->release(); }
void warmWarp(DeviceCache &cache, const FrameBudget &) {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) return;
    auto *device = cache.get(warp.Get(), {});
    ComPtr<ID3DDestructionNotifier> notifier;
    UINT cookie{};
    if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(&notifier))) ||
        FAILED(notifier->RegisterDestructionCallback(onRelease, &released, &cookie))) return;
    prepared.release();
    (void)resumeWarmup.try_acquire_for(3s);
}
Image requireWarm(RECT, const FrameBudget &, DeviceCache &cache) {
    return cache.empty() ? Image{} : Image(1, 1);
}
int warmLifetime() {
    auto takeFrame = [](CaptureQueue &q) -> std::optional<Image> {
        const auto end = FrameBudget::Clock::now() + 2s;
        auto result = q.take();
        while (!result && FrameBudget::Clock::now() < end) {
            Sleep(1);
            result = q.take();
        }
        return result;
    };
    {
        CaptureQueue queue;
        queue.warmup(warmWarp, 300ms);
        CHECK(prepared.try_acquire_for(2s));
        queue.warmup(warmWarp, 30s); // Duplicate requests cannot extend the deadline.
        resumeWarmup.release();
        // Warmup expiry runs soft trim: device stays warm until hard trim.
        CHECK(!released.try_acquire_for(450ms));
        queue.start(nullptr, {}, requireWarm);
        auto reused = takeFrame(queue);
        CHECK(reused && reused->w == 1);
        queue.trim(TrimMode::Hard);
        CHECK(released.try_acquire_for(2s));
        CHECK(!queue.take());
    }
    {
        auto session = std::make_shared<Overlay>();
        coop::CommandBus bus;
        CHECK(registerSession(bus, session) == coop::Status::Ok);
        session->capture.warmup(warmWarp, 30s);
        CHECK(prepared.try_acquire_for(2s));
        CHECK(bus.Dispatch(coop::TrimMemory{coop::TrimLevel::Idle}) == coop::Status::Ok);
        resumeWarmup.release(); // Simulate a driver returning after Idle cancelled setup.
        CHECK(!released.try_acquire_for(200ms));
        session->capture.start(nullptr, {}, requireWarm);
        auto warm = takeFrame(session->capture);
        CHECK(warm && warm->w == 1);
        CHECK(bus.Dispatch(coop::TrimMemory{coop::TrimLevel::Pressure}) == coop::Status::Ok);
        CHECK(released.try_acquire_for(2s));
        CHECK(!session->capture.take());
    }
    {
        CaptureQueue queue;
        queue.warmup(warmWarp, 30s);
        CHECK(prepared.try_acquire_for(2s));
        queue.start(nullptr, {}, requireWarm);
        queue.trim(TrimMode::Soft, true);
        resumeWarmup.release();
        auto result = takeFrame(queue);
        CHECK(result && result->w == 1);
        // Completed requests clear warmUntil. Soft trim preserves the warm device;
        // Hard trim drops it.
        queue.trim(TrimMode::Soft, true);
        CHECK(!released.try_acquire_for(150ms));
        queue.start(nullptr, {}, requireWarm);
        auto stillWarm = takeFrame(queue);
        CHECK(stillWarm && stillWarm->w == 1);
        queue.trim(TrimMode::Hard, true);
        CHECK(released.try_acquire_for(2s));
    }
    std::puts("WARP warmup soft-trim reuse, Pressure hard release and first request reuse passed");
    return 0;
}
// A synthetic WARP texture stands in for a direct lease; never open an output
// duplication, capture a desktop, move the pointer, or copy to the clipboard.
int lazyPixels() {
    FreezeRenderer renderer;
    Overlay overlay;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    CHECK(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    CHECK(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    CHECK(SUCCEEDED(createDevice(warp.Get(), device, context)));
    const Pixel bytes[]{0xff102030, 0xff000000, 0xffefefef, 0xff010203, 0xffa1b2c3, 0xff8090a0};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 3;
    desc.Height = 2;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_DEFAULT;
    const D3D11_SUBRESOURCE_DATA initial{bytes, 3u * sizeof(Pixel), 0};
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, &initial, &renderer.texture)));
    overlay.screen = Image::extent(3, 2);
    overlay.unreadFrame = std::make_shared<FrozenFrame>(renderer);
    overlay.hud.frozen = overlay.unreadFrame;
    Pixel c{};
    CHECK(!overlay.sampleColor({-1, 0}, c) && !overlay.screen.hasPixels());
    CHECK(overlay.sampleColor({2, 1}, c) && c == bytes[5] && !overlay.screen.hasPixels());
    CHECK(overlay.sampleColor({0, 0}, c) && c == bytes[0] && !overlay.screen.hasPixels());
    overlay.hud.reset(); // Simulate target loss before first crop.
    CHECK(overlay.unreadFrame && !renderer.returned.try_acquire());
    overlay.selection = {1, 0, 3, 2};
    CHECK(overlay.cropSelection() && !overlay.unreadFrame);
    CHECK(renderer.returned.try_acquire());
    CHECK(overlay.crop.w == 2 && overlay.crop.h == 2 &&
          overlay.crop.data == std::vector<Pixel>({bytes[1], bytes[2], bytes[4], bytes[5]}));
    const auto *storage = overlay.screen.data.data();
    CHECK(overlay.ensureScreenPixels() && storage == overlay.screen.data.data());
    overlay.close();
    overlay.screen = Image::extent(3, 2);
    overlay.unreadFrame = std::make_shared<FrozenFrame>(renderer);
    overlay.close(); // Escape/cancellation returns an unread lease without CPU allocation.
    CHECK(renderer.returned.try_acquire() && !overlay.screen.hasPixels() && !overlay.unreadFrame);
    Image pattern(128, 85);
    for (int y = 0; y < pattern.h; ++y)
        for (int x = 0; x < pattern.w; ++x) pattern.row(y)[x] = 0xff000000u | UINT(63 * x + 1109 * y);
    desc.Width = UINT(pattern.w);
    desc.Height = UINT(pattern.h);
    const D3D11_SUBRESOURCE_DATA varied{pattern.data.data(), UINT(pattern.w * sizeof(Pixel)), 0};
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, &varied, renderer.texture.ReleaseAndGetAddressOf())));
    auto frame = std::make_shared<FrozenFrame>(renderer);
    auto extent = Image::extent(pattern.w, pattern.h);
    const RECT selection{22, 11, 65, 47};
    for (const RECT hint : {RECT{32, 20, 65, 37}, RECT{-5, -3, 40, 25}, RECT{113, 70, 161, 97},
                            RECT{-58, -32, -37, -17}})
        for (float scale : {0.75f, 1.f, 1.5f}) {
            const auto region = frozenBlurPatch(*frame, extent, selection, hint, scale);
            const auto full = blurPatch(pattern, selection, nullptr, hint, scale);
            CHECK(region.hasPixels() && region.w == full.w && region.h == full.h && region.data == full.data);
        }
    CHECK(!extent.hasPixels());
    return 0;
}
int reuse() {
    ComPtr<IDXGIFactory4> factory;
    CHECK(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    ComPtr<IDXGIAdapter> warp;
    CHECK(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
    DeviceCache devices;
    const auto trace = CaptureTrace::begin();
    auto *dev = devices.get(warp.Get(), trace);
    CHECK(dev);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 32;
    desc.Height = 16;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    for (unsigned i = 0; i < 32; ++i) {
        CHECK(devices.get(warp.Get(), trace) == dev);
        Image src(32, 16), dst(16, 32);
        for (unsigned j = 0; j < src.data.size(); ++j) src.data[j] = 0xff123400u + j + i;
        D3D11_SUBRESOURCE_DATA init{src.data.data(), 128, 0};
        ComPtr<ID3D11Texture2D> texture;
        CHECK(SUCCEEDED(dev->CreateTexture2D(&desc, &init, &texture)));
        FrameBudget budget{};
        budget.trace = trace;
        CHECK(readTexture(texture.Get(), dst, dst.bounds(), DXGI_MODE_ROTATION_ROTATE90, 0, &devices.staging, budget));
        CHECK(dst.row(0)[15] == src.data.front() && dst.row(31)[0] == src.data.back());
        auto staging = devices.staging.acquire(dev, desc);
        devices.staging.scrub();
        CHECK(devices.staging.count() == 1 && staging.Get() == devices.staging.acquire(dev, desc).Get());
        ComPtr<ID3D11DeviceContext> ctx;
        dev->GetImmediateContext(&ctx);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        CHECK(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        for (UINT row = 0; row < desc.Height; ++row) {
            auto *line = reinterpret_cast<Pixel *>(static_cast<BYTE *>(mapped.pData) + row * mapped.RowPitch);
            CHECK(std::all_of(line, line + desc.Width, [](Pixel px) { return !px; }));
        }
        ctx->Unmap(staging.Get(), 0);
    }
    devices.clear(trace);
    CHECK(devices.empty());
    std::puts("32 changing WARP frames, rotation, device reuse, staging scrub and release passed");
    return 0;
}
int waits() {
    std::stop_source source;
    FrameBudget budget{source.get_token()};
    auto now = budget.deadline - 192ms;
    for (int i = 0; i < 8; ++i) {
        const auto dxgi = budget.remaining(12, now);
        now += std::chrono::milliseconds(dxgi);
        const auto wgc = budget.remaining(180, now);
        now += std::chrono::milliseconds(wgc);
        CHECK(i == 0 ? dxgi == 12 && wgc == 180 : !dxgi && !wgc);
    }
    CHECK(now == budget.deadline && !budget.remaining(12, now + 1ms));
    CHECK(budget.remaining(180, now - 7500us) == 7);
    source.request_stop();
    CHECK(!budget.remaining(180, now - 100ms));
    std::puts("8 simulated outputs share 192 ms, cancelled wait 0 ms");
    Microsoft::WRL::Wrappers::Event event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    CHECK(event.IsValid());
    const auto start = FrameBudget::Clock::now();
    FrameBudget real{};
    for (int i = 0; i < 8; ++i) {
        CHECK(!real.wait(event.Get(), 12));
        CHECK(!real.wait(event.Get(), 180));
    }
    const auto elapsed = FrameBudget::Clock::now() - start;
    std::printf("16 unsignalled event waits %.1f ms\n",
                std::chrono::duration<double, std::milli>(elapsed).count());
    CHECK(elapsed >= 170ms && elapsed < 600ms);
    std::stop_source cancel;
    FrameBudget slow{cancel.get_token(), FrameBudget::Clock::now() + 2s};
    std::jthread trigger([&] {
        Sleep(20);
        cancel.request_stop();
    });
    CHECK(!slow.wait(event.Get(), 2000));
    CHECK(cancel.stop_requested() && FrameBudget::Clock::now() + 1s < slow.deadline);
    return 0;
}
int warmWindowLifecycle() {
    Image extent = Image::extent(64, 64);
    CHECK(!hasNonBlackSamples8x8(extent, extent.bounds()));
    Image black(64, 64);
    std::fill(black.data.begin(), black.data.end(), 0xff000000u);
    CHECK(!hasNonBlackSamples8x8(black, black.bounds()));
    CHECK(!hasNonBlackSamples8x8(black, {}));
    black.row(4)[4] = 0xff010203u;
    CHECK(hasNonBlackSamples8x8(black, black.bounds()));

    auto session = std::make_shared<Overlay>();
    coop::CommandBus bus;
    CHECK(registerSession(bus, session) == coop::Status::Ok);
    CHECK(bus.Dispatch(coop::Summon{coop::ToolId::Snip, "warmup"}) == coop::Status::Ok);
    CHECK(!session->wnd && session->warmWnd && IsWindow(session->warmWnd) && !IsWindowVisible(session->warmWnd));
    CHECK(!session->screen.hasPixels() && !session->crop.hasPixels() && !session->preview.hasPixels());
    // Stale expiry generation must not tear down a live warmup window.
    SendMessageW(session->warmWnd, warmExpireMessage, session->warmGen + 1, 0);
    CHECK(session->warmWnd && IsWindow(session->warmWnd));
    const HWND first = session->warmWnd;
    SendMessageW(first, warmExpireMessage, session->warmGen, 0);
    CHECK(!session->warmWnd && !IsWindow(first) && !session->warmChain && !session->warmDevice);
    // Idle, display change, and suspend must immediately release the hidden window.
    CHECK(bus.Dispatch(coop::Summon{coop::ToolId::Snip, "warmup"}) == coop::Status::Ok);
    const HWND second = session->warmWnd;
    CHECK(second && IsWindow(second));
    CHECK(bus.Dispatch(coop::TrimMemory{coop::TrimLevel::Idle}) == coop::Status::Ok);
    CHECK(!session->warmWnd && !IsWindow(second) && !session->warmChain);
    CHECK(bus.Dispatch(coop::Summon{coop::ToolId::Snip, "warmup"}) == coop::Status::Ok);
    const HWND third = session->warmWnd;
    CHECK(third && IsWindow(third));
    SendMessageW(third, WM_DISPLAYCHANGE, 32, 0);
    CHECK(!session->warmWnd && !IsWindow(third) && !session->warmChain);
    CHECK(bus.Dispatch(coop::Summon{coop::ToolId::Snip, "warmup"}) == coop::Status::Ok);
    const HWND fourth = session->warmWnd;
    CHECK(fourth && IsWindow(fourth));
    CHECK(bus.Dispatch(coop::PowerStateChange{coop::PowerState::Suspend}) == coop::Status::Ok);
    CHECK(!session->warmWnd && !IsWindow(fourth) && !session->warmChain);

    // Verify FrozenFrame::attachDesktopSurface adopts a matching prewarmed swapchain on WARP.
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    CHECK(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    CHECK(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    CHECK(SUCCEEDED(createDevice(warp.Get(), device, context)));
    FreezeRenderer renderer;
    CHECK(renderer.prepare(device.Get()));
    D3D11_TEXTURE2D_DESC td{};
    td.Width = 32; td.Height = 16; td.ArraySize = td.MipLevels = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    CHECK(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &renderer.texture)));
    HWND probeWnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, -2000, -2000, 32, 16,
                                    nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(probeWnd != nullptr);
    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = 32; scDesc.Height = 16; scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1; scDesc.BufferCount = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; scDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    ComPtr<IDXGISwapChain1> prewarmed;
    CHECK(SUCCEEDED(factory->CreateSwapChainForHwnd(device.Get(), probeWnd, &scDesc, nullptr, nullptr, &prewarmed)));
    auto *rawPtr = prewarmed.Get();
    {
        FrozenFrame frame(renderer);
        CHECK(SUCCEEDED(factory.As(&frame.presentationFactory)));
        ComPtr<ID2D1Bitmap> bg;
        CHECK(SUCCEEDED(frame.attachDesktopSurface(probeWnd, bg, prewarmed, device.Get())));
        CHECK(!prewarmed && frame.chain.Get() == rawPtr && bg);
    }
    CHECK(renderer.returned.try_acquire());
    DestroyWindow(probeWnd);
    std::puts("Warm hidden window lifecycle, 8x8 non-black check and swapchain adoption passed");
    return 0;
}
}
int main() {
    using namespace coop::capture_snip;
    CHECK(std::filesystem::is_regular_file("portable.flag"));
    CHECK(!waits());
    CHECK(!cancellation());
    CHECK(!backup());
    {
        Overlay expired;
        expired.showDeadline = FrameBudget::Clock::now() - 1ms;
        expired.capture.start(nullptr, {}, blocked);
        CHECK(entered.try_acquire_for(1s));
        expired.message(WM_APP + 72, 0, 0);
        unblock.release();
        CHECK(expired.showDeadline == FrameBudget::Clock::time_point{} && !expired.screen.w);
    }
    CHECK(!lazyPixels());
    CHECK(!reuse());
    if (int failure = warmLifetime()) {
        std::printf("warmLifetime failed at line %d\n", failure);
        return 1;
    }
    if (int failure = warmWindowLifecycle()) {
        std::printf("warmWindowLifecycle failed at line %d\n", failure);
        return 1;
    }
    Overlay overlay;
    for (int i = 0; i < 3; ++i) {
        overlay.screen = Image(1920, 1080);
        overlay.screen.row(190)[40] = 0xff1376a4;
        overlay.windows.push_back(overlay.screen.bounds());
        overlay.selection = overlay.screen.bounds();
        overlay.crop = overlay.screen.crop(overlay.selection);
        overlay.refresh();
        CHECK(!overlay.wnd && !overlay.graphics && overlay.preview.data == overlay.screen.data);
        const auto allocated = [&] {
            return (overlay.screen.data.capacity() + overlay.preview.data.capacity() +
                    overlay.crop.data.capacity()) * sizeof(Pixel);
        };
        const auto bytes = allocated();
        CHECK(bytes >= 3 * 1920 * 1080 * sizeof(Pixel));
        overlay.dragging = true;
        overlay.pending.emplace();
        overlay.close();
        overlay.close();
        CHECK(!allocated() && !overlay.windows.capacity() && !overlay.dragging && !overlay.pending);
        std::printf("BGRA capacity %zu -> %zu bytes\n", bytes, allocated());
    }
    return 0;
}
