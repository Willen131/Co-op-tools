// Purpose: Studio zero-jitter layout, shortcuts, overwrite, preview export and border regression tests
// Entry: main
// Layer: L4 tests
// Thread: Single UI test thread plus Studio preview and export workers
// Ownership: Isolated portable sandbox directory and test-created windows only
// License: GPL-3.0
#include "../src/studio.cpp"
#include "memory.h"
#include <dwmapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <cmath>
#include <fstream>
#include <iostream>
#include <source_location>

using namespace coop::capture_studio;
using namespace coop::ui_d2d;
using coop::ToolId;

[[noreturn]] static void failAt(const char* expr, std::source_location where) {
    std::cerr << where.file_name() << ':' << where.line() << " " << where.function_name() << ": " << expr << '\n';
    throw std::runtime_error("studio regression assertion failed");
}
#define check(expr) do { if (!(expr)) failAt(#expr, std::source_location::current()); } while (false)

static void drainMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

template<class Pred>
static bool waitUntil(int timeoutMs, Pred pred) {
    const ULONGLONG deadline = GetTickCount64() + ULONGLONG(timeoutMs);
    do {
        drainMessages();
        if (pred()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 15, QS_ALLINPUT);
    } while (GetTickCount64() < deadline);
    drainMessages();
    return pred();
}

struct KeyStateGuard {
    BYTE saved[256]{};
    KeyStateGuard() { GetKeyboardState(saved); }
    ~KeyStateGuard() { SetKeyboardState(saved); }
    void set(bool ctrl, bool shift, bool alt = false) {
        BYTE state[256]{};
        memcpy(state, saved, sizeof(state));
        const auto mark = [&](int vk, bool down) {
            if (down) state[vk] |= 0x80;
            else state[vk] &= ~0x80;
        };
        mark(VK_CONTROL, ctrl);
        mark(VK_LCONTROL, ctrl);
        mark(VK_SHIFT, shift);
        mark(VK_LSHIFT, shift);
        mark(VK_MENU, alt);
        mark(VK_LMENU, alt);
        SetKeyboardState(state);
    }
};

struct TestStudio : Studio {
    bool interceptExport = false;
    Action interceptedAction = Action::None;
    explicit TestStudio(Source provider = nullptr) : Studio(provider) {}
    void doAct(Action a) override {
        if (interceptExport && a == Action::Mp4) {
            interceptedAction = a;
            return;
        }
        Studio::doAct(a);
    }
};

static void initVisibleStudio(TestStudio& s) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = Studio::proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = windowClass;
    check(RegisterClassW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);

    MONITORINFO mi{sizeof(mi)};
    POINT pt{10, 10};
    check(GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi) != FALSE);
    s.full = s.monitor = mi.rcMonitor;

    check(CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, windowClass, L"Studio Test", WS_POPUP,
                          s.monitor.left, s.monitor.top, 1, 1, nullptr, nullptr, wc.hInstance, &s) != nullptr);
    check(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                        reinterpret_cast<IUnknown**>(s.writer.GetAddressOf()))));
    s.clock.open(s.hwnd);
    s.subscription = SubscribeAppearanceWindow(s.hwnd, appearance);
    ImmAssociateContextEx(s.hwnd, nullptr, 0);
    s.layout();
    ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
    check(IsWindowVisible(s.hwnd) != FALSE);
}

static void attachSyntheticClip(TestStudio& s, const fs::path& cacheDirPath, int frames = 60, bool withAudio = true) {
    fs::create_directories(cacheDirPath);
    auto rec = std::make_unique<Recording>(cacheDirPath, 320, 180, withAudio, 30);
    std::vector<float> tone(size_t(samplesPerFrame) * 2, 0.f);
    for (int i = 0; i < frames; ++i) {
        Pixels frame(320 * 180, 0xff2b6e82);
        for (int y = 40; y < 120; ++y) frame[size_t(y) * 320 + size_t((i * 4) % 300)] = 0xffffffff;
        rec->append(frame.data(), i);
        if (withAudio) {
            for (int j = 0; j < samplesPerFrame; ++j)
                tone[size_t(2 * j)] = tone[size_t(2 * j + 1)] = float(0.15 * std::sin(j * 0.08));
            rec->sound(int64_t(i) * samplesPerFrame, tone);
        }
    }
    rec->clicks.push_back({15, 0.4, 0.6});
    rec->finish();
    s.clip = std::move(rec);
    s.edit = {};
    s.edit.frameRate = 30;
    s.edit.zoom = s.edit.canvas = true;
    s.edit.trim(0, frames, frames);
    s.listen = withAudio;
    s.playhead = 0;
    s.stage = Stage::Editor;
    editorResetSession(s, {});
    s.layout();
    s.requestPreview(true);
    s.previewWorker.drainSync();
    drainMessages();
    s.paint();
}

static LPARAM studioPoint(const Studio& s, float x, float y) {
    return MAKELPARAM(int(std::lround(x * s.scale)), int(std::lround(y * s.scale)));
}

static void checkSetupTip(TestStudio& s, int index, std::wstring_view expected, bool show = true) {
    // The tooltip is drawn, with no HWND text. Compare its width with the full
    // explanation, keeping shadow margins identical across Windows versions.
    s.tip.SetBackdropMode(BackdropMode::LayeredTranslucent);
    if (show) s.tooltip(index, false);
    check(s.tip.IsVisible());
    RECT actual{}, bar{};
    check(GetWindowRect(s.tip.Hwnd(), &actual) && GetWindowRect(s.hwnd, &bar));
    const auto box = s.buttons[index].box();
    TooltipSpec spec{};
    spec.label = expected;
    spec.dpiScale = s.scale;
    spec.anchorRectPx = {bar.left + box.left * s.scale, bar.top + box.top * s.scale,
                         bar.left + box.right * s.scale, bar.top + box.bottom * s.scale};
    spec.toolbarRectPx = {float(bar.left), float(bar.top), float(bar.right), float(bar.bottom)};
    TooltipLayout layout{};
    check(SUCCEEDED(ComputeExternalTooltipLayout(s.writer.Get(), spec, s.theme(), &layout)));
    check(std::abs(float(actual.right - actual.left) - layout.windowRectPx.Width()) <= 1.f);
    s.tip.Hide();
}

static void testSetupOrigin() {
    TestStudio s;
    initVisibleStudio(s);
    MONITORINFO info{sizeof(info)};
    check(GetMonitorInfoW(MonitorFromRect(&s.full, MONITOR_DEFAULTTONEAREST), &info));
    // Leave room below the crop and to the right for longer labels or a wrapped row.
    const RECT work = info.rcWork;
    const LONG cy = work.top + (work.bottom - work.top) / 4;
    const LONG cropWidth = ((work.right - work.left) / 2) & ~1L;
    const RECT region{work.left, cy - 40, work.left + cropWidth, cy + 40};
    Studio::onBorderSetupAdjusted(&s, region);
    RECT base{};
    check(GetWindowRect(s.hwnd, &base));
    check(s.lockedSetup && EqualRect(&s.lockedSetup->region, &region));
    const auto stationary = [&] {
        RECT current{};
        check(s.stage == Stage::Setup && EqualRect(&s.monitor, &region));
        check(GetWindowRect(s.hwnd, &current));
        check(current.left == base.left && current.top == base.top);
    };
    const auto move = [&](int index) {
        const auto& b = s.buttons[index];
        const float fraction = b.segmented() ? (b.active ? 0.25f : 0.75f) : 0.5f;
        const LPARAM p = studioPoint(s, b.origin.x + fraction * b.metrics.widthDip,
                                     b.origin.y + b.metrics.heightDip * 0.5f);
        SendMessageW(s.hwnd, WM_MOUSEMOVE, 0, p);
        check(s.hover == index);
        stationary();
        return p;
    };
    check(s.buttons.size() == 9);
    for (int i = 0; i < int(s.buttons.size()); ++i) move(i);
    for (auto action : {Action::Countdown, Action::Cursor, Action::FrameRate, Action::SystemAudio,
                        Action::Microphone, Action::Zoom}) {
        for (int n = 0; n < 2; ++n) {
            const auto it = std::find_if(s.buttons.begin(), s.buttons.end(),
                                         [action](const Button& b) { return b.action == action; });
            check(it != s.buttons.end());
            const int index = int(it - s.buttons.begin());
            const bool active = it->active;
            const auto audio = s.audio;
            const LPARAM p = move(index);
            SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, p);
            check(s.pressed == index);
            stationary();
            SendMessageW(s.hwnd, WM_LBUTTONUP, 0, p);
            stationary();
            check(s.buttons[index].action == action);
            check(s.buttons[index].active != active);
            check((s.audio != audio) == (action == Action::SystemAudio || action == Action::Microphone));
        }
    }
    // A constrained work area may push the bar inward, without overwriting its anchor.
    MonitorWorkArea constrained{};
    constrained.workAreaPx = {float(base.left - 100), float(base.top - 100),
                              float(base.left + 200), float(base.top + 100)};
    const auto shifted = s.barOrigin({}, &constrained, {}, 230, 110);
    check(shifted.x == base.left - 30 && shifted.y == base.top - 10);
    const auto restored = s.barOrigin({}, &constrained, {}, 200, 100);
    check(restored.x == base.left && restored.y == base.top);
    s.stage = Stage::Countdown;
    s.layout();
    check(!s.lockedSetup);
    s.dismiss();
}

