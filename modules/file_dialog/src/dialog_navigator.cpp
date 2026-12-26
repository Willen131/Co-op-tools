// Purpose: Zero-SendInput dialog inspection and navigation with strict transient-close safety
// Entry: DialogNavigator
// Layer: L4 file_dialog (private)
// Thread: Managed MTA worker + bounded UNC probe worker (no detached threads)
// Ownership: ComPtr for UIA; UniqueHandle for process queries; zero bare Release()
// License: GPL-3.0
#include "dialog_navigator.h"
#include "bounded_probe.h"
#include <coop/foundation.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>

namespace coop::file_dialog::detail {
namespace {
using Microsoft::WRL::ComPtr;
constexpr UINT kCrossProcTimeoutMs = 150;
constexpr UINT kUncProbeTimeoutMs = 200;

struct BstrDeleter {
    void operator()(BSTR b) const noexcept { if (b) SysFreeString(b); }
};
using UniqueBstr = std::unique_ptr<std::remove_pointer_t<BSTR>, BstrDeleter>;

struct CoInitGuard {
    bool active{false};
    explicit CoInitGuard(DWORD m) noexcept { active = SUCCEEDED(CoInitializeEx(nullptr, m)); }
    ~CoInitGuard() { if (active) CoUninitialize(); }
};

void enableCurrentThreadEcoQos() noexcept {
    struct ThreadPowerThrottlingState {
        ULONG Version;
        ULONG ControlMask;
        ULONG StateMask;
    };
    using SetThreadInfoFn = BOOL(WINAPI*)(HANDLE, THREAD_INFORMATION_CLASS, LPVOID, DWORD);
    const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    if (!kernel32) return;
    const auto setThreadInfo = reinterpret_cast<SetThreadInfoFn>(
        GetProcAddress(kernel32, "SetThreadInformation"));
    if (!setThreadInfo) return;
    // THREAD_POWER_THROTTLING_CURRENT_VERSION = 1, THREAD_POWER_THROTTLING_EXECUTION_SPEED = 0x1
    ThreadPowerThrottlingState throttling{1u, 0x1u, 0x1u};
    (void)setThreadInfo(GetCurrentThread(), ThreadPowerThrottling, &throttling, sizeof(throttling));
}

bool sendMsgTimeout(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                    LRESULT& out, UINT timeoutMs = kCrossProcTimeoutMs) noexcept {
    DWORD_PTR raw = 0;
    if (!hwnd || !IsWindow(hwnd) ||
        !SendMessageTimeoutW(hwnd, msg, wp, lp, SMTO_ABORTIFHUNG | SMTO_BLOCK, timeoutMs, &raw)) {
        out = 0;
        return false;
    }
    out = static_cast<LRESULT>(raw);
    return true;
}

std::wstring getTextTimeout(HWND hwnd, size_t maxChars = MAX_PATH * 2) {
    if (!hwnd || !IsWindow(hwnd) || maxChars < 2) return {};
    std::wstring buf(maxChars, L'\0');
    LRESULT copied = 0;
    if (!sendMsgTimeout(hwnd, WM_GETTEXT, static_cast<WPARAM>(maxChars),
                        reinterpret_cast<LPARAM>(buf.data()), copied) || copied <= 0) {
        return {};
    }
    buf.resize((std::min)(static_cast<size_t>(copied), maxChars - 1));
    return buf;
}

bool pathsEqualI(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    auto norm = [](std::wstring p) {
        for (auto& c : p) if (c == L'/') c = L'\\';
        std::wstring n = std::filesystem::path(p).lexically_normal().native();
        while (n.size() > 3 && n.back() == L'\\') n.pop_back();
        return n;
    };
    return _wcsicmp(norm(a).c_str(), norm(b).c_str()) == 0;
}

bool isRemoteUnc(const std::wstring& p) noexcept {
    if (p.size() < 3) return false;
    if ((p[0] == L'\\' || p[0] == L'/') && (p[1] == L'\\' || p[1] == L'/')) {
        if (p[2] == L'.') return false;
        if (p[2] == L'?' && p.size() >= 6 && std::iswalpha(p[4]) && p[5] == L':') return false;
        return true;
    }
    return false;
}

bool isPlausibleUnc(const std::wstring& p) noexcept {
    if (!isRemoteUnc(p)) return false;
    size_t pos = (p.rfind(L"\\\\?\\UNC\\", 0) == 0 || p.rfind(L"\\\\?\\unc\\", 0) == 0) ? 8 : 2;
    const size_t slash = p.find_first_of(L"\\/", pos);
    return slash != std::wstring::npos && slash > pos && slash + 1 < p.size() &&
           p[slash + 1] != L'\\' && p[slash + 1] != L'/';
}

bool isMappedNetworkDrive(const std::wstring& p) noexcept {
    if (p.size() >= 2 && std::iswalpha(p[0]) && p[1] == L':') {
        const wchar_t root[4] = {p[0], L':', L'\\', L'\0'};
        return GetDriveTypeW(root) == DRIVE_REMOTE;
    }
    if ((p.rfind(L"\\\\?\\", 0) == 0 || p.rfind(L"\\\\.\\", 0) == 0) &&
        p.size() >= 6 && std::iswalpha(p[4]) && p[5] == L':') {
        const wchar_t root[4] = {p[4], L':', L'\\', L'\0'};
        return GetDriveTypeW(root) == DRIVE_REMOTE;
    }
    return false;
}

bool isDirectionalMark(wchar_t c) noexcept {
    return c == 0x200E || c == 0x200F || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
}

std::wstring sanitizeShellPathText(std::wstring text) {
    text.erase(std::remove_if(text.begin(), text.end(), isDirectionalMark), text.end());
    while (!text.empty() && std::iswspace(text.back())) text.pop_back();
    for (size_t i = 0; i + 2 < text.size(); ++i) {
        const bool isDrive = std::iswalpha(text[i]) && text[i + 1] == L':' &&
                             (text[i + 2] == L'\\' || text[i + 2] == L'/');
        const bool isUnc = text[i] == L'\\' && text[i + 1] == L'\\' && i + 3 < text.size();
        if (isDrive || isUnc) return text.substr(i);
    }
    return {};
}

bool isEditReadOnly(HWND hwnd) noexcept {
    return !hwnd || !IsWindow(hwnd) || (GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_READONLY) != 0;
}

bool isSearchEdit(HWND dialog, HWND edit) noexcept {
    wchar_t cls[64]{};
    if (!IsChild(dialog, edit) || !IsWindowVisible(edit) || !IsWindowEnabled(edit) ||
        !GetClassNameW(edit, cls, 64) || wcscmp(cls, L"Edit") != 0 ||
        isEditReadOnly(edit) || GetDlgCtrlID(edit) == 1152 || GetDlgCtrlID(edit) == 41477) return false;
    // Require a shell search host. Generic edits can hold the file name or address.
    bool foundHost = false;
    for (HWND p = GetParent(edit); p != dialog; p = GetParent(p)) {
        if (!p || !IsWindowEnabled(p) || !GetClassNameW(p, cls, 64)) return false;
        if (wcscmp(cls, L"SearchEditBoxWrapperClass") == 0 || wcscmp(cls, L"SearchEditBox") == 0 ||
            wcscmp(cls, L"UniversalSearchBand") == 0 || wcscmp(cls, L"Search Box") == 0) foundHost = true;
    }
    return foundHost;
}

std::wstring queryWindowProcessName(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return {};
    HANDLE raw = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!raw) return {};
    foundation::UniqueHandle h(raw);
    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = static_cast<DWORD>(std::size(buf));
    if (!QueryFullProcessImageNameW(h.get(), 0, buf, &len) || len == 0) return {};
    std::wstring_view full(buf, len);
    const size_t sep = full.find_last_of(L"\\/");
    return std::wstring(sep == std::wstring_view::npos ? full : full.substr(sep + 1));
}
} // namespace

