// Purpose: Pure dialog classification, layout, search-safety and handle-guard policies
// Entry: classifyDialogArchitecture, classifyDialogMode, selectBestNonStandardEditCandidate
// Layer: L4 file_dialog (private)
// Thread: Any (pure stateless functions and value structs)
// Ownership: Value types only; zero heap retention across calls
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace coop::file_dialog::detail {

enum class DialogArchitecture : uint8_t {
    Unknown = 0,
    ModernIFileDialog = 1,
    LegacyExplorer = 2,
    ClassicOpenFileName = 3,
    BrowseForFolder = 4,
    CustomExtractPathDialog = 5,
};

enum class DialogMode : uint8_t {
    Unknown = 0,
    OpenFile = 1,
    SaveFile = 2,
    PickFolder = 3,
};

enum class FileManagerKind : uint8_t {
    None = 0,
    WindowsExplorer = 1,
    TotalCommander = 2,
    DirectoryOpus = 3,
    Xyplorer = 4,
    QDir = 5,
    ModernThirdParty = 6,
    Arke = 7,
    OneCommander = 8,
    WinRar = 9,
};

enum class NonStandardDialogKind : uint8_t {
    None = 0,
    QtFileDialog = 1,
    JetBrainsFileDialog = 2,
};

enum class NonStandardEditRole : uint8_t {
    None = 0,
    AddressBar = 1,
    FileNameEdit = 2,
};

enum class SearchActionKind : uint8_t {
    NavigateFolderOnly = 0,
    NavigateAndFillFileName = 1,
    NavigateFillAndConfirmOpen = 2,
};

struct DialogStructureSignals {
    bool hasDefView{false};
    bool hasDirectUI{false};
    bool hasAddressBand{false};
    bool hasFileTypeCombo1136{false};
    bool hasFileNameEdit1152{false};
    bool hasFileNameCombo1148{false};
    bool hasAnyComboBox{false};
    bool hasTreeView{false};
    bool hasOkButton{false};
    bool hasCancelButton{false};
    bool hasBackButton{false};
    bool hasApplyButton{false};
    bool hasTabControl{false};
    bool hasProgressIndicator{false};
    bool hasEditablePathInput{false};
    bool isCustomExtractPathHost{false};
    int totalControls{0};
};

struct DialogModeSignals {
    DialogArchitecture architecture{DialogArchitecture::Unknown};
    bool hasDirectUI{false};
    bool hasDefView{false};
    bool hasFileTypeCombo1136{false};
    bool hasFileNameEdit1152{false};
    bool fileNameEditHasInitialText{false};
    std::wstring okButtonText;
    std::wstring dialogTitle;
    std::wstring systemOpenButtonText;
    std::wstring systemSaveButtonText;
};

struct SearchActionDecision {
    SearchActionKind kind{SearchActionKind::NavigateFolderOnly};
    bool useParentDirectory{false};
};

struct NonStandardEditCandidate {
    int index{-1};
    std::wstring name;
    std::wstring automationId;
    std::wstring helpText;
    std::wstring className;
    std::wstring currentValue;
    float relCenterX{-1.0f};
    float relCenterY{-1.0f};
    float relWidth{-1.0f};
    bool hasKeyboardFocus{false};
};

struct NonStandardEditSelection {
    int index{-1};
    NonStandardEditRole role{NonStandardEditRole::None};
    int score{-10000};
};

struct DialogHandleToken {
    HWND hwnd{nullptr};
    DWORD pid{0};
    uint64_t creationTicks{0};
    [[nodiscard]] bool isValid() const noexcept { return hwnd != nullptr && pid != 0; }
};

struct SystemComDlgStrings {
    std::wstring openButton;
    std::wstring saveButton;
};

[[nodiscard]] bool shouldProcessDialogWinEvent(DWORD event, HWND hwnd, LONG idObject, LONG idChild) noexcept;
[[nodiscard]] wchar_t foldUnicodeLowerInvariant(wchar_t ch) noexcept;
[[nodiscard]] std::wstring toLowerInvariantW(std::wstring_view raw);
[[nodiscard]] std::wstring normalizeDialogUiLabel(std::wstring_view raw);
[[nodiscard]] bool ieqAsciiW(std::wstring_view a, std::wstring_view b) noexcept;

[[nodiscard]] bool isCustomExtractPathDialogProcess(std::wstring_view processName) noexcept;
[[nodiscard]] bool isInstallerProcessName(std::wstring_view processName) noexcept;
[[nodiscard]] bool isWpsOfficeProcessName(std::wstring_view processName) noexcept;

[[nodiscard]] DialogArchitecture classifyDialogArchitecture(const DialogStructureSignals& s) noexcept;
[[nodiscard]] DialogMode classifyDialogMode(const DialogModeSignals& s);
[[nodiscard]] SearchActionDecision decideInlineSearchAction(DialogMode mode,
                                                            bool itemIsDirectory,
                                                            bool ctrlPressed,
                                                            bool shiftPressed) noexcept;
[[nodiscard]] bool canUseModernFileNameBoxFallback(DialogArchitecture architecture,
                                                   DialogMode mode,
                                                   bool isInstallerOrWizard) noexcept;
[[nodiscard]] int computeBreadcrumbBlankClickX(LONG barLeft,
                                               LONG barRight,
                                               LONG maxVisibleItemRight,
                                               int minGapPx = 8) noexcept;
[[nodiscard]] std::wstring resolveQuickJumpDirectoryCandidate(std::wstring_view rawPath,
                                                                bool pathIsDirectory,
                                                                bool pathIsRegularFile);
[[nodiscard]] float computeEffectiveDialogDpiScale(float windowScale, float monitorScale) noexcept;
[[nodiscard]] bool isBottomDockPosition(std::string_view posConfig) noexcept;
[[nodiscard]] bool isCenterDockPosition(std::string_view posConfig) noexcept;
[[nodiscard]] bool computeSafeRibbonHorizontalPlacement(const RECT& dlgRect,
                                                        float dpiScale,
                                                        int ribbonWidth,
                                                        std::string_view posConfig,
                                                        int& outPosX,
                                                        int& outMaxAvailableWidth) noexcept;
[[nodiscard]] bool computeSafeRibbonPlacement(const RECT& frameRect,
                                              const RECT& monitorWorkArea,
                                              float dpiScale,
                                              int ribbonWidth,
                                              int ribbonHeight,
                                              std::string_view posConfig,
                                              int& outPosX,
                                              int& outPosY,
                                              int& outMaxAvailableWidth) noexcept;

[[nodiscard]] FileManagerKind classifyFileManagerWindow(std::wstring_view className,
                                                        std::wstring_view processName) noexcept;
[[nodiscard]] NonStandardDialogKind classifyNonStandardDialogCandidate(std::wstring_view className,
                                                                       std::wstring_view processName,
                                                                       bool hasOwnerOrPopupStyle) noexcept;
[[nodiscard]] bool looksLikeLocalOrUncPathText(std::wstring_view raw) noexcept;
[[nodiscard]] bool isLikelySearchOrFilterEdit(const NonStandardEditCandidate& c);
[[nodiscard]] NonStandardEditSelection selectBestNonStandardEditCandidate(
    NonStandardDialogKind kind,
    const std::vector<NonStandardEditCandidate>& candidates);

[[nodiscard]] bool isArchiveFileExtensionW(std::wstring_view path) noexcept;
[[nodiscard]] std::wstring downgradeArchivePathToParentDir(std::wstring_view candidatePath);
[[nodiscard]] std::wstring extractDirectoryFromFileManagerText(FileManagerKind kind,
                                                               std::wstring_view rawText);

[[nodiscard]] DialogHandleToken captureDialogToken(HWND hwnd) noexcept;
[[nodiscard]] bool validateDialogToken(const DialogHandleToken& token) noexcept;
[[nodiscard]] const SystemComDlgStrings& getSystemComDlgStrings();
[[nodiscard]] std::string wideToUtf8(std::wstring_view ws);
[[nodiscard]] std::wstring utf8ToWide(std::string_view s);

} // namespace coop::file_dialog::detail