static void testCountdownToggle() {
    const auto original = CurrentAppearance();
    TestStudio s;
    initVisibleStudio(s);
    for (bool chinese : {true, false}) {
        auto appearanceState = original;
        appearanceState.language = chinese ? "zh" : "en";
        PublishAppearance(appearanceState);
        drainMessages();
        s.layout();
        const auto verify = [&](bool enabled) {
            check(s.stage == Stage::Setup && s.countdown == enabled && s.buttons.size() > 2);
            const auto& b = s.buttons[2];
            check(b.action == Action::Countdown && !b.segmented() && b.active == enabled);
            check(b.icon == IconId::ActNumber);
            check(b.label == (chinese ? (enabled ? L"3秒倒计时" : L"立即开始")
                                      : (enabled ? L"3s Countdown" : L"Start Now")));
            PillMetrics measured{};
            check(SUCCEEDED(MeasureDynamicPill(s.writer.Get(), {b.icon, b.label, {}},
                                               s.style, s.theme(), &measured)));
            check(std::abs(b.metrics.widthDip - measured.widthDip) < 0.01f);
            const auto box = b.box();
            check(box.left >= 0 && box.top >= 0 && box.right <= s.width && box.bottom <= s.height);
            for (const auto& other : s.buttons) {
                if (&other == &b) continue;
                const auto r = other.box();
                check(r.right <= box.left || box.right <= r.left || r.bottom <= box.top || box.bottom <= r.top);
            }
            const auto expected = chinese ? L"录制前倒计时：关闭立即开始，开启延迟 3 秒开始"
                                          : L"Pre-record countdown: start immediately when off, or after 3s delay when on";
            check(tr(Sid::CountdownTip) == expected);
            checkSetupTip(s, 2, expected);
        };
        verify(false);
        for (float fraction : {0.25f, 0.75f}) {
            for (bool enabled : {true, false}) {
                const auto box = s.buttons[2].box();
                const float x = box.left + (box.right - box.left) * fraction;
                const LPARAM point = studioPoint(s, x, (box.top + box.bottom) / 2);
                SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, point);
                check(s.pressed == 2 && s.pressedSecond == (fraction > 0.5f));
                SendMessageW(s.hwnd, WM_LBUTTONUP, 0, point);
                verify(enabled);
            }
        }
    }
    s.dismiss();
    PublishAppearance(original);
    drainMessages();
}

static void checkAudioButtons(const Studio& s, Audio expected) {
    check(s.stage == Stage::Setup && s.buttons.size() == 9 && s.audio == expected);
    const auto& speaker = s.buttons[5];
    const auto& mic = s.buttons[6];
    const bool loopback = expected == Audio::Loopback || expected == Audio::Both;
    const bool microphone = expected == Audio::Microphone || expected == Audio::Both;
    check(speaker.action == Action::SystemAudio && speaker.active == loopback);
    check(mic.action == Action::Microphone && mic.active == microphone);
    for (const auto* button : {&speaker, &mic}) {
        check(button->metrics.widthDip == 36.f && button->metrics.heightDip == 36.f);
    }
    check(speaker.icon == (loopback ? IconId::ActSpeaker : IconId::ActSpeakerMute));
    check(mic.icon == (microphone ? IconId::ActMic : IconId::ActMicMute));
    check(speaker.label == tr(loopback ? Sid::SystemAudioOn : Sid::SystemAudioOff));
    check(mic.label == tr(microphone ? Sid::MicrophoneOn : Sid::MicrophoneOff));
    check(!speaker.label.empty() && !mic.label.empty() && speaker.label != mic.label);
}

static void testAudioToggles() {
    TestStudio s;
    initVisibleStudio(s);
    KeyStateGuard keys;
    keys.set(false, false);
    RECT base{};
    check(GetWindowRect(s.hwnd, &base));
    // A user-positioned toolbar cannot be snapped back to its initial placement.
    check(SetWindowPos(s.hwnd, nullptr, base.left + 11, base.top - 7,
                       0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER));
    check(GetWindowRect(s.hwnd, &base));
    const auto point = [&](int index) {
        const auto box = s.buttons[index].box();
        return studioPoint(s, (box.left + box.right) / 2, (box.top + box.bottom) / 2);
    };
    checkAudioButtons(s, Audio::Off);
    const auto speaker = point(5), mic = point(6);
    const auto verify = [&](Audio expected) {
        checkAudioButtons(s, expected);
        RECT current{};
        check(GetWindowRect(s.hwnd, &current) && EqualRect(&base, &current));
        check(point(5) == speaker && point(6) == mic);
    };
    // Crossing into the adjacent button before release must not toggle either input.
    SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, speaker);
    SendMessageW(s.hwnd, WM_LBUTTONUP, 0, mic);
    verify(Audio::Off);
    const auto click = [&](LPARAM p, Audio expected) {
        SendMessageW(s.hwnd, WM_MOUSEMOVE, 0, p);
        const int index = p == speaker ? 5 : 6;
        check(s.hover == index);
        checkSetupTip(s, index, s.buttons[index].label);
        SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, p);
        check(s.pressed == index);
        SendMessageW(s.hwnd, WM_LBUTTONUP, 0, p);
        verify(expected);
    };
    click(speaker, Audio::Loopback);
    click(mic, Audio::Both);
    click(speaker, Audio::Microphone);
    click(mic, Audio::Off);
    // Traverse the same four states in reverse using Space, Enter and Shift+Tab.
    const auto activate = [&](int index, WPARAM key, Audio expected) {
        check(s.focus == index);
        SendMessageW(s.hwnd, WM_MOUSEMOVE, 0, index == 5 ? mic : speaker);
        SendMessageW(s.hwnd, WM_KEYDOWN, key, 0);
        verify(expected);
        check(s.keyboard && s.tip.IsVisible());
        checkSetupTip(s, index, s.buttons[index].label, false);
        SendMessageW(s.hwnd, WM_KEYDOWN, key, 1LL << 30);
        verify(expected);
    };
    activate(6, VK_SPACE, Audio::Microphone);
    keys.set(false, true);
    SendMessageW(s.hwnd, WM_KEYDOWN, VK_TAB, 0);
    keys.set(false, false);
    activate(5, VK_RETURN, Audio::Both);
    SendMessageW(s.hwnd, WM_KEYDOWN, VK_TAB, 0);
    activate(6, VK_RETURN, Audio::Loopback);
    keys.set(false, true);
    SendMessageW(s.hwnd, WM_KEYDOWN, VK_TAB, 0);
    keys.set(false, false);
    activate(5, VK_SPACE, Audio::Off);
    // CS_DBLCLKS replaces the second down message of a rapid pair of clicks.
    click(mic, Audio::Microphone);
    SendMessageW(s.hwnd, WM_MOUSELEAVE, 0, 0);
    SendMessageW(s.hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, mic);
    check(s.pressed == 6);
    SendMessageW(s.hwnd, WM_LBUTTONUP, 0, mic);
    check(s.hover == 6);
    verify(Audio::Off);
    s.dismiss();
}