DialogControlSnapshot DialogNavigator::inspectDialog(HWND dialogHwnd, bool allowCurrentProcess) {
    DialogControlSnapshot snap{};
    snap.token = captureDialogToken(dialogHwnd);
    if (!validateDialogToken(snap.token)) return snap;
    if (!allowCurrentProcess && snap.token.pid == GetCurrentProcessId()) return snap;

    wchar_t cls[64]{};
    GetClassNameW(dialogHwnd, cls, static_cast<int>(std::size(cls)));
    snap.dialogTitle = getTextTimeout(dialogHwnd, 256);
    snap.processName = queryWindowProcessName(dialogHwnd);
    const auto& procName = snap.processName;
    snap.signals.isCustomExtractPathHost = isCustomExtractPathDialogProcess(procName);
    if (isInstallerProcessName(procName)) snap.isInstallerOrWizard = true;
    if (wcscmp(cls, L"#32770") != 0 && !snap.signals.isCustomExtractPathHost) return snap;

    struct ScanCtx {
        DialogControlSnapshot* s;
        bool sawProgressClass{false};
        bool sawProgressText{false};
        bool sawBackText{false};
    } ctx{&snap};

    EnumChildWindows(dialogHwnd, [](HWND child, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<ScanCtx*>(lp);
        auto& s = *c->s;
        ++s.signals.totalControls;
        wchar_t cName[64]{};
        GetClassNameW(child, cName, static_cast<int>(std::size(cName)));
        const int id = GetDlgCtrlID(child);
        if (wcscmp(cName, L"SHELLDLL_DefView") == 0) {
            s.signals.hasDefView = true;
            if (!s.shellViewHwnd) s.shellViewHwnd = child;
        } else if (wcscmp(cName, L"DUIViewWndClassName") == 0 || wcscmp(cName, L"DirectUIHWND") == 0) {
            s.signals.hasDirectUI = true;
        } else if (wcscmp(cName, L"Address Band Root") == 0 || wcscmp(cName, L"Breadcrumb Parent") == 0) {
            s.signals.hasAddressBand = true;
            if (wcscmp(cName, L"Breadcrumb Parent") == 0 && !s.breadcrumbParentHwnd) s.breadcrumbParentHwnd = child;
        } else if (wcscmp(cName, L"ToolbarWindow32") == 0 && !s.addressToolbarHwnd) {
            if (HWND p = GetParent(child)) {
                wchar_t pc[64]{};
                GetClassNameW(p, pc, static_cast<int>(std::size(pc)));
                if (wcscmp(pc, L"Breadcrumb Parent") == 0) s.addressToolbarHwnd = child;
            }
        } else if (wcscmp(cName, L"SysTreeView32") == 0 || wcscmp(cName, L"NamespaceTreeControl") == 0) {
            s.signals.hasTreeView = true;
        } else if (wcscmp(cName, L"SysTabControl32") == 0) {
            s.signals.hasTabControl = true;
        } else if (wcscmp(cName, L"msctls_progress32") == 0) {
            // Explorer hosts a progress bar in the address band of ordinary file pickers.
            wchar_t parentClass[64]{};
            const HWND parent = GetParent(child);
            if (!parent || !GetClassNameW(parent, parentClass, 64) ||
                wcscmp(parentClass, L"Address Band Root") != 0) {
                c->sawProgressClass = true;
            }
        } else if (wcscmp(cName, L"Edit") == 0) {
            if (id == 41477 && !s.addressEdit41477) s.addressEdit41477 = child;
            if (id == 1152 && !s.fileNameEditHwnd) { s.fileNameEditHwnd = child; s.signals.hasFileNameEdit1152 = true; }
            if (!isEditReadOnly(child)) {
                s.signals.hasEditablePathInput = true;
                if (!s.customPathEditHwnd && id != 41477) s.customPathEditHwnd = child;
            }
        } else if (wcscmp(cName, L"ComboBox") == 0 || wcscmp(cName, L"ComboBoxEx32") == 0) {
            s.signals.hasAnyComboBox = true;
            if (id == 1136 && !s.fileTypeComboHwnd) { s.fileTypeComboHwnd = child; s.signals.hasFileTypeCombo1136 = true; }
            if (id == 1148 && !s.fileNameComboHwnd) { s.fileNameComboHwnd = child; s.signals.hasFileNameCombo1148 = true; }
            if (!s.customPathComboHwnd && id != 1136) s.customPathComboHwnd = child;
        } else if (wcscmp(cName, L"Button") == 0) {
            const std::wstring txt = getTextTimeout(child, 64);
            if (id == IDOK && !s.okButtonHwnd) {
                s.okButtonHwnd = child;
                s.okButtonText = txt;
                s.signals.hasOkButton = true;
            } else if (id == IDCANCEL && !s.cancelButtonHwnd) {
                s.cancelButtonHwnd = child;
                s.signals.hasCancelButton = true;
            } else if (id == 12321) {
                s.signals.hasApplyButton = true;
            } else if (id == 12323 || txt.find(L"上一步") != std::wstring::npos || txt.find(L"Back") != std::wstring::npos) {
                s.backButtonHwnd = child;
                s.signals.hasBackButton = true;
                c->sawBackText = true;
            }
        } else if (wcscmp(cName, L"Static") == 0) {
            const std::wstring st = getTextTimeout(child, 64);
            if (st.find(L"正在复制") != std::wstring::npos || st.find(L"正在移动") != std::wstring::npos ||
                st.find(L"Copying") != std::wstring::npos || st.find(L"Moving") != std::wstring::npos) {
                c->sawProgressText = true;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    snap.signals.hasProgressIndicator = ctx.sawProgressClass || ctx.sawProgressText;
    snap.isProgressOrTransfer = snap.signals.hasProgressIndicator;
    snap.isPropertySheet = snap.signals.hasTabControl && snap.signals.hasApplyButton;
    if (ctx.sawBackText) snap.isInstallerOrWizard = true;
    if (!snap.isInstallerOrWizard) snap.architecture = classifyDialogArchitecture(snap.signals);

    DialogModeSignals ms{};
    ms.architecture = snap.architecture;
    ms.hasDirectUI = snap.signals.hasDirectUI;
    ms.hasDefView = snap.signals.hasDefView;
    ms.hasFileTypeCombo1136 = snap.signals.hasFileTypeCombo1136;
    ms.hasFileNameEdit1152 = snap.signals.hasFileNameEdit1152;
    if (snap.fileNameEditHwnd) {
        ms.fileNameEditHasInitialText = !getTextTimeout(snap.fileNameEditHwnd, 128).empty();
    }
    ms.okButtonText = snap.okButtonText;
    ms.dialogTitle = snap.dialogTitle;
    const auto& sys = getSystemComDlgStrings();
    ms.systemOpenButtonText = sys.openButton;
    ms.systemSaveButtonText = sys.saveButton;
    snap.mode = classifyDialogMode(ms);
    return snap;
}

bool DialogNavigator::isFileDialog(HWND hwnd, bool allowCurrentProcess) {
    return inspectDialog(hwnd, allowCurrentProcess).architecture != DialogArchitecture::Unknown;
}

SearchFocusResult DialogNavigator::focusInlineSearch(const DialogControlSnapshot& snap) noexcept {
    const HWND dlg = snap.token.hwnd;
    if (snap.architecture != DialogArchitecture::ModernIFileDialog || !validateDialogToken(snap.token) ||
        !IsWindowEnabled(dlg)) return SearchFocusResult::Unsupported;

    struct SearchContext { HWND dialog; HWND edit; } ctx{dlg, nullptr};
    EnumChildWindows(dlg, [](HWND child, LPARAM lp) -> BOOL {
        auto& c = *reinterpret_cast<SearchContext*>(lp);
        if (!isSearchEdit(c.dialog, child)) return TRUE;
        if (c.edit) { c.edit = nullptr; return FALSE; } // Ambiguous search target.
        c.edit = child;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    if (!ctx.edit) return SearchFocusResult::Unsupported;

    const DWORD tid = GetWindowThreadProcessId(dlg, nullptr);
    GUITHREADINFO gui{sizeof(GUITHREADINFO)};
    if (!tid || GetWindowThreadProcessId(ctx.edit, nullptr) != tid || !GetGUIThreadInfo(tid, &gui) ||
        gui.hwndActive != dlg || !validateDialogToken(snap.token) || !isSearchEdit(dlg, ctx.edit))
        return SearchFocusResult::Failed;
    LRESULT ignored = 0;
    if (gui.hwndFocus != ctx.edit &&
        !sendMsgTimeout(dlg, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(ctx.edit), TRUE, ignored))
        return SearchFocusResult::Failed;
    return GetGUIThreadInfo(tid, &gui) && gui.hwndActive == dlg && gui.hwndFocus == ctx.edit &&
           validateDialogToken(snap.token) && isSearchEdit(dlg, ctx.edit)
               ? SearchFocusResult::Focused : SearchFocusResult::Failed;
}

bool DialogNavigator::isProgressOrTransferDialog(HWND hwnd) {
    return inspectDialog(hwnd, true).isProgressOrTransfer;
}

bool DialogNavigator::isInstallerOrWizard(HWND dialogHwnd) {
    return inspectDialog(dialogHwnd, true).isInstallerOrWizard;
}

DialogArchitecture DialogNavigator::detectDialogArchitecture(HWND hwnd, bool allowCurrentProcess) {
    return inspectDialog(hwnd, allowCurrentProcess).architecture;
}

DialogMode DialogNavigator::detectDialogMode(HWND hwnd, bool allowCurrentProcess) {
    return inspectDialog(hwnd, allowCurrentProcess).mode;
}

std::string DialogNavigator::getCurrentDialogFolderFast(HWND dialogHwnd, HWND& cachedToolbarHwnd) {
    if (!dialogHwnd || !IsWindow(dialogHwnd)) return {};
    if (cachedToolbarHwnd && IsWindow(cachedToolbarHwnd)) {
        const std::wstring path = sanitizeShellPathText(getTextTimeout(cachedToolbarHwnd, 512));
        if (!path.empty()) return wideToUtf8(path);
    }
    const auto snap = inspectDialog(dialogHwnd, true);
    cachedToolbarHwnd = snap.addressToolbarHwnd;
    if (cachedToolbarHwnd && IsWindow(cachedToolbarHwnd)) {
        const std::wstring path = sanitizeShellPathText(getTextTimeout(cachedToolbarHwnd, 512));
        if (!path.empty()) return wideToUtf8(path);
    }
    if (snap.addressEdit41477 && IsWindow(snap.addressEdit41477)) {
        const std::wstring path = sanitizeShellPathText(getTextTimeout(snap.addressEdit41477, 512));
        if (!path.empty()) return wideToUtf8(path);
    }
    return {};
}

std::string DialogNavigator::getCurrentDialogFolder(HWND dialogHwnd) {
    HWND cached = nullptr;
    return getCurrentDialogFolderFast(dialogHwnd, cached);
}

std::string DialogNavigator::getSelectedPath(HWND dialogHwnd) {
    const auto snap = inspectDialog(dialogHwnd, true);
    if (!snap.token.isValid()) return {};
    if (snap.fileNameEditHwnd && IsWindow(snap.fileNameEditHwnd)) {
        const std::wstring name = getTextTimeout(snap.fileNameEditHwnd, MAX_PATH * 2);
        if (!name.empty()) {
            if (looksLikeLocalOrUncPathText(name)) return wideToUtf8(name);
            const std::string cur = getCurrentDialogFolder(dialogHwnd);
            if (!cur.empty()) {
                return wideToUtf8((std::filesystem::path(utf8ToWide(cur)) / name).lexically_normal().native());
            }
            return wideToUtf8(name);
        }
    }
    return getCurrentDialogFolder(dialogHwnd);
}

DialogNavigator::~DialogNavigator() {
    shutdownAsyncWorker();
}

void DialogNavigator::startAsyncWorker() {
    std::lock_guard lock(asyncMutex_);
    if (asyncRunning_.load(std::memory_order_acquire)) return;
    if (asyncWorker_.joinable()) asyncWorker_.join();
    asyncRunning_.store(true, std::memory_order_release);
    try {
        asyncWorker_ = std::thread([this]() noexcept {
            try { asyncWorkerLoop(); }
            catch (...) { asyncRunning_.store(false, std::memory_order_release); }
        });
    } catch (...) {
        asyncRunning_.store(false, std::memory_order_release);
        throw;
    }
}

void DialogNavigator::cancelPendingNavigation() noexcept {
    navCancelEpoch_.fetch_add(1, std::memory_order_acq_rel);
    std::lock_guard lock(asyncMutex_);
    pendingNavTask_.reset();
    asyncCv_.notify_all();
}

void DialogNavigator::shutdownAsyncWorker() {
    cancelPendingNavigation();
    std::thread worker;
    {
        std::lock_guard lock(asyncMutex_);
        if (asyncRunning_.exchange(false, std::memory_order_acq_rel)) {
            generalQueue_.clear();
        }
        worker = std::move(asyncWorker_);
    }
    asyncCv_.notify_all();
    if (worker.joinable()) worker.join();
}

bool DialogNavigator::waitInterruptibleMs(uint32_t ms, uint64_t expectedNavEpoch) const {
    const uint64_t entryEpoch = expectedNavEpoch != 0
                                    ? expectedNavEpoch
                                    : navCancelEpoch_.load(std::memory_order_acquire);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    std::unique_lock lock(asyncMutex_);
    while (std::chrono::steady_clock::now() < deadline) {
        if (navCancelEpoch_.load(std::memory_order_acquire) != entryEpoch) {
            return false;
        }
        asyncCv_.wait_until(lock, deadline);
    }
    return navCancelEpoch_.load(std::memory_order_acquire) == entryEpoch;
}

void DialogNavigator::asyncWorkerLoop() {
    enableCurrentThreadEcoQos();
    CoInitGuard co(COINIT_MULTITHREADED);
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock lock(asyncMutex_);
            asyncCv_.wait(lock, [&]() {
                return !asyncRunning_.load(std::memory_order_acquire) ||
                       pendingNavTask_.has_value() || !generalQueue_.empty();
            });
            if (!asyncRunning_.load(std::memory_order_acquire)) break;
            if (pendingNavTask_.has_value()) {
                task = std::move(*pendingNavTask_);
                pendingNavTask_.reset();
            } else if (!generalQueue_.empty()) {
                task = std::move(generalQueue_.front());
                generalQueue_.pop_front();
            }
        }
        try { if (task) task(); } catch (...) { /* Keep serving subsequent jobs. */ }
    }
}

bool DialogNavigator::verifyNavigableDirectoryBounded(const std::wstring& candidate) {
    if (candidate.empty() || (isRemoteUnc(candidate) && !isPlausibleUnc(candidate))) return false;
    // Drive letters can also point at disconnected shares (DRIVE_REMOTE).
    const auto query = [path = candidate, read = attributes_] {
        return read(path.c_str());
    };
    // Isolate UNC and mapped network drives from the local fixed-drive probe pool.
    const bool remote = isRemoteUnc(candidate) || isMappedNetworkDrive(candidate);
    const auto probed = remote
        ? boundedProbeEx<4>(query, kUncProbeTimeoutMs)
        : boundedProbeEx<4>([query] { return query(); }, kUncProbeTimeoutMs);
    return probed.status == ProbeStatus::Ok && probed.value &&
           *probed.value != INVALID_FILE_ATTRIBUTES &&
           (*probed.value & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

void DialogNavigator::postAsyncTask(std::function<void()> task) {
    startAsyncWorker();
    {
        std::lock_guard lock(asyncMutex_);
        generalQueue_.push_back(std::move(task));
    }
    asyncCv_.notify_one();
}

void DialogNavigator::navigateToFolderAsync(HWND dialogHwnd,
                                              std::string folderPath,
                                              std::function<void(bool)> onComplete) {
    const uint64_t epoch = navCancelEpoch_.fetch_add(1, std::memory_order_acq_rel) + 1;
    startAsyncWorker();
    {
        std::lock_guard lock(asyncMutex_);
        pendingNavTask_ = [this, dialogHwnd, path = std::move(folderPath), epoch, cb = std::move(onComplete)]() {
            bool ok = false;
            try { ok = navigateToFolderInternal(dialogHwnd, path, epoch); } catch (...) {}
            try { if (cb) cb(ok); } catch (...) { /* Never retry a completion. */ }
        };
    }
    asyncCv_.notify_one();
}

namespace {
HWND findSafeAddressEdit41477(HWND dialogHwnd, const RECT& dialogRect, bool requireVisible) noexcept {
    if (!dialogHwnd || !IsWindow(dialogHwnd)) return nullptr;
    const LONG dw = dialogRect.right - dialogRect.left;
    const LONG dh = dialogRect.bottom - dialogRect.top;
    if (dw <= 0 || dh <= 0) return nullptr;
    struct Ctx {
        HWND dlg; RECT rc; LONG w, h; bool reqVis;
        HWND vis{nullptr}; HWND hid{nullptr};
    } ctx{dialogHwnd, dialogRect, dw, dh, requireVisible};
    EnumChildWindows(dialogHwnd, [](HWND ch, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        const bool isVis = IsWindowVisible(ch) != FALSE;
        if (c->reqVis && !isVis) return TRUE;
        wchar_t cls[32]{};
        if (GetClassNameW(ch, cls, static_cast<int>(std::size(cls))) <= 0 || wcscmp(cls, L"Edit") != 0) return TRUE;
        // On recent Windows builds 41477 identifies the address band, while
        // its editable child shares ID 1001 with the file-name field.
        if (GetDlgCtrlID(ch) != 41477) {
            if (GetDlgCtrlID(ch) != 1001) return TRUE;
            HWND band = GetParent(ch);
            while (band && band != c->dlg && GetDlgCtrlID(band) != 41477) band = GetParent(band);
            if (!band || band == c->dlg || !GetClassNameW(band, cls, 32) ||
                wcscmp(cls, L"Address Band Root") != 0) return TRUE;
        }
        RECT er{};
        if (!GetWindowRect(ch, &er)) return TRUE;
        const LONG w = er.right - er.left, h = er.bottom - er.top;
        const LONG cx = er.left + w / 2;
        if ((GetAncestor(ch, GA_ROOT) == c->dlg || IsChild(c->dlg, ch)) &&
            er.top >= c->rc.top && er.bottom <= c->rc.top + c->h * 45 / 100 &&
            cx <= c->rc.left + c->w * 72 / 100 && w >= 80 && h >= 12) {
            if (isVis) { c->vis = ch; return FALSE; }
            if (!c->hid) c->hid = ch;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.vis ? ctx.vis : (requireVisible ? nullptr : ctx.hid);
}

bool setEditAndReturn(HWND edit, const std::wstring& text) noexcept {
    if (!edit || !IsWindow(edit)) return false;
    LRESULT ignored = 0;
    bool ok = sendMsgTimeout(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text.c_str()), ignored) && ignored;
    if (!ok) {
        ComPtr<IUIAutomation> uia;
        if (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&uia))) && uia) {
            ComPtr<IUIAutomationElement> elem;
            ComPtr<IUIAutomationValuePattern> vp;
            if (SUCCEEDED(uia->ElementFromHandle(edit, &elem)) && elem &&
                SUCCEEDED(elem->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                                    reinterpret_cast<void**>(vp.GetAddressOf()))) && vp) {
                UniqueBstr b(SysAllocString(text.c_str()));
                ok = b && SUCCEEDED(vp->SetValue(b.get()));
            }
        }
    }
    if (!ok) return false;
    const LPARAM kd = 1 | (static_cast<LPARAM>(MapVirtualKeyW(VK_RETURN, MAPVK_VK_TO_VSC)) << 16);
    const LPARAM ku = kd | (1LL << 30) | (1LL << 31);
    if (!sendMsgTimeout(edit, WM_KEYDOWN, VK_RETURN, kd, ignored)) PostMessageW(edit, WM_KEYDOWN, VK_RETURN, kd);
    if (!sendMsgTimeout(edit, WM_KEYUP, VK_RETURN, ku, ignored)) PostMessageW(edit, WM_KEYUP, VK_RETURN, ku);
    return true;
}

int blankClientX(HWND tb) noexcept {
    RECT bar{};
    if (!tb || !GetWindowRect(tb, &bar)) return -1;
    int blankX = -1;
    ComPtr<IUIAutomation> uia;
    if (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&uia))) && uia) {
        ComPtr<IUIAutomationElement> barEl;
        ComPtr<IUIAutomationCondition> trueCond;
        ComPtr<IUIAutomationElementArray> kids;
        if (SUCCEEDED(uia->ElementFromHandle(tb, &barEl)) && barEl &&
            SUCCEEDED(uia->CreateTrueCondition(&trueCond)) && trueCond &&
            SUCCEEDED(barEl->FindAll(TreeScope_Children, trueCond.Get(), &kids)) && kids) {
            int n = 0;
            kids->get_Length(&n);
            LONG maxR = bar.left;
            for (int i = 0; i < (std::min)(n, 64); ++i) {
                ComPtr<IUIAutomationElement> item;
                if (FAILED(kids->GetElement(i, &item)) || !item) continue;
                BOOL off = TRUE;
                if (SUCCEEDED(item->get_CurrentIsOffscreen(&off)) && off) continue;
                RECT ir{};
                if (SUCCEEDED(item->get_CurrentBoundingRectangle(&ir)) && ir.right > maxR) maxR = ir.right;
            }
            blankX = computeBreadcrumbBlankClickX(bar.left, bar.right, maxR, 8);
        }
    }
    return blankX;
}

// Read the committed breadcrumb, never the edit we just filled.
bool committedPath(HWND dialog, HWND toolbar, const std::wstring& target) {
    if (!toolbar || !IsChild(dialog, toolbar)) return false;
    if (pathsEqualI(sanitizeShellPathText(getTextTimeout(toolbar, 32768)), target)) return true;
    ComPtr<IUIAutomation> uia;
    ComPtr<IUIAutomationElement> el;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia))) ||
        FAILED(uia->ElementFromHandle(toolbar, &el)) || !el) return false;
    BSTR name{};
    el->get_CurrentName(&name);
    UniqueBstr label(name);
    if (name && pathsEqualI(sanitizeShellPathText(name), target)) return true;
    ComPtr<IUIAutomationValuePattern> value;
    if (FAILED(el->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&value))) || !value) return false;
    BSTR raw{};
    value->get_CurrentValue(&raw);
    UniqueBstr path(raw);
    return raw && pathsEqualI(sanitizeShellPathText(raw), target);
}
} // namespace

