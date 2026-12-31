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
#include <array>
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
    None, Record, Region, Countdown, Skip, SystemAudio, Microphone, Cursor, Listen, Zoom, Tilt, Canvas,
    Stop, Close, Srt, Mp4, Gif, Webp, Cancel, Play, Pause, Split, Delete, Reset,
    Speed, Factor, SaveSrt, ChatGif, Hevc, WebM, Parent, Accept, FrameRate,
    StepBack, StepFwd, Undo, Redo, CopyClip, OpenFolder, ExportMenu, ChoosePath,
    PinTop, MinimizeWin, ToggleDrawerClip, ToggleDrawerCamera, ToggleDrawerCanvas,
    ToggleDrawerSub, Speed05, Speed10, Speed15, Speed20, AppendRecord, ToggleRipples,
    AspectAuto, Aspect16x9, Aspect9x16, Aspect1x1, Aspect4x3, Aspect3x4, Aspect21x9, AspectApply,
    ChooseBg, PasteBg, ResetCanvas, ToggleSrtOverlay, ClearSrt,
    ToggleDrawerAspect, TrimHead, TrimTail, SpeedMenu,
    ZoomPresetGentle, ZoomPresetStd, ZoomPresetClose, NoBackground
};

enum class Stage { Setup, Selecting, Countdown, Recording, Stopping, Editor, Export, Files };
enum class DrawerTab : uint8_t { None = 0, Clip, Camera, Canvas, Subtitle, Aspect };
enum class EditorDrag : uint8_t { None = 0, TrimLeft, TrimRight, Scrub, ZoomSlider, InsetSlider, CanvasScaleSlider, BlurSlider };

inline constexpr int kGradientCount = 8, kNoBackground = 8, kImageBackground = 9;
inline constexpr int kAspectCustom = 7;
static_assert(int(Action::AspectApply) - int(Action::AspectAuto) == kAspectCustom);
inline constexpr UINT kAspectBlinkMs = 500;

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
    Microsoft::WRL::ComPtr<IDWriteTextLayout> drawLayout;
    float drawTextW = 0.f;
    float drawTextH = 0.f;

    bool segmented() const noexcept { return action == Action::FrameRate; }
    bool audioToggle() const noexcept { return action == Action::SystemAudio || action == Action::Microphone; }
    bool second(float x) const noexcept { return x >= origin.x + metrics.widthDip * 0.5f; }
    D2D1_RECT_F box() const noexcept {
        return {origin.x, origin.y, origin.x + metrics.widthDip, origin.y + metrics.heightDip};
    }
};