static void testAudioLayout() {
    TestStudio s;
    initVisibleStudio(s);
    const auto original = CurrentAppearance();
    std::array<bool, size_t(StudioLang::Count)> seen{};
    for (auto locale : SupportedHudLanguageCodes()) {
        auto appearanceState = original;
        appearanceState.language = locale;
        PublishAppearance(appearanceState);
        seen.at(size_t(currentStudioLang())) = true;
        check(tr(Sid::SystemAudioOn) != tr(Sid::SystemAudioOff));
        check(tr(Sid::MicrophoneOn) != tr(Sid::MicrophoneOff));
        for (float scale : {1.f, 1.25f, 1.5f, 2.f, 3.f}) {
            s.scale = s.style.dpiScale = scale;
            const float limit = 1440.f / scale;
            std::array<D2D1_RECT_F, 9> baseline{};
            for (Audio mode : {Audio::Off, Audio::Loopback, Audio::Microphone, Audio::Both}) {
                s.audio = mode;
                s.layoutBar(limit);
                checkAudioButtons(s, mode);
                check(s.width <= limit);
                const auto speaker = s.buttons[5].box(), mic = s.buttons[6].box();
                check(speaker.top == mic.top);
                check(locale == "ar" ? mic.right <= speaker.left : speaker.right <= mic.left);
                for (size_t i = 0; i < s.buttons.size(); ++i) {
                    const auto box = s.buttons[i].box();
                    check(box.left >= 0 && box.top >= 0 && box.right <= s.width && box.bottom <= s.height);
                    if (mode == Audio::Off) baseline[i] = box;
                    else check(box.left == baseline[i].left && box.right == baseline[i].right &&
                               box.top == baseline[i].top && box.bottom == baseline[i].bottom);
                    for (size_t j = 0; j < i; ++j) {
                        const auto r = s.buttons[j].box();
                        check(r.right <= box.left || box.right <= r.left || r.bottom <= box.top || box.bottom <= r.top);
                    }
                }
            }
        }
    }
    check(std::all_of(seen.begin(), seen.end(), [](bool visited) { return visited; }));
    s.dismiss();
    PublishAppearance(original);
    drainMessages();
}

static void testPlayheadScrub(const fs::path& cacheRoot) {
    TestStudio s;
    initVisibleStudio(s);
    attachSyntheticClip(s, cacheRoot / L"scrub", 60, false);
    KeyStateGuard keys;
    keys.set(false, false);
    const auto cap = [&](int frame) {
        return studioPoint(s, editorFrameX(s, frame), s.timelineWaveBox.top);
    };
    const auto checkPosition = [&](int frame, EditorDrag drag) {
        check(s.playhead == frame && s.editorDrag == drag);
        check(s.edit.clips.size() == 1 && s.edit.first == 0 && s.edit.end == 60);
        check(s.undoStack.empty() && !s.hasUnsavedEdits);
    };

    // At frame zero the cap shares an edge with the left trim handle. Round
    // toward the ruler so fractional DPI cannot push the hit below the seam.
    checkPosition(0, EditorDrag::None);
    const LPARAM seam = MAKELPARAM(int(std::lround(editorFrameX(s, s.playhead) * s.scale)),
                                  int(std::floor(s.timelineWaveBox.top * s.scale)));
    SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, seam);
    checkPosition(0, EditorDrag::Scrub);
    SendMessageW(s.hwnd, WM_MOUSEMOVE, MK_LBUTTON, cap(18));
    checkPosition(18, EditorDrag::Scrub);
    SendMessageW(s.hwnd, WM_LBUTTONUP, 0, cap(18));
    checkPosition(18, EditorDrag::None);

    const LPARAM center = cap(s.playhead);
    SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, center);
    checkPosition(18, EditorDrag::Scrub);
    SendMessageW(s.hwnd, WM_LBUTTONUP, 0, center);
    checkPosition(18, EditorDrag::None);

    SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, cap(s.playhead));
    checkPosition(18, EditorDrag::Scrub);
    for (int frame : {19, 20, 28, 36, 35, 30}) {
        SendMessageW(s.hwnd, WM_MOUSEMOVE, MK_LBUTTON, cap(frame));
        checkPosition(frame, EditorDrag::Scrub);
    }
    SendMessageW(s.hwnd, WM_LBUTTONUP, 0, cap(30));
    checkPosition(30, EditorDrag::None);
    check(GetCapture() != s.hwnd);

    const auto split = std::find_if(s.buttons.begin(), s.buttons.end(),
        [](const Button& b) { return b.action == Action::Split; });
    check(split != s.buttons.end());
    const auto box = split->box();
    const LPARAM button = studioPoint(s, (box.left + box.right) / 2, (box.top + box.bottom) / 2);
    SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, button);
    SendMessageW(s.hwnd, WM_LBUTTONUP, 0, button);
    check(s.edit.clips.size() == 2 && s.edit.clips[0].end == 30 && s.edit.clips[1].begin == 30);
    s.playhead = 45;
    SendMessageW(s.hwnd, WM_KEYDOWN, 'S', 0);
    check(s.edit.clips.size() == 3 && s.edit.clips[1].end == 45 && s.edit.clips[2].begin == 45);
    s.dismiss();
    drainMessages();
}

#include "canvas_regression.h"

