// Purpose: Implementation of dialog classification, layout, search-safety and token guards
// Entry: coop::file_dialog::detail policy helpers
// Layer: L4 file_dialog (private)
// Thread: Any (pure functions; comdlg32 MUI cached once)
// Ownership: RAII module handle via unique_ptr deleter; zero bare FreeLibrary/CloseHandle
// License: GPL-3.0
#include "dialog_policy.h"
#include <coop/foundation.h>
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <memory>

namespace coop::file_dialog::detail {
namespace {
struct ModuleDeleter {
    void operator()(HMODULE m) const noexcept { if (m) FreeLibrary(m); }
};
using UniqueModule = std::unique_ptr<std::remove_pointer_t<HMODULE>, ModuleDeleter>;

bool containsAnyW(const std::wstring& hay, std::initializer_list<std::wstring_view> needles) noexcept {
    if (hay.empty()) return false;
    for (auto n : needles) {
        if (!n.empty() && hay.find(n) != std::wstring::npos) return true;
    }
    return false;
}

uint64_t fileTimeToTicks(const FILETIME& ft) noexcept {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}
} // namespace

bool shouldProcessDialogWinEvent(DWORD event, HWND hwnd, LONG idObject, LONG idChild) noexcept {
    if (!hwnd) return false;
    if (event != EVENT_OBJECT_INVOKED && (idObject > 0 || idChild != CHILDID_SELF)) return false;
    return true;
}

wchar_t foldUnicodeLowerInvariant(wchar_t ch) noexcept {
    if (ch >= L'A' && ch <= L'Z') return static_cast<wchar_t>(ch + (L'a' - L'A'));
    if ((ch >= 0x00C0 && ch <= 0x00D6) || (ch >= 0x00D8 && ch <= 0x00DE)) return static_cast<wchar_t>(ch + 0x20);
    if (ch >= 0x0410 && ch <= 0x042F) return static_cast<wchar_t>(ch + 0x20);
    if (ch == 0x0401) return static_cast<wchar_t>(0x0451);
    return ch;
}

std::wstring toLowerInvariantW(std::wstring_view raw) {
    std::wstring out;
    out.reserve(raw.size());
    for (wchar_t ch : raw) out.push_back(foldUnicodeLowerInvariant(ch));
    return out;
}

bool ieqAsciiW(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (foldUnicodeLowerInvariant(a[i]) != foldUnicodeLowerInvariant(b[i])) return false;
    }
    return true;
}

std::wstring normalizeDialogUiLabel(std::wstring_view raw) {
    std::wstring cleaned;
    cleaned.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        const wchar_t ch = raw[i];
        if (ch == L'&') continue;
        if ((ch == L'(' || ch == L'\xFF08') && i + 2 < raw.size()) {
            const size_t closeParen = raw.find_first_of(L")\xFF09", i + 1);
            if (closeParen != std::wstring_view::npos && closeParen - i <= 4) {
                i = closeParen;
                continue;
            }
        }
        cleaned.push_back(foldUnicodeLowerInvariant(ch));
    }
    auto isTrim = [](wchar_t c) noexcept {
        return std::iswspace(c) || c == L'.' || c == L'\x2026';
    };
    size_t first=0,last=cleaned.size();
    while (first<last && isTrim(cleaned[first])) ++first;
    while (last>first && isTrim(cleaned[last-1])) --last;
    return cleaned.substr(first,last-first);
}

bool isCustomExtractPathDialogProcess(std::wstring_view processName) noexcept {
    if (processName.empty()) return false;
    static constexpr std::wstring_view kHosts[] = {L"winrar.exe", L"7zfm.exe", L"bandizip.exe"};
    for (auto h : kHosts) {
        if (ieqAsciiW(processName, h)) return true;
    }
    return false;
}

bool isInstallerProcessName(std::wstring_view processName) noexcept {
    if (processName.empty()) return false;
    const std::wstring low = toLowerInvariantW(processName);
    static constexpr std::wstring_view kSubstrings[] = {
        L"setup", L"install", L"unins", L"updater", L"msiexec", L"bootstrapper", L"wix"
    };
    for (auto s : kSubstrings) {
        if (low.find(s) != std::wstring::npos) return true;
    }
    return false;
}

