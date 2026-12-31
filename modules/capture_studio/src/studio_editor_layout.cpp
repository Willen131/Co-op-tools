// Purpose: Single-column 3-tier editor layout, 0px-jitter sizing, popovers, and clipboard actions
// Entry: editorResetSession, editorRebuildControls, editorSyncWindowSize, editorCopyOutputFile
// Layer: L4 capture_studio
// Thread: Host UI thread only
// Ownership: Stateless routines operating on caller-owned StudioState
// License: GPL-3.0
#include "studio_editor.h"
#include "studio_state.h"
#include "studio_i18n.h"
#include <coop/foundation.h>

#include <coop/ui_d2d/HudAvoidanceEngine.h>
#include <imm.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>

namespace coop::capture_studio {
namespace {

using namespace coop::ui_d2d;
using Microsoft::WRL::ComPtr;

constexpr float kPlaySlotSpan = 30.f;
constexpr float kStepSlotSpan = 22.f;
constexpr float kCtrlSlotH = 26.f;
constexpr float kChromeSlotSpan = 28.f;
constexpr float kChevronSpan = 24.f;

thread_local std::wstring gInlineComposition;

PillMetrics measureItem(StudioState& s, std::optional<IconId> icon, std::wstring_view text,
                        float maxSpan = 0.f, float minSpan = 28.f, float heightDip = kCtrlSlotH) {
    PillStyle st = s.style;
    st.paddingLeftDip = st.paddingRightDip = text.empty() ? 5.f : 8.f;
    st.paddingVerticalDip = 3.f;
    st.minHeightDip = heightDip;
    st.iconSizeDip = 14.f;
    st.iconLabelGapDip = 4.f;
    st.labelFontSizeDip = 12.f;
    st.maxWidthDip = maxSpan;
    st.trimLabel = maxSpan > 0.f;
    PillMetrics m{};
    if (s.writer && SUCCEEDED(MeasureDynamicPill(s.writer.Get(), {icon, text, {}}, st, s.currentTheme(), &m)))
        m.widthDip = std::max(minSpan, m.widthDip);
    else
        m.widthDip = std::max(minSpan, float(text.size()) * 7.2f + (icon ? 22.f : 14.f));
    if (maxSpan > 0.f) m.widthDip = std::min(maxSpan, m.widthDip);
    m.heightDip = heightDip;
    return m;
}

float measureTextSpan(StudioState& s, std::wstring_view text, float fontSizeDip = 12.f) {
    if (text.empty()) return 0.f;
    if (s.writer) {
        s.d2dCache.ensureFormats(s.writer.Get(), s.currentTheme());
        IDWriteTextFormat* fmt = fontSizeDip <= 11.6f ? s.d2dCache.ui11_5.Get() : s.d2dCache.ui12.Get();
        ComPtr<IDWriteTextLayout> layout;
        if (fmt && SUCCEEDED(s.writer->CreateTextLayout(text.data(), UINT32(text.size()), fmt, 2000.f, 28.f, &layout))) {
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(layout->GetMetrics(&tm))) return std::ceil(tm.widthIncludingTrailingWhitespace);
        }
    }
    float approx = 0.f;
    for (wchar_t ch : text) approx += (ch > 0x7f) ? (fontSizeDip * 1.02f) : (fontSizeDip * 0.58f);
    return std::ceil(approx);
}

std::wstring formatFactorText(double factor) {
    wchar_t b[24]{};
    swprintf_s(b, L"%.2f×", factor);
    return b;
}

std::wstring formatSpeedText(const Segment& seg) {
    const int n = seg.num(), d = seg.den();
    return (n == 1 && d == 2) ? L"0.5×" : (n == 3 && d == 2) ? L"1.5×" : (n == 2 && d == 1) ? L"2.0×" : L"1.0×";
}

Sid swatchNameSid(int themeIdx) noexcept {
    constexpr std::array<Sid, 8> kNames{{
        Sid::Swatch0, Sid::Swatch1, Sid::Swatch2, Sid::Swatch3,
        Sid::Swatch4, Sid::Swatch5, Sid::Swatch6, Sid::Swatch7,
    }};
    return kNames[unsigned(themeIdx) % kNames.size()];
}

std::wstring hudSummaryCaption(const StudioState& s, DrawerTab tab) {
    if (tab == DrawerTab::Camera) {
        std::wstring out(tr(Sid::TabCamera));
        out += s.edit.zoom ? (L" " + formatFactorText(s.edit.factor)) : (L" · " + std::wstring(tr(Sid::StateOff)));
        return out;
    }
    if (tab == DrawerTab::Canvas) {
        std::wstring out(tr(Sid::BgPillLabel));
        out += L" · ";
        out += tr(!s.edit.canvas ? Sid::StateOff : s.customBackgroundActive() ? Sid::Custom : swatchNameSid(s.edit.theme));
        return out;
    }
    if (tab == DrawerTab::Aspect) {
        std::wstring out(tr(Sid::AspectPillLabel));
        out += L" · ";
        constexpr std::wstring_view ratios[]{L"", L"16:9", L"9:16", L"1:1", L"4:3", L"3:4", L"21:9"};
        if (s.edit.aspectMode == kAspectCustom) {
            const auto& e = s.edit;
            const bool pixels = e.customAspectW >= 240 && e.customAspectH >= 240;
            const auto [w, h] = e.outputDimensions(s.clip->width, s.clip->height);
            const auto value = std::to_wstring(pixels ? w : e.customAspectW) + (pixels ? L"×" : L":") +
                               std::to_wstring(pixels ? h : e.customAspectH);
            if (s.width < 680.f) return value;
            out += value;
        } else out += s.edit.aspectMode > 0 && s.edit.aspectMode < kAspectCustom
                    ? ratios[s.edit.aspectMode] : tr(Sid::AspectAuto);
        return out;
    }
    std::wstring out(tr(Sid::TabSubtitle));
    const bool on = s.edit.subtitlesEnabled && !s.edit.cues.empty();
    out += L" · " + std::wstring(tr(on ? Sid::StateOn : Sid::StateOff));
    return out;
}

} // namespace

bool isTextInputActive(const StudioState& s) noexcept {
    return s.stage == Stage::Files || s.renamingTitle || s.editingSubtitle || s.aspectFocus >= 0;
}

bool editorAnyFloatingOpen(const StudioState& s) noexcept {
    return s.formatMenuOpen || s.speedMenuOpen || s.activeDrawer != DrawerTab::None;
}

void editorCloseFloatingOverlays(StudioState& s) noexcept {
    s.aspectFocus = -1;
    s.formatMenuOpen = false;
    s.speedMenuOpen = false;
    s.activeDrawer = DrawerTab::None;
}

int editorSyncSelectedClip(StudioState& s) noexcept {
    const int atPh = s.edit.clipIndexAtOutput(s.playhead);
    if (atPh >= 0 && atPh < int(s.edit.clips.size()) && !s.edit.clips[size_t(atPh)].deleted) {
        s.selectedClipIndex = atPh;
        return atPh;
    }
    if (s.selectedClipIndex >= 0 && s.selectedClipIndex < int(s.edit.clips.size()) &&
        !s.edit.clips[size_t(s.selectedClipIndex)].deleted) {
        return s.selectedClipIndex;
    }
    for (int i = 0; i < int(s.edit.clips.size()); ++i) {
        if (!s.edit.clips[size_t(i)].deleted && s.edit.clips[size_t(i)].size() > 0) {
            s.selectedClipIndex = i;
            return i;
        }
    }
    s.selectedClipIndex = 0;
    return 0;
}

bool editorPtIn(const D2D1_RECT_F& r, float x, float y) noexcept {
    return r.right > r.left && r.bottom > r.top && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

int editorHitButton(const StudioState& s, float x, float y) noexcept {
    for (int i = 0; i < int(s.buttons.size()); ++i) {
        if (editorPtIn(s.buttons[size_t(i)].box(), x, y)) return i;
    }
    return -1;
}

bool editorValidFilenameChar(wchar_t ch) noexcept {
    return ch >= 32 && ch != 127 && std::wstring_view(L"<>:\"/\\|?*").find(ch) == std::wstring_view::npos;
}

std::wstring editorSanitizeSingleLine(std::wstring_view raw, bool filenameMode) {
    std::wstring out;
    out.reserve(raw.size());
    for (wchar_t ch : raw) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t') {
            if (!filenameMode && !out.empty() && out.back() != L' ') out.push_back(L' ');
        } else if (filenameMode ? editorValidFilenameChar(ch) : (ch >= 32 && ch != 127)) {
            out.push_back(ch);
        }
    }
    return out;
}

