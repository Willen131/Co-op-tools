// Purpose: Capture Keycast draw calls and replay low-level input without displaying a window
// Entry: keycast_sandbox
// Layer: L4 present_assist tests
// Thread: Test message pump
// Ownership: Test-scoped focus and captured values, no desktop hooks
// License: GPL-3.0
#pragma once

// Load dependencies at global scope. Only the private module, input and
// overlay are compiled in the sandbox, leaving the linked Register intact.
#include "../register.h"
#include "../src/keycast_core.h"
#include "../src/present_theme.h"
#include "../src/presentation_monitor.h"
#include "../src/spotlight_overlay.h"
#include <coop/PhysicalInput.h>
#include <array>
#include <atomic>
#include <bitset>
#include <charconv>
#include <d2d1_3.h>
#include <dxgi1_3.h>
#include <mutex>
#include <sstream>
#include <fstream>
#include <algorithm>
#include <cmath>
#include <dwmapi.h>
#include <filesystem>
#include <functional>
#include <optional>
#include <iterator>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#pragma comment(lib, "windowsapp.lib")

namespace keycast_sandbox {
struct Pill {
    float x, width, tileAlpha, textAlpha, font;
    std::wstring shortcut, label;
};
inline std::vector<Pill> draws;
inline POINT destination{};
inline SIZE extent{};
inline HWND focus{}, testOverlay{}, captured{};
inline std::filesystem::path testData;
inline bool fullscreen{}, secondary{};

namespace coop {
using namespace ::coop;
namespace platform_win {
// Each captured frame must correspond to one input or configuration change.
struct VSyncClock {
    VSyncClock(void (*)(void*), void*) {}
    void request() {}
    void cancel() {}
};
} // namespace platform_win

namespace ui_d2d {
using namespace ::coop::ui_d2d;
struct HudAvoidanceEngine : ::coop::ui_d2d::HudAvoidanceEngine {
    static std::vector<MonitorWorkArea> EnumerateSystemMonitors() {
        constexpr RectF screen{0, 0, 1920, 1080};
        constexpr RectF left{-1600, 0, 0, 900};
        constexpr RectF work{-1600, 0, 0, 860};
        if (secondary) return {{1, screen, screen, 96, 96, true}, {2, left, work, 144, 144, false}};
        return {{1, screen, screen, 96, 96, true}};
    }
};
inline HRESULT DrawDynamicPill(ID2D1RenderTarget*, IDWriteFactory*, SvgIconCache*,
                               const PillContent& content, const PillMetrics& metrics,
                               const PillStyle& style, const ThemeTokens& theme, D2D1_POINT_2F origin,
                               PillVisualState) {
    draws.push_back({origin.x, metrics.widthDip, theme.colors.tile.a, theme.colors.text2.a,
                     style.keycapFontSizeDip, std::wstring(content.shortcut), std::wstring(content.label)});
    return S_OK;
}
} // namespace ui_d2d

namespace present_assist::detail {
using namespace ::coop::present_assist::detail;
// Use a real native leaf but never activate it or query the user's UIA tree.
struct KeycastEngine : ::coop::present_assist::detail::KeycastEngine {
    static void warmFocus() {}
    static void setFocusTrackingActive(bool) {}
    static bool isFocusedControlPasswordBox(HWND hwnd, uint64_t* epoch = nullptr, bool = false) {
        if (epoch) *epoch = currentFocusEpoch();
        return !focus || hwnd != focus;
    }
};
inline constexpr auto GetForegroundWindow = [] { return focus; };
inline constexpr auto GetGUIThreadInfo = [](DWORD, GUITHREADINFO* info) {
    info->hwndFocus = focus;
    return focus != nullptr;
};
inline constexpr auto GetAsyncKeyState = [](int) { return 0; };
inline constexpr auto SetWinEventHook = [](auto...) -> HWINEVENTHOOK { return nullptr; };
// Keep persistence inside the test-specific portable fixture even on a failed lookup.
inline constexpr auto GetModuleFileNameW = [](auto...) -> DWORD { return 0; };
inline constexpr auto GetEnvironmentVariableW = [](const wchar_t* name, wchar_t* dst, DWORD n) -> DWORD {
    if (std::wstring_view(name) != L"COOP_PORTABLE_DIR" || testData.empty()) return 0;
    const auto root = testData.parent_path().wstring();
    const auto length = static_cast<DWORD>(root.size());
    if (n <= length) return length + 1;
    std::copy_n(root.c_str(), length + 1, dst);
    return length;
};
inline constexpr auto SetCapture = [](HWND hwnd) { return std::exchange(captured, hwnd); };
inline constexpr auto GetCapture = [] { return captured; };
inline constexpr auto ReleaseCapture = [] { captured = nullptr; return TRUE; };
inline constexpr auto DwmGetWindowAttribute = [](HWND, DWORD, void* result, DWORD) {
    if (!fullscreen) return E_FAIL;
    *static_cast<RECT*>(result) = {-100000, -100000, 100000, 100000};
    return S_OK;
};
inline constexpr auto UpdateLayeredWindow = [](HWND hwnd, HDC, POINT* dst, SIZE* size, auto...) {
    testOverlay = hwnd;
    destination = *dst;
    extent = *size;
    return TRUE;
};
inline constexpr auto SetWindowPos = [](auto...) { return TRUE; };
} // namespace present_assist::detail
} // namespace coop

#include "../src/keycast_overlay.cpp"
#include "../src/presentation_input.h"
#include "../src/module.cpp"
} // namespace keycast_sandbox
