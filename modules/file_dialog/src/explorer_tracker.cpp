// Purpose: On-demand Explorer & third-party file manager path tracker (zero WM_TIMER)
// Entry: ExplorerTracker
// Layer: L4 file_dialog (private)
// Thread: STA worker sleeping on condition_variable when idle
// Ownership: ComPtr for ShellWindows; zero bare Release()
// License: GPL-3.0
#include "explorer_tracker.h"
#include <coop/foundation.h>
#include <exdisp.h>
#include <oleauto.h>
#include <shlobj.h>
#include <shlguid.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>

namespace coop::file_dialog::detail {
namespace {
using Microsoft::WRL::ComPtr;

bool activeTab(HWND top, IDispatch* dispatch) {
    HWND tab = FindWindowExW(top, nullptr, L"ShellTabWindowClass", nullptr);
    if (!tab) return true;
    while (tab && !IsWindowVisible(tab))
        tab = FindWindowExW(top, tab, L"ShellTabWindowClass", nullptr);
    ComPtr<IServiceProvider> services;
    ComPtr<IShellBrowser> browser;
    HWND page{};
    return tab && SUCCEEDED(dispatch->QueryInterface(IID_PPV_ARGS(&services))) &&
        SUCCEEDED(services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) &&
        SUCCEEDED(browser->GetWindow(&page)) && page == tab;
}

struct BstrDeleter {
    void operator()(BSTR b) const noexcept { if (b) SysFreeString(b); }
};
using UniqueBstr = std::unique_ptr<std::remove_pointer_t<BSTR>, BstrDeleter>;

struct CoInitGuard {
    bool active{false};
    explicit CoInitGuard(DWORD model) noexcept {
        const HRESULT hr = CoInitializeEx(nullptr, model);
        active = SUCCEEDED(hr);
    }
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

int hexVal(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string percentDecodeUtf8(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '%' && i + 2 < input.size()) {
            const int hi = hexVal(input[i + 1]);
            const int lo = hexVal(input[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(input[i]);
    }
    return out;
}
} // namespace

ExplorerTracker::~ExplorerTracker() {
    shutdown();
}

FileManagerKind ExplorerTracker::detectFileManagerKind(HWND hwnd) noexcept {
    if (!hwnd || !IsWindow(hwnd)) return FileManagerKind::None;
    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    std::wstring_view proc;
    wchar_t buf[MAX_PATH * 2]{};
    if (pid != 0) {
        if (HANDLE raw = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            foundation::UniqueHandle h(raw);
            DWORD len = static_cast<DWORD>(std::size(buf));
            if (QueryFullProcessImageNameW(h.get(), 0, buf, &len) && len > 0) {
                std::wstring_view full(buf, len);
                const size_t sep = full.find_last_of(L"\\/");
                proc = sep == std::wstring_view::npos ? full : full.substr(sep + 1);
            }
        }
    }
    return classifyFileManagerWindow(cls, proc);
}

std::string ExplorerTracker::normalizeFolderPath(std::wstring_view rawPath) {
    if (rawPath.empty()) return {};
    std::wstring s(rawPath);
    if (s.rfind(L"file:///", 0) == 0 || s.rfind(L"FILE:///", 0) == 0) {
        const std::string decoded = percentDecodeUtf8(wideToUtf8(s.substr(8)));
        s = utf8ToWide(decoded);
    } else if (s.rfind(L"file://", 0) == 0 || s.rfind(L"FILE://", 0) == 0) {
        const std::string decoded = percentDecodeUtf8(wideToUtf8(s.substr(7)));
        s = L"\\\\" + utf8ToWide(decoded);
    }
    if (s.rfind(L"\\\\?\\UNC\\", 0) == 0) s = L"\\\\" + s.substr(8);
    else if (s.rfind(L"\\\\?\\", 0) == 0) s = s.substr(4);
    for (wchar_t& ch : s) if (ch == L'/') ch = L'\\';
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    return wideToUtf8(downgradeArchivePathToParentDir(s));
}

void ExplorerTracker::start() {
    ensureStarted();
}

void ExplorerTracker::ensureStarted() {
    std::lock_guard lock(mutex_);
    if (running_.load(std::memory_order_acquire)) return;
    if (worker_.joinable()) worker_.join();
    running_.store(true, std::memory_order_release);
    try {
        worker_ = std::thread([this]() noexcept {
            try { workerLoop(); }
            catch (...) {
                running_.store(false, std::memory_order_release);
                doneCv_.notify_all();
            }
        });
    } catch (...) {
        running_.store(false, std::memory_order_release);
        throw;
    }
}

void ExplorerTracker::shutdown() {
    std::thread worker;
    {
        std::lock_guard lock(mutex_);
        running_.store(false, std::memory_order_release);
        activeMonitoring_ = false;
        refreshRequested_ = false;
        worker = std::move(worker_);
    }
    wakeCv_.notify_all();
    doneCv_.notify_all();
    if (worker.joinable()) worker.join();
}

void ExplorerTracker::setActiveMonitoring(bool active) {
    if (active) ensureStarted();
    std::lock_guard lock(mutex_);
    activeMonitoring_ = active;
    if (active) refreshRequested_ = true;
    wakeCv_.notify_one();
}

void ExplorerTracker::requestRefresh() {
    ensureStarted();
    {
        std::lock_guard lock(mutex_);
        refreshRequested_ = true;
    }
    wakeCv_.notify_one();
}

void ExplorerTracker::notifyFileManagerActivated(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    std::lock_guard lock(mutex_);
    recentManagerHwnds_.erase(
        std::remove(recentManagerHwnds_.begin(), recentManagerHwnds_.end(), hwnd),
        recentManagerHwnds_.end());
    recentManagerHwnds_.insert(recentManagerHwnds_.begin(), hwnd);
    if (recentManagerHwnds_.size() > 16) recentManagerHwnds_.resize(16);
}

HWND ExplorerTracker::recentExplorer() const {
    auto usable=[](HWND w) {
        return IsWindowVisible(w) && !IsIconic(w) && detectFileManagerKind(w)==FileManagerKind::WindowsExplorer;
    };
    {
        std::lock_guard lock(mutex_);
        for (auto w:recentManagerHwnds_) if (usable(w)) return w;
    }
    HWND result{};
    EnumWindows([](HWND w, LPARAM data) -> BOOL {
        if (!IsWindowVisible(w) || IsIconic(w)) return TRUE;
        wchar_t cls[64]{};
        GetClassNameW(w,cls,64);
        if (classifyFileManagerWindow(cls,{})!=FileManagerKind::WindowsExplorer) return TRUE;
        *reinterpret_cast<HWND*>(data)=w;
        return FALSE;
    },reinterpret_cast<LPARAM>(&result));
    return result;
}

std::string ExplorerTracker::selectBestActivePathLocked() const {
    for (HWND h : recentManagerHwnds_) {
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        for (const auto& [wh, path] : perWindowActivePaths_) {
            if (wh == h && !path.empty()) return path;
        }
    }
    return perWindowActivePaths_.empty() ? std::string{} : perWindowActivePaths_.front().second;
}

std::string ExplorerTracker::getActiveExplorerPath() const {
    std::lock_guard lock(mutex_);
    return selectBestActivePathLocked();
}

std::string ExplorerTracker::getActiveExplorerPathFresh(uint32_t maxWaitMs) {
    ensureStarted();
    uint64_t targetEpoch = 0;
    {
        std::lock_guard lock(mutex_);
        targetEpoch = snapshotEpoch_ + 1;
        refreshRequested_ = true;
    }
    wakeCv_.notify_one();
    std::unique_lock lock(mutex_);
    const bool refreshed = doneCv_.wait_for(lock, std::chrono::milliseconds(maxWaitMs), [&]() {
        return !running_.load(std::memory_order_acquire) || snapshotEpoch_ >= targetEpoch;
    });
    if (!refreshed || snapshotEpoch_ < targetEpoch) return {};
    return selectBestActivePathLocked();
}

std::vector<std::string> ExplorerTracker::getAllOpenExplorerPaths() const {
    std::lock_guard lock(mutex_);
    return allOpenPaths_;
}

std::string ExplorerTracker::getCachedPathForWindow(HWND hwnd) const {
    std::lock_guard lock(mutex_);
    for (const auto& [h, p] : perWindowActivePaths_) {
        if (h == hwnd) return p;
    }
    return {};
}

void ExplorerTracker::workerLoop() {
    enableCurrentThreadEcoQos();
    CoInitGuard co(COINIT_APARTMENTTHREADED);
    for (;;) {
        {
            std::unique_lock lock(mutex_);
            wakeCv_.wait(lock, [&]() {
                return !running_.load(std::memory_order_acquire) || refreshRequested_;
            });
            if (!running_.load(std::memory_order_acquire)) break;
            refreshRequested_ = false;
        }
        try { refreshSnapshotOnStaThread(); } catch (...) { /* Retain the last complete snapshot. */ }
        {
            std::lock_guard lock(mutex_);
            ++snapshotEpoch_;
        }
        doneCv_.notify_all();
    }
}

void ExplorerTracker::refreshSnapshotOnStaThread() {
    std::vector<std::pair<HWND, std::string>> perWnd;
    std::vector<std::string> all;
    ComPtr<IShellWindows> sw;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                   IID_PPV_ARGS(&sw))) && sw) {
        long count = 0;
        if (SUCCEEDED(sw->get_Count(&count))) {
            const long capped = (std::min)(count, 64L);
            for (long i = 0; i < capped; ++i) {
                VARIANT idx{};
                idx.vt = VT_I4;
                idx.lVal = i;
                ComPtr<IDispatch> disp;
                if (FAILED(sw->Item(idx, &disp)) || !disp) continue;
                ComPtr<IWebBrowserApp> app;
                if (FAILED(disp.As(&app)) || !app) continue;
                SHANDLE_PTR rawHwnd = 0;
                if (FAILED(app->get_HWND(&rawHwnd)) || !rawHwnd) continue;
                HWND hwnd = reinterpret_cast<HWND>(rawHwnd);
                BSTR rawUrl = nullptr;
                if (FAILED(app->get_LocationURL(&rawUrl)) || !rawUrl) continue;
                UniqueBstr urlGuard(rawUrl);
                std::string norm = normalizeFolderPath(rawUrl);
                if (!norm.empty()) {
                    if (IsWindowVisible(hwnd) && activeTab(hwnd, disp.Get()))
                        perWnd.emplace_back(hwnd, norm);
                    if (std::find(all.begin(), all.end(), norm) == all.end()) all.push_back(std::move(norm));
                }
            }
        }
    }
    // Collect HWNDs first so allocations and title extraction stay outside the callback.
    struct Managers { HWND items[256]{}; size_t count{}; } managers;
    EnumWindows([](HWND w, LPARAM data) -> BOOL {
        auto& batch=*reinterpret_cast<Managers*>(data);
        if (IsWindowVisible(w) && !IsIconic(w) && !(GetWindowLongPtrW(w,GWL_EXSTYLE)&WS_EX_TOOLWINDOW))
            batch.items[batch.count++]=w;
        return batch.count<std::size(batch.items);
    },reinterpret_cast<LPARAM>(&managers));
    for (size_t i=0;i<managers.count;++i) {
        const HWND w=managers.items[i];
        const auto kind=detectFileManagerKind(w);
        if (kind==FileManagerKind::None || kind==FileManagerKind::WindowsExplorer) continue;
        wchar_t title[2048]{};
        const int length=GetWindowTextW(w,title,2048);
        if (!length || length==2047) continue;
        auto dir=normalizeFolderPath(extractDirectoryFromFileManagerText(kind,title));
        if (dir.empty()) continue;
        perWnd.emplace_back(w,dir);
        if (std::find(all.begin(),all.end(),dir)==all.end()) all.push_back(std::move(dir));
    }
    // EnumWindows visits top-level windows in Z order, unlike IShellWindows.
    using Paths = decltype(perWnd);
    Paths ordered;
    ordered.reserve(perWnd.size());
    struct Order { Paths& source; Paths& output; } order{perWnd, ordered};
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto& ctx = *reinterpret_cast<Order*>(lp);
        for (auto& row : ctx.source) {
            if (row.first == hwnd) ctx.output.push_back(std::move(row));
        }
        return ctx.output.size() != ctx.source.size();
    }, reinterpret_cast<LPARAM>(&order));
    std::stable_partition(ordered.begin(), ordered.end(), [](const auto& row) { return !IsIconic(row.first); });
    std::lock_guard lock(mutex_);
    perWindowActivePaths_ = std::move(ordered);
    allOpenPaths_ = std::move(all);
}