static void testZeroJitterLayout(const fs::path& cacheRoot) {
    TestStudio s;
    initVisibleStudio(s);
    attachSyntheticClip(s, cacheRoot / L"jitter", 60, true);

    MONITORINFO mi{sizeof(mi)};
    check(GetMonitorInfoW(MonitorFromWindow(s.hwnd, MONITOR_DEFAULTTOPRIMARY), &mi) != FALSE);
    const int customX = mi.rcWork.left + 72;
    const int customY = mi.rcWork.top + 48;
    check(SetWindowPos(s.hwnd, nullptr, customX, customY, 0, 0,
                       SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    RECT baseRect{};
    check(GetWindowRect(s.hwnd, &baseRect) != FALSE);
    check(baseRect.left == customX && baseRect.top == customY);
    check(int(s.buttons.size()) > kEditorMp4ButtonIndex);
    const auto playBox0 = s.buttons[kEditorPlayButtonIndex].box();
    const float basePlayW = playBox0.right - playBox0.left;

    auto assertStable = [&] {
        RECT cur{};
        check(GetWindowRect(s.hwnd, &cur) != FALSE);
        check(EqualRect(&baseRect, &cur) != FALSE);
        check(int(s.buttons.size()) > kEditorPlayButtonIndex);
        const auto pb = s.buttons[kEditorPlayButtonIndex].box();
        check(std::abs((pb.right - pb.left) - basePlayW) < 0.01f);
        s.paint();
    };

    // Play, Pause, and play-to-end auto-stop.
    s.act(Action::Play);
    check(s.playing);
    assertStable();
    s.act(Action::Play);
    check(!s.playing);
    assertStable();
    s.playhead = s.edit.end - 2;
    s.act(Action::Play);
    check(waitUntil(3000, [&] { return !s.playing; }));
    assertStable();

    // Split into 3 segments, select 2/3, True Ripple Delete, Undo, Redo, and all 4 speeds.
    s.playhead = 20;
    s.act(Action::Split);
    s.playhead = 40;
    s.act(Action::Split);
    check(s.edit.clips.size() == 3 && (s.edit.end - s.edit.first) == 60);
    assertStable();
    s.playhead = 25;
    editorSyncSelectedClip(s);
    check(s.selectedClipIndex == 1);
    s.act(Action::Delete);
    check(s.edit.clips.size() == 2 && (s.edit.end - s.edit.first) == 40);
    assertStable();
    s.act(Action::Undo);
    check(s.edit.clips.size() == 3 && (s.edit.end - s.edit.first) == 60);
    assertStable();
    s.act(Action::Redo);
    check(s.edit.clips.size() == 2 && (s.edit.end - s.edit.first) == 40);
    assertStable();
    s.act(Action::Undo);
    check(s.edit.clips.size() == 3);
    for (auto [actId, factor] : std::array<std::pair<Action, double>, 4>{{
             {Action::Speed05, 0.5}, {Action::Speed10, 1.0},
             {Action::Speed15, 1.5}, {Action::Speed20, 2.0}}}) {
        s.act(actId);
        const auto* seg = s.edit.segmentAt(s.playhead);
        check(seg != nullptr && std::abs(seg->speedFactor() - factor) < 0.01);
        assertStable();
    }

    // Single-segment Delete is rejected gently without mutating clips or undoStack.
    s.act(Action::Reset);
    check(s.edit.clips.size() == 1);
    const size_t undoBeforeSingleDel = s.undoStack.size();
    s.act(Action::Delete);
    check(s.edit.clips.size() == 1 && s.undoStack.size() == undoBeforeSingleDel && !s.notice.empty());
    assertStable();

    // Mute toggle + Canvas toggle + Swatch click + Right-click quick-off.
    s.act(Action::Listen);
    assertStable();
    s.act(Action::Listen);
    assertStable();
    s.act(Action::Canvas);
    assertStable();
    s.act(Action::ToggleDrawerCanvas);
    check(s.activeDrawer == DrawerTab::Canvas && s.swatchBoxes.size() == 9);
    assertStable();
    clickEditorBox(s, s.swatchBoxes[3]);
    check(s.edit.canvas && s.edit.theme == 3);
    checkBackgroundRow(s);
    const int pillIndex = s.hover;
    s.focus = pillIndex - 1;
    SendMessageW(s.hwnd, WM_KEYDOWN, VK_TAB, 0);
    check(s.focus == pillIndex && s.keyboard);
    SendMessageW(s.hwnd, WM_KEYDOWN, VK_RETURN, 0);
    check(!s.edit.canvas && s.buttons[pillIndex].active && s.edit.theme == 3);
    clickEditorBox(s, s.swatchBoxes[3]);
    s.act(Action::ToggleDrawerCanvas);
    check(s.activeDrawer == DrawerTab::None);
    assertStable();
    {
        const auto& cb = s.buttons[kEditorCanvasPillIndex].box();
        const LPARAM lp = MAKELPARAM(int(std::lround((cb.left + cb.right) * 0.5f * s.scale)),
                                     int(std::lround((cb.top + cb.bottom) * 0.5f * s.scale)));
        SendMessageW(s.hwnd, WM_RBUTTONDOWN, MK_RBUTTON, lp);
        SendMessageW(s.hwnd, WM_RBUTTONUP, 0, lp);
        check(!s.edit.canvas);
        assertStable();
    }

    // All 4 Top-Center Floating Popovers + Format Dropdown have 0px drift and strict Z-order click isolation.
    const float basePreviewH = s.previewStageBox.bottom - s.previewStageBox.top;
    POINT topBarScreen{LONG(std::lround(12.f * s.scale)), LONG(std::lround(12.f * s.scale))};
    ClientToScreen(s.hwnd, &topBarScreen);
    check(SendMessageW(s.hwnd, WM_NCHITTEST, 0, MAKELPARAM(topBarScreen.x, topBarScreen.y)) == HTCAPTION);
    for (Action toggle : {Action::ToggleDrawerCamera, Action::ToggleDrawerCanvas,
                          Action::ToggleDrawerAspect, Action::ToggleDrawerSub}) {
        s.act(toggle);
        assertStable();
        const float curPreviewH = s.previewStageBox.bottom - s.previewStageBox.top;
        check(std::abs(curPreviewH - basePreviewH) < 0.5f);
        check(SendMessageW(s.hwnd, WM_NCHITTEST, 0, MAKELPARAM(topBarScreen.x, topBarScreen.y)) == HTCLIENT);
        const float zX = std::max(s.popoverBox.left + 2.f, s.previewVideoBox.left + 2.f);
        const float zY = s.popoverBox.top + 2.f;
        check(editorPtIn(s.popoverBox, zX, zY) && editorPtIn(s.previewVideoBox, zX, zY));
        check(!s.playing);
        const LPARAM zLp = MAKELPARAM(int(std::lround(zX * s.scale)), int(std::lround(zY * s.scale)));
        SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, zLp);
        SendMessageW(s.hwnd, WM_LBUTTONUP, 0, zLp);
        check(!s.playing && s.activeDrawer != DrawerTab::None);
        s.act(toggle);
        assertStable();
    }
    s.act(Action::ExportMenu);
    check(s.formatMenuOpen && !s.formatItemBoxes.empty());
    assertStable();
    s.act(Action::ExportMenu);
    check(!s.formatMenuOpen);
    assertStable();
    testCanvasControls(s);
    s.dismiss();
    drainMessages();
}

static void testShortcutsAndUndoRedo(const fs::path& cacheRoot) {
    TestStudio s;
    initVisibleStudio(s);
    attachSyntheticClip(s, cacheRoot / L"keys", 60, false);

    KeyStateGuard keys;
    s.playhead = 30;
    s.interceptExport = true;
    s.interceptedAction = Action::None;
    keys.set(true, false);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'S', 0);
    check(s.edit.clips.size() == 1);
    check(s.interceptedAction == Action::Mp4);
    s.interceptExport = false;

    keys.set(false, false);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'S', 0);
    check(s.edit.clips.size() == 2);

    // Ctrl+Z -> Undo split, Ctrl+Y -> Redo split, Ctrl+Shift+Z -> Redo split.
    keys.set(true, false);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.clips.size() == 1);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Y', 0);
    check(s.edit.clips.size() == 2);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.clips.size() == 1);
    keys.set(true, true);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.clips.size() == 2);

    // Multi-segment selection + True Ripple Delete (VK_DELETE) + Ctrl+Z / Ctrl+Y.
    keys.set(false, false);
    s.playhead = 45;
    SendMessageW(s.hwnd, WM_KEYDOWN, 'S', 0);
    check(s.edit.clips.size() == 3 && (s.edit.end - s.edit.first) == 60);
    s.playhead = 35;
    editorSyncSelectedClip(s);
    check(s.selectedClipIndex == 1);
    SendMessageW(s.hwnd, WM_KEYDOWN, VK_DELETE, 0);
    check(s.edit.clips.size() == 2 && (s.edit.end - s.edit.first) == 45);
    keys.set(true, false);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.clips.size() == 3 && (s.edit.end - s.edit.first) == 60);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Y', 0);
    check(s.edit.clips.size() == 2 && (s.edit.end - s.edit.first) == 45);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.clips.size() == 3 && (s.edit.end - s.edit.first) == 60);

    // Q (TrimHead) & W (TrimTail) + Undo/Redo.
    keys.set(false, false);
    s.playhead = 36;
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Q', 0);
    check(s.edit.length() == 54 && s.edit.clips[1].begin == 36);
    keys.set(true, false);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.length() == 60 && s.edit.clips[1].begin == 30);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Y', 0);
    check(s.edit.length() == 54);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.length() == 60);
    keys.set(false, false);
    s.playhead = 40;
    SendMessageW(s.hwnd, WM_KEYDOWN, 'W', 0);
    check(s.edit.length() == 55 && s.edit.clips[1].end == 40);
    keys.set(true, false);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.length() == 60 && s.edit.clips[1].end == 45);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Y', 0);
    check(s.edit.length() == 55);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.length() == 60);

    // 4-Speed & Undo/Redo.
    s.playhead = 35;
    editorSyncSelectedClip(s);
    s.act(Action::Speed05);
    s.act(Action::Speed15);
    s.act(Action::Speed20);
    check(std::abs(s.edit.segmentAt(s.playhead)->speedFactor() - 2.0) < 0.01);
    keys.set(true, false);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(std::abs(s.edit.segmentAt(s.playhead)->speedFactor() - 1.5) < 0.01);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(std::abs(s.edit.segmentAt(s.playhead)->speedFactor() - 0.5) < 0.01);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Y', 0);
    check(std::abs(s.edit.segmentAt(s.playhead)->speedFactor() - 1.5) < 0.01);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(std::abs(s.edit.segmentAt(s.playhead)->speedFactor() - 0.5) < 0.01);

    // Trim drag & Undo/Redo.
    keys.set(false, false);
    const int marginPx = int(std::lround(18.f * s.scale));
    const int waveY = int(std::lround((s.height - 68.f) * s.scale));
    const int dragX = marginPx + int(std::lround((s.width - 36.f) * 0.25f * s.scale));
    SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(marginPx, waveY));
    SendMessageW(s.hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(dragX, waveY));
    SendMessageW(s.hwnd, WM_LBUTTONUP, 0, MAKELPARAM(dragX, waveY));
    const int trimmedFirst = s.edit.first;
    check(trimmedFirst > 0);
    keys.set(true, false);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.first == 0);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Y', 0);
    check(s.edit.first == trimmedFirst);

    // Reset clamps playhead safely into [edit.first, edit.end - 1], and Undo restores it.
    s.playhead = std::max(s.edit.first, s.edit.end - 1);
    const int preResetPlayhead = s.playhead;
    check(preResetPlayhead >= 60);
    s.act(Action::Reset);
    check(s.edit.length() == 60 && s.playhead >= s.edit.first && s.playhead < s.edit.end);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.playhead == preResetPlayhead);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Y', 0);
    check(s.edit.length() == 60 && s.playhead >= s.edit.first && s.playhead < s.edit.end);

    // Per-click Auto-Zoom interval toggle in timelineZoomBox + Renderer verification + Ctrl+Z.
    s.previewWorker.drainSync();
    drainMessages();
    check(s.edit.zoom && s.edit.isClickEnabled(0) && !s.zoomBarItems.empty());
    Renderer probe;
    Pixels zoomedPx, disabledPx, noZoomPx, restoredPx;
    probe.render(*s.clip, s.edit, 24, zoomedPx);
    Edit noZoom = s.edit;
    noZoom.zoom = false;
    noZoom.ripples = false;
    probe.reset();
    probe.render(*s.clip, noZoom, 24, noZoomPx);
    check(zoomedPx != noZoomPx);
    clickEditorBox(s, s.zoomBarItems[0].box);
    check(!s.edit.isClickEnabled(0));
    s.previewWorker.drainSync();
    drainMessages();
    probe.reset();
    probe.render(*s.clip, s.edit, 24, disabledPx);
    check(disabledPx == noZoomPx);
    keys.set(true, false);
    SendMessageW(s.hwnd, WM_KEYDOWN, 'Z', 0);
    check(s.edit.isClickEnabled(0));
    s.previewWorker.drainSync();
    drainMessages();
    probe.reset();
    probe.render(*s.clip, s.edit, 24, restoredPx);
    check(restoredPx == zoomedPx);

    // isTextInputActive() shortcut guard on inline filename edit (titleEditBox).
    keys.set(false, false);
    clickEditorBox(s, s.titleEditBox);
    check(isTextInputActive(s) && s.renamingTitle);
    s.playhead = 30;
    const std::wstring draft0 = s.titleDraft;
    for (auto [vk, ch] : std::array<std::pair<WPARAM, wchar_t>, 4>{{
             {'S', L's'}, {'Q', L'q'}, {'W', L'w'}, {VK_SPACE, L' '}}}) {
        SendMessageW(s.hwnd, WM_KEYDOWN, vk, 0);
        SendMessageW(s.hwnd, WM_CHAR, ch, 1);
    }
    check(s.titleDraft == draft0 + L"sqw ");
    check(s.edit.clips.size() == 1 && s.edit.length() == 60 && !s.playing);
    SendMessageW(s.hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    check(!isTextInputActive(s));

    s.dismiss();
    drainMessages();
}

