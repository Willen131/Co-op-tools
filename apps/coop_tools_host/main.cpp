// Purpose: Single-instance desktop host, tray and lifecycle routing
// Entry: wWinMain
// Layer: L5
// Thread: UI STA owns the pump and CommandBus
// Ownership: Stop producers before destroying modules and the hidden window
// License: GPL-3.0
#include "host.h"
#include <coop/PhysicalInput.h>
#include <coop/WindowIcon.h>
#ifdef COOP_HOST_HUD
#include <coop/ui_d2d/Acrylic.h>
#endif
#include <shellapi.h>
#include <shlobj.h>
#include <exdisp.h>
#include <uiautomation.h>
#include <wrl/client.h>
#pragma comment(lib,"oleaut32.lib")
#include <windowsx.h>
#include <imm.h>
#pragma comment(lib, "imm32.lib")
#include <algorithm>
#include <utility>
#include <wtsapi32.h>
#include <dbt.h>
#include <stdexcept>
#ifndef COOP_HOST_SANDBOX
#include "domains.inc"
#endif

#ifdef COOP_HOST_HAS_clipboard_input
namespace coop::clipboard_input { void SetPhraseLauncher(bool (*)() noexcept) noexcept; }
#endif
#ifdef COOP_HOST_HAS_search_omni
namespace coop::search_omni { void SetPreviewLauncher(bool (*)(std::wstring_view) noexcept) noexcept; }
#endif

namespace coop::host {
namespace {
using Microsoft::WRL::ComPtr;
std::wstring selectedFile(HWND front) {
    ComPtr<IShellWindows> windows;
    if (!front || FAILED(CoCreateInstance(CLSID_ShellWindows,nullptr,CLSCTX_LOCAL_SERVER,IID_PPV_ARGS(&windows)))) return {};
    wchar_t cls[64]{};
    GetClassNameW(front,cls,64);
    const bool desktop=!wcscmp(cls,L"Progman") || !wcscmp(cls,L"WorkerW");
    long count=1;
    if (!desktop && FAILED(windows->get_Count(&count))) return {};
    for (long i=0;i<count && i<128;++i) {
        ComPtr<IDispatch> item;
        VARIANT index{};
        if (desktop) {
            VARIANT root{};
            long handle{};
            index.vt=VT_I4;
            index.lVal=CSIDL_DESKTOP;
            if (windows->FindWindowSW(&index,&root,SWC_DESKTOP,&handle,SWFO_NEEDDISPATCH,&item)!=S_OK) continue;
        } else {
            index.vt=VT_I4;
            index.lVal=i;
            ComPtr<IWebBrowserApp> app;
            SHANDLE_PTR handle{};
            if (windows->Item(index,&item)!=S_OK || !item || FAILED(item.As(&app)) ||
                FAILED(app->get_HWND(&handle)) || reinterpret_cast<HWND>(handle)!=front) continue;
        }
        ComPtr<IServiceProvider> services;
        ComPtr<IShellBrowser> browser;
        ComPtr<IShellView> view;
        ComPtr<IFolderView2> folder;
        ComPtr<IShellItemArray> selection;
        ComPtr<IShellItem> file;
        HWND page{};
        if (!item || FAILED(item.As(&services)) ||
            FAILED(services->QueryService(SID_STopLevelBrowser,IID_PPV_ARGS(&browser))) ||
            FAILED(browser->QueryActiveShellView(&view)) || !view ||
            FAILED(view->GetWindow(&page)) || !IsWindowVisible(page) || FAILED(view.As(&folder)) ||
            FAILED(folder->GetSelection(FALSE,&selection)) || !selection ||
            FAILED(selection->GetItemAt(0,&file)) || !file) continue;
        PWSTR path=nullptr;
        if (SUCCEEDED(file->GetDisplayName(SIGDN_FILESYSPATH,&path)) && path) {
            std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> guard(path,CoTaskMemFree);
            if (front==GetForegroundWindow()) return path;
        }
    }
    return {};
}

// UIA reads the selection directly. No synthetic copy or clipboard ownership change.
std::wstring selectedText(HWND front) {
    if (!front) return {};
    ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation8,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&automation))) ||
        !automation) {
        if (FAILED(CoCreateInstance(CLSID_CUIAutomation,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&automation))) ||
            !automation) return {};
    }
    ComPtr<IUIAutomation2> automation2;
    if (SUCCEEDED(automation.As(&automation2)) && automation2) {
        (void)automation2->put_ConnectionTimeout(50);
        (void)automation2->put_TransactionTimeout(50);
    }
    ComPtr<IUIAutomationElement> element;
    ComPtr<IUIAutomationTextPattern> pattern;
    ComPtr<IUIAutomationTextRangeArray> ranges;
    ComPtr<IUIAutomationTextRange> range;
    BOOL password=TRUE;
    BSTR value=nullptr;
    if (FAILED(automation->GetFocusedElement(&element)) || !element ||
        FAILED(element->get_CurrentIsPassword(&password)) || password ||
        FAILED(element->GetCurrentPatternAs(UIA_TextPatternId,IID_PPV_ARGS(&pattern))) || !pattern ||
        FAILED(pattern->GetSelection(&ranges)) || !ranges || FAILED(ranges->GetElement(0,&range)) || !range ||
        FAILED(range->GetText(8192,&value)) || !value) return {};
    std::unique_ptr<OLECHAR,decltype(&SysFreeString)> guard(value,SysFreeString);
    if (front != GetForegroundWindow()) return {};
    std::wstring text(value, SysStringLen(value));
    if (!text.empty() && text.back() >= 0xD800 && text.back() <= 0xDBFF) text.pop_back();
    return text;
}
UniqueHandle create_instance_event(const std::wstring& fullName, bool& alreadyExists, bool& ownerOk) {
    alreadyExists = false;
    ownerOk = false;
    alignas(TOKEN_USER) BYTE tokenBytes[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    PSID userSid = nullptr;
    HANDLE rawToken{};
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) {
        UniqueHandle token(rawToken);
        DWORD bytes{};
        if (GetTokenInformation(token.get(), TokenUser, tokenBytes,
                                static_cast<DWORD>(sizeof(tokenBytes)), &bytes)) {
            userSid = reinterpret_cast<const TOKEN_USER*>(tokenBytes)->User.Sid;
        }
    }
    alignas(ACL) BYTE aclBytes[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
    auto* acl = reinterpret_cast<ACL*>(aclBytes);
    SECURITY_DESCRIPTOR sd{};
    SECURITY_ATTRIBUTES sa{sizeof(sa), &sd, FALSE};
    const bool secured = userSid &&
        InitializeAcl(acl, static_cast<DWORD>(sizeof(aclBytes)), ACL_REVISION) &&
        AddAccessAllowedAce(acl, ACL_REVISION, EVENT_ALL_ACCESS, userSid) &&
        InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) &&
        SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE) &&
        SetSecurityDescriptorControl(&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED);
    if (!secured) return UniqueHandle{};
    UniqueHandle wake(CreateEventW(&sa, FALSE, FALSE, fullName.c_str()));
    const DWORD err = GetLastError();
    if (!wake) return UniqueHandle{};
    alreadyExists = (err == ERROR_ALREADY_EXISTS);
    if (!alreadyExists) {
        ownerOk = true;
    } else {
        DWORD needed{};
        GetKernelObjectSecurity(wake.get(), OWNER_SECURITY_INFORMATION, nullptr, 0, &needed);
        if (needed && GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
            std::vector<BYTE> secBuf(needed);
            PSID ownerSid = nullptr;
            BOOL defaulted = FALSE;
            ownerOk = GetKernelObjectSecurity(wake.get(), OWNER_SECURITY_INFORMATION,
                                              secBuf.data(), needed, &needed) &&
                      GetSecurityDescriptorOwner(secBuf.data(), &ownerSid, &defaulted) &&
                      ownerSid && EqualSid(ownerSid, userSid);
        }
    }
    return wake;
}
}

