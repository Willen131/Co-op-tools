// Purpose: Acrylic material tokens, appearance.txt I/O, live AppearanceHub, and ReadDirectoryChangesW watcher.
// Entry: GetAcrylicMaterial, PublishAppearance, SubscribeAppearance, AppearanceFileWatcher::Start.
// Layer: L2 libs/ui_d2d
// Thread: All hub/parser/token APIs are thread-safe; AppearanceFileWatcher owns an overlapped I/O thread.
// Ownership: Static immutable materials; mutex-guarded subscribers; RAII HANDLE cleanup.
// License: GPL-3.0

#include "coop/ui_d2d/Acrylic.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

namespace coop::ui_d2d {
namespace {

AcrylicMaterial MakeMaterial(ThemeAccent accent, ResolvedThemeMode mode) noexcept {
    const bool isDark = (mode == ResolvedThemeMode::Dark);
    const bool isClay = (accent == ThemeAccent::Clay);
    AcrylicMaterial m{};
    m.accent = accent;
    m.mode = mode;
    const auto& theme = GetThemeTokens(accent, mode);
    const auto& palette = theme.colors;
    m.text = palette.text;
    m.textMuted = palette.text3;
    m.selectedFill = palette.accentSoft;
    m.textSecondary = palette.text2;
    m.accentColor = palette.accent;
    m.selectedBar = palette.accent;
    m.primaryFill = palette.pri;
    m.primaryHoverFill = palette.priHover;
    m.primaryPressFill = palette.priPress;
    m.primaryText = palette.priText;

    if (isDark) {
        m.tint = isClay ? Rgba8(38, 37, 35, 0.82f) : Rgba8(36, 36, 38, 0.82f);
        m.tintWin10Fallback = isClay ? Rgba8(38, 37, 35, 0.90f) : Rgba8(36, 36, 38, 0.90f);
        m.outerBorder = Rgba8(255, 255, 255, 0.11f);
        m.innerRim = Rgba8(255, 255, 255, 0.06f);
        m.separator = Rgba8(255, 255, 255, 0.11f);
        m.hoverFill = Rgba8(255, 255, 255, 0.08f);
        m.pressFill = Rgba8(255, 255, 255, 0.13f);
        m.dangerFill = Rgba8(0xC9, 0x3B, 0x3B, 1.0f);
        m.dangerHoverFill = Rgba8(0xDA, 0x4A, 0x4A, 1.0f);
        m.dangerPressFill = Rgba8(0xB0, 0x2F, 0x2F, 1.0f);
        m.dangerText = Rgba8(255, 255, 255, 1.0f);
        m.keycapBg = Rgba8(255, 255, 255, 0.09f);
        m.keycapBorder = Rgba8(255, 255, 255, 0.14f);
        m.keycapText = Rgba8(242, 240, 236, 0.92f);
        m.shadowNear = Rgba8(0, 0, 0, 0.24f);
        m.shadowFar = Rgba8(0, 0, 0, 0.10f);
        m.noiseOpacity = isClay ? 0.022f : 0.0f;
    } else {
        m.tint = isClay ? Rgba8(252, 250, 247, 0.84f) : Rgba8(246, 246, 246, 0.84f);
        m.tintWin10Fallback = isClay ? Rgba8(252, 250, 247, 0.92f) : Rgba8(246, 246, 246, 0.92f);
        m.outerBorder = Rgba8(0, 0, 0, 0.09f);
        m.innerRim = Rgba8(255, 255, 255, 0.55f);
        m.separator = Rgba8(0, 0, 0, 0.09f);
        m.hoverFill = Rgba8(0, 0, 0, 0.06f);
        m.pressFill = Rgba8(0, 0, 0, 0.10f);
        m.dangerFill = Rgba8(0xC4, 0x2B, 0x1C, 1.0f);
        m.dangerHoverFill = Rgba8(0xD3, 0x39, 0x2A, 1.0f);
        m.dangerPressFill = Rgba8(0xA6, 0x23, 0x16, 1.0f);
        m.dangerText = Rgba8(255, 255, 255, 1.0f);
        m.keycapBg = Rgba8(0, 0, 0, 0.055f);
        m.keycapBorder = Rgba8(0, 0, 0, 0.11f);
        m.keycapText = m.textSecondary;
        m.shadowNear = Rgba8(20, 19, 17, 0.11f);
        m.shadowFar = Rgba8(20, 19, 17, 0.045f);
        m.noiseOpacity = isClay ? 0.018f : 0.0f;
    }

    m.cornerRadiusDip = theme.radii.card;
    m.controlRadiusDip = theme.radii.control;
    m.borderWidthDip = 1.0f;
    m.separatorWidthDip = 1.0f;
    m.selectedBarWidthDip = 12.0f;
    m.selectedBarHeightDip = 2.5f;
    return m;
}


std::string ToLowerAscii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

struct AppearanceHub {
    std::shared_mutex stateMutex;
    AppearanceState current{};
    bool initialized = false;

