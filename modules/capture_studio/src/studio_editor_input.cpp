// Purpose: 3-tier editor WM_NCHITTEST, Z-order mouse/popover input, shortcuts, IME, and cursors
// Entry: editorHandleMouse, editorHandleKey, editorHandleIme, editorHandleCursor
// Layer: L4 capture_studio
// Thread: Host UI thread only
// Ownership: Stateless input handlers operating on caller-owned StudioState
// License: GPL-3.0
#include "studio_editor.h"
#include "studio_state.h"
#include "studio_i18n.h"
#include <coop/foundation.h>

#include <imm.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace coop::capture_studio {
namespace {

constexpr float kSliderLabelSpan = 86.f;
constexpr float kSliderValueSpan = 44.f;

void applyTimelineDrag(StudioState& s, float x) {
    const int n = std::max(1, s.edit.length());
    const int frame = editorXToFrame(s, x);
    if (s.editorDrag == EditorDrag::TrimLeft) {
        const int oldFirst = s.edit.first;
        s.edit.trim(std::min(frame, s.edit.end - 1), s.edit.end, n);
        if (s.edit.first != oldFirst) s.dragMutated = true;
        s.playhead = std::clamp(s.edit.first, s.edit.first, s.edit.end - 1);
    } else if (s.editorDrag == EditorDrag::TrimRight) {
        const int oldEnd = s.edit.end;
        s.edit.trim(s.edit.first, std::max(s.edit.first + 1, frame), n);
        if (s.edit.end != oldEnd) s.dragMutated = true;
        s.playhead = std::clamp(s.edit.end - 1, s.edit.first, s.edit.end - 1);
    } else if (s.editorDrag == EditorDrag::Scrub) {
        s.playhead = std::clamp(frame, s.edit.first, std::max(s.edit.first, s.edit.end - 1));
    }
    editorSyncSelectedClip(s);
    editorRebuildControls(s);
    s.doRequestPreview();
    s.doUpdateTitle(true);
    s.doInvalidate();
}

void applySliderDrag(StudioState& s, float x) {
    if (s.editorDrag == EditorDrag::ZoomSlider && s.zoomSliderBox.right > s.zoomSliderBox.left + kSliderLabelSpan + kSliderValueSpan) {
        const float left = s.zoomSliderBox.left + kSliderLabelSpan;
        const float right = s.zoomSliderBox.right - kSliderValueSpan;
        const float t = std::clamp((x - left) / std::max(1.f, right - left), 0.f, 1.f);
        const double next = std::round((1.20 + double(t) * 1.30) * 20.0) / 20.0;
        if (std::abs(next - s.edit.factor) > 1e-4 || !s.edit.zoom) {
            s.edit.zoom = true;
            s.edit.factor = std::clamp(next, 1.20, 2.50);
            s.dragMutated = true;
            s.doRequestPreview();
            editorRebuildControls(s);
            s.doInvalidate();
        }
    } else if (s.editorDrag == EditorDrag::InsetSlider && s.insetSliderBox.right > s.insetSliderBox.left + kSliderLabelSpan + kSliderValueSpan) {
        const float left = s.insetSliderBox.left + kSliderLabelSpan;
        const float right = s.insetSliderBox.right - kSliderValueSpan;
        const float t = std::clamp((x - left) / std::max(1.f, right - left), 0.f, 1.f);
        const double next = std::round((0.25 + double(t) * 1.50) * 20.0) / 20.0;
        if (std::abs(next - s.edit.canvasInset) > 1e-4 || !s.edit.canvas) {
            s.edit.canvas = true;
            s.edit.canvasInset = std::clamp(next, 0.25, 1.75);
            s.dragMutated = true;
            s.doRequestPreview();
            s.doInvalidate();
        }
    } else if (s.editorDrag == EditorDrag::BlurSlider && s.customBackgroundActive()) {
        const float left = s.blurSliderBox.left + kSliderLabelSpan;
        const float right = s.blurSliderBox.right - kSliderValueSpan;
        const float next = std::round(std::clamp((x - left) / (right - left), 0.f, 1.f) * 100.f) / 100.f;
        if (s.edit.bgBlur != next) {
            s.edit.bgBlur = next;
            s.dragMutated = true;
            s.doRequestPreview();
            s.doInvalidate();
        }
    } else if (s.editorDrag == EditorDrag::CanvasScaleSlider && s.canvasScaleSliderBox.right > s.canvasScaleSliderBox.left + kSliderLabelSpan + kSliderValueSpan) {
        const float left = s.canvasScaleSliderBox.left + kSliderLabelSpan;
        const float right = s.canvasScaleSliderBox.right - kSliderValueSpan;
        const float t = std::clamp((x - left) / std::max(1.f, right - left), 0.f, 1.f);
        const double next = std::round((0.70 + double(t) * 0.40) * 50.0) / 50.0;
        if (std::abs(next - s.edit.canvasScale) > 1e-4 || !s.edit.canvas) {
            s.edit.canvas = true;
            s.edit.canvasScale = std::clamp(next, 0.70, 1.10);
            s.dragMutated = true;
            s.doRequestPreview();
            s.doInvalidate();
        }
    }
}

void refreshCanvas(StudioState& s) {
    s.notice.clear();
    editorRebuildControls(s);
    s.doRequestPreview(true);
    s.doUpdateTitle(true);
    s.doInvalidate();
}

void installBackground(StudioState& s, CanvasImage image) {
    if (s.stage != Stage::Editor || !s.clip) return;
    if (!image) {
        s.notice = tr(Sid::InvalidBg);
        s.doInvalidate();
        return;
    }
    s.doPause();
    editorCancelInlineEdit(s, s.aspectFocus < 0);
    editorCloseFloatingOverlays(s);
    s.activeDrawer = DrawerTab::Canvas;
    s.pushUndo();
    s.edit.customBg = std::move(image);
    s.edit.canvas = s.edit.useCustomBg = true;
    refreshCanvas(s);
}

void focusAspect(StudioState& s, int field) {
    if (s.aspectFocus < 0) {
        s.doPause();
        s.aspectDraft = {std::to_wstring(s.edit.customAspectW), std::to_wstring(s.edit.customAspectH)};
    }
    s.aspectFocus = field;
    s.replaceAspectDigits = s.aspectCaretVisible = true;
    s.clock.arm(kAspectBlinkMs);
    s.doInvalidate();
}

void aspectInput(StudioState& s, UINT msg, WPARAM key, LPARAM flags) {
    auto& digits = s.aspectDraft[size_t(s.aspectFocus)];
    if (msg == WM_CHAR) {
        if (key < L'0' || key > L'9' || GetKeyState(VK_CONTROL) < 0) return;
        if (s.replaceAspectDigits) digits.clear();
        if (digits.size() < 5) digits += wchar_t(key);
    } else if (key == VK_BACK) {
        if (!digits.empty()) digits.pop_back();
    } else if (key == 'A' && GetKeyState(VK_CONTROL) < 0) {
        digits.clear();
    } else {
        if (flags & (1LL << 30)) return;
        if (key == VK_TAB) focusAspect(s, 1 - s.aspectFocus);
        if (key == VK_ESCAPE || key == VK_RETURN) editorCancelInlineEdit(s, key == VK_RETURN);
        return;
    }
    s.replaceAspectDigits = false;
    s.aspectCaretVisible = true;
    s.clock.arm(kAspectBlinkMs);
    s.doInvalidate();
}

bool isHudTriggerIndex(int idx) noexcept {
    return idx == 7 || idx == 8 || idx == 9 || idx == 17;
}

std::wstring readClipboardPlainText(HWND owner) {
    std::unique_lock clipLock(foundation::process_clipboard_mutex(), std::try_to_lock);
    if (!clipLock || !OpenClipboard(owner)) return {};
    struct Close { ~Close() { CloseClipboard(); } } close;
    std::wstring result;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* ptr = static_cast<const wchar_t*>(GlobalLock(h))) {
            struct Unlock { HANDLE handle; ~Unlock() { GlobalUnlock(handle); } } unlock{h};
            const size_t maxChars = GlobalSize(h) / sizeof(wchar_t);
            result.assign(ptr, wcsnlen_s(ptr, std::min<size_t>(maxChars, 1024)));
        }
    }
    return result;
}

} // namespace