bool isWpsOfficeProcessName(std::wstring_view processName) noexcept {
    return ieqAsciiW(processName, L"wps.exe") || ieqAsciiW(processName, L"et.exe") ||
           ieqAsciiW(processName, L"wpp.exe") || ieqAsciiW(processName, L"wpspdf.exe") ||
           ieqAsciiW(processName, L"ksolaunch.exe");
}

DialogArchitecture classifyDialogArchitecture(const DialogStructureSignals& s) noexcept {
    if (s.isCustomExtractPathHost && s.hasTreeView && s.hasEditablePathInput && s.hasOkButton &&
        !s.hasBackButton && !s.hasProgressIndicator) {
        return DialogArchitecture::CustomExtractPathDialog;
    }
    if (s.hasBackButton || s.hasApplyButton || s.hasTabControl || s.hasProgressIndicator) {
        return DialogArchitecture::Unknown;
    }
    if (!s.hasOkButton) return DialogArchitecture::Unknown;
    if ((s.hasDirectUI || s.hasAddressBand) && (s.hasDefView || (s.hasDirectUI && s.hasAddressBand))) {
        return DialogArchitecture::ModernIFileDialog;
    }
    if (s.hasDefView) return DialogArchitecture::LegacyExplorer;
    if (s.hasTreeView && s.hasCancelButton && s.totalControls <= 18 &&
        !s.hasFileNameEdit1152 && !s.hasFileNameCombo1148) {
        return DialogArchitecture::BrowseForFolder;
    }
    if (s.hasFileNameEdit1152 || s.hasFileNameCombo1148) {
        return DialogArchitecture::ClassicOpenFileName;
    }
    return DialogArchitecture::Unknown;
}

DialogMode classifyDialogMode(const DialogModeSignals& s) {
    if (s.architecture == DialogArchitecture::Unknown) return DialogMode::Unknown;
    if (s.architecture == DialogArchitecture::BrowseForFolder ||
        s.architecture == DialogArchitecture::CustomExtractPathDialog) {
        return DialogMode::PickFolder;
    }
    const std::wstring okNorm = normalizeDialogUiLabel(s.okButtonText);
    const std::wstring titleNorm = normalizeDialogUiLabel(s.dialogTitle);
    const std::wstring sysOpenNorm = normalizeDialogUiLabel(s.systemOpenButtonText);
    const std::wstring sysSaveNorm = normalizeDialogUiLabel(s.systemSaveButtonText);

    static constexpr std::initializer_list<std::wstring_view> kPickKeywords = {
        L"选择文件夹", L"选择目录", L"選擇資料夾", L"選擇目錄",
        L"select folder", L"choose folder", L"pick folder", L"browse for folder",
        L"フォルダーの選択", L"フォルダの選択", L"フォルダーを選択", L"폴더 선택",
        L"выбор папки", L"выбрать папку", L"selecionar pasta", L"escolher pasta",
        L"seleccionar carpeta", L"elegir carpeta"
    };
    if (containsAnyW(okNorm, kPickKeywords)) return DialogMode::PickFolder;
    if (!sysSaveNorm.empty() && okNorm == sysSaveNorm) return DialogMode::SaveFile;
    if (!sysOpenNorm.empty() && okNorm == sysOpenNorm) {
        static constexpr std::initializer_list<std::wstring_view> kSaveTitleGuards = {
            L"另存为", L"另存新檔", L"另存新档", L"save as", L"名前を付けて保存",
            L"다른 이름으로 저장", L"сохранить как", L"salvar como", L"guardar como"
        };
        return containsAnyW(titleNorm, kSaveTitleGuards) ? DialogMode::SaveFile : DialogMode::OpenFile;
    }
    static constexpr std::initializer_list<std::wstring_view> kSaveKeywords = {
        L"保存", L"另存", L"导出", L"儲存", L"匯出", L"save", L"export",
        L"書き出し", L"エクスポート", L"저장", L"내보내기",
        L"сохранить", L"экспорт", L"salvar", L"exportar", L"guardar"
    };
    static constexpr std::initializer_list<std::wstring_view> kOpenKeywords = {
        L"打开", L"导入", L"開啟", L"匯入", L"open", L"import", L"choose file", L"select file",
        L"開く", L"インポート", L"열기", L"가져오기",
        L"открыть", L"импорт", L"abrir", L"importar"
    };
    if (containsAnyW(okNorm, kSaveKeywords) || containsAnyW(titleNorm, kSaveKeywords)) {
        return DialogMode::SaveFile;
    }
    if (containsAnyW(okNorm, kOpenKeywords)) return DialogMode::OpenFile;
    if (containsAnyW(titleNorm, kOpenKeywords)) {
        if (s.fileNameEditHasInitialText && okNorm != L"open" && okNorm != L"打开" && okNorm != L"開啟") {
            return DialogMode::SaveFile;
        }
        return DialogMode::OpenFile;
    }
    if (s.architecture == DialogArchitecture::ModernIFileDialog &&
        s.hasDirectUI && s.hasDefView && !s.hasFileTypeCombo1136 && !s.fileNameEditHasInitialText) {
        return DialogMode::PickFolder;
    }
    if (!s.hasFileTypeCombo1136 && !s.hasFileNameEdit1152 && containsAnyW(titleNorm, kPickKeywords)) {
        return DialogMode::PickFolder;
    }
    return s.fileNameEditHasInitialText ? DialogMode::SaveFile : DialogMode::Unknown;
}