static void testOverwriteAndConcurrentPreview(const fs::path& cacheRoot) {
    TestStudio s;
    initVisibleStudio(s);
    attachSyntheticClip(s, cacheRoot / L"overwrite", 30, false);

    const fs::path target = fs::current_path() / (L"reg-overwrite-" + std::to_wstring(GetCurrentProcessId()) + L".mp4");
    const fs::path concTarget = fs::current_path() / (L"reg-concurrent-" + std::to_wstring(GetCurrentProcessId()) + L".mp4");
    fs::remove(target);
    fs::remove(concTarget);

    std::atomic_int prog{};
    exportClip({}, *s.clip, s.edit, Format::Mp4, target, prog);
    const auto origSize = fs::file_size(target);
    check(origSize > 0);

    Edit shortEdit = s.edit;
    shortEdit.trim(0, 5, s.clip->count());
    bool rejected = false;
    try { exportClip({}, *s.clip, shortEdit, Format::Mp4, target, prog); }
    catch (const std::runtime_error&) { rejected = true; }
    check(rejected && fs::file_size(target) == origSize);

    exportClip({}, *s.clip, shortEdit, Format::Mp4, target, prog, true);
    check(fs::is_regular_file(target) && fs::file_size(target) > 0 && fs::file_size(target) != origSize);

    // Double-Enter inline overwrite confirmation in Files.h.
    Files picker;
    picker.open(fs::current_path(), L".mp4", false);
    picker.set(target.filename().wstring());
    check(picker.enter().empty());
    check(!picker.error.empty() && picker.confirmOverwrite == target && !picker.overwriteConfirmed);
    const fs::path confirmed = picker.enter();
    check(confirmed == target && picker.error.empty() && picker.overwriteConfirmed);

    // Concurrent preview + accept() queues pendingExport and writes MP4 once preview settles.
    s.destination = Action::Mp4;
    s.requestPreview(true);
    s.accept(concTarget, true);
    check(s.pendingExport.has_value() && s.pendingExport->path == concTarget);
    check(waitUntil(15000, [&] {
        return !s.pendingExport.has_value() && s.stage == Stage::Editor &&
               fs::is_regular_file(concTarget) && s.progress.load() == 100;
    }));
    check(!s.failure && fs::file_size(concTarget) > 0);

    fs::remove(target);
    fs::remove(concTarget);
    s.dismiss();
    drainMessages();
}

static void testFilesP1Hardening(const fs::path& cacheRoot) {
    const fs::path dir = cacheRoot / L"files_p1_8";
    const fs::path sub = dir / L"sub";
    const fs::path dirAsMp4 = dir / L"folder.mp4";
    fs::create_directories(sub);
    fs::create_directories(dirAsMp4);
    const fs::path existing = (dir / L"existing.mp4").lexically_normal();
    {
        std::ofstream f(existing, std::ios::binary);
        f << "mp4";
    }

    Files picker;
    picker.open(dir, L".mp4", false);

    // Invalid device / illegal character paths never throw and report friendly inline error.
    picker.set(L"bad<>|?*.mp4");
    check(picker.enter().empty() && !picker.error.empty() && picker.confirmOverwrite.empty());
    picker.set(L"\\\\?\\Z:\\bad:device?.mp4");
    check(picker.enter().empty() && !picker.error.empty() && picker.confirmOverwrite.empty());
    check(!picker.browse(L"\\\\?\\Z:\\definitely_missing_coop_dir") && !picker.error.empty());

    // Directory matching post-extension path is rejected without overwrite prompt.
    picker.set(L"folder");
    check(picker.enter().empty() && !picker.error.empty() && picker.confirmOverwrite.empty());

    // dir/./existing.mp4 normalizes via lexically_normal(); bare modifier keys preserve error & confirmOverwrite.
    picker.set(L".\\existing.mp4");
    check(picker.enter().empty());
    check(!picker.error.empty() && picker.confirmOverwrite == existing && !picker.overwriteConfirmed);
    const std::wstring promptErr = picker.error;
    for (WPARAM mod : {VK_SHIFT, VK_LSHIFT, VK_RSHIFT, VK_CONTROL, VK_MENU}) picker.key(mod);
    check(picker.error == promptErr && picker.confirmOverwrite == existing && !picker.overwriteConfirmed);
    const fs::path confirmed1 = picker.enter();
    check(confirmed1 == existing && picker.overwriteConfirmed && picker.error.empty());

    // Case-insensitive normalized equivalence across sub/../EXISTING.MP4 and ./existing.mp4.
    picker.set(L"sub\\..\\EXISTING.MP4");
    check(picker.enter().empty() && !picker.error.empty() && !picker.confirmOverwrite.empty());
    picker.input = L".\\existing.mp4";
    const fs::path confirmed2 = picker.enter();
    check(confirmed2 == existing && picker.overwriteConfirmed && picker.error.empty());

    // Brand-new non-existent export path succeeds immediately; missing parent sets error cleanly.
    picker.set(L".\\fresh_export");
    const fs::path fresh = picker.enter();
    check(fresh == (dir / L"fresh_export.mp4").lexically_normal() && picker.error.empty() && !picker.overwriteConfirmed);
    picker.set(L"no_such_subdir\\clip.mp4");
    check(picker.enter().empty() && !picker.error.empty() && picker.confirmOverwrite.empty());
}

static size_t inspectBorderWindows(bool expectTransparent) {
    struct Info { bool expectTransparent; size_t visibleCount = 0; bool ok = true; };
    Info info{expectTransparent};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND w, LPARAM arg) -> BOOL {
        auto& st = *reinterpret_cast<Info*>(arg);
        wchar_t cls[96]{};
        if (!GetClassNameW(w, cls, 96) || std::wstring_view(cls) != L"CoopTools.CaptureStudio.BorderOverlay")
            return TRUE;
        if (!IsWindowVisible(w)) return TRUE;
        ++st.visibleCount;
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if ((ex & WS_EX_NOACTIVATE) == 0) st.ok = false;
        if (st.expectTransparent && (ex & WS_EX_TRANSPARENT) == 0) st.ok = false;
        DWORD affinity = 0;
        if (GetWindowDisplayAffinity(w, &affinity) && affinity != WDA_EXCLUDEFROMCAPTURE) st.ok = false;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&info));
    check(info.ok);
    return info.visibleCount;
}

