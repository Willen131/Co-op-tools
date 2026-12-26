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
#include "CaptureTrace.h"
#include "Refiner.h"
#include "GlyphSource.h"
#include <coop/PluginSdk.h>
#include <cstdint>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <stop_token>
#include <optional>
namespace coop::capture_snip {
class DeviceCache;
struct FrozenFrame;
struct FrameBudget;
enum class TrimMode : uint8_t { None, Soft, Hard };
// At most one GPU call and one GDI call in flight. Each lane coalesces
// pending jobs; only the first complete frame for the live token may publish.
class CaptureQueue {
    using Capture = Image (*)(RECT, const FrameBudget &, DeviceCache &);
    struct Job {
        HWND window;
        RECT bounds;
        Capture fn;
        std::stop_token stop;
        CaptureTrace trace;
        CaptureTrace::Clock::time_point queued;
    };
    std::mutex mutex;
    std::condition_variable wake;
    std::optional<Job> next[2];
    std::thread workers[2];
    std::optional<Image> completed;
    std::shared_ptr<FrozenFrame> frozen;
    std::stop_source current{std::nostopstate};
    CaptureTrace active;
    bool exiting{}, softTrimmed{};
    TrimMode pendingTrim{TrimMode::None};
    using Prepare = void (*)(DeviceCache &, const FrameBudget &);
    Prepare warming{};
    std::optional<CaptureTrace::Clock::time_point> warmUntil;
    std::stop_source warmStop{std::nostopstate};
    unsigned outstanding{};
    void run(unsigned lane);
public:
    ~CaptureQueue();
    void warmup();
    void warmup(Prepare, std::chrono::milliseconds);
    void start(HWND, RECT, Capture, Capture backup = nullptr, CaptureTrace = {});
    void cancel();
    void trim(TrimMode mode = TrimMode::Hard, bool unusedOnly = false);
    std::optional<Image> take(std::shared_ptr<FrozenFrame> *direct = nullptr);
};
struct StyleImport;
struct Overlay {
    HWND wnd{};
    ULONG_PTR graphics{};
    RECT desktop{}, selection{};
    std::vector<RECT> windows;
    std::vector<HWND> roots;
    int snapDepth{};
    RECT original{};
    Grip grip = Grip::None;
    bool clickMark{};
    bool composing{};
    std::wstring composition;
    Image screen, crop, preview;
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
    bool dragging{}, editing{}, dirty{}, exporting{}, closing{};
    CommandBus *bus{};
    std::vector<std::unique_ptr<TransferPng>> ocrFiles;
    void reapOcrFiles(bool supersedeAll = false) noexcept;
    void feedback(std::string_view key, ui::ToastTone tone) const noexcept;
    void transfer(Tool);
    ~Overlay() { close(); }
    Status open(std::string_view payload, Image sandbox = {}, CaptureTrace request = {});
    void close();
    void ensureGraphics();
    void change(Tool action);
    void refresh();
    void invalidate();
    POINT map(POINT) const;
    RECT snap(POINT);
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
