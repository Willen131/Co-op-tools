// Purpose: Shared private StudioState, enums, button model, and undo stack
// Entry: StudioState, Action, Stage, DrawerTab, EditorDrag, Button
// Layer: L4 capture_studio
// Thread: Host UI thread (worker threads touch only atomic/synchronized members)
// Ownership: Owns session state, preview/staging workers, overlays, and UI caches
// License: GPL-3.0
#pragma once
#include "session.h"
#include "Files.h"
#include "studio_clock.h"
#include "studio_i18n.h"
#include "studio_selection.h"
#include "studio_border.h"
#include <coop/ui_d2d/Acrylic.h>
#include <coop/ui_d2d/HudAvoidanceEngine.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace coop::capture_studio {

inline constexpr wchar_t windowClass[] = L"CoopTools.CaptureStudio";

enum class Action {
    None, Record, Region, Countdown, Skip, Sound, Cursor, Listen, Zoom, Tilt, Canvas,
    Stop, Close, Srt, Mp4, Gif, Webp, Cancel, Play, Pause, Split, Delete, Reset,
    Speed, Factor, SaveSrt, ChatGif, Hevc, WebM, Parent, Accept, FrameRate,
    StepBack, StepFwd, Undo, Redo, CopyClip, OpenFolder, ExportMenu, ChoosePath,
    PinTop, MinimizeWin, ToggleDrawerClip, ToggleDrawerCamera, ToggleDrawerCanvas,
    ToggleDrawerSub, Speed05, Speed10, Speed15, Speed20, AppendRecord, ToggleRipples,
    AspectAuto, Aspect16x9, Aspect4x3, ResetCanvas, ToggleSrtOverlay, ClearSrt,
    ToggleDrawerAspect, TrimHead, TrimTail, SpeedMenu,
    ZoomPresetGentle, ZoomPresetStd, ZoomPresetClose
};

enum class Stage { Setup, Selecting, Countdown, Recording, Stopping, Editor, Export, Files };
enum class DrawerTab : uint8_t { None = 0, Clip, Camera, Canvas, Subtitle, Aspect };
enum class EditorDrag : uint8_t { None = 0, TrimLeft, TrimRight, Scrub, ZoomSlider, InsetSlider, CanvasScaleSlider };

struct EditSnapshot {
    Edit edit;
    int playhead = 0;
    int selectedClipIndex = 0;
};

struct ZoomBarItem {
    D2D1_RECT_F box{};
    std::vector<size_t> clickIndices;
    bool enabled = true;
};

struct PendingExport {
    Action action = Action::None;
    fs::path path;
    bool allowOverwrite = false;
};

struct Button {
    Action action = Action::None;
    std::wstring label;
    std::wstring_view shortcut;
    std::optional<coop::ui_d2d::IconId> icon;
    bool active = false;
    D2D1_POINT_2F origin{};
    coop::ui_d2d::PillMetrics metrics{};
    bool separator = false;

    bool segmented() const noexcept { return action == Action::FrameRate; }
    bool second(float x) const noexcept { return x >= origin.x + metrics.widthDip * 0.5f; }
    D2D1_RECT_F box() const noexcept {
        return {origin.x, origin.y, origin.x + metrics.widthDip, origin.y + metrics.heightDip};
    }
};

inline std::wstring timeLabel(int frame, int hz) {
    const int safeHz = std::max(1, hz);
    const int f = std::max(0, frame);
    wchar_t text[48]{};
    swprintf_s(text, L"%02d:%02d.%02d", f / safeHz / 60, (f / safeHz) % 60, (f % safeHz) * 100 / safeHz);
    return text;
}

inline std::wstring timeLabelMs(int64_t ms) {
    const int64_t clamped = std::max<int64_t>(0, ms);
    const int64_t totalSec = clamped / 1000;
    const int centi = int((clamped % 1000) / 10);
    wchar_t text[48]{};
    swprintf_s(text, L"%02lld:%02lld.%02d", totalSec / 60, totalSec % 60, centi);
    return text;
}

inline float decayAudioLevel(float curLevel, float incomingPeak, ULONGLONG& lastTick, ULONGLONG now) noexcept {
    const float dtMs = (lastTick && now > lastTick)
        ? float(std::min<ULONGLONG>(now - lastTick, 200ULL)) : 0.f;
    lastTick = now;
    const float decay = dtMs > 0.f ? std::pow(0.82f, std::clamp(dtMs, 1.f, 200.f) / 50.f) : 1.f;
    const float next = std::max(curLevel * decay, std::clamp(incomingPeak, 0.f, 1.f));
    return next < 0.005f ? 0.f : next;
}

