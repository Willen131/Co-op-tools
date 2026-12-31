// Purpose: Physical desktop geometry and effective monitor scale for presentation
// Entry: monitorRectForPoint, monitorScaleForPoint
// Layer: L4 present_assist (private)
// Thread: UI consumer and magnification worker, never the low-level hooks
// Ownership: Borrowed monitor handles and process-lifetime system library
// License: GPL-3.0
#pragma once
#include <windows.h>

namespace coop::present_assist::detail {
inline RECT monitorRectForPoint(POINT pt) noexcept {
    const auto mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (mon && GetMonitorInfoW(mon, &mi)) return mi.rcMonitor;
    return {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
}

inline float monitorScaleForPoint(POINT pt) noexcept {
    using MonitorDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static const auto dpi = []() noexcept -> MonitorDpi {
        const auto dll = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return dll ? reinterpret_cast<MonitorDpi>(GetProcAddress(dll, "GetDpiForMonitor")) : nullptr;
    }();
    UINT x{}, y{};
    const auto mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    if (dpi && mon && SUCCEEDED(dpi(mon, 0, &x, &y)) && x) return static_cast<float>(x) / 96.f;
    return static_cast<float>(GetDpiForSystem()) / 96.f;
}
} // namespace coop::present_assist::detail
