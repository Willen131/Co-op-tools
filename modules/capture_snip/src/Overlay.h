// Purpose: One cancellable overlay shared by tool IDs 7 and 8
// Entry: Overlay::open
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include "Hud.h"
#include "Selection.h"
#include "Export.h"
#include "CaptureQueue.h"
#include "Refiner.h"
#include "GlyphSource.h"
#include <coop/PluginSdk.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdint>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <stop_token>
#include <optional>
#include <utility>
namespace coop::capture_snip {
struct StyleImport;
struct Overlay {
    HWND wnd{};
    HWND warmWnd{};
    RECT warmDesktop{};
    WPARAM warmGen{};
    ComPtr<IDXGISwapChain1> warmChain;
    ComPtr<ID3D11Device> warmDevice;
    ULONG_PTR graphics{};
    RECT desktop{}, selection{};
    std::vector<RECT> windows;
    std::vector<HWND> roots;
    int snapDepth{};
    bool snapListReady{}, snapProbeFailed{}; // Full snapshot only after visible foreground.
    struct SnapProbe {
        POINT point{};
        std::optional<std::pair<HWND, RECT>> hit;
    };
    std::optional<SnapProbe> preparedSnap; // Reusable only for the exact captured probe point.
    unsigned earlyLens{}; // Resources added by the current hidden capture only.
    RECT original{};
    Grip grip = Grip::None;
    bool clickMark{};
    bool composing{};
    std::wstring composition;
    Image screen, crop, preview;
    // Independent of Hud::reset() so target/DPI/pressure changes cannot discard the source.
    std::shared_ptr<FrozenFrame> unreadFrame;
    bool ensureScreenPixels();
    bool cropSelection();
    bool sampleColor(POINT, Pixel &);
    // Optional replay frame for portable tests. Never populated by IPC.
    Image replay;
    Document doc;
    Refiner refiner;
    std::shared_ptr<GlyphSource> glyphs;
    bool sandboxed{}, manageBeauty{};
    std::shared_ptr<StyleImport> styleImport;
    void cancelStyleImport() noexcept;
    void beautyAction(int id, bool remove = false);
    void finishStyleImport();
    Hud hud;
    CaptureQueue capture;
    CaptureTrace trace;
    CaptureTrace::Clock::time_point showDeadline{};
    POINT start{};
    std::optional<Mark> pending;
    bool dragging{}, editing{}, dirty{}, exporting{}, closing{}, initialHintPending{};
    CommandBus *bus{};
    std::vector<std::unique_ptr<TransferPng>> ocrFiles;
    void reapOcrFiles(bool supersedeAll = false) noexcept;
    void feedback(std::string_view key, ui::ToastTone tone) const noexcept;
    void transfer(Tool);
    ~Overlay() { close(); releaseWarmWindow(); }
    Status open(std::string_view payload, Image sandbox = {}, CaptureTrace request = {});
    void close();
    void finishAndRewarm();
    void prepareWarmWindow();
    void releaseWarmWindow() noexcept;
    void attachWarmSwapChain() noexcept;
    LRESULT handleWarmMessage(HWND, UINT, WPARAM, LPARAM) noexcept;
    void ensureGraphics();
    void change(Tool action);
    void refresh();
    void invalidate();
    POINT map(POINT) const;
    RECT snap(POINT, bool usePrepared = false);
    void reselect();
    void resetDrag();
    void resetIme();
    bool ime(UINT, LPARAM);
    void mouse(UINT, POINT);
    void key(WPARAM);
    LRESULT message(UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
};
Status registerSession(CommandBus &, const std::shared_ptr<Overlay> &) noexcept;
} // namespace coop::capture_snip