static void runSelectionAndBorderCycle(bool assertStages) {
    TestStudio s;
    initVisibleStudio(s);
    const RECT initialMonitor = s.monitor;
    s.selectRegion(true);
    HWND sel = s.regionSelector.hwnd();
    check(sel != nullptr && IsWindow(sel) && s.stage == Stage::Selecting);

    // Drag < 16x16 stays open with empty selection and never resets monitor to fullscreen.
    SendMessageW(sel, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(100, 100));
    SendMessageW(sel, WM_LBUTTONUP, 0, MAKELPARAM(110, 110));
    check(IsWindow(sel) && s.regionSelector.active() && s.stage == Stage::Selecting);
    const RECT emptySel = s.regionSelector.currentRect();
    check(IsRectEmpty(&emptySel) != FALSE);
    check(EqualRect(&s.monitor, &initialMonitor) != FALSE);

    // Drag valid 320x180 region -> Adjusting -> VK_RETURN confirms.
    SendMessageW(sel, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(120, 120));
    SendMessageW(sel, WM_LBUTTONUP, 0, MAKELPARAM(440, 300));
    check(IsWindow(sel) && s.regionSelector.active());
    const RECT draft = s.regionSelector.currentRect();
    check((draft.right - draft.left) == 320 && (draft.bottom - draft.top) == 180);
    SendMessageW(sel, WM_KEYDOWN, VK_RETURN, 0);
    SendMessageW(sel, WM_KEYUP, VK_RETURN, 0);
    check(!IsWindow(sel) && s.stage == Stage::Setup && IsWindowVisible(s.hwnd));
    check((s.monitor.right - s.monitor.left) == 320 && (s.monitor.bottom - s.monitor.top) == 180);

    if (assertStages) {
        s.syncBorder();
        check(s.borderOverlay.visible() && s.borderOverlay.activeStripCount() == 4);
        check(!s.borderOverlay.intersectsCrop(s.monitor));
        check(inspectBorderWindows(false) >= 4);

        s.stage = Stage::Countdown;
        s.syncBorder();
        check(s.borderOverlay.visible() && !s.borderOverlay.intersectsCrop(s.monitor));
        check(inspectBorderWindows(true) == 4);

        s.control = std::make_unique<CaptureControl>();
        s.stage = Stage::Recording;
        s.syncBorder();
        check(!s.borderOverlay.intersectsCrop(s.monitor));
        if (s.borderOverlay.captureExcluded()) {
            check(s.borderOverlay.visible() && inspectBorderWindows(true) == 4);
        } else {
            check(!s.borderOverlay.visible() && inspectBorderWindows(true) == 0);
        }

        s.control->paused = true;
        s.syncBorder();
        check(!s.borderOverlay.intersectsCrop(s.monitor));
        if (s.borderOverlay.captureExcluded()) {
            check(s.borderOverlay.visible() && inspectBorderWindows(true) == 4);
        } else {
            check(!s.borderOverlay.visible() && inspectBorderWindows(true) == 0);
        }

        s.stage = Stage::Editor;
        s.syncBorder();
        check(!s.borderOverlay.visible() && s.borderOverlay.activeStripCount() == 0);
        check(inspectBorderWindows(false) == 0);
    }

    s.dismiss();
    drainMessages();
    check(!s.hwnd && !s.borderOverlay.visible() && s.borderOverlay.activeStripCount() == 0);
    check(inspectBorderWindows(false) == 0);
}

static void settleDwmAndQueue() {
    for (int k = 0; k < 2; ++k) {
        drainMessages();
        check(SUCCEEDED(DwmFlush()));
        drainMessages();
    }
}

static void testSelectionGuardAndBorderLifecycle() {
    // Complete any asynchronous export toast lifecycle before counting process-wide USER handles.
    GlobalToastHud().Shutdown();
    // Warm up one-time D2D/DWrite/WNDCLASS state before sampling handle baselines.
    for (int w = 0; w < 4; ++w) runSelectionAndBorderCycle(w == 0);
    settleDwmAndQueue();
    const DWORD baseGdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    const DWORD baseUser = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    const uint64_t baseVram = videoMemory();

    for (int i = 0; i < 12; ++i) runSelectionAndBorderCycle(i == 0);
    settleDwmAndQueue();

    const DWORD finalGdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    const DWORD finalUser = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    const uint64_t finalVram = videoMemory();
    std::cout << "Regression border GDI " << baseGdi << " -> " << finalGdi
              << " USER " << baseUser << " -> " << finalUser << '\n';
    check(finalGdi <= baseGdi);
    check(finalUser <= baseUser);
    if (baseVram != UINT64_MAX && finalVram != UINT64_MAX) check(finalVram <= baseVram);
}

static void computeSelectorActionCenters(IDWriteFactory* dwrite, const ThemeTokens& tokens,
                                         const RECT& selScreen, POINT& confirmPt, POINT& cancelPt) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) { vx = 0; vy = 0; vw = GetSystemMetrics(SM_CXSCREEN); vh = GetSystemMetrics(SM_CYSCREEN); }
    const RECT clientBounds{0, 0, vw, vh};
    RECT sel = selScreen;
    OffsetRect(&sel, -vx, -vy);
    const auto mons = HudAvoidanceEngine::EnumerateSystemMonitors();
    const auto* mon = HudAvoidanceEngine::SelectMonitorForAnchor(
        mons, {float(selScreen.left), float(selScreen.top), float(selScreen.right), float(selScreen.bottom)});
    const float dpi = mon ? mon->ScaleX() : 1.0f;
    const RECT monWork = mon
        ? RECT{LONG(std::lround(mon->workAreaPx.left)) - vx, LONG(std::lround(mon->workAreaPx.top)) - vy,
               LONG(std::lround(mon->workAreaPx.right)) - vx, LONG(std::lround(mon->workAreaPx.bottom)) - vy}
        : clientBounds;
    PillStyle ps{};
    ps.dpiScale = dpi;
    PillMetrics cancelM{}, confirmM{};
    check(SUCCEEDED(MeasureDynamicPill(dwrite, {IconId::ActClose, tr(Sid::SelectCancel), {}}, ps, tokens, &cancelM)));
    check(SUCCEEDED(MeasureDynamicPill(dwrite, {IconId::ActCheck, tr(Sid::SelectConfirm), {}}, ps, tokens, &confirmM)));
    const float itemH = 32.0f * dpi, gap = 6.0f * dpi, pad = 6.0f * dpi;
    const float cancelW = std::ceil(cancelM.widthDip * dpi);
    const float confirmW = std::ceil(confirmM.widthDip * dpi);
    const float barW = pad * 2.0f + cancelW + gap + confirmW;
    const float barH = pad * 2.0f + itemH;
    const float barX = std::clamp(float(sel.right) - barW, float(monWork.left + 6),
                                  std::max(float(monWork.left + 6), float(monWork.right) - barW - 6.0f));
    float barY = float(sel.bottom) + 10.0f * dpi;
    if (barY + barH > float(monWork.bottom - 6)) barY = float(sel.top) - barH - 10.0f * dpi;
    if (barY < float(monWork.top + 6)) barY = float(sel.bottom) - barH - 8.0f * dpi;
    cancelPt = {LONG(std::lround(barX + pad + cancelW * 0.5f)), LONG(std::lround(barY + pad + itemH * 0.5f))};
    confirmPt = {LONG(std::lround(barX + pad + cancelW + gap + confirmW * 0.5f)),
                 LONG(std::lround(barY + pad + itemH * 0.5f))};
}