struct StudioState {
    Source source;
    explicit StudioState(Source provider) : source(provider) {}
    virtual ~StudioState() = default;

    // Legacy fields preserved verbatim for hidden.cpp and bus/session compatibility.
    HWND hwnd = nullptr;
    ToolId owner = ToolId::Recorder;
    Stage stage = Stage::Setup;
    Audio audio = Audio::Off;
    float level = 0;
    ULONGLONG lastMeterTick = 0;
    std::unique_ptr<CaptureControl> control;
    const coop::ui_d2d::ThemeTokens* overrideTheme{};
    coop::ui_d2d::AppearanceSubscription subscription;
    coop::ui_d2d::AcrylicTooltipWindow tip;
    coop::ui_d2d::AcrylicSurface surface;
    Files files;
    Action destination = Action::None;
    fs::path exported, saved;
    bool keyboard = false;
    coop::ui_d2d::PillStyle style;
    Microsoft::WRL::ComPtr<IDWriteFactory> writer;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> choiceFonts[2];
    Microsoft::WRL::ComPtr<ID2D1Bitmap> preview;
    coop::ui_d2d::SvgIconCache icons;
    std::vector<Button> buttons;
    float width = 0, height = 0, scale = 1, viewHeight = 0;
    int hover = -1, pressed = -1, focus = 0, drag = 0, playhead = 0;
    bool stopping = false;
    RECT monitor{}, full{}, selection{};
    POINT anchor{};
    bool countdown = false, hoverSecond = false, pressedSecond = false;
    ULONGLONG deadline = 0;
    Edit edit;
    std::vector<float> bars, levels;
    std::atomic_int progress{};
    std::unique_ptr<Recording> clip, incoming;
    Pixels rendered, display;
    std::exception_ptr failure;
    std::jthread worker, speaker;
    std::stop_source recordStop{std::nostopstate};
    std::atomic_bool audioFailed = false;
    bool listen = false, cursorEnabled = true, captureExcluded = true, hiddenForCapture = false;
    bool playing = false, previewing = false, queued = false, retried = false;
    Renderer renderer;
    unsigned generation = 0;
    FrameClock clock;
    ULONGLONG started = 0;
    int initialFrame = 0;
    std::atomic_uint finished{};
    std::wstring notice, lastTitle;
    HWND selector{};

    // Phase 2/3 controller, preview/staging/thumb worker, overlays, and 3-tier editor fields.
    int displayW = 0, displayH = 0, previewBitmapW = 0, previewBitmapH = 0;
    uint64_t activePreviewToken = 0;
    uint64_t activeThumbToken = 0;
    Pixels thumbPixels;
    int thumbTileCount = 0, thumbTileW = 0, thumbTileH = 0, thumbSrcFrames = 0;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> thumbAtlas;
    int thumbAtlasW = 0, thumbAtlasH = 0;
    PreviewWorker previewWorker;
    D2DResourceCache d2dCache;
    RegionSelector regionSelector;
    CaptureBorderOverlay borderOverlay;
    AudioClock audioClock;
    std::jthread stagingWorker;
    std::atomic_bool stagingBusy{false}, stagingOk{false};
    unsigned stagingGeneration = 0;
    std::atomic_uint stagingFinished{0};
    std::unique_ptr<Recording> appendBaseClip;
    Edit appendBaseEdit;
    bool appendingTake = false;
    std::optional<PendingExport> pendingExport;
    ULONGLONG lastTitleTick = 0;
    DrawerTab activeDrawer = DrawerTab::None;
    EditorDrag editorDrag = EditorDrag::None;
    bool editorPlaced = false, editorPinned = false, formatMenuOpen = false, speedMenuOpen = false;
    bool hasUnsavedEdits = false, confirmingClose = false, exportedStale = true, syncingBorder = false;
    int selectedClipIndex = 0;
    float editorWidthDip = 860.f, editorPreviewHeightDip = 300.f;
    Action primaryExportAction = Action::Mp4;
    bool renamingTitle = false, editingSubtitle = false;
    std::wstring titleStem, titleDraft, subtitleDraft;
    size_t inlineCaret = 0;
    bool previewHovered = false;
    ULONGLONG toggleFeedbackTick = 0;
    bool toggleFeedbackPlayState = false;
    int hoverCustomZone = -1;
    D2D1_RECT_F previewStageBox{}, previewVideoBox{}, titleEditBox{}, subtitleEditBox{};
    D2D1_RECT_F hudIslandBox{}, popoverBox{}, speedMenuBox{}, canvasScaleSliderBox{};
    D2D1_RECT_F clipIslandBox{}, segBadgeBox{}, zoomHeaderBox{};
    D2D1_RECT_F timelineRulerBox{}, timelineWaveBox{}, timelineZoomBox{};
    D2D1_RECT_F zoomSliderBox{}, insetSliderBox{}, formatMenuBox{};
    std::vector<D2D1_RECT_F> swatchBoxes, formatItemBoxes, keyframeBoxes, speedItemBoxes, segmentBoxes;
    std::vector<int> segmentClipIndices;
    std::vector<ZoomBarItem> zoomBarItems;
    std::vector<EditSnapshot> undoStack, redoStack;
    EditSnapshot dragBeforeSnapshot;
    bool dragMutated = false;

