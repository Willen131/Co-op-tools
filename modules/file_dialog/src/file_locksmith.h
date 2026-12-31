// Purpose: Zero-resident dual-engine file lock scanner and verified safe unlocker
// Entry: FileLocksmithEngine
// Layer: L4 file_dialog (private)
// Thread: Worker / UI on demand; no background timers or resident hooks
// Ownership: RAII handles; strict M-08 critical process kill-ban whitelist
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <cstdint>
#include <optional>
#include <string>
#include <stop_token>
#include <string_view>
#include <vector>
#include <unordered_set>

namespace coop::file_dialog::detail {

[[nodiscard]] bool hasNoProcessProtection(HANDLE process, decltype(&::GetProcessInformation) query) noexcept;

enum class LockProcessRisk : uint8_t {
    Normal = 0,
    Explorer = 1,
    CriticalSystem = 2,
};

struct ProcessIdentity {
    DWORD pid{0};
    uint64_t creationTicks{0};
    std::wstring imagePath;

    [[nodiscard]] bool isValid() const noexcept {
        return pid > 4 && creationTicks != 0 && !imagePath.empty();
    }
    [[nodiscard]] bool matches(const ProcessIdentity& other) const noexcept;
};

struct FileLockProcessInfo {
    DWORD pid{0};
    uint64_t creationTicks{0};
    std::wstring exeName;
    std::wstring exePath;
    std::wstring displayName;
    std::vector<std::wstring> lockedPaths;
    std::unordered_set<uintptr_t> handleValues;
    LockProcessRisk risk{LockProcessRisk::Normal};
    bool viaRestartManager{false};
    bool viaHandleScan{false};
    bool viaModule{false};
    bool protectedOwner{false};
};

struct FileLockScanResult {
    bool ok{false};
    bool incomplete{false};
    DWORD error{};
    bool isDirectory{false};
    bool currentProcessElevated{false};
    uint32_t inaccessibleProcessCount{0};
    uint64_t elapsedMs{0};
    std::wstring targetPath;
    std::vector<FileLockProcessInfo> processes;
};

struct UnlockRequest {
    ProcessIdentity expectedIdentity{};
    bool explicitUserConfirmed{false};
    bool dryRun{false};
    bool allowTerminate{false};
    std::wstring targetPath{};
};

struct UnlockResult {
    bool ok{false};
    std::string errorCode;
};

class FileLocksmithEngine {
public:
    static LockProcessRisk classifyProcessRisk(DWORD pid, std::wstring_view exeOrPath) noexcept;
    static bool isProtectedProcess(DWORD pid, std::wstring_view exeOrPath) noexcept;
    static std::optional<ProcessIdentity> queryProcessIdentity(DWORD pid) noexcept;
    static bool isLocalConsole() noexcept;
    static bool isCurrentProcessElevated() noexcept;

    static FileLockScanResult scanTargetLocks(std::wstring_view targetPath,
                                              uint32_t totalBudgetMs = 2500,
                                              DWORD onlyPid = 0,
                                              std::stop_token stop = {});

    // Unlock ONLY proceeds when explicitUserConfirmed == true, identity matches live process,
    // and process is strictly Normal (never CriticalSystem, never Explorer, never self/PID<=4).
    static UnlockResult unlockProcessSafely(const UnlockRequest& req);
    static UnlockResult unlockFile(const UnlockRequest& req);

    // Read-only HKCU context-menu inspection (module never writes registry on its own).
    static bool isExplorerContextMenuRegistered(bool* outShiftOnly = nullptr) noexcept;

    // Normalize NT/DOS paths for comparison.
    static std::wstring normalizeDosPathLower(std::wstring path);
    static bool ntPathMatchesTarget(std::wstring_view candidateLower,
                                    std::wstring_view targetNtLower,
                                    bool isDirectory) noexcept;
};

} // namespace coop::file_dialog::detail