size_t editorClampCaret(const std::wstring& t, size_t p) noexcept {
    if (p > t.size()) p = t.size();
    return (p > 0 && p < t.size() && IS_LOW_SURROGATE(t[p]) && IS_HIGH_SURROGATE(t[p - 1])) ? p - 1 : p;
}

size_t editorPrevCluster(const std::wstring& t, size_t p) noexcept {
    p = editorClampCaret(t, p);
    if (!p) return 0;
    --p;
    return (p > 0 && IS_LOW_SURROGATE(t[p]) && IS_HIGH_SURROGATE(t[p - 1])) ? p - 1 : p;
}

size_t editorNextCluster(const std::wstring& t, size_t p) noexcept {
    p = editorClampCaret(t, p);
    if (p >= t.size()) return t.size();
    ++p;
    return (p < t.size() && IS_LOW_SURROGATE(t[p]) && IS_HIGH_SURROGATE(t[p - 1])) ? p + 1 : p;
}

void editorSetScopedIme(HWND hwnd, bool enabled) noexcept {
    if (!hwnd) return;
    if (!enabled) {
        if (HIMC im = ImmGetContext(hwnd)) {
            ImmNotifyIME(im, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            ImmReleaseContext(hwnd, im);
        }
        gInlineComposition.clear();
    }
    ImmAssociateContextEx(hwnd, nullptr, enabled ? IACE_DEFAULT : 0);
}

std::wstring_view editorImeComposition() noexcept { return gInlineComposition; }
std::wstring& editorInlineCompositionRef() noexcept { return gInlineComposition; }

float editorFrameX(const StudioState& s, int frame) noexcept {
    const int len = std::max(1, s.edit.length());
    const float span = std::max(1.f, s.width - 2.f * kEditorTimelineMargin);
    return kEditorTimelineMargin + span * float(std::clamp(frame, 0, len)) / float(len);
}

int editorXToFrame(const StudioState& s, float x) noexcept {
    const int len = std::max(1, s.edit.length());
    const float span = std::max(1.f, s.width - 2.f * kEditorTimelineMargin);
    const int f = int(std::lround((x - kEditorTimelineMargin) * float(len) / span));
    return std::clamp(f, 0, len);
}

std::wstring editorTimeText(int frame, int hz) {
    const int rateHz = std::max(1, hz);
    const int safe = std::max(0, frame);
    wchar_t text[48]{};
    swprintf_s(text, L"%02d:%02d.%02d", safe / rateHz / 60, safe / rateHz % 60, safe % rateHz * 100 / rateHz);
    return text;
}

std::wstring editorSecondsText(int frames, int hz) {
    const double sec = double(std::max(0, frames)) / double(std::max(1, hz));
    wchar_t buf[32]{};
    swprintf_s(buf, L"%.1fs", sec);
    return buf;
}

std::wstring editorSegmentBadgeText(const StudioState& s) {
    const int hz = std::max(1, s.edit.frameRate);
    int activeTotal = 0;
    int selectedOneBased = 1;
    int selectedFrames = std::max(1, s.edit.end - s.edit.first);
    for (int i = 0; i < int(s.edit.clips.size()); ++i) {
        const auto& c = s.edit.clips[size_t(i)];
        if (c.deleted || c.size() <= 0) continue;
        ++activeTotal;
        if (i == s.selectedClipIndex) {
            selectedOneBased = activeTotal;
            selectedFrames = c.size();
        }
    }
    if (activeTotal <= 1) {
        return std::wstring(tr(Sid::WholeSegment)) + L" · " + editorSecondsText(std::max(1, s.edit.end - s.edit.first), hz);
    }
    const auto lang = currentStudioLang();
    const std::wstring dur = editorSecondsText(selectedFrames, hz);
    if (lang == StudioLang::ZhCN || lang == StudioLang::ZhTW) {
        return std::wstring(tr(Sid::SelectedSegment)) + L"：" + std::wstring(tr(Sid::SegPrefix)) + L" " +
               std::to_wstring(selectedOneBased) + L"/" + std::to_wstring(activeTotal) + L" " +
               std::wstring(tr(Sid::SegUnit)) + L" (" + dur + L")";
    }
    return std::wstring(tr(Sid::SelectedSegment)) + L": " + std::wstring(tr(Sid::SegPrefix)) + L" " +
           std::to_wstring(selectedOneBased) + L"/" + std::to_wstring(activeTotal) + L" (" + dur + L")";
}

std::wstring editorSegmentTagText(int oneBasedIndex, bool current) {
    const auto lang = currentStudioLang();
    std::wstring core;
    if (lang == StudioLang::ZhCN || lang == StudioLang::ZhTW) {
        core = std::wstring(tr(Sid::SegPrefix)) + L" " + std::to_wstring(oneBasedIndex) + L" " + std::wstring(tr(Sid::SegUnit));
        return current ? (std::wstring(tr(Sid::CurrentSegment)) + L"：" + core) : core;
    }
    core = std::wstring(tr(Sid::SegPrefix)) + L" " + std::to_wstring(oneBasedIndex);
    return current ? (std::wstring(tr(Sid::CurrentSegment)) + L": " + core) : core;
}

std::wstring editorFormatSizeText(const StudioState& s, Action formatAction) {
    if (!s.clip || formatAction == Action::ChoosePath) return {};
    if (formatAction == Action::SaveSrt) {
        const double kb = std::max(1.0, double(s.edit.subtitles().size()) / 1024.0);
        wchar_t buf[24]{};
        swprintf_s(buf, L"~%.0f KB", kb);
        return buf;
    }
    const int hz = std::max(1, s.edit.frameRate);
    const double sec = std::max(0.1, double(std::max(1, s.edit.end - s.edit.first)) / double(hz));
    const auto [ow, oh] = s.edit.outputDimensions(s.clip->width, s.clip->height);
    const double mpix = std::max(0.05, double(ow) * double(oh) / 1000000.0);
    const double fpsScale = 0.65 + 0.35 * (double(hz) / 30.0);
    const double audioMbps = (s.clip->audio && s.listen) ? 0.128 : 0.0;
    const double mp4Mb = (std::max(1.1, mpix * 2.35 * fpsScale) + audioMbps) * sec / 8.0;
    double estMb = mp4Mb;
    if (formatAction == Action::Hevc) estMb = mp4Mb * 0.62;
    else if (formatAction == Action::WebM) estMb = mp4Mb * 0.74;
    else if (formatAction == Action::ChatGif) estMb = std::min(9.6, std::max(0.18, sec * 0.42));
    else if (formatAction == Action::Gif) estMb = std::max(0.35, mpix * 1.45 * sec);
    else if (formatAction == Action::Webp) estMb = std::max(0.22, mpix * 0.80 * sec);
    wchar_t buf[24]{};
    if (estMb < 0.1) swprintf_s(buf, L"~%.0f KB", std::max(12.0, estMb * 1024.0));
    else swprintf_s(buf, L"~%.1f MB", estMb);
    return buf;
}

bool editorButtonDisabled(const StudioState& s, Action action) noexcept {
    switch (action) {
    case Action::Listen: return !s.clip || !s.clip->audio;
    case Action::Undo: return s.undoStack.empty();
    case Action::Redo: return s.redoStack.empty();
    case Action::Delete: return s.edit.clips.size() <= 1 || s.edit.activeCount() <= 1;
    case Action::SaveSrt:
    case Action::ClearSrt: return s.edit.cues.empty();
    case Action::Tilt: return !s.edit.zoom;
    default: return false;
    }
}

std::vector<FormatMenuEntry> editorFormatEntries(const StudioState& s) {
    std::vector<FormatMenuEntry> items = {
        {Action::Mp4, Sid::FmtMp4, Sid::FmtMp4Desc, true},
        {Action::Hevc, Sid::FmtHevc, Sid::FmtHevcDesc, true},
        {Action::WebM, Sid::FmtWebm, Sid::FmtWebmDesc, true},
        {Action::ChatGif, Sid::FmtChatGif, Sid::FmtChatGifDesc, true},
        {Action::Gif, Sid::FmtHdGif, Sid::FmtHdGifDesc, true},
        {Action::Webp, Sid::FmtWebp, Sid::FmtWebpDesc, true},
    };
    if (!s.edit.cues.empty()) items.push_back({Action::SaveSrt, Sid::FmtSrt, Sid::FmtSrtDesc, true});
    items.push_back({Action::ChoosePath, Sid::ChoosePath, Sid::ChoosePath, true});
    return items;
}

namespace {

void rebuildWaveformBars(StudioState& s) {
    if (!s.clip) return;
    const size_t columns = std::max<size_t>(1, size_t(std::max(3.f, s.width - 2.f * kEditorTimelineMargin) / 3.f));
    if (s.bars.size() == columns && s.levels.size() == columns) return;
    const int totalOut = std::max(1, s.edit.length());
    std::vector<float> peaks, energy;
    peaks.reserve(size_t(totalOut));
    energy.reserve(size_t(totalOut));
    const size_t peakCount = s.clip->peaks.size();
    const size_t rmsCount = s.clip->rms.size();
    for (const auto& seg : s.edit.clips) {
        if (seg.deleted || seg.end <= seg.begin) continue;
        const int segOut = seg.size();
        const int64_t num = seg.num(), den = seg.den();
        for (int k = 0; k < segOut; ++k) {
            const int srcStart = seg.begin + int((int64_t(k) * num) / den);
            const int srcStop = std::min(seg.end, std::max(srcStart + 1, seg.begin + int(((int64_t(k + 1) * num) + den - 1) / den)));
            float peakVal = 0.f, rmsSum = 0.f;
            int rmsSamples = 0;
            for (int f = srcStart; f < srcStop; ++f) {
                if (f >= 0 && size_t(f) < peakCount) peakVal = std::max(peakVal, s.clip->peaks[size_t(f)]);
                if (s.clip->audio && f >= 0 && size_t(f) < rmsCount) {
                    const float r = s.clip->rms[size_t(f)];
                    rmsSum += r * r;
                    ++rmsSamples;
                }
            }
            peaks.push_back(peakVal);
            energy.push_back(rmsSamples > 0 ? std::sqrt(rmsSum / float(rmsSamples)) : 0.f);
        }
    }
    if (peaks.empty()) { s.bars.assign(columns, 0.f); s.levels.assign(columns, 0.f); return; }
    s.bars = waveform(peaks, columns);
    s.levels = waveform(energy, columns);
}

} // namespace

void editorResetSession(StudioState& s, const fs::path& autoSaveTarget) {
    gInlineComposition.clear();
    s.activeDrawer = DrawerTab::None;
    s.editorDrag = EditorDrag::None;
    s.editorPlaced = s.editorPinned = s.formatMenuOpen = s.speedMenuOpen = false;
    s.hasUnsavedEdits = s.confirmingClose = s.renamingTitle = s.editingSubtitle = false;
    s.previewHovered = s.toggleFeedbackPlayState = s.dragMutated = false;
    s.exportedStale = true;
    s.selectedClipIndex = 0;
    s.primaryExportAction = Action::Mp4;
    s.edit.subtitlesEnabled = !s.edit.cues.empty();
    s.titleStem = autoSaveTarget.empty() ? L"recording" : autoSaveTarget.stem().wstring();
    s.titleDraft.clear();
    s.subtitleDraft.clear();
    s.aspectFocus = -1;
    s.inlineCaret = 0;
    s.toggleFeedbackTick = 0;
    s.hoverCustomZone = s.hover = s.pressed = -1;
    s.focus = kEditorPlayButtonIndex;
    s.drag = 0;
    s.undoStack.clear();
    s.redoStack.clear();
    s.bars.clear();
    s.levels.clear();
    s.swatchBoxes.clear();
    s.formatItemBoxes.clear();
    s.speedItemBoxes.clear();
    s.keyframeBoxes.clear();
    s.segmentBoxes.clear();
    s.segmentClipIndices.clear();
    s.zoomBarItems.clear();
    s.previewStageBox = s.previewVideoBox = s.titleEditBox = s.subtitleEditBox = {};
    s.hudIslandBox = s.popoverBox = s.speedMenuBox = s.canvasScaleSliderBox = {};
    s.clipIslandBox = s.segBadgeBox = s.zoomHeaderBox = {};
    s.timelineRulerBox = s.timelineWaveBox = s.timelineZoomBox = {};
    s.zoomSliderBox = s.insetSliderBox = s.formatMenuBox = {};
}

namespace {

void buildTimelineSubtracks(StudioState& s) {
    // Exact bottom-up vertical coordinates inside fixed Tier 3 (148 DIP):
    // Upper bar: [s.height - 148, s.height - 110] (38 DIP)
    // Ruler:     [s.height - 110, s.height - 92]  (18 DIP)
    // Filmstrip: [s.height - 92,  s.height - 50]  (42 DIP; y = height - 68 hits centered!)
    // Zoom head: [s.height - 46,  s.height - 30]  (16 DIP)
    // Zoom bars: [s.height - 30,  s.height - 8]   (22 DIP)
    s.timelineRulerBox = {kEditorTimelineMargin, s.height - 110.f, s.width - kEditorTimelineMargin, s.height - 92.f};
    s.timelineWaveBox = {kEditorTimelineMargin, s.height - 92.f, s.width - kEditorTimelineMargin, s.height - 50.f};
    s.zoomHeaderBox = {kEditorTimelineMargin, s.height - 46.f, s.width - kEditorTimelineMargin, s.height - 30.f};
    s.timelineZoomBox = {kEditorTimelineMargin, s.height - 30.f, s.width - kEditorTimelineMargin, s.height - 8.f};

    // Active clip segment boxes with 5.f DIP physical cut gaps when clips.size() >= 2.
    s.segmentBoxes.clear();
    s.segmentClipIndices.clear();
    const int activeTotal = s.edit.activeCount();
    int activeSeen = 0;
    int offset = 0;
    for (int i = 0; i < int(s.edit.clips.size()); ++i) {
        const auto& c = s.edit.clips[size_t(i)];
        if (c.deleted || c.size() <= 0) continue;
        const float rawL = editorFrameX(s, offset);
        const float rawR = editorFrameX(s, offset + c.size());
        float visL = rawL;
        float visR = rawR;
        if (activeTotal >= 2) {
            const float halfGap = std::min(kEditorClipGap * 0.5f, std::max(0.f, (rawR - rawL) * 0.22f));
            if (activeSeen > 0) visL += halfGap;
            if (activeSeen + 1 < activeTotal) visR -= halfGap;
        }
        s.segmentBoxes.push_back({visL, s.timelineWaveBox.top, std::max(visL + 2.f, visR), s.timelineWaveBox.bottom});
        s.segmentClipIndices.push_back(i);
        ++activeSeen;
        offset += c.size();
    }

    // Always-visible Auto-Zoom click interval bars (clustered within 0.5s, ~1.8s hold).
    s.zoomBarItems.clear();
    s.keyframeBoxes.clear();
    if (!s.clip) return;
    const int hz = std::max(1, s.edit.frameRate);
    const int clusterGap = std::max(1, hz / 2);
    const int holdFrames = std::max(1, int(std::lround(1.8 * double(hz))));
    const int totalOut = std::max(1, s.edit.length());

    struct Cluster { int startOut = 0; int endOut = 0; std::vector<size_t> indices; };
    std::vector<Cluster> clusters;
    for (size_t i = 0; i < s.clip->clicks.size(); ++i) {
        const auto& ck = s.clip->clicks[i];
        if (s.edit.selected(ck.frame) < 0) continue;
        const int outF = s.edit.output(ck.frame);
        if (outF < s.edit.first || outF >= s.edit.end) continue;
        if (!clusters.empty() && outF - clusters.back().startOut <= clusterGap) {
            clusters.back().endOut = std::min(totalOut, outF + holdFrames);
            clusters.back().indices.push_back(i);
        } else {
            clusters.push_back(Cluster{outF, std::min(totalOut, outF + holdFrames), {i}});
        }
    }
    const auto& zb = s.timelineZoomBox;
    float prevRight = zb.left + 1.f;
    for (const auto& cl : clusters) {
        float l = std::max(prevRight + 2.f, editorFrameX(s, cl.startOut));
        float r = std::max(l + 24.f, editorFrameX(s, cl.endOut));
        if (r > zb.right - 2.f) {
            r = zb.right - 2.f;
            l = std::max(prevRight + 2.f, std::min(l, r - 20.f));
        }
        if (r - l < 10.f) continue;
        bool anyEnabled = false;
        for (size_t idx : cl.indices) {
            if (s.edit.isClickEnabled(idx)) { anyEnabled = true; break; }
        }
        const D2D1_RECT_F box{l, zb.top + 2.f, r, zb.bottom - 2.f};
        s.zoomBarItems.push_back(ZoomBarItem{box, cl.indices, anyEnabled});
        s.keyframeBoxes.push_back(box);
        prevRight = r;
    }
}

} // namespace

namespace {

void buildPopoverControls(StudioState& s, float anchorCx) {
    if (s.activeDrawer == DrawerTab::None || s.activeDrawer == DrawerTab::Clip) return;
    const float maxPopW = std::max(220.f, s.width - 32.f);
    const float popW = std::min(maxPopW, 344.f);
    const float popH = (s.activeDrawer == DrawerTab::Canvas) ? (s.customBackgroundActive() ? 208.f : 180.f)
                     : (s.activeDrawer == DrawerTab::Aspect) ? 190.f
                     : (s.activeDrawer == DrawerTab::Camera) ? 136.f : 108.f;
    const float popL = std::clamp(anchorCx - popW * 0.5f, 16.f, std::max(16.f, s.width - 16.f - popW));
    const float popT = s.hudIslandBox.bottom + 5.f;
    const float popB = std::min(s.previewStageBox.bottom - 4.f, popT + popH);
    s.popoverBox = {popL, popT, popL + popW, std::max(popT + 64.f, popB)};

    const float inL = s.popoverBox.left + 10.f;
    const float inR = s.popoverBox.right - 10.f;
    const float inW = std::max(120.f, inR - inL);
    float ry = s.popoverBox.top + 8.f;
    const float contentH = s.popoverBox.bottom - ry - 8.f;
    auto pushPop = [&](Action act, std::wstring text, bool active, float x, float y, float w, float h,
                       std::optional<IconId> ic = std::nullopt) {
        PillMetrics m{};
        m.widthDip = std::max(24.f, w);
        m.heightDip = std::max(20.f, h);
        s.buttons.push_back(Button{act, std::move(text), {}, ic, active, {x, y}, m, false});
    };

    if (s.activeDrawer == DrawerTab::Camera) {
        pushPop(Action::Zoom, std::wstring(tr(Sid::CameraAutoPush)), s.edit.zoom, inL, ry, inW, 26.f);
        ry += 32.f;
        s.zoomSliderBox = {inL, ry, inR, ry + 26.f};
        ry += 32.f;
        const float preW = (inW - 12.f) / 3.f;
        pushPop(Action::ZoomPresetGentle, std::wstring(tr(Sid::ZoomPresetGentle)),
                s.edit.zoom && std::abs(s.edit.factor - 1.35) < 0.08, inL, ry, preW, 24.f);
        pushPop(Action::ZoomPresetStd, std::wstring(tr(Sid::ZoomPresetStd)),
                s.edit.zoom && std::abs(s.edit.factor - 1.85) < 0.08, inL + preW + 6.f, ry, preW, 24.f);
        pushPop(Action::ZoomPresetClose, std::wstring(tr(Sid::ZoomPresetClose)),
                s.edit.zoom && std::abs(s.edit.factor - 2.25) < 0.08, inL + 2.f * (preW + 6.f), ry, preW, 24.f);
        ry += 30.f;
        const float halfW = (inW - 8.f) * 0.5f;
        pushPop(Action::Tilt, std::wstring(tr(Sid::CameraTilt3D)), s.edit.zoom && s.edit.tilt, inL, ry, halfW, 26.f);
        pushPop(Action::ToggleRipples, std::wstring(tr(Sid::CameraRipples)), s.edit.ripples, inL + halfW + 8.f, ry, halfW, 26.f);
    } else if (s.activeDrawer == DrawerTab::Canvas) {
        const float statusH = contentH < 140.f ? 14.f : 18.f;
        const float row = (contentH - statusH) / (s.customBackgroundActive() ? 6.f : 5.f);
        const auto full = tr(Sid::BgOriginalFull);
        const float fullW = measureTextSpan(s, full, 11.5f);
        const auto label = fullW <= 86.f ? full : tr(Sid::BgOriginal);
        const float labelW = fullW <= 86.f ? fullW : measureTextSpan(s, label, 11.5f);
        const float pillW = std::clamp(labelW + 18.f, 80.f, 94.f);
        const float pillH = std::min(23.f, row - 3.f);
        pushPop(Action::NoBackground, std::wstring(label), !s.edit.canvas, inL, ry, pillW, pillH);
        const int circles = kGradientCount + int(bool(s.edit.customBg));
        const float spacing = (inW - pillW - 4.f) / float(circles);
        const float diameter = std::min(pillH, spacing - 3.f);
        const float sy = ry + (pillH - diameter) * .5f;
        s.swatchBoxes.resize(circles + 1);
        s.swatchBoxes[kNoBackground] = s.buttons.back().box();
        for (int slot = 0; slot < circles; ++slot) {
            const int index = slot < kGradientCount ? slot : kImageBackground;
            const float sx = inL + pillW + 4.f + (float(slot) + .5f) * spacing - diameter * .5f;
            s.swatchBoxes[index] = {sx, sy, sx + diameter, sy + diameter};
        }
        ry += row;
        const float half = (inW - 8.f) * .5f;
        pushPop(Action::ChooseBg, std::wstring(tr(Sid::ChooseBg)), false, inL, ry, half, row - 3.f);
        pushPop(Action::PasteBg, std::wstring(tr(Sid::PasteBg)), false, inR - half, ry, half, row - 3.f);
        s.buttons.back().shortcut = L"Ctrl+V";
        ry += row;
        s.imageStatusBox = {inL, ry, inR, ry + statusH};
        ry += statusH;
        auto slider = [&] {
            ry += row;
            return D2D1_RECT_F{inL, ry - row, inR, ry};
        };
        s.insetSliderBox = slider();
        s.canvasScaleSliderBox = slider();
        if (s.customBackgroundActive()) s.blurSliderBox = slider();
        pushPop(Action::ResetCanvas, std::wstring(tr(Sid::ResetLook)), false, inL, ry, inW, row - 2.f, IconId::ActUndo);
    } else if (s.activeDrawer == DrawerTab::Aspect) {
        constexpr Sid labels[]{Sid::AspectAutoFull, Sid::Aspect16x9Full, Sid::Aspect9x16Full,
            Sid::Aspect1x1Full, Sid::Aspect4x3Full, Sid::Aspect3x4Full, Sid::Aspect21x9Full};
        const float row = (contentH - 18.f) / 5.f, half = (inW - 6.f) * .5f;
        for (int mode = 0; mode < kAspectCustom; ++mode) {
            const bool right = mode > 0 && mode % 2 == 0;
            pushPop(Action(int(Action::AspectAuto) + mode), std::wstring(tr(labels[mode])), s.edit.aspectMode == mode,
                    right ? inR - half : inL, ry, mode ? half : inW, row - 3.f);
            if (mode == 0 || right) ry += row;
        }
        const float fieldL = inL + 80.f;
        s.aspectBoxes[0] = {fieldL, ry, fieldL + 64.f, ry + row - 3.f};
        s.aspectBoxes[1] = {fieldL + 82.f, ry, fieldL + 146.f, ry + row - 3.f};
        pushPop(Action::AspectApply, std::wstring(tr(Sid::AspectApply)), s.edit.aspectMode == kAspectCustom,
                fieldL + 154.f, ry, inR - fieldL - 154.f, row - 3.f);
    } else if (s.activeDrawer == DrawerTab::Subtitle) {
        const float swW = inW * 0.56f;
        pushPop(Action::ToggleSrtOverlay, std::wstring(tr(Sid::SrtOverlay)), s.edit.subtitlesEnabled, inL, ry, swW, 26.f);
        pushPop(Action::Srt, std::wstring(tr(Sid::ImportSrt)), false, inL + swW + 6.f, ry, inW - swW - 6.f, 26.f);
        ry += 32.f;
        s.subtitleEditBox = {inL, ry, inR, ry + 28.f};
        ry += 34.f;
        const float halfW = (inW - 6.f) * 0.5f;
        pushPop(Action::SaveSrt, std::wstring(tr(Sid::ExportSrt)), false, inL, ry, halfW, 26.f);
        pushPop(Action::ClearSrt, std::wstring(tr(Sid::ClearSrt)), false, inL + halfW + 6.f, ry, halfW, 26.f);
    }
}

void buildFloatingMenus(StudioState& s, float chevRightEdge) {
    if (s.formatMenuOpen) {
        const auto entries = editorFormatEntries(s);
        const float rowH = 34.f;
        const float menuW = std::min(304.f, s.width - 24.f);
        const float menuH = 10.f + float(entries.size()) * rowH;
        const float rightEdge = std::min(s.width - 10.f, chevRightEdge);
        const float leftEdge = std::max(10.f, rightEdge - menuW);
        const float topEdge = kEditorTopBarH + 2.f;
        s.formatMenuBox = {leftEdge, topEdge, leftEdge + menuW, std::min(s.height - 8.f, topEdge + menuH)};
        float ry = s.formatMenuBox.top + 5.f;
        for (size_t i = 0; i < entries.size(); ++i) {
            s.formatItemBoxes.push_back({s.formatMenuBox.left + 5.f, ry, s.formatMenuBox.right - 5.f, ry + rowH - 2.f});
            ry += rowH;
        }
    }
    if (s.speedMenuOpen && s.buttons.size() > 18) {
        const auto spBox = s.buttons[18].box();
        const float menuW = 86.f;
        const float rowH = 26.f;
        const float menuH = 10.f + 4.f * rowH;
        const float leftEdge = std::clamp((spBox.left + spBox.right - menuW) * 0.5f, 10.f, s.width - 10.f - menuW);
        const float botEdge = std::max(kEditorTopBarH + menuH + 4.f, spBox.top - 4.f);
        s.speedMenuBox = {leftEdge, botEdge - menuH, leftEdge + menuW, botEdge};
        float ry = s.speedMenuBox.top + 5.f;
        for (int i = 0; i < 4; ++i) {
            s.speedItemBoxes.push_back({s.speedMenuBox.left + 4.f, ry, s.speedMenuBox.right - 4.f, ry + rowH - 2.f});
            ry += rowH;
        }
    }
}

} // namespace

void editorRebuildControls(StudioState& s) {
    if (s.stage != Stage::Editor || !s.clip) return;
    if (s.hwnd && (s.editorPlaced || s.scale <= 0.f)) s.scale = std::max(0.5f, float(GetDpiForWindow(s.hwnd)) / 96.f);
    s.style.dpiScale = s.scale;
    s.width = std::max(560.f, s.editorWidthDip);
    const float previewH = std::max(196.f, s.editorPreviewHeightDip);
    s.viewHeight = previewH;
    s.height = kEditorTopBarH + previewH + kEditorTier3H;
    editorSyncSelectedClip(s);

    // Tier 2: Full-frame clean preview stage + aspect-fit video rect.
    s.previewStageBox = {10.f, kEditorTopBarH + 2.f, s.width - 10.f, kEditorTopBarH + previewH - 2.f};
    const auto [outW, outH] = s.edit.outputDimensions(s.clip->width, s.clip->height);
    const float stageW = std::max(16.f, (s.previewStageBox.right - s.previewStageBox.left) - 12.f);
    const float stageH = std::max(16.f, (s.previewStageBox.bottom - s.previewStageBox.top) - 12.f);
    const float fit = std::min(stageW / float(std::max(1, outW)), stageH / float(std::max(1, outH)));
    const float vidW = fit * float(std::max(1, outW));
    const float vidH = fit * float(std::max(1, outH));
    const float stageCx = (s.previewStageBox.left + s.previewStageBox.right) * 0.5f;
    const float stageCy = (s.previewStageBox.top + s.previewStageBox.bottom) * 0.5f;
    s.previewVideoBox = {stageCx - vidW * 0.5f, stageCy - vidH * 0.5f, stageCx + vidW * 0.5f, stageCy + vidH * 0.5f};

    s.buttons.clear();
    s.swatchBoxes.clear();
    s.formatItemBoxes.clear();
    s.speedItemBoxes.clear();
    s.zoomSliderBox = s.insetSliderBox = s.canvasScaleSliderBox = s.subtitleEditBox = {};
    s.blurSliderBox = s.imageStatusBox = {};
    s.aspectBoxes = {};
    if (s.activeDrawer != DrawerTab::Aspect) s.aspectFocus = -1;
    s.formatMenuBox = s.speedMenuBox = s.popoverBox = s.segBadgeBox = s.clipIslandBox = {};

    buildTimelineSubtracks(s);

    // Tier 2 Top-Center Floating HUD Island (4 summary controls: [7] Camera, [8] Canvas, [9] Aspect, [17] Sub).
    const std::array<DrawerTab, 4> hudTabs{{DrawerTab::Camera, DrawerTab::Canvas, DrawerTab::Aspect, DrawerTab::Subtitle}};
    std::array<std::wstring, 4> hudLabels;
    std::array<PillMetrics, 4> hudMet{};
    const float maxIslandSpan = std::max(260.f, s.width - 36.f);
    const float perHudMax = (maxIslandSpan - 20.f) * 0.25f;
    float hudSum = 0.f;
    for (int i = 0; i < 4; ++i) {
        hudLabels[size_t(i)] = hudSummaryCaption(s, hudTabs[size_t(i)]);
        const float extra = (hudTabs[size_t(i)] == DrawerTab::Canvas) ? 20.f : 12.f;
        hudMet[size_t(i)] = measureItem(s, std::nullopt, hudLabels[size_t(i)], std::max(58.f, perHudMax), 56.f, 24.f);
        hudMet[size_t(i)].widthDip = std::min(perHudMax, hudMet[size_t(i)].widthDip + extra);
        hudSum += hudMet[size_t(i)].widthDip;
    }
    const float hudGap = 4.f;
    const float hudPad = 4.f;
    if (hudSum + 3.f * hudGap + 2.f * hudPad > maxIslandSpan && hudSum > 1.f) {
        const float shrink = (maxIslandSpan - 3.f * hudGap - 2.f * hudPad) / hudSum;
        hudSum = 0.f;
        for (auto& m : hudMet) { m.widthDip = std::max(44.f, std::floor(m.widthDip * shrink)); hudSum += m.widthDip; }
    }
    const float islandW = std::min(maxIslandSpan, hudSum + 3.f * hudGap + 2.f * hudPad);
    const float islandX = (s.width - islandW) * 0.5f;
    s.hudIslandBox = {islandX, kEditorTopBarH + 7.f, islandX + islandW, kEditorTopBarH + 35.f};
    std::array<float, 4> hudX{};
    float hx = islandX + hudPad;
    for (int i = 0; i < 4; ++i) { hudX[size_t(i)] = hx; hx += hudMet[size_t(i)].widthDip + hudGap; }

    // Tier 1 Top Bar geometry ([10..16] + adaptive-width titleEditBox).
    const float topItemY = 7.f, topCtrlY = 8.f;
    PillMetrics chromeM{}; chromeM.widthDip = kChromeSlotSpan; chromeM.heightDip = kChromeSlotSpan;
    const float closeX = s.width - 10.f - kChromeSlotSpan;
    const float minX = closeX - 4.f - kChromeSlotSpan;
    const float pinX = minX - 4.f - kChromeSlotSpan;
    const float chevX = pinX - 10.f - kChevronSpan;
    PillMetrics chevM{}; chevM.widthDip = kChevronSpan; chevM.heightDip = 30.f;
    const auto primaryLabel = [&]() -> std::wstring_view {
        switch (s.primaryExportAction) {
        case Action::Hevc: return tr(Sid::FmtHevc);
        case Action::WebM: return tr(Sid::FmtWebm);
        case Action::ChatGif: return tr(Sid::FmtChatGif);
        case Action::Gif: return tr(Sid::FmtHdGif);
        case Action::Webp: return tr(Sid::FmtWebp);
        default: return tr(Sid::ExportMp4);
        }
    }();
    auto mp4M = measureItem(s, std::nullopt, primaryLabel, 138.f, 78.f, 30.f);
    const float mp4X = chevX - mp4M.widthDip;
    auto copyM = measureItem(s, IconId::ActCopy, tr(Sid::CopyClip), 86.f, 44.f, 30.f);
    const float copyX = mp4X - 6.f - copyM.widthDip;

    const float leftLimit = std::max(160.f, copyX - 10.f);
    const std::wstring stagedLabel(tr(s.stagingBusy.load() ? Sid::StagedSaving : Sid::StagedReady));
    auto folderM = measureItem(s, std::nullopt, stagedLabel, std::min(104.f, leftLimit * 0.36f), 54.f, 26.f);
    folderM.widthDip = std::min(112.f, folderM.widthDip + 14.f);
    const std::wstring& activeStem = s.renamingTitle ? s.titleDraft : s.titleStem;
    const float desiredStemSpan = measureTextSpan(s, activeStem, 12.f) + 46.f;
    const float maxStemSpan = std::max(72.f, leftLimit - 28.f - folderM.widthDip - 6.f);
    const float stemSpan = std::clamp(desiredStemSpan, 72.f, maxStemSpan);
    s.titleEditBox = {28.f, topCtrlY, 28.f + stemSpan, topCtrlY + 28.f};
    const float folderX = s.titleEditBox.right + 6.f;
    if (folderX + folderM.widthDip > leftLimit) folderM.widthDip = std::max(28.f, leftLimit - folderX);

    // Tier 3 Upper Half: Single-row integrated playback & clip bar (h = 38 DIP, NEVER wraps).
    const float barTop = kEditorTopBarH + previewH;
    const float barItemY = barTop + 6.f;
    const float playY = barTop + 5.f;
    PillMetrics playM{}; playM.widthDip = kPlaySlotSpan; playM.heightDip = 28.f;
    PillMetrics stepM{}; stepM.widthDip = kStepSlotSpan; stepM.heightDip = kCtrlSlotH;
    const float playX = kEditorTimelineMargin;
    const float stepBackX = playX + kPlaySlotSpan + 4.f;
    const float stepFwdX = stepBackX + kStepSlotSpan + 2.f;
    const float tcSpan = s.width < 680.f ? 136.f : 148.f; // 19 monospaced glyphs plus side bearings
    const float tcLeft = stepFwdX + kStepSlotSpan + 6.f;
    s.timecodeBox = {tcLeft, barItemY, tcLeft + tcSpan, barItemY + kCtrlSlotH};
    const float listenX = s.timecodeBox.right + 4.f;
    PillMetrics listenM{}; listenM.widthDip = 24.f; listenM.heightDip = kCtrlSlotH;
    const float leftEnd = s.clip->audio ? listenX + listenM.widthDip : s.timecodeBox.right;

    const float rightIconSpan = (s.width < 640.f) ? 24.f : 26.f;
    PillMetrics iconM{}; iconM.widthDip = rightIconSpan; iconM.heightDip = kCtrlSlotH;
    auto appendM = measureItem(s, std::nullopt, tr(Sid::AppendShort), s.width < 660.f ? 50.f : 68.f, 40.f, kCtrlSlotH);
    const float appendX = s.width - kEditorTimelineMargin - appendM.widthDip;
    const float resetX = appendX - 4.f - rightIconSpan;
    const float redoX = resetX - 4.f - rightIconSpan;
    const float undoX = redoX - 3.f - rightIconSpan;
    const float rightStart = undoX;

    // Center Clip Capsule Island ([3]=Split, [4]=TrimHead, [5]=TrimTail, [6]=Delete, [18]=SpeedMenu).
    const Segment* curSeg = (s.selectedClipIndex >= 0 && s.selectedClipIndex < int(s.edit.clips.size()))
        ? &s.edit.clips[size_t(s.selectedClipIndex)] : s.edit.segmentAt(s.playhead);
    const std::wstring speedCap = curSeg ? formatSpeedText(*curSeg) : L"1.0×";
    std::array<std::wstring, 5> clipTexts{{
        std::wstring(tr(Sid::SplitClip)), std::wstring(tr(Sid::TrimHead)),
        std::wstring(tr(Sid::TrimTail)), std::wstring(tr(Sid::DeleteShort)), speedCap,
    }};
    std::array<PillMetrics, 5> clipM{};
    float clipSum = 0.f;
    for (int i = 0; i < 5; ++i) {
        const float maxC = (i == 4) ? 62.f : 56.f;
        clipM[size_t(i)] = measureItem(s, std::nullopt, clipTexts[size_t(i)], maxC, 34.f, 24.f);
        if (i == 4) clipM[size_t(i)].widthDip = std::min(66.f, clipM[size_t(i)].widthDip + 10.f);
        clipSum += clipM[size_t(i)].widthDip;
    }
    const float centerL = leftEnd + 6.f;
    const float centerR = rightStart - 6.f;
    const float centerAvail = centerR - centerL;
    const float capPad = 4.f, capGap = 2.f;
    float capW = clipSum + 4.f * capGap + 2.f * capPad;
    if (capW > centerAvail && clipSum > 1.f) {
        const float spare = std::max(0.f, centerAvail - 4.f * capGap - 2.f * capPad - 5.f * 22.f);
        const float shrink = spare / (clipSum - 5.f * 22.f);
        clipSum = 0.f;
        for (auto& m : clipM) { m.widthDip = 22.f + std::floor((m.widthDip - 22.f) * shrink); clipSum += m.widthDip; }
        capW = clipSum + 4.f * capGap + 2.f * capPad;
    }
    const std::wstring badgeTxt = editorSegmentBadgeText(s);
    const float badgeWant = measureTextSpan(s, badgeTxt, 11.5f) + 18.f;
    const bool showBadge = (centerAvail - capW - 8.f) >= std::min(110.f, badgeWant);
    const float badgeW = showBadge ? std::min(badgeWant, centerAvail - capW - 8.f) : 0.f;
    const float groupW = capW + (showBadge ? (badgeW + 8.f) : 0.f);
    const float groupX = centerL + std::max(0.f, (centerAvail - groupW) * 0.5f);
    float capX = groupX;
    if (showBadge) {
        s.segBadgeBox = {groupX, barTop + 7.f, groupX + badgeW, barTop + 31.f};
        capX = s.segBadgeBox.right + 8.f;
    }
    s.clipIslandBox = {capX, barTop + 5.f, capX + capW, barTop + 33.f};
    std::array<float, 5> clipX{};
    float cx = capX + capPad;
    for (int i = 0; i < 5; ++i) { clipX[size_t(i)] = cx; cx += clipM[size_t(i)].widthDip + capGap; }

    auto pushItem = [&](Action act, std::wstring label, std::wstring_view sc, std::optional<IconId> ic,
                        bool active, float x, float y, PillMetrics m, bool sep = false) {
        s.buttons.push_back(Button{act, std::move(label), sc, ic, active, {x, y}, m, sep});
    };

    // Deterministic indices [0..22] (+ optional [23] Listen): [0]=Play, [8]=Canvas, [10]=PrimaryExport!
    pushItem(Action::Play, std::wstring(tr(s.playing ? Sid::Pause : Sid::Play)), L"Space", std::nullopt, false, playX, playY, playM);
    pushItem(Action::StepBack, std::wstring(tr(Sid::StepBack)), L"Left", std::nullopt, false, stepBackX, barItemY, stepM);
    pushItem(Action::StepFwd, std::wstring(tr(Sid::StepFwd)), L"Right", std::nullopt, false, stepFwdX, barItemY, stepM);
    pushItem(Action::Split, clipTexts[0], L"S", std::nullopt, false, clipX[0], barTop + 7.f, clipM[0]);
    pushItem(Action::TrimHead, clipTexts[1], L"Q", std::nullopt, false, clipX[1], barTop + 7.f, clipM[1]);
    pushItem(Action::TrimTail, clipTexts[2], L"W", std::nullopt, false, clipX[2], barTop + 7.f, clipM[2]);
    pushItem(Action::Delete, clipTexts[3], L"Del", std::nullopt, false, clipX[3], barTop + 7.f, clipM[3]);
    pushItem(Action::ToggleDrawerCamera, hudLabels[0], {}, std::nullopt, s.activeDrawer == DrawerTab::Camera, hudX[0], s.hudIslandBox.top + 2.f, hudMet[0]);
    pushItem(Action::ToggleDrawerCanvas, hudLabels[1], {}, std::nullopt, s.activeDrawer == DrawerTab::Canvas, hudX[1], s.hudIslandBox.top + 2.f, hudMet[1]);
    pushItem(Action::ToggleDrawerAspect, hudLabels[2], {}, std::nullopt, s.activeDrawer == DrawerTab::Aspect, hudX[2], s.hudIslandBox.top + 2.f, hudMet[2]);
    pushItem(s.primaryExportAction, std::wstring(primaryLabel), L"Ctrl+S", std::nullopt, true, mp4X, topItemY, mp4M);
    pushItem(Action::ExportMenu, std::wstring(tr(Sid::ChoosePath)), {}, std::nullopt, s.formatMenuOpen, chevX, topItemY, chevM);
    pushItem(Action::CopyClip, std::wstring(tr(Sid::CopyClip)), L"Ctrl+C", IconId::ActCopy, false, copyX, topItemY, copyM);
    pushItem(Action::OpenFolder, stagedLabel, {}, std::nullopt, false, folderX, topCtrlY + 1.f, folderM);
    pushItem(Action::PinTop, std::wstring(tr(Sid::PinTop)), {}, IconId::ToolPin, s.editorPinned, pinX, topCtrlY, chromeM, true);
    pushItem(Action::MinimizeWin, std::wstring(tr(Sid::Minimize)), {}, std::nullopt, false, minX, topCtrlY, chromeM);
    pushItem(Action::Close, std::wstring(tr(Sid::CloseWin)), L"Esc", IconId::ActClose, false, closeX, topCtrlY, chromeM);
    pushItem(Action::ToggleDrawerSub, hudLabels[3], {}, std::nullopt, s.activeDrawer == DrawerTab::Subtitle, hudX[3], s.hudIslandBox.top + 2.f, hudMet[3]);
    pushItem(Action::SpeedMenu, clipTexts[4], {}, std::nullopt, s.speedMenuOpen, clipX[4], barTop + 7.f, clipM[4]);
    pushItem(Action::Undo, std::wstring(tr(Sid::Undo)), L"Ctrl+Z", IconId::ActUndo, false, undoX, barItemY, iconM);
    pushItem(Action::Redo, std::wstring(tr(Sid::Redo)), L"Ctrl+Y", IconId::ActRedo, false, redoX, barItemY, iconM);
    pushItem(Action::Reset, std::wstring(tr(Sid::ResetShort)), {}, std::nullopt, false, resetX, barItemY, iconM);
    pushItem(Action::AppendRecord, std::wstring(tr(Sid::AppendShort)), {}, std::nullopt, false, appendX, barItemY, appendM);
    if (s.clip->audio) {
        const auto aIcon = s.listen ? IconId::ToolAudioSwitch : IconId::ActMicMute;
        pushItem(Action::Listen, std::wstring(tr(s.listen ? Sid::AudioOrig : Sid::AudioMuted)), {}, aIcon, s.listen, listenX, barItemY, listenM);
    }

    const int anchorIdx = (s.activeDrawer == DrawerTab::Camera) ? 7
                        : (s.activeDrawer == DrawerTab::Canvas) ? 8
                        : (s.activeDrawer == DrawerTab::Aspect) ? 9 : 17;
    const auto aBox = s.buttons[size_t(anchorIdx)].box();
    buildPopoverControls(s, (aBox.left + aBox.right) * 0.5f);
    buildFloatingMenus(s, chevX + kChevronSpan);
    rebuildWaveformBars(s);

    if (!s.buttons.empty()) s.focus = std::clamp(s.focus, 0, int(s.buttons.size()) - 1);
    else s.focus = 0;
    if (s.pressed >= int(s.buttons.size())) s.pressed = -1;
    if (s.hover >= int(s.buttons.size())) s.hover = -1;
    if (s.hwnd && IsWindowVisible(s.hwnd)) {
        POINT cur{};
        if (GetCursorPos(&cur) && ScreenToClient(s.hwnd, &cur)) {
            const float mx = float(cur.x) / s.scale, my = float(cur.y) / s.scale;
            if (mx >= 0.f && my >= 0.f && mx < s.width && my < s.height) {
                s.hover = (s.formatMenuOpen || s.speedMenuOpen) ? -1 : editorHitButton(s, mx, my);
                s.previewHovered = !editorAnyFloatingOpen(s) && editorPtIn(s.previewVideoBox, mx, my) &&
                                   !editorPtIn(s.hudIslandBox, mx, my);
            }
        }
    }
}

void editorSyncWindowSize(StudioState& s, bool initialPlacement) {
    if (s.stage != Stage::Editor || !s.hwnd || !s.clip) return;
    const auto screens = HudAvoidanceEngine::EnumerateSystemMonitors();
    RECT curWin{};
    const bool hasWin = GetWindowRect(s.hwnd, &curWin) != FALSE;
    const RectF anchor = (!initialPlacement && s.editorPlaced && hasWin)
        ? RectF{float(curWin.left), float(curWin.top), float(curWin.right), float(curWin.bottom)}
        : RectF{float(s.monitor.left), float(s.monitor.top), float(s.monitor.right), float(s.monitor.bottom)};
    const MonitorWorkArea* mon = HudAvoidanceEngine::SelectMonitorForAnchor(screens, anchor);
    s.scale = (initialPlacement && mon) ? std::max(0.5f, mon->ScaleX())
                                        : std::max(0.5f, float(GetDpiForWindow(s.hwnd)) / 96.f);
    if (s.scale <= 0.51f && mon) s.scale = std::max(0.5f, mon->ScaleX());

    const float workW = mon ? mon->workAreaPx.Width() / s.scale : 1280.f;
    const float workH = mon ? mon->workAreaPx.Height() / s.scale : 720.f;
    const LONG waL = mon ? LONG(std::ceil(mon->workAreaPx.left)) : 0;
    const LONG waT = mon ? LONG(std::ceil(mon->workAreaPx.top)) : 0;
    const LONG waR = mon ? LONG(std::floor(mon->workAreaPx.right)) : 1280;
    const LONG waB = mon ? LONG(std::floor(mon->workAreaPx.bottom)) : 720;

    if (initialPlacement || !s.editorPlaced) {
        const float minW = workW >= 820.f ? 780.f : std::max(560.f, workW - 24.f);
        s.editorWidthDip = std::clamp(workW - 48.f, minW, 920.f);
        const float maxPreview = std::max(196.f, workH - 24.f - kEditorTopBarH - kEditorTier3H);
        const float minPreview = std::min(256.f, maxPreview);
        s.editorPreviewHeightDip = std::clamp(workH * 0.48f, minPreview, std::min(430.f, maxPreview));
        editorRebuildControls(s);
        const int winW = int(std::ceil(s.width * s.scale));
        const int winH = int(std::ceil(s.height * s.scale));
        const int posX = int(std::clamp<LONG>(waL + (waR - waL - winW) / 2, waL, std::max(waL, waR - winW)));
        const int posY = int(std::clamp<LONG>(waT + (waB - waT - winH) / 2, waT, std::max(waT, waB - winH)));
        s.editorPlaced = true;
        const UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | (IsWindowVisible(s.hwnd) ? 0u : SWP_NOZORDER);
        SetWindowPos(s.hwnd, s.editorPinned ? HWND_TOPMOST : HWND_NOTOPMOST, posX, posY, winW, winH, flags);
        return;
    }

    // Clamp to target monitor work area so cross-DPI drags never overflow.
    s.editorWidthDip = std::min(s.editorWidthDip, std::max(560.f, workW - 24.f));
    s.editorPreviewHeightDip = std::min(s.editorPreviewHeightDip, std::max(196.f, workH - 24.f - kEditorTopBarH - kEditorTier3H));
    editorRebuildControls(s);
    const int winW = int(std::ceil(s.width * s.scale));
    const int winH = int(std::ceil(s.height * s.scale));
    if (hasWin && (curWin.right - curWin.left) == winW && (curWin.bottom - curWin.top) == winH) return;
    int posX = hasWin ? int(curWin.left) : int(waL);
    int posY = hasWin ? int(curWin.top) : int(waT);
    posX = int(std::clamp<LONG>(posX, waL, std::max(waL, waR - winW)));
    posY = int(std::clamp<LONG>(posY, waT, std::max(waT, waB - winH)));
    SetWindowPos(s.hwnd, nullptr, posX, posY, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void editorCommitTitleRename(StudioState& s) {
    std::wstring clean = editorSanitizeSingleLine(s.titleDraft, true);
    while (!clean.empty() && (clean.front() == L' ' || clean.front() == L'.')) clean.erase(clean.begin());
    while (!clean.empty() && (clean.back() == L' ' || clean.back() == L'.')) clean.pop_back();
    s.renamingTitle = false;
    s.titleDraft.clear();
    editorSetScopedIme(s.hwnd, false);
    if (clean.empty() || clean == s.titleStem) { editorRebuildControls(s); s.doInvalidate(); return; }
    if (s.stagingBusy.load()) s.doWaitStagingReady();
    std::error_code ec;
    if (!s.saved.empty() && fs::exists(s.saved, ec)) {
        const fs::path dest = s.saved.parent_path() / (clean + L".mp4");
        if (MoveFileExW(s.saved.c_str(), dest.c_str(), MOVEFILE_WRITE_THROUGH)) {
            s.saved = dest;
            s.titleStem = std::move(clean);
            s.doUpdateTitle(true);
        } else {
            const DWORD err = GetLastError();
            const bool exists = err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS;
            s.notice = std::wstring(errorText(exists ? StudioError::DestinationExists : StudioError::DestinationLocked));
        }
    } else {
        s.titleStem = std::move(clean);
    }
    editorRebuildControls(s);
    s.doInvalidate();
}

void editorCommitSubtitleEdit(StudioState& s) {
    std::wstring clean = editorSanitizeSingleLine(s.subtitleDraft, false);
    while (!clean.empty() && clean.front() == L' ') clean.erase(clean.begin());
    while (!clean.empty() && clean.back() == L' ') clean.pop_back();
    s.editingSubtitle = false;
    s.subtitleDraft.clear();
    editorSetScopedIme(s.hwnd, false);
    if (!s.clip) { s.doInvalidate(); return; }
    const int srcFrame = s.edit.source(s.playhead);
    const int64_t ms = int64_t(srcFrame) * 1000LL / std::max(1, s.edit.frameRate);
    int hitCue = -1;
    for (int i = 0; i < int(s.edit.cues.size()); ++i) {
        if (ms >= s.edit.cues[size_t(i)].start && ms < s.edit.cues[size_t(i)].end) { hitCue = i; break; }
    }
    if (clean.empty()) {
        if (hitCue >= 0) {
            s.pushUndo();
            s.edit.cues.erase(s.edit.cues.begin() + hitCue);
            s.doRequestPreview();
        }
    } else {
        s.pushUndo();
        if (hitCue >= 0) {
            s.edit.cues[size_t(hitCue)].text = std::move(clean);
        } else {
            const int64_t totalMs = int64_t(std::max(1, s.clip->count())) * 1000LL / std::max(1, s.edit.frameRate);
            const int64_t endMs = std::min(totalMs, ms + 2000LL);
            s.edit.cues.push_back(Cue{ms, std::max(ms + 200LL, endMs), std::move(clean)});
            std::stable_sort(s.edit.cues.begin(), s.edit.cues.end(),
                             [](const Cue& a, const Cue& b) { return a.start < b.start; });
        }
        s.edit.subtitlesEnabled = true;
        s.doRequestPreview();
    }
    editorRebuildControls(s);
    s.doInvalidate();
}

void editorStartInlineTitle(StudioState& s) {
    if (s.editingSubtitle) editorCommitSubtitleEdit(s);
    s.doPause();
    s.formatMenuOpen = false;
    s.speedMenuOpen = false;
    s.confirmingClose = false;
    s.renamingTitle = true;
    s.titleDraft = s.titleStem;
    s.inlineCaret = s.titleDraft.size();
    editorSetScopedIme(s.hwnd, true);
    editorRebuildControls(s);
    s.doInvalidate();
}

void editorStartInlineSubtitle(StudioState& s) {
    if (s.renamingTitle) editorCommitTitleRename(s);
    s.doPause();
    s.formatMenuOpen = false;
    s.speedMenuOpen = false;
    s.confirmingClose = false;
    s.editingSubtitle = true;
    s.subtitleDraft = s.clip ? s.edit.caption(s.edit.source(s.playhead)) : std::wstring{};
    s.inlineCaret = s.subtitleDraft.size();
    editorSetScopedIme(s.hwnd, true);
    s.doInvalidate();
}

void editorCancelInlineEdit(StudioState& s, bool commit) {
    if (s.aspectFocus >= 0) {
        if (commit) s.doAct(Action::AspectApply);
        else { s.aspectFocus = -1; s.doInvalidate(); }
    }
    if (s.renamingTitle) {
        if (commit) editorCommitTitleRename(s);
        else { s.renamingTitle = false; s.titleDraft.clear(); editorSetScopedIme(s.hwnd, false); editorRebuildControls(s); s.doInvalidate(); }
    }
    if (s.editingSubtitle) {
        if (commit) editorCommitSubtitleEdit(s);
        else { s.editingSubtitle = false; s.subtitleDraft.clear(); editorSetScopedIme(s.hwnd, false); s.doInvalidate(); }
    }
}

namespace {

bool hasEffectiveEdits(const StudioState& s) noexcept {
    if (!s.clip) return false;
    if (s.hasUnsavedEdits) return true;
    if (s.edit.clips.size() != 1) return true;
    const auto& c = s.edit.clips[0];
    if (c.deleted || c.begin != 0 || c.end != s.clip->count() || c.num() != 1 || c.den() != 1) return true;
    if (s.edit.first != 0 || s.edit.end != s.edit.length()) return true;
    if (s.edit.zoom || s.edit.canvas || s.edit.aspectMode != 0) return true;
    if (s.edit.subtitlesEnabled && !s.edit.cues.empty()) return true;
    return false;
}

} // namespace

bool editorCopyOutputFile(StudioState& s) {
    if (s.stagingBusy.load()) s.doWaitStagingReady();
    std::error_code ec;
    fs::path target;
    if (!hasEffectiveEdits(s)) {
        if (!s.saved.empty() && fs::is_regular_file(s.saved, ec)) target = s.saved;
    } else if (!s.exported.empty() && !s.exportedStale && fs::is_regular_file(s.exported, ec)) {
        target = s.exported;
    } else if (s.clip && s.clip->count() > 0) {
        fs::path baseDir = s.doCacheDir();
        if (baseDir.empty() && !s.saved.empty()) baseDir = s.saved.parent_path();
        const fs::path clipDir = baseDir / L"clipboard";
        fs::create_directories(clipDir, ec);
        const std::wstring stem = s.titleStem.empty() ? L"recording" : s.titleStem;
        const fs::path clipOut = clipDir / (stem + L".mp4");
        s.previewWorker.quiesce();
        std::atomic_int tempProg{0};
        try {
            exportClip({}, *s.clip, s.edit, Format::Mp4, clipOut, tempProg, true);
            if (fs::is_regular_file(clipOut, ec)) target = clipOut;
        } catch (...) {}
    }
    if (target.empty() || !fs::is_regular_file(target, ec)) {
        if (s.hwnd && IsWindowVisible(s.hwnd)) ShowGlobalToastKey("common.failed", {ToastTone::Error});
        return false;
    }
    const std::wstring wide = target.wstring();
    const size_t bytes = sizeof(DROPFILES) + (wide.size() + 2) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!mem) return false;
    if (auto* ptr = static_cast<BYTE*>(GlobalLock(mem))) {
        auto* df = reinterpret_cast<DROPFILES*>(ptr);
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        memcpy(ptr + sizeof(DROPFILES), wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(mem);
    } else { GlobalFree(mem); return false; }

    std::unique_lock clipLock(foundation::process_clipboard_mutex(), std::defer_lock);
    bool opened = false;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (clipLock.try_lock() && OpenClipboard(s.hwnd)) { opened = true; break; }
        if (clipLock) clipLock.unlock();
        if (attempt + 1 < 6) {
            if (HANDLE timer = CreateWaitableTimerW(nullptr, TRUE, nullptr)) {
                LARGE_INTEGER due{};
                due.QuadPart = -10000LL * int64_t(8 * (attempt + 1));
                if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 60);
                CloseHandle(timer);
            }
        }
    }
    bool copied = false;
    if (opened) {
        if (EmptyClipboard() && SetClipboardData(CF_HDROP, mem)) { mem = nullptr; copied = true; }
        CloseClipboard();
        clipLock.unlock();
    }
    if (mem) GlobalFree(mem);
    if (!copied && s.hwnd && IsWindowVisible(s.hwnd)) ShowGlobalToastKey("common.failed", {ToastTone::Error});
    return copied;
}

bool editorOpenStagedFolder(StudioState& s) {
    if (s.stagingBusy.load()) s.doWaitStagingReady();
    std::error_code ec;
    const fs::path target = (!s.exported.empty() && fs::exists(s.exported, ec)) ? s.exported : s.saved;
    if (target.empty() || !fs::exists(target, ec)) return false;
    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(target.c_str());
    if (!pidl) return false;
    const HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
    ILFree(pidl);
    return SUCCEEDED(hr);
}

} // namespace coop::capture_studio