bool DialogNavigator::navigateModernDialog(const DialogControlSnapshot& snap,
                                           const std::wstring& wPath,
                                           uint64_t navEpoch) {
    if (!validateDialogToken(snap.token)) return false;
    RECT dlgRect{};
    if (!GetWindowRect(snap.token.hwnd, &dlgRect)) return false;
    const HWND dialog = snap.token.hwnd;
    HWND tb = snap.addressToolbarHwnd;
    const auto valid = [&] {
        return navCancelEpoch_.load() == navEpoch && validateDialogToken(snap.token) &&
               (snap.token.pid == GetCurrentProcessId() || GetForegroundWindow() == dialog);
    };
    if (committedPath(dialog, tb, wPath)) return true;
    HWND edit = findSafeAddressEdit41477(dialog, dlgRect, true);
    const int blank = edit ? -1 : blankClientX(tb);
    for (int candidate = 0; !edit && candidate < 4; ++candidate) {
        HWND bar = candidate == 3 ? snap.breadcrumbParentHwnd : tb;
        RECT rc{};
        if (!valid()) return false;
        if (!bar || !IsChild(dialog, bar) || !IsWindowVisible(bar) || !GetClientRect(bar, &rc) ||
            rc.right < 24 || rc.bottom < 8) continue;
        const int x = candidate == 0 ? blank : candidate == 2 ? 6 : rc.right - 4;
        if (x < 4 || x >= rc.right || (candidate == 1 && x == blank)) continue;
        const LPARAM point = MAKELPARAM(x, rc.bottom / 2);
        if (!PostMessageW(bar, WM_LBUTTONDOWN, MK_LBUTTON, point)) continue;
        PostMessageW(bar, WM_LBUTTONUP, 0, point);
        for (int i = 0; i < 10 && !edit; ++i) {
            if (!waitInterruptibleMs(10, navEpoch) || !valid()) return false;
            edit = findSafeAddressEdit41477(dialog, dlgRect, true);
        }
    }
    if (!valid()) return false;
    if (edit) {
        if (!IsWindowEnabled(edit) || isEditReadOnly(edit) || !setEditAndReturn(edit, wPath)) return false;
        for (int i = 0; i < 24; ++i) {
            if (!waitInterruptibleMs(20, navEpoch) || !valid()) return false;
            if (!tb || !IsChild(dialog, tb)) tb = inspectDialog(dialog, true).addressToolbarHwnd;
            if (committedPath(dialog, tb, wPath)) return true;
        }
        return false;
    }
    return canUseModernFileNameBoxFallback(snap.architecture, snap.mode, snap.isInstallerOrWizard) &&
           navigateLegacyDialog(snap, wPath, navEpoch, true);
}