#ifdef COOP_HOST_SANDBOX
constexpr bool isolated = true;
#else
constexpr bool isolated = false;
#endif
constexpr UINT tray_event = WM_APP + 10, restore = WM_APP + 11;
constexpr wchar_t title[] = L"Co-op Tools";
constexpr wchar_t closingProperty[] = L"CoopTools.Host.Closing";

struct ExitTiming {
    LARGE_INTEGER start{}, frequency{};
    ExitTiming() noexcept {
        if (GetEnvironmentVariableW(L"COOP_MEASURE_EXIT", nullptr, 0)) {
            QueryPerformanceCounter(&start);
            QueryPerformanceFrequency(&frequency);
        }
    }
    void mark(HWND window, const wchar_t* name) const noexcept {
        if (!frequency.QuadPart) return;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const auto us = (now.QuadPart - start.QuadPart) * 1'000'000 / frequency.QuadPart;
        SetPropW(window, name, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(us + 1)));
    }
};

struct Tray {
    NOTIFYICONDATAW identity{sizeof(identity)};
    bool installed{};
    bool legacy{};
    bool suppressClick{};

    void attach(HWND hwnd) noexcept {
        identity.hWnd = hwnd;
        identity.uID = 1;
        auto icon = identity;
        icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        icon.uCallbackMessage = tray_event;
        icon.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101));
        wcscpy_s(icon.szTip, title);
        // TaskbarCreated can also arrive on DPI changes with the old icon intact.
        installed = icon.hIcon && (Shell_NotifyIconW(NIM_MODIFY, &icon) ||
                                   Shell_NotifyIconW(NIM_ADD, &icon));
        if (!installed) {
            OutputDebugStringW(L"Co-op Tools: notification area unavailable.\n");
            return;
        }
        icon.uVersion = NOTIFYICON_VERSION_4;
        legacy = !Shell_NotifyIconW(NIM_SETVERSION, &icon);
    }
    void warn(const std::wstring& message, [[maybe_unused]] std::string_view key = {}) noexcept {
        if (message.empty() || isolated) return;
        OutputDebugStringW(message.c_str());
        OutputDebugStringW(L"\n");
#ifdef COOP_HOST_HUD
        ui_d2d::ToastOptions options;
        options.tone = ui_d2d::ToastTone::Warning;
        if (key.empty()) ui_d2d::ShowGlobalToast(message, options);
        else ui_d2d::ShowGlobalToastKey(key, options);
#endif
    }
    void detach() noexcept {
        auto old = identity;
        identity = {sizeof(identity)};
        installed = legacy = suppressClick = false;
        // A shell timeout can leave an icon behind even when the call failed.
        if (old.hWnd) Shell_NotifyIconW(NIM_DELETE, &old);
    }
    ~Tray() { detach(); }
};

struct Desktop {
    // Both CommandBus callbacks and the launcher run on the host STA.
    struct Workspace {
        static inline thread_local Desktop* owner{};
        Desktop* const target;
        explicit Workspace(Desktop* desktop) : target(desktop) {
            owner = desktop;
#ifdef COOP_HOST_HAS_window_gesture
            window_gesture::SetSuperPanelLauncher([]() noexcept {
                try { return owner && owner->show(View::SuperPanel); } catch (...) { return false; }
            });
#endif
#ifdef COOP_HOST_HAS_clipboard_input
            clipboard_input::SetPhraseLauncher([]() noexcept {
                try { return owner && owner->show(View::Phrases); } catch (...) { return false; }
            });
#endif
#ifdef COOP_HOST_HAS_search_omni
            search_omni::SetPreviewLauncher([](std::wstring_view path) noexcept {
                try { return owner && owner->show(View::QuickLook,path); } catch (...) { return false; }
            });
#endif
#ifdef COOP_HOST_OCR
            ocr_translate::SetWorkspaceLauncher([](std::wstring_view path) noexcept {
                if (!owner) return;
                try { owner->show(View::Ocr, path); }
                catch (...) { PostMessageW(owner->window, ipc_error, 3, 0); }
            });
#endif
        }
        ~Workspace() { detach(); }
        void detach() noexcept {
            if (owner != target) return;
            owner = nullptr;
#ifdef COOP_HOST_HAS_window_gesture
            window_gesture::SetSuperPanelLauncher(nullptr);
#endif
#ifdef COOP_HOST_HAS_clipboard_input
            clipboard_input::SetPhraseLauncher(nullptr);
#endif
#ifdef COOP_HOST_HAS_search_omni
            search_omni::SetPreviewLauncher(nullptr);
#endif
#ifdef COOP_HOST_OCR
            ocr_translate::SetWorkspaceLauncher(nullptr);
#endif
        }
    };
    HWND window;
    fs::path data;
    SettingsWatch settings;
    RuntimeSettings preferences;
    static constexpr UINT_PTR retrySettings = 0x484c;
    unsigned settingsFailures{};
    bool reportedConfirmation{};
    bool runtimeMissing{};
    std::optional<std::string> bindings, theme, runtimeBytes;
    std::string latestKeys;
    static constexpr UINT_PTR retryPublication = 0x484b;
    static constexpr UINT_PTR deferredPickerTimer = 0x484c;
    unsigned publicationFailures{};
    unsigned publicationRetries{};
    bool reportedConflict{};
    IdleReturn idle;
    Tray tray;
    CommandBus bus;
    Shell shell;
    Workspace workspace{this};
    Hotkeys keys;
    std::optional<Kernel> kernel;
    UINT taskbar{RegisterWindowMessageW(L"TaskbarCreated")};
    HPOWERNOTIFY saver{};
    bool sessions{}, exitRequested{}, closing{}, detached{};
    bool trayEcoQos{}, trayNeedsTrim{}, shellWarmupPending_{};
    size_t preparation{};

    void setTrayEcoQos(bool enabled) noexcept {
        if (trayEcoQos == enabled) return;
        if (setTrayEcoQoS(enabled)) trayEcoQos = enabled;
        else if (!enabled) trayEcoQos = false;
    }
    void wakeFromTrayIdle() noexcept {
        setTrayEcoQos(false);
        if (!shell.livePid()) trayNeedsTrim = true;
    }

