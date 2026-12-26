// Purpose: protected picker presentation on a supervised offline fixture
// Entry: PickerDiag::begin, publish, reset
// Layer: L4 dev_inspector
// Thread: picker UI, one bounded local pipe message per armed invocation
// Ownership: U4 statistics only, WU02 fixed fixture render target only
// License: GPL-3.0
#pragma once
#include "internal.h"
#include <coop/ui_d2d/Acrylic.h>
#include <array>
#include <dwmapi.h>
#include <filesystem>

namespace coop::dev_inspector::picker_diag {
namespace fs = std::filesystem;
using Text = std::wstring_view;

inline bool guid(Text s) noexcept {
    if (s.size() != 36)
        return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? s[i] != L'-' : Text(L"0123456789abcdefABCDEF").find(s[i]) == Text::npos)
            return false;
    }
    return true;
}

inline bool layout(fs::path root, Text desk) {
    if (desk.size() != 47 || !desk.starts_with(L"CoopSoak-{") || desk.back() != L'}' ||
        !guid(desk.substr(10, 36)))
        return false;
    if (root.filename().native() == desk)
        return root.parent_path().filename() == L"u4soak" &&
               root.parent_path().parent_path().filename() == L".build";
    if (root.filename() != L"portable")
        return false;
    const auto theme = root.parent_path().filename();
    root = root.parent_path().parent_path();
    return (theme == L"clay-light" || theme == L"clay-dark" || theme == L"blue-light" ||
            theme == L"blue-dark") && guid(root.filename().native()) &&
           root.parent_path().filename() == L"wu02" && root.parent_path().parent_path().filename() == L".build";
}

inline bool flags(const fs::path &root) {
    if (!root.is_absolute() || root.root_name().native().size() != 2 ||
        GetDriveTypeW(root.root_path().c_str()) != DRIVE_FIXED)
        return false;
    for (auto dir = root / L"data"; dir != dir.root_path(); dir = dir.parent_path()) {
        const auto attr = GetFileAttributesW(dir.c_str());
        if ((attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY)
            return false;
    }
    for (const auto name : {L"portable.flag", L"data\\search-fixture.flag", L"data\\pure_offline.flag"}) {
        Handle file(CreateFileW((root / name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        DWORD count{};
        char value[2]{};
        if (file.get() == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file.get(), &info) ||
            info.nNumberOfLinks != 1 || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            !ReadFile(file.get(), value, sizeof(value), &count, nullptr) || count != 1 || value[0] != '1')
            return false;
    }
    return true;
}

struct Record {
    uint64_t version, pid, created, hwnd, target, generation, frequency, sampled, submitted, matches;
    uint64_t visible, repainted, frameBefore, refreshBefore, blankBefore, frameAfter, composed;
    uint64_t presentId, presentRefresh, fence, dpi, width, height, theme;
};
static_assert(sizeof(Record) == 24 * sizeof(uint64_t));
static_assert(sizeof(DWM_TIMING_INFO) == 292 && offsetof(DWM_TIMING_INFO, qpcVBlank) == 28 &&
              offsetof(DWM_TIMING_INFO, cRefresh) == 36 && offsetof(DWM_TIMING_INFO, qpcCompose) == 48 &&
              offsetof(DWM_TIMING_INFO, cFrame) == 56 && offsetof(DWM_TIMING_INFO, cFrameConfirmed) == 88);

inline bool fixture(const std::array<unsigned, 121> &grid, unsigned reference, size_t format, Text help) noexcept {
    return reference == 0xffffff && !format &&
           (help == L"Tab 格式   Space 对比   Enter 复制   Esc 取消" ||
            help == L"Tab format   Space compare   Enter copy   Esc cancel" ||
            help == L"Tab format   Space compare   Enter copy   Esc") &&
           std::ranges::all_of(grid, [](unsigned color) { return color == 0x2385c1; });
}

inline bool canvasMatches(const std::vector<uint8_t> &bgra, uint32_t width, uint32_t height, UINT dpi) noexcept {
    if (dpi < 96 || dpi > 384 || width != (284 * dpi + 48) / 96 || height != (348 * dpi + 48) / 96 ||
        bgra.size() != size_t(width) * height * 4)
        return false;
    for (UINT j = 0; j < 11; ++j)
        for (UINT i = 0; i < 11; ++i) {
            const auto x = (31 + 22 * i) * dpi / 96;
            const auto y = (26 + 22 * j) * dpi / 96;
            const auto *p = bgra.data() + 4 * (y * width + x);
            if (p[0] != 193 || p[1] != 133 || p[2] != 35 || p[3] != 255)
                return false;
        }
    return true;
}

inline bool inputDesktop(Text expected) noexcept {
    wchar_t name[64]{};
    DWORD bytes{};
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input)
        return false;
    const bool match = GetUserObjectInformationW(input, UOI_NAME, name, sizeof(name), &bytes) && name == expected;
    return CloseDesktop(input) && match;
}

inline uint64_t ticks() noexcept {
    LARGE_INTEGER q{};
    return QueryPerformanceCounter(&q) ? uint64_t(q.QuadPart) : 0;
}

inline uint64_t birth(HANDLE process) noexcept {
    FILETIME born{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process, &born, &exit, &kernel, &user))
        return 0;
    return (uint64_t(born.dwHighDateTime) << 32) | born.dwLowDateTime;
}

inline bool guarded(HWND window) noexcept {
    DWORD policy{}, cloaked{}, pid{};
    return window && GetWindowThreadProcessId(window, &pid) == GetCurrentThreadId() &&
           pid == GetCurrentProcessId() && IsWindowVisible(window) && !IsIconic(window) &&
           GetForegroundWindow() == window && GetFocus() == window && GetCapture() == window &&
           GetWindowDisplayAffinity(window, &policy) && policy == WDA_EXCLUDEFROMCAPTURE &&
           DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)) == S_OK && !cloaked;
}