bool DialogNavigator::navigateLegacyDialog(const DialogControlSnapshot& snap,
                                           const std::wstring& wPath,
                                           uint64_t navEpoch,
                                           bool requireVerifiedSwitch) {
    if (!validateDialogToken(snap.token)) return false;
    if (snap.isInstallerOrWizard || !snap.okButtonHwnd || !IsWindowEnabled(snap.okButtonHwnd)) return false;
    const HWND dialog = snap.token.hwnd;
    HWND edit = snap.fileNameEditHwnd;
    if (!edit && snap.fileNameComboHwnd) {
        COMBOBOXINFO info{sizeof(info)};
        if (GetComboBoxInfo(snap.fileNameComboHwnd, &info)) edit = info.hwndItem;
    }
    if (!edit && snap.architecture == DialogArchitecture::CustomExtractPathDialog)
        edit = snap.customPathEditHwnd;
    if (!edit || !IsChild(dialog, edit) || !IsWindowEnabled(edit) || isEditReadOnly(edit)) return false;
    LRESULT length{}, copied{}, result{};
    if (!sendMsgTimeout(edit, WM_GETTEXTLENGTH, 0, 0, length) || length < 0 || length > 1048576) return false;
    std::wstring original(static_cast<size_t>(length) + 2, L'\0');
    if (!sendMsgTimeout(edit, WM_GETTEXT, original.size(), reinterpret_cast<LPARAM>(original.data()), copied) ||
        copied < 0 || copied > length) return false;
    original.resize(static_cast<size_t>(copied));
    std::wstring navText = wPath;
    if (navText.back() != L'\\' && navText.back() != L'/') navText.push_back(L'\\');
    const auto active = [&] {
        return validateDialogToken(snap.token) && IsChild(dialog, edit) && navCancelEpoch_.load() == navEpoch &&
               (snap.token.pid == GetCurrentProcessId() || GetForegroundWindow() == dialog);
    };
    if (!active()) return false;
    struct Restore {
        const DialogControlSnapshot& snap;
        HWND edit;
        const std::wstring& original;
        bool pending{true};
        bool run() noexcept {
            if (!pending || !validateDialogToken(snap.token) || !IsChild(snap.token.hwnd, edit)) return false;
            LRESULT result{};
            if (!sendMsgTimeout(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(original.c_str()), result) ||
                !result || !validateDialogToken(snap.token) || !IsChild(snap.token.hwnd, edit)) return false;
            pending = false;
            return sendMsgTimeout(snap.token.hwnd, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(edit), EN_CHANGE),
                                  reinterpret_cast<LPARAM>(edit), result);
        }
        ~Restore() { if (pending) run(); }
    } restore{snap, edit, original};
    if (!sendMsgTimeout(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(navText.c_str()), result) ||
        !result || getTextTimeout(edit, navText.size() + 2) != navText || !active() ||
        !IsChild(dialog, snap.okButtonHwnd) || !sendMsgTimeout(dialog, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED),
            reinterpret_cast<LPARAM>(snap.okButtonHwnd), result)) return false;
    bool switched = !requireVerifiedSwitch && !snap.addressToolbarHwnd;
    for (int i = 0; i < 12; ++i) {
        if (!waitInterruptibleMs(20, navEpoch) || !active()) return false;
        if (committedPath(dialog, snap.addressToolbarHwnd, wPath)) {
            switched = true;
            break;
        }
    }
    return restore.run() && switched && getTextTimeout(edit, original.size() + 2) == original;
}

