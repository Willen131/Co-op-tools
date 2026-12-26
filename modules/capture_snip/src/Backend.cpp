// Purpose: Multi-adapter desktop duplication and per-monitor fallback
// Entry: captureDesktop
// Layer: L4 capture_snip
// Thread: capture worker
// Ownership: session-local resources
// License: GPL-3.0
#include "Backend.h"
#include <dwrite.h>

namespace coop::capture_snip {
bool FreezeRenderer::prepare(ID3D11Device *device) {
    if (!device) return false;
    if (context && brush) return true;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<ID2D1Device> d2d;
    D2D1_CREATION_PROPERTIES options{D2D1_THREADING_MODE_MULTI_THREADED,
                                     D2D1_DEBUG_LEVEL_NONE, D2D1_DEVICE_CONTEXT_OPTIONS_NONE};
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) ||
        FAILED(D2D1CreateDevice(dxgi.Get(), &options, &d2d)) ||
        FAILED(d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, context.ReleaseAndGetAddressOf())))
        return false;
    return SUCCEEDED(context->CreateSolidColorBrush(D2D1::ColorF(0x111111, .46f), brush.ReleaseAndGetAddressOf()));
}
void FreezeRenderer::release(CaptureTrace trace) {
    if (!stream) return;
    returned.acquire();
    uiStaging.scrub();
    texture.Reset();
    CaptureSpan releaseTime(trace, "dxgi.releaseFrame");
    releaseTime.hr = stream->ReleaseFrame();
    stream.Reset();
}
FrozenFrame::~FrozenFrame() noexcept {
    if (chain) {
        renderer.context->SetTarget(nullptr);
        (void)renderer.context->Flush();
        ComPtr<ID3D11Device> dev;
        if (FAILED(chain->GetDevice(IID_PPV_ARGS(&dev))) && renderer.texture)
            renderer.texture->GetDevice(&dev);
        ComPtr<ID3D11DeviceContext> d3dCtx;
        if (dev) dev->GetImmediateContext(&d3dCtx);
        if (d3dCtx) {
            d3dCtx->ClearState();
            d3dCtx->Flush();
        }
    }
    chain.Reset();
    renderer.returned.release();
}
bool FrozenFrame::readPixels(Image &image, CaptureTrace trace) {
    FrameBudget budget{};
    budget.trace = trace;
    budget.presented = true;
    return readTexture(renderer.texture.Get(), image, image.bounds(),
                       DXGI_MODE_ROTATION_IDENTITY, 0, &renderer.uiStaging, budget);
}