    bool timerBar() const noexcept {
        return stage == Stage::Recording || stage == Stage::Stopping ||
               stage == Stage::Export || stage == Stage::Countdown;
    }

    float frameX(int frame) const noexcept {
        const int len = std::max(1, edit.length());
        return 18.f + (width - 36.f) * float(frame) / float(len);
    }

    int hit(float x, float y) const noexcept {
        for (int i = 0; i < int(buttons.size()); ++i) {
            const auto& b = buttons[i];
            if (x >= b.origin.x && y >= b.origin.y &&
                x < b.origin.x + b.metrics.widthDip &&
                y < b.origin.y + b.metrics.heightDip) return i;
        }
        return -1;
    }

    void pushUndo() {
        if (undoStack.size() >= 64) undoStack.erase(undoStack.begin());
        undoStack.push_back(EditSnapshot{edit, playhead, selectedClipIndex});
        redoStack.clear();
        hasUnsavedEdits = true;
        exportedStale = true;
        confirmingClose = false;
    }

    bool undo() {
        if (undoStack.empty()) return false;
        redoStack.push_back(EditSnapshot{edit, playhead, selectedClipIndex});
        auto snap = std::move(undoStack.back());
        undoStack.pop_back();
        edit = std::move(snap.edit);
        playhead = std::clamp(snap.playhead, edit.first, std::max(edit.first, edit.end - 1));
        selectedClipIndex = snap.selectedClipIndex;
        if (selectedClipIndex < 0 || selectedClipIndex >= int(edit.clips.size()) ||
            edit.clips[size_t(selectedClipIndex)].deleted) {
            selectedClipIndex = std::max(0, edit.clipIndexAtOutput(playhead));
        }
        bars.clear();
        levels.clear();
        hasUnsavedEdits = true;
        exportedStale = true;
        confirmingClose = false;
        return true;
    }

    bool redo() {
        if (redoStack.empty()) return false;
        undoStack.push_back(EditSnapshot{edit, playhead, selectedClipIndex});
        auto snap = std::move(redoStack.back());
        redoStack.pop_back();
        edit = std::move(snap.edit);
        playhead = std::clamp(snap.playhead, edit.first, std::max(edit.first, edit.end - 1));
        selectedClipIndex = snap.selectedClipIndex;
        if (selectedClipIndex < 0 || selectedClipIndex >= int(edit.clips.size()) ||
            edit.clips[size_t(selectedClipIndex)].deleted) {
            selectedClipIndex = std::max(0, edit.clipIndexAtOutput(playhead));
        }
        bars.clear();
        levels.clear();
        hasUnsavedEdits = true;
        exportedStale = true;
        confirmingClose = false;
        return true;
    }

    virtual const coop::ui_d2d::ThemeTokens& currentTheme() const = 0;
    virtual void doInvalidate() const = 0;
    virtual void doAct(Action a) = 0;
    virtual void doRequestPreview(bool resetDec = false) = 0;
    virtual void doPause() = 0;
    virtual void doDialog(Action a) = 0;
    virtual void doAccept(fs::path p = {}) = 0;
    virtual void doDismiss() = 0;
    virtual void doTooltip(int btnIdx, bool deferred = true) = 0;
    virtual void doUpdateTitle(bool force = false) = 0;
    virtual void doApplyPinTopmost() = 0;
    virtual void doMinimize() = 0;
    virtual void doWaitStagingReady() = 0;
    virtual fs::path doCacheDir() const { return {}; }
    virtual void doRequestThumbStrip() {}
};

} // namespace coop::capture_studio
