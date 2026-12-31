// Purpose: Automated sandbox assertions for file_dialog (DialogJump, FileLocksmith, RemoteMaster)
// Entry: main
// Layer: L4 file_dialog tests
// Thread: Main thread
// Ownership: Self-built sandbox files and mock windows only; zero real user process ops
// License: GPL-3.0
#include "../register.h"
#include "../src/dialog_policy.h"
#include "../src/bounded_probe.h"
#include "../src/dialog_navigator.h"
#include <coop/foundation.h>
#include "../src/explorer_tracker.h"
#include "../src/dialog_ribbon.h"
#include "../src/lock_window.h"
#include "../src/path_memory.h"
#include "../src/remote_master.h"
#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace coop::file_dialog::detail {
struct DialogRibbonTestAccess {
    static bool attachMockDialog(DialogRibbonOverlay& ribbon, HWND mockDlg) noexcept {
        ribbon.hide();
        const auto tok = captureDialogToken(mockDlg);
        if (!validateDialogToken(tok)) return false;
        ribbon.targetToken_ = tok;
        if (!ribbon.ensureWindow() || !ribbon.ensureFactories() || !ribbon.render()) {
            ribbon.hide();
            return false;
        }
        ShowWindow(ribbon.hwnd_, SW_SHOWNOACTIVATE);
        return true;
    }
    static HWND hwnd(const DialogRibbonOverlay& ribbon) noexcept { return ribbon.hwnd_; }
    static int hoverIndex(const DialogRibbonOverlay& ribbon) noexcept { return ribbon.hoverIndex_; }
    static int pressedIndex(const DialogRibbonOverlay& ribbon) noexcept { return ribbon.pressedIndex_; }
    static bool tooltipVisible(const DialogRibbonOverlay& ribbon) noexcept { return ribbon.tooltip_.IsVisible(); }
    static void setIndices(DialogRibbonOverlay& ribbon, int hover, int pressed) noexcept {
        ribbon.hoverIndex_ = hover;
        ribbon.pressedIndex_ = pressed;
    }
    static size_t itemCount(const DialogRibbonOverlay& ribbon) noexcept { return ribbon.items_.size(); }
    static bool render(DialogRibbonOverlay& ribbon) noexcept { return ribbon.render(); }
    static int hitTestItem(const DialogRibbonOverlay& ribbon, LPARAM lp) noexcept { return ribbon.hitTestItem(lp); }
    static LPARAM itemCenterLParam(const DialogRibbonOverlay& ribbon, size_t index) noexcept {
        if (index >= ribbon.items_.size()) return static_cast<LPARAM>(-1);
        const auto& rc = ribbon.items_[index].rect;
        const int x = static_cast<int>(std::lround(((rc.left + rc.right) * 0.5f) * ribbon.dpiScale_));
        const int y = static_cast<int>(std::lround(((rc.top + rc.bottom) * 0.5f) * ribbon.dpiScale_));
        return MAKELPARAM(x, y);
    }
    static LPARAM blankLParam() noexcept { return MAKELPARAM(1, 1); }
};
} // namespace coop::file_dialog::detail

using namespace coop;
using namespace coop::file_dialog::detail;

static int g_checks = 0;
#define CHECK(expr) do { ++g_checks; if (!(expr)) { std::cerr << "FAIL line " << __LINE__ << ": " #expr "\n"; return 1; } } while (0)

static std::atomic<bool> probeEntered{}, releaseProbe{}, probeDone{};
static DWORD WINAPI stalledShare(LPCWSTR) {
    probeEntered = true;
    const auto end = GetTickCount64() + 3000;
    while (!releaseProbe && GetTickCount64() < end) Sleep(5);
    probeDone = true;
    return INVALID_FILE_ATTRIBUTES;
}

static bool pumpUntil(auto predicate) {
    const auto deadline = GetTickCount64() + 6000;
    while (GetTickCount64() < deadline) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (predicate()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
    }
    return false;
}

static std::wstring caption(HWND control) {
    wchar_t text[512]{};
    GetWindowTextW(control, text, 512);
    return text;
}