HRESULT FrozenFrame::attachDesktopSurface(HWND window, ComPtr<ID2D1Bitmap> &background) {
    // Keep the duplicated desktop bound through all pointer and lens paints.
    auto *dc = renderer.context.Get();
    ComPtr<ID3D11Device> device;
    renderer.texture->GetDevice(&device);
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGISurface> source, buffer;
    if (FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))) || FAILED(renderer.texture.As(&source)))
        return E_NOINTERFACE;
    D3D11_TEXTURE2D_DESC src{};
    renderer.texture->GetDesc(&src);
    const auto format = D2D1::PixelFormat(src.Format, D2D1_ALPHA_MODE_IGNORE);
    const auto input = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, format);
    ComPtr<ID2D1Bitmap1> bitmap, target;
    HRESULT hr = dc->CreateBitmapFromDxgiSurface(source.Get(), &input, &bitmap);
    if (FAILED(hr)) return hr;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = src.Width;
    desc.Height = src.Height;
    desc.Format = src.Format;
    desc.SampleDesc.Count = 1;
    desc.BufferCount = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    hr = factory->CreateSwapChainForHwnd(device.Get(), window, &desc, nullptr, nullptr, &chain);
    if (FAILED(hr)) return hr;
    hr = chain->GetBuffer(0, IID_PPV_ARGS(&buffer));
    if (FAILED(hr)) return hr;
    const auto output = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format);
    hr = dc->CreateBitmapFromDxgiSurface(buffer.Get(), &output, &target);
    if (FAILED(hr)) return hr;
    dc->SetTarget(target.Get());
    dc->SetDpi(96, 96);
    background = std::move(bitmap);
    return S_OK;
}
DeviceRelease::~DeviceRelease() noexcept {
    if (!device)
        return;
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    if (context) {
        context->ClearState();
        context->Flush();
        context.Reset();
    }
    ComPtr<IDXGIDevice3> dxgi;
    if (SUCCEEDED(device.As(&dxgi)))
        dxgi->Trim();
}
void DeviceCache::softTrim(CaptureTrace trace) {
    blank = {};
    staging.shrinkTo(1);
    staging.scrub();
    renderer.uiStaging.shrinkTo(1);
    renderer.uiStaging.scrub();
    if (devices.empty()) return;
    CaptureSpan trim(trace, "device.softTrim");
    for (auto &entry : devices) {
        if (!entry.owned.device) continue;
        ComPtr<ID3D11DeviceContext> ctx;
        entry.owned.device->GetImmediateContext(&ctx);
        if (ctx) { ctx->ClearState(); ctx->Flush(); }
        ComPtr<IDXGIDevice3> dxgi;
        if (SUCCEEDED(entry.owned.device.As(&dxgi))) dxgi->Trim();
    }
}
void DeviceCache::clear(CaptureTrace trace) {
    blank = {};
    renderer.uiStaging = {};
    renderer.sampleTexel.Reset();
    renderer.brush.Reset();
    renderer.context.Reset();
    staging = {};
    displays.clear();
    factory.Reset();
    if (devices.empty()) return;
    CaptureSpan release(trace, "device.release");
    devices.clear();
}
ID3D11Device *DeviceCache::get(IDXGIAdapter *adapter, CaptureTrace trace) {
    if (!adapter) {
        trace.log("adapter.null", E_INVALIDARG);
        return nullptr;
    }
    DXGI_ADAPTER_DESC desc{};
    const auto hr = adapter->GetDesc(&desc);
    if (FAILED(hr)) {
        trace.log("adapter.desc", hr);
        return nullptr;
    }
    const auto key = desc.AdapterLuid;
    for (auto it = devices.begin(); it != devices.end(); ++it) {
        if (it->luid.LowPart != key.LowPart || it->luid.HighPart != key.HighPart)
            continue;
        auto *dev = it->owned.device.Get();
        const auto reason = dev->GetDeviceRemovedReason();
        trace.log("device.reuse", reason);
        if (SUCCEEDED(reason)) return dev;
        CaptureSpan release(trace, "device.release");
        staging = {};
        renderer.uiStaging = {};
        renderer.sampleTexel.Reset();
        renderer.brush.Reset();
        renderer.context.Reset();
        devices.erase(it);
        break;
    }
    auto &entry = devices.emplace_back();
    entry.luid = key;
    auto &device = entry.owned.device;
    ComPtr<ID3D11DeviceContext> context;
    CaptureSpan create(trace, "dxgi.device");
    create.hr = createDevice(adapter, device, context);
    if (FAILED(create.hr)) {
        devices.pop_back();
        return nullptr;
    }
    return device.Get();
}
const std::vector<DisplayDevice> &DeviceCache::outputs(std::stop_token stop, CaptureTrace trace) {
    if (factory && factory->IsCurrent() && !displays.empty()) {
        // Refresh rotation and monitor identity even when the adapter list didn't change.
        bool valid = true;
        for (auto &d : displays)
            valid &= SUCCEEDED(d.output->GetDesc(&d.desc)) && d.desc.AttachedToDesktop;
        if (valid) {
            trace.log("dxgi.outputs.reuse");
            return displays;
        }
    }
    clear(trace);
    CaptureSpan init(trace, "dxgi.factory");
    if (FAILED(init.result(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))) return displays;
    std::vector<DisplayDevice> fresh;
    for (UINT i = 0; !stop.stop_requested(); ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i, &adapter))) break;
        for (UINT j = 0; !stop.stop_requested(); ++j) {
            DisplayDevice d{adapter};
            if (FAILED(adapter->EnumOutputs(j, &d.output))) break;
            if (SUCCEEDED(d.output->GetDesc(&d.desc)) && d.desc.AttachedToDesktop)
                fresh.push_back(std::move(d));
        }
    }
    if (!stop.stop_requested()) displays.swap(fresh);
    return displays;
}
namespace {
// Exercise the first D2D draw, glyph rasterization and DXGI Present on a
// small, unattached composition surface. No capture or desktop HWND here.
void primePresenter(FreezeRenderer &renderer, ID3D11Device *device, const FrameBudget &budget) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = 192;
    desc.Height = 48;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferCount = 2;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<IDXGISurface> surface;
    ComPtr<ID2D1Bitmap1> target;
    auto *dc = renderer.context.Get();
    const auto format = D2D1::PixelFormat(desc.Format, D2D1_ALPHA_MODE_IGNORE);
    const auto output = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format);
    if (!budget.remaining(1) ||
        FAILED(factory->CreateSwapChainForComposition(device, &desc, nullptr, &chain)) ||
        FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&surface))) ||
        FAILED(dc->CreateBitmapFromDxgiSurface(surface.Get(), &output, &target))) return;
    ComPtr<IDWriteFactory> write;
    if (!budget.remaining(1) || FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown **>(write.GetAddressOf())))) return;
    auto *brush = renderer.brush.Get();
    dc->SetTarget(target.Get());
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0x232220));
    brush->SetColor(D2D1::ColorF(0xffffff));
    dc->DrawRoundedRectangle(D2D1::RoundedRect({1,1,191,47}, 6,6),brush);
    constexpr wchar_t glyphs[] = L"RGB 0123456789 × #ABCDEF";
    for (bool bold : {false,true}) {
        ComPtr<IDWriteTextFormat> font;
        if (SUCCEEDED(write->CreateTextFormat(L"Cascadia Mono", nullptr,
                bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, bold ? 14.f : 12.f, L"en-US", &font))) {
            dc->DrawText(glyphs, UINT(std::size(glyphs)-1), font.Get(),
                         {2, bold ? 23.f : 2.f, 190, 47}, brush);
        }
    }
    const auto hr = dc->EndDraw();
    dc->SetTarget(nullptr);
    if (SUCCEEDED(hr) && budget.remaining(1)) (void)chain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
}
}
void DeviceCache::warmup(const FrameBudget &budget) {
    // Pixel-free resources only. Duplication, WGC, readback and GDI require a real request.
    for (const auto &d : outputs(budget.stop, {})) {
        if (!budget.remaining(1)) break;
        auto *device = get(d.adapter.Get(), {});
        if (displays.size() == 1 && budget.remaining(1) && renderer.prepare(device)) {
            primePresenter(renderer, device, budget);
            const auto r = d.desc.DesktopCoordinates;
            if (budget.remaining(1) && width(r)>0 && height(r)>0 && size_t(width(r))*height(r)<=16777216)
                blank = Image(width(r), height(r));
        }
    }
}
void ReadbackPool::scrub() noexcept {
    // After publication, recycle only allocations whose previous pixels were erased.
    for (const auto &item : items) {
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> context;
        item->GetDevice(&dev);
        dev->GetImmediateContext(&context);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(context->Map(item.Get(), 0, D3D11_MAP_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) {
            items.clear();
            bytes = 0;
            return;
        }
        D3D11_TEXTURE2D_DESC d{};
        item->GetDesc(&d);
        const size_t stride = d.Width * (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u);
        for (UINT y = 0; y < d.Height; ++y)
            memset(static_cast<BYTE *>(m.pData) + size_t(y) * m.RowPitch, 0, stride);
        context->Unmap(item.Get(), 0);
    }
}
void ReadbackPool::shrinkTo(size_t maxItems) noexcept {
    auto size = [](const D3D11_TEXTURE2D_DESC &d) {
        return size_t(d.Width) * d.Height * (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4);
    };
    while (items.size() > maxItems) {
        D3D11_TEXTURE2D_DESC old{};
        items.back()->GetDesc(&old);
        const size_t n = size(old);
        bytes = bytes > n ? bytes - n : 0;
        items.pop_back();
    }
}
ComPtr<ID3D11Texture2D> ReadbackPool::acquire(ID3D11Device *dev, const D3D11_TEXTURE2D_DESC &desc) {
    auto size = [](const D3D11_TEXTURE2D_DESC &d) {
        return size_t(d.Width) * d.Height * (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4);
    };
    for (auto it = items.begin(); it != items.end(); ++it) {
        D3D11_TEXTURE2D_DESC existing{};
        (*it)->GetDesc(&existing);
        ComPtr<ID3D11Device> owner;
        (*it)->GetDevice(&owner);
        if (owner.Get() == dev && existing.Width == desc.Width && existing.Height == desc.Height &&
            existing.Format == desc.Format) {
            items.splice(items.begin(), items, it);
            return items.front();
        }
    }
    const size_t need = size(desc);
    constexpr size_t limit = 96u * 1024 * 1024;
    while (!items.empty() && (items.size() >= 3 || bytes + need > limit)) {
        D3D11_TEXTURE2D_DESC old{};
        items.back()->GetDesc(&old);
        bytes -= size(old);
        items.pop_back();
    }
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(dev->CreateTexture2D(&desc, nullptr, &texture)))
        return {};
    if (need <= limit) {
        items.push_front(texture);
        bytes += need;
    }
    return texture;
}
bool readTexture(ID3D11Texture2D *src, Image &out, RECT r, DXGI_MODE_ROTATION rot, float nits,
                 ReadbackPool *pool, const FrameBudget &budget) {
    CaptureSpan read(budget.trace, "readback");
    read.hr = E_INVALIDARG;
    if (!src || budget.stop.stop_requested())
        return false;
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    if (d.MipLevels != 1 || d.ArraySize != 1 || d.SampleDesc.Count != 1)
        return false;
    const bool hdr = d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!hdr && d.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
        return false;
    const bool flip = rot == DXGI_MODE_ROTATION_ROTATE90 || rot == DXGI_MODE_ROTATION_ROTATE270;
    const int w = static_cast<int>(d.Width), h = static_cast<int>(d.Height);
    if ((flip ? h : w) != width(r) || (flip ? w : h) != height(r) || r.left < 0 || r.top < 0 || r.right > out.w ||
        r.bottom > out.h)
        return false;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    src->GetDevice(&dev);
    dev->GetImmediateContext(&ctx);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = d.MiscFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    ReadbackPool localPool;
    auto staging = (pool ? *pool : localPool).acquire(dev.Get(), d);
    if (!staging) {
        read.hr = E_FAIL;
        return false;
    }
    std::vector<Pixel> tmp(hdr ? w : 0);
    ctx->CopyResource(staging.Get(), src);
    D3D11_MAPPED_SUBRESOURCE m{};
    const auto map = [&] {
        return ctx->Map(staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
    };
    auto hr = map();
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING && budget.remaining(1)) {
        // A flush completion event can lag behind a readable texture. Observe
        // the copy itself and never spend the whole frame budget waiting for it.
        CaptureSpan wait(budget.trace, "readback.wait");
        const auto start = FrameBudget::Clock::now();
        const auto until = std::min(budget.deadline, start +
            std::chrono::milliseconds(budget.presented ? 100 : 12));
        ctx->Flush();
        do {
            hr = map();
            if (hr != DXGI_ERROR_WAS_STILL_DRAWING || budget.stop.stop_requested() ||
                FrameBudget::Clock::now() >= until)
                break;
            if (budget.presented && FrameBudget::Clock::now()-start > std::chrono::milliseconds(2))
                Sleep(1);
            else
                SwitchToThread();
        } while (true);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING && budget.presented && !budget.stop.stop_requested())
            hr = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m);
        wait.hr = hr;
    }
    if (FAILED(read.result(hr))) return false;
    auto *base = static_cast<uint8_t *>(m.pData);
    bool peak = hdr && detectHdrHighlightsInFp16Surface(base, static_cast<int>(m.RowPitch), w, h, nits);
    for (int y = 0; y < h; ++y) {
        if (budget.stop.stop_requested()) {
            read.hr = E_ABORT;
            ctx->Unmap(staging.Get(), 0);
            return false;
        }
        auto *line = base + size_t(y) * m.RowPitch;
        if (hdr) {
            toneMapScRgbFp16RowToBgra8(reinterpret_cast<uint16_t *>(line), reinterpret_cast<uint8_t *>(tmp.data()),
                                       w, nits, peak);
            line = reinterpret_cast<uint8_t *>(tmp.data());
        }
        auto *pixels = reinterpret_cast<Pixel *>(line);
        if (rot <= DXGI_MODE_ROTATION_IDENTITY) {
            auto *dst = out.row(r.top + y) + r.left;
            for (int x = 0; x < w; ++x)
                dst[x] = pixels[x] | 0xff000000u;
        } else
            for (int x = 0; x < w; ++x) {
                int dx = w - 1 - x, dy = h - 1 - y;
                if (rot == DXGI_MODE_ROTATION_ROTATE90) {
                    dx = h - 1 - y;
                    dy = x;
                }
                if (rot == DXGI_MODE_ROTATION_ROTATE270) {
                    dx = y;
                    dy = w - 1 - x;
                }
                out.row(r.top + dy)[r.left + dx] = pixels[x] | 0xff000000u;
            }
    }
    ctx->Unmap(staging.Get(), 0);
    return true;
}
namespace {
// Only the RGB label texel is needed before presenting the GPU lens.
bool sampleDesktop(ID3D11Device *device, ID3D11Texture2D *texture, Image &image, POINT &pointer,
                   const FrameBudget &budget, ComPtr<ID3D11Texture2D> &sampleTexel) {
    if (!GetCursorPos(&pointer)) return false;
    pointer.x -= GetSystemMetrics(SM_XVIRTUALSCREEN);
    pointer.y -= GetSystemMetrics(SM_YVIRTUALSCREEN);
    RECT bounds = image.bounds();
    if (!PtInRect(&bounds, pointer)) return false;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.Width != UINT(image.w) || desc.Height != UINT(image.h) ||
        desc.SampleDesc.Count != 1 || desc.MipLevels != 1 || desc.ArraySize != 1) return false;
    desc.Width = 1;
    desc.Height = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    bool reuse = false;
    if (sampleTexel) {
        ComPtr<ID3D11Device> owner;
        sampleTexel->GetDevice(&owner);
        D3D11_TEXTURE2D_DESC existing{};
        sampleTexel->GetDesc(&existing);
        reuse = owner.Get() == device && existing.Format == desc.Format &&
                existing.Width == 1 && existing.Height == 1;
    }
    if (!reuse) {
        sampleTexel.Reset();
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &sampleTexel))) return false;
    }
    ComPtr<ID3D11DeviceContext> ctx;
    device->GetImmediateContext(&ctx);
    const UINT x = UINT(pointer.x), y = UINT(pointer.y);
    D3D11_BOX box{x, y, 0, x + 1, y + 1, 1};
    ctx->CopySubresourceRegion(sampleTexel.Get(), 0, 0, 0, 0, texture, 0, &box);
    ctx->Flush();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const auto end = FrameBudget::Clock::now() + std::chrono::milliseconds(8);
    while (!budget.stop.stop_requested() && FrameBudget::Clock::now() < end) {
        auto hr = ctx->Map(sampleTexel.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) { SwitchToThread(); continue; }
        if (FAILED(hr)) { sampleTexel.Reset(); return false; }
        auto data = static_cast<const Pixel *>(mapped.pData);
        image.row(pointer.y)[pointer.x] = data[0] | 0xff000000u;
        ctx->Unmap(sampleTexel.Get(), 0);
        return true;
    }
    return false;
}
struct Output {
    HMONITOR monitor{};
    RECT rect{};
    ComPtr<IDXGIOutputDuplication> stream;
    DXGI_MODE_ROTATION rotation{};
    float nits{};
    bool copied{};
    void prepare(IDXGIOutput *output, ID3D11Device *device, DXGI_MODE_ROTATION angle, CaptureTrace trace) {
        CaptureSpan prepareTime(trace, "dxgi.duplicate");
        rotation = angle;
        ComPtr<IDXGIOutput5> advanced;
        if (queryOutputHdrState(output, nits) && SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&advanced)))) {
            const DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
            if (SUCCEEDED(prepareTime.result(advanced->DuplicateOutput1(device, 0, 1, &fmt, &stream))))
                return;
        }
        ComPtr<IDXGIOutput1> standard;
        if (SUCCEEDED(prepareTime.result(output->QueryInterface(IID_PPV_ARGS(&standard)))))
            prepareTime.hr = standard->DuplicateOutput(device, &stream);
    }
    bool acquire(Image &image, ReadbackPool &pool, const FrameBudget &budget, FreezeRenderer *renderer) {
        auto failed = [&] {
            if (budget.timing) budget.timing->fallback = FrameBudget::Clock::now();
            return false;
        };
        if (!stream || budget.stop.stop_requested())
            return failed();
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        const DWORD limit=acquireLimit(singleSdrDesktop());
        const auto waitDeadline=std::min(budget.deadline,FrameBudget::Clock::now()+std::chrono::milliseconds(limit));
        auto remaining=[&] { return budget.stop.stop_requested() ? DWORD{} : static_cast<DWORD>(
            (std::max<int64_t>)(0,std::chrono::duration_cast<std::chrono::milliseconds>(waitDeadline-FrameBudget::Clock::now()).count())); };
        {
            CaptureSpan acquireTime(budget.trace, "dxgi.acquire");
            if (FAILED(acquireTime.result(stream->AcquireNextFrame(budget.remaining(limit), &info, &resource))))
                return failed();
        }
        struct Release {
            IDXGIOutputDuplication *d;
            CaptureTrace trace;
            ~Release() {
                if (!d) return;
                CaptureSpan releaseTime(trace, "dxgi.releaseFrame");
                releaseTime.hr = d->ReleaseFrame();
            }
        } release{stream.Get(), budget.trace};
        while (!info.LastPresentTime.QuadPart && remaining()) {
            // The first duplicate can report only a cursor change. Wait for
            // desktop pixels, without launching another competing full BitBlt.
            resource.Reset();
            release.d = nullptr;
            if (FAILED(stream->ReleaseFrame())) return failed();
            CaptureSpan retry(budget.trace, "dxgi.afterPointer");
            if (FAILED(retry.result(stream->AcquireNextFrame(remaining(), &info, &resource))))
                return failed();
            release.d = stream.Get();
        }
        if (!info.LastPresentTime.QuadPart || !resource) return failed();
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource.As(&texture))) return failed();
        // Keep the verified surface alive for the exact same export pixels.
        if (renderer && budget.direct && !budget.stop.stop_requested() &&
            rotation <= DXGI_MODE_ROTATION_IDENTITY && rect.left == 0 && rect.top == 0 && rect.right == image.w && rect.bottom == image.h) {
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            ComPtr<ID3D11Device> device;
            texture->GetDevice(&device);
            if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM && (desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) &&
                renderer->prepare(device.Get())) {
                POINT probe{};
                CaptureSpan samples(budget.trace,"dxgi.sample");
                if (!sampleDesktop(device.Get(), texture.Get(), image, probe, budget, renderer->sampleTexel)) {
                    samples.hr = E_FAIL;
                    return failed();
                }
                *budget.direct = std::make_shared<FrozenFrame>(*renderer);
                (*budget.direct)->probe = probe;
                renderer->texture = std::move(texture);
                renderer->stream = std::move(stream);
                release.d = nullptr;
                return true;
            }
        }
        return readTexture(texture.Get(),image,rect,rotation,nits,&pool,budget) || failed();
    }
};
bool gdi(Image &out, RECT r, RECT bounds, const FrameBudget &budget) {
    CaptureSpan copy(budget.trace, "gdi.copy");
    copy.hr = E_FAIL;
    GdiFlush();
    HDC screen = GetDC(nullptr);
    if (!screen) {
        const auto error = GetLastError();
        if (error) copy.hr = HRESULT_FROM_WIN32(error);
        return false;
    }
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    auto &h = info.bmiHeader;
    h.biSize = sizeof(h);
    h.biWidth = width(r);
    h.biHeight = -height(r);
    h.biPlanes = 1;
    h.biBitCount = 32;
    void *ptr{};
    HBITMAP bmp = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &ptr, nullptr, 0);
    auto old = mem && bmp ? SelectObject(mem, bmp) : nullptr;
    if (budget.timing) budget.timing->blit = FrameBudget::Clock::now();
    bool ok = old && BitBlt(mem, 0, 0, width(r), height(r), screen, bounds.left + r.left, bounds.top + r.top,
                            SRCCOPY | CAPTUREBLT);
    if (ok) ok = GdiFlush() != FALSE;
    if (budget.timing) budget.timing->flushed = FrameBudget::Clock::now();
    if (ok) {
        copy.hr = S_OK;
        const auto *p = static_cast<const Pixel *>(ptr);
        for (int y = r.top; y < r.bottom; ++y) {
            if (budget.stop.stop_requested()) {
                ok = false;
                copy.hr = E_ABORT;
                break;
            }
            auto *dst = out.row(y) + r.left;
            for (int x = 0; x < width(r); ++x)
                dst[x] = p[x] | 0xff000000u;
            p += width(r);
        }
    }
    if (!ok) {
        const auto error = GetLastError();
        if (error) copy.hr = HRESULT_FROM_WIN32(error);
    }
    if (old)
        SelectObject(mem, old);
    if (bmp)
        DeleteObject(bmp);
    if (mem)
        DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}