    Desktop(HWND hwnd, const Paths& paths, const std::wstring& endpoint)
        : window(hwnd), data(paths.data), shell(hwnd, paths, endpoint), keys(hwnd, &shell) {
        if (register_apps(bus, paths.bin, hwnd) != Status::Ok) throw std::runtime_error("adapters");
#ifndef COOP_HOST_SANDBOX
        tray.attach(window);
        if (!settings.start(data)) tray.warn(L"无法监听设置目录，更改设置后请重启。");
#ifdef COOP_HOST_HUD
        ui_d2d::SetHudI18nDirectory((paths.bin/L"resources/i18n/hud").native());
        reload(appearance);
#endif
        auto failures = register_domains(bus, data);
        if (!failures.empty()) {
            OutputDebugStringW(failures.c_str());
            tray.warn(L"部分工具未能加载，请检查安装文件。");
        }
        bool business = false;
        for (const auto& tool : kTools)
            if (tool.id != ToolId::CliMcp && tool.id != ToolId::PhotoViewer && bus.Contains(tool.id))
                business = true;
        if (!business) tray.warn(L"此版本未加载业务模块，仅提供命令行和看图器启动入口。");
        reload(shortcuts | runtime);
#endif
        kernel.emplace(endpoint);
        if (!isolated) {
            sessions = WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION) != FALSE;
            saver = RegisterPowerSettingNotification(window, &GUID_POWER_SAVING_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);
            if (!sessions || !saver) tray.warn(L"部分会话或省电通知不可用。");
        }
    }
    void notifyKeys() {
        // Runtime-only updates must replay the live snapshot even if the file is stale.
        if (reportedConflict) shell.hotkeysChanged("hotkeys conflict " + latestKeys);
        else if (publicationFailures) shell.hotkeysChanged("hotkeys live " + latestKeys);
        else shell.hotkeysChanged();
    }
    void publishKeys(bool acknowledge = false) {
        auto next = keys.effective();
        const bool conflict = keys.hasConflict();
        const bool changed = next != latestKeys || conflict != reportedConflict;
        if (!acknowledge && !publicationFailures && !changed) return;
        if (acknowledge || changed) publicationRetries = 0;
        latestKeys = std::move(next);
        reportedConflict = conflict;
        KillTimer(window, retryPublication);
        if (!publish_shortcuts(data, latestKeys)) {
            if (!publicationFailures++) tray.warn(L"无法更新快捷键显示，请检查数据目录的写入权限。");
            switch (++publicationRetries) {
            case 1: SetTimer(window, retryPublication, 200, nullptr); break;
            case 2: SetTimer(window, retryPublication, 400, nullptr); break;
            case 3: SetTimer(window, retryPublication, 800, nullptr); break;
            }
        } else {
            publicationFailures = 0;
            publicationRetries = 0;
        }
        notifyKeys();
    }
    void refresh(bool force = false, bool retry = false) {
        if (closing || exitRequested) return;
        const bool wasDialog = keys.dialogActive();
        tray.warn(keys.refresh(force, retry));
        if (wasDialog && !keys.dialogActive() && bus.Contains(ToolId::DialogJump))
            (void)bus.Dispatch(Dismiss{ToolId::DialogJump});
        if (keys.refreshed() || (retry && publicationFailures)) publishKeys();
    }
    bool reload(unsigned changes, bool acknowledge = false) {
        if (closing || exitRequested) return false;
        bool applied = true;
        bool rebind = false;
        if (changes & runtime) {
            KillTimer(window, retrySettings);
            const auto file = data/L"runtime_settings.json";
            auto bytes = setting_bytes(file, 64 * 1024);
            const bool missing = bytes && bytes->empty() &&
                GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES &&
                GetLastError() == ERROR_FILE_NOT_FOUND;
            const bool unchanged = bytes && !settingsFailures && !reportedConfirmation &&
                (missing ? runtimeMissing : (!bytes->empty() && runtimeBytes && *runtimeBytes == *bytes));
            if (!unchanged) {
                auto next = missing ? std::optional<RuntimeSettings>{std::in_place}
                          : bytes ? RuntimeSettings::parse(*bytes) : std::nullopt;
                const RuntimeSettings before = preferences;
                const auto status = next ? preferences.update(bus, std::move(*next)) : Status::InvalidArgument;
                auto eligibilityChanged = [&] {
                    for (const auto& tool : kTools)
                        if (bus.Contains(tool.id) && before.allows(tool.key) != preferences.allows(tool.key)) return true;
                    if (bus.Contains(ToolId::DialogJump) &&
                        before.allows("dialog_jump.reverse") != preferences.allows("dialog_jump.reverse")) return true;
                    if (bus.Contains(ToolId::AudioCleanPaste) &&
                        before.allows("audio_clean_paste.audio") != preferences.allows("audio_clean_paste.audio")) return true;
                    return false;
                };
                rebind = eligibilityChanged();
                if (status == Status::Unsupported) {
                    if (!reportedConfirmation) tray.warn(L"当前端口工具仍要求在结束进程前确认。");
                    reportedConfirmation = true;
                    settingsFailures = 0;
                    runtimeBytes.reset();
                    runtimeMissing = false;
                    applied = false;
                } else if (status != Status::Ok) {
                    applied = false;
                    runtimeBytes.reset();
                    runtimeMissing = false;
                    if (++settingsFailures <= 3) SetTimer(window, retrySettings, 150, nullptr);
                    else if (settingsFailures == 4) tray.warn(L"无法应用运行设置，请检查配置文件。");
                } else {
                    reportedConfirmation = false;
                    settingsFailures = 0;
                    runtimeMissing = missing;
                    if (missing) runtimeBytes.reset();
                    else runtimeBytes = std::move(bytes);
                    if constexpr (!isolated) {
                        if (!idle.trayPending() && shell.livePid()) {
                            if (!before.allows("snip") && preferences.allows("snip") && bus.Contains(ToolId::Snip))
                                (void)bus.Dispatch(Summon{ToolId::Snip, "warmup"});
                            if (!before.allows("color_picker") && preferences.allows("color_picker") &&
                                bus.Contains(ToolId::ColorPicker))
                                (void)bus.Dispatch(Summon{ToolId::ColorPicker, "warm_shell"});
                        }
                    }
                    if (!((changes & shortcuts) || rebind)) notifyKeys();
                }
            }
        }
#ifdef COOP_HOST_HUD
        if (changes & appearance) {
            auto bytes = setting_bytes(data/L"appearance.txt", 512);
            if (bytes && theme != bytes) {
                ui_d2d::PublishAppearanceLine(bytes->empty() ? "clay light zh" : *bytes);
                theme = std::move(bytes);
            }
        }
#endif
        if ((changes & shortcuts) || rebind) {
            auto bytes = setting_bytes(data/L"hotkeys.ini", 1024 * 1024);
            if (!bytes) {
                tray.warn(L"无法读取快捷键设置，请检查文件大小和读取权限。");
                if (bindings && !rebind) return false;
            } else if (bindings == bytes && !rebind) {
                if (keys.registrationFailed() || publicationFailures) {
                    tray.warn(keys.refresh(false, true));
                    publishKeys(true);
                } else if (acknowledge) {
                    // A manual recheck must also confirm an unchanged healthy snapshot,
                    // and restore hotkeys.effective.json if it was removed externally.
                    if (GetFileAttributesW((data / L"hotkeys.effective.json").c_str()) == INVALID_FILE_ATTRIBUTES)
                        publishKeys(true);
                    else notifyKeys();
                }
                return applied;
            }
            const std::string_view ini = bytes ? std::string_view(*bytes)
                                       : bindings ? std::string_view(*bindings)
                                                  : std::string_view{};
            keys.install(bus, ini, preferences);
            if (bytes) bindings = std::move(bytes);
            tray.warn(keys.refresh());
            publishKeys(true);
        }
        return applied;
    }
    void start(bool background) {

        SetLastError(ERROR_SUCCESS);
        if (!SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this)) &&
            GetLastError() != ERROR_SUCCESS) throw std::runtime_error("window binding");
        kernel->start(window);
        std::error_code markerError;
        if (!background) show();
        else if (fs::is_regular_file(data/L"destroy_ui.flag", markerError)) {
            // Cold tray startup has no child to send shell_exit. Use the same
            // one-shot cleanup after warmups, subject to input and visibility.
            idle.trayStarted(GetTickCount64());
        } else shell.prewarm();
        // Explorer may have started while domain registration was pumping messages
        // before the window was bound. Later transitions use TaskbarCreated.
        if constexpr (!isolated) {
            if (!tray.installed) tray.attach(window);
        }
    }
    ~Desktop() { (void)shutdown(); }
    [[nodiscard]] Status shutdown() noexcept {
        if (!kernel) return Status::Ok;
        if (!detached) {
            setTrayEcoQos(false);
            const ExitTiming timing;
            closing = true;
            SetPropW(window, closingProperty, window);
            KillTimer(window, retrySettings);
            KillTimer(window, retryPublication);
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            keys.shutdown();
#ifdef COOP_HOST_HUD
            ui_d2d::AcrylicSurface::UnhookOutside();
#endif
            // Retry after a nested command returns. Never enter shell or worker
            // teardown while a module may still own a low-level hook.
            if (auto status = bus.Unhook(); status != Status::Ok) return status;
            for (auto stop : {Summon{ToolId::Spotlight, "stop"}, Summon{ToolId::Keycast, "stop"},
                              Summon{ToolId::TextExpander, "unhook"}})
                if (bus.Contains(stop.tool)) (void)bus.Dispatch(stop);
            timing.mark(window, L"CoopTools.Host.UnhookUs");
#ifdef COOP_HOST_HUD
            // DestroyWindow releases D2D resources and the appearance subscription.
            trayMenu.close();
#endif
            shell.requestStop();
            tray.detach();
            timing.mark(window, L"CoopTools.Host.TrayUs");
            if (std::exchange(sessions, false)) WTSUnRegisterSessionNotification(window);
            if (auto handle = std::exchange(saver, nullptr)) UnregisterPowerSettingNotification(handle);
            detached = true;
        }
        // Keep launchers and the instance reservation alive if the bus is busy.
        const auto status = bus.Shutdown();
        if (status != Status::Ok) return status;
        workspace.detach();
        settings.stop();
        kernel.reset();
        return Status::Ok;
    }
    bool show(View view = View::Home, std::wstring_view path = {}) {
        if (closing || exitRequested) return false;
        wakeFromTrayIdle();
        const auto tool = view_tool(view);
        const auto started = HotkeyDiag::now();
        HotkeyDiag::mark(Stage::show, tool);
        const bool shown = shell.show(view, path);
        HotkeyDiag::mark(Stage::signaled, tool, shown ? 0u : 1u, started);
        if (shown) {
            trayNeedsTrim = false;
            idle.shellOpened();
            std::error_code destroyUiError;
            if (shellWarmupPending_ && !fs::is_regular_file(data/L"destroy_ui.flag", destroyUiError)) {
                shellWarmupPending_ = false;
                if (preparation > 1) preparation = 1;
            }
        } else {
            tray.warn(L"无法启动同目录的 CoopTools_GpuiShell.exe。");
            if (trayNeedsTrim && !shell.livePid()) idle.request(GetTickCount64());
        }
        return shown;
    }
    void invoke(Summon cmd) {
        if (closing || exitRequested) return;
        wakeFromTrayIdle();
        idle.activity(GetTickCount64());
        struct TrayReturnGuard {
            Desktop& self;
            ~TrayReturnGuard() noexcept {
                if (self.trayNeedsTrim && !self.shell.livePid())
                    self.idle.request(GetTickCount64());
            }
        } returnGuard{*this};
        switch (cmd.tool) {
        case ToolId::MouseGesture:
            if (cmd.payload=="superpanel") { show(View::SuperPanel); return; }
            break;
        case ToolId::QuickLook: {
            auto path=selectedFile(GetForegroundWindow());
            if (!path.empty()) show(View::QuickLook,path);
            return;
        }
        case ToolId::Translate: show(View::Translate,selectedText(GetForegroundWindow())); return;
        case ToolId::TodoSync: show(View::TodoSync); return;
        case ToolId::Workspaces: show(View::Workspaces); return;
        case ToolId::LuaAutomation: show(View::LuaAutomation); return;
        case ToolId::PhotoViewer: show(View::PhotoViewer); return;
        case ToolId::FileLocksmith: show(View::FileLocksmith); return;
        case ToolId::Launcher: show(View::Launcher); return;
        case ToolId::Ocr: show(View::Ocr); return;
        case ToolId::TextExpander: show(View::Phrases); return;
        case ToolId::ContentSearch: show(View::Search); return;
        default: break;
        }
        if (cmd.tool == ToolId::FileSearch && cmd.payload.empty()) {
            if (bus.Contains(cmd.tool)) show(View::Search);
            else tray.warn(L"未加载搜索模块。");
            return;
        }
        const auto started = HotkeyDiag::now();
        HotkeyDiag::mark(Stage::dispatch, cmd.tool);
        auto status = preferences.dispatch(bus, cmd);
        HotkeyDiag::mark(Stage::dispatched, cmd.tool, static_cast<unsigned>(status), started);
        if (status == Status::Ok) {
            if (cmd.tool == ToolId::Clipboard) show(View::Clipboard);
        } else if (status == Status::Busy) tray.warn(L"请先结束当前操作。", "common.busy");
        else if (status == Status::NotRegistered) tray.warn(L"此工具未能加载，请检查安装文件。");
        else if (cmd.tool == ToolId::CliMcp) tray.warn(L"无法打开命令行帮助，请检查命令行工具是否已安装。");
        else if (cmd.tool == ToolId::DialogJump) tray.warn(L"请先打开文件对话框。", "toast.dialog.no_target");
        else if (cmd.tool == ToolId::Snip) tray.warn(L"无法截图，请解锁屏幕后重试。");
        else if (cmd.tool == ToolId::Clipboard) tray.warn(L"暂时无法打开剪贴板，请稍后再试。");
        else if (cmd.tool == ToolId::ColorPicker) tray.warn(L"无法打开取色器，请检查显示设备。");
        else if (cmd.tool == ToolId::Pin && status == Status::InvalidArgument)
            tray.warn(L"请先复制一张图片。", "toast.pin.empty_clipboard");
        else if (cmd.tool == ToolId::Pin) tray.warn(L"贴图未完成，请检查图片后重试。");
        else if (cmd.tool == ToolId::AudioCleanPaste)
            tray.warn(cmd.payload == "paste" ? L"未能粘贴，请检查剪贴板文本和目标窗口。"
                                             : L"无法切换音频输出，请检查可用设备。");
        else if (cmd.tool == ToolId::AwakeNightDimmer) tray.warn(L"未能切换保持唤醒，请检查电源设置。");
        else if (cmd.tool == ToolId::Spotlight) tray.warn(L"无法打开聚光灯，请检查显示设备。");
        else tray.warn(L"操作未完成，请从工具页面重试。");
    }