bool ExplorerTracker::navigateExplorerWindow(HWND explorerHwnd,
                                             std::string_view itemPath,
                                             bool,
                                             bool,
                                             bool) {
    if (!explorerHwnd || !IsWindow(explorerHwnd) || itemPath.empty()) return false;
    const std::wstring wPath = utf8ToWide(itemPath);
    if (wPath.empty()) return false;
    ComPtr<IShellWindows> sw;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                IID_PPV_ARGS(&sw))) || !sw) {
        return false;
    }
    long count = 0;
    if (FAILED(sw->get_Count(&count))) return false;
    for (long i = 0; i < (std::min)(count, 64L); ++i) {
        VARIANT idx{};
        idx.vt = VT_I4;
        idx.lVal = i;
        ComPtr<IDispatch> disp;
        if (FAILED(sw->Item(idx, &disp)) || !disp) continue;
        ComPtr<IWebBrowserApp> app;
        if (FAILED(disp.As(&app)) || !app) continue;
        SHANDLE_PTR rawHwnd = 0;
        if (FAILED(app->get_HWND(&rawHwnd))) continue;
        if (reinterpret_cast<HWND>(rawHwnd) != explorerHwnd || !activeTab(explorerHwnd, disp.Get())) continue;
        UniqueBstr url(SysAllocString(wPath.c_str()));
        if (!url) return false;
        VARIANT empty{};
        empty.vt = VT_EMPTY;
        return SUCCEEDED(app->Navigate(url.get(), &empty, &empty, &empty, &empty));
    }
    return false;
}

} // namespace coop::file_dialog::detail