SearchActionDecision decideInlineSearchAction(DialogMode mode,
                                              bool itemIsDirectory,
                                              bool ctrlPressed,
                                              bool shiftPressed) noexcept {
    if (itemIsDirectory) return {SearchActionKind::NavigateFolderOnly, false};
    if (ctrlPressed) return {SearchActionKind::NavigateFolderOnly, true};
    if (mode == DialogMode::OpenFile) {
        return {shiftPressed ? SearchActionKind::NavigateFillAndConfirmOpen
                             : SearchActionKind::NavigateAndFillFileName, true};
    }
    return {SearchActionKind::NavigateFolderOnly, true};
}

bool canUseModernFileNameBoxFallback(DialogArchitecture architecture,
                                     DialogMode mode,
                                     bool isInstallerOrWizard) noexcept {
    if (isInstallerOrWizard || architecture != DialogArchitecture::ModernIFileDialog) return false;
    return mode == DialogMode::OpenFile || mode == DialogMode::SaveFile;
}

int computeBreadcrumbBlankClickX(LONG barLeft,
                                 LONG barRight,
                                 LONG maxVisibleItemRight,
                                 int minGapPx) noexcept {
    const LONG barWidth = barRight - barLeft;
    if (barWidth < 24) return -1;
    const LONG safeGap = minGapPx > 2 ? minGapPx : 2;
    const LONG clamped = std::clamp<LONG>(maxVisibleItemRight, barLeft, barRight);
    const LONG trailing = barRight - clamped;
    if (trailing < safeGap) return -1;
    const LONG clientX = (clamped + trailing / 2) - barLeft;
    return static_cast<int>(std::clamp<LONG>(clientX, 4, barWidth - 4));
}

std::wstring resolveQuickJumpDirectoryCandidate(std::wstring_view rawPath,
                                                bool pathIsDirectory,
                                                bool pathIsRegularFile) {
    if (rawPath.empty()) return {};
    if (pathIsDirectory) return std::wstring(rawPath);
    if (!pathIsRegularFile) return {};
    std::wstring norm(rawPath);
    while (norm.size() > 3 && (norm.back() == L'\\' || norm.back() == L'/')) norm.pop_back();
    const size_t sep = norm.find_last_of(L"\\/");
    if (sep == std::wstring::npos || sep == 0) return {};
    if (sep == 2 && std::iswalpha(norm[0]) && norm[1] == L':') return norm.substr(0, 3);
    return norm.substr(0, sep);
}

float computeEffectiveDialogDpiScale(float windowScale, float monitorScale) noexcept {
    return (std::max)(std::clamp(windowScale, 0.75f, 4.0f), std::clamp(monitorScale, 0.75f, 4.0f));
}

bool isBottomDockPosition(std::string_view posConfig) noexcept {
    return posConfig == "bottom" || posConfig == "bottom-right" || posConfig == "bottom-center";
}

bool isCenterDockPosition(std::string_view posConfig) noexcept {
    return posConfig == "top-center" || posConfig == "bottom-center";
}