// Keep the recorder's Audio value as the only persistent source of truth.
struct AudioSources {
    bool loopback, mic;
    explicit AudioSources(Audio initial)
        : loopback(initial == Audio::Loopback || initial == Audio::Both),
          mic(initial == Audio::Microphone || initial == Audio::Both) {}
    Audio mode() const noexcept {
        if (loopback) return mic ? Audio::Both : Audio::Loopback;
        return mic ? Audio::Microphone : Audio::Off;
    }
    void sync(Button& b) const {
        if (b.action == Action::SystemAudio) {
            b.active = loopback;
            b.icon = loopback ? coop::ui_d2d::IconId::ActSpeaker : coop::ui_d2d::IconId::ActSpeakerMute;
            b.label = tr(loopback ? Sid::SystemAudioOn : Sid::SystemAudioOff);
        } else if (b.action == Action::Microphone) {
            b.active = mic;
            b.icon = mic ? coop::ui_d2d::IconId::ActMic : coop::ui_d2d::IconId::ActMicMute;
            b.label = tr(mic ? Sid::MicrophoneOn : Sid::MicrophoneOff);
        }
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
    Microsoft::WRL::ComPtr<ID2D1Bitmap> backgroundThumb;
    uint64_t backgroundThumbId = 0;
    coop::ui_d2d::SvgIconCache icons;
    bool setupRtl = false;
    float timerRight = 172.f;
    std::vector<Button> buttons;
    float width = 0, height = 0, scale = 1, viewHeight = 0;
    int hover = -1, pressed = -1, focus = 0, drag = 0, playhead = 0;
    bool stopping = false;
    RECT monitor{}, full{}, selection{};
    struct SetupPlacement {
        RECT region;
        POINT origin;
    };
    std::optional<SetupPlacement> lockedSetup;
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
    int aspectFocus = -1;
    bool replaceAspectDigits = false, aspectCaretVisible = false;
    std::array<std::wstring, 2> aspectDraft;
    std::array<D2D1_RECT_F, 2> aspectBoxes{};
    D2D1_RECT_F blurSliderBox{}, imageStatusBox{}, timecodeBox{};
    bool customBackgroundActive() const noexcept { return edit.canvas && edit.useCustomBg && edit.customBg; }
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

    void toggleAudio(Action action) {
        AudioSources sources(audio);
        if (action == Action::SystemAudio) sources.loopback = !sources.loopback;
        else if (action == Action::Microphone) sources.mic = !sources.mic;
        else return;
        audio = sources.mode();
        // Fixed hit boxes let us preserve even a manually dragged toolbar's position.
        for (auto& b : buttons) if (b.action == action) sources.sync(b);
    }

    HRESULT arrangeBar(float limit) {
        const auto& tokens = currentTheme();
        setupRtl = stage == Stage::Setup && currentStudioLang() == StudioLang::ArSA;
        width = stage == Stage::Files ? std::min(limit, 560.f) : 0.f;
        if (timerBar()) {
            const auto lang = currentStudioLang();
            timerRight = lang == StudioLang::ZhCN || lang == StudioLang::ZhTW ? 172.f : 252.f;
        }
        float x = timerBar() ? timerRight + 12.f : 10.f, y = timerBar() ? 7.f : 10.f, row = 0.f;
        constexpr float toggleSize = 36.f, gap = 6.f;
        for (auto& b : buttons) {
            if (b.separator) x += gap;
            if (b.audioToggle()) {
                AudioSources{audio}.sync(b);
                b.metrics.widthDip = toggleSize;
            } else if (b.segmented()) {
                b.metrics.widthDip = 132.f; // Fixed choice cells, not a measured text pill.
            } else {
                if (!writer) return E_INVALIDARG;
                const float dpi = style.dpiScale > 0.1f ? style.dpiScale : 1.0f;
                const auto snap = [dpi](float dip) noexcept { return std::ceil(dip * dpi) / dpi; };
                coop::ui_d2d::PillMetrics m{};
                m.hasIcon = b.icon.has_value();
                m.hasLabel = !b.label.empty();
                float labelW = 0.f, labelH = 0.f;
                if (m.hasLabel) {
                    IDWriteTextFormat* fmt = nullptr;
                    HRESULT hr = d2dCache.ensureBarFormat(writer.Get(), tokens, b.label, style.labelFontSizeDip, true, &fmt);
                    if (FAILED(hr)) return hr;
                    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
                    hr = writer->CreateTextLayout(b.label.data(), static_cast<UINT32>(b.label.size()), fmt, 100000.f, 10000.f, &layout);
                    if (FAILED(hr)) return hr;
                    d2dCache.applyTabular(writer.Get(), layout.Get(), static_cast<UINT32>(b.label.size()));
                    DWRITE_TEXT_METRICS tm{};
                    hr = layout->GetMetrics(&tm);
                    if (FAILED(hr)) return hr;
                    labelW = snap(tm.widthIncludingTrailingWhitespace);
                    labelH = snap(tm.height);
                    m.labelTextWidthDip = labelW;
                    m.labelTextHeightDip = labelH;
                    m.labelLineCount = tm.lineCount;
                    m.didWrap = tm.lineCount > 1u;
                }
                const float contentH = std::max(m.hasIcon ? style.iconSizeDip : 0.f, labelH);
                const float totalH = snap(std::max(style.minHeightDip, contentH + style.paddingVerticalDip * 2.f));
                float lx = style.paddingLeftDip;
                if (m.hasIcon) {
                    const float iy = (totalH - style.iconSizeDip) * 0.5f;
                    m.iconRect = D2D1::RectF(lx, iy, lx + style.iconSizeDip, iy + style.iconSizeDip);
                    lx += style.iconSizeDip;
                }
                if (m.hasLabel) {
                    if (m.hasIcon) lx += style.iconLabelGapDip;
                    const float ly = (totalH - labelH) * 0.5f;
                    m.labelRect = D2D1::RectF(lx, ly, lx + labelW, ly + labelH);
                    lx += labelW;
                }
                m.widthDip = std::max(36.f, snap(lx + style.paddingRightDip));
                m.heightDip = totalH;
                m.exceedsMaxWidth = style.maxWidthDip > 0.f && m.widthDip > style.maxWidthDip;
                b.metrics = std::move(m);
                b.drawLayout.Reset();
                b.drawTextW = b.drawTextH = 0.f;
            }
            b.metrics.heightDip = stage == Stage::Setup ? toggleSize : 34.f;
            // Wrap the two audio controls together, regardless of the tooltip language.
            const float needed = b.metrics.widthDip + (b.action == Action::SystemAudio ? gap + toggleSize : 0.f);
            if (x > 10.f && x + needed + 10.f > limit) {
                y += std::max(row, 34.f) + gap;
                row = 0.f;
                x = 10.f;
                b.separator = false;
            }
            b.origin = {x, y}; row = std::max(row, b.metrics.heightDip); x += b.metrics.widthDip + gap;
            width = std::max(width, x + 4.f);
        }
        width = std::max(width, 260.f);
        if (setupRtl) {
            for (auto& b : buttons) b.origin.x = width - b.box().right;
        }
        height = stage == Stage::Files ? 350.f : timerBar() ? y + row + 7.f : y + row + 38.f;
        focus = buttons.empty() ? 0 : std::clamp(focus, 0, int(buttons.size()) - 1);
        // Record is the default keyboard action, regardless of its visual position.
        if (stage == Stage::Setup && !buttons.empty())
            std::rotate(buttons.begin(), buttons.end() - 1, buttons.end());
        return S_OK;
    }

    POINT barOrigin(const std::vector<coop::ui_d2d::MonitorWorkArea>& screens,
                    const coop::ui_d2d::MonitorWorkArea* screen,
                    const coop::ui_d2d::HudPlacementRequest& request, int barW, int barH) {
        if (!lockedSetup) {
            const auto pos = coop::ui_d2d::HudAvoidanceEngine::ComputePlacement(screens, request).hudRectPx;
            const POINT origin{LONG(pos.left), LONG(pos.top)};
            if (stage == Stage::Setup && screen) lockedSetup = SetupPlacement{monitor, origin};
            return origin;
        }
        // Apply overflow corrections to this layout only, preserving the original anchor.
        POINT origin = lockedSetup->origin;
        if (screen) {
            const auto& work = screen->workAreaPx;
            if (origin.x + barW > work.right)
                origin.x = std::max(LONG(std::ceil(work.left)), LONG(std::floor(work.right)) - barW);
            if (origin.y + barH > work.bottom)
                origin.y = std::max(LONG(std::ceil(work.top)), LONG(std::floor(work.bottom)) - barH);
        }
        return origin;
    }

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

bool editorHandleCanvasAction(StudioState& s, Action action);
void editorDropBackground(StudioState& s, WPARAM drop);

} // namespace coop::capture_studio