bool editorHandleCanvasAction(StudioState& s, Action action) {
    auto& e = s.edit;
    if (action == Action::ChooseBg || action == Action::PasteBg) {
        bool cancelled = false;
        auto image = action == Action::ChooseBg ? chooseCanvasImage(s.hwnd, cancelled) : pasteCanvasImage(s.hwnd);
        if (!cancelled) installBackground(s, std::move(image));
        return true;
    }
    if (action == Action::NoBackground) {
        if (!e.canvas) return true;
        s.pushUndo();
        e.canvas = e.useCustomBg = false;
    } else if (action == Action::ResetCanvas) {
        s.pushUndo();
        e.canvas = e.useCustomBg = false;
        e.theme = 0;
        e.bgBlur = 0.f;
        e.canvasInset = e.canvasScale = 1.;
    } else if (action >= Action::AspectAuto && action <= Action::AspectApply) {
        const int mode = int(action) - int(Action::AspectAuto);
        int w = e.customAspectW, h = e.customAspectH;
        if (mode == kAspectCustom && s.aspectFocus >= 0) {
            auto read = [](const std::wstring& digits, int fallback) {
                if (digits.empty()) return fallback;
                int value = 0;
                for (wchar_t digit : digits) value = value * 10 + (digit - L'0');
                return std::clamp(value, 1, 4096);
            };
            w = read(s.aspectDraft[0], w);
            h = read(s.aspectDraft[1], h);
        }
        s.aspectFocus = -1;
        if (mode == e.aspectMode && w == e.customAspectW && h == e.customAspectH) {
            s.doInvalidate();
            return true;
        }
        s.pushUndo();
        e.aspectMode = mode;
        e.customAspectW = w;
        e.customAspectH = h;
    } else return false;
    refreshCanvas(s);
    return true;
}