bool computeSafeRibbonHorizontalPlacement(const RECT& dlgRect,
                                          float dpiScale,
                                          int ribbonWidth,
                                          std::string_view posConfig,
                                          int& outPosX,
                                          int& outMaxAvailableWidth) noexcept {
    const float safeScale = dpiScale > 0.1f ? dpiScale : 1.0f;
    const int inset = static_cast<int>(10.0f * safeScale);
    const int leftBound = dlgRect.left + inset;
    const int rightBound = dlgRect.right - inset;
    outMaxAvailableWidth = rightBound - leftBound;
    if (outMaxAvailableWidth < static_cast<int>(64.0f * safeScale) ||
        ribbonWidth <= 0 || ribbonWidth > outMaxAvailableWidth) {
        outPosX = leftBound;
        return false;
    }
    int posX = isCenterDockPosition(posConfig)
                   ? dlgRect.left + ((dlgRect.right - dlgRect.left) - ribbonWidth) / 2
                   : rightBound - ribbonWidth;
    outPosX = std::clamp(posX, leftBound, rightBound - ribbonWidth);
    return true;
}

bool computeSafeRibbonPlacement(const RECT& frameRect,
                                const RECT& monitorWorkArea,
                                float dpiScale,
                                int ribbonWidth,
                                int ribbonHeight,
                                std::string_view posConfig,
                                int& outPosX,
                                int& outPosY,
                                int& outMaxAvailableWidth) noexcept {
    if (!computeSafeRibbonHorizontalPlacement(
            frameRect, dpiScale, ribbonWidth, posConfig, outPosX, outMaxAvailableWidth)) {
        outPosY = frameRect.top;
        return false;
    }
    const float safeScale = dpiScale > 0.1f ? dpiScale : 1.0f;
    if (ribbonHeight <= 0 || ribbonWidth > monitorWorkArea.right-monitorWorkArea.left) return false;
    const int gap = static_cast<int>(std::lround(4.f * safeScale));
    const int above = frameRect.top-gap-ribbonHeight;
    const int below = frameRect.bottom+gap;
    const auto fits = [&](int y) {
        return y >= monitorWorkArea.top && y+ribbonHeight <= monitorWorkArea.bottom;
    };
    const bool bottom=isBottomDockPosition(posConfig);
    outPosY=bottom ? below : above;
    if (!fits(outPosY)) outPosY=bottom ? above : below;
    if (!fits(outPosY)) return false;
    outPosX=std::clamp<int>(outPosX,monitorWorkArea.left,monitorWorkArea.right-ribbonWidth);
    return true;
}

FileManagerKind classifyFileManagerWindow(std::wstring_view className,
                                          std::wstring_view processName) noexcept {
    if (className == L"CabinetWClass" || className == L"ExploreWClass") return FileManagerKind::WindowsExplorer;
    if (className == L"TTOTAL_CMD") return FileManagerKind::TotalCommander;
    if (className == L"dopus.lister") return FileManagerKind::DirectoryOpus;
    if (className == L"ArkeWindow") return FileManagerKind::Arke;
    if (className == L"ArkeWindow.Popup") return FileManagerKind::None;
    if (className == L"WinRarWindow") return FileManagerKind::WinRar;
    if (ieqAsciiW(processName, L"winrar.exe") && className != L"#32770") return FileManagerKind::WinRar;
    if (ieqAsciiW(processName, L"arke.exe")) return FileManagerKind::Arke;
    if (ieqAsciiW(processName, L"onecommander.exe") || ieqAsciiW(processName, L"onecommanderv3.exe")) return FileManagerKind::OneCommander;
    if (ieqAsciiW(processName, L"xyplorer.exe")) return FileManagerKind::Xyplorer;
    if (ieqAsciiW(processName, L"q-dir.exe") || ieqAsciiW(processName, L"q-dir_x64.exe") || ieqAsciiW(processName, L"q-dir_x86.exe")) return FileManagerKind::QDir;
    if (ieqAsciiW(processName, L"totalcmd.exe") || ieqAsciiW(processName, L"totalcmd64.exe")) return FileManagerKind::TotalCommander;
    if (ieqAsciiW(processName, L"dopus.exe") && className.find(L"dopus") != std::wstring_view::npos) return FileManagerKind::DirectoryOpus;
    if (ieqAsciiW(processName, L"files.exe") || ieqAsciiW(processName, L"files-dev.exe") ||
        ieqAsciiW(processName, L"rustyfiles.exe") || ieqAsciiW(processName, L"doublecmd.exe") ||
        ieqAsciiW(processName, L"freecommander.exe") || ieqAsciiW(processName, L"multicommander.exe") ||
        ieqAsciiW(processName, L"explorer++.exe") || ieqAsciiW(processName, L"fpilot.exe")) {
        return FileManagerKind::ModernThirdParty;
    }
    return FileManagerKind::None;
}