static void testRegionSelectorP0P1() {
    ComPtr<IDWriteFactory> dwrite;
    check(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    const ThemeTokens& tokens = GetThemeTokens(ThemeAccent::Clay, ThemeMode::Dark, true);
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (GetSystemMetrics(SM_CXVIRTUALSCREEN) <= 0 || GetSystemMetrics(SM_CYVIRTUALSCREEN) <= 0) vx = vy = 0;

    struct ReentrantCtx {
        std::unique_ptr<RegionSelector> selector;
        HWND targetHwnd = nullptr;
        int committed = 0, cancelled = 0;
        RECT committedRect{};
        LONG_PTR userDataInCb = -1;
    };
    const auto onCommit = [](void* u, RECT r) {
        auto* c = static_cast<ReentrantCtx*>(u);
        ++c->committed;
        c->committedRect = r;
        c->userDataInCb = GetWindowLongPtrW(c->targetHwnd, GWLP_USERDATA);
        if (c->selector) { c->selector->destroy(); c->selector.reset(); }
    };
    const auto onCancel = [](void* u) {
        auto* c = static_cast<ReentrantCtx*>(u);
        ++c->cancelled;
        c->userDataInCb = GetWindowLongPtrW(c->targetHwnd, GWLP_USERDATA);
        if (c->selector) { c->selector->destroy(); c->selector.reset(); }
    };

    KeyStateGuard keys;
    keys.set(false, false);

    // 1) Drag -> Adjusting -> immediate move + arrow nudge (zero WM_PAINT) -> click confirmRect -> callback destroy/reset.
    ReentrantCtx c1{std::make_unique<RegionSelector>()};
    check(c1.selector->open(GetModuleHandleW(nullptr), nullptr, RECT{}, tokens, {&c1, onCommit, onCancel}));
    c1.targetHwnd = c1.selector->hwnd();
    check(c1.targetHwnd != nullptr && IsWindow(c1.targetHwnd));
    SendMessageW(c1.targetHwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(120, 120));
    SendMessageW(c1.targetHwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(440, 300));
    SendMessageW(c1.targetHwnd, WM_LBUTTONUP, 0, MAKELPARAM(440, 300));
    SendMessageW(c1.targetHwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(250, 200));
    SendMessageW(c1.targetHwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(266, 212));
    SendMessageW(c1.targetHwnd, WM_LBUTTONUP, 0, MAKELPARAM(266, 212));
    SendMessageW(c1.targetHwnd, WM_KEYDOWN, VK_RIGHT, 0);
    SendMessageW(c1.targetHwnd, WM_KEYDOWN, VK_RIGHT, LPARAM(1LL << 30));
    const RECT expected1 = c1.selector->currentRect();
    check(expected1.left == vx + 138 && expected1.top == vy + 132 &&
          (expected1.right - expected1.left) == 320 && (expected1.bottom - expected1.top) == 180);
    POINT confirmPt{}, cancelPt{};
    computeSelectorActionCenters(dwrite.Get(), tokens, expected1, confirmPt, cancelPt);
    SendMessageW(c1.targetHwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(confirmPt.x, confirmPt.y));
    SendMessageW(c1.targetHwnd, WM_LBUTTONUP, 0, MAKELPARAM(confirmPt.x, confirmPt.y));
    check(c1.committed == 1 && c1.cancelled == 0 && EqualRect(&c1.committedRect, &expected1) != FALSE);
    check(!IsWindow(c1.targetHwnd) && c1.userDataInCb == 0 && !c1.selector);

    // 2) Drag -> Adjusting -> immediate nudge (zero WM_PAINT) -> click cancelRect -> callback destroy/reset.
    ReentrantCtx c2{std::make_unique<RegionSelector>()};
    check(c2.selector->open(GetModuleHandleW(nullptr), nullptr, RECT{}, tokens, {&c2, onCommit, onCancel}));
    c2.targetHwnd = c2.selector->hwnd();
    SendMessageW(c2.targetHwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(120, 120));
    SendMessageW(c2.targetHwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(440, 300));
    SendMessageW(c2.targetHwnd, WM_LBUTTONUP, 0, MAKELPARAM(440, 300));
    SendMessageW(c2.targetHwnd, WM_KEYDOWN, VK_DOWN, 0);
    computeSelectorActionCenters(dwrite.Get(), tokens, c2.selector->currentRect(), confirmPt, cancelPt);
    SendMessageW(c2.targetHwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cancelPt.x, cancelPt.y));
    SendMessageW(c2.targetHwnd, WM_LBUTTONUP, 0, MAKELPARAM(cancelPt.x, cancelPt.y));
    check(c2.cancelled == 1 && c2.committed == 0 && !IsWindow(c2.targetHwnd) && c2.userDataInCb == 0 && !c2.selector);

    // 3) External DestroyWindow detaches GWLP_USERDATA and notifies onCancelled safely.
    ReentrantCtx c3{std::make_unique<RegionSelector>()};
    check(c3.selector->open(GetModuleHandleW(nullptr), nullptr, RECT{}, tokens, {&c3, onCommit, onCancel}));
    c3.targetHwnd = c3.selector->hwnd();
    DestroyWindow(c3.targetHwnd);
    check(c3.cancelled == 1 && !IsWindow(c3.targetHwnd) && c3.userDataInCb == 0 && !c3.selector);
    drainMessages();
}

static void testBorderEdgeCaptureP1() {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) { vx = 0; vy = 0; vw = GetSystemMetrics(SM_CXSCREEN); vh = GetSystemMetrics(SM_CYSCREEN); }
    check(vw >= 400 && vh >= 260);
    const ThemeTokens& tokens = GetThemeTokens(ThemeAccent::Clay, ThemeMode::Dark, true);
    const RECT initialCrop{vx + 40, vy + 40, vx + 360, vy + 220};

    struct BorderCtx { RECT lastCrop{}; int count = 0; } ctx{initialCrop, 0};
    const auto onAdj = [](void* u, RECT next) {
        auto* c = static_cast<BorderCtx*>(u);
        c->lastCrop = next;
        ++c->count;
    };

    CaptureBorderOverlay border;
    border.sync(BorderStage::Setup, initialCrop, false, tokens, &ctx, onAdj);
    check(border.visible() && border.activeStripCount() == 4 && !border.intersectsCrop(initialCrop));

    struct FindTop { RECT crop; HWND found = nullptr; } finder{initialCrop, nullptr};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND w, LPARAM arg) -> BOOL {
        auto& st = *reinterpret_cast<FindTop*>(arg);
        wchar_t cls[96]{};
        if (!GetClassNameW(w, cls, 96) || std::wstring_view(cls) != L"CoopTools.CaptureStudio.BorderOverlay")
            return TRUE;
        RECT r{};
        if (IsWindowVisible(w) && GetWindowRect(w, &r) && r.bottom == st.crop.top &&
            r.left < st.crop.left && r.right > st.crop.right) {
            st.found = w;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&finder));
    HWND topHwnd = finder.found;
    check(topHwnd != nullptr && IsWindowVisible(topHwnd));

    RECT sr{};
    check(GetWindowRect(topHwnd, &sr) != FALSE);
    POINT downClient{(sr.right - sr.left) / 2, (sr.bottom - sr.top) / 2};
    POINT startScreen = downClient;
    ClientToScreen(topHwnd, &startScreen);

    // Drag to virtualRect top edge (clipped strip height hits 0): capture MUST stay held and intersectsCrop == false.
    SendMessageW(topHwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(downClient.x, downClient.y));
    check(GetCapture() == topHwnd);
    POINT edgeClient{startScreen.x, startScreen.y - 50};
    ScreenToClient(topHwnd, &edgeClient);
    SendMessageW(topHwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(edgeClient.x, edgeClient.y));
    check(ctx.count > 0 && ctx.lastCrop.top == vy);
    check(GetCapture() == topHwnd);
    check(!border.intersectsCrop(ctx.lastCrop));

    // Drag back inward while capture is preserved -> crop moves inward cleanly, then release.
    POINT backClient{startScreen.x, startScreen.y + 20};
    ScreenToClient(topHwnd, &backClient);
    SendMessageW(topHwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(backClient.x, backClient.y));
    check(ctx.lastCrop.top == vy + 60 && GetCapture() == topHwnd && !border.intersectsCrop(ctx.lastCrop));
    SendMessageW(topHwnd, WM_LBUTTONUP, 0, MAKELPARAM(backClient.x, backClient.y));
    check(GetCapture() != topHwnd && border.visible() && !border.intersectsCrop(ctx.lastCrop));

    // Drag to edge again and release AT edge -> parked 0-thickness strip hides cleanly.
    check(GetWindowRect(topHwnd, &sr) != FALSE);
    downClient = {(sr.right - sr.left) / 2, (sr.bottom - sr.top) / 2};
    startScreen = downClient;
    ClientToScreen(topHwnd, &startScreen);
    SendMessageW(topHwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(downClient.x, downClient.y));
    POINT edge2{startScreen.x, startScreen.y - 80};
    ScreenToClient(topHwnd, &edge2);
    SendMessageW(topHwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(edge2.x, edge2.y));
    check(ctx.lastCrop.top == vy && GetCapture() == topHwnd && !border.intersectsCrop(ctx.lastCrop));
    SendMessageW(topHwnd, WM_LBUTTONUP, 0, MAKELPARAM(edge2.x, edge2.y));
    check(GetCapture() != topHwnd && !IsWindowVisible(topHwnd) && !border.intersectsCrop(ctx.lastCrop));

    border.destroy();
    drainMessages();
}

struct MotionSurface {
    int dx = 8;
    static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_NCCREATE)
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(
                reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self = reinterpret_cast<MotionSurface*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (!self || msg != WM_PAINT) return DefWindowProcW(h, msg, wp, lp);
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(h, &ps);
        SetDCBrushColor(dc, RGB(19, 137, 155));
        FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        const int x = 32 + self->dx, y = 32 + 115;
        RECT block{x, y, x + 55, y + 55};
        SetDCBrushColor(dc, RGB(247, 10, 218));
        FillRect(dc, &block, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        EndPaint(h, &ps);
        return 0;
    }
};