    std::mutex subMutex;
    uint64_t nextSubId = 1;
    std::unordered_map<uint64_t, AppearanceCallback> subscribers;

    void EnsureInitializedLocked() noexcept {
        if (!initialized) {
            current.accent = ThemeAccent::Clay;
            current.mode = ThemeMode::System;
            current.resolvedMode = ResolveThemeMode(ThemeMode::System, QuerySystemDarkMode());
            current.language = "zh";
            current.generation = 1;
            initialized = true;
        }
    }
};

AppearanceHub& Hub() noexcept {
    static AppearanceHub hub;
    return hub;
}

std::wstring ParentDirOf(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L".";
    if (pos == 0) return path.substr(0, 1);
    return path.substr(0, pos);
}

std::wstring FileNameOf(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

bool EqualsInsensitiveWide(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    return CompareStringOrdinal(
               a.data(), static_cast<int>(a.size()),
               b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

void EnableThreadEcoQos() noexcept {
    using SetThreadInfoFn = BOOL(WINAPI*)(HANDLE, THREAD_INFORMATION_CLASS, LPVOID, DWORD);
    static const auto setInfo = []() noexcept -> SetThreadInfoFn {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        return k32 ? reinterpret_cast<SetThreadInfoFn>(GetProcAddress(k32, "SetThreadInformation"))
                   : nullptr;
    }();
    if (!setInfo) return;
    THREAD_POWER_THROTTLING_STATE state{};
    state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    (void)setInfo(GetCurrentThread(), ThreadPowerThrottling,
                  &state, static_cast<DWORD>(sizeof(state)));
}

} // namespace

const AcrylicMaterial& GetAcrylicMaterial(ThemeAccent accent, ResolvedThemeMode mode) noexcept {
    static const auto kClayLightMat = MakeMaterial(ThemeAccent::Clay, ResolvedThemeMode::Light);
    static const auto kClayDarkMat = MakeMaterial(ThemeAccent::Clay, ResolvedThemeMode::Dark);
    static const auto kBlueLightMat = MakeMaterial(ThemeAccent::Blue, ResolvedThemeMode::Light);
    static const auto kBlueDarkMat = MakeMaterial(ThemeAccent::Blue, ResolvedThemeMode::Dark);
    if (accent == ThemeAccent::Blue) {
        return mode == ResolvedThemeMode::Dark ? kBlueDarkMat : kBlueLightMat;
    }
    return mode == ResolvedThemeMode::Dark ? kClayDarkMat : kClayLightMat;
}

const AcrylicMaterial& GetAcrylicMaterial(
    ThemeAccent accent, ThemeMode mode, bool systemPrefersDark) noexcept {
    return GetAcrylicMaterial(accent, ResolveThemeMode(mode, systemPrefersDark));
}

const AcrylicMaterial& GetAcrylicMaterial(const ThemeTokens& tokens) noexcept {
    return GetAcrylicMaterial(tokens.accent, tokens.mode);
}

D2D1_COLOR_F GetToastDotColor(const AcrylicMaterial& mat, ToastTone tone) noexcept {
    const bool isDark = (mat.mode == ResolvedThemeMode::Dark);
    switch (tone) {
        case ToastTone::Success:
            return isDark ? Rgba8(0x4C, 0xD0, 0x8D, 1.0f) : Rgba8(0x2A, 0x94, 0x5E, 1.0f);
        case ToastTone::Warning:
            return isDark ? Rgba8(0xF0, 0xB4, 0x4C, 1.0f) : Rgba8(0xC9, 0x7A, 0x16, 1.0f);
        case ToastTone::Error:
            return isDark ? Rgba8(0xF0, 0x6A, 0x6A, 1.0f) : Rgba8(0xC9, 0x3B, 0x3B, 1.0f);
        case ToastTone::Info:
            return isDark ? Rgba8(0x60, 0xB8, 0xF0, 1.0f) : Rgba8(0x00, 0x67, 0xC0, 1.0f);
        case ToastTone::Accent:
        default:
            return mat.accentColor;
    }
}

bool QuerySystemDarkMode() noexcept {
    DWORD appsUseLightTheme = 1;
    DWORD cb = sizeof(appsUseLightTheme);
    const LSTATUS st = RegGetValueW(
        HKEY_CURRENT_USER,
        LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &appsUseLightTheme,
        &cb);
    return st == ERROR_SUCCESS && appsUseLightTheme == 0u;
}

bool IsHighContrastActive() noexcept {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (!SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)) {
        return false;
    }
    return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0u;
}

AcrylicMaterial GetHudWindowMaterial(const AppearanceState& appearance) noexcept {
    auto mat = GetAcrylicMaterial(appearance.accent, appearance.resolvedMode);
    if (!IsHighContrastActive()) return mat;
    const auto color = [](int index) noexcept {
        const COLORREF rgb = GetSysColor(index);
        return Rgba8(GetRValue(rgb), GetGValue(rgb), GetBValue(rgb));
    };
    mat.tint = mat.tintWin10Fallback = mat.keycapBg = mat.hoverFill = color(COLOR_WINDOW);
    mat.outerBorder = mat.keycapBorder = mat.keycapText = mat.text = mat.textSecondary =
        mat.textMuted = mat.accentColor = color(COLOR_WINDOWTEXT);
    mat.primaryFill = mat.primaryHoverFill = mat.dangerFill = mat.dangerHoverFill = color(COLOR_HIGHLIGHT);
    mat.primaryText = mat.dangerText = color(COLOR_HIGHLIGHTTEXT);
    mat.shadowNear.a = mat.shadowFar.a = mat.innerRim.a = mat.noiseOpacity = 0.0f;
    return mat;
}

bool ParseAppearanceLine(
    std::string_view line, AppearanceState* outState, bool systemPrefersDark) noexcept {
    if (outState == nullptr) return false;
    try {
        std::string clean(line);
        if (clean.size() >= 3 &&
            static_cast<unsigned char>(clean[0]) == 0xEF &&
            static_cast<unsigned char>(clean[1]) == 0xBB &&
            static_cast<unsigned char>(clean[2]) == 0xBF) {
            clean.erase(0, 3);
        }
        const size_t nl = clean.find_first_of("\r\n");
        if (nl != std::string::npos) clean.resize(nl);

        std::istringstream iss(clean);
        std::string tokAccent, tokMode, tokLang;
        if (!(iss >> tokAccent >> tokMode >> tokLang)) {
            return false;
        }
        const std::string a = ToLowerAscii(tokAccent);
        const std::string m = ToLowerAscii(tokMode);
        AppearanceState parsed{};
        if (a == "clay") {
            parsed.accent = ThemeAccent::Clay;
        } else if (a == "blue") {
            parsed.accent = ThemeAccent::Blue;
        } else {
            return false;
        }

        if (m == "light") {
            parsed.mode = ThemeMode::Light;
        } else if (m == "dark") {
            parsed.mode = ThemeMode::Dark;
        } else if (m == "system") {
            parsed.mode = ThemeMode::System;
        } else {
            return false;
        }

        parsed.resolvedMode = ResolveThemeMode(parsed.mode, systemPrefersDark);
        parsed.language = NormalizeHudLanguageCode(tokLang);
        *outState = std::move(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

std::string FormatAppearanceLine(const AppearanceState& state) {
    const char* accentStr = (state.accent == ThemeAccent::Blue) ? "blue" : "clay";
    const char* modeStr = "system";
    if (state.mode == ThemeMode::Light) modeStr = "light";
    else if (state.mode == ThemeMode::Dark) modeStr = "dark";
    const std::string lang = NormalizeHudLanguageCode(state.language);
    return std::string(accentStr) + " " + modeStr + " " + lang + "\n";
}

bool ReadAppearanceFile(const std::wstring& filePath, AppearanceState* outState) noexcept {
    if (filePath.empty() || outState == nullptr) return false;
    try {
        HANDLE h = CreateFileW(
            filePath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        char buf[256]{};
        DWORD readBytes = 0;
        const BOOL ok = ReadFile(h, buf, static_cast<DWORD>(sizeof(buf) - 1), &readBytes, nullptr);
        CloseHandle(h);
        if (!ok || readBytes == 0) return false;
        return ParseAppearanceLine(std::string_view(buf, readBytes), outState);
    } catch (...) {
        return false;
    }
}

bool WriteAppearanceFileAtomic(const std::wstring& filePath, const AppearanceState& state) noexcept {
    if (filePath.empty()) return false;
    try {
        const std::string line = FormatAppearanceLine(state);
        static std::atomic<uint64_t> serial{0};
        const auto prefix = filePath + L"." + std::to_wstring(GetCurrentProcessId()) +
                            L"." + std::to_wstring(GetTickCount64()) + L".";
        std::wstring tmpPath;
        HANDLE h = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 8; ++attempt) {
            tmpPath = prefix + std::to_wstring(serial.fetch_add(1, std::memory_order_relaxed)) + L".tmp";
            h = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS) break;
        }
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const BOOL ok = WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
        const bool complete = ok && written == line.size() && FlushFileBuffers(h);
        if (!CloseHandle(h) || !complete) {
            DeleteFileW(tmpPath.c_str());
            return false;
        }
        if (!MoveFileExW(tmpPath.c_str(), filePath.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmpPath.c_str());
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

AppearanceState CurrentAppearance() noexcept {
    auto& hub = Hub();
    {
        std::shared_lock lock(hub.stateMutex);
        if (hub.initialized) return hub.current;
    }
    std::unique_lock lock(hub.stateMutex);
    hub.EnsureInitializedLocked();
    return hub.current;
}

const ThemeTokens& CurrentThemeTokens() noexcept {
    const auto st = CurrentAppearance();
    return GetThemeTokens(st.accent, st.resolvedMode);
}

const AcrylicMaterial& CurrentAcrylicMaterial() noexcept {
    const auto st = CurrentAppearance();
    return GetAcrylicMaterial(st.accent, st.resolvedMode);
}

static uint64_t Publish(const AppearanceState& state, bool systemRefresh) noexcept {
    auto& hub = Hub();
    AppearanceState next = state;
    next.resolvedMode = ResolveThemeMode(state.mode, state.mode == ThemeMode::System && QuerySystemDarkMode());
    try {
        next.language = NormalizeHudLanguageCode(state.language);
    } catch (...) {
        next.language = "en";
    }

    bool changed = false;
    {
        std::unique_lock lock(hub.stateMutex);
        hub.EnsureInitializedLocked();
        // A settings write may have won the race with WM_SETTINGCHANGE.
        if (systemRefresh && hub.current.generation != state.generation) return state.generation;
        if (hub.current.accent != next.accent ||
            hub.current.mode != next.mode ||
            hub.current.resolvedMode != next.resolvedMode ||
            hub.current.language != next.language) {
            next.generation = hub.current.generation + 1;
            hub.current = next;
            changed = true;
        } else {
            next = hub.current;
        }
    }

    if (changed) {
        std::vector<AppearanceCallback> callbacks;
        {
            std::lock_guard lock(hub.subMutex);
            callbacks.reserve(hub.subscribers.size());
            for (const auto& kv : hub.subscribers) {
                if (kv.second) callbacks.push_back(kv.second);
            }
        }
        for (const auto& cb : callbacks) {
            try {
                cb(next);
            } catch (...) {
            }
        }
    }
    return next.generation;
}

uint64_t PublishAppearance(const AppearanceState& state) noexcept {
    return Publish(state, false);
}

uint64_t PublishAppearanceLine(std::string_view line) noexcept {
    AppearanceState parsed{};
    if (!ParseAppearanceLine(line, &parsed)) {
        return CurrentAppearance().generation;
    }
    return PublishAppearance(parsed);
}

bool SyncAppearanceFromFile(const std::wstring& filePath) noexcept {
    AppearanceState parsed{};
    if (!ReadAppearanceFile(filePath, &parsed)) {
        return false;
    }
    (void)PublishAppearance(parsed);
    return true;
}

bool RefreshSystemThemeIfNeeded() noexcept {
    auto& hub = Hub();
    ResolvedThemeMode cachedResolved = ResolvedThemeMode::Light;
    {
        std::shared_lock lock(hub.stateMutex);
        if (!hub.initialized || hub.current.mode != ThemeMode::System) {
            return false;
        }
        cachedResolved = hub.current.resolvedMode;
    }
    const ResolvedThemeMode liveResolved = ResolveThemeMode(ThemeMode::System, QuerySystemDarkMode());
    if (liveResolved == cachedResolved) {
        return false;
    }
    const auto cur = CurrentAppearance();
    if (cur.mode != ThemeMode::System) {
        return false;
    }
    const auto prevGen = cur.generation;
    return Publish(cur, true) != prevGen;
}

AppearanceSubscription::~AppearanceSubscription() {
    Reset();
}

AppearanceSubscription::AppearanceSubscription(AppearanceSubscription&& other) noexcept
    : id_(other.id_) {
    other.id_ = 0;
}

AppearanceSubscription& AppearanceSubscription::operator=(AppearanceSubscription&& other) noexcept {
    if (this != &other) {
        Reset();
        id_ = other.id_;
        other.id_ = 0;
    }
    return *this;
}

void AppearanceSubscription::Reset() noexcept {
    if (id_ != 0) {
        auto& hub = Hub();
        std::lock_guard lock(hub.subMutex);
        hub.subscribers.erase(id_);
        id_ = 0;
    }
}

AppearanceSubscription SubscribeAppearance(AppearanceCallback cb) {
    if (!cb) return {};
    auto& hub = Hub();
    std::lock_guard lock(hub.subMutex);
    const uint64_t id = hub.nextSubId++;
    hub.subscribers.emplace(id, std::move(cb));
    return AppearanceSubscription(id);
}

AppearanceSubscription SubscribeAppearanceWindow(HWND hwnd, UINT messageId) {
    if (!hwnd || messageId == 0) return {};
    return SubscribeAppearance([hwnd, messageId](const AppearanceState& state) {
        if (IsWindow(hwnd)) {
            PostMessageW(hwnd, messageId, static_cast<WPARAM>(state.generation), 0);
        }
    });
}

struct AppearanceFileWatcher::Impl {
    std::wstring filePath;
    std::wstring dirPath;
    std::wstring fileName;
    HANDLE stopEvent = nullptr;
    HANDLE readyEvent = nullptr;
    HANDLE dirHandle = INVALID_HANDLE_VALUE;
    std::thread worker;
    std::atomic<bool> running{false};

    ~Impl() {
        if (dirHandle != INVALID_HANDLE_VALUE) CloseHandle(dirHandle);
        if (readyEvent) CloseHandle(readyEvent);
        if (stopEvent) CloseHandle(stopEvent);
    }

    void Run() noexcept {
        EnableThreadEcoQos();
        HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ioEvent) {
            running.store(false, std::memory_order_release);
            return;
        }
        alignas(DWORD) unsigned char buffer[4096]{};
        HANDLE waitHandles[2] = {stopEvent, ioEvent};
        bool firstRead = true;
        while (running.load(std::memory_order_acquire)) {
            ResetEvent(ioEvent);
            OVERLAPPED ov{};
            ov.hEvent = ioEvent;
            const BOOL issued = ReadDirectoryChangesW(
                dirHandle, buffer, sizeof(buffer), FALSE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE,
                nullptr, &ov, nullptr);
            if (!issued) break;
            if (firstRead) {
                // The OS is now watching, even if the worker has not consumed a change.
                SetEvent(readyEvent);
                firstRead = false;
            }
            const DWORD waitRes = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
            if (waitRes != WAIT_OBJECT_0 + 1) {
                CancelIoEx(dirHandle, &ov);
                DWORD unused = 0;
                GetOverlappedResult(dirHandle, &ov, &unused, TRUE);
                break;
            }
            DWORD bytes = 0;
            if (!GetOverlappedResult(dirHandle, &ov, &bytes, FALSE)) continue;
            // bytes == 0 on a completed ReadDirectoryChangesW indicates OS buffer overflow.
            bool matched = (bytes == 0);
            DWORD offset = 0;
            constexpr DWORD kHeaderSize = static_cast<DWORD>(offsetof(FILE_NOTIFY_INFORMATION, FileName));
            while (!matched && bytes >= kHeaderSize && offset <= bytes - kHeaderSize) {
                const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer + offset);
                const DWORD avail = bytes - offset - kHeaderSize;
                if (info->FileNameLength <= avail) {
                    const std::wstring_view name(info->FileName, info->FileNameLength / sizeof(wchar_t));
                    if (EqualsInsensitiveWide(name, fileName)) {
                        matched = true;
                        break;
                    }
                }
                if (info->NextEntryOffset == 0 || info->NextEntryOffset > bytes - offset) break;
                offset += info->NextEntryOffset;
            }
            if (matched) {
                for (int attempt = 0; attempt < 3; ++attempt) {
                    if (SyncAppearanceFromFile(filePath)) break;
                    if (WaitForSingleObject(stopEvent, 15) == WAIT_OBJECT_0) break;
                }
            }
        }
        CloseHandle(ioEvent);
        running.store(false, std::memory_order_release);
    }
};

AppearanceFileWatcher::AppearanceFileWatcher() = default;
AppearanceFileWatcher::~AppearanceFileWatcher() { Stop(); }

bool AppearanceFileWatcher::Start(const std::wstring& filePath, bool syncImmediately) {
    Stop();
    if (filePath.empty()) return false;
    auto impl = std::make_unique<Impl>();
    impl->filePath = filePath;
    impl->dirPath = ParentDirOf(filePath);
    impl->fileName = FileNameOf(filePath);
    if (syncImmediately) {
        (void)SyncAppearanceFromFile(filePath);
    }
    impl->stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!impl->stopEvent) return false;
    impl->readyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!impl->readyEvent) return false;
    impl->dirHandle = CreateFileW(
        impl->dirPath.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (impl->dirHandle == INVALID_HANDLE_VALUE) return false;
    impl->running.store(true, std::memory_order_release);
    Impl* raw = impl.get();
    try {
        impl->worker = std::thread([raw]() { raw->Run(); });
    } catch (...) {
        return false;
    }
    impl_ = std::move(impl);
    // A dead worker takes precedence over registration if both handles are signaled.
    const HANDLE startup[] = {impl_->worker.native_handle(), impl_->readyEvent};
    constexpr DWORD kRegistrationTimeoutMs = 3000;
    if (WaitForMultipleObjects(2, startup, FALSE, kRegistrationTimeoutMs) != WAIT_OBJECT_0 + 1 ||
        !impl_->running.load(std::memory_order_acquire)) {
        Stop();
        return false;
    }
    return true;
}

void AppearanceFileWatcher::Stop() noexcept {
    if (!impl_) return;
    impl_->running.store(false, std::memory_order_release);
    if (impl_->stopEvent) SetEvent(impl_->stopEvent);
    if (impl_->worker.joinable()) impl_->worker.join();
    impl_.reset();
}

bool AppearanceFileWatcher::IsRunning() const noexcept {
    return impl_ && impl_->running.load(std::memory_order_acquire);
}

} // namespace coop::ui_d2d
