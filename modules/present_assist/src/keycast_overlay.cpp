// Purpose: PPT-fullscreen-safe D2D Keycast overlay with 4 themes, SVG icons & nowrap pills
// Entry: KeycastOverlay
// Layer: L4 present_assist (private)
// Thread: UI thread owns HWND/D2D; VSyncClock drives frames only while rows exist
// Ownership: ComPtr for D2D/DWrite; RAII GDI guards; zero bare Release() or WM_TIMER
// License: GPL-3.0
#include "keycast_overlay.h"
#include <d2d1_3.h>
#include <dxgi1_3.h>
#include <algorithm>
#include <cmath>
#include <sstream>

namespace coop::present_assist::detail {
namespace {
constexpr const wchar_t* kKeycastClass = L"CoopTools.KeycastOverlay";

std::filesystem::path keycastDataDirectory() {
    namespace fs = std::filesystem;
    auto env = [](const wchar_t* name) -> fs::path {
        const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
        if (n < 2) return {};
        std::wstring path(n, L'\0');
        if (GetEnvironmentVariableW(name, path.data(), n) != n - 1) return {};
        path.pop_back();
        return path;
    };
    auto portable = [](const fs::path& root) {
        return !root.empty() && fs::is_regular_file(root / L"portable.flag");
    };
    const auto explicitData = env(L"COOP_DATA_ROOT");
    if (!explicitData.empty()) return explicitData;
    const auto root = env(L"COOP_PORTABLE_DIR");
    if (portable(root)) return root / L"data";
    std::wstring exe(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (length && length < exe.size()) {
        exe.resize(length);
        const auto folder = fs::path(exe).parent_path();
        if (portable(folder)) return folder / L"data";
    }
    const auto appData = env(L"APPDATA");
    return appData.empty() ? fs::path{} : appData / L"CoopTools";
}

bool updateKeycastFile(const std::filesystem::path& path, const KeycastSettings& s) {
    using namespace winrt::Windows::Data::Json;
    using ::coop::foundation::UniqueHandle;
    UniqueHandle input(CreateFileW(path.c_str(), GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION fileInfo{};
    LARGE_INTEGER size{};
    if (!input || !GetFileInformationByHandle(input.get(), &fileInfo) ||
        (fileInfo.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0 ||
        fileInfo.nNumberOfLinks > 1u ||
        !GetFileSizeEx(input.get(), &size) || size.QuadPart <= 0 ||
        size.QuadPart > 16 * 1024 * 1024) return false;
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD count{};
    if (!ReadFile(input.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
        count != bytes.size() || bytes.find('\0') != bytes.npos) return false;
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.erase(0, 3);
    auto json = JsonObject::Parse(winrt::to_hstring(bytes));
    json.SetNamedValue(L"keycast_position", JsonValue::CreateStringValue(L"custom"));
    json.SetNamedValue(L"keycast_custom_x", JsonValue::CreateNumberValue(s.customXPct));
    json.SetNamedValue(L"keycast_custom_y", JsonValue::CreateNumberValue(s.customYPct));
    json.SetNamedValue(L"keycast_font_size", JsonValue::CreateNumberValue(s.fontSize));
    const auto updated = winrt::to_string(json.Stringify());
    if (updated == bytes) return true;
    static std::atomic<unsigned> serial{};
    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
            std::to_wstring(GetTickCount64()) + L"." + std::to_wstring(++serial) + L".tmp";
    UniqueHandle output(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!output) return false;
    const bool complete = WriteFile(output.get(), updated.data(), static_cast<DWORD>(updated.size()),
                                    &count, nullptr) && count == updated.size() && FlushFileBuffers(output.get());
    output.reset();
    input.reset();
    if (complete) {
        for (int attempt = 0; attempt < 4; ++attempt) {
            if (MoveFileExW(temp.c_str(), path.c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
            if (attempt < 3) Sleep(10);
        }
    }
    DeleteFileW(temp.c_str());
    return false;
}

bool saveKeycastPosition(const std::filesystem::path& data, const KeycastSettings& s) noexcept try {
    if (data.empty() || !updateKeycastFile(data / L"runtime_settings.json", s)) return false;
    const auto config = data / L"config.json";
    return !std::filesystem::exists(config) || updateKeycastFile(config, s);
} catch (...) { return false; }

bool keycastFullscreen(HWND fg) noexcept {
    if (!fg || fg == GetShellWindow() || fg == GetDesktopWindow() || IsIconic(fg)) return false;
    wchar_t name[64]{};
    GetClassNameW(fg, name, 64);
    const std::wstring_view cls(name);
    if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" ||
        cls == L"Shell_SecondaryTrayWnd") return false;
    MONITORINFO mi{sizeof(mi)};
    RECT rc{};
    if (!GetMonitorInfoW(MonitorFromWindow(fg, MONITOR_DEFAULTTONULL), &mi)) return false;
    if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))) &&
        !GetWindowRect(fg, &rc)) return false;
    return rc.left <= mi.rcMonitor.left && rc.top <= mi.rcMonitor.top &&
           rc.right >= mi.rcMonitor.right && rc.bottom >= mi.rcMonitor.bottom;
}

const wchar_t* repositionHint() {
    static constexpr struct { std::string_view code; const wchar_t* text; } hints[]{
        {"zh", L"拖动定位 · 滚轮调字号 · 单击或右键锁定"},
        {"zh-TW", L"拖曳定位 · 滾輪調字級 · 點擊或右鍵鎖定"},
        {"ja", L"ドラッグで移動 · ホイールで拡縮 · クリックで固定"},
        {"ko", L"드래그로 이동 · 휠로 크기 조절 · 클릭으로 고정"},
        {"fr", L"Glisser pour déplacer · Molette pour la taille · Clic pour fixer"},
        {"de", L"Ziehen zum Bewegen · Mausrad für Größe · Klick zum Fixieren"},
        {"es", L"Arrastra para mover · Rueda para ajustar · Clic para fijar"},
        {"it", L"Trascina per spostare · Rotella per la dimensione · Clic per fissare"},
        {"pt-BR", L"Arraste para mover · Roda para ajustar · Clique para fixar"},
        {"ru", L"Перетащите · Колесо меняет размер · Щелчок закрепляет"},
        {"pl", L"Przeciągnij · Kółkiem zmień rozmiar · Kliknij, aby zablokować"},
        {"tr", L"Sürükle · Tekerlekle boyutlandır · Tıklayıp sabitle"},
        {"ar", L"اسحب للنقل · العجلة للحجم · انقر للتثبيت"},
        {"id", L"Seret untuk memindah · Gulir untuk ukuran · Klik untuk mengunci"},
        {"vi", L"Kéo để di chuyển · Cuộn để đổi cỡ · Nhấp để khóa"},
        {"en", L"Drag to move · Wheel to resize · Click or right-click to lock"},
    };
    const auto language = coop::ui_d2d::CurrentAppearance().language;
    for (const auto& hint : hints) if (hint.code == language) return hint.text;
    return hints[std::size(hints) - 1].text;
}

struct GdiDcGuard {
    HWND w{nullptr}; HDC dc{nullptr};
    explicit GdiDcGuard(HWND hwnd) noexcept : w(hwnd), dc(GetDC(hwnd)) {}
    ~GdiDcGuard() { if (dc) ReleaseDC(w, dc); }
};
} // namespace

KeycastOverlay::~KeycastOverlay() {
    const HWND h = hwnd_.load(std::memory_order_acquire);
    const DWORD ownerTid = (h && IsWindow(h)) ? GetWindowThreadProcessId(h, nullptr) : 0;
    if (ownerTid != 0 && ownerTid != GetCurrentThreadId()) {
        (void)SendMessageW(h, kMsgDismiss, 0, 0);
    } else {
        dismiss();
    }
    releaseDeviceResources();
}

void KeycastOverlay::setTheme(coop::ui_d2d::ThemeAccent accent, coop::ui_d2d::ThemeMode mode) noexcept {
    {
        std::lock_guard lock(mutex_);
        accent_ = accent;
        mode_ = mode;
        hasExplicitTheme_ = true;
    }
    if (hasVisibleContent() && !renderFrame()) dismiss();
}

void KeycastOverlay::setSettings(const KeycastSettings& s) {
    bool disabled = false;
    {
        std::lock_guard lock(mutex_);
        if (engine_.settings().filterMode != s.filterMode) ++generation_;
        engine_.setSettings(s);
        disabled = !engine_.settings().enabled && !engine_.previewing();
    }
    if (disabled) dismiss();
    else if (hasVisibleContent()) {
        if (!renderFrame()) dismiss();
        else if (!reposition_) startClockIfNeeded();
    }
}

KeycastSettings KeycastOverlay::getSettings() const {
    std::lock_guard lock(mutex_);
    return engine_.settings();
}

bool KeycastOverlay::hasVisibleContent() const noexcept {
    std::lock_guard lock(mutex_);
    return engine_.hasVisibleContent();
}

bool KeycastOverlay::isActiveInPowerPoint() noexcept {
    HWND fg = GetForegroundWindow();
    if (!fg || !IsWindow(fg)) return false;
    wchar_t cls[64]{};
    GetClassNameW(fg, cls, static_cast<int>(std::size(cls)));
    return KeycastEngine::isPowerPointSlideshowClass(cls);
}

void KeycastOverlay::setPrivacyPaused(bool paused) noexcept {
    {
        std::lock_guard lock(mutex_);
        engine_.setPrivacyPaused(paused);
    }
    if (paused) dismiss();
}

bool KeycastOverlay::preview(std::string_view combo) {
    if (reposition_) return true;
    {
        std::lock_guard lock(mutex_);
        lastTickMs_ = GetTickCount64();
        if (!engine_.preview(combo, lastTickMs_)) return false;
        showHint_ = false;
    }
    if (!ensureWindow() || !renderFrame()) { dismiss(); return false; }
    startClockIfNeeded();
    return hasVisibleContent();
}

bool KeycastOverlay::setRepositionMode(bool active) {
    if (active == reposition_) return true;
    if (active) {
        {
            std::lock_guard lock(mutex_);
            if (!engine_.preview("Ctrl+C", GetTickCount64())) return false;
            showHint_ = true;
        }
        stopClock();
        if (!ensureWindow()) { dismiss(); return false; }
        const HWND h = hwnd_.load();
        const auto style = GetWindowLongPtrW(h, GWL_EXSTYLE);
        reposition_ = true;
        if (!SetWindowLongPtrW(h, GWL_EXSTYLE, style & ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT)) ||
            !renderFrame() || !SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
            dismiss();
            return false;
        }
    } else {
        persistPosition();
        endInteraction();
        {
            std::lock_guard lock(mutex_);
            lastTickMs_ = GetTickCount64();
            engine_.fadePreview();
        }
        startClockIfNeeded();
    }
    return true;
}

void KeycastOverlay::endInteraction() noexcept {
    reposition_ = dragging_ = moved_ = false;
    wheelDelta_ = 0;
    if (const HWND h = hwnd_.load()) {
        if (GetCapture() == h) ReleaseCapture();
        SetWindowLongPtrW(h, GWL_EXSTYLE, GetWindowLongPtrW(h, GWL_EXSTYLE) | WS_EX_TRANSPARENT);
        SetWindowPos(h, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
    if (onRepositionEnd) onRepositionEnd();
}

namespace {
float percentOfRoom(LONG point, LONG first, LONG last) noexcept {
    if (last <= first) return 0.f;
    return std::clamp(100.f * static_cast<float>(point - first) / static_cast<float>(last - first), 0.f, 100.f);
}
}

void KeycastOverlay::persistPosition() noexcept try {
    auto s = getSettings();
    if (s.position != "custom") {
        s.position = "custom";
        s.hasCustomPosition = true;
        s.customXPct = percentOfRoom(origin_.x, available_.left, available_.right);
        s.customYPct = percentOfRoom(origin_.y, available_.top, available_.bottom);
        setSettings(s);
    }
    if (!saveKeycastPosition(keycastDataDirectory(), s))
        OutputDebugStringW(L"Keycast could not update the existing settings files.\n");
} catch (...) { OutputDebugStringW(L"Keycast settings write failed.\n"); }

bool KeycastOverlay::forwardWheel(POINT pt, DWORD mouseData) const noexcept {
    const HWND h = hwnd_.load();
    return reposition_ && h && (dragging_ || WindowFromPoint(pt) == h) &&
           PostMessageW(h, WM_MOUSEWHEEL, mouseData, MAKELPARAM(pt.x, pt.y));
}

void KeycastOverlay::pushCombo(std::string_view combo) {
    if (reposition_) return;
    const uint64_t now = GetTickCount64();
    const uint64_t epoch = generation_.load(std::memory_order_acquire);
    bool privacyCheck = true;
    {
        std::lock_guard lock(mutex_);
        const auto s = engine_.settings();
        if (!s.enabled) return;
        privacyCheck = s.privacyPauseOnPassword;
    }
    const bool pwd = privacyCheck && KeycastEngine::isFocusedControlPasswordBox(GetForegroundWindow());
    if (epoch != generation_.load(std::memory_order_acquire)) return;
    if (pwd) { ++privacyEpoch_; dismiss(); return; }
    if (privacyCheck) privacyCheckMs_.store(now, std::memory_order_release);
    bool pushed = false;
    {
        std::lock_guard lock(mutex_);
        pushed = engine_.pushCombo(combo, now, pwd);
        if (pushed && lastTickMs_ == 0) lastTickMs_ = now;
    }
    if (!pushed) return;
    if (!ensureWindow() || !ensureFactories() ||
        epoch != generation_.load(std::memory_order_acquire) || !hasVisibleContent() ||
        !renderFrame() || epoch != generation_.load(std::memory_order_acquire) || !hasVisibleContent()) {
        if (epoch == generation_.load(std::memory_order_acquire) || hwnd_.load(std::memory_order_acquire)) {
            dismiss();
        }
        return;
    }
    startClockIfNeeded();
}

void KeycastOverlay::pushKeyEvent(const KeyEventInfo& info, HWND expectedFocus, uint64_t expectedUiaEpoch) {
    if (reposition_) return;
    const uint64_t now = GetTickCount64();
    const uint64_t epoch = generation_.load(std::memory_order_acquire);
    bool privacyCheck = true;
    bool bypass = false;
    {
        std::lock_guard lock(mutex_);
        const auto s = engine_.settings();
        bypass = s.autoBypassFullscreen;
        privacyCheck = s.privacyPauseOnPassword;
        if (!info.isPasswordFieldFocused && !engine_.hasVisibleContent() &&
            !KeycastEngine::shouldDisplayKey(info, s)) {
            return;
        }
    }
    if (!info.isPasswordFieldFocused && bypass && keycastFullscreen(GetForegroundWindow()) &&
        !isActiveInPowerPoint()) return;
    KeyEventInfo copy = info;
    if (!copy.isPasswordFieldFocused && privacyCheck) {
        uint64_t probedEpoch = 0;
        copy.isPasswordFieldFocused = KeycastEngine::isFocusedControlPasswordBox(
            GetForegroundWindow(), &probedEpoch);
        if (info.singleModifierRelease) {
            GUITHREADINFO current{sizeof(current)};
            const HWND fg = GetForegroundWindow();
            const DWORD tid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
            if (!tid || !GetGUIThreadInfo(tid, &current) ||
                (current.hwndFocus ? current.hwndFocus : fg) != expectedFocus ||
                KeycastEngine::currentFocusEpoch() != expectedUiaEpoch)
                copy.isPasswordFieldFocused = true;
        }
        if (!copy.isPasswordFieldFocused && expectedUiaEpoch != 0 && expectedFocus &&
            !KeycastEngine::isNativeLeafFocusWindow(expectedFocus) && probedEpoch != expectedUiaEpoch) {
            copy.isPasswordFieldFocused = true;
        }
    }
    if (epoch != generation_.load(std::memory_order_acquire)) return;
    if (copy.isPasswordFieldFocused) { ++privacyEpoch_; dismiss(); return; }
    if (privacyCheck) privacyCheckMs_.store(now, std::memory_order_release);
    bool pushed = false;
    {
        std::lock_guard lock(mutex_);
        pushed = engine_.pushKeyEvent(copy, now);
        if (pushed && lastTickMs_ == 0) lastTickMs_ = now;
    }
    if (!pushed) return;
    if (!ensureWindow() || !ensureFactories() ||
        epoch != generation_.load(std::memory_order_acquire) || !hasVisibleContent() ||
        !renderFrame() || epoch != generation_.load(std::memory_order_acquire) || !hasVisibleContent()) {
        if (epoch == generation_.load(std::memory_order_acquire) || hwnd_.load(std::memory_order_acquire)) {
            dismiss();
        }
        return;
    }
    startClockIfNeeded();
}

void KeycastOverlay::dismiss() noexcept {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    privacyCheckMs_.store(0, std::memory_order_release);
    const HWND h = hwnd_.load(std::memory_order_acquire);
    const DWORD ownerTid = (h && IsWindow(h)) ? GetWindowThreadProcessId(h, nullptr) : 0;
    if (ownerTid != 0 && ownerTid != GetCurrentThreadId()) {
        {
            std::lock_guard lock(mutex_);
            engine_.clear();
            lastTickMs_ = 0;
        }
        ShowWindowAsync(h, SW_HIDE);
        if (!PostMessageW(h, kMsgDismiss, 0, 0)) (void)SendNotifyMessageW(h, kMsgDismiss, 0, 0);
        return;
    }
    if (reposition_) endInteraction();
    if (h && IsWindow(h)) ShowWindow(h, SW_HIDE);
    stopClock();
    {
        std::lock_guard lock(mutex_);
        engine_.clear();
        lastTickMs_ = 0;
    }
    hideWindow();
}

void KeycastOverlay::discardTargetResources() noexcept {
    noiseBrush_.Reset();
    fadeLayer_.Reset();
    dcTarget_.Reset();
    surface_.reset();
}

void KeycastOverlay::trimDevice() noexcept {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<ID2D1Device> device;
    ComPtr<ID2D1Device2> device2;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIDevice3> trim;
    if (dcTarget_ && SUCCEEDED(dcTarget_.As(&context))) {
        context->GetDevice(&device);
        if (device && SUCCEEDED(device.As(&device2)) && SUCCEEDED(device2->GetDxgiDevice(&dxgi)) &&
            dxgi && SUCCEEDED(dxgi.As(&trim))) trim->Trim();
    }
    // A software DC render target has no DXGI device to trim.
    discardTargetResources();
}

void KeycastOverlay::releaseDeviceResources() noexcept {
    discardTargetResources();
    iconCache_.Reset();
    dwriteFactory_.Reset();
    d2dFactory_.Reset();
}

bool KeycastOverlay::ensureFactories() noexcept {
    if (!d2dFactory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf()))) {
        return false;
    }
    if (!dwriteFactory_ && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                      reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
        return false;
    }
    if (!iconCache_.IsInitialized() && FAILED(iconCache_.Initialize(d2dFactory_.Get()))) return false;
    return true;
}

bool KeycastOverlay::ensureWindow() noexcept {
    const HWND existing = hwnd_.load(std::memory_order_acquire);
    if (existing && IsWindow(existing)) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    if (!GetClassInfoExW(inst, kKeycastClass, &wc)) {
        wc.lpfnWndProc = &KeycastOverlay::wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kKeycastClass;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    }
    // Only the explicit positioning gesture opts into pointer input.
    HWND created = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kKeycastClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, this);
    if (!created || hwnd_.load(std::memory_order_acquire) != created) {
        if (created && IsWindow(created)) DestroyWindow(created);
        return false;
    }
    (void)SetWindowDisplayAffinity(created, WDA_NONE);
    if (!hasExplicitTheme_) {
        const auto app = coop::ui_d2d::CurrentAppearance();
        std::lock_guard lock(mutex_);
        accent_ = app.accent;
        mode_ = app.mode;
    }
    appearanceSub_ = coop::ui_d2d::SubscribeAppearanceWindow(created, kMsgAppearance);
    return hwnd_.load(std::memory_order_acquire) == created && IsWindow(created);
}

void KeycastOverlay::hideWindow() noexcept {
    const HWND cur = hwnd_.load(std::memory_order_acquire);
    const DWORD ownerTid = (cur && IsWindow(cur)) ? GetWindowThreadProcessId(cur, nullptr) : 0;
    if (ownerTid != 0 && ownerTid != GetCurrentThreadId()) {
        ShowWindowAsync(cur, SW_HIDE);
        if (!PostMessageW(cur, kMsgDismiss, 0, 0)) (void)SendNotifyMessageW(cur, kMsgDismiss, 0, 0);
        return;
    }
    trimDevice();
    appearanceSub_.Reset();
    uiThreadId_.store(0, std::memory_order_release);
    const HWND h = hwnd_.exchange(nullptr, std::memory_order_acq_rel);
    if (h && IsWindow(h)) {
        ShowWindow(h, SW_HIDE);
        DestroyWindow(h);
    }
}

void KeycastOverlay::startClockIfNeeded() noexcept {
    try {
        if (!clock_) clock_ = std::make_unique<coop::platform_win::VSyncClock>(&KeycastOverlay::onVsyncTick, this);
        clock_->request();
    } catch (...) {
        dismiss();
    }
}

void KeycastOverlay::stopClock() noexcept {
    if (clock_) clock_->cancel();
    clock_.reset();
    tickPosted_.store(false, std::memory_order_release);
}

void KeycastOverlay::onVsyncTick(void* ctx) noexcept {
    auto* self = static_cast<KeycastOverlay*>(ctx);
    const HWND h = self ? self->hwnd_.load(std::memory_order_acquire) : nullptr;
    if (!h || !IsWindow(h)) return;
    if (!self->tickPosted_.exchange(true, std::memory_order_acq_rel)) {
        if (!PostMessageW(h, kMsgTick, 0, 0)) {
            self->tickPosted_.store(false, std::memory_order_release);
        }
    }
}

void KeycastOverlay::tickAndRender() noexcept {
    const uint64_t now = GetTickCount64();
    const uint64_t epoch = generation_.load(std::memory_order_acquire);
    if (reposition_) return;
    if (now - privacyCheckMs_.load(std::memory_order_acquire) >= 125) {
        privacyCheckMs_.store(now, std::memory_order_release);
        bool privacyCheck = true;
        {
            std::lock_guard lock(mutex_);
            privacyCheck = !engine_.previewing() && engine_.settings().privacyPauseOnPassword;
        }
        const bool secret =
            privacyCheck && KeycastEngine::isFocusedControlPasswordBox(GetForegroundWindow(), nullptr, true);
        if (epoch != generation_.load(std::memory_order_acquire)) return;
        if (secret) { ++privacyEpoch_; dismiss(); return; }
    }
    bool active = false;
    {
        std::lock_guard lock(mutex_);
        const float dt = (lastTickMs_ && now >= lastTickMs_) ? static_cast<float>(now - lastTickMs_) / 1000.0f : 0.016f;
        lastTickMs_ = now;
        active = engine_.step(dt, now);
    }
    if (!active) {
        dismiss();
        return;
    }
    if (!renderFrame()) {
        dismiss();
        return;
    }
    if (epoch == generation_.load(std::memory_order_acquire) && hasVisibleContent() && clock_) {
        clock_->request();
    }
}

bool KeycastOverlay::interact(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    const POINT local{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
    const POINT screen{origin_.x + local.x, origin_.y + local.y};
    switch (msg) {
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        return true;
    case WM_LBUTTONDOWN:
        grab_ = local;
        start_ = screen;
        moved_ = false;
        SetCapture(hwnd);
        dragging_ = GetCapture() == hwnd;
        return true;
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP:
        if (!dragging_) return true;
        if (msg == WM_MOUSEMOVE && moved_ && pointer_.x == screen.x && pointer_.y == screen.y) return true;
        pointer_ = screen;
        if (std::abs(screen.x - start_.x) >= 3 || std::abs(screen.y - start_.y) >= 3)
            moved_ = true;
        if (moved_) {
            customMonitor_ = pointer_;
            if (!renderFrame()) { dismiss(); return true; }
        }
        if (msg == WM_LBUTTONUP) {
            dragging_ = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (moved_) persistPosition();
            else setRepositionMode(false);
        }
        return true;
    case WM_CAPTURECHANGED:
        if (dragging_ && moved_) {
            dragging_ = false;
            persistPosition();
        }
        dragging_ = false;
        return true;
    case WM_MOUSEWHEEL: {
        wheelDelta_ += GET_WHEEL_DELTA_WPARAM(wp);
        const int steps = wheelDelta_ / WHEEL_DELTA;
        wheelDelta_ %= WHEEL_DELTA;
        if (steps) {
            auto s = getSettings();
            s.fontSize = std::clamp(s.fontSize + steps * 2, 14, 64);
            setSettings(s);
            if (reposition_) persistPosition();
        }
        return true;
    }
    case WM_KEYDOWN:
        if (wp != VK_ESCAPE) return false;
        [[fallthrough]];
    case WM_RBUTTONUP:
        setRepositionMode(false);
        return true;
    }
    return false;
}

LRESULT CALLBACK KeycastOverlay::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto* createdSelf = static_cast<KeycastOverlay*>(cs ? cs->lpCreateParams : nullptr);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(createdSelf));
        if (createdSelf) {
            createdSelf->uiThreadId_.store(GetCurrentThreadId(), std::memory_order_release);
            createdSelf->hwnd_.store(hwnd, std::memory_order_release);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    auto* self = reinterpret_cast<KeycastOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->appearanceSub_.Reset();
        HWND expected = hwnd;
        if (self->hwnd_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
            self->uiThreadId_.store(0, std::memory_order_release);
            self->generation_.fetch_add(1, std::memory_order_acq_rel);
            if (self->reposition_) self->endInteraction();
            self->stopClock();
            self->trimDevice();
            {
                std::lock_guard lock(self->mutex_);
                self->engine_.clear();
                self->lastTickMs_ = 0;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (self && self->reposition_) {
        try {
            if (self->interact(hwnd, msg, wp, lp)) return TRUE;
        } catch (...) { self->dismiss(); return 0; }
    }
    if (self && (msg == WM_CLOSE || msg == kMsgDismiss || (msg == WM_ENDSESSION && wp))) {
        self->dismiss();
        return 0;
    }
    if (self && msg == kMsgTick) {
        self->tickPosted_.store(false, std::memory_order_release);
        self->tickAndRender();
        return 0;
    }
    if (self && msg == kMsgAppearance) {
        const auto app = coop::ui_d2d::CurrentAppearance();
        {
            std::lock_guard lock(self->mutex_);
            self->accent_ = app.accent;
            self->mode_ = app.mode;
            self->hasExplicitTheme_ = false;
        }
        if (self->hasVisibleContent() && !self->renderFrame()) self->dismiss();
        return 0;
    }
    if (self && msg == WM_DPICHANGED) {
        // UpdateLayeredWindow can synchronously notify us during a move.
        // Rebind the cached surface after the current presentation returns.
        if (!self->reposition_ && self->hasVisibleContent()) self->startClockIfNeeded();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool KeycastOverlay::renderFrame() noexcept try {
    const HWND hWnd = hwnd_.load(std::memory_order_acquire);
    if (!hWnd || !IsWindow(hWnd) || !ensureFactories()) return false;
    std::vector<KeycastRow> rows;
    bool hint = false;
    KeycastSettings s;
    coop::ui_d2d::ThemeAccent acc;
    coop::ui_d2d::ThemeMode md;
    {
        std::lock_guard lock(mutex_);
        rows = engine_.rows();
        hint = showHint_ && engine_.previewing();
        s = engine_.settings();
        acc = accent_;
        md = mode_;
    }
    if (rows.empty()) { hideWindow(); return false; }

    const auto monitors = coop::ui_d2d::HudAvoidanceEngine::EnumerateSystemMonitors();
    coop::ui_d2d::RectF anchor{};
    if (HWND fg = GetForegroundWindow(); fg && IsWindow(fg)) {
        RECT fgRc{};
        if (GetWindowRect(fg, &fgRc)) {
            anchor = {static_cast<float>(fgRc.left), static_cast<float>(fgRc.top),
                      static_cast<float>(fgRc.right), static_cast<float>(fgRc.bottom)};
        }
    }
    if (anchor.Width() <= 0.0f) {
        POINT pt{}; GetCursorPos(&pt);
        anchor = {static_cast<float>(pt.x), static_cast<float>(pt.y),
                  static_cast<float>(pt.x + 1), static_cast<float>(pt.y + 1)};
    }
    if (customMonitor_ && (s.position == "custom" || (dragging_ && moved_))) {
        const auto pt = *customMonitor_;
        anchor = {static_cast<float>(pt.x), static_cast<float>(pt.y),
                  static_cast<float>(pt.x + 1), static_cast<float>(pt.y + 1)};
    }
    const auto* mon = coop::ui_d2d::HudAvoidanceEngine::SelectMonitorForAnchor(monitors, anchor);
    float dpiScale = mon ? mon->ScaleX() : 1.0f;
    if (!mon) {
        if (const UINT dpi = GetDpiForWindow(hWnd); dpi > 0) dpiScale = static_cast<float>(dpi) / 96.0f;
    }
    const auto& theme = coop::ui_d2d::GetThemeTokens(acc, md, querySystemDark());
    auto mat = coop::ui_d2d::GetAcrylicMaterial(theme);
    const float alpha = static_cast<float>(s.opacity) / 100.f;
    mat.tint.a *= alpha;
    mat.tintWin10Fallback.a *= alpha;
    mat.outerBorder.a *= alpha;
    mat.innerRim.a *= alpha;
    mat.shadowNear.a *= alpha;
    mat.shadowFar.a *= alpha;
    mat.keycapBorder.a *= alpha;
    mat.text.a = mat.keycapText.a = 1.f;
    const bool win10 = coop::ui_d2d::DetectDefaultBackdropTier() != coop::ui_d2d::WindowsBackdropTier::Win11DwmAcrylic;

    // Measure every row dynamically with nowrap DirectWrite layout so long chords never clip/wrap.
    coop::ui_d2d::PillStyle style{};
    style.dpiScale = dpiScale;
    const float font = static_cast<float>(s.fontSize);
    const float scale = font / 28.f;
    mat.cornerRadiusDip *= scale;
    style.minHeightDip = 61.f * scale;
    style.iconSizeDip = 20.f * scale;
    style.iconLabelGapDip *= scale;
    style.labelShortcutGapDip *= scale;
    style.labelFontSizeDip = hint ? (std::min)(font * .85f, 16.f) : font * .9f;
    style.keycapFontSizeDip = font;
    style.keycapPaddingVDip = font * .18f;
    style.keycapPaddingHDip = font * .36f;
    style.keycapGapDip = 4.f * scale;
    style.paddingLeftDip = 12.f * scale;
    style.paddingRightDip = 14.f * scale;
    style.paddingVerticalDip = 6.f * scale;

    float maxRowW = 160.f * scale;
    float rowH = style.minHeightDip;
    constexpr float rowGap = 6.0f;
    std::vector<float> widths;
    size_t count = 0;
    for (const auto& row : rows) count += row.items.size();
    std::vector<coop::ui_d2d::PillMetrics> metrics;
    std::vector<coop::ui_d2d::PillContent> contents;
    std::vector<std::wstring> labels;
    std::vector<std::wstring> chords;
    labels.reserve(count);
    chords.reserve(count);
    contents.reserve(count);
    metrics.reserve(count);
    auto measure = [&](const KeycastItem& item) {
        std::wstring lbl = item.repeatCount > 1 ? (L"×" + std::to_wstring(item.repeatCount)) : L"";
        if (hint) lbl = repositionHint();
        std::wstring ch = utf8ToWide(item.rawKey);
        // Measure an equal-width monospaced placeholder so the chord splitter
        // treats the keypad plus as part of one cap. Drawing uses cap.text.
        const bool numPlus = !item.tokens.empty() && item.tokens.back() == "Num+" && ch.ends_with(L"Num+");
        if (numPlus) ch.back() = L'0';
        labels.push_back(std::move(lbl));
        chords.push_back(std::move(ch));
        contents.push_back({coop::ui_d2d::IconId::ToolKeycast, labels.back(), chords.back()});
        coop::ui_d2d::PillMetrics pm{};
        if (FAILED(coop::ui_d2d::MeasureDynamicPill(dwriteFactory_.Get(), contents.back(), style, theme, &pm)))
            return false;
        if (numPlus && !pm.keycaps.empty()) pm.keycaps.back().text = L"Num+";
        rowH = (std::max)(rowH, pm.heightDip);
        metrics.push_back(std::move(pm));
        return true;
    };
    for (const auto& row : rows) {
        if (row.items.empty()) return false;
        float width = 0.f;
        for (const auto& item : row.items) {
            if (!measure(item)) return false;
            if (width > 0.f) width += rowGap;
            width += metrics.back().widthDip;
        }
        widths.push_back(width);
        maxRowW = (std::max)(maxRowW, width);
    }

    const float totalDipW = maxRowW + 16.0f;
    const float totalDipH = static_cast<float>(rows.size()) * (rowH + rowGap) - rowGap + 16.0f;
    coop::ui_d2d::RectF work{};
    if (mon) {
        work = mon->workAreaPx;
        if (work.Width() <= 0 || work.Height() <= 0) work = mon->boundsPx;
        if (work.Width() <= 0 || work.Height() <= 0) return false;
        dpiScale = (std::min)({dpiScale, work.Width() / totalDipW, work.Height() / totalDipH});
    }
    const auto pixels = [dpiScale, mon](float dip, float limit) {
        const auto size = std::ceil(dip * dpiScale);
        return (std::max)(1, static_cast<int>(mon ? (std::min)(size, limit) : size));
    };
    const int pxW = pixels(totalDipW, work.Width());
    const int pxH = pixels(totalDipH, work.Height());

    enum class Align { Left, Center, Right };
    auto align = s.position.ends_with("_right") ? Align::Right :
                 s.position.ends_with("_center") ? Align::Center : Align::Left;
    int posX = 40, posY = 40;
    if (mon) {
        const int roomX = (std::max)(0, static_cast<int>(work.Width()) - pxW);
        const int roomY = (std::max)(0, static_cast<int>(work.Height()) - pxH);
        const int mx = (std::min)(roomX / 2, static_cast<int>(24.f * dpiScale));
        const int my = (std::min)(roomY / 2, static_cast<int>(28.f * dpiScale));
        const int left = static_cast<int>(work.left), top = static_cast<int>(work.top);
        available_ = {left, top, left + roomX, top + roomY};
        if (dragging_ && moved_) {
            s.position = "custom";
            s.hasCustomPosition = true;
            s.customXPct = percentOfRoom(pointer_.x - grab_.x, left, left + roomX);
            s.customYPct = percentOfRoom(pointer_.y - grab_.y, top, top + roomY);
            std::lock_guard lock(mutex_);
            engine_.setSettings(s);
        }
        if (s.position == "custom") {
            const auto offset = [](int room, float pct) {
                return std::clamp(static_cast<int>(std::lround(static_cast<float>(room) * (pct / 100.f))), 0, room);
            };
            posX = left + offset(roomX, s.customXPct);
            posY = top + offset(roomY, s.customYPct);
            if (s.customAlign == "left") align = Align::Left;
            else if (s.customAlign == "center") align = Align::Center;
            else if (s.customAlign == "right") align = Align::Right;
            else align = s.customXPct < 35.f ? Align::Left : s.customXPct > 65.f ? Align::Right : Align::Center;
        } else {
            posX = left + (align == Align::Left ? mx : align == Align::Right ? roomX - mx : roomX / 2);
            posY = top + (s.position.starts_with("top_") ? my : roomY - my);
        }
    }

    GdiDcGuard screen(nullptr);
    HDC mem = nullptr;
    bool drawn = false;
    for (int attempt = 0; attempt < 2 && !drawn; ++attempt) {
        mem = surface_.ensure(screen.dc, pxW, pxH);
        if (!mem) return false;
        if (!dcTarget_) {
            D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f * dpiScale, 96.0f * dpiScale);
            if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, dcTarget_.GetAddressOf()))) return false;
        }
        dcTarget_->SetDpi(96.0f * dpiScale, 96.0f * dpiScale);
        RECT bindRc{0, 0, pxW, pxH};
        if (FAILED(dcTarget_->BindDC(mem, &bindRc))) { discardTargetResources(); continue; }
        if (!fadeLayer_ && FAILED(dcTarget_->CreateLayer(nullptr, fadeLayer_.GetAddressOf()))) {
            discardTargetResources();
            continue;
        }

        dcTarget_->BeginDraw();
        dcTarget_->Clear(D2D1::ColorF(0, 0, 0, 0));
        auto capTheme = theme;
        capTheme.colors.surface.a = 0.f;
        capTheme.colors.tile = theme.colors.surface;
        capTheme.colors.tile.a *= alpha;
        capTheme.colors.btnBorder.a *= alpha;
        capTheme.colors.text = mat.text;
        capTheme.colors.text2 = mat.keycapText;
        capTheme.radii.control = mat.cornerRadiusDip;
        auto draw = [&](size_t i, float px, float py, float opacity) {
            if (opacity < 1.f) {
                auto params = D2D1::LayerParameters();
                params.opacity = opacity;
                dcTarget_->PushLayer(&params, fadeLayer_.Get());
            }
            const D2D1_RECT_F cardRc = D2D1::RectF(px, py, px + metrics[i].widthDip, py + metrics[i].heightDip);
            const auto panelHr = coop::ui_d2d::DrawAcrylicPanel(dcTarget_.Get(), cardRc, mat,
                mat.cornerRadiusDip, &noiseBrush_, true, win10);
            // Both single presses and repeated chords use the same measured monospaced keycaps.
            const auto pillHr = coop::ui_d2d::DrawDynamicPill(dcTarget_.Get(), dwriteFactory_.Get(), &iconCache_,
                contents[i], metrics[i], style, capTheme, D2D1::Point2F(px, py), coop::ui_d2d::PillVisualState::Normal);
            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> edge;
            if (SUCCEEDED(dcTarget_->CreateSolidColorBrush(mat.keycapBorder, &edge))) {
                for (const auto& key : metrics[i].keycaps) {
                    const auto& box = key.boxRect;
                    const float left = px + box.left + theme.radii.keycap;
                    const float right = px + box.right - theme.radii.keycap;
                    edge->SetColor(coop::ui_d2d::Rgba8(255,255,255,
                        alpha * (theme.mode == coop::ui_d2d::ResolvedThemeMode::Dark ? .05f : .75f)));
                    dcTarget_->DrawLine({left,py+box.top+1},{right,py+box.top+1},edge.Get());
                    edge->SetColor(mat.keycapBorder);
                    dcTarget_->DrawLine({left,py+box.bottom-0.5f},{right,py+box.bottom-0.5f},edge.Get(),1.5f);
                }
            }
            if (opacity < 1.f) dcTarget_->PopLayer();
            return SUCCEEDED(panelHr) && SUCCEEDED(pillHr);
        };
        size_t index = 0;
        bool drawFailed = false;
        for (size_t i = 0; i < rows.size() && !drawFailed; ++i) {
            const auto& row = rows[i];
            float px = align == Align::Left ? 8.0f : align == Align::Right ?
                totalDipW - widths[i] - 8.0f : (totalDipW - widths[i]) * 0.5f;
            for (const auto& item : row.items) {
                const auto& pm = metrics[index];
                const float py = 8.0f + static_cast<float>(i) * (rowH + rowGap) + row.offsetY +
                                 (rowH - pm.heightDip) * 0.5f;
                if (!draw(index, px, py, std::clamp(row.opacity * item.opacity, 0.f, 1.f))) {
                    drawFailed = true;
                    break;
                }
                px += pm.widthDip + rowGap;
                ++index;
            }
        }
        const HRESULT endHr = dcTarget_->EndDraw();
        if (endHr == D2DERR_RECREATE_TARGET) { discardTargetResources(); continue; }
        if (drawFailed || FAILED(endHr)) return false;
        drawn = true;
    }
    if (!drawn || !mem) return false;
    POINT dst{posX, posY};
    SIZE sz{pxW, pxH};
    POINT src{0, 0};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (!UpdateLayeredWindow(hWnd, screen.dc, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA)) {
        return false;
    }
    origin_ = dst;
    return SetWindowPos(hWnd, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW) != FALSE;
} catch (...) { return false; }

} // namespace coop::present_assist::detail