NonStandardDialogKind classifyNonStandardDialogCandidate(std::wstring_view className,
                                                         std::wstring_view processName,
                                                         bool hasOwnerOrPopupStyle) noexcept {
    if (className.empty() || className == L"#32770") return NonStandardDialogKind::None;
    if (className == L"SunAwtDialog") {
        static constexpr std::wstring_view kJb[] = {
            L"idea64.exe", L"idea.exe", L"pycharm64.exe", L"pycharm.exe", L"webstorm64.exe",
            L"webstorm.exe", L"clion64.exe", L"clion.exe", L"goland64.exe", L"goland.exe",
            L"rider64.exe", L"rider.exe", L"phpstorm64.exe", L"rubymine64.exe", L"datagrip64.exe", L"studio64.exe"
        };
        for (auto p : kJb) if (ieqAsciiW(processName, p)) return NonStandardDialogKind::JetBrainsFileDialog;
    }
    if (hasOwnerOrPopupStyle &&
        (className.rfind(L"Qt5QWindow", 0) == 0 || className.rfind(L"Qt6QWindow", 0) == 0)) {
        return NonStandardDialogKind::QtFileDialog;
    }
    return NonStandardDialogKind::None;
}

bool looksLikeLocalOrUncPathText(std::wstring_view raw) noexcept {
    size_t a = 0, b = raw.size();
    while (a < b && std::iswspace(raw[a])) ++a;
    while (b > a && std::iswspace(raw[b - 1])) --b;
    const std::wstring_view s = raw.substr(a, b - a);
    if (s.size() >= 3 && std::iswalpha(s[0]) && s[1] == L':' && (s[2] == L'\\' || s[2] == L'/')) return true;
    return s.size() >= 2 && s[0] == L'\\' && s[1] == L'\\';
}

bool isLikelySearchOrFilterEdit(const NonStandardEditCandidate& c) {
    const std::wstring meta = toLowerInvariantW(c.name) + L" " + toLowerInvariantW(c.automationId) +
                              L" " + toLowerInvariantW(c.helpText) + L" " + toLowerInvariantW(c.className);
    static constexpr std::wstring_view kKw[] = {
        L"search", L"find", L"filter", L"query", L"quicksearch",
        L"搜索", L"查找", L"筛选", L"检索", L"过滤",
        L"検索", L"검색", L"поиск", L"buscar", L"pesquisar"
    };
    for (auto kw : kKw) if (meta.find(kw) != std::wstring::npos) return true;
    const bool hasPath = looksLikeLocalOrUncPathText(c.currentValue);
    const bool hasExplicit = meta.find(L"filename") != std::wstring::npos ||
                             meta.find(L"file name") != std::wstring::npos ||
                             meta.find(L"file_name") != std::wstring::npos ||
                             meta.find(L"文件名") != std::wstring::npos ||
                             meta.find(L"address") != std::wstring::npos ||
                             meta.find(L"location") != std::wstring::npos ||
                             meta.find(L"地址") != std::wstring::npos ||
                             meta.find(L"路径") != std::wstring::npos;
    return !hasPath && !hasExplicit && c.relCenterY >= 0.0f && c.relCenterY < 0.34f &&
           c.relCenterX > 0.58f && c.relWidth > 0.0f && c.relWidth < 0.42f;
}