void editorDropBackground(StudioState& s, WPARAM drop) {
    struct Drop {
        HDROP handle;
        ~Drop() { if (handle) DragFinish(handle); }
    } files{reinterpret_cast<HDROP>(drop)};
    if (s.stage != Stage::Editor || !s.clip || !files.handle || s.editorDrag != EditorDrag::None) return;
    const UINT n = DragQueryFileW(files.handle, 0, nullptr, 0);
    std::wstring path;
    if (n && n <= 32767) {
        path.resize(n);
        if (DragQueryFileW(files.handle, 0, path.data(), n + 1) != n) path.clear();
    }
    installBackground(s, loadCanvasImage(path));
}

bool editorHandleMouse(StudioState& s, UINT msg, WPARAM wp, LPARAM lp, LRESULT& out) {
    if (s.stage != Stage::Editor || !s.clip) return false;
    const float x = float(GET_X_LPARAM(lp)) / s.scale;
    const float y = float(GET_Y_LPARAM(lp)) / s.scale;

    if (msg == WM_NCHITTEST) {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(s.hwnd, &p);
        const float dx = float(p.x) / s.scale;
        const float dy = float(p.y) / s.scale;
        if (!editorAnyFloatingOpen(s) && dy >= 0.f && dy < kEditorTopBarH &&
            !editorPtIn(s.titleEditBox, dx, dy) && editorHitButton(s, dx, dy) < 0) {
            out = HTCAPTION;
        } else {
            out = HTCLIENT;
        }
        return true;
    }

    if (msg == WM_MOUSEWHEEL) {
        if (isTextInputActive(s) || editorAnyFloatingOpen(s)) { out = 0; return true; }
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (delta != 0) {
            const bool shift = (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0 || GetKeyState(VK_SHIFT) < 0;
            const int step = shift ? std::max(1, s.edit.frameRate) : 1;
            s.doPause();
            s.playhead = std::clamp(s.playhead + (delta > 0 ? step : -step), s.edit.first, std::max(s.edit.first, s.edit.end - 1));
            editorSyncSelectedClip(s);
            editorRebuildControls(s);
            s.doRequestPreview();
            s.doUpdateTitle(true);
            s.doInvalidate();
        }
        out = 0;
        return true;
    }

    if (msg == WM_RBUTTONUP) {
        const int idx = editorHitButton(s, x, y);
        if (idx >= 0 && s.buttons[size_t(idx)].action == Action::ToggleDrawerCanvas) {
            s.confirmingClose = false;
            if (s.edit.canvas) {
                s.pushUndo();
                s.edit.canvas = s.edit.useCustomBg = false;
                s.doRequestPreview(true);
                editorRebuildControls(s);
                s.doInvalidate();
            }
            out = 0;
            return true;
        }
        return false;
    }

    if (msg == WM_LBUTTONDOWN) {
        s.keyboard = false;
        s.tip.Hide();
        if (s.renamingTitle && !editorPtIn(s.titleEditBox, x, y)) editorCommitTitleRename(s);
        if (s.editingSubtitle && !editorPtIn(s.subtitleEditBox, x, y)) editorCommitSubtitleEdit(s);
        if (s.activeDrawer == DrawerTab::Aspect) {
            for (int field = 0; field < 2; ++field) {
                if (editorPtIn(s.aspectBoxes[size_t(field)], x, y)) {
                    focusAspect(s, field);
                    out = 0;
                    return true;
                }
            }
            const int hit = editorHitButton(s, x, y);
            if (s.aspectFocus >= 0 && (hit < 0 || s.buttons[size_t(hit)].action != Action::AspectApply))
                editorCancelInlineEdit(s, false);
        }

        // Z-Order Layer 1: Format Dropdown Menu.
        if (s.formatMenuOpen) {
            const auto entries = editorFormatEntries(s);
            for (size_t i = 0; i < s.formatItemBoxes.size() && i < entries.size(); ++i) {
                if (editorPtIn(s.formatItemBoxes[i], x, y)) {
                    const Action chosen = entries[i].action;
                    s.formatMenuOpen = false;
                    s.confirmingClose = false;
                    if (chosen != Action::ChoosePath && chosen != Action::SaveSrt) s.primaryExportAction = chosen;
                    editorRebuildControls(s);
                    s.doInvalidate();
                    s.doAct(chosen);
                    out = 0;
                    return true;
                }
            }
            if (editorPtIn(s.formatMenuBox, x, y)) { out = 0; return true; }
            const int hitBtn = editorHitButton(s, x, y);
            s.formatMenuOpen = false;
            editorRebuildControls(s);
            s.doInvalidate();
            if ((hitBtn >= 0 && s.buttons[size_t(hitBtn)].action == Action::ExportMenu) ||
                editorPtIn(s.previewStageBox, x, y)) { out = 0; return true; }
        }

        // Z-Order Layer 2: Speed Dropdown Menu.
        if (s.speedMenuOpen) {
            constexpr std::array<Action, 4> kSpeedActs{{Action::Speed05, Action::Speed10, Action::Speed15, Action::Speed20}};
            for (size_t i = 0; i < s.speedItemBoxes.size() && i < kSpeedActs.size(); ++i) {
                if (editorPtIn(s.speedItemBoxes[i], x, y)) {
                    s.speedMenuOpen = false;
                    s.confirmingClose = false;
                    editorRebuildControls(s);
                    s.doAct(kSpeedActs[i]);
                    out = 0;
                    return true;
                }
            }
            if (editorPtIn(s.speedMenuBox, x, y)) { out = 0; return true; }
            const int hitBtn = editorHitButton(s, x, y);
            s.speedMenuOpen = false;
            editorRebuildControls(s);
            s.doInvalidate();
            if ((hitBtn >= 0 && s.buttons[size_t(hitBtn)].action == Action::SpeedMenu) ||
                editorPtIn(s.previewStageBox, x, y)) { out = 0; return true; }
        }

        // Z-Order Layer 3: Top-Center Floating Popover (exclusively consumes inside bounds!).
        if (s.activeDrawer != DrawerTab::None && s.popoverBox.right > s.popoverBox.left) {
            if (editorPtIn(s.popoverBox, x, y)) {
                if (editorPtIn(s.subtitleEditBox, x, y)) { editorStartInlineSubtitle(s); out = 0; return true; }
                if (editorPtIn(s.zoomSliderBox, x, y) || editorPtIn(s.insetSliderBox, x, y) ||
                    editorPtIn(s.canvasScaleSliderBox, x, y) || editorPtIn(s.blurSliderBox, x, y)) {
                    s.confirmingClose = false;
                    s.doPause();
                    s.dragBeforeSnapshot = {s.edit, s.playhead, s.selectedClipIndex};
                    s.dragMutated = false;
                    s.editorDrag = editorPtIn(s.zoomSliderBox, x, y) ? EditorDrag::ZoomSlider
                                 : editorPtIn(s.insetSliderBox, x, y) ? EditorDrag::InsetSlider
                                 : editorPtIn(s.blurSliderBox, x, y) ? EditorDrag::BlurSlider
                                                                      : EditorDrag::CanvasScaleSlider;
                    SetCapture(s.hwnd);
                    applySliderDrag(s, x);
                    out = 0;
                    return true;
                }
                for (size_t i = 0; i < s.swatchBoxes.size(); ++i) {
                    if (i != kNoBackground && editorPtIn(s.swatchBoxes[i], x, y)) {
                        const bool custom = i == kImageBackground;
                        if (s.edit.canvas && s.customBackgroundActive() == custom &&
                            (custom || s.edit.theme == int(i))) { out = 0; return true; }
                        s.pushUndo();
                        s.edit.canvas = true;
                        s.edit.useCustomBg = custom;
                        if (i < kGradientCount) s.edit.theme = int(i);
                        refreshCanvas(s);
                        out = 0;
                        return true;
                    }
                }
                const int popHit = editorHitButton(s, x, y);
                if (popHit >= 0 && !editorButtonDisabled(s, s.buttons[size_t(popHit)].action)) {
                    s.pressed = popHit;
                    s.focus = popHit;
                    SetCapture(s.hwnd);
                    s.doInvalidate();
                }
                out = 0;
                return true;
            }
            const int hitOut = editorHitButton(s, x, y);
            if (!isHudTriggerIndex(hitOut)) {
                s.activeDrawer = DrawerTab::None;
                editorRebuildControls(s);
                s.doInvalidate();
                if (editorPtIn(s.previewStageBox, x, y) && !editorPtIn(s.hudIslandBox, x, y)) {
                    out = 0;
                    return true;
                }
            }
        }

        if (editorPtIn(s.titleEditBox, x, y)) { editorStartInlineTitle(s); out = 0; return true; }

        if (editorPtIn(s.hudIslandBox, x, y)) {
            const int hudHit = editorHitButton(s, x, y);
            if (hudHit >= 0) {
                s.pressed = hudHit;
                s.focus = hudHit;
                SetCapture(s.hwnd);
                s.doInvalidate();
            }
            out = 0;
            return true;
        }

        // Always-visible Auto-Zoom Sub-Track interval toggle.
        if (editorPtIn(s.timelineZoomBox, x, y)) {
            for (const auto& item : s.zoomBarItems) {
                if (!editorPtIn(item.box, x, y)) continue;
                s.confirmingClose = false;
                s.pushUndo();
                for (size_t ci : item.clickIndices) {
                    if (item.enabled) { if (s.edit.isClickEnabled(ci)) s.edit.toggleClick(ci); }
                    else { if (!s.edit.isClickEnabled(ci)) s.edit.toggleClick(ci); }
                }
                s.doRequestPreview(true);
                editorRebuildControls(s);
                s.doInvalidate();
                out = 0;
                return true;
            }
            out = 0;
            return true;
        }

        const bool inRuler = x >= s.timelineRulerBox.left - 10.f && x <= s.timelineRulerBox.right + 10.f &&
                             y >= s.timelineRulerBox.top && y <= s.timelineRulerBox.bottom;
        const bool inWave = x >= s.timelineWaveBox.left - 10.f && x <= s.timelineWaveBox.right + 10.f &&
                            y >= s.timelineWaveBox.top && y <= s.timelineWaveBox.bottom + 4.f;
        if (inWave || inRuler) {
            s.confirmingClose = false;
            s.doPause();
            const float distL = std::abs(x - editorFrameX(s, s.edit.first));
            const float distR = std::abs(x - editorFrameX(s, s.edit.end));
            if (!inRuler && inWave && std::min(distL, distR) <= 9.f) {
                s.dragBeforeSnapshot = {s.edit, s.playhead, s.selectedClipIndex};
                s.dragMutated = false;
                const float mid = (editorFrameX(s, s.edit.first) + editorFrameX(s, s.edit.end)) * 0.5f;
                s.editorDrag = (distL < distR || (distL == distR && x <= mid)) ? EditorDrag::TrimLeft : EditorDrag::TrimRight;
            } else {
                s.editorDrag = EditorDrag::Scrub;
            }
            SetCapture(s.hwnd);
            applyTimelineDrag(s, x);
            out = 0;
            return true;
        }

        const int hitBtn = editorHitButton(s, x, y);
        if (hitBtn >= 0) {
            const Action act = s.buttons[size_t(hitBtn)].action;
            if (act == Action::Delete && editorButtonDisabled(s, act)) {
                s.notice = std::wstring(tr(Sid::SplitBeforeDelete));
                s.doInvalidate();
            } else if (!editorButtonDisabled(s, act)) {
                s.pressed = hitBtn;
                s.focus = hitBtn;
                SetCapture(s.hwnd);
                s.doInvalidate();
            }
            out = 0;
            return true;
        }

        if (editorPtIn(s.previewVideoBox, x, y)) {
            s.confirmingClose = false;
            s.toggleFeedbackTick = GetTickCount64();
            s.toggleFeedbackPlayState = !s.playing;
            s.doAct(Action::Play);
            out = 0;
            return true;
        }
        out = 0;
        return true;
    }

    if (msg == WM_MOUSEMOVE) {
        if (s.editorDrag == EditorDrag::TrimLeft || s.editorDrag == EditorDrag::TrimRight || s.editorDrag == EditorDrag::Scrub) {
            applyTimelineDrag(s, x);
            out = 0;
            return true;
        }
        if (s.editorDrag == EditorDrag::ZoomSlider || s.editorDrag == EditorDrag::InsetSlider ||
            s.editorDrag == EditorDrag::CanvasScaleSlider || s.editorDrag == EditorDrag::BlurSlider) {
            applySliderDrag(s, x);
            out = 0;
            return true;
        }
        bool dirty = false;
        const bool inPopover = s.activeDrawer != DrawerTab::None && editorPtIn(s.popoverBox, x, y);
        const bool anyOpen = editorAnyFloatingOpen(s);
        const bool nextPrevHover = !anyOpen && editorPtIn(s.previewVideoBox, x, y) && !editorPtIn(s.hudIslandBox, x, y);
        if (nextPrevHover != s.previewHovered) { s.previewHovered = nextPrevHover; dirty = true; }

        int nextCustom = -1;
        int nextHover = -1;
        if (s.formatMenuOpen) {
            for (int i = 0; i < int(s.formatItemBoxes.size()); ++i)
                if (editorPtIn(s.formatItemBoxes[size_t(i)], x, y)) { nextCustom = 100 + i; break; }
        } else if (s.speedMenuOpen) {
            for (int i = 0; i < int(s.speedItemBoxes.size()); ++i)
                if (editorPtIn(s.speedItemBoxes[size_t(i)], x, y)) { nextCustom = 150 + i; break; }
        } else if (inPopover) {
            for (int i = 0; i < int(s.swatchBoxes.size()); ++i)
                if (i != kNoBackground && editorPtIn(s.swatchBoxes[size_t(i)], x, y)) { nextCustom = 200 + i; break; }
            if (nextCustom < 0) nextHover = editorHitButton(s, x, y);
        } else {
            if (!anyOpen) {
                for (int i = 0; i < int(s.zoomBarItems.size()); ++i)
                    if (editorPtIn(s.zoomBarItems[size_t(i)].box, x, y)) { nextCustom = 300 + i; break; }
            }
            nextHover = editorHitButton(s, x, y);
        }
        if (nextCustom != s.hoverCustomZone) { s.hoverCustomZone = nextCustom; dirty = true; }
        if (nextHover != s.hover) {
            s.keyboard = false;
            s.hover = nextHover;
            s.doTooltip(nextHover, true);
            dirty = true;
        }
        TRACKMOUSEEVENT ev{sizeof(ev), TME_LEAVE, s.hwnd, 0};
        TrackMouseEvent(&ev);
        if (dirty) s.doInvalidate();
        out = 0;
        return true;
    }

    if (msg == WM_MOUSELEAVE) {
        s.tip.Hide();
        s.hover = -1;
        s.hoverCustomZone = -1;
        s.previewHovered = false;
        s.doInvalidate();
        out = 0;
        return true;
    }

    if (msg == WM_CAPTURECHANGED) {
        s.pressed = -1;
        s.editorDrag = EditorDrag::None;
        s.dragMutated = false;
        s.doInvalidate();
        out = 0;
        return true;
    }

    if (msg == WM_LBUTTONUP) {
        const EditorDrag endedDrag = s.editorDrag;
        if (endedDrag == EditorDrag::TrimLeft || endedDrag == EditorDrag::TrimRight || endedDrag == EditorDrag::Scrub) {
            applyTimelineDrag(s, x);
            if (s.dragMutated && (endedDrag == EditorDrag::TrimLeft || endedDrag == EditorDrag::TrimRight)) {
                s.undoStack.push_back(s.dragBeforeSnapshot);
                if (s.undoStack.size() > 64) s.undoStack.erase(s.undoStack.begin());
                s.redoStack.clear();
                s.hasUnsavedEdits = true;
                s.exportedStale = true;
            }
        } else if (endedDrag == EditorDrag::ZoomSlider || endedDrag == EditorDrag::InsetSlider ||
                   endedDrag == EditorDrag::CanvasScaleSlider || endedDrag == EditorDrag::BlurSlider) {
            applySliderDrag(s, x);
            if (s.dragMutated) {
                s.undoStack.push_back(s.dragBeforeSnapshot);
                if (s.undoStack.size() > 64) s.undoStack.erase(s.undoStack.begin());
                s.redoStack.clear();
                s.hasUnsavedEdits = true;
                s.exportedStale = true;
                editorRebuildControls(s);
            }
        }
        s.editorDrag = EditorDrag::None;
        if (endedDrag != EditorDrag::None && (s.dragMutated || endedDrag == EditorDrag::Scrub) &&
            (s.customBackgroundActive() || s.edit.aspectMode != 0)) s.doRequestPreview();
        s.dragMutated = false;
        const int downIdx = s.pressed;
        s.pressed = -1;
        if (GetCapture() == s.hwnd) ReleaseCapture();
        if (downIdx >= 0 && downIdx < int(s.buttons.size()) && downIdx == editorHitButton(s, x, y)) {
            const Action act = s.buttons[size_t(downIdx)].action;
            if (!editorButtonDisabled(s, act)) {
                if (act == Action::Play) {
                    s.toggleFeedbackTick = GetTickCount64();
                    s.toggleFeedbackPlayState = !s.playing;
                }
                if (act != Action::Close) s.confirmingClose = false;
                s.doAct(act);
            } else s.doInvalidate();
        } else s.doInvalidate();
        out = 0;
        return true;
    }
    return false;
}

bool editorHandleKey(StudioState& s, UINT msg, WPARAM wp, LPARAM lp, LRESULT& out) {
    if (s.stage != Stage::Editor || !s.clip) return false;
    const bool textActive = isTextInputActive(s);
    if (s.aspectFocus >= 0) {
        aspectInput(s, msg, wp, lp);
        out = 0;
        return true;
    }

    if (msg == WM_CHAR) {
        if (!textActive) return false;
        const wchar_t ch = wchar_t(wp);
        if (ch < 32 || ch == 127) { out = 0; return true; }
        if (s.renamingTitle && !editorValidFilenameChar(ch)) { out = 0; return true; }
        auto& draft = s.renamingTitle ? s.titleDraft : s.subtitleDraft;
        if (draft.size() < 240) {
            s.inlineCaret = editorClampCaret(draft, s.inlineCaret);
            draft.insert(s.inlineCaret, 1, ch);
            ++s.inlineCaret;
            if (s.renamingTitle) editorRebuildControls(s);
            s.doInvalidate();
        }
        out = 0;
        return true;
    }

    if (msg != WM_KEYDOWN) return false;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    const bool alt = GetKeyState(VK_MENU) < 0;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    const bool repeat = (lp & (1LL << 30)) != 0;

    if (textActive) {
        if (!editorImeComposition().empty()) { out = 0; return true; }
        auto& draft = s.renamingTitle ? s.titleDraft : s.subtitleDraft;
        s.inlineCaret = editorClampCaret(draft, s.inlineCaret);
        bool mutated = false;
        if (wp == VK_ESCAPE) { if (!repeat) editorCancelInlineEdit(s, false); }
        else if (wp == VK_RETURN) { if (!repeat) editorCancelInlineEdit(s, true); }
        else if (wp == VK_LEFT) { s.inlineCaret = editorPrevCluster(draft, s.inlineCaret); s.doInvalidate(); }
        else if (wp == VK_RIGHT) { s.inlineCaret = editorNextCluster(draft, s.inlineCaret); s.doInvalidate(); }
        else if (wp == VK_HOME) { s.inlineCaret = 0; s.doInvalidate(); }
        else if (wp == VK_END) { s.inlineCaret = draft.size(); s.doInvalidate(); }
        else if (wp == VK_BACK && s.inlineCaret > 0) {
            const size_t prev = editorPrevCluster(draft, s.inlineCaret);
            draft.erase(prev, s.inlineCaret - prev);
            s.inlineCaret = prev;
            mutated = true;
        } else if (wp == VK_DELETE && s.inlineCaret < draft.size()) {
            const size_t next = editorNextCluster(draft, s.inlineCaret);
            draft.erase(s.inlineCaret, next - s.inlineCaret);
            mutated = true;
        } else if (ctrl && !alt && wp == 'A') { draft.clear(); s.inlineCaret = 0; mutated = true; }
        else if (ctrl && !alt && wp == 'V') {
            const auto pasted = editorSanitizeSingleLine(readClipboardPlainText(s.hwnd), s.renamingTitle);
            if (!pasted.empty() && draft.size() + pasted.size() <= 240) {
                draft.insert(s.inlineCaret, pasted);
                s.inlineCaret += pasted.size();
                mutated = true;
            }
        }
        if (mutated) { if (s.renamingTitle) editorRebuildControls(s); s.doInvalidate(); }
        out = 0;
        return true;
    }

    if (wp == VK_ESCAPE) {
        if (repeat) { out = 0; return true; }
        if (editorAnyFloatingOpen(s)) {
            editorCloseFloatingOverlays(s);
            editorRebuildControls(s);
            s.doInvalidate();
        } else if (s.hasUnsavedEdits && !s.confirmingClose) {
            s.confirmingClose = true;
            s.notice = std::wstring(tr(Sid::UnsavedEscConfirm));
            s.doInvalidate();
        } else s.doDismiss();
        out = 0;
        return true;
    }
    s.confirmingClose = false;

    if (ctrl && !alt) {
        if (wp == 'V') {
            if (!repeat && s.editorDrag == EditorDrag::None) s.doAct(Action::PasteBg);
            out = 0;
            return true;
        }
        if (!repeat && wp == 'S') { s.doAct(Action::Mp4); out = 0; return true; }
        if (!repeat && wp == 'C') { s.doAct(Action::CopyClip); out = 0; return true; }
        if (!repeat && !shift && wp == 'Z') { s.doAct(Action::Undo); out = 0; return true; }
        if (!repeat && (wp == 'Y' || (shift && wp == 'Z'))) { s.doAct(Action::Redo); out = 0; return true; }
        return false;
    }
    if (alt) return false;

    if (!repeat && !shift && wp == 'S') { s.doAct(Action::Split); out = 0; return true; }
    if (!repeat && !shift && wp == 'Q') { s.doAct(Action::TrimHead); out = 0; return true; }
    if (!repeat && !shift && wp == 'W') { s.doAct(Action::TrimTail); out = 0; return true; }
    if (!repeat && (wp == VK_DELETE || wp == VK_BACK)) { s.doAct(Action::Delete); out = 0; return true; }
    if (!repeat && wp == VK_SPACE) {
        s.toggleFeedbackTick = GetTickCount64();
        s.toggleFeedbackPlayState = !s.playing;
        s.doAct(Action::Play);
        out = 0;
        return true;
    }
    if (!repeat && wp == VK_F2) { editorStartInlineTitle(s); out = 0; return true; }
    if (wp == VK_LEFT || wp == VK_RIGHT) {
        s.doPause();
        const int step = shift ? std::max(1, s.edit.frameRate) : 1;
        s.playhead = std::clamp(s.playhead + (wp == VK_LEFT ? -step : step), s.edit.first, std::max(s.edit.first, s.edit.end - 1));
        editorSyncSelectedClip(s);
        editorRebuildControls(s);
        s.doRequestPreview();
        s.doUpdateTitle(true);
        s.doInvalidate();
        out = 0;
        return true;
    }
    if (wp == VK_HOME || wp == VK_END) {
        s.doPause();
        s.playhead = (wp == VK_HOME) ? s.edit.first : std::max(s.edit.first, s.edit.end - 1);
        editorSyncSelectedClip(s);
        editorRebuildControls(s);
        s.doRequestPreview();
        s.doUpdateTitle(true);
        s.doInvalidate();
        out = 0;
        return true;
    }
    if (wp == VK_TAB && !s.buttons.empty()) {
        const int n = int(s.buttons.size());
        s.focus = (s.focus + n + (shift ? -1 : 1)) % n;
        s.keyboard = true;
        s.doTooltip(s.focus, false);
        s.doInvalidate();
        out = 0;
        return true;
    }
    if (!repeat && wp == VK_RETURN && s.focus >= 0 && s.focus < int(s.buttons.size())) {
        const Action act = s.buttons[size_t(s.focus)].action;
        if (!editorButtonDisabled(s, act)) s.doAct(act);
        out = 0;
        return true;
    }
    return false;
}

bool editorHandleIme(StudioState& s, UINT msg, WPARAM, LPARAM lp, LRESULT& out) {
    if (s.stage != Stage::Editor || (!s.renamingTitle && !s.editingSubtitle)) return false;
    auto& comp = editorInlineCompositionRef();
    if (msg == WM_IME_ENDCOMPOSITION) {
        comp.clear();
        s.doInvalidate();
        out = 0;
        return true;
    }
    struct ImeGuard {
        HWND hwnd;
        HIMC ctx;
        ~ImeGuard() { if (ctx) ImmReleaseContext(hwnd, ctx); }
    } guard{s.hwnd, ImmGetContext(s.hwnd)};
    if (!guard.ctx) return false;
    if (msg == WM_IME_STARTCOMPOSITION) {
        comp.clear();
        const D2D1_RECT_F& box = s.renamingTitle ? s.titleEditBox : s.subtitleEditBox;
        POINT caret{LONG(std::lround((box.left + 8.f) * s.scale)), LONG(std::lround(box.bottom * s.scale))};
        COMPOSITIONFORM form{CFS_POINT, caret};
        ImmSetCompositionWindow(guard.ctx, &form);
        CANDIDATEFORM cand{0, CFS_CANDIDATEPOS, caret};
        ImmSetCandidateWindow(guard.ctx, &cand);
        out = 0;
        return true;
    }
    if (msg == WM_IME_COMPOSITION) {
        auto readStr = [&](DWORD kind) -> std::wstring {
            const LONG bytes = ImmGetCompositionStringW(guard.ctx, kind, nullptr, 0);
            if (bytes <= 0 || bytes > 4096) return {};
            std::wstring buf(size_t(bytes) / sizeof(wchar_t), L'\0');
            if (ImmGetCompositionStringW(guard.ctx, kind, buf.data(), DWORD(bytes)) <= 0) return {};
            return buf;
        };
        comp.clear();
        if (lp & GCS_RESULTSTR) {
            const auto committed = editorSanitizeSingleLine(readStr(GCS_RESULTSTR), s.renamingTitle);
            auto& draft = s.renamingTitle ? s.titleDraft : s.subtitleDraft;
            if (!committed.empty() && draft.size() + committed.size() <= 240) {
                s.inlineCaret = editorClampCaret(draft, s.inlineCaret);
                draft.insert(s.inlineCaret, committed);
                s.inlineCaret += committed.size();
                if (s.renamingTitle) editorRebuildControls(s);
            }
        }
        if (lp & GCS_COMPSTR) comp = readStr(GCS_COMPSTR);
        s.doInvalidate();
        out = 0;
        return true;
    }
    return false;
}

bool editorHandleCursor(StudioState& s, LPARAM lp) {
    if (s.stage != Stage::Editor || LOWORD(lp) != HTCLIENT || !s.hwnd) return false;
    POINT p{};
    if (!GetCursorPos(&p) || !ScreenToClient(s.hwnd, &p)) return false;
    const float x = float(p.x) / s.scale, y = float(p.y) / s.scale;
    const bool inRuler = x >= s.timelineRulerBox.left - 10.f && x <= s.timelineRulerBox.right + 10.f &&
                         y >= s.timelineRulerBox.top && y <= s.timelineRulerBox.bottom;
    const bool nearTrim = !editorAnyFloatingOpen(s) && !inRuler &&
                          x >= s.timelineWaveBox.left - 10.f && x <= s.timelineWaveBox.right + 10.f &&
                          y >= s.timelineWaveBox.top && y <= s.timelineWaveBox.bottom + 4.f &&
                          std::min(std::abs(x - editorFrameX(s, s.edit.first)), std::abs(x - editorFrameX(s, s.edit.end))) <= 9.f;
    LPCWSTR cursorId = IDC_ARROW;
    if (s.editorDrag == EditorDrag::TrimLeft || s.editorDrag == EditorDrag::TrimRight ||
        s.editorDrag == EditorDrag::ZoomSlider || s.editorDrag == EditorDrag::InsetSlider ||
        s.editorDrag == EditorDrag::CanvasScaleSlider || s.editorDrag == EditorDrag::BlurSlider ||
        editorPtIn(s.zoomSliderBox, x, y) || editorPtIn(s.insetSliderBox, x, y) ||
        editorPtIn(s.canvasScaleSliderBox, x, y) || editorPtIn(s.blurSliderBox, x, y) || nearTrim) {
        cursorId = IDC_SIZEWE;
    } else if (editorPtIn(s.titleEditBox, x, y) || editorPtIn(s.subtitleEditBox, x, y) ||
               editorPtIn(s.aspectBoxes[0], x, y) || editorPtIn(s.aspectBoxes[1], x, y)) {
        cursorId = IDC_IBEAM;
    } else if ((s.formatMenuOpen && editorPtIn(s.formatMenuBox, x, y)) ||
               (s.speedMenuOpen && editorPtIn(s.speedMenuBox, x, y)) ||
               (!editorAnyFloatingOpen(s) && (inRuler ||
                editorPtIn(s.timelineWaveBox, x, y) ||
                editorPtIn(s.timelineZoomBox, x, y) ||
                (editorPtIn(s.previewVideoBox, x, y) && !editorPtIn(s.hudIslandBox, x, y))))) {
        cursorId = IDC_HAND;
    } else {
        for (const auto& sw : s.swatchBoxes) if (editorPtIn(sw, x, y)) { cursorId = IDC_HAND; break; }
        if (cursorId == IDC_ARROW) {
            const int idx = editorHitButton(s, x, y);
            if (idx >= 0 && !editorButtonDisabled(s, s.buttons[size_t(idx)].action)) cursorId = IDC_HAND;
        }
    }
    SetCursor(LoadCursorW(nullptr, cursorId));
    return true;
}

} // namespace coop::capture_studio
