// Purpose: Zero-SendInput dialog inspector and safe folder/search navigator with handle validation
// Entry: DialogNavigator
// Layer: L4 file_dialog (private)
// Thread: Managed MTA worker (CV-driven, no polling timer, no detached threads)
// Ownership: Owned worker threads; cancellable navigation epochs
// License: GPL-3.0
#pragma once
#include "dialog_policy.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace coop::file_dialog::detail {

enum class SearchFocusResult { Unsupported, Failed, Focused };

struct DialogControlSnapshot {
    DialogHandleToken token{};
    DialogArchitecture architecture{DialogArchitecture::Unknown};
    DialogMode mode{DialogMode::Unknown};
    DialogStructureSignals signals{};
    HWND addressEdit41477{nullptr};
    HWND breadcrumbParentHwnd{nullptr};
    HWND addressToolbarHwnd{nullptr};
    HWND fileNameEditHwnd{nullptr};
    HWND fileNameComboHwnd{nullptr};
    HWND customPathEditHwnd{nullptr};
    HWND customPathComboHwnd{nullptr};
    HWND fileTypeComboHwnd{nullptr};
    HWND shellViewHwnd{nullptr};
    HWND okButtonHwnd{nullptr};
    HWND cancelButtonHwnd{nullptr};
    HWND backButtonHwnd{nullptr};
    std::wstring okButtonText;
    std::wstring dialogTitle;
    std::wstring processName;
    bool isInstallerOrWizard{false};
    bool isProgressOrTransfer{false};
    bool isPropertySheet{false};
};

class DialogNavigator {
public:
    using AttributeQuery = decltype(&GetFileAttributesW);
    explicit DialogNavigator(AttributeQuery query = GetFileAttributesW) : attributes_(query) {}
    ~DialogNavigator();
    DialogNavigator(const DialogNavigator&) = delete;
    DialogNavigator& operator=(const DialogNavigator&) = delete;

    void startAsyncWorker();
    void cancelPendingNavigation() noexcept;
    void shutdownAsyncWorker();
    bool waitInterruptibleMs(uint32_t ms, uint64_t expectedNavEpoch = 0) const;

    bool navigateToFolder(HWND dialogHwnd, std::string_view folderPath);
    bool navigateNonStandardDialog(HWND dialogHwnd,
                                   NonStandardDialogKind kind,
                                   std::string_view folderPath);
    bool navigateToSearchResult(HWND dialogHwnd,
                                std::string_view itemPath,
                                bool itemIsDirectory,
                                DialogMode mode,
                                bool ctrlPressed = false,
                                bool shiftPressed = false);

    void navigateToFolderAsync(HWND dialogHwnd,
                               std::string folderPath,
                               std::function<void(bool)> onComplete = {});
    void postAsyncTask(std::function<void()> task);

    static DialogControlSnapshot inspectDialog(HWND dialogHwnd, bool allowCurrentProcess = false);
    static SearchFocusResult focusInlineSearch(const DialogControlSnapshot& snap) noexcept;
    static bool isFileDialog(HWND hwnd, bool allowCurrentProcess = false);
    static bool isProgressOrTransferDialog(HWND hwnd);
    static bool isInstallerOrWizard(HWND dialogHwnd);
    static DialogArchitecture detectDialogArchitecture(HWND hwnd, bool allowCurrentProcess = true);
    static DialogMode detectDialogMode(HWND hwnd, bool allowCurrentProcess = true);

    static std::string getCurrentDialogFolderFast(HWND dialogHwnd, HWND& cachedToolbarHwnd);
    static std::string getCurrentDialogFolder(HWND dialogHwnd);
    static std::string getSelectedPath(HWND dialogHwnd);

private:
    void asyncWorkerLoop();
    bool verifyNavigableDirectoryBounded(const std::wstring& candidate);

    bool navigateModernDialog(const DialogControlSnapshot& snap,
                              const std::wstring& wPath,
                              uint64_t navEpoch);
    bool navigateLegacyDialog(const DialogControlSnapshot& snap,
                              const std::wstring& wPath,
                              uint64_t navEpoch,
                              bool requireVerifiedSwitch = false);
    bool navigateToFolderInternal(HWND dialogHwnd, std::string_view folderPath, uint64_t navEpoch);

    const AttributeQuery attributes_;
    mutable std::mutex asyncMutex_;
    mutable std::condition_variable asyncCv_;
    std::thread asyncWorker_;
    std::optional<std::function<void()>> pendingNavTask_;
    std::deque<std::function<void()>> generalQueue_;
    std::atomic<bool> asyncRunning_{false};
    std::atomic<uint64_t> navCancelEpoch_{1};
};

} // namespace coop::file_dialog::detail