bool DialogNavigator::navigateToFolderInternal(HWND dialogHwnd, std::string_view folderPath, uint64_t navEpoch) {
    const auto wPath = utf8ToWide(folderPath);
    if (wPath.empty() || !verifyNavigableDirectoryBounded(wPath)) return false;
    if (navCancelEpoch_.load() != navEpoch) return false;
    const auto snap = inspectDialog(dialogHwnd, true);
    if (!validateDialogToken(snap.token) || snap.architecture == DialogArchitecture::Unknown) return false;
    if (snap.architecture == DialogArchitecture::ModernIFileDialog) {
        return navigateModernDialog(snap, wPath, navEpoch);
    }
    return navigateLegacyDialog(snap, wPath, navEpoch, false);
}

bool DialogNavigator::navigateToFolder(HWND dialogHwnd, std::string_view folderPath) {
    return navigateToFolderInternal(dialogHwnd, folderPath, navCancelEpoch_.load(std::memory_order_acquire));
}

bool DialogNavigator::navigateNonStandardDialog(HWND dialogHwnd,
                                                  NonStandardDialogKind kind,
                                                  std::string_view folderPath) {
    if (kind == NonStandardDialogKind::None) return false;
    const auto tok = captureDialogToken(dialogHwnd);
    if (!validateDialogToken(tok)) return false;
    const std::wstring wPath = utf8ToWide(folderPath);
    if (wPath.empty() || !verifyNavigableDirectoryBounded(wPath)) return false;
    RECT dlgRc{};
    if (!GetWindowRect(dialogHwnd, &dlgRc) || dlgRc.right <= dlgRc.left || dlgRc.bottom <= dlgRc.top) return false;
    const float dw = static_cast<float>(dlgRc.right - dlgRc.left);
    const float dh = static_cast<float>(dlgRc.bottom - dlgRc.top);

    ComPtr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&uia))) || !uia) return false;
    ComPtr<IUIAutomationElement> root;
    if (FAILED(uia->ElementFromHandle(dialogHwnd, &root)) || !root) return false;
    VARIANT vt{}; vt.vt = VT_I4; vt.lVal = UIA_EditControlTypeId;
    ComPtr<IUIAutomationCondition> cond;
    ComPtr<IUIAutomationElementArray> edits;
    if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, vt, &cond)) || !cond ||
        FAILED(root->FindAll(TreeScope_Descendants, cond.Get(), &edits)) || !edits) return false;
    int n = 0; edits->get_Length(&n);
    std::vector<NonStandardEditCandidate> cands;
    std::vector<ComPtr<IUIAutomationElement>> elems;
    for (int i = 0; i < (std::min)(n, 32); ++i) {
        ComPtr<IUIAutomationElement> el;
        if (FAILED(edits->GetElement(i, &el)) || !el) continue;
        BOOL off = FALSE, en = TRUE;
        el->get_CurrentIsOffscreen(&off); el->get_CurrentIsEnabled(&en);
        if (off || !en) continue;
        NonStandardEditCandidate c{};
        c.index = static_cast<int>(elems.size());
        auto readBstr = [](auto&& fn) -> std::wstring {
            BSTR raw = nullptr;
            if (FAILED(fn(&raw)) || !raw) return {};
            UniqueBstr guard(raw);
            return std::wstring(raw, SysStringLen(raw));
        };
        c.name = readBstr([&](BSTR* out) { return el->get_CurrentName(out); });
        c.automationId = readBstr([&](BSTR* out) { return el->get_CurrentAutomationId(out); });
        c.helpText = readBstr([&](BSTR* out) { return el->get_CurrentHelpText(out); });
        c.className = readBstr([&](BSTR* out) { return el->get_CurrentClassName(out); });
        RECT er{};
        if (SUCCEEDED(el->get_CurrentBoundingRectangle(&er)) && er.right > er.left) {
            c.relCenterX = ((er.left + er.right) * 0.5f - dlgRc.left) / dw;
            c.relCenterY = ((er.top + er.bottom) * 0.5f - dlgRc.top) / dh;
            c.relWidth = (er.right - er.left) / dw;
        }
        BOOL focus = FALSE; el->get_CurrentHasKeyboardFocus(&focus); c.hasKeyboardFocus = focus != FALSE;
        ComPtr<IUIAutomationValuePattern> vp;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                              reinterpret_cast<void**>(vp.GetAddressOf()))) && vp) {
            c.currentValue = readBstr([&](BSTR* out) { return vp->get_CurrentValue(out); });
        }
        cands.push_back(std::move(c));
        elems.push_back(std::move(el));
    }
    const auto best = selectBestNonStandardEditCandidate(kind, cands);
    if (best.index < 0 || best.index >= static_cast<int>(elems.size()) || !validateDialogToken(tok)) return false;
    ComPtr<IUIAutomationValuePattern> vp;
    if (FAILED(elems[static_cast<size_t>(best.index)]->GetCurrentPatternAs(
            UIA_ValuePatternId, IID_IUIAutomationValuePattern,
            reinterpret_cast<void**>(vp.GetAddressOf()))) || !vp) return false;
    std::wstring targetText = wPath;
    if (best.role == NonStandardEditRole::FileNameEdit && !targetText.empty() && targetText.back() != L'\\') {
        targetText.push_back(L'\\');
    }
    UniqueBstr bTarget(SysAllocString(targetText.c_str()));
    return bTarget && SUCCEEDED(vp->SetValue(bTarget.get()));
}