NonStandardEditSelection selectBestNonStandardEditCandidate(
    NonStandardDialogKind kind,
    const std::vector<NonStandardEditCandidate>& candidates) {
    NonStandardEditSelection bestAddr{}, bestFile{};
    for (const auto& c : candidates) {
        if (c.index < 0 || isLikelySearchOrFilterEdit(c)) continue;
        const std::wstring meta = toLowerInvariantW(c.name) + L" " + toLowerInvariantW(c.automationId) +
                                  L" " + toLowerInvariantW(c.helpText) + L" " + toLowerInvariantW(c.className);
        const bool hasPath = looksLikeLocalOrUncPathText(c.currentValue);
        const bool isFileSem = meta.find(L"filename") != std::wstring::npos ||
                               meta.find(L"file name") != std::wstring::npos ||
                               meta.find(L"file_name") != std::wstring::npos ||
                               meta.find(L"fileedit") != std::wstring::npos ||
                               meta.find(L"文件名") != std::wstring::npos ||
                               meta.find(L"保存为") != std::wstring::npos ||
                               meta.find(L"save as") != std::wstring::npos;
        const bool isAddrSem = !isFileSem && (
            meta.find(L"address") != std::wstring::npos || meta.find(L"location") != std::wstring::npos ||
            meta.find(L"look in") != std::wstring::npos || meta.find(L"lookin") != std::wstring::npos ||
            meta.find(L"path") != std::wstring::npos || meta.find(L"地址") != std::wstring::npos ||
            meta.find(L"路径") != std::wstring::npos || meta.find(L"位置") != std::wstring::npos ||
            meta.find(L"当前目录") != std::wstring::npos);
        const bool hasGeom = c.relCenterY >= 0.0f && c.relCenterX >= 0.0f;
        const bool inTop = hasGeom && c.relCenterY < 0.48f;
        const bool inTopAddr = hasGeom && c.relCenterY < 0.38f && c.relCenterX < 0.68f;
        const bool inBot = hasGeom && c.relCenterY >= 0.55f;
        const bool inDeepBot = hasGeom && c.relCenterY >= 0.70f;
        if (kind == NonStandardDialogKind::JetBrainsFileDialog) {
            int score = 20 + (hasPath ? 120 : 0) + (isAddrSem ? 60 : 0) +
                        (inTopAddr ? 25 : (inTop ? 10 : 0)) + (c.relWidth >= 0.30f ? 10 : 0);
            if (score > bestAddr.score) bestAddr = {c.index, NonStandardEditRole::AddressBar, score};
            continue;
        }
        if ((hasPath && (!hasGeom || inTop)) || isAddrSem) {
            int s = (hasPath ? 140 : 0) + (isAddrSem ? 115 : 0) + (inTopAddr ? 25 : (inTop ? 10 : 0)) +
                    (inBot && !hasPath ? -60 : 0) + (c.relWidth >= 0.30f ? 10 : 0) + (c.hasKeyboardFocus ? 15 : 0);
            if (s > bestAddr.score) bestAddr = {c.index, NonStandardEditRole::AddressBar, s};
        }
        int fs = isFileSem ? 95 : ((meta.find(L"file") != std::wstring::npos || meta.find(L"name") != std::wstring::npos ||
                                    meta.find(L"文件") != std::wstring::npos || meta.find(L"名称") != std::wstring::npos) ? 45 : 0);
        fs += (inBot ? 70 : 0) + (inDeepBot ? 20 : 0) + (hasGeom && c.relCenterY < 0.40f && !isFileSem ? -65 : 0) +
              (c.relWidth >= 0.25f ? 15 : 0);
        if (!c.currentValue.empty() && !hasPath &&
            c.currentValue.find(L'\\') == std::wstring::npos && c.currentValue.find(L'/') == std::wstring::npos) fs += 25;
        if (fs > bestFile.score) bestFile = {c.index, NonStandardEditRole::FileNameEdit, fs};
    }
    if (kind == NonStandardDialogKind::JetBrainsFileDialog) return bestAddr.index >= 0 && bestAddr.score >= 20 ? bestAddr : NonStandardEditSelection{};
    if (bestAddr.index >= 0 && bestAddr.score >= 90) return bestAddr;
    if (bestFile.index >= 0 && bestFile.score >= 30) return bestFile;
    return {};
}

bool isArchiveFileExtensionW(std::wstring_view path) noexcept {
    if (path.empty()) return false;
    const size_t sep = path.find_last_of(L"\\/");
    const std::wstring_view fn = sep == std::wstring_view::npos ? path : path.substr(sep + 1);
    const size_t dot = fn.rfind(L'.');
    if (dot == std::wstring_view::npos || dot == 0 || dot + 1 >= fn.size()) return false;
    const std::wstring_view ext = fn.substr(dot);
    static constexpr std::wstring_view kExts[] = {
        L".rar", L".zip", L".7z", L".tar", L".gz", L".bz2", L".xz", L".tgz",
        L".tbz2", L".txz", L".zst", L".iso", L".cab", L".jar", L".zipx", L".001"
    };
    for (auto e : kExts) if (ieqAsciiW(ext, e)) return true;
    return false;
}