inline bool timing(DWM_TIMING_INFO &info) noexcept {
    info.cbSize = sizeof(info);
    return DwmGetCompositionTimingInfo(nullptr, &info) == S_OK && info.cFrame && info.cRefresh && info.qpcVBlank;
}

inline bool fence(const ui_d2d::AcrylicSurface &surface, Record &row) noexcept {
    uint32_t present{}, refresh{};
    if (surface.WaitForSubmission(&present) != S_OK)
        return false;
    // Global DWM time alone never identifies this window. Keep the UI thread on
    // the verified paint through the fence. DXGI additionally identifies its flip.
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWM_TIMING_INFO after{};
        if (DwmFlush() != S_OK || !timing(after))
            return false;
        if (after.cFrame <= row.frameBefore || after.qpcCompose <= row.repainted ||
            after.qpcVBlank <= row.repainted || after.cRefresh <= row.refreshBefore ||
            (present && !surface.Presented(present, &refresh)))
            continue;
        row.frameAfter = after.cFrame;
        row.composed = after.qpcCompose;
        row.presentId = present;
        row.presentRefresh = refresh;
        row.fence = ticks();
        return row.fence > row.composed;
    }
    return false;
}

class PickerDiag {
    Handle pipe;
    HWND target{};
    uint64_t serial{};
    bool pending{};
    fs::path root;
    std::wstring desk;
    DWORD controller{};
    uint64_t controllerBorn{}, canvasTheme{};
    Record row{};
    unsigned draws{};
    bool matches{};
    static bool enabled() noexcept {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"COOP_PICKER_DIAG", value, 2) == 1 && value[0] == L'1';
    }
    static bool controllerInJob(DWORD owner) noexcept {
        // Both supervisors place the Python controller and its host in a private nested Job.
        alignas(JOBOBJECT_BASIC_PROCESS_ID_LIST) BYTE storage[
            sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 64 * sizeof(ULONG_PTR)]{};
        auto *list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST *>(storage);
        if (!QueryInformationJobObject(nullptr, JobObjectBasicProcessIdList, list, sizeof(storage), nullptr) ||
            list->NumberOfAssignedProcesses != list->NumberOfProcessIdsInList || list->NumberOfProcessIdsInList > 65)
            return false;
        for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i)
            if (list->ProcessIdList[i] == owner)
                return true;
        return false;
    }
    bool ownsPatch(POINT p) const noexcept {
        POINT actual{};
        if (!target || p.x != 96 || p.y != 96 || !GetCursorPos(&actual) || actual.x != p.x || actual.y != p.y ||
            !IsWindowVisible(target) || IsIconic(target))
            return false;
        for (LONG offset = -5; offset <= 5; ++offset)
            for (LONG y = -5; y <= 5; ++y)
                if (WindowFromPoint({p.x + offset, p.y + y}) != target)
                    return false;
        return true;
    }
    bool authorized(POINT point) const {
        DWORD owner{}, peer{}, bytes{};
        wchar_t desktop[64]{}, cls[32]{};
        if (!enabled() || !pipe || !GetNamedPipeServerProcessId(pipe.get(), &peer) || peer != controller ||
            !GetWindowThreadProcessId(target, &owner) || owner != peer || !controllerInJob(owner) ||
            !GetClassNameW(target, cls, 32) || (Text(cls) != L"Static" && Text(cls) != L"STATIC") ||
            (GetWindowLongPtrW(target, GWL_STYLE) & SS_TYPEMASK) != SS_BITMAP ||
            !GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desktop,
                                       sizeof(desktop), &bytes) || desk != desktop || !ownsPatch(point))
            return false;
        if (!canvasTheme)
            return true;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, owner));
        wchar_t request[128]{};
        const auto expected = std::format(L"{}:{}:{}:{}", root.parent_path().filename().native(),
                                          controller, controllerBorn, desk);
        return controllerBorn && process && birth(process.get()) == controllerBorn && inputDesktop(desk) &&
               GetEnvironmentVariableW(L"COOP_PICKER_CANVAS", request, 128) == expected.size() &&
               expected == request && flags(root) &&
               reinterpret_cast<uintptr_t>(GetPropW(target, L"CoopTools.Picker.WU02")) == serial;
    }
  public:
    void reset() noexcept {
        pending = false;
        row = {};
        draws = 0;
        matches = true;
        canvasTheme = 0;
        pipe.reset();
        target = nullptr;
    }
    bool begin(POINT point) noexcept {
        reset();
        if (!enabled())
            return false;
        try {
            wchar_t image[1024]{}, desktop[64]{}, token[33]{};
            DWORD bytes{};
            BOOL job{};
            const auto n = GetModuleFileNameW(nullptr, image, 1024);
            if (!n || n >= 1024 || !IsProcessInJob(GetCurrentProcess(), nullptr, &job) || !job ||
                !GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desktop,
                                           sizeof(desktop), &bytes) ||
                GetEnvironmentVariableW(L"COOP_PICKER_SESSION", token, 33) != 32 ||
                Text(token).find_first_not_of(L"0123456789abcdef") != Text::npos)
                return false;
            const fs::path exe(image);
            if (exe.filename() != L"CoopTools.exe" || !layout(exe.parent_path(), desktop) || !flags(exe.parent_path()))
                return false;
            root = exe.parent_path();
            desk = desktop;
            target = WindowFromPoint(point);
            if (!target || !GetWindowThreadProcessId(target, &controller) || controller == GetCurrentProcessId() ||
                !controllerInJob(controller))
                return false;
            if (root.filename() == L"portable") {
                const auto theme = root.parent_path().filename();
                canvasTheme = theme == L"clay-light" ? 1 : theme == L"clay-dark" ? 2 : theme == L"blue-light" ? 3 : 4;
                Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, controller));
                if (!process || !(controllerBorn = birth(process.get())))
                    return false;
            }
            const auto name = std::wstring(L"\\\\.\\pipe\\CoopTools.Picker.") + token;
            Handle client(CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                      SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr));
            if (client.get() == INVALID_HANDLE_VALUE)
                return false;
            pipe = std::move(client);
            ++serial;
            if (!authorized(point)) {
                reset();
                return false;
            }
            pending = true;
            return true;
        } catch (...) {
            reset();
            return false;
        }
    }
    void content(const std::array<unsigned, 121> &pixels, unsigned reference, size_t format,
                 Text help, const ui_d2d::ThemeTokens &theme) noexcept {
        if (!pending)
            return;
        ++draws;
        const unsigned id = 1u + (theme.accent == ui_d2d::ThemeAccent::Blue ? 2u : 0u) +
                            (theme.mode == ui_d2d::ResolvedThemeMode::Dark ? 1u : 0u);
        matches = matches && fixture(pixels, reference, format, help) && (!canvasTheme || id == canvasTheme);
    }
    void first(LARGE_INTEGER sampled, LARGE_INTEGER submitted) noexcept {
        if (!pending || draws != 1 || !matches || sampled.QuadPart <= 0 || submitted.QuadPart <= sampled.QuadPart) {
            reset();
            return;
        }
        row.sampled = sampled.QuadPart;
        row.submitted = submitted.QuadPart;
    }
    template<class Paint>
    void publish(HWND window, POINT point, const ui_d2d::AcrylicSurface &surface, Paint paint) noexcept {
        if (!pending)
            return;
        try {
            RECT bounds{};
            DWM_TIMING_INFO before{};
            LARGE_INTEGER frequency{}, stamp{};
            const auto dpi = GetDpiForWindow(window);
            if (!row.submitted || draws != 1 || !authorized(point) || !guarded(window) || !timing(before) ||
                !QueryPerformanceFrequency(&frequency) || dpi < 96 || dpi > 384 || !GetClientRect(window, &bounds) ||
                bounds.right != MulDiv(284, dpi, 96) || bounds.bottom != MulDiv(348, dpi, 96))
                return reset();
            row.visible = ticks();
            if (!paint(bounds.right, bounds.bottom, &stamp) || stamp.QuadPart <= 0 || !pending ||
                draws != 2 || !matches || !guarded(window))
                return reset();
            pending = false;
            row.repainted = stamp.QuadPart;
            row.frameBefore = before.cFrame;
            row.refreshBefore = before.cRefresh;
            row.blankBefore = before.qpcVBlank;
            if (!fence(surface, row) || !guarded(window) || !authorized(point))
                return reset();
            row.version = 2;
            row.pid = GetCurrentProcessId();
            row.created = birth(GetCurrentProcess());
            row.hwnd = reinterpret_cast<uintptr_t>(window);
            row.target = reinterpret_cast<uintptr_t>(target);
            row.generation = serial;
            row.frequency = frequency.QuadPart;
            row.matches = 121;
            row.dpi = dpi;
            row.width = bounds.right;
            row.height = bounds.bottom;
            row.theme = canvasTheme;
            std::vector<uint8_t> message;
            if (canvasTheme) {
                uint32_t width{}, height{};
                if (!surface.ReadbackLastFrameBgra(&message, &width, &height) ||
                    width != row.width || height != row.height || !canvasMatches(message, width, height, dpi) ||
                    !guarded(window) || !authorized(point))
                    return reset();
            }
            const auto *header = reinterpret_cast<const uint8_t *>(&row);
            message.insert(message.begin(), header, header + sizeof(row));
            DWORD written{};
            if (!WriteFile(pipe.get(), message.data(), static_cast<DWORD>(message.size()), &written, nullptr) ||
                written != message.size())
                reset();
        } catch (...) {
            reset();
        }
    }
};
} // namespace coop::dev_inspector::picker_diag
