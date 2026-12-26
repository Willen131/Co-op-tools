// Purpose: Measure frame validity and native resource use on opt-in desktop captures.
// Entry: run, warp, idleRelease.
// Thread: Diagnostic process, synchronous harness.
// Ownership: Local snapshots and device references are scoped to the test.
// Scope: Internal to capture_snip.
// SPDX-License-Identifier: GPL-3.0-only
// Opt-in local desktop diagnostic. No clipboard, windows shown, image files or pixel logging.
// License: GPL-3.0
#pragma once
#include "../src/Backend.h"
#include "../src/Overlay.h"
#include <winternl.h>
#include <cstdio>
#include <map>

namespace coop::capture_snip::stress {
using Types = std::map<std::wstring, int>;
inline int alpc(Types &types) {
    struct Entry {
        HANDLE handle;
        ULONG_PTR handles, pointers;
        ULONG access, type, attributes, reserved;
    };
    struct Snapshot {
        ULONG_PTR count, reserved;
        Entry entries[1];
    };
    auto lib = GetModuleHandleW(L"ntdll.dll");
    auto process = reinterpret_cast<decltype(&NtQueryInformationProcess)>(
        GetProcAddress(lib, "NtQueryInformationProcess"));
    auto object = reinterpret_cast<decltype(&NtQueryObject)>(GetProcAddress(lib, "NtQueryObject"));
    if (!process || !object) return -1;
    std::vector<ULONG_PTR> buffer(65536);
    if (process(GetCurrentProcess(), static_cast<PROCESSINFOCLASS>(51), buffer.data(),
                ULONG(buffer.size() * sizeof(ULONG_PTR)), nullptr) < 0) return -1;
    auto *info = reinterpret_cast<const Snapshot *>(buffer.data());
    int count{};
    for (size_t i = 0; i < info->count; ++i) {
        alignas(void *) BYTE type[2048]{};
        if (object(info->entries[i].handle, ObjectTypeInformation, type, sizeof(type), nullptr) < 0) continue;
        auto &name = reinterpret_cast<const PUBLIC_OBJECT_TYPE_INFORMATION *>(type)->TypeName;
        auto &item = types[std::wstring(name.Buffer, name.Length / sizeof(wchar_t))];
        ++item;
        if (std::wstring_view(name.Buffer, name.Length / sizeof(wchar_t)) == L"ALPC Port") ++count;
    }
    return count;
}
inline void reportDelta(const Types &before, Types after) {
    for (const auto &[name, count] : before) after[name] -= count;
    for (const auto &[name, count] : after)
        if (count) std::printf("Handle delta %ls %+d\n", name.c_str(), count);
}
inline int warp() {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)))) return 5;
    Types preDevice;
    alpc(preDevice);
    DeviceCache cache;
    auto *device = cache.get(adapter.Get(), {});
    if (!device) return 6;
    ComPtr<ID3DDestructionNotifier> notifier;
    UINT cookie{};
    static std::atomic<bool> released{};
    released = false;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&notifier))) ||
        FAILED(notifier->RegisterDestructionCallback([](void *target) {
            static_cast<std::atomic<bool> *>(target)->store(true);
        }, &released, &cookie))) return 7;
    notifier.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 128;
    desc.Height = 64;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Image src(128, 64), dst(128, 64);
    DWORD baseline{}, finalCount{};
    Types before, after;
    for (int i = -9; i <= 200; ++i) {
        src.data.front() = 0xffab1200u + i;
        D3D11_SUBRESOURCE_DATA pixels{src.data.data(), 512, 0};
        ComPtr<ID3D11Texture2D> texture;
        if (cache.get(adapter.Get(), {}) != device ||
            FAILED(device->CreateTexture2D(&desc, &pixels, &texture)) ||
            !readTexture(texture.Get(), dst, dst.bounds(), DXGI_MODE_ROTATION_IDENTITY, 0, &cache.staging) ||
            dst.data.front() != src.data.front()) return 8;
        texture.Reset();
        cache.staging.scrub();
        if (cache.staging.count() != 1) return 9;
        if (!i) {
            GetProcessHandleCount(GetCurrentProcess(), &baseline);
            alpc(before);
        }
    }
    GetProcessHandleCount(GetCurrentProcess(), &finalCount);
    alpc(after);
    std::puts("WARP changes while the device is live");
    reportDelta(before, after);
    cache.clear({});
    Types cleared;
    alpc(cleared);
    std::puts("WARP changes from before device creation to after cache.clear");
    reportDelta(preDevice, cleared);
    std::printf("WARP 200 frames, staging=1, kernel=%lu->%lu, device released=%d\n",
                baseline, finalCount, int(released.load()));
    return released.load() ? 0 : 10;
}
inline int idleRelease() {
    // Exercise Idle after publication, when the warmup deadline no longer exists.
    static std::atomic<bool> released{};
    released = false;
    CaptureQueue queue;
    queue.start(nullptr, {}, [](RECT, const FrameBudget &, DeviceCache &cache) -> Image {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
            FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)))) return {};
        auto *dev = cache.get(adapter.Get(), {});
        ComPtr<ID3DDestructionNotifier> notifier;
        UINT cookie{};
        if (!dev || FAILED(dev->QueryInterface(IID_PPV_ARGS(&notifier))) ||
            FAILED(notifier->RegisterDestructionCallback([](void *) { released = true; }, nullptr, &cookie)))
            return {};
        return Image(1, 1);
    });
    auto until = FrameBudget::Clock::now() + std::chrono::seconds(3);
    auto frame = queue.take();
    while (!frame && FrameBudget::Clock::now() < until) {
        Sleep(1);
        frame = queue.take();
    }
    if (!frame || !frame->w || released.load()) return 11;
    queue.trim(TrimMode::Soft, true);
    queue.start(nullptr, {}, [](RECT, const FrameBudget &, DeviceCache &cache) -> Image {
        return cache.empty() ? Image{} : Image(1, 1);
    });
    auto warm = queue.take();
    while (!warm && FrameBudget::Clock::now() < until) {
        Sleep(1);
        warm = queue.take();
    }
    if (!warm || !warm->w || released.load()) return 11;
    queue.trim(TrimMode::Hard, true);
    while (!released.load() && FrameBudget::Clock::now() < until) Sleep(1);
    std::printf("Soft trim kept warm device; hard trim released=%d\n", int(released.load()));
    return released.load() ? 0 : 12;
}
inline int run() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    RECT bounds{x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    DeviceCache devices;
    Overlay o;
    int valid = 0;
    std::vector<double> dispatch, blits;
    Types before;
    for (int i = -9; i <= 200; ++i) {
        FrameBudget budget{};
        FrameBudget::GdiTiming timing{};
        budget.timing = &timing;
        auto image = captureDesktop(bounds, budget, devices);
        if (i > 0 && timing.flushed != FrameBudget::Clock::time_point{}) {
            using Ms = std::chrono::duration<double, std::milli>;
            dispatch.push_back(Ms(timing.blit - timing.fallback).count());
            blits.push_back(Ms(timing.flushed - timing.blit).count());
        }
        if (image.w) {
            if (i > 0) ++valid;
        } else {
            image = Image(320, 200);
            std::fill(image.data.begin(), image.data.end(), 0xff446688);
        }
        if (o.open({}, std::move(image)) != Status::Ok) return 2;
        if (FAILED(o.hud.paint(o.wnd, o.desktop, o.screen, {}, nullptr, false, {}, true))) return 3;
        o.close();
        devices.staging.scrub();
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (i % 50 == 0) {
            const auto self = GetCurrentProcess();
            DWORD handles{};
            GetProcessHandleCount(self, &handles);
            Types types;
            const auto ports = alpc(types);
            if (!i) before = types;
            std::printf("n=%d valid=%d kernel=%lu GDI=%lu USER=%lu ALPC=%d staging=%zu\n",
                        i, valid, handles, GetGuiResources(self, GR_GDIOBJECTS),
                        GetGuiResources(self, GR_USEROBJECTS), ports, devices.staging.count());
            if (i == 200) reportDelta(before, types);
        }
    }
    devices.clear({});
    if (!dispatch.empty()) {
        std::sort(dispatch.begin(), dispatch.end());
        std::sort(blits.begin(), blits.end());
        const auto mid = dispatch.size() / 2;
        std::printf("Fallback n=%zu failure->BitBlt median/max %.3f/%.3f, BitBlt+flush median/max %.3f/%.3f ms\n",
                    dispatch.size(), dispatch[mid], dispatch.back(), blits[mid], blits.back());
    }
    std::vector<double> ms;
    for (int i = 0; i < 20; ++i) {
        const auto start = FrameBudget::Clock::now();
        auto image = captureGdi(bounds, FrameBudget{}, devices);
        if (image.w) ms.push_back(std::chrono::duration<double, std::milli>(
            FrameBudget::Clock::now() - start).count());
    }
    std::sort(ms.begin(), ms.end());
    if (!ms.empty())
        std::printf("Full GDI valid=%zu/20 min=%.3f median=%.3f max=%.3f ms\n",
                    ms.size(), ms.front(), ms[ms.size() / 2], ms.back());
    else std::puts("Full GDI valid=0/20");
    // Separate one-time runtime initialization from repeated create/trim cycles.
    for (int cycle = 1; cycle <= 3; ++cycle) {
        std::printf("WARP device cycle %d\n", cycle);
        if (const int result = warp()) return result;
    }
    return valid == 200 ? idleRelease() : 4;
}
} // namespace coop::capture_snip::stress
