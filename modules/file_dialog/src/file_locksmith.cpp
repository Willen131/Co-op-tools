// Purpose: Zero-resident dual-engine File Locksmith scanner and M-08 protected unlocker
// Entry: FileLocksmithEngine
// Layer: L4 file_dialog (private)
// Thread: Caller / bounded thread pool queries (no resident polling)
// Ownership: RAII UniqueHandle, UniqueModule, RmSessionGuard; zero bare CloseHandle
// License: GPL-3.0
#include "file_locksmith.h"
#include "bounded_probe.h"
#include "dialog_policy.h"
#include <coop/foundation.h>
#include <restartmanager.h>
#include <tlhelp32.h>
#include <winternl.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace coop::file_dialog::detail {

bool hasNoProcessProtection(HANDLE process, decltype(&::GetProcessInformation) query) noexcept {
    PROCESS_PROTECTION_LEVEL_INFORMATION protection{};
    return query && query(process, ProcessProtectionLevelInfo, &protection, sizeof(protection)) &&
           protection.ProtectionLevel == PROTECTION_LEVEL_NONE;
}

namespace {
using foundation::UniqueHandle;

struct ModuleDeleter {
    void operator()(HMODULE m) const noexcept { if (m) FreeLibrary(m); }
};
using UniqueModule = std::unique_ptr<std::remove_pointer_t<HMODULE>, ModuleDeleter>;

struct RegKeyDeleter {
    void operator()(HKEY k) const noexcept { if (k) RegCloseKey(k); }
};
using UniqueRegKey = std::unique_ptr<std::remove_pointer_t<HKEY>, RegKeyDeleter>;

constexpr ULONG kSystemExtendedHandleInformation = 64;
constexpr ULONG kObjectNameInformationClass = 1;
constexpr NTSTATUS kStatusInfoLengthMismatch = static_cast<NTSTATUS>(0xC0000004L);

struct SystemHandleTableEntryInfoEx {
    PVOID Object;
    ULONG_PTR UniqueProcessId;
    ULONG_PTR HandleValue;
    ULONG GrantedAccess;
    USHORT CreatorBackTraceIndex;
    USHORT ObjectTypeIndex;
    ULONG HandleAttributes;
    ULONG Reserved;
};

struct SystemHandleInformationEx {
    ULONG_PTR NumberOfHandles;
    ULONG_PTR Reserved;
    SystemHandleTableEntryInfoEx Handles[1];
};

struct ObjectNameInformation {
    UNICODE_STRING Name;
};

using NtQuerySystemInformationFn = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
using NtQueryObjectFn = NTSTATUS(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
using RmStartSessionFn = DWORD(WINAPI*)(DWORD*, DWORD, WCHAR[]);
using RmRegisterResourcesFn = DWORD(WINAPI*)(DWORD, UINT, LPCWSTR[], UINT, RM_UNIQUE_PROCESS[], UINT, LPCWSTR[]);
using RmGetListFn = DWORD(WINAPI*)(DWORD, UINT*, UINT*, RM_PROCESS_INFO[], LPDWORD);
using RmEndSessionFn = DWORD(WINAPI*)(DWORD);

uint64_t ftToTicks(const FILETIME& ft) noexcept {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

std::wstring_view basenameView(std::wstring_view path) noexcept {
    const size_t sep = path.find_last_of(L"\\/");
    return sep == std::wstring_view::npos ? path : path.substr(sep + 1);
}

std::wstring_view stripExeStem(std::wstring_view exeOrPath) noexcept {
    auto name = basenameView(exeOrPath);
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.remove_suffix(1);
    if (name.size() >= 4 && CompareStringOrdinal(name.data() + name.size() - 4, 4, L".exe", 4, TRUE) == CSTR_EQUAL) {
        name.remove_suffix(4);
    }
    return name;
}

std::wstring queryImagePathFromHandle(HANDLE hProc) {
    if (!hProc) return {};
    std::wstring buf(1024, L'\0');
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD len = static_cast<DWORD>(buf.size());
        if (QueryFullProcessImageNameW(hProc, 0, buf.data(), &len)) {
            buf.resize(len);
            return buf;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
        buf.resize(buf.size() * 4);
    }
    return {};
}

// Older systems can lack this export. Borrow the resident module without loading a DLL.
auto resolveProcessInformation() noexcept -> decltype(&::GetProcessInformation) {
    const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    return kernel ? reinterpret_cast<decltype(&::GetProcessInformation)>(
        GetProcAddress(kernel, "GetProcessInformation")) : nullptr;
}

// A missing OS protection level or token is a denial, including under elevation.
bool ordinaryOwner(HANDLE proc) noexcept {
    static const auto query = resolveProcessInformation();
    BOOL critical = TRUE;
    DWORD session{}, ownSession{};
    if (!IsProcessCritical(proc, &critical) || critical ||
        !hasNoProcessProtection(proc, query) ||
        !ProcessIdToSessionId(GetProcessId(proc), &session) || !session ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &ownSession) || session != ownSession) return false;
    auto tokenUser = [](HANDLE process, TOKEN_USER*& user, BYTE* buffer, DWORD size) {
        HANDLE raw{};
        if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return false;
        UniqueHandle token(raw);
        DWORD written{};
        if (!GetTokenInformation(token.get(), TokenUser, buffer, size, &written)) return false;
        user = reinterpret_cast<TOKEN_USER*>(buffer);
        return true;
    };
    alignas(TOKEN_USER) BYTE own[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{}, other[sizeof(own)]{};
    TOKEN_USER *me{}, *owner{};
    if (!tokenUser(GetCurrentProcess(), me, own, sizeof(own)) ||
        !tokenUser(proc, owner, other, sizeof(other)) ||
        !EqualSid(me->User.Sid, owner->User.Sid)) return false;

    return true;
}
} // namespace

bool ProcessIdentity::matches(const ProcessIdentity& other) const noexcept {
    if (!isValid() || !other.isValid()) return false;
    return pid == other.pid && creationTicks == other.creationTicks &&
           CompareStringOrdinal(imagePath.c_str(), static_cast<int>(imagePath.size()),
                                other.imagePath.c_str(), static_cast<int>(other.imagePath.size()), TRUE) == CSTR_EQUAL;
}

LockProcessRisk FileLocksmithEngine::classifyProcessRisk(DWORD pid, std::wstring_view exeOrPath) noexcept {
    if (pid <= 4) return LockProcessRisk::CriticalSystem;
    const auto stem = stripExeStem(exeOrPath);
    if (stem.empty()) return LockProcessRisk::CriticalSystem;
    if (CompareStringOrdinal(stem.data(), static_cast<int>(stem.size()), L"explorer", -1, TRUE) == CSTR_EQUAL) {
        return LockProcessRisk::Explorer;
    }
    // Exact M-08 critical process kill-ban whitelist + OS kernel entries
    static constexpr std::wstring_view kCritical[] = {
        L"csrss", L"smss", L"wininit", L"winlogon", L"services", L"lsass", L"svchost",
        L"dwm", L"system", L"registry", L"lsaiso", L"fontdrvhost", L"sihost",
        L"CoopTools", L"lsm", L"memory compression", L"ntoskrnl", L"securityhealthservice", L"taskhostw", L"msmpeng",
        L"startmenuexperiencehost", L"shellexperiencehost"
    };
    for (auto critical : kCritical) {
        if (CompareStringOrdinal(stem.data(), static_cast<int>(stem.size()), critical.data(), -1, TRUE) == CSTR_EQUAL) {
            return LockProcessRisk::CriticalSystem;
        }
    }
    return LockProcessRisk::Normal;
}

bool FileLocksmithEngine::isProtectedProcess(DWORD pid, std::wstring_view exeOrPath) noexcept {
    if (pid <= 4 || pid == GetCurrentProcessId() || exeOrPath.empty()) return true;
    return classifyProcessRisk(pid, exeOrPath) != LockProcessRisk::Normal;
}

std::optional<ProcessIdentity> FileLocksmithEngine::queryProcessIdentity(DWORD pid) noexcept {
    if (pid <= 4) return std::nullopt;
    UniqueHandle proc(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    if (!proc || WaitForSingleObject(proc.get(), 0) != WAIT_TIMEOUT) return std::nullopt;
    FILETIME born{}, ex{}, kr{}, us{};
    if (!GetProcessTimes(proc.get(), &born, &ex, &kr, &us)) return std::nullopt;
    ProcessIdentity id;
    id.pid = pid;
    id.creationTicks = ftToTicks(born);
    id.imagePath = queryImagePathFromHandle(proc.get());
    if (!id.isValid()) return std::nullopt;
    return id;
}

bool FileLocksmithEngine::isCurrentProcessElevated() noexcept {
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) return false;
    UniqueHandle token(rawToken);
    TOKEN_ELEVATION elev{};
    DWORD ret = 0;
    if (!GetTokenInformation(token.get(), TokenElevation, &elev, sizeof(elev), &ret)) return false;
    return elev.TokenIsElevated != 0;
}

std::wstring FileLocksmithEngine::normalizeDosPathLower(std::wstring path) {
    if (path.rfind(L"\\\\?\\UNC\\", 0) == 0) path = L"\\\\" + path.substr(8);
    else if (path.rfind(L"\\\\?\\", 0) == 0) path = path.substr(4);
    for (wchar_t& ch : path) if (ch == L'/') ch = L'\\';
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    return toLowerInvariantW(path);
}

bool FileLocksmithEngine::ntPathMatchesTarget(std::wstring_view candidateLower,
                                              std::wstring_view targetNtLower,
                                              bool isDirectory) noexcept {
    if (candidateLower.empty() || targetNtLower.empty()) return false;
    if (candidateLower == targetNtLower) return true;
    return isDirectory && candidateLower.size() > targetNtLower.size() &&
           candidateLower.compare(0, targetNtLower.size(), targetNtLower) == 0 &&
           candidateLower[targetNtLower.size()] == L'\\';
}

namespace {
std::wstring toNtDevicePathLower(const std::wstring& dosPath) {
    UniqueHandle h(CreateFileW(dosPath.c_str(), 0,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (h) {
        std::wstring buf(1024, L'\0');
        const DWORD len = GetFinalPathNameByHandleW(h.get(), buf.data(), static_cast<DWORD>(buf.size()), VOLUME_NAME_NT);
        if (len > 0 && len < buf.size()) {
            buf.resize(len);
            while (buf.size() > 1 && buf.back() == L'\\') buf.pop_back();
            return toLowerInvariantW(buf);
        }
    }
    const std::wstring norm = FileLocksmithEngine::normalizeDosPathLower(dosPath);
    if (norm.size() >= 2 && norm[1] == L':') {
        wchar_t drive[3] = {static_cast<wchar_t>(towupper(norm[0])), L':', L'\0'};
        wchar_t devBuf[MAX_PATH * 2]{};
        if (QueryDosDeviceW(drive, devBuf, static_cast<DWORD>(std::size(devBuf))) > 0) {
            std::wstring nt = toLowerInvariantW(devBuf) + norm.substr(2);
            while (nt.size() > 1 && nt.back() == L'\\') nt.pop_back();
            return nt;
        }
    }
    return {};
}

void mergeProcessLock(std::unordered_map<DWORD, FileLockProcessInfo>& map,
                      DWORD pid,
                      const std::wstring& displayHint,
                      const std::wstring& lockedPath,
                      uintptr_t handleValue,
                      bool fromRm,
                      bool fromHandle) {
    if (pid == 0 || pid == GetCurrentProcessId()) return;
    auto& e = map[pid];
    if (e.pid == 0) {
        e.pid = pid;
        if (auto id = FileLocksmithEngine::queryProcessIdentity(pid)) {
            e.creationTicks = id->creationTicks;
            e.exePath = std::move(id->imagePath);
            e.exeName = std::wstring(basenameView(e.exePath));
        }
        e.displayName = !displayHint.empty() ? displayHint : e.exeName;
        if (e.displayName.empty()) e.displayName = L"PID " + std::to_wstring(pid);
        e.risk = FileLocksmithEngine::classifyProcessRisk(pid, e.exePath.empty() ? e.exeName : e.exePath);
    } else if (!displayHint.empty() && (e.displayName.empty() || e.displayName == e.exeName)) {
        e.displayName = displayHint;
    }
    if (fromRm) e.viaRestartManager = true;
    if (fromHandle) e.viaHandleScan = true;
    if (!fromRm && !fromHandle) e.viaModule = true;
    if (handleValue) e.handleValues.insert(handleValue);
    if (!lockedPath.empty() && e.lockedPaths.size() < 16 &&
        std::find(e.lockedPaths.begin(), e.lockedPaths.end(), lockedPath) == e.lockedPaths.end()) {
        e.lockedPaths.push_back(lockedPath);
    }
}
} // namespace

namespace {
bool scanViaRestartManager(const std::stop_token& stop, const std::wstring& targetPath, DWORD onlyPid,
                           std::unordered_map<DWORD, FileLockProcessInfo>& outMap) {
    UniqueModule mod(LoadLibraryExW(L"rstrtmgr.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (!mod) return false;
    auto* pStart = reinterpret_cast<RmStartSessionFn>(GetProcAddress(mod.get(), "RmStartSession"));
    auto* pReg = reinterpret_cast<RmRegisterResourcesFn>(GetProcAddress(mod.get(), "RmRegisterResources"));
    auto* pList = reinterpret_cast<RmGetListFn>(GetProcAddress(mod.get(), "RmGetList"));
    auto* pEnd = reinterpret_cast<RmEndSessionFn>(GetProcAddress(mod.get(), "RmEndSession"));
    if (!pStart || !pReg || !pList || !pEnd) return false;
    DWORD session = 0;
    WCHAR key[CCH_RM_SESSION_KEY + 1]{};
    if (pStart(&session, 0, key) != ERROR_SUCCESS) return false;
    struct RmGuard {
        RmEndSessionFn fn;
        DWORD s;
        ~RmGuard() { fn(s); }
    } guard{pEnd, session};
    LPCWSTR files[1] = {targetPath.c_str()};
    if (pReg(session, 1, files, 0, nullptr, 0, nullptr) != ERROR_SUCCESS) return false;
    UINT needed = 0, count = 0;
    DWORD reason = 0;
    if (stop.stop_requested()) return false;
    const DWORD first = pList(session, &needed, &count, nullptr, &reason);
    if (first == ERROR_SUCCESS && !needed) return true;
    if (first != ERROR_MORE_DATA || !needed || stop.stop_requested()) return false;
    std::vector<RM_PROCESS_INFO> infos(needed + 4);
    count = static_cast<UINT>(infos.size());
    if (pList(session, &needed, &count, infos.data(), &reason) != ERROR_SUCCESS) return false;
    for (UINT i = 0; i < count; ++i) {
        if (stop.stop_requested()) return false;
        if (onlyPid && infos[i].Process.dwProcessId != onlyPid) continue;
        std::wstring app = infos[i].strAppName;
        if (app.empty() && infos[i].strServiceShortName[0] != L'\0') app = infos[i].strServiceShortName;
        const auto live = FileLocksmithEngine::queryProcessIdentity(infos[i].Process.dwProcessId);
        const DWORD pid = infos[i].Process.dwProcessId;
        if (pid == 0 || pid == GetCurrentProcessId()) continue;
        if (live && live->creationTicks != ftToTicks(infos[i].Process.ProcessStartTime)) continue;
        mergeProcessLock(outMap, pid, app, targetPath, 0, true, false);
        auto& row = outMap.at(pid);
        row.protectedOwner = !live || row.creationTicks != live->creationTicks ||
            infos[i].ApplicationType == RmCritical || infos[i].ApplicationType == RmService ||
            infos[i].ApplicationType == RmExplorer;
    }
    return true;
}

struct ScanLimit {
    std::stop_token stop;
    ULONGLONG deadline;
    bool& incomplete;
    bool reached() const noexcept {
        if (stop.stop_requested() || GetTickCount64() >= deadline) {
            incomplete = true;
            return true;
        }
        return false;
    }
};

void scanLoadedModules(const ScanLimit& limit, const std::wstring& targetDosLower, DWORD onlyPid,
                       bool isDirectory,
                       std::unordered_map<DWORD, FileLockProcessInfo>& outMap) {
    UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap) { limit.incomplete = true; return; }
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    const DWORD selfPid = GetCurrentProcessId();
    if (!Process32FirstW(snap.get(), &pe)) { limit.incomplete = true; return; }
    do {
        if (limit.reached()) return;
        const DWORD pid = pe.th32ProcessID;
        if (pid <= 4 || pid == selfPid || (onlyPid && pid != onlyPid)) continue;
        UniqueHandle modSnap(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
        if (!modSnap) continue;
        MODULEENTRY32W me{};
        me.dwSize = sizeof(me);
        if (Module32FirstW(modSnap.get(), &me)) {
            do {
                if (limit.reached()) return;
                const std::wstring modLow = FileLocksmithEngine::normalizeDosPathLower(me.szExePath);
                if (modLow == targetDosLower ||
                    (isDirectory && modLow.size() > targetDosLower.size() &&
                     modLow.compare(0, targetDosLower.size(), targetDosLower) == 0 &&
                     modLow[targetDosLower.size()] == L'\\')) {
                    mergeProcessLock(outMap, pid, pe.szExeFile, me.szExePath, 0, false, false);
                    break;
                }
            } while (Module32NextW(modSnap.get(), &me));
        }
    } while (Process32NextW(snap.get(), &pe));
}

struct StuckHandleKey {
    DWORD pid{};
    uint64_t created{};
    ULONG_PTR handle{};
    bool operator==(const StuckHandleKey&) const noexcept = default;
};

struct StuckHandleCache {
    static constexpr ULONGLONG kTtlMs = 60000;
    static constexpr size_t kMaxEntries = 256;
    std::mutex mutex;
    std::vector<std::pair<StuckHandleKey, ULONGLONG>> entries;

    bool contains(const StuckHandleKey& key, ULONGLONG now) {
        std::lock_guard lock(mutex);
        entries.erase(std::remove_if(entries.begin(), entries.end(),
            [now](const auto& item) { return now - item.second >= kTtlMs; }), entries.end());
        for (const auto& item : entries) {
            if (item.first == key) return true;
        }
        return false;
    }

    void add(const StuckHandleKey& key, ULONGLONG now) {
        std::lock_guard lock(mutex);
        entries.erase(std::remove_if(entries.begin(), entries.end(),
            [now, &key](const auto& item) {
                return now - item.second >= kTtlMs || item.first == key;
            }), entries.end());
        if (entries.size() >= kMaxEntries) entries.erase(entries.begin());
        entries.emplace_back(key, now);
    }
};

StuckHandleCache& stuckHandles() {
    static StuckHandleCache cache;
    return cache;
}

ProbeResult<std::wstring> probeName(UniqueHandle dup, NtQueryObjectFn query, DWORD timeoutMs) {
    return boundedProbeEx<8>([target = std::move(dup), query]() -> std::wstring {
        if (GetFileType(target.get()) != FILE_TYPE_DISK) return {};
        alignas(ObjectNameInformation) BYTE buf[8192]{};
        ULONG ret{};
        if (query(target.get(), kObjectNameInformationClass, buf, sizeof(buf), &ret) < 0) return {};
        const auto& name = reinterpret_cast<const ObjectNameInformation*>(buf)->Name;
        if (!name.Buffer || !name.Length) return {};
        return std::wstring(name.Buffer, name.Length / sizeof(wchar_t));
    }, timeoutMs);
}
} // namespace

namespace {
bool scanViaSystemHandles(const std::wstring& targetPath, DWORD onlyPid,
                          const std::wstring& targetNtLower,
                          bool isDirectory,
                          const ScanLimit& limit,
                          std::unordered_map<DWORD, FileLockProcessInfo>& outMap,
                          uint32_t& outInaccessible) {
    if (targetNtLower.empty()) return false;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return false;
    auto* pQuerySys = reinterpret_cast<NtQuerySystemInformationFn>(GetProcAddress(ntdll, "NtQuerySystemInformation"));
    auto* pQueryObj = reinterpret_cast<NtQueryObjectFn>(GetProcAddress(ntdll, "NtQueryObject"));
    if (!pQuerySys || !pQueryObj) return false;
    UniqueHandle sentinel(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!sentinel) return false;
    ULONG bufSize = 4u * 1024u * 1024u;
    std::vector<BYTE> buffer;
    NTSTATUS status = kStatusInfoLengthMismatch;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (limit.reached()) return false;
        buffer.resize(bufSize);
        ULONG needed = 0;
        status = pQuerySys(kSystemExtendedHandleInformation, buffer.data(), bufSize, &needed);
        if (status == kStatusInfoLengthMismatch) {
            bufSize = (std::max)(needed + 512u * 1024u, bufSize * 2u);
            if (bufSize > 128u * 1024u * 1024u) return false;
            continue;
        }
        break;
    }
    if (status < 0) return false;
    const auto* info = reinterpret_cast<const SystemHandleInformationEx*>(buffer.data());
    const DWORD selfPid = GetCurrentProcessId();
    const auto sentinelVal = reinterpret_cast<ULONG_PTR>(sentinel.get());
    USHORT fileTypeIdx = 0;
    bool foundIdx = false;
    for (ULONG_PTR i = 0; i < info->NumberOfHandles; ++i) {
        if ((i & 4095) == 0 && limit.reached()) return false;
        const auto& e = info->Handles[i];
        if (e.UniqueProcessId == selfPid && e.HandleValue == sentinelVal) {
            fileTypeIdx = e.ObjectTypeIndex;
            foundIdx = true;
            break;
        }
    }
    if (!foundIdx) return false;
    std::unordered_map<DWORD, std::vector<ULONG_PTR>> byPid;
    for (ULONG_PTR i = 0; i < info->NumberOfHandles; ++i) {
        if ((i & 4095) == 0 && limit.reached()) return false;
        const auto& e = info->Handles[i];
        if (e.ObjectTypeIndex != fileTypeIdx) continue;
        const DWORD pid = static_cast<DWORD>(e.UniqueProcessId);
        if (pid <= 4 || pid == selfPid || (onlyPid && pid != onlyPid)) continue;
        // Generic file read/write masks also occur on pipes. The bounded disk
        // probe below filters non-files without losing read-only file owners.
        if (e.GrantedAccess == 0x00100000u) continue;
        byPid[pid].push_back(e.HandleValue);
    }
    for (const auto& [pid, handles] : byPid) {
        if (limit.reached()) return false;
        UniqueHandle hProc(OpenProcess(PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        if (!hProc) { if (GetLastError() == ERROR_ACCESS_DENIED) ++outInaccessible; continue; }
        FILETIME born{}, ex{}, kr{}, us{};
        const uint64_t created = GetProcessTimes(hProc.get(), &born, &ex, &kr, &us) ? ftToTicks(born) : 0;
        for (ULONG_PTR hv : handles) {
            if (limit.reached()) return false;
            const StuckHandleKey key{pid, created, hv};
            if (stuckHandles().contains(key, GetTickCount64())) {
                limit.incomplete = true;
                continue;
            }
            HANDLE rawDup = nullptr;
            if (!DuplicateHandle(hProc.get(), reinterpret_cast<HANDLE>(hv),
                                 GetCurrentProcess(), &rawDup, 0, FALSE, DUPLICATE_SAME_ACCESS)) continue;
            const auto probed = probeName(UniqueHandle(rawDup), pQueryObj, 35);
            if (probed.status == ProbeStatus::Saturated) {
                limit.incomplete = true;
                return false;
            }
            if (probed.status == ProbeStatus::TimedOut) {
                limit.incomplete = true;
                stuckHandles().add(key, GetTickCount64());
                continue;
            }
            if (!probed.value || probed.value->empty()) continue;
            std::wstring ntLow = toLowerInvariantW(*probed.value);
            while (ntLow.size() > 1 && ntLow.back() == L'\\') ntLow.pop_back();
            if (FileLocksmithEngine::ntPathMatchesTarget(ntLow, targetNtLower, isDirectory)) {
                mergeProcessLock(outMap, pid, L"", targetPath, static_cast<uintptr_t>(hv), false, true);
            }
        }
    }
    return true;
}
} // namespace

FileLockScanResult FileLocksmithEngine::scanTargetLocks(std::wstring_view targetPath, uint32_t totalBudgetMs, DWORD onlyPid,
                                                        std::stop_token stop) {
    const auto started = std::chrono::steady_clock::now();
    FileLockScanResult result;
    const ScanLimit limit{stop, GetTickCount64() + totalBudgetMs, result.incomplete};
    result.targetPath.assign(targetPath);
    result.currentProcessElevated = isCurrentProcessElevated();
    if (result.targetPath.empty() || limit.reached()) return result;
    const DWORD attrs = GetFileAttributesW(result.targetPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        result.error = GetLastError();
        return result;
    }
    result.ok = true;
    result.isDirectory = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::unordered_map<DWORD, FileLockProcessInfo> procMap;
    if (!result.isDirectory && !limit.reached() &&
        !scanViaRestartManager(stop, result.targetPath, onlyPid, procMap)) result.incomplete = true;
    if (!limit.reached()) scanLoadedModules(limit, normalizeDosPathLower(result.targetPath), onlyPid, result.isDirectory, procMap);
    if (!limit.reached() && !scanViaSystemHandles(result.targetPath, onlyPid, toNtDevicePathLower(result.targetPath),
        result.isDirectory, limit, procMap, result.inaccessibleProcessCount)) result.incomplete = true;
    if (stop.stop_requested()) { result.ok = false; return result; }
    result.processes.reserve(procMap.size());
    for (auto& [pid, info] : procMap) {
        if (stop.stop_requested()) { result.ok = false; return result; }
        UniqueHandle owner(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        info.protectedOwner = info.protectedOwner || !owner || !ordinaryOwner(owner.get());
        result.processes.push_back(std::move(info));
    }
    std::sort(result.processes.begin(), result.processes.end(),
              [](const FileLockProcessInfo& a, const FileLockProcessInfo& b) {
                  if (a.risk != b.risk) return static_cast<int>(a.risk) < static_cast<int>(b.risk);
                  return _wcsicmp(a.displayName.c_str(), b.displayName.c_str()) < 0;
              });
    result.elapsedMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count());
    return result;
}

bool FileLocksmithEngine::isLocalConsole() noexcept {
    DWORD session{};
    USEROBJECTFLAGS flags{};
    BOOL inputDesktop{};
    return !GetSystemMetrics(SM_REMOTESESSION) && !GetSystemMetrics(SM_REMOTECONTROL) &&
           ProcessIdToSessionId(GetCurrentProcessId(), &session) && session != 0 &&
           session == WTSGetActiveConsoleSessionId() &&
           GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &flags, sizeof(flags), nullptr) &&
           (flags.dwFlags & WSF_VISIBLE) && GetForegroundWindow() &&
           GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_IO,
               &inputDesktop, sizeof(inputDesktop), nullptr) && inputDesktop;
}

namespace {
DWORD probeAccess(const std::wstring& path) {
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
    return file ? ERROR_SUCCESS : GetLastError();
}

bool confirmedLock(const std::wstring& path, const ProcessIdentity& expected) {
    const auto scan = FileLocksmithEngine::scanTargetLocks(path, 1200, expected.pid);
    if (!scan.ok || scan.isDirectory || scan.processes.size() != 1) return false;
    const auto& row = scan.processes.front();
    return !row.protectedOwner && row.risk == LockProcessRisk::Normal && !row.lockedPaths.empty() &&
        (row.viaHandleScan || row.viaRestartManager) &&
        expected.matches({row.pid, row.creationTicks, row.exePath});
}
}

UnlockResult FileLocksmithEngine::unlockFile(const UnlockRequest& req) {
    if (!req.explicitUserConfirmed || !req.allowTerminate) return {false, "confirmation_required"};
    const auto& owner = req.expectedIdentity;
    if (!owner.isValid()) return {false, "invalid_identity"};
    const auto& path = req.targetPath;
    if (!isLocalConsole() || !std::filesystem::path(path).is_absolute()) return {false, "access_denied"};
    const auto access = probeAccess(path);
    if (access == ERROR_SUCCESS) return {true, "already_available"};
    if (access != ERROR_SHARING_VIOLATION) return {false, "not_sharing_violation"};
    const auto scan = scanTargetLocks(path, 2500, owner.pid);
    if (!scan.ok || scan.isDirectory) return {false, "scan_failed"};
    for (const auto& row : scan.processes) {
        const ProcessIdentity id{row.pid, row.creationTicks, row.exePath};
        if (row.protectedOwner || row.risk != LockProcessRisk::Normal ||
            !owner.matches(id)) continue;
        const auto result = unlockProcessSafely(req);
        if (req.dryRun) return result;
        if (probeAccess(path) == ERROR_SUCCESS) return {true, "available"};
        if (!result.ok) return result;
    }
    return {false, "still_locked"};
}

UnlockResult FileLocksmithEngine::unlockProcessSafely(const UnlockRequest& req) {
    if (!req.explicitUserConfirmed) {
        return {false, "confirmation_required"};
    }
    const auto& exp = req.expectedIdentity;
    if (!exp.isValid()) {
        return {false, "invalid_identity"};
    }
    if (exp.pid == GetCurrentProcessId()) {
        return {false, "protected_self"};
    }
    const LockProcessRisk risk = classifyProcessRisk(exp.pid, exp.imagePath);
    if (risk == LockProcessRisk::CriticalSystem) {
        return {false, "critical_system_process"};
    }
    if (risk == LockProcessRisk::Explorer) {
        return {false, "explorer_protected"};
    }
    // Validate the pinned process again immediately before requesting a normal close.
    const auto live = queryProcessIdentity(exp.pid);
    if (!live || !live->matches(exp)) {
        return {false, "identity_mismatch"};
    }
    if (isProtectedProcess(live->pid, live->imagePath)) {
        return {false, "critical_system_process"};
    }

    UniqueHandle proc(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, live->pid));
    if (!proc) return {false, "open_failed"};
    FILETIME born{}, ex{}, kr{}, us{};
    if (WaitForSingleObject(proc.get(), 0) != WAIT_TIMEOUT ||
        !GetProcessTimes(proc.get(), &born, &ex, &kr, &us) ||
        !ProcessIdentity{GetProcessId(proc.get()), ftToTicks(born), queryImagePathFromHandle(proc.get())}.matches(exp))
        return {false, "identity_mismatch"};
    if (!ordinaryOwner(proc.get())) return {false, "protected_owner"};
    if (req.dryRun) return {true, "dry_run_ok"};
    if (!isLocalConsole()) return {false, "access_denied"};

    const auto locked = [&] {
        return !req.targetPath.empty() && confirmedLock(req.targetPath, exp) &&
               probeAccess(req.targetPath) == ERROR_SHARING_VIOLATION && isLocalConsole();
    };
    if (req.allowTerminate && !locked()) return {false, "unverified_lock"};
    // A regular close request never grants permission to terminate.
    struct CloseCtx { DWORD pid; HANDLE process; bool sent; } ctx{live->pid, proc.get(), false};
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto& c = *reinterpret_cast<CloseCtx*>(lp);
        DWORD pid{};
        if (IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER) &&
            GetWindowThreadProcessId(hwnd, &pid) && pid == c.pid &&
            WaitForSingleObject(c.process, 0) == WAIT_TIMEOUT && PostMessageW(hwnd, WM_CLOSE, 0, 0))
            c.sent = true;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.sent && WaitForSingleObject(proc.get(), 300) == WAIT_OBJECT_0) return {true, "closed"};
    if (!req.allowTerminate)
        return ctx.sent ? UnlockResult{true, "close_requested"} : UnlockResult{false, "no_visible_window"};
    if (probeAccess(req.targetPath) == ERROR_SUCCESS) return {true, "released"};
    if (!locked()) return {false, "unverified_lock"};
    UniqueHandle terminate(OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION |
                                       SYNCHRONIZE, FALSE, exp.pid));
    if (!terminate || !GetProcessTimes(terminate.get(), &born, &ex, &kr, &us) ||
        !ProcessIdentity{GetProcessId(terminate.get()), ftToTicks(born),
                         queryImagePathFromHandle(terminate.get())}.matches(exp) ||
        !ordinaryOwner(terminate.get()) || WaitForSingleObject(proc.get(), 0) != WAIT_TIMEOUT ||
        !TerminateProcess(terminate.get(), ERROR_PROCESS_ABORTED) ||
        WaitForSingleObject(terminate.get(), 2000) != WAIT_OBJECT_0) return {false, "terminate_failed"};
    return {true, "terminated"};
}

bool FileLocksmithEngine::isExplorerContextMenuRegistered(bool* outShiftOnly) noexcept {
    if (outShiftOnly) *outShiftOnly = false;
    static constexpr const wchar_t* kFileKey = L"Software\\Classes\\*\\shell\\CoopTools.FileLocksmith";
    HKEY raw = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kFileKey, 0, KEY_READ, &raw) != ERROR_SUCCESS) {
        return false;
    }
    UniqueRegKey key(raw);
    if (outShiftOnly) {
        DWORD type = 0, size = 0;
        if (RegQueryValueExW(key.get(), L"Extended", nullptr, &type, nullptr, &size) == ERROR_SUCCESS) {
            *outShiftOnly = true;
        }
    }
    return true;
}

} // namespace coop::file_dialog::detail