static bool uncoveredRect(HWND h, const RECT& r) {
    if (!inputDesktopAvailable() || !h || !IsWindowVisible(h) || IsIconic(h) ||
        !(GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST)) return false;
    for (HWND w = GetWindow(h, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        RECT q{}, cut{};
        if (IsWindowVisible(w) && !IsIconic(w) && GetWindowRect(w, &q) && IntersectRect(&cut, &r, &q))
            return false;
    }
    return true;
}

#include "media_safety_tests.h"

static void runLiveCaptureCase(ToolId tool, const wchar_t* filename, const char* tag) {
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = MotionSurface::proc;
    wc.lpszClassName = L"Coop.Studio.Regression.Motion";
    check(RegisterClassW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);

    MONITORINFO mi{sizeof(mi)};
    POINT originPt{10, 10};
    check(GetMonitorInfoW(MonitorFromPoint(originPt, MONITOR_DEFAULTTOPRIMARY), &mi) != FALSE);
    const RECT work = mi.rcWork;
    const int winX = (work.left + (work.right - work.left - 512) / 2) & ~1;
    const int winY = (work.top + (work.bottom - work.top - 352) / 2) & ~1;
    const RECT crop{winX + 32, winY + 32, winX + 32 + 448, winY + 32 + 288};

    MotionSurface motion{};
    HWND cover = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                 wc.lpszClassName, L"", WS_POPUP | WS_VISIBLE,
                                 winX, winY, 512, 352, nullptr, nullptr, wc.hInstance, &motion);
    check(cover != nullptr);
    struct CoverGuard { HWND h; ~CoverGuard() { if (h) DestroyWindow(h); } } coverGuard{cover};
    SetWindowPos(cover, HWND_TOPMOST, winX, winY, 512, 352, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    UpdateWindow(cover);
    check(SUCCEEDED(DwmFlush()));
    check(uncoveredRect(cover, crop));

    TestStudio s(recordMonitor);
    initVisibleStudio(s);
    s.owner = tool;
    s.audio = Audio::Off;
    s.edit.zoom = s.edit.canvas = (tool == ToolId::AutoZoom);

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (GetSystemMetrics(SM_CXVIRTUALSCREEN) <= 0 || GetSystemMetrics(SM_CYVIRTUALSCREEN) <= 0) vx = vy = 0;
    s.selectRegion(true);
    HWND sel = s.regionSelector.hwnd();
    check(sel != nullptr && IsWindow(sel));
    SendMessageW(sel, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(crop.left - vx, crop.top - vy));
    SendMessageW(sel, WM_LBUTTONUP, 0, MAKELPARAM(crop.right - vx, crop.bottom - vy));
    check(IsWindow(sel) && s.regionSelector.active());
    const RECT picked = s.regionSelector.currentRect();
    check(EqualRect(&picked, &crop) != FALSE);
    SendMessageW(sel, WM_KEYDOWN, VK_RETURN, 0);
    SendMessageW(sel, WM_KEYUP, VK_RETURN, 0);
    check(!IsWindow(sel) && s.stage == Stage::Setup && EqualRect(&s.monitor, &crop) != FALSE);
    check(SUCCEEDED(DwmFlush()));
    check(uncoveredRect(cover, crop));

    s.act(Action::Record);
    check(s.stage == Stage::Recording);
    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < 1500) {
        drainMessages();
        check(uncoveredRect(cover, crop));
        motion.dx = 8 + int(double(GetTickCount64() - t0) * 0.24);
        InvalidateRect(cover, nullptr, FALSE);
        UpdateWindow(cover);
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 18, QS_ALLINPUT);
    }
    s.stop();
    check(waitUntil(10000, [&] { return s.stage == Stage::Editor && s.clip != nullptr; }));
    DestroyWindow(std::exchange(coverGuard.h, nullptr));

    if (tool == ToolId::AutoZoom) {
        const int n = s.clip->count();
        check(n >= 30);
        s.clip->clicks.clear();
        s.clip->clicks.push_back({std::min(10, n / 4), 0.35, 0.48});
        s.clip->clicks.push_back({std::min(30, (n * 2) / 3), 0.62, 0.48});
        s.edit.zoom = s.edit.canvas = s.edit.ripples = true;
    }

    check(s.focus == 0);
    for (int i = 0; i < 10; ++i) SendMessageW(s.hwnd, WM_KEYDOWN, VK_TAB, 0);
    check(s.focus == kEditorMp4ButtonIndex && s.buttons[size_t(s.focus)].action == Action::Mp4);

    s.openFilesStage(Action::Mp4);
    RECT filesRect{};
    check(GetWindowRect(s.hwnd, &filesRect) != FALSE);
    check(std::abs((filesRect.bottom - filesRect.top) - MulDiv(350, int(GetDpiForWindow(s.hwnd)), 96)) <= 2);

    const fs::path outPath = fs::current_path() / filename;
    fs::remove(outPath);
    for (wchar_t ch : outPath.native()) SendMessageW(s.hwnd, WM_CHAR, ch, 1);
    SendMessageW(s.hwnd, WM_KEYDOWN, VK_RETURN, 0);
    check(waitUntil(25000, [&] {
        return s.stage == Stage::Editor && !s.pendingExport.has_value() &&
               fs::is_regular_file(outPath) && s.progress.load() == 100;
    }));
    check(!s.failure);

    const fs::path staged = s.saved;
    s.dismiss();
    drainMessages();
    verifyLiveMp4(outPath, tag);
    fs::remove(outPath);
    if (!staged.empty()) { std::error_code ec; fs::remove(staged, ec); }
}

static bool testLiveRealScreenB14B15() {
    if (!inputDesktopAvailable()) {
        std::cout << "Scenario E skipped: inactive/headless desktop\n";
        return false;
    }
    const DWORD clipSeqBefore = GetClipboardSequenceNumber();
    runLiveCaptureCase(ToolId::Recorder, L"record.mp4", "B14 record.mp4");
    runLiveCaptureCase(ToolId::AutoZoom, L"autozoom.mp4", "B15 autozoom.mp4");
    check(GetClipboardSequenceNumber() == clipSeqBefore);
    return true;
}

static int runPhysicalRegression(bool required) {
    if (!testLiveRealScreenB14B15()) {
        if (required) {
            std::cerr << "E(live B14/B15) REQUIRED but not run: no active input desktop\n";
            return 1;
        }
        return 77;  // Report an unexecuted scenario, never a passing one.
    }
    std::cout << "Regression E(live B14/B15) OK\n";
    return 0;
}

int main(int argc, char** argv) try {
    const std::string_view mode = argc == 2 ? argv[1] : "";
    if (argc == 2) runOrphanWriterMode(mode);
    if (argc > 2 || (argc == 2 && mode != "--offline" && mode != "--physical" &&
                     mode != "--physical-required" && mode != "--media-safety")) {
        std::cerr << "Expected --offline, --physical, --physical-required or --media-safety\n";
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // Synthetic text arrives via WM_CHAR. Keep asynchronous third-party IME
    // windows out of the process-wide USER/GDI counts on this test thread.
    ImmDisableIME(0);
    check(fs::exists("portable.flag"));
    if (mode == "--physical" || mode == "--physical-required")
        return runPhysicalRegression(mode == "--physical-required");
    const fs::path cacheRoot = fs::current_path() / (L"reg-cache-" + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(cacheRoot);

    testMediaSafety(cacheRoot);
    if (mode == "--media-safety") { fs::remove_all(cacheRoot); return 0; }
    testSetupOrigin();
    testCountdownToggle();
    testAudioToggles();
    testAudioLayout();
    testPlayheadScrub(cacheRoot);
    testZeroJitterLayout(cacheRoot);
    testShortcutsAndUndoRedo(cacheRoot);
    testOverwriteAndConcurrentPreview(cacheRoot);
    testFilesP1Hardening(cacheRoot);
    testSelectionGuardAndBorderLifecycle();
    testRegionSelectorP0P1();
    testBorderEdgeCaptureP1();
    fs::remove_all(cacheRoot);
    std::cout << "Regression A(zero-jitter) B(shortcuts/undo/zoom/text) C(overwrite/files) D(selection/border/P0-P1) OK\n";
    // No arguments retain the original combined invocation.
    return mode == "--offline" ? 0 : runPhysicalRegression(false);
} catch (const std::exception& ex) {
    std::cerr << ex.what() << '\n';
    return 1;
}
