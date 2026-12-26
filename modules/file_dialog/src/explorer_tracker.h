// Purpose: On-demand file manager tracker (Explorer + third-party managers) with LRU priority
// Entry: ExplorerTracker
// Layer: L4 file_dialog (private)
// Thread: Managed STA worker sleeps on CV when idle (0% CPU, zero WM_TIMER)
// Ownership: Owned thread and cached path snapshot
// License: GPL-3.0
#pragma once
#include "dialog_policy.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace coop::file_dialog::detail {

class ExplorerTracker {
public:
    ExplorerTracker() = default;
    ~ExplorerTracker();
    ExplorerTracker(const ExplorerTracker&) = delete;
    ExplorerTracker& operator=(const ExplorerTracker&) = delete;

    void start();
    void shutdown();

    void setActiveMonitoring(bool active);
    void requestRefresh();
    void notifyFileManagerActivated(HWND hwnd);
    HWND recentExplorer() const;

    static FileManagerKind detectFileManagerKind(HWND hwnd) noexcept;
    static std::string normalizeFolderPath(std::wstring_view rawPath);

    std::string getActiveExplorerPath() const;
    std::string getActiveExplorerPathFresh(uint32_t maxWaitMs = 260);
    std::vector<std::string> getAllOpenExplorerPaths() const;
    std::string getCachedPathForWindow(HWND hwnd) const;

    static bool navigateExplorerWindow(HWND explorerHwnd,
                                       std::string_view itemPath,
                                       bool itemIsDirectory,
                                       bool ctrlPressed = false,
                                       bool shiftPressed = false);

private:
    void ensureStarted();
    void workerLoop();
    void refreshSnapshotOnStaThread();
    std::string selectBestActivePathLocked() const;

    mutable std::mutex mutex_;
    std::condition_variable wakeCv_;
    std::condition_variable doneCv_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    bool activeMonitoring_{false};
    bool refreshRequested_{false};
    uint64_t snapshotEpoch_{0};
    std::vector<HWND> recentManagerHwnds_;
    std::vector<std::pair<HWND, std::string>> perWindowActivePaths_;
    std::vector<std::string> allOpenPaths_;
};

} // namespace coop::file_dialog::detail