std::wstring downgradeArchivePathToParentDir(std::wstring_view candidatePath) {
    if (candidatePath.empty()) return {};
    if (!isArchiveFileExtensionW(candidatePath)) return std::wstring(candidatePath);
    return resolveQuickJumpDirectoryCandidate(candidatePath, false, true);
}

std::wstring extractDirectoryFromFileManagerText(FileManagerKind, std::wstring_view rawText) {
    if (rawText.empty()) return {};
    std::wstring s;
    s.reserve(rawText.size());
    for (wchar_t ch : rawText) {
        if (ch == 0x200E || ch == 0x200F || (ch >= 0x202A && ch <= 0x202E) || (ch >= 0x2066 && ch <= 0x2069)) continue;
        s.push_back(ch);
    }
    for (size_t i = 0; i + 2 < s.size(); ++i) {
        const bool isDrive = std::iswalpha(s[i]) && s[i + 1] == L':' && (s[i + 2] == L'\\' || s[i + 2] == L'/');
        const bool isUnc = s[i] == L'\\' && s[i + 1] == L'\\' && i + 3 < s.size();
        if (!isDrive && !isUnc) continue;
        size_t end = s.size();
        for (const wchar_t* sep : {L" - ", L" | ", L" \x2014 "}) {
            if (const size_t pos = s.find(sep, i); pos != std::wstring::npos && pos < end) end = pos;
        }
        std::wstring cand = s.substr(i, end - i);
        while (!cand.empty() && (std::iswspace(cand.back()) || cand.back() == L'"' || cand.back() == L'>' || cand.back() == L'*')) cand.pop_back();
        if (!cand.empty()) return downgradeArchivePathToParentDir(cand);
    }
    return {};
}

DialogHandleToken captureDialogToken(HWND hwnd) noexcept {
    DialogHandleToken tok{};
    if (!hwnd || !IsWindow(hwnd)) return tok;
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(hwnd, &pid) || pid == 0) return tok;
    tok.hwnd = hwnd;
    tok.pid = pid;
    if (HANDLE raw = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        foundation::UniqueHandle h(raw);
        FILETIME born{}, ex{}, kr{}, us{};
        if (GetProcessTimes(h.get(), &born, &ex, &kr, &us)) {
            tok.creationTicks = fileTimeToTicks(born);
        }
    }
    return tok;
}

bool validateDialogToken(const DialogHandleToken& token) noexcept {
    if (!token.isValid() || !IsWindow(token.hwnd)) return false;
    DWORD livePid = 0;
    if (!GetWindowThreadProcessId(token.hwnd, &livePid) || livePid != token.pid) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(token.hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }
    if (token.creationTicks != 0) {
        if (HANDLE raw = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, livePid)) {
            foundation::UniqueHandle h(raw);
            FILETIME born{}, ex{}, kr{}, us{};
            if (GetProcessTimes(h.get(), &born, &ex, &kr, &us)) {
                if (fileTimeToTicks(born) != token.creationTicks) return false;
            }
        }
    }
    return true;
}

const SystemComDlgStrings& getSystemComDlgStrings() {
    static const SystemComDlgStrings cached = []() {
        SystemComDlgStrings res;
        UniqueModule mod(LoadLibraryExW(
            L"comdlg32.dll", nullptr,
            LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_SEARCH_SYSTEM32));
        if (!mod) return res;
        auto loadStr = [&](UINT id) -> std::wstring {
            const wchar_t* ptr = nullptr;
            const int len = LoadStringW(mod.get(), id, reinterpret_cast<LPWSTR>(&ptr), 0);
            if (len > 0 && ptr) return std::wstring(ptr, static_cast<size_t>(len));
            return {};
        };
        // Standard comdlg32 MUI resource IDs for Open/Save labels (best-effort fallback)
        res.openButton = loadStr(1293);
        res.saveButton = loadStr(1294);
        return res;
    }();
    return cached;
}

std::string wideToUtf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()),
                        out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

} // namespace coop::file_dialog::detail