bool DialogNavigator::navigateToSearchResult(HWND dialogHwnd,
                                             std::string_view itemPath,
                                             bool itemIsDirectory,
                                             DialogMode mode,
                                             bool ctrlPressed,
                                             bool shiftPressed) {
    const auto decision = decideInlineSearchAction(mode, itemIsDirectory, ctrlPressed, shiftPressed);
    std::filesystem::path p(utf8ToWide(itemPath));
    const std::string targetDir = decision.useParentDirectory
                                      ? wideToUtf8(p.parent_path().native())
                                      : std::string(itemPath);
    if (!navigateToFolder(dialogHwnd, targetDir)) return false;
    if (decision.kind == SearchActionKind::NavigateFolderOnly) return true;
    const auto snap = inspectDialog(dialogHwnd, true);
    if (!validateDialogToken(snap.token) || !snap.fileNameEditHwnd || !IsWindow(snap.fileNameEditHwnd)) return false;
    const std::wstring fileName = p.filename().native();
    LRESULT ignored = 0;
    if (!sendMsgTimeout(snap.fileNameEditHwnd, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(fileName.c_str()), ignored)) {
        return false;
    }
    if (decision.kind == SearchActionKind::NavigateFillAndConfirmOpen && validateDialogToken(snap.token)) {
        (void)sendMsgTimeout(snap.token.hwnd, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED),
                             reinterpret_cast<LPARAM>(snap.okButtonHwnd), ignored);
    }
    return true;
}

} // namespace coop::file_dialog::detail
