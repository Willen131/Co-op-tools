// Purpose: Remote desktop anti-stuck-modifier engine, hotkey tunnel and IME sanitizer
// Entry: RemoteMasterEngine
// Layer: L4 file_dialog (private)
// Thread: UI / Hook-safe atomics; zero background WM_TIMER polling
// Ownership: Owned state; safe dry-run mode for isolated tests
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace coop::file_dialog::detail {

struct RemoteMasterSettings {
    bool enabled{false};
    bool hotkeyTunnelEnabled{true};
    bool emergencyFlushEnabled{true};
    bool doubleRightCtrlTrigger{false};
    bool imeSanitizerEnabled{true};
    std::string emergencyShortcut{"Ctrl+Alt+Backspace"};
    std::vector<std::string> targetProcesses{
        "ToDesk.exe", "SunloginClient.exe", "AnyDesk.exe", "RustDesk.exe",
        "mstsc.exe", "msrdc.exe", "msrdcw.exe", "TeamViewer.exe",
        "vncviewer.exe", "tv_w32.exe", "parsec.exe", "parsecd.exe",
        "Splashtop.exe", "UltraViewer_Desktop.exe", "vmware.exe", "vmware-vmx.exe",
        "vmware-remotemks.exe", "VirtualBoxVM.exe", "vmconnect.exe",
        "uuremote.exe", "GameViewer.exe", "Moonlight.exe"
    };
    std::vector<std::string> targetClasses{
        "TscShellContainerClass", "TSSHELLWND", "IHWindowClass", "OPContainerClass",
        "SunloginMain", "SunloginRemote", "ToDesk_Main", "ToDesk_Remote",
        "anydesk", "RustDesk", "TeamViewer"
    };
};

struct ParsedEmergencyShortcut {
    bool valid{false};
    bool ctrl{false};
    bool alt{false};
    bool shift{false};
    bool win{false};
    UINT vk{0};
};

struct FlushReport {
    bool executed{false};
    bool dryRun{false};
    size_t keyUpCount{0};
    size_t mouseUpCount{0};
    HWND targetWindow{nullptr};
};

class RemoteMasterEngine {
public:
    RemoteMasterEngine();

    RemoteMasterSettings getSettings() const;
    void updateSettings(const RemoteMasterSettings& settings);
    ParsedEmergencyShortcut getParsedEmergencyShortcut() const;

    bool isRemoteForeground() const noexcept { return isRemoteForeground_.load(std::memory_order_acquire); }
    bool isImeSanitized() const noexcept { return imeSanitized_.load(std::memory_order_acquire); }
    HWND activeRemoteHwnd() const noexcept { return activeRemoteHwnd_.load(std::memory_order_acquire); }

    void reconcileForegroundState();
    FlushReport flushModifiers(HWND targetHwnd = nullptr, bool manualRescue = false, bool dryRun = false);
    bool onLowLevelKeyboardEvent(const KBDLLHOOKSTRUCT& data, WPARAM wParam, bool dryRun = false);
    void resetAllState() noexcept;

    void setMockForeground(HWND hwnd, bool isRemote, std::string_view processName = {});
    void clearMockForeground() noexcept;

    static bool isRemoteProcessOrClass(std::wstring_view processName,
                                       std::wstring_view className,
                                       const std::vector<std::string>& targetProcesses,
                                       const std::vector<std::string>& targetClasses);
    static bool isWslgProxyProcessOrWindow(std::wstring_view processImagePath,
                                           std::wstring_view className,
                                           std::wstring_view windowTitle = {}) noexcept;
    static bool isRawInputRemoteClient(std::string_view processName,
                                       std::wstring_view className = {}) noexcept;
    static bool isWindowCloakedOrOffCurrentDesktop(DWORD dwmCloaked,
                                                   bool onCurrentVirtualDesktop = true) noexcept;
    static bool isWindowCloakedOrOffCurrentDesktop(HWND hwnd) noexcept;
    static std::vector<INPUT> buildEmergencyFlushInputs();
    static ParsedEmergencyShortcut parseEmergencyShortcut(std::string_view str);
    static LPARAM makeKeyLParam(DWORD scanCode, bool isExtended, bool isKeyUp,
                                bool isAltDown, bool isRepeat = false) noexcept;

private:
    void syncAtomicsLocked() noexcept;
    void onRemoteGain(HWND hwnd);
    void onRemoteLoss(HWND hwnd);
    void postKeyToTarget(HWND fg, UINT msg, DWORD vk, DWORD scanCode, bool isExtended, bool isAltDown) noexcept;
    bool checkWindowIsRemote(HWND hwnd, std::string* outProc, bool* outRawInput);

    mutable std::recursive_mutex mutex_;
    RemoteMasterSettings settings_{};
    ParsedEmergencyShortcut parsedShortcut_{};

    std::atomic<bool> enabled_{false};
    std::atomic<bool> hotkeyTunnel_{true};
    std::atomic<bool> emergencyFlush_{true};
    std::atomic<bool> doubleRightCtrl_{false};
    std::atomic<bool> imeSanitizer_{true};
    std::atomic<uint64_t> packedShortcut_{0};

    std::atomic<bool> isRemoteForeground_{false};
    std::atomic<bool> activeIsRawInput_{false};
    std::atomic<HWND> activeRemoteHwnd_{nullptr};
    std::atomic<HWND> lastRemoteHwnd_{nullptr};
    std::atomic<bool> imeSanitized_{false};
    std::atomic<HKL> savedHkl_{nullptr};
    std::atomic<bool> winKeyDown_{false};
    std::atomic<ULONGLONG> lastRightCtrlUpTick_{0};
    std::atomic<bool> otherKeySinceRightCtrl_{false};

    std::atomic<bool> mockActive_{false};
    std::atomic<HWND> mockHwnd_{nullptr};
    std::atomic<bool> mockIsRemote_{false};
    std::string mockProcessName_;
};

} // namespace coop::file_dialog::detail