std::vector<Output> displays(RECT bounds) {
    std::vector<Output> monitors;
    if (!EnumDisplayMonitors(
            nullptr, nullptr,
            [](HMONITOR id, HDC, LPRECT area, LPARAM param) -> BOOL {
                try {
                    reinterpret_cast<std::vector<Output> *>(param)->push_back(Output{id, *area});
                    return TRUE;
                } catch (...) {
                    return FALSE;
                }
            },
            reinterpret_cast<LPARAM>(&monitors)) ||
        monitors.empty())
        throw std::runtime_error("No monitor");
    for (auto &mon : monitors) {
        mon.rect = local(mon.rect, bounds);
        RECT area = clip(mon.rect, {0, 0, width(bounds), height(bounds)});
        if (!EqualRect(&area, &mon.rect))
            throw std::runtime_error("Display changed");
    }
    return monitors;
}
} // namespace
bool inputDesktopActive() noexcept {
    const auto input=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if (!input) return false;
    wchar_t active[256]{}, own[256]{};
    DWORD bytes{};
    const bool ok=GetUserObjectInformationW(input,UOI_NAME,active,sizeof active,&bytes) &&
        GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,own,sizeof own,&bytes) &&
        !_wcsicmp(active,own) && _wcsicmp(active,L"Winlogon") && _wcsicmp(active,L"Disconnect");
    CloseDesktop(input);
    return ok;
}
bool singleSdrDesktop() noexcept {
    // Never let an 8-bit BitBlt outrun the HDR tone mapper. If the display
    // topology is changing or unavailable, preserve the normal GPU priority.
    DISPLAYCONFIG_PATH_INFO path{};
    DISPLAYCONFIG_MODE_INFO modes[4]{};
    UINT32 paths = 1, count = 4;
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, &path, &count, modes, nullptr) != ERROR_SUCCESS ||
        paths != 1 || path.targetInfo.rotation != DISPLAYCONFIG_ROTATION_IDENTITY) return false;
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO info{};
    info.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
    info.header.size = sizeof(info);
    info.header.adapterId = path.targetInfo.adapterId;
    info.header.id = path.targetInfo.id;
    return DisplayConfigGetDeviceInfo(&info.header) == ERROR_SUCCESS && !info.advancedColorEnabled;
}
Image captureGdi(RECT bounds, const FrameBudget &budget, DeviceCache &) {
    if (budget.stop.stop_requested() || !inputDesktopActive()) return {};
    Image out(width(bounds), height(bounds));
    for (auto &mon : displays(bounds)) {
        if (budget.timing) budget.timing->fallback = FrameBudget::Clock::now();
        if (budget.stop.stop_requested() || !gdi(out, mon.rect, bounds, budget))
            return {};
    }
    return out;
}
Image captureDesktop(RECT bounds, const FrameBudget &budget, DeviceCache &devices) {
    const auto &stop = budget.stop;
    auto trace = budget.trace;
    if (stop.stop_requested() || !inputDesktopActive()) return {};
    auto &pool = devices.staging;
    auto monitors = displays(bounds);
    // Start duplication before touching every page of a full-sized CPU image.
    // A fresh stream has no prior desktop frame to reuse after a cursor event.
    Image out;
    for (const auto &d : devices.outputs(stop, trace)) {
        if (stop.stop_requested()) return {};
        for (auto &mon : monitors) {
            if (mon.monitor != d.desc.Monitor || mon.stream || mon.copied) continue;
            const RECT expected = local(d.desc.DesktopCoordinates, bounds);
            if (!EqualRect(&expected, &mon.rect)) continue;
            auto *dev = devices.get(d.adapter.Get(), trace);
            if (dev && !stop.stop_requested())
                mon.prepare(d.output.Get(), dev, d.desc.Rotation, trace);
            if (!mon.stream) {
                if (budget.concurrentGdi && monitors.size()==1) return {};
                if (budget.timing) budget.timing->fallback = FrameBudget::Clock::now();
                if (!out.w) out = Image(width(bounds), height(bounds));
                if (stop.stop_requested() || !gdi(out, mon.rect, bounds, budget)) return {};
                mon.copied = true;
            }
        }
    }
    if (!out.w && devices.blank.w == width(bounds) && devices.blank.h == height(bounds)) {
        out = std::move(devices.blank);
        trace.log("cpu.blank.reuse");
    }
    devices.blank = {};
    if (!out.w) out = Image(width(bounds), height(bounds));
    for (auto &mon : monitors) {
        if (mon.copied) continue;
        if (stop.stop_requested()) return {};
        // ReleaseFrame has run. Fall back before stream teardown or another output's wait.
        if (!mon.acquire(out, pool, budget, monitors.size() == 1 ? &devices.renderer : nullptr) &&
            ((budget.concurrentGdi && monitors.size()==1) || stop.stop_requested() || !gdi(out, mon.rect, bounds, budget))) return {};
        CaptureSpan release(trace, "dxgi.releaseStream");
        mon.stream.Reset();
    }
    return out;
}
} // namespace coop::capture_snip