#ifdef COOP_HOST_HUD
    struct TrayMenu {
        struct Item { int id; std::wstring text; bool enabled; ui_d2d::IconId icon; };
        HWND hwnd{};
        Desktop* owner{};
        std::vector<Item> items;
        std::unique_ptr<ui_d2d::AcrylicSurface> surface;
        Microsoft::WRL::ComPtr<IDWriteFactory> write;
        ui_d2d::AppearanceSubscription subscription;
        ui_d2d::SvgIconCache icons;
        int hover{-1}, pressed{-1}, focus{-1};
        bool tracking{};
        static constexpr UINT appearanceChanged = WM_APP + 146;
        ~TrayMenu() { close(); }
        void close() noexcept { if (hwnd) DestroyWindow(hwnd); }

        bool open(Desktop& app) {
            using namespace ui_d2d;
            close();
            owner = &app;
            hover = pressed = focus = -1;
            tracking = false;
            items = {{101,ResolveHudText("tray.open"),true,IconId::NavHome}};
            auto add = [&](ToolId tool,std::wstring label,IconId icon) {
                items.push_back({static_cast<int>(tool),std::move(label),app.bus.Contains(tool),icon});
            };
            const auto lang = NormalizeHudLanguageCode(CurrentAppearance().language);
            static constexpr struct { std::string_view code; const wchar_t* name; } paletteNames[] = {
                {"zh", L"命令面板"}, {"zh-TW", L"命令面板"}, {"ja", L"コマンドパレット"},
                {"ko", L"명령 팔레트"}, {"ru", L"Палитра команд"}, {"pt-BR", L"Paleta de comandos"},
                {"es", L"Paleta de comandos"}, {"de", L"Befehlspalette"}, {"fr", L"Palette de commandes"},
                {"pl", L"Paleta poleceń"}, {"tr", L"Komut paleti"}, {"vi", L"Bảng lệnh"},
                {"it", L"Tavolozza comandi"}, {"id", L"Palet perintah"}, {"ar", L"لوحة الأوامر"}
            };
            std::wstring palette = L"Command Palette";
            for (const auto& entry : paletteNames) {
                if (entry.code == lang) { palette = entry.name; break; }
            }
            add(ToolId::Launcher,palette + L"  Ctrl+K",IconId::ToolCommandPalette);
            add(ToolId::FileSearch,ResolveHudText("tray.search"),IconId::ToolOmniSearch);
            add(ToolId::Snip,ResolveHudText("tray.snip"),IconId::ToolSnip);
            add(ToolId::Pin,ResolveHudText("viewer.pin"),IconId::ToolPin);
            add(ToolId::Ocr,ResolveHudText("viewer.ocr"),IconId::ToolOcr);
            add(ToolId::Clipboard,ResolveHudText("tray.clipboard"),IconId::ToolClipboard);
            add(ToolId::ColorPicker,ResolveHudText("tray.color"),IconId::ToolColorPicker);
            add(ToolId::AwakeNightDimmer,ResolveHudText("tray.awake"),IconId::ToolAwakeDimmer);
            add(ToolId::AudioCleanPaste,ResolveHudText("tray.audio"),IconId::ToolAudioSwitch);
            add(ToolId::CliMcp,ResolveHudText("tray.cli"),IconId::ToolCliMcp);
            items.push_back({102,ResolveHudText(app.keys.paused() ? "tray.resume" : "tray.pause"),true,IconId::ToolKeyRemap});
            items.push_back({103,ResolveHudText("tray.exit"),true,IconId::ActClose});
            WNDCLASSW cls{};
            cls.lpfnWndProc = proc;
            cls.hInstance = GetModuleHandleW(nullptr);
            cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            cls.lpszClassName = L"CoopTools.TrayMenu";
            if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
            POINT p{};
            GetCursorPos(&p);
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (!GetMonitorInfoW(MonitorFromPoint(p,MONITOR_DEFAULTTONEAREST),&monitor)) return false;
            surface = std::make_unique<AcrylicSurface>();
            hwnd = CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,cls.lpszClassName,title,WS_POPUP,
                p.x,p.y,1,1,nullptr,nullptr,cls.hInstance,this);
            if (!hwnd) { surface.reset(); return false; }
            const UINT rawDpi = GetDpiForWindow(hwnd);
            const int dpi = rawDpi ? static_cast<int>(rawDpi) : 96;
            const auto& r = monitor.rcWork;
            const int w = MulDiv(244,dpi,96), h = MulDiv(12+static_cast<int>(items.size())*34,dpi,96);
            if (w > r.right-r.left || h > r.bottom-r.top) { close(); return false; }
            SetWindowPos(hwnd,HWND_TOPMOST,std::clamp(p.x-w,r.left,r.right-w),std::clamp(p.y-h,r.top,r.bottom-h),
                         w,h,SWP_NOACTIVATE);
            if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(write.GetAddressOf()))) ||
                FAILED(surface->Initialize(hwnd,w,h,{CurrentThemeTokens().mode}))) {
                close();
                return false;
            }
            (void)icons.Initialize(surface->D2DFactory());
            subscription = SubscribeAppearanceWindow(hwnd,appearanceChanged);
            ShowWindow(hwnd,SW_SHOW);
            SetForegroundWindow(hwnd);
            SetFocus(hwnd);
            return true;
        }
        void paint() {
            using namespace ui_d2d;
            const auto& tokens = CurrentThemeTokens();
            const auto& mat = GetAcrylicMaterial(tokens);
            ID2D1RenderTarget* rt{};
            if (!surface || FAILED(surface->BeginDraw(&rt))) return;
            const UINT rawDpi = GetDpiForWindow(hwnd);
            const float dpi = static_cast<float>(rawDpi ? rawDpi : 96u);
            rt->SetDpi(dpi,dpi);
            rt->Clear(D2D1::ColorF(0u,0.f));
            auto extent = rt->GetSize();
            (void)DrawAcrylicPanel(rt,{0,0,extent.width,extent.height},mat,mat.cornerRadiusDip,nullptr,false,
                                   surface->ActiveTier()!=WindowsBackdropTier::Win11DwmAcrylic);
            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textBrush;
            (void)rt->CreateSolidColorBrush(mat.text,&textBrush);
            for (int i=0;i<static_cast<int>(items.size());++i) {
                float top = 6.f + i*34.f;
                if (i==1 || items[i].id==102)
                    (void)DrawAcrylicSeparator(rt,{8,top-0.5f,extent.width-8,top+0.5f},false,mat);
                GhostButtonSpec spec{};
                spec.focused = focus==i;
                spec.fontSizeDip = 13;
                using State = GhostButtonState;
                auto state = !items[i].enabled ? State::Disabled : hover!=i ? State::Normal :
                    pressed==i ? State::Pressed : State::Hovered;
                (void)DrawGhostIconButton(rt,write.Get(),nullptr,{6,top+1,extent.width-6,top+33},
                                          spec,mat,tokens,state);
                const auto color = items[i].enabled ? mat.text : mat.textMuted;
                (void)icons.DrawIcon(rt,items[i].icon,{18,top+9,34,top+25},color);
                Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
                if (textBrush && SUCCEEDED(CreateHudTextFormat(write.Get(),items[i].text,tokens.typography.uiFontFamily,
                    spec.fontSizeDip,DWRITE_FONT_WEIGHT_NORMAL,false,&format))) {
                    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                    textBrush->SetColor(color);
                    rt->DrawText(items[i].text.data(),static_cast<UINT32>(items[i].text.size()),format.Get(),
                        {46,top,extent.width-14,top+34},textBrush.Get(),D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }
            if (FAILED(surface->EndDraw())) PostMessageW(hwnd,WM_CLOSE,0,0);
        }
        void select(int i) {
            if (i<0 || i>=static_cast<int>(items.size()) || !items[i].enabled) return;
            const int id = items[i].id;
            if (id==103) { owner->requestExit(); return; }
            close();
            if (id==101) owner->show();
            else if (id==102) { owner->keys.pause(); owner->refresh(true); }
            else owner->invoke({static_cast<ToolId>(id)});
        }
        static LRESULT CALLBACK proc(HWND h,UINT msg,WPARAM wp,LPARAM lp) noexcept {
            if (msg==WM_NCCREATE) SetWindowLongPtrW(h,GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
            auto* self = reinterpret_cast<TrayMenu*>(GetWindowLongPtrW(h,GWLP_USERDATA));
            if (!self) return DefWindowProcW(h,msg,wp,lp);
            try {
                switch (msg) {
                case WM_ERASEBKGND: return 1;
                case WM_PAINT: {
                    PAINTSTRUCT ps{};
                    BeginPaint(h,&ps);
                    self->paint();
                    EndPaint(h,&ps);
                    return 0;
                }
                case appearanceChanged:
                    (void)self->surface->UpdateTheme({ui_d2d::CurrentThemeTokens().mode});
                    InvalidateRect(h,nullptr,FALSE);
                    return 0;
                case WM_ACTIVATE: if (LOWORD(wp)==WA_INACTIVE) PostMessageW(h,WM_CLOSE,0,0); break;
                case WM_KEYDOWN:
                    if (wp==VK_ESCAPE) self->close();
                    else if (wp==VK_RETURN || wp==VK_SPACE) self->select(self->focus);
                    else if (wp==VK_UP || wp==VK_DOWN || wp==VK_TAB) {
                        const int n = static_cast<int>(self->items.size());
                        if (n <= 0) return 0;
                        const int delta = wp==VK_UP || (wp==VK_TAB && GetKeyState(VK_SHIFT)<0) ? n-1 : 1;
                        if (self->focus<0 && delta!=1) self->focus=0;
                        for (int step = 0; step < n; ++step) {
                            self->focus = (self->focus + delta) % n;
                            if (self->items[self->focus].enabled) break;
                        }
                        InvalidateRect(h,nullptr,FALSE);
                    }
                    return 0;
                case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: {
                    const UINT rawDpi = GetDpiForWindow(h);
                    const int dpi = rawDpi ? static_cast<int>(rawDpi) : 96;
                    const int y = MulDiv(GET_Y_LPARAM(lp),96,dpi) - 6;
                    const int x = MulDiv(GET_X_LPARAM(lp),96,dpi);
                    int hit = (x<6 || x>=238 || y<0) ? -1 : y/34;
                    if (hit>=static_cast<int>(self->items.size())) hit=-1;
                    const int prevHover = std::exchange(self->hover, hit);
                    if (!self->tracking) {
                        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,h,0};
                        self->tracking = TrackMouseEvent(&track) != FALSE;
                    }
                    if (hit != prevHover || msg != WM_MOUSEMOVE) InvalidateRect(h,nullptr,FALSE);
                    if (msg==WM_LBUTTONDOWN) { self->pressed=hit; SetCapture(h); }
                    if (msg==WM_LBUTTONUP && GetCapture()==h) {
                        const int pressed=std::exchange(self->pressed, -1);
                        ReleaseCapture();
                        if (pressed==hit) self->select(hit);
                    }
                    return 0;
                }
                case WM_MOUSELEAVE:
                    self->tracking = false;
                    if (std::exchange(self->hover, -1) != -1) InvalidateRect(h,nullptr,FALSE);
                    return 0;
                case WM_CAPTURECHANGED:
                    if (std::exchange(self->pressed, -1) != -1) InvalidateRect(h,nullptr,FALSE);
                    return 0;
                case WM_NCDESTROY:
                    SetWindowLongPtrW(h,GWLP_USERDATA,0);
                    self->tracking = false;
                    self->subscription.Reset();
                    self->icons.Reset();
                    self->surface.reset();
                    self->write.Reset();
                    self->items.clear();
                    self->items.shrink_to_fit();
                    self->hwnd=nullptr;
                    break;
                }
            } catch (...) { self->close(); return 0; }
            return DefWindowProcW(h,msg,wp,lp);
        }
    } trayMenu;
#endif
    void requestExit() noexcept {
        exitRequested = true;
        SetPropW(window, closingProperty, window);
        PostQuitMessage(0);
    }
    void menu() {
        if (closing || exitRequested) return;
        wakeFromTrayIdle();
        idle.activity(GetTickCount64());
#ifdef COOP_HOST_HUD
        if (trayMenu.open(*this)) return;
#endif
        show(View::Tray);
    }
    void power(PowerState state) {
        if (bus.Dispatch(PowerStateChange{state}) != Status::Ok) tray.warn(L"未能通知所有模块电源状态。");
    }
    bool trayQuiet() noexcept {
        // Tools may own top-level windows on other UI threads.
        return !kernel->deferUntilIdle() && EnumWindows([](HWND w, LPARAM) -> BOOL {
            DWORD pid{};
            GetWindowThreadProcessId(w, &pid);
            return pid != GetCurrentProcessId() || !IsWindowVisible(w);
        }, 0);
    }
    void settle() {
        // Only the outer pump can enter here, after destruction and nested dialogs unwind.
        const bool trayIdleEligible = idle.trayPending() || (trayNeedsTrim && !shell.livePid());
        if (trayIdleEligible) {
            if (!trayQuiet()) return;
        } else if (!EnumThreadWindows(GetCurrentThreadId(), [](HWND w, LPARAM) -> BOOL {
                return !IsWindowVisible(w);
            }, 0)) return;
        if (bus.Dispatch(TrimMemory{TrimLevel::Idle}) != Status::Ok) return;
#ifdef COOP_HOST_HUD
        ui_d2d::TrimGraphicsMemory();
        if (trayQuiet() && !HIWORD(GetQueueStatus(QS_INPUT | QS_HOTKEY))) {
            auto& hud = ui_d2d::GlobalToastHud();
            if (hud.Hwnd() && !hud.IsVisible() && !hud.HasActiveTimer()) hud.Shutdown();
        }
#endif
        (void)reclaimFreeBlocks();
        // Only a cold tray start, shell exit, or shell-less tool return permits a
        // process-local trim. A visible tool defers it until dismissal.
        if (!trayIdleEligible || !trayQuiet()) return;
        // Module cleanup may take long enough for fresh input to arrive.
        if (HIWORD(GetQueueStatus(QS_INPUT | QS_HOTKEY))) {
            idle.activity(GetTickCount64());
            return;
        }
        const bool takeTray = idle.trayPending() ? idle.takeTrayReturn() : trayNeedsTrim;
        if (!takeTray) return;
        trayNeedsTrim = false;
        (void)trimTrayWorkingSet();
        setTrayEcoQos(true);
    }
    // Module entry points own STA windows. Submit just one job per empty
    // pump turn. Search and capture do the actual work on their own workers.
    static constexpr Summon warmups[]{
        {ToolId::FileSearch, "serve"}, {ToolId::Snip, "warmup"}, {ToolId::ColorPicker, "warmup"}};
    bool preparing() const noexcept { return !isolated && preparation < std::size(warmups); }
    void prepare() {
        auto cmd = warmups[preparation++];
        // A tray-only or destroy-on-close launch needs the search broker, but
        // creating a GPU device here leaves driver workers active without a
        // visible surface and triggers delayed DWM/DXGI kernel rundown ticks.
        std::error_code destroyUiError;
        const bool destroyUi = fs::is_regular_file(data/L"destroy_ui.flag", destroyUiError);
        if ((idle.trayPending() || destroyUi) && cmd.payload == "warmup") {
            if (idle.trayPending() && !destroyUi) shellWarmupPending_ = true;
            return;
        }
        // A shell-backed session can stage the hidden Picker on this pump turn.
        // The destroy-on-close tray above must never start the graphics driver here.
        if (cmd.tool == ToolId::ColorPicker) cmd.payload = "warm_shell";
        if (!bus.Contains(cmd.tool) || !preferences.allows(FindTool(cmd.tool)->key)) return;
        const auto started = HotkeyDiag::now();
        auto status = bus.Dispatch(cmd);
        HotkeyDiag::mark(Stage::dispatched, cmd.tool, static_cast<unsigned>(status), started);
        if (status != Status::Ok) OutputDebugStringA("Co-op Tools: module warmup unavailable.\n");
    }
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == taskbar && taskbar && !isolated) { tray.attach(window); return 0; }
        switch (msg) {
#ifdef COOP_HOST_HUD
        case WM_SETTINGCHANGE:
            if (lp && wp != SPI_SETHIGHCONTRAST &&
                CompareStringOrdinal(reinterpret_cast<LPCWSTR>(lp), -1,
                                     L"ImmersiveColorSet", -1, TRUE) != CSTR_EQUAL) {
                break;
            }
            [[fallthrough]];
        case WM_THEMECHANGED:
            ui_d2d::RefreshSystemThemeIfNeeded();
            break;
#endif
        case restore: show(); return 0;
        case settings_reload: {
            if (isolated) return false;
            wakeFromTrayIdle();
            idle.activity(GetTickCount64());
            const bool ok = reload(runtime | shortcuts, true);
            if (trayNeedsTrim && !shell.livePid()) idle.request(GetTickCount64());
            return ok;
        }
        case WM_TIMER:
            if (wp == retrySettings) {
                reload(runtime);
                return 0;
            }
            if (wp == retryPublication) {
                KillTimer(window, retryPublication);
                if (publicationFailures) publishKeys();
                return 0;
            }
            if (wp == deferredPickerTimer) {
                KillTimer(window, deferredPickerTimer);
                if (const auto slot = keys.takeDeferredPicker()) {
                    if (auto cmd = keys.lookup(slot, false)) invoke(*cmd);
                }
                return 0;
            }
            break;
        case frame_ready:
            wakeFromTrayIdle();
            idle.activity(GetTickCount64());
            if (kernel->dispatch(bus, &preferences, isolated ? nullptr : &shell) ||
                (trayNeedsTrim && !shell.livePid())) {
                idle.request(GetTickCount64());
            }
            return 0;
        case frame_idle:
            if (idle.trayPending() || (trayNeedsTrim && !shell.livePid())) idle.request(GetTickCount64());
            return 0;
        case shell_exit: {
            const auto outcome = shell.exited(static_cast<DWORD>(wp));
            if (outcome == ShellExit::Stale) return 0;
            trayNeedsTrim = false;
            if (preparation >= std::size(warmups)) shellWarmupPending_ = true;
            idle.shellClosed(GetTickCount64());
            if (outcome == ShellExit::Failed) {
                tray.warn(L"主界面异常退出，可从托盘重新打开。");
                idle.activity(GetTickCount64());
            }
            return 0;
        }
        case ipc_error:
            tray.warn(wp == 3 ? L"无法启动主界面，请检查程序目录后重试。" : wp == 2 ? L"主界面未连接事件管道，无法切换视图。请检查界面版本。"
                              : L"本地通信中断，请重启 Co-op Tools。");
            return 0;
        case tray_event: {
            const auto event = LOWORD(lp);
            if (event == WM_CONTEXTMENU || (tray.legacy && event == WM_RBUTTONUP)) menu();
            else if (event == WM_LBUTTONDBLCLK) {
                tray.suppressClick = true;
                show();
            } else if (event == WM_LBUTTONDOWN) tray.suppressClick = false;
            else if (event == NIN_KEYSELECT) show(View::Tray);
            else if (event == NIN_SELECT || (tray.legacy && event == WM_LBUTTONUP)) {
                if (!std::exchange(tray.suppressClick,false)) show(View::Tray);
            }
            return 0;
        }
        case WM_HOTKEY: case key_pressed:
            if (msg == key_pressed && lp && reinterpret_cast<HWND>(lp) != GetForegroundWindow()) return 0;
            if (msg == WM_HOTKEY && keys.isColorPicker(wp) &&
                GetEnvironmentVariableW(L"COOP_PICKER_DIAG", nullptr, 0) > 0 &&
                keys.deferPickerUntilCtrlUp(wp)) {
                SetTimer(window, deferredPickerTimer, 100, nullptr);
                return 0;
            }
            if (auto cmd = keys.lookup(wp, msg == key_pressed)) invoke(*cmd);
            return 0;
        case deferred_picker:
            KillTimer(window, deferredPickerTimer);
            if (auto cmd = keys.lookup(wp, false)) invoke(*cmd);
            return 0;
        case input_changed: case WM_DISPLAYCHANGE:
            if (msg == input_changed && wp == EVENT_SYSTEM_FOREGROUND && HotkeyDiag::enabled())
                HotkeyDiag::queued(Stage::foreground, ToolId::Invalid, static_cast<DWORD>(lp));
            if (!isolated) refresh(false, msg == input_changed && wp == EVENT_SYSTEM_FOREGROUND);
            return 0;
        case WM_DEVICECHANGE:
            if (wp == DBT_DEVNODES_CHANGED || wp == DBT_DEVICEREMOVECOMPLETE) {
                if (!isolated) refresh(true);
                (void)bus.Dispatch(TrimMemory{TrimLevel::Idle});
            }
            return TRUE;
        case WM_WTSSESSION_CHANGE:
            if (wp == WTS_SESSION_LOCK || wp == WTS_REMOTE_DISCONNECT || wp == WTS_CONSOLE_DISCONNECT) {
                keys.lock(true);
                power(PowerState::Suspend);
            } else if (wp == WTS_SESSION_UNLOCK || wp == WTS_REMOTE_CONNECT || wp == WTS_CONSOLE_CONNECT) {
                keys.lock(false);
                power(PowerState::Resume);
            }
            if (!isolated) refresh(true);
            return 0;
        case WM_POWERBROADCAST:
            if (wp == PBT_APMSUSPEND) {
                keys.suspend(true);
                if (!isolated) refresh(true);
                power(PowerState::Suspend);
                (void)bus.Dispatch(TrimMemory{TrimLevel::Pressure});
                (void)reclaimFreeBlocks();
            } else if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
                keys.suspend(false);
                power(PowerState::Resume);
                if (!isolated) refresh(true);
            } else if (wp == PBT_POWERSETTINGCHANGE && lp) {
                auto* setting = reinterpret_cast<const POWERBROADCAST_SETTING*>(lp);
                if (setting->PowerSetting == GUID_POWER_SAVING_STATUS && setting->DataLength == sizeof(DWORD))
                    power(setting->Data[0] ? PowerState::BatterySaver : PowerState::Normal);
            }
            return TRUE;
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION: if (wp) requestExit(); return 0;
        case WM_CLOSE: requestExit(); return 0;
        }
        return DefWindowProcW(window, msg, wp, lp);
    }
};
LRESULT CALLBACK route(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    if (msg == WM_CREATE || msg == WM_DPICHANGED) coop::ApplyWindowIcons(hwnd);
    auto* app = reinterpret_cast<Desktop*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!app) return DefWindowProcW(hwnd, msg, wp, lp);
    try { return app->message(msg, wp, lp); }
    catch (...) { app->tray.warn(L"宿主操作失败。"); return 0; }
}
int run(HINSTANCE instance, std::wstring_view args) {
#ifndef COOP_HOST_SANDBOX
    constexpr std::wstring_view stPrefix=L"--st01-physical-input=";
    if(args.starts_with(stPrefix)) {
        // Four inherited launch identities only; no target PID, HWND, key or path.
        ULONG_PTR fields[4]{};
        auto values=args.substr(stPrefix.size());
        for(size_t i=0;i<4;++i) {
            const auto pos=values.find(L',');
            if((i==3)!=(pos==values.npos)) return 2;
            const auto part=values.substr(0,pos);
            if(part.empty() || part.front()==L'0' || part.size()>20) return 2;
            for(auto ch:part) {
                if(ch<L'0' || ch>L'9' || fields[i]>(~ULONG_PTR(0)-ULONG_PTR(ch-L'0'))/10) return 2;
                fields[i]=fields[i]*10+ULONG_PTR(ch-L'0');
            }
            if(i<3) values.remove_prefix(pos+1);
        }
        if(fields[3]>MAXDWORD) return 2;
        const auto parent=reinterpret_cast<HANDLE>(fields[0]);
        auto& r=coop::physical_input::receiver;
        if(!coop::physical_input::st01::attach(r.st01Scope,parent,reinterpret_cast<HANDLE>(fields[1]),
                reinterpret_cast<HANDLE>(fields[2]),DWORD(fields[3]))) return 2;
#ifdef COOP_HOST_HAS_dev_inspector
        if(!coop::dev_inspector::BindSt01PickerScope(parent,reinterpret_cast<HANDLE>(fields[1]),
                reinterpret_cast<HANDLE>(fields[2]))) return 2;
#endif
        r.parent=parent;r.pid=GetProcessId(parent);r.verifierThread=DWORD(fields[3]);
        args=L"--tray";
    }
#ifdef COOP_HOST_HAS_dev_inspector
    constexpr std::wstring_view pickerPrefix=L"--wu02-picker-input=";
    if (args.starts_with(pickerPrefix)) {
        // New opt-in only for the native WU02 picker fixture; ordinary physical
        // tickets and ST01 launch formats remain restricted to their original fields.
        auto part=args.substr(pickerPrefix.size());
        ULONG_PTR v[5]{};
        for (size_t i=0;i<5;++i) {
            const auto pos=part.find(L',');
            if ((i==4)!=(pos==part.npos)) return 2;
            const auto word=part.substr(0,pos);
            if (word.empty() || word.front()==L'0' || word.size()>20) return 2;
            for (const auto ch:word) {
                if (ch<L'0' || ch>L'9' || v[i]>(~ULONG_PTR(0)-ULONG_PTR(ch-L'0'))/10) return 2;
                v[i]=v[i]*10+ULONG_PTR(ch-L'0');
            }
            if (i<4) part.remove_prefix(pos+1);
        }
        if (v[2]>MAXDWORD) return 2;
        const auto parent=reinterpret_cast<HANDLE>(v[0]), inner=reinterpret_cast<HANDLE>(v[1]);
        if (!coop::dev_inspector::BindPickerScope(parent,inner,reinterpret_cast<HANDLE>(v[3]),
                reinterpret_cast<HANDLE>(v[4])) || !coop::physical_input::attach(parent,inner,DWORD(v[2]))) return 2;
        args=L"--tray";
    }
#endif
    constexpr std::wstring_view prefix=L"--physical-input=";
    if (args.starts_with(prefix)) {
        unsigned long long parent{}, job{};
        DWORD thread{};
        wchar_t extra{};
        if (swscanf_s(args.data()+prefix.size(),L"%llu,%llu,%lu%c",&parent,&job,&thread,&extra,1u)!=3 ||
            !coop::physical_input::attach(reinterpret_cast<HANDLE>(parent),reinterpret_cast<HANDLE>(job),thread)) return 2;
        args=L"--tray";
    }
#endif
    std::wstring name = L"CoopTools.Host.v1", endpoint = L"Kernel.v1";
    if (isolated) {
        if (args.empty() || args.size() > 10 || args.find_first_not_of(L"0123456789") != args.npos)
            return 2;
        name += L".Test." + std::wstring(args);
        endpoint += L".Test." + std::wstring(args);
    } else if (!args.empty() && args != L"--tray" && args != L"--verify-portable") return 2;
#ifndef COOP_HOST_SANDBOX
    if (args == L"--verify-portable")
#endif
    {
        wchar_t module[32768]{};
        if (!GetModuleFileNameW(nullptr, module, 32768) ||
            !fs::is_regular_file(fs::path(module).parent_path()/L"portable.flag")) return 3;
        if (!isolated) {
            auto paths = locations();
            return paths.portable && paths.data == paths.bin/L"data" &&
                   LoadIconW(instance, MAKEINTRESOURCEW(101)) && GetACP() == CP_UTF8 &&
                   AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(),
                                                DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) ? 0 : 4;
        }
    }
    bool alreadyExists = false, ownerOk = true;
    UniqueHandle wake;
    const auto deadline = GetTickCount64() + 3000;
    bool missingWindow = false;
    for (;;) {
        wake = create_instance_event(L"Local\\" + name, alreadyExists, ownerOk);
        if (!wake) throw std::runtime_error("instance");
        if (!alreadyExists) break;
        if (!ownerOk) return 5;
        HWND previous = FindWindowW(name.c_str(), title);
        if ((!previous && missingWindow) ||
            (previous && GetPropW(previous, closingProperty) != previous && IsWindow(previous)))
            return (args == L"--tray" || SetEvent(wake.get())) ? 0 : 5;
        missingWindow = !previous;
        // A closing host cannot service another wake. Drop our reference before
        // waiting, otherwise it keeps the reservation alive beyond kernel teardown.
        wake.reset();
        if (GetTickCount64() >= deadline) return 5;
        DWORD pid{};
        if (previous) GetWindowThreadProcessId(previous, &pid);
        UniqueHandle retiring(pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr);
        if (retiring) WaitForSingleObject(retiring.get(), 50);
        else Sleep(10); // Window creation/destruction raced the event lookup.
    }
    auto paths = locations();
    if (paths.portable && !install_crash_capture(paths))
        OutputDebugStringW(L"Co-op Tools: local crash capture unavailable.\n");
    WNDCLASSW cls{};
    cls.lpfnWndProc = route;
    cls.lpszClassName = name.c_str();
    cls.hInstance = instance;
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    if (!RegisterClassW(&cls)) throw std::runtime_error("window class");
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, name.c_str(), title, WS_POPUP, 0,0,0,0,
                                nullptr, nullptr, instance, nullptr);
    if (!hwnd) throw std::runtime_error("window");
    struct WindowGuard {
        HWND h;
        ~WindowGuard() {
            if (h) {
                RemovePropW(h, closingProperty);
                DestroyWindow(h);
            }
        }
    } windowGuard{hwnd};
    // Only the hidden controller has no input. Capture annotation editors
    // on this STA must still be able to restore their default context.
    ImmAssociateContextEx(hwnd, nullptr, 0);
    int result = 0;
    {
#ifdef COOP_HOST_HUD
        struct Hud {
            // AcrylicToastHud::Show starts its worker on first use.
            ~Hud() { ui_d2d::GlobalToastHud().Shutdown(); }
        } hud;
#endif
        HotkeyDiag diagnostics(paths);
        Desktop app(hwnd, paths, endpoint);
        app.start(args == L"--tray");
        while (!app.exitRequested) {
            auto& stScope=physical_input::receiver.st01Scope;
            const auto signals=physical_input::st01::waitSet(stScope.enabled?stScope.owner:nullptr,wake.get(),app.settings.signal());
            const DWORD timeout = app.preparing() ? 0 : app.idle.timeout(GetTickCount64());
            DWORD ready = MsgWaitForMultipleObjectsEx(signals.count, signals.signals.data(), timeout,
                                                     QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (ready == WAIT_FAILED) { result = 6; break; }
            // A Job query handle also keeps the Job alive. Do not depend on
            // last-handle-close: owner death wakes this pump; normal shutdown
            // tears down our child, but a failed fixture never returns success.
            if(signals.hasOwner && ready==WAIT_OBJECT_0) {stScope.failed=true;result=125;break;}
            if (ready == WAIT_TIMEOUT) {
                if (app.preparing()) { app.prepare(); continue; }
                if (app.idle.consume(GetTickCount64())) app.settle();
                continue;
            }
            if (ready == WAIT_OBJECT_0+signals.wakeIndex) PostMessageW(hwnd, restore, 0, 0);
            if (signals.hasSettings && ready == WAIT_OBJECT_0+signals.settingsIndex) {
                auto changes = app.settings.consume();
                if (!app.settings.signal()) app.tray.warn(L"设置监听已中断，请重启以应用新设置。");
                if (changes & (runtime | shortcuts)) app.idle.activity(GetTickCount64());
                if (changes) app.reload(changes);
            }
            MSG msg{};
            if (!PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) continue;
            if (app.exitRequested) break;
            if (msg.message == WM_QUIT) { result = static_cast<int>(msg.wParam); break; }
            TranslateMessage(&msg);
            const auto started = HotkeyDiag::now();
            DispatchMessageW(&msg);
            if (app.exitRequested) break;
            // Handles Esc, mouse dismissal and WM_CLOSE across tool modules.
            if (msg.hwnd && msg.hwnd != hwnd && !IsWindow(msg.hwnd)) {
                HotkeyDiag::mark(Stage::dismissed, ToolId::Invalid, 0, started);
                // DestroyWindow can restore the foreground before our queued
                // WinEvent runs. Re-sample now, retaining all normal yield rules.
                if (app.keys.awaitingForeground()) route(hwnd, input_changed, 0, 0);
                app.idle.request(GetTickCount64());
            }
        }
        if (app.shutdown() == Status::Ok) wake.reset();
    }
    return result;
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    (void)SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    struct MainApartment {
        HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        ~MainApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment;
    if (FAILED(apartment.result)) return 1;
    int result = 1;
#ifdef COOP_HOST_HUD
    bool interactive = false;
#endif
    try {
        int count{};
        auto argv = CommandLineToArgvW(GetCommandLineW(), &count);
        std::unique_ptr<void, decltype(&LocalFree)> owner(argv, LocalFree);
#ifdef COOP_HOST_HUD
        interactive = argv && count == 1;
#endif
        result = !argv || count > 2 ? 2 : coop::host::run(instance, count == 2 ? argv[1] : L"");
    }
    catch (...) {
        if (!coop::host::isolated) {
            constexpr wchar_t error[] = L"启动失败，请检查数据目录和内核管道。";
            OutputDebugStringW(error);
#ifdef COOP_HOST_HUD
            if (interactive) {
                // The main pump could not start. Only service the short, non-activating HUD.
                auto& hud = coop::ui_d2d::GlobalToastHud();
                coop::ui_d2d::ToastOptions options;
                options.tone = coop::ui_d2d::ToastTone::Error;
                if (hud.Initialize(instance) && hud.Show(error, options)) {
                    const auto deadline = GetTickCount64() + 2000;
                    while (hud.IsVisible()) {
                        const auto now = GetTickCount64();
                        if (now >= deadline || MsgWaitForMultipleObjectsEx(0, nullptr,
                            static_cast<DWORD>(deadline-now), QS_ALLINPUT, MWMO_INPUTAVAILABLE) != WAIT_OBJECT_0)
                            break;
                        MSG msg{};
                        if (!PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) continue;
                        if (msg.message == WM_QUIT) break;
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }
                }
                hud.Shutdown();
            }
#endif
        }
    }
    return result;
}