int wmain(int argc, wchar_t** argv) {
    wchar_t exe[32768]{};
    CHECK(GetModuleFileNameW(nullptr, exe, 32768));
    const auto sandbox = std::filesystem::path(exe).parent_path();
    CHECK(std::filesystem::exists(sandbox / L"portable.flag"));
    // The nested test sandbox is outside the portable HUD discovery depth.
    const auto hud = std::filesystem::path(__FILE__).parent_path() / L"../../../resources/i18n/hud";
    CHECK(std::filesystem::is_regular_file(hud / L"zh.json"));
    ui_d2d::SetHudI18nDirectory(hud.lexically_normal().wstring());
    std::filesystem::current_path(sandbox);

    const auto probeFile = sandbox / L"test lock 占用.txt";
    if (argc == 3 && !wcscmp(argv[1], L"--lock-target")) {
        foundation::UniqueHandle done(OpenEventW(SYNCHRONIZE, FALSE, argv[2]));
        foundation::UniqueHandle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, (std::wstring(argv[2]) + L".ready").c_str()));
        foundation::UniqueHandle file(CreateFileW(probeFile.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        HANDLE duplicate{};
        CHECK(file && DuplicateHandle(GetCurrentProcess(), file.get(), GetCurrentProcess(),
                                      &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS));
        foundation::UniqueHandle second(duplicate);
        CHECK(second && second.get() != file.get());
        return file && done && ready && SetEvent(ready.get()) &&
            WaitForSingleObject(done.get(), 30000) == WAIT_OBJECT_0 ? 0 : 1;
    }
    std::wstring desktopName = L"CoopTools.FileDialog.Tests." + std::to_wstring(GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(desktopName.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    CHECK(desktop && SetThreadDesktop(desktop));
    BOOL inputDesktop = TRUE;
    CHECK(GetUserObjectInformationW(desktop, UOI_IO, &inputDesktop, sizeof(inputDesktop), nullptr) && !inputDesktop);
    CHECK(!FileLocksmithEngine::isLocalConsole());
    {
        DialogNavigator navigator(stalledShare);
        navigator.navigateToFolderAsync(nullptr, R"(\\test.invalid\share)");
        const auto deadline = GetTickCount64() + 2000;
        while (!probeEntered && GetTickCount64() < deadline) Sleep(5);
        CHECK(probeEntered);
        const auto start = GetTickCount64();
        navigator.shutdownAsyncWorker();
        CHECK(GetTickCount64() - start < 750 && !probeDone);
        releaseProbe = true;
        while (!probeDone && GetTickCount64() < start + 2000) Sleep(5);
        CHECK(probeDone);

        // Synchronous Ctrl+G path must not abort waitInterruptibleMs when async worker is idle/stopped,
        // and cancelPendingNavigation must still interrupt an active wait immediately.
        DialogNavigator syncNav;
        CHECK(syncNav.waitInterruptibleMs(15, 0));
        syncNav.startAsyncWorker();
        syncNav.shutdownAsyncWorker();
        CHECK(syncNav.waitInterruptibleMs(15, 0));
        {
            std::atomic<bool> interrupted{false};
            std::thread canceller([&] {
                Sleep(20);
                syncNav.cancelPendingNavigation();
            });
            const auto t0 = GetTickCount64();
            interrupted = !syncNav.waitInterruptibleMs(1500, 0);
            canceller.join();
            CHECK(interrupted && GetTickCount64() - t0 < 800);
        }
    }
    // 1. Dialog architecture & 3-mode MECE classification
    {
        DialogStructureSignals mod{};
        mod.hasOkButton = true; mod.hasDirectUI = true; mod.hasDefView = true; mod.hasAddressBand = true;
        CHECK(classifyDialogArchitecture(mod) == DialogArchitecture::ModernIFileDialog);

        DialogStructureSignals leg{};
        leg.hasOkButton = true; leg.hasDefView = true;
        CHECK(classifyDialogArchitecture(leg) == DialogArchitecture::LegacyExplorer);

        DialogStructureSignals cls{};
        cls.hasOkButton = true; cls.hasFileNameEdit1152 = true;
        CHECK(classifyDialogArchitecture(cls) == DialogArchitecture::ClassicOpenFileName);

        DialogStructureSignals bff{};
        bff.hasOkButton = true; bff.hasCancelButton = true; bff.hasTreeView = true; bff.totalControls = 10;
        CHECK(classifyDialogArchitecture(bff) == DialogArchitecture::BrowseForFolder);

        DialogStructureSignals rar{};
        rar.isCustomExtractPathHost = true; rar.hasTreeView = true; rar.hasEditablePathInput = true;
        rar.hasOkButton = true; rar.hasTabControl = true;
        CHECK(classifyDialogArchitecture(rar) == DialogArchitecture::CustomExtractPathDialog);

        // Property sheet / wizard / progress exclusions
        DialogStructureSignals prop = leg; prop.hasTabControl = true; prop.hasApplyButton = true;
        CHECK(classifyDialogArchitecture(prop) == DialogArchitecture::Unknown);
        DialogStructureSignals prog = leg; prog.hasProgressIndicator = true;
        CHECK(classifyDialogArchitecture(prog) == DialogArchitecture::Unknown);
        DialogStructureSignals wiz = leg; wiz.hasBackButton = true;
        CHECK(classifyDialogArchitecture(wiz) == DialogArchitecture::Unknown);

        // Mode guards (Save As / PickFolder / OpenFile)
        DialogModeSignals ms{};
        ms.architecture = DialogArchitecture::ModernIFileDialog;
        ms.okButtonText = L"保存(&S)";
        ms.dialogTitle = L"另存为";
        CHECK(classifyDialogMode(ms) == DialogMode::SaveFile);
        ms.okButtonText = L"选择文件夹";
        CHECK(classifyDialogMode(ms) == DialogMode::PickFolder);
        CHECK(!canUseModernFileNameBoxFallback(DialogArchitecture::ModernIFileDialog, DialogMode::PickFolder, false));
        CHECK(canUseModernFileNameBoxFallback(DialogArchitecture::ModernIFileDialog, DialogMode::SaveFile, false));
        CHECK(!canUseModernFileNameBoxFallback(DialogArchitecture::ModernIFileDialog, DialogMode::OpenFile, true));

        // Inline search safety: SaveAs & Unknown never overwrite filename or commit
        CHECK(decideInlineSearchAction(DialogMode::SaveFile, false, false, false).kind == SearchActionKind::NavigateFolderOnly);
        CHECK(decideInlineSearchAction(DialogMode::Unknown, false, false, true).kind == SearchActionKind::NavigateFolderOnly);
        CHECK(decideInlineSearchAction(DialogMode::OpenFile, false, false, false).kind == SearchActionKind::NavigateAndFillFileName);
        CHECK(decideInlineSearchAction(DialogMode::OpenFile, false, false, true).kind == SearchActionKind::NavigateFillAndConfirmOpen);
    }

    // A delivered WM_NEXTDLGCTL is not proof that the dialog actually moved focus.
    {
        WNDCLASSW mock{};
        mock.hInstance = GetModuleHandleW(nullptr);
        mock.lpszClassName = L"CoopTools.MockSearchDialog";
        mock.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_NEXTDLGCTL && lp == TRUE) {
                if (GetWindowLongPtrW(hwnd, GWLP_USERDATA)) SetFocus(reinterpret_cast<HWND>(wp));
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        };
        CHECK(RegisterClassW(&mock));
        HWND dlg = CreateWindowExW(0, mock.lpszClassName, L"", WS_POPUP | WS_VISIBLE,
                                   0, 0, 500, 300, nullptr, nullptr, mock.hInstance, nullptr);
        CHECK(dlg);
        mock.lpfnWndProc = DefWindowProcW;
        mock.lpszClassName = L"SearchEditBoxWrapperClass";
        CHECK(RegisterClassW(&mock));
        auto child = [&](HWND parent, LPCWSTR cls, int id) {
            return CreateWindowExW(0, cls, L"unchanged", WS_CHILD | WS_VISIBLE, 0, 0, 100, 24,
                                   parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), mock.hInstance, nullptr);
        };
        HWND file = child(dlg, L"Edit", 1152);
        HWND address = child(dlg, L"Edit", 41477);
        CHECK(file && address);
        SetActiveWindow(dlg);
        SetFocus(file);
        DialogControlSnapshot snap{};
        snap.token = captureDialogToken(dlg);
        snap.architecture = DialogArchitecture::ModernIFileDialog;
        CHECK(DialogNavigator::focusInlineSearch(snap) == SearchFocusResult::Unsupported);
        HWND host = child(dlg, mock.lpszClassName, 10);
        HWND search = child(host, L"Edit", 11);
        CHECK(host && search);
        CHECK(DialogNavigator::focusInlineSearch(snap) == SearchFocusResult::Failed);
        CHECK(GetFocus() == file);
        SetWindowLongPtrW(dlg, GWLP_USERDATA, 1);
        EnableWindow(search, FALSE);
        CHECK(DialogNavigator::focusInlineSearch(snap) == SearchFocusResult::Unsupported);
        EnableWindow(search, TRUE);
        CHECK(SendMessageW(search, EM_SETREADONLY, TRUE, 0));
        CHECK(DialogNavigator::focusInlineSearch(snap) == SearchFocusResult::Unsupported);
        CHECK(SendMessageW(search, EM_SETREADONLY, FALSE, 0));
        HWND duplicate = child(host, L"Edit", 12);
        CHECK(duplicate);
        CHECK(DialogNavigator::focusInlineSearch(snap) == SearchFocusResult::Unsupported);
        CHECK(GetFocus() == file);
        ShowWindow(duplicate, SW_HIDE);
        CHECK(DialogNavigator::focusInlineSearch(snap) == SearchFocusResult::Focused);
        CHECK(GetFocus() == search);
        CHECK(caption(file) == L"unchanged" && caption(address) == L"unchanged" && caption(search) == L"unchanged");
        CHECK(DestroyWindow(dlg));
        CHECK(DialogNavigator::focusInlineSearch(snap) != SearchFocusResult::Focused);
    }

    // Real #32770 and Edit controls, private desktop, no filesystem side effects.
    {
        struct State {
            WNDPROC original{};
            int submits{}, notifications{};
            std::wstring submitted;
            DialogNavigator* cancel{};
        } state;
        HWND dlg = CreateWindowExW(0, L"#32770", L"Save As", WS_POPUP | WS_VISIBLE, 0, 0, 520, 330,
                                   nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(dlg);
        const WNDPROC intercept = [](HWND h, UINT m, WPARAM wp, LPARAM lp) -> LRESULT {
            auto& s = *reinterpret_cast<State*>(GetWindowLongPtrW(h, GWLP_USERDATA));
            if (m == WM_COMMAND && LOWORD(wp) == IDOK) {
                ++s.submits;
                s.submitted = caption(GetDlgItem(h, 1152));
                if (s.cancel) s.cancel->cancelPendingNavigation();
                return 0;
            }
            if (m == WM_COMMAND && HIWORD(wp) == EN_CHANGE && LOWORD(wp) == 1152 && s.submits)
                ++s.notifications;
            return CallWindowProcW(s.original, h, m, wp, lp);
        };
        SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
        state.original = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(dlg, GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(intercept)));
        CHECK(state.original);
        auto child = [&](LPCWSTR type, LPCWSTR label, int id) {
            return CreateWindowExW(0, type, label, WS_CHILD | WS_VISIBLE, 10, 240, 260, 24, dlg,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        };
        std::wstring name(1400, L'名');
        name += L".txt";
        HWND edit = child(L"Edit", name.c_str(), 1152);
        CHECK(edit && child(L"Button", L"Save", IDOK));
        const auto dir = wideToUtf8(sandbox.wstring());
        DialogNavigator nav;
        CHECK(nav.navigateToFolder(dlg, dir));
        CHECK(state.submits == 1 && state.submitted == sandbox.wstring() + L"\\");
        CHECK(state.notifications >= 2);
        wchar_t restored[1600]{};
        GetWindowTextW(edit, restored, 1600);
        CHECK(name == restored);
        state.cancel = &nav;
        CHECK(!nav.navigateToFolder(dlg, dir));
        GetWindowTextW(edit, restored, 1600);
        CHECK(state.submits == 2 && name == restored);
        WNDCLASSW shell{};
        shell.hInstance = GetModuleHandleW(nullptr);
        shell.lpfnWndProc = DefWindowProcW;
        shell.lpszClassName = L"Breadcrumb Parent";
        CHECK(RegisterClassW(&shell) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
        HWND band = child(shell.lpszClassName, L"", 33);
        shell.lpszClassName = L"DirectUIHWND";
        CHECK(RegisterClassW(&shell) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
        CHECK(band && child(shell.lpszClassName, L"", 34));
        shell.lpszClassName = L"ToolbarWindow32";
        CHECK(RegisterClassW(&shell) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
        HWND toolbar = CreateWindowExW(0, shell.lpszClassName, L"", WS_CHILD | WS_VISIBLE,
            0, 0, 260, 24, band, nullptr, shell.hInstance, nullptr);
        HWND address = child(L"Edit", L"", 41477);
        CHECK(address && toolbar && MoveWindow(address, 10, 8, 260, 24, TRUE));
        CHECK(DialogNavigator::detectDialogArchitecture(dlg) == DialogArchitecture::ModernIFileDialog);
        // The shell's address progress bar coexists with the real Open/Save controls.
        shell.lpszClassName = L"Address Band Root";
        CHECK(RegisterClassW(&shell) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
        HWND addressRoot = child(shell.lpszClassName, L"", 35);
        shell.lpszClassName = L"msctls_progress32";
        CHECK(RegisterClassW(&shell) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
        CHECK(addressRoot && CreateWindowExW(0, shell.lpszClassName, L"", WS_CHILD | WS_VISIBLE,
            0, 0, 260, 24, addressRoot, nullptr, shell.hInstance, nullptr));
        CHECK(DialogNavigator::detectDialogArchitecture(dlg) == DialogArchitecture::ModernIFileDialog);
        HWND transfer = child(shell.lpszClassName, L"", 36);
        CHECK(transfer && DialogNavigator::isProgressOrTransferDialog(dlg));
        CHECK(DialogNavigator::detectDialogArchitecture(dlg) == DialogArchitecture::Unknown);
        CHECK(DestroyWindow(transfer));
        // A filled address edit by itself must not count as navigation.
        CHECK(!nav.navigateToFolder(dlg, dir));
        CHECK(caption(address) == sandbox.wstring());
        struct Address { WNDPROC original{}; HWND toolbar{}; } info;
        info.toolbar = toolbar;
        const WNDPROC commit = [](HWND h, UINT m, WPARAM wp, LPARAM lp) -> LRESULT {
            auto& a = *reinterpret_cast<Address*>(GetWindowLongPtrW(h, GWLP_USERDATA));
            if (m == WM_KEYDOWN && wp == VK_RETURN) {
                SetWindowTextW(a.toolbar, (L"Address: " + caption(h)).c_str());
                return 0;
            }
            return CallWindowProcW(a.original, h, m, wp, lp);
        };
        SetWindowLongPtrW(address, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&info));
        info.original = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(address, GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(commit)));
        CHECK(info.original && nav.navigateToFolder(dlg, dir));
        GetWindowTextW(edit, restored, 1600);
        CHECK(state.submits == 2 && name == restored);
        CHECK(child(L"Button", L"Back", 12323));
        CHECK(!nav.navigateToFolder(dlg, dir) && state.submits == 2);
        CHECK(DestroyWindow(dlg));
    }

    // 2. Non-standard Qt / WPS search-box hard rejection + JetBrains
    {
        NonStandardEditCandidate searchBox{};
        searchBox.index = 0; searchBox.name = L"搜索文件"; searchBox.relCenterX = 0.8f; searchBox.relCenterY = 0.1f; searchBox.relWidth = 0.25f;
        NonStandardEditCandidate addrBar{};
        addrBar.index = 1; addrBar.name = L"地址"; addrBar.currentValue = L"C:\\Work"; addrBar.relCenterX = 0.4f; addrBar.relCenterY = 0.1f; addrBar.relWidth = 0.4f;
        NonStandardEditCandidate fileEdit{};
        fileEdit.index = 2; fileEdit.name = L"文件名"; fileEdit.currentValue = L"report.docx"; fileEdit.relCenterX = 0.5f; fileEdit.relCenterY = 0.85f; fileEdit.relWidth = 0.5f;
        CHECK(isLikelySearchOrFilterEdit(searchBox));
        const auto pick = selectBestNonStandardEditCandidate(NonStandardDialogKind::QtFileDialog, {searchBox, addrBar, fileEdit});
        CHECK(pick.index == 1 && pick.role == NonStandardEditRole::AddressBar);
        const auto pickBot = selectBestNonStandardEditCandidate(NonStandardDialogKind::QtFileDialog, {searchBox, fileEdit});
        CHECK(pickBot.index == 2 && pickBot.role == NonStandardEditRole::FileNameEdit);
        CHECK(classifyNonStandardDialogCandidate(L"SunAwtDialog", L"idea64.exe", true) == NonStandardDialogKind::JetBrainsFileDialog);
        CHECK(classifyNonStandardDialogCandidate(L"Qt6QWindowIcon", L"wps.exe", true) == NonStandardDialogKind::QtFileDialog);
        CHECK(isWpsOfficeProcessName(L"WPS.exe"));
        CHECK(isCustomExtractPathDialogProcess(L"WinRAR.exe"));
    }

    // 3. Breadcrumb blank click, DPI scaling, Archive downgrade, FileManager normalization
    {
        CHECK(computeBreadcrumbBlankClickX(100, 500, 300, 8) == 300);
        CHECK(computeBreadcrumbBlankClickX(100, 500, 496, 8) == -1);
        CHECK(computeEffectiveDialogDpiScale(1.0f, 1.5f) == 1.5f);
        CHECK(downgradeArchivePathToParentDir(L"D:\\Docs\\bundle.zip") == L"D:\\Docs");
        CHECK(ExplorerTracker::normalizeFolderPath(L"file:///C:/Users/Test%20Dir/") == "C:\\Users\\Test Dir");
        CHECK(classifyFileManagerWindow(L"CabinetWClass", L"explorer.exe") == FileManagerKind::WindowsExplorer);
        CHECK(classifyFileManagerWindow(L"WinRarWindow", L"winrar.exe") == FileManagerKind::WinRar);
    }

    {
        const RECT work{-1200, 0, 0, 900};
        const RECT frame{-580, 300, -380, 900};
        const RECT fileName{-570, 842, -390, 883};
        int x{}, y{}, available{};
        for (const auto* position : {"bottom-center", "bottom-right"}) {
            CHECK(!computeSafeRibbonPlacement(frame, work, 1.5f, 240, 48, position, x, y, available));
            CHECK(available == 170);
            CHECK(computeSafeRibbonPlacement(frame, work, 1.5f, 160, 48, position, x, y, available));
            const RECT bar{x, y, x + 160, y + 48};
            RECT overlap{};
            CHECK(bar.left >= frame.left + 15 && bar.right <= frame.right - 15);
            CHECK(bar.top >= work.top && bar.bottom <= frame.top - 6);
            CHECK(!IntersectRect(&overlap, &bar, &fileName));
            const RECT fullHeight{frame.left, work.top, frame.right, work.bottom};
            CHECK(!computeSafeRibbonPlacement(fullHeight, work, 1.5f, 160, 48, position, x, y, available));
            const RECT raised{frame.left, 100, frame.right, 600};
            CHECK(computeSafeRibbonPlacement(raised, work, 1.5f, 160, 48, position, x, y, available));
            CHECK(y >= raised.bottom + 6 && y + 48 <= work.bottom);
        }
    }

    // 4. PathMemoryManager isolated sandbox round-trip
    {
        const auto dir = std::filesystem::current_path() / L"sandbox_fd_mem";
        std::error_code ec; std::filesystem::remove_all(dir, ec);
        PathMemoryManager mgr;
        mgr.setStorageDirectory(dir);
        mgr.recordAppPath("notepad.exe", "C:\\Alpha");
        mgr.setAppFixedWorkspace("notepad.exe", "D:\\Pinned", true);
        mgr.addFavorite("E:\\Projects");
        mgr.setBlacklist({"installer.exe"});
        CHECK(mgr.getEffectiveAppPath("NOTEPAD.EXE") == "D:\\Pinned");
        CHECK(mgr.isProcessBlacklisted("INSTALLER.EXE"));
        CHECK(mgr.save());
        PathMemoryManager loaded;
        loaded.setStorageDirectory(dir);
        CHECK(loaded.load());
        CHECK(loaded.getEffectiveAppPath("notepad.exe") == "D:\\Pinned");
        CHECK(loaded.fixedWorkspace("NOTEPAD.EXE") == "D:\\Pinned");
        CHECK(loaded.fixedWorkspace("other.exe").empty());
        loaded.setAppFixedWorkspace("notepad.exe", "D:\\Pinned", false);
        CHECK(loaded.fixedWorkspace("notepad.exe").empty());
        CHECK(loaded.getFavorites().size() == 1);
        const auto target = dir / L"file_dialog_memory.tsv";
        auto onlyTarget = [&] {
            size_t count = 0;
            for (const auto& entry : std::filesystem::directory_iterator(dir)) {
                if (entry.path() != target) return false;
                ++count;
            }
            return count == 1;
        };
        mgr.recordAppPath("NOTEPAD.EXE", "C:/Beta/");
        mgr.addFavorite("e:/PROJECTS/");
        mgr.addFavorite("E:/Projects/Sub");
        mgr.recordRecentPath("C:/alpha/");
        mgr.recordRecentPath("C:/Beta/");
        mgr.recordRecentPath("c:\\ALPHA");
        BY_HANDLE_FILE_INFORMATION before{}, after{};
        {
            // Allow writes but deny replacement. An in-place truncate would corrupt Alpha.
            foundation::UniqueHandle held(CreateFileW(target.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
            CHECK(held && GetFileInformationByHandle(held.get(), &before));
            CHECK(!mgr.save() && onlyTarget());
        }
        CHECK(loaded.load() && loaded.getAppPath("notepad.exe") == "C:\\Alpha");
        CHECK(loaded.getRecentPaths().empty() && loaded.getFavorites().size() == 1);
        CHECK(mgr.save() && onlyTarget());
        {
            foundation::UniqueHandle saved(CreateFileW(target.c_str(), GENERIC_READ,
                FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
            CHECK(saved && GetFileInformationByHandle(saved.get(), &after));
        }
        CHECK(before.nFileIndexHigh != after.nFileIndexHigh || before.nFileIndexLow != after.nFileIndexLow);
        CHECK(loaded.load() && loaded.getAppPath("notepad.exe") == "C:\\Beta");
        CHECK(loaded.getAllAppMemories().size() == 1);
        CHECK((loaded.getFavorites() == std::vector<std::string>{"E:\\Projects", "E:\\Projects\\Sub"}));
        CHECK((loaded.getRecentPaths() == std::vector<std::string>{"c:\\ALPHA", "C:\\Beta"}));
        // Extended-length (>260) normalization, stale HWND safety, and corrupt TSV recovery
        const std::wstring longSuffix = std::wstring(130, L'a') + L"\\" + std::wstring(130, L'b');
        CHECK(ExplorerTracker::normalizeFolderPath(L"File:///C:/" + longSuffix + L"/") ==
              wideToUtf8(L"C:\\" + longSuffix));
        CHECK(ExplorerTracker::normalizeFolderPath(L"\\\\?\\unc\\srv\\share\\" + longSuffix) ==
              wideToUtf8(L"\\\\srv\\share\\" + longSuffix));
        {
            std::ofstream corrupt(target, std::ios::binary | std::ios::trunc);
            corrupt << "APP\t\tC:\\bad\t\t1\t10\n"
                    << "APP\tCode.exe\t\\\\?\\C:\\Work\\\t\t1\t20\n"
                    << "REC\t\\\\?\\C:\\One\\\nREC\tc:/one\nREC\t\nFAV\t\\\\?\\D:\\Fav\\\nFAV\td:\\fav\n";
        }
        CHECK(loaded.load());
        CHECK(loaded.getAllAppMemories().size() == 1 && loaded.getAppPath("code.exe") == "C:\\Work");
        CHECK(loaded.fixedWorkspace("code.exe").empty());
        CHECK((loaded.getRecentPaths() == std::vector<std::string>{"C:\\One"}));
        CHECK((loaded.getFavorites() == std::vector<std::string>{"D:\\Fav"}));
        {
            HWND dead = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
            CHECK(dead && DestroyWindow(dead));
            DialogNavigator staleNav;
            CHECK(!staleNav.navigateToFolder(dead, "C:\\Windows"));
            CHECK(DialogNavigator::getCurrentDialogFolder(dead).empty());
            CHECK(DialogNavigator::getSelectedPath(dead).empty());
            CHECK(!ExplorerTracker::navigateExplorerWindow(dead, "C:\\Windows", true));
        }
        CHECK(PathMemoryManager::sanitizeHotkeyString("Shift+A", "Ctrl+G") == "Ctrl+G");
        CHECK(PathMemoryManager::sanitizeHotkeyString("Win+L", "Ctrl+G") == "Ctrl+G");
        CHECK(PathMemoryManager::sanitizeHotkeyString("disabled", "Ctrl+G").empty());
        std::filesystem::remove_all(dir, ec);
    }

    // 5. FileLocksmith M-08 kill-ban whitelist + self-built lock target + confirmation gate
    {
        CHECK(!hasNoProcessProtection(GetCurrentProcess(), nullptr));
        CHECK(!hasNoProcessProtection(GetCurrentProcess(), [](HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD) -> BOOL {
            return FALSE;
        }));
        CHECK(!hasNoProcessProtection(GetCurrentProcess(), [](HANDLE, PROCESS_INFORMATION_CLASS, LPVOID out, DWORD) -> BOOL {
            static_cast<PROCESS_PROTECTION_LEVEL_INFORMATION*>(out)->ProtectionLevel = PROTECTION_LEVEL_WINDOWS_LIGHT;
            return TRUE;
        }));
        CHECK(FileLocksmithEngine::classifyProcessRisk(0, L"System Idle") == LockProcessRisk::CriticalSystem);
        CHECK(FileLocksmithEngine::classifyProcessRisk(4, L"System") == LockProcessRisk::CriticalSystem);
        for (const wchar_t* name : {L"csrss.exe", L"smss.exe", L"wininit.exe", L"winlogon.exe",
                                    L"services.exe", L"lsass.exe", L"svchost.exe", L"dwm.exe",
                                    L"lsaiso.exe", L"fontdrvhost.exe", L"sihost.exe", L"CoopTools.exe"}) {
            CHECK(FileLocksmithEngine::classifyProcessRisk(1234, name) == LockProcessRisk::CriticalSystem);
            CHECK(FileLocksmithEngine::isProtectedProcess(1234, name));
        }
        CHECK(FileLocksmithEngine::classifyProcessRisk(2345, L"C:\\Windows\\explorer.exe") == LockProcessRisk::Explorer);
        CHECK(FileLocksmithEngine::isProtectedProcess(2345, L"C:\\Windows\\explorer.exe"));
        CHECK(FileLocksmithEngine::isProtectedProcess(GetCurrentProcessId(), L"test.exe"));
        CHECK(FileLocksmithEngine::classifyProcessRisk(5678, L"C:\\Temp\\my_dummy_app.exe") == LockProcessRisk::Normal);

        // Unlock MUST reject missing confirmation, invalid identity, critical process, explorer, self
        UnlockRequest bad{};
        CHECK(!FileLocksmithEngine::unlockProcessSafely(bad).ok);
        bad.explicitUserConfirmed = true;
        bad.expectedIdentity = {1234, 999, L"C:\\Windows\\System32\\lsass.exe"};
        CHECK(FileLocksmithEngine::unlockProcessSafely(bad).errorCode == "critical_system_process");
        bad.expectedIdentity = {2345, 999, L"C:\\Windows\\explorer.exe"};
        CHECK(FileLocksmithEngine::unlockProcessSafely(bad).errorCode == "explorer_protected");
        bad.expectedIdentity = {GetCurrentProcessId(), 999, L"self.exe"};
        CHECK(FileLocksmithEngine::unlockProcessSafely(bad).errorCode == "protected_self");

        // Self-built file target (no real user process touched)
        const auto lockFile = std::filesystem::current_path() / L"sandbox_lock_probe.txt";
        { std::ofstream f(lockFile); f << "h01-probe"; }
        auto gate = std::make_shared<foundation::UniqueHandle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        auto finished = std::make_shared<foundation::UniqueHandle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        CHECK(*gate && *finished);
        auto run = [&](DWORD timeout) {
            foundation::UniqueHandle file(CreateFileW(lockFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                                       nullptr, OPEN_EXISTING, 0, nullptr));
            return boundedProbe([gate, finished, file = std::move(file)]() mutable {
                if (WaitForSingleObject(gate->get(), 3000) != WAIT_OBJECT_0) return false;
                char byte{};
                DWORD count{};
                const bool ok = ReadFile(file.get(), &byte, 1, &count, nullptr) && count == 1 && byte == 'h';
                file.reset();
                if (ok) SetEvent(finished->get());
                return ok;
            }, timeout);
        };
        const auto start = GetTickCount64();
        CHECK(!run(20));
        CHECK(!run(1000)); // still outstanding, never consume the first reply
        CHECK(GetTickCount64() - start < 750);
        CHECK(SetEvent(gate->get()));
        CHECK(WaitForSingleObject(finished->get(), 2500) == WAIT_OBJECT_0);
        // Multi-slot boundedProbeEx absorbs a stalled slot without paralyzing subsequent probes.
        {
            auto stallGate = std::make_shared<foundation::UniqueHandle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            auto stallDone = std::make_shared<foundation::UniqueHandle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            CHECK(*stallGate && *stallDone);
            auto probePooled = [&](bool shouldStall, DWORD timeout) {
                return boundedProbeEx<4>([stallGate, stallDone, shouldStall]() -> int {
                    if (shouldStall) {
                        (void)WaitForSingleObject(stallGate->get(), 3000);
                        SetEvent(stallDone->get());
                        return -1;
                    }
                    return 42;
                }, timeout);
            };
            const auto stalled = probePooled(true, 20);
            CHECK(stalled.status == ProbeStatus::TimedOut && !stalled.value.has_value());
            const auto healthy = probePooled(false, 500);
            CHECK(healthy.status == ProbeStatus::Ok && healthy.value && *healthy.value == 42);
            CHECK(SetEvent(stallGate->get()));
            CHECK(WaitForSingleObject(stallDone->get(), 2500) == WAIT_OBJECT_0);
        }
        // CancelSynchronousIo self-heals a single-slot probe blocked on a cancelable synchronous pipe read.
        {
            HANDLE rawRead{}, rawWrite{};
            CHECK(CreatePipe(&rawRead, &rawWrite, nullptr, 4096));
            auto readEnd = std::make_shared<foundation::UniqueHandle>(rawRead);
            foundation::UniqueHandle writeEnd(rawWrite);
            auto probePipe = [&](bool blockOnPipe, DWORD timeout) {
                return boundedProbeEx<1>([readEnd, blockOnPipe]() -> int {
                    if (blockOnPipe) {
                        char ch{};
                        DWORD got{};
                        if (!ReadFile(readEnd->get(), &ch, 1, &got, nullptr)) return -1;
                        return static_cast<int>(got);
                    }
                    return 7;
                }, timeout);
            };
            const auto timedOut = probePipe(true, 50);
            CHECK(timedOut.status == ProbeStatus::TimedOut);
            const auto recovered = probePipe(false, 500);
            CHECK(recovered.status == ProbeStatus::Ok && recovered.value && *recovered.value == 7);
        }
        CHECK(std::filesystem::remove(lockFile));
        CHECK(!FileLocksmithEngine::scanTargetLocks(lockFile.wstring(), 1200).ok);
        // Restrict the production re-scan to a child running this test image.
        const std::wstring name = L"Local\\CoopTools.LockTest." + std::to_wstring(GetCurrentProcessId());
        foundation::UniqueHandle stop(CreateEventW(nullptr, TRUE, FALSE, name.c_str()));
        CHECK(stop && GetLastError() != ERROR_ALREADY_EXISTS);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --lock-target " + name;
        foundation::UniqueHandle ready(CreateEventW(nullptr, TRUE, FALSE, (name + L".ready").c_str()));
        CHECK(ready && GetLastError() != ERROR_ALREADY_EXISTS);
        STARTUPINFOW startup{sizeof(startup)};
        startup.lpDesktop = desktopName.data();
        PROCESS_INFORMATION child{};
        CHECK(CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                             nullptr, nullptr, &startup, &child));
        foundation::UniqueHandle process(child.hProcess), thread(child.hThread);
        CHECK(WaitForSingleObject(ready.get(), 5000) == WAIT_OBJECT_0);
        const auto id = FileLocksmithEngine::queryProcessIdentity(child.dwProcessId);
        CHECK(id);
        const auto kernel = GetModuleHandleW(L"kernel32.dll");
        CHECK(kernel);
        const bool canQueryProtection = GetProcAddress(kernel, "GetProcessInformation") != nullptr;
        const auto dryRun = FileLocksmithEngine::unlockProcessSafely({*id, true, true});
        CHECK(dryRun.ok == canQueryProtection);
        CHECK(dryRun.errorCode == (canQueryProtection ? "dry_run_ok" : "protected_owner"));
        // Two distinct handles for the same object must produce one owner and one path.
        const auto locks = FileLocksmithEngine::scanTargetLocks(probeFile.wstring(), 2500, child.dwProcessId);
        CHECK(locks.ok && locks.processes.size() == 1);
        const auto& owner = locks.processes.front();
        CHECK(owner.pid == child.dwProcessId && owner.viaHandleScan);
        CHECK(owner.lockedPaths == std::vector<std::wstring>{probeFile.wstring()});
        CHECK(owner.handleValues.size() == 2 && !owner.handleValues.contains(0));
        const auto scan = FileLocksmithEngine::scanTargetLocks(sandbox.wstring(), 1000, child.dwProcessId);
        auto stale = *id;
        ++stale.creationTicks;
        CHECK(!FileLocksmithEngine::unlockProcessSafely({stale, true, true}).ok);
        CHECK(!FileLocksmithEngine::unlockProcessSafely({*id, false, false}).ok);
        const auto denied = FileLocksmithEngine::unlockProcessSafely({*id, true, false});
        CHECK(!denied.ok && denied.errorCode == (canQueryProtection ? "access_denied" : "protected_owner"));
        std::stop_source cancelled;
        cancelled.request_stop();
        CHECK(!FileLocksmithEngine::scanTargetLocks(sandbox.wstring(), 1000, id->pid, cancelled.get_token()).ok);
        auto window = std::make_shared<LockWindow>(id->pid);
        CHECK(window->show(probeFile.wstring()) == Status::Ok);
        HWND panel = FindWindowW(L"CoopTools.FileLocksmith", nullptr);
        CHECK(panel && IsWindowVisible(panel));
        HWND refresh = GetDlgItem(panel, 105), list = GetDlgItem(panel, 103), unlock = GetDlgItem(panel, 106);
        CHECK(caption(refresh) == L"取消扫描" && !IsWindowEnabled(unlock));
        SendMessageW(refresh, BM_CLICK, 0, 0);
        CHECK(caption(GetDlgItem(panel, 102)).find(L"已取消") != std::wstring::npos);
        CHECK(window->confirm(id->pid) == Status::Unsupported);
        SendMessageW(refresh, BM_CLICK, 0, 0);
        CHECK(pumpUntil([&] { return caption(refresh) == L"刷新"; }));
        CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 1);
        wchar_t row[1024]{};
        CHECK(SendMessageW(list, LB_GETTEXTLEN, 0, 0) < 1024);
        CHECK(SendMessageW(list, LB_GETTEXT, 0, reinterpret_cast<LPARAM>(row)) > 0);
        CHECK(std::wstring_view(row).find(std::to_wstring(id->pid)) != std::wstring_view::npos);
        CHECK(std::wstring_view(row).find(L"文件句柄") != std::wstring_view::npos ||
            std::wstring_view(row).find(L"重启管理器") != std::wstring_view::npos);
        CHECK(!!IsWindowEnabled(unlock) == canQueryProtection);
        CHECK((std::wstring_view(row).find(L"受保护进程") != std::wstring_view::npos) == !canQueryProtection);
        for (auto accent : {ui_d2d::ThemeAccent::Clay, ui_d2d::ThemeAccent::Blue}) {
            for (auto mode : {ui_d2d::ThemeMode::Light, ui_d2d::ThemeMode::Dark, ui_d2d::ThemeMode::System}) {
                window->setTheme(accent, mode);
                CHECK(RedrawWindow(panel, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW));
                RECT refreshBounds{}, unlockBounds{};
                CHECK(GetWindowRect(refresh, &refreshBounds) && GetWindowRect(unlock, &unlockBounds));
                CHECK(refreshBounds.left < refreshBounds.right && refreshBounds.right < unlockBounds.left &&
                    unlockBounds.left < unlockBounds.right);
            }
        }
        CHECK(window->confirm(id->pid) == Status::Unsupported);
        CHECK(window->confirm(id->pid, true) == Status::Unsupported);
        CHECK(WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT);
        CHECK(window->show(probeFile.wstring()) == Status::Ok);
        CHECK(window->show(lockFile.wstring()) == Status::Ok);
        CHECK(pumpUntil([&] { return caption(refresh) == L"刷新"; }));
        CHECK(caption(GetDlgItem(panel, 102)).find(L"找不到") != std::wstring::npos);
        CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 0 && !IsWindowEnabled(unlock));
        window->dismiss();
        CHECK(!IsWindow(panel));
        // Exercise both command paths with a real lock on the non-input desktop.
        CommandBus lockBus;
        CHECK(coop::file_dialog::Register(lockBus) == Status::Ok);
        const auto pathCommand = "unlock_path " + wideToUtf8(probeFile.wstring());
        CHECK(lockBus.Dispatch(Summon{ToolId::FileLocksmith, pathCommand}) == Status::Ok);
        panel = FindWindowW(L"CoopTools.FileLocksmith", nullptr);
        CHECK(panel && IsWindowVisible(panel));
        CHECK(pumpUntil([&] { return caption(GetDlgItem(panel, 105)) == L"刷新"; }));
        CHECK(SendMessageW(GetDlgItem(panel, 103), LB_GETCOUNT, 0, 0) > 0);
        const auto forceCommand = "unlock_force " + std::to_string(id->pid);
        CHECK(lockBus.Dispatch(Summon{ToolId::FileLocksmith, forceCommand}) == Status::Unsupported);
        CHECK(lockBus.Dispatch(Dismiss{ToolId::FileLocksmith}) == Status::Ok);
        CHECK(FileLocksmithEngine::unlockFile({*id, false, false, true, probeFile.wstring()}).errorCode ==
              "confirmation_required");
        CHECK(FileLocksmithEngine::unlockFile({*id, true, false, false, probeFile.wstring()}).errorCode ==
              "confirmation_required");
        CHECK(WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT);
        foundation::UniqueHandle blocked(CreateFileW(probeFile.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(!blocked && GetLastError() == ERROR_SHARING_VIOLATION);
        // A fresh thread inherits the process desktop, not the isolated UI-test desktop.
        UnlockResult released{};
        std::thread verifier([&] {
            released = FileLocksmithEngine::unlockFile({*id, true, false, true, probeFile.wstring()});
        });
        verifier.join();
        if (!released.ok) {
            std::cerr << "unlock failed: " << released.errorCode << "\n";
            SetEvent(stop.get());
        }
        CHECK(released.ok);
        CHECK(WaitForSingleObject(process.get(), 5000) == WAIT_OBJECT_0);
        DWORD exitCode{};
        CHECK(GetExitCodeProcess(process.get(), &exitCode) && exitCode == ERROR_PROCESS_ABORTED);
        {
            foundation::UniqueHandle writable(CreateFileW(probeFile.c_str(), GENERIC_READ | GENERIC_WRITE,
                0, nullptr, OPEN_EXISTING, 0, nullptr));
            DWORD count{};
            CHECK(writable && WriteFile(writable.get(), "OK", 2, &count, nullptr) && count == 2);
        }
        CHECK(std::filesystem::remove(probeFile));
        CHECK(scan.ok && scan.isDirectory && scan.processes.size() == 1);
        CHECK(scan.processes.front().protectedOwner == !canQueryProtection);
        CHECK(scan.processes.front().pid == id->pid && scan.processes.front().creationTicks == id->creationTicks);
        CHECK(!FileLocksmithEngine::unlockProcessSafely({*id, true, true}).ok);
        const auto self = FileLocksmithEngine::queryProcessIdentity(GetCurrentProcessId());
        CHECK(self && self->matches(*self));
        auto reused = *self;
        ++reused.creationTicks;
        CHECK(!self->matches(reused));
    }

    // 6. RemoteMaster anti-stuck-key guards (dry-run only; zero desktop SendInput)
    {
        RemoteMasterEngine rm;
        auto s = rm.getSettings();
        s.enabled = true; s.doubleRightCtrlTrigger = true;
        rm.updateSettings(s);
        CHECK(RemoteMasterEngine::isWslgProxyProcessOrWindow(L"C:\\Program Files\\WSL\\msrdc.exe", L"RAIL_WINDOW"));
        CHECK(!RemoteMasterEngine::isWslgProxyProcessOrWindow(L"C:\\Windows\\System32\\mstsc.exe", L"TscShellContainerClass"));
        CHECK(RemoteMasterEngine::isRawInputRemoteClient("Parsec.exe"));
        CHECK(RemoteMasterEngine::isRawInputRemoteClient("Moonlight.exe"));
        CHECK(!RemoteMasterEngine::isRawInputRemoteClient("ToDesk.exe"));
        CHECK(RemoteMasterEngine::isWindowCloakedOrOffCurrentDesktop(1, true));
        CHECK(RemoteMasterEngine::isWindowCloakedOrOffCurrentDesktop(0, false));
        CHECK(!RemoteMasterEngine::isWindowCloakedOrOffCurrentDesktop(0, true));

        const auto inputs = RemoteMasterEngine::buildEmergencyFlushInputs();
        CHECK(inputs.size() == 11);
        const auto sc = RemoteMasterEngine::parseEmergencyShortcut("Ctrl+Alt+Backspace");
        CHECK(sc.valid && sc.ctrl && sc.alt && !sc.shift && sc.vk == VK_BACK);
        CHECK(!RemoteMasterEngine::parseEmergencyShortcut("Ctrl+F1garbage").valid);
        CHECK(!RemoteMasterEngine::parseEmergencyShortcut("Ctrl+F12xyz").valid);
        const LPARAM lpUp = RemoteMasterEngine::makeKeyLParam(0x1D, true, true, false);
        CHECK((lpUp & (1LL << 24)) != 0 && (lpUp & (1LL << 31)) != 0);

        rm.setMockForeground(reinterpret_cast<HWND>(0x1234), true, "ToDesk.exe");
        KBDLLHOOKSTRUCT ev{}; ev.vkCode = VK_RCONTROL; ev.flags = LLKHF_EXTENDED;
        CHECK(!rm.onLowLevelKeyboardEvent(ev, WM_KEYUP, true));
        CHECK(rm.onLowLevelKeyboardEvent(ev, WM_KEYUP, true));
        const auto rep = rm.flushModifiers(nullptr, true, true);
        CHECK(rep.executed && rep.dryRun && rep.keyUpCount == 8 && rep.mouseUpCount == 3);
        rm.clearMockForeground();
    }

    // 7. CommandBus registration, 4-theme switching, safety gates & lifecycle
    {
        CommandBus bus;
        CHECK(coop::file_dialog::Register(bus) == Status::Ok);
        CHECK(bus.Contains(ToolId::DialogJump));
        CHECK(bus.Contains(ToolId::FileLocksmith));
        for (const char* t : {"theme clay light", "theme clay dark", "theme blue light", "theme blue dark"}) {
            CHECK(bus.Dispatch(Summon{ToolId::DialogJump, t}) == Status::Ok);
            CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, t}) == Status::Ok);
        }
        CHECK(bus.Dispatch(Summon{ToolId::DialogJump, "remote_flush_dry"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::DialogJump, "remote_reconcile"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::DialogJump, std::string_view("theme blue dark\0", 16)}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, "unlock 9999 C:\\x.exe"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, "unlock 9999"}) == Status::Unsupported);
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, "unlock 4"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, "unlock_force 4"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, "unlock_force 9999"}) == Status::Unsupported);
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, "unlock_path relative"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, "scan"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, "scan relative.txt"}) == Status::InvalidArgument);
        std::string missing = "scan " + wideToUtf8((sandbox / L"missing file.txt").wstring());
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, missing}) == Status::Ok);
        HWND panel = FindWindowW(L"CoopTools.FileLocksmith", nullptr);
        CHECK(panel && IsWindowVisible(panel));
        CHECK(bus.Dispatch(Summon{ToolId::DialogJump, "theme blue dark"}) == Status::Ok);
        CHECK(pumpUntil([&] { return caption(GetDlgItem(panel, 102)).find(L"找不到") != std::wstring::npos; }));
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, missing}) == Status::Ok);
        CHECK(bus.Dispatch(Dismiss{ToolId::DialogJump}) == Status::Ok);
        CHECK(bus.Dispatch(Dismiss{ToolId::FileLocksmith}) == Status::Ok);
        CHECK(!IsWindow(panel));
        CHECK(bus.Dispatch(TrimMemory{TrimLevel::Critical}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::FileLocksmith, missing}) == Status::Ok);
        CHECK(bus.Dispatch(PowerStateChange{PowerState::Suspend}) == Status::Ok);
        CHECK(!FindWindowW(L"CoopTools.FileLocksmith", nullptr));

        // 8. Acrylic confirm default-cancel & revalidation + ribbon favorites API
        {
            ui_d2d::AcrylicConfirmState defCancel{};
            CHECK(defCancel.Focus() == ui_d2d::ConfirmFocusTarget::Cancel);
            defCancel.OnKeyDown(VK_RETURN);
            CHECK(defCancel.Outcome() == ui_d2d::AcrylicConfirmResult::Cancelled);

            ui_d2d::AcrylicConfirmState revalFail([]() { return false; });
            revalFail.OnKeyDown(VK_TAB);
            CHECK(revalFail.Focus() == ui_d2d::ConfirmFocusTarget::Confirm);
            revalFail.OnKeyDown(VK_RETURN);
            CHECK(revalFail.Outcome() == ui_d2d::AcrylicConfirmResult::RevalidationFailed);

            ui_d2d::AcrylicConfirmState revalOk([]() { return true; });
            revalOk.OnClick(ui_d2d::ConfirmFocusTarget::Confirm);
            CHECK(revalOk.Outcome() == ui_d2d::AcrylicConfirmResult::Confirmed);

            DialogRibbonOverlay ribbon;
            ribbon.setFavorites({R"(C:\alpha)", R"(C:\beta)", R"(C:\gamma)"});
            CHECK(ribbon.favoriteCount() == 3);
            for (auto a : {ui_d2d::ThemeAccent::Clay, ui_d2d::ThemeAccent::Blue}) {
                for (auto m : {ui_d2d::ThemeMode::Light, ui_d2d::ThemeMode::Dark}) {
                    ribbon.setTheme(a, m);
                    CHECK(ribbon.accent() == a && ribbon.mode() == m);
                }
            }
            ribbon.hide();
        }
    }

    // 9. DialogRibbonOverlay hitTestItem, mouse capture & click-dispatch regressions
    {
        HWND mockDlg = CreateWindowExW(0, L"#32770", L"Open", WS_POPUP | WS_VISIBLE,
                                       40, 40, 640, 400, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(mockDlg);
        SetActiveWindow(mockDlg);
        SetForegroundWindow(mockDlg);
        CHECK(GetActiveWindow() == mockDlg || GetForegroundWindow() == mockDlg);

        int quickJumpCalls = 0;
        int reverseJumpCalls = 0;
        int inlineSearchCalls = 0;
        std::vector<std::string> selectedFavs;

        DialogRibbonOverlay ribbon;
        ribbon.setFavorites({R"(C:\alpha)", R"(C:\beta)"});
        ribbon.setCallbacks({
            [&] { ++quickJumpCalls; },
            [&] { ++reverseJumpCalls; },
            [&] { ++inlineSearchCalls; },
            [&](const std::string& path) { selectedFavs.push_back(path); },
        });
        CHECK(DialogRibbonTestAccess::attachMockDialog(ribbon, mockDlg));
        SetActiveWindow(mockDlg);
        HWND ribbonHwnd = DialogRibbonTestAccess::hwnd(ribbon);
        CHECK(ribbonHwnd && IsWindow(ribbonHwnd));
        CHECK(DialogRibbonTestAccess::itemCount(ribbon) == 5);

        const LPARAM item0Lp = DialogRibbonTestAccess::itemCenterLParam(ribbon, 0);
        const LPARAM item1Lp = DialogRibbonTestAccess::itemCenterLParam(ribbon, 1);
        const LPARAM item2Lp = DialogRibbonTestAccess::itemCenterLParam(ribbon, 2);
        const LPARAM fav0Lp = DialogRibbonTestAccess::itemCenterLParam(ribbon, 3);
        const LPARAM blankLp = DialogRibbonTestAccess::blankLParam();
        CHECK(DialogRibbonTestAccess::hitTestItem(ribbon, item0Lp) == 0);
        CHECK(DialogRibbonTestAccess::hitTestItem(ribbon, item1Lp) == 1);
        CHECK(DialogRibbonTestAccess::hitTestItem(ribbon, fav0Lp) == 3);
        CHECK(DialogRibbonTestAccess::hitTestItem(ribbon, blankLp) == -1);

        // Test 1: Direct WM_LBUTTONDOWN + WM_LBUTTONUP with hoverIndex_ == -1 (zero prior WM_MOUSEMOVE)
        CHECK(DialogRibbonTestAccess::hoverIndex(ribbon) == -1);
        CHECK(DialogRibbonTestAccess::pressedIndex(ribbon) == -1);
        SendMessageW(ribbonHwnd, WM_LBUTTONDOWN, MK_LBUTTON, item0Lp);
        CHECK(DialogRibbonTestAccess::hoverIndex(ribbon) == 0);
        CHECK(DialogRibbonTestAccess::pressedIndex(ribbon) == 0);
        CHECK(GetCapture() == ribbonHwnd);
        SendMessageW(ribbonHwnd, WM_LBUTTONUP, 0, item0Lp);
        CHECK(GetCapture() != ribbonHwnd);
        CHECK(DialogRibbonTestAccess::pressedIndex(ribbon) == -1);
        CHECK(DialogRibbonTestAccess::hoverIndex(ribbon) == 0);
        CHECK(quickJumpCalls == 1 && reverseJumpCalls == 0 && inlineSearchCalls == 0 && selectedFavs.empty());

        // Direct click on favorite item from hoverIndex_ == -1 dispatches exact payload
        DialogRibbonTestAccess::setIndices(ribbon, -1, -1);
        SendMessageW(ribbonHwnd, WM_LBUTTONDOWN, MK_LBUTTON, fav0Lp);
        CHECK(DialogRibbonTestAccess::pressedIndex(ribbon) == 3 && GetCapture() == ribbonHwnd);
        SendMessageW(ribbonHwnd, WM_LBUTTONUP, 0, fav0Lp);
        CHECK(GetCapture() != ribbonHwnd && DialogRibbonTestAccess::pressedIndex(ribbon) == -1);
        CHECK(selectedFavs.size() == 1 && selectedFavs.front() == R"(C:\alpha)");

        // Test 2: WM_LBUTTONDOWN on item A followed by WM_LBUTTONUP on item B (or blank space) fires ZERO callbacks
        SendMessageW(ribbonHwnd, WM_LBUTTONDOWN, MK_LBUTTON, item0Lp);
        CHECK(DialogRibbonTestAccess::pressedIndex(ribbon) == 0 && GetCapture() == ribbonHwnd);
        SendMessageW(ribbonHwnd, WM_LBUTTONUP, 0, item1Lp);
        CHECK(GetCapture() != ribbonHwnd);
        CHECK(DialogRibbonTestAccess::pressedIndex(ribbon) == -1);
        CHECK(DialogRibbonTestAccess::hoverIndex(ribbon) == 1);
        CHECK(quickJumpCalls == 1 && reverseJumpCalls == 0 && inlineSearchCalls == 0 && selectedFavs.size() == 1);

        SendMessageW(ribbonHwnd, WM_LBUTTONDOWN, MK_LBUTTON, item1Lp);
        SendMessageW(ribbonHwnd, WM_MOUSEMOVE, MK_LBUTTON, item2Lp);
        CHECK(DialogRibbonTestAccess::hoverIndex(ribbon) == 2 && DialogRibbonTestAccess::pressedIndex(ribbon) == 1);
        CHECK(!DialogRibbonTestAccess::tooltipVisible(ribbon));
        SendMessageW(ribbonHwnd, WM_LBUTTONUP, 0, blankLp);
        CHECK(GetCapture() != ribbonHwnd && DialogRibbonTestAccess::pressedIndex(ribbon) == -1);
        CHECK(DialogRibbonTestAccess::hoverIndex(ribbon) == -1);
        CHECK(quickJumpCalls == 1 && reverseJumpCalls == 0 && inlineSearchCalls == 0 && selectedFavs.size() == 1);

        // Test 3: WM_LBUTTONDOWN on blank space does NOT acquire capture and fires ZERO callbacks
        SendMessageW(ribbonHwnd, WM_LBUTTONDOWN, MK_LBUTTON, blankLp);
        CHECK(GetCapture() != ribbonHwnd);
        CHECK(DialogRibbonTestAccess::hoverIndex(ribbon) == -1 && DialogRibbonTestAccess::pressedIndex(ribbon) == -1);
        SendMessageW(ribbonHwnd, WM_LBUTTONUP, 0, blankLp);
        CHECK(GetCapture() != ribbonHwnd);
        CHECK(quickJumpCalls == 1 && reverseJumpCalls == 0 && inlineSearchCalls == 0 && selectedFavs.size() == 1);

        // External capture loss, foreground gate, render() index clamp, and hide() capture release
        SendMessageW(ribbonHwnd, WM_LBUTTONDOWN, MK_LBUTTON, item1Lp);
        CHECK(DialogRibbonTestAccess::pressedIndex(ribbon) == 1 && GetCapture() == ribbonHwnd);
        ReleaseCapture();
        CHECK(DialogRibbonTestAccess::pressedIndex(ribbon) == -1);
        SendMessageW(ribbonHwnd, WM_LBUTTONUP, 0, item1Lp);
        CHECK(reverseJumpCalls == 0);

        HWND otherDlg = CreateWindowExW(0, L"#32770", L"Other", WS_POPUP | WS_VISIBLE,
                                        80, 80, 200, 150, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(otherDlg);
        SetActiveWindow(otherDlg);
        SendMessageW(ribbonHwnd, WM_LBUTTONDOWN, MK_LBUTTON, item0Lp);
        SendMessageW(ribbonHwnd, WM_LBUTTONUP, 0, item0Lp);
        CHECK(quickJumpCalls == 1);
        CHECK(DestroyWindow(otherDlg));
        SetActiveWindow(mockDlg);

        DialogRibbonTestAccess::setIndices(ribbon, 4, 4);
        ribbon.setFavorites({});
        CHECK(DialogRibbonTestAccess::render(ribbon) && DialogRibbonTestAccess::itemCount(ribbon) == 3);
        CHECK(DialogRibbonTestAccess::hoverIndex(ribbon) == -1 && DialogRibbonTestAccess::pressedIndex(ribbon) == -1);

        const LPARAM postShrinkItem0Lp = DialogRibbonTestAccess::itemCenterLParam(ribbon, 0);
        SendMessageW(ribbonHwnd, WM_LBUTTONDOWN, MK_LBUTTON, postShrinkItem0Lp);
        CHECK(GetCapture() == ribbonHwnd && DialogRibbonTestAccess::pressedIndex(ribbon) == 0);
        ribbon.hide();
        CHECK(GetCapture() != ribbonHwnd);
        CHECK(DialogRibbonTestAccess::pressedIndex(ribbon) == -1 && DialogRibbonTestAccess::hoverIndex(ribbon) == -1);
        // Use the rendered size on the isolated desktop, where foreground activation is unavailable.
        const UINT dpi = GetDpiForWindow(mockDlg);
        CHECK(dpi);
        const int narrowWidth = MulDiv(180, static_cast<int>(dpi), 96);
        CHECK(SetWindowPos(mockDlg, nullptr, 40, 40, narrowWidth, 300, SWP_NOZORDER | SWP_NOACTIVATE));
        HWND nameEdit = CreateWindowExW(0, L"EDIT", L"fixture.txt", WS_CHILD | WS_VISIBLE,
            8, 255, narrowWidth - 16, 32, mockDlg, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(nameEdit);
        ribbon.setFavorites({"C:/very-long-favorite-folder", "D:/another-long-favorite"});
        CHECK(DialogRibbonTestAccess::attachMockDialog(ribbon, mockDlg));
        CHECK(DialogRibbonTestAccess::itemCount(ribbon) == 3);
        RECT frame{}, editBox{}, measured{};
        CHECK(GetWindowRect(mockDlg, &frame) && GetWindowRect(nameEdit, &editBox));
        CHECK(GetWindowRect(DialogRibbonTestAccess::hwnd(ribbon), &measured));
        const int width = measured.right - measured.left, height = measured.bottom - measured.top;
        const RECT work{frame.left, frame.top - height - 80, frame.right, frame.bottom};
        int x{}, y{}, available{};
        CHECK(computeSafeRibbonPlacement(frame, work, static_cast<float>(dpi) / 96.f,
                                         width, height, "bottom-center", x, y, available));
        const RECT placed{x, y, x + width, y + height};
        RECT overlap{};
        CHECK(placed.bottom <= frame.top && !IntersectRect(&overlap, &placed, &editBox));
        ribbon.hide();
        CHECK(DestroyWindow(mockDlg));
    }

    std::cout << "file_dialog_tests PASSED (" << g_checks << " checks)\n";
    return 0;
}
