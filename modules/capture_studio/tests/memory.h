// Purpose: Process-local DXGI video memory measurement
// Entry: videoMemory
// Layer: L4 tests
// Thread: Test main thread
// Ownership: Temporary adapter handles, no device creation
// License: GPL-3.0
#pragma once
#include <dxgi1_4.h>
#include <wrl/client.h>
static uint64_t videoMemory() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return UINT64_MAX;
    uint64_t usage=0;
    bool measured=false;
    for (UINT i=0;;++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i,&adapter))) break;
        ComPtr<IDXGIAdapter3> probe;
        if (FAILED(adapter.As(&probe))) continue;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (SUCCEEDED(probe->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info))) {
            usage+=info.CurrentUsage;
            measured=true;
        }
    }
    return measured?usage:UINT64_MAX;
}
