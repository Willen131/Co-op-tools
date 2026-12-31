// Purpose: Physical-pixel selection, DWM snapping, editing and async capture
// Entry: Overlay::open
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#include "Overlay.h"
#include "Backend.h"
#include "SnapWindows.h"
#include "Export.h"
#include <dwmapi.h>
#include <shlobj.h>
#include <atomic>
#include <imm.h>
#include <roapi.h>
#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>
#include <utility>
#include <stdexcept>
namespace coop::capture_snip {
namespace {
constexpr UINT ready = captureReadyMessage;
constexpr wchar_t name[] = L"CoopTools.CaptureSnip";
constexpr UINT appearanceChanged = WM_APP + 0x317;
constexpr UINT_PTR initialHintTimer = 0x534f;
RECT box(POINT a, POINT b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x) + 1, std::max(a.y, b.y) + 1};
}
POINT constrain(POINT a, POINT b, Tool tool) {
    if (GetKeyState(VK_SHIFT) >= 0)
        return b;
    int dx = b.x - a.x, dy = b.y - a.y;
    if (tool == Tool::Rectangle || tool == Tool::Ellipse) {
        int s = std::max(std::abs(dx), std::abs(dy));
        return {a.x + (dx < 0 ? -s : s), a.y + (dy < 0 ? -s : s)};
    }
    if (tool == Tool::Line || tool == Tool::Arrow) {
        if (std::abs(dx) < std::abs(dy))
            b.x = a.x;
        else
            b.y = a.y;
    }
    return b;
}
// A point probe stops at the first real hit in native Z order, before show.
// The full list is collected after foreground into local storage; a failed
// enumeration never leaves a partial list in the overlay.
struct SnapCollection {
    HWND overlay{}, shell{};
    RECT desktop{};
    std::optional<POINT> point;
    std::optional<std::pair<HWND, RECT>> hit;
    std::vector<RECT> windows;
    std::vector<HWND> roots;
};
BOOL CALLBACK collect(HWND w, LPARAM param) {
    auto &list = *reinterpret_cast<SnapCollection *>(param);
    if (auto r = freezeSnapWindow(w, list.overlay, list.shell, list.desktop, NativeSnapQuery{},
                                  list.point ? &*list.point : nullptr)) {
        if (list.point) {
            list.hit.emplace(w, *r);
            return FALSE; // Intentional short-circuit, distinct from partial/failure below.
        }
        try {
            list.windows.push_back(*r);
            try { list.roots.push_back(w); }
            catch (...) { list.windows.pop_back(); throw; }
        } catch (...) { return FALSE; }
    }
    return TRUE;
}
std::optional<Overlay::SnapProbe> probeSnapWindow(HWND overlay, RECT desktop, POINT point, CaptureTrace trace) {
    CaptureSpan query(trace, "ui.enumerate.hit");
    SnapCollection list{overlay, GetShellWindow(), desktop, point};
    const BOOL complete = EnumWindows(collect, reinterpret_cast<LPARAM>(&list));
    if (!complete && !list.hit) {
        query.hr = E_FAIL;
        return {};
    }
    return Overlay::SnapProbe{point, std::move(list.hit)};
}
} // namespace
bool Overlay::ensureScreenPixels() {
    if (screen.hasPixels()) return true;
    if (unreadFrame) {
        Image pixels(screen.w, screen.h);
        if (unreadFrame->readPixels(pixels, trace)) {
            screen = std::move(pixels);
            unreadFrame.reset();
            return true;
        }
    }
    // Never recapture the now-visible overlay or expose incomplete pixels.
    return false;
}
bool Overlay::sampleColor(POINT point, Pixel &pixel) {
    const RECT bounds = screen.bounds();
    if (!PtInRect(&bounds, point)) return false;
    if (unreadFrame && unreadFrame->readTexel(point, screen, trace)) {
        pixel = unreadFrame->probePixel;
        return true;
    }
    if (!ensureScreenPixels()) return false;
    pixel = screen.row(point.y)[point.x];
    return true;
}
bool Overlay::cropSelection() {
    if (!ensureScreenPixels()) {
        feedback("common.failed", ui::ToastTone::Error);
        close();
        return false;
    }
    crop = screen.crop(selection);
    return true;
}
RECT Overlay::snap(POINT p, bool usePrepared) {
    // Descend only through the frontmost hit, never through an occluded sibling.
    auto descend = [&](RECT r, HWND parent) {
        int depth = 0;
        for (int n = 0; parent && depth < snapDepth && n < 32; ++n) {
            // Enumerate the native siblings in Z order without activating them
            // or sending hit-test messages into another process. Cap churn if
            // windows are reparented while the frozen desktop is being edited.
            HWND child = GetWindow(parent, GW_CHILD);
            RECT bounds{};
            bool hit = false;
            for (int k = 0; child && k < 512; ++k, child = GetWindow(child, GW_HWNDNEXT)) {
                if (!(GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE) ||
                    (GetWindowLongPtrW(child, GWL_EXSTYLE) & WS_EX_TRANSPARENT) ||
                    !GetWindowRect(child, &bounds)) continue;
                bounds = clip(local(bounds, desktop), r);
                if (PtInRect(&bounds, p) && GetAncestor(child, GA_PARENT) == parent) {
                    hit = true;
                    break;
                }
            }
            if (!hit) break;
            if (!EqualRect(&r, &bounds)) {
                ++depth;
                r = bounds;
            }
            parent = child;
        }
        snapDepth = depth;
        return r;
    };
    if (!sandboxed && !snapListReady && !closing) {
        // Capture probe is already in physical overlay-local coordinates.
        // Reentrant input during activation uses this same exact point route,
        // not an empty or partially published full snapshot.
        auto probe = usePrepared ? std::exchange(preparedSnap, std::nullopt) : std::nullopt;
        if (!probe || probe->point.x != p.x || probe->point.y != p.y)
            probe = probeSnapWindow(wnd, desktop, p, trace);
        if (!probe) {
            snapProbeFailed = true;
            throw std::runtime_error("snap point enumeration failed");
        }
        if (probe->hit) return descend(probe->hit->second, probe->hit->first);
    } else {
        for (size_t i = 0; i < windows.size(); ++i) {
            if (PtInRect(&windows[i], p))
                return descend(windows[i], i < roots.size() ? roots[i] : nullptr);
        }
    }
    snapDepth = 0;
    for (auto &m : hud.monitors) {
        auto b = m.boundsPx;
        RECT r = local({LONG(b.left), LONG(b.top), LONG(b.right), LONG(b.bottom)}, desktop);
        if (PtInRect(&r, p))
            return r;
    }
    return screen.bounds();
}
Status Overlay::open(std::string_view payload, Image sandbox, CaptureTrace request) {
    if (wnd || exporting || closing)
        return Status::Busy;
    manageBeauty = payload == R"({"op":"beauty"})";
    if (!payload.empty() && !manageBeauty && payload != "clay.light" && payload != "clay.dark" && payload != "blue.dark" &&
        payload != "blue.light" && payload != "blue.system" && payload != "clay.system")
        return Status::InvalidArgument;
    trace = request;
    showDeadline = (trace.id ? trace.start : CaptureTrace::Clock::now()) + std::chrono::milliseconds(1500);
    DpiScope dpi;
    hud.accent = payload.starts_with("blue") ? ui::ThemeAccent::Blue : ui::ThemeAccent::Clay;
    hud.mode = payload.ends_with("system") ? ui::ThemeMode::System :
               payload.ends_with("dark") ? ui::ThemeMode::Dark : ui::ThemeMode::Light;
    hud.updateAppearance(payload.empty() || manageBeauty);
    // The host owns the UI apartment for the lifetime of its message loop.
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.hbrBackground = nullptr;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = name;
    wc.lpfnWndProc = proc;
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        close();
        return Status::Failed;
    }
    bool test = sandbox.w > 0;
    sandboxed = test;
    int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    desktop = test
                  ? sandbox.bounds()
                  : RECT{x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    if (!test && warmWnd && IsWindow(warmWnd) && !IsWindowVisible(warmWnd) && EqualRect(&warmDesktop, &desktop)) {
        if (!warmChain) attachWarmSwapChain();
        wnd = std::exchange(warmWnd, nullptr);
        warmDesktop = {};
        if (!++warmGen) ++warmGen;
        capture.clearWarmTarget();
        trace.log("window.reuse");
    } else {
        releaseWarmWindow();
        trace.log("window.create", E_PENDING);
        if (!CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, name, L"Co-op Tools", WS_POPUP, desktop.left,
                             desktop.top, width(desktop), height(desktop), nullptr, nullptr, wc.hInstance, this)) {
            trace.log("window.create", HRESULT_FROM_WIN32(GetLastError()));
            close();
            return Status::Failed;
        }
        trace.log("window.create");
        // Shortcut keys must not start a composition outside a text edit.
        if (!test) ImmAssociateContextEx(wnd,nullptr,0);
        const BOOL disableTransitions = TRUE;
        trace.log("window.transitions", DwmSetWindowAttribute(wnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                                                               &disableTransitions, sizeof(disableTransitions)));
    }
    if (!test) capture.start(wnd, desktop, captureDesktop, captureGdi, trace);
    hud.subscription = ui::SubscribeAppearanceWindow(wnd, appearanceChanged);
    if (test) {
        showDeadline = {};
        screen = std::move(sandbox);
        hud.monitors.push_back(
            {1, {0, 0, f(screen.w), f(screen.h)}, {0, 0, f(screen.w), f(screen.h)}, 96, 96, true});
        return Status::Ok;
    }
    // Overlap preparation of only the first point with the capture worker.
    // If the actual captured texel moved, ready will query its own exact point.
    POINT initial{};
    if (GetCursorPos(&initial) && ScreenToClient(wnd, &initial)) {
        preparedSnap = probeSnapWindow(wnd, desktop, initial, trace);
        if (!preparedSnap) {
            close();
            return Status::Failed;
        }
    }
    // Monitor geometry/DPI is required for the genuine first lens frame.
    hud.monitors = ui::HudAvoidanceEngine::EnumerateSystemMonitors();
    // The actual capture worker is already running. Prepare only the lens's
    // device-independent resources, not another GPU target or toolbar cache.
    earlyLens = (!hud.write ? 1u : 0u) | (!hud.lensText ? 2u : 0u) | (!hud.lensHex ? 4u : 0u);
    {
        CaptureSpan lens(trace, "ui.lens.prepare");
        lens.hr = hud.prepareLens(); // drawLens retries on the normal path if necessary.
    }
    // Creating a second HWND target can cost an entire refresh. The DXGI
    // presenter needs none. Hud::paint creates it only on fallback or for the lens.
    return Status::Ok;
}
void Overlay::close() {
    if (std::exchange(closing, true)) return;
    CaptureSpan span(std::exchange(trace, {}), "close");
    showDeadline = {};
    capture.cancel();
    // DestroyWindow can synchronously deliver WM_CAPTURECHANGED. Do not redraw
    // the last full-size edit or rebuild caches during teardown.
    dirty = dragging = editing = initialHintPending = false;
    clickMark = false;
    grip = Grip::None; snapDepth = 0;
    resetIme(); glyphs.reset(); refiner.reset(); clearTextCache(); cancelStyleImport();
    hud.subscription.Reset(); hud.reset(); unreadFrame.reset();
    warmChain.Reset(); warmDevice.Reset();
    if (wnd) { KillTimer(wnd, initialHintTimer); DestroyWindow(wnd); }
    wnd = nullptr;
    // Only device-independent, pixel-free drawing resources survive a close.
    Hud fresh;
    // An aborted hidden acquisition must not leave newly prepared fonts in the tray.
    if (!hud.lensPresented) {
        if (earlyLens & 4u) hud.lensHex.Reset();
        if (earlyLens & 2u) hud.lensText.Reset();
        if (earlyLens & 1u) hud.write.Reset();
    }
    earlyLens = 0;
    fresh.factory = std::move(hud.factory); fresh.write = std::move(hud.write);
    fresh.lensText = std::move(hud.lensText); fresh.lensHex = std::move(hud.lensHex);
    fresh.icons = std::move(hud.icons); fresh.color = hud.color; fresh.weight = hud.weight;
    hud = std::move(fresh);
    pending.reset(); doc = {}; screen = {}; crop = {}; preview = {}; selection = {};
    std::vector<RECT>{}.swap(windows); std::vector<HWND>{}.swap(roots);
    snapListReady = snapProbeFailed = false;
    preparedSnap.reset();
    if (graphics) { Gdiplus::GdiplusShutdown(graphics); graphics = 0; }
    reapOcrFiles();
    closing = false;
}
void Overlay::reapOcrFiles(bool supersedeAll) noexcept {
    if (supersedeAll) for (const auto &p : ocrFiles) p->supersede();
    std::erase_if(ocrFiles, [](const auto &p) { return p->released(); });
}
void Overlay::invalidate() {
    if (wnd)
        InvalidateRect(wnd, nullptr, FALSE);
}
POINT Overlay::map(POINT p) const {
    if (crop.w <= 0 || crop.h <= 0 || preview.w <= 0 || preview.h <= 0) return {0, 0};
    int x = MulDiv(p.x - selection.left, preview.w, crop.w);
    int y = MulDiv(p.y - selection.top, preview.h, crop.h);
    x -= (preview.w - crop.w) / 2;
    if (doc.current.shell.enabled && doc.current.shell.style == BeautyShellStyle::MacOsWindow) {
        int left, top, bottom;
        resolveBeautyMargins(doc.current.shell, crop.w, crop.h, left, top, bottom);
        y -= top + kBeautyMacTitleBarHeight;
    } else
        y -= (preview.h - crop.h) / 2;
    return {std::clamp(x, 0, crop.w - 1), std::clamp(y, 0, crop.h - 1)};
}
void Overlay::ensureGraphics() {
    if (graphics) return;
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok)
        throw std::runtime_error("GDI+ annotation startup");
    graphics = token;
}
void Overlay::refresh() {
    dirty = false;
    hud.canUndo=!doc.past.empty();
    hud.canRedo=!doc.future.empty();
    hud.shell=doc.current.shell;
    Scene view = doc.current;
    if (pending && pending->tool == Tool::Eraser) {
        Document draft;
        draft.current = std::move(view);
        draft.apply(*pending);
        view = std::move(draft.current);
    } else if (pending) {
        auto draft = std::make_shared<Mark>(*pending);
        if (editing) draft->text += composition;
        if (dragging &&
            (draft->tool == Tool::Blur || draft->tool == Tool::TextReplace ||
             draft->tool == Tool::Text || draft->tool == Tool::Watermark))
            draft->tool = Tool::Rectangle;
        draft->interactive = dragging;
        view.marks.push_back(std::move(draft));
    }
    // Selection, copy and save of an unmarked image need no GDI+ worker.
    if (!view.marks.empty()) ensureGraphics();
    // Keep the caret out of glyph metrics, neighbor reflow and exported pixels.
    hud.caret = {};
    preview = render(crop, view, &refiner, editing ? &hud.caret : nullptr);
    refiner.requested = nullptr;
    hud.editedDirty = true;
    invalidate();
}
void Overlay::feedback(std::string_view key, ui::ToastTone tone) const noexcept {
    if (sandboxed) return;
    ui::ToastOptions options{};
    options.tone = tone;
    ui::GlobalToastHud().ShowKey(key, options);
}
void Overlay::transfer(Tool action) {
    const auto id = action == Tool::Pin ? ToolId::Pin : ToolId::Ocr;
    if (!bus || !bus->Contains(id)) {
        feedback("common.failed", ui::ToastTone::Error);
        return;
    }
    exporting = true;
    bool accepted = false;
    try {
        const bool ocr = id == ToolId::Ocr;
        if (ocr) {
            reapOcrFiles();
            // Backpressure even if unrelated readers deliberately hold locks.
            if (ocrFiles.size() >= 4) throw std::runtime_error("OCR transfers busy");
            ocrFiles.reserve(4);
        }
        auto file = std::make_unique<TransferPng>(preview, sandboxed, ocr, 30000, action == Tool::Translate);
        const auto path = file->payload();
        accepted = bus->Dispatch(Summon{id, path}) == Status::Ok;
        if (accepted && ocr) {
            for (const auto &previous : ocrFiles) previous->supersede();
            ocrFiles.push_back(std::move(file));
        }
    } catch (...) {
        accepted = false;
    }
    exporting = false;
    if (accepted) finishAndRewarm();
    else feedback("common.failed", ui::ToastTone::Error);
}
namespace {
BeautyStore styleLibrary() {
    std::wstring path(32768,0);
    const DWORD n = GetModuleFileNameW(nullptr,path.data(),DWORD(path.size()));
    if (!n || n>=path.size()) throw std::runtime_error("No executable path");
    path.resize(n);
    const auto base = std::filesystem::path(path).parent_path();
    if (std::filesystem::is_regular_file(base/L"portable.flag")) return BeautyStore(base/L"data");
    PWSTR appData{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DONT_VERIFY, nullptr, &appData)))
        throw std::runtime_error("No application data");
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> dir(appData,CoTaskMemFree);
    return BeautyStore(std::filesystem::path(dir.get())/L"CoopTools");
}
}
struct StyleImport {
    std::atomic_bool done{}, cancelled{};
    // The file dialog may only be closed on the STA which opened it.
    inline static thread_local StyleImport *active{};
    IFileOpenDialog *shown{};
    static void CALLBACK checkOwner(HWND,UINT,UINT_PTR,DWORD) noexcept {
        if (active && active->cancelled.load() && active->shown)
            active->shown->Close(HRESULT_FROM_WIN32(ERROR_CANCELLED));
    }
    bool failed{};
    std::optional<BeautyCard> card;
    void pick(HWND owner,bool chinese) {
        ComPtr<IFileOpenDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog))))
            throw std::runtime_error("No picker");
        const COMDLG_FILTERSPEC filters[]{
            {chinese ? L"图片与美化样式" : L"Images and styles",L"*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.json"},
            {L"JSON",L"*.json"}};
        dialog->SetFileTypes(UINT(std::size(filters)),filters);
        dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_DONTADDTORECENT | FOS_NOCHANGEDIR);
        dialog->SetTitle(chinese ? L"导入截屏美化样式" : L"Import screenshot style");
        if (cancelled.load()) return;
        const auto timer=SetTimer(nullptr,0,150,checkOwner);
        if (!timer) throw std::runtime_error("Dialog cancellation unavailable");
        active=this;
        shown=dialog.Get();
        const auto result = dialog->Show(owner);
        shown=nullptr;
        active=nullptr;
        KillTimer(nullptr,timer);
        if (cancelled.load() || result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
        ComPtr<IShellItem> item;
        PWSTR path{};
        if (FAILED(result) || FAILED(dialog->GetResult(&item)) ||
            FAILED(item->GetDisplayName(SIGDN_FILESYSPATH,&path))) throw std::runtime_error("No file");
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> file(path,CoTaskMemFree);
        if (!cancelled.load()) card=styleLibrary().importFile(file.get());
    }
};
void Overlay::cancelStyleImport() noexcept {
    if (auto request = std::exchange(styleImport,{})) {
        request->cancelled.store(true);
    }
}
void Overlay::finishStyleImport() {
    if (!styleImport || !styleImport->done.load()) return;
    auto result = std::exchange(styleImport,{});
    if (result->failed) feedback("common.failed",ui::ToastTone::Error);
    if (result->card && crop.w) {
        hud.cards.push_back(std::move(*result->card));
        hud.page = (int(hud.cards.size())-1)/Hud::perPage;
        if (doc.beauty(hud.cards.back().shell)) refresh();
    }
    if (!sandboxed) SetForegroundWindow(wnd);
    invalidate();
}
void Overlay::beautyAction(int id, bool remove) try {
    if (styleImport || !crop.w || id<0 || hud.group!=Tool::Beauty) return;
    const int index = id-11;
    if (remove) {
        if (index<0 || index>=int(hud.cards.size()) || !hud.cards[index].custom) return;
        const auto &card = hud.cards[index];
        if (styleLibrary().remove(card.id)) {
            const bool active = doc.current.shell.id == card.id;
            hud.cards.erase(hud.cards.begin()+index);
            hud.thumbnails.clear();
            hud.cardRects.clear();
            if (active && doc.beauty({})) refresh();
            invalidate();
        }
        return;
    }
    if (id==9 || id==10) {
        hud.page += id==9 ? -1 : 1;
        hud.hotCard = -1;
        invalidate();
        return;
    }
    if (index==int(hud.cards.size())) {
        if (sandboxed) return;
        auto result = std::make_shared<StyleImport>();
        styleImport=result;
        // Only the shared result crosses apartments. No borrowed Overlay pointer
        // or unowned heap payload is sent to an HWND that may have been reused.
        try {
            std::thread([result,owner=wnd,chinese=hud.zh] {
                const auto hr = CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
                if (SUCCEEDED(hr)) {
                    try { result->pick(owner,chinese); }
                    catch (...) { result->failed=true; }
                    CoUninitialize();
                } else result->failed=true;
                result->done.store(true);
                if (!result->cancelled.load()) PostMessageW(owner,WM_APP+517,0,0);
            }).detach();
        } catch (...) {
            styleImport.reset();
            throw;
        }
        return;
    }
    if (index>=int(hud.cards.size()) || hud.cards.empty()) return;
    auto options=doc.current.shell;
    if (options.id.empty()) options=hud.cards.front().shell;
    if (index>=0) {
        const auto &card=hud.cards[index];
        auto chosen=card.shell;
        if (!card.custom && !doc.current.shell.id.empty()) {
            chosen.style=options.style;
            chosen.macTheme=options.macTheme;
            chosen.padding=options.padding;
            chosen.cornerRadius=options.cornerRadius;
        }
        options=std::move(chosen);
    } else if (id<5) {
        options.style=id<2 ? BeautyShellStyle::Canvas : BeautyShellStyle::MacOsWindow;
        options.macTheme=id<2 ? BeautyMacTheme::Auto : BeautyMacTheme(id-2);
    } else {
        static constexpr float radii[]{6,12,18,12};
        options.padding=Hud::beautyPads[id-5];
        options.cornerRadius=radii[id-5];
    }
    options.enabled=id!=0;
    if (doc.beauty(std::move(options))) refresh();
} catch (...) {
    feedback("common.failed",ui::ToastTone::Error);
}
void Overlay::change(Tool action) {
    if (action == Tool::Close) {
        finishAndRewarm();
        return;
    }
    if (!crop.w || exporting)
        return;
    if (editing) {
        const bool commitOnly = action == hud.selected;
        editing = false;
        resetIme();
        glyphs.reset();
        if (!pending->text.empty())
            doc.apply(std::move(*pending));
        pending.reset();
        refresh();
        if (commitOnly) return;
    }
    if (action == Tool::Count) return;
    if (action >= Tool::Red && action <= Tool::White) {
        hud.color = int(action) - int(Tool::Red);
        invalidate();
        return;
    }
    if (action == Tool::Thinner || action == Tool::Thicker) {
        hud.weight = std::clamp(hud.weight + (action == Tool::Thicker ? 1 : -1), 1, 12);
        invalidate();
        return;
    }
    if (action == Tool::Beauty) {
        if (hud.cards.empty()) hud.cards = sandboxed ? BeautyStore::builtins() : styleLibrary().list();
        hud.expand(action, hud.focus == action);
        invalidate();
        return;
    }
    if (action == Tool::Scroll) {
        if (!bus || !bus->Contains(ToolId::ScrollCapture)) {
            feedback("common.failed", ui::ToastTone::Error);
            return;
        }
        const auto payload = "manual " + std::to_string(desktop.left + selection.left) + " " +
                             std::to_string(desktop.top + selection.top) + " " +
                             std::to_string(width(selection)) + " " + std::to_string(height(selection));
        exporting = true;
        const bool visible = IsWindowVisible(wnd) != FALSE;
        if (visible) {
            ShowWindow(wnd, SW_HIDE);
            DwmFlush();
        }
        const auto result = bus->Dispatch(Summon{ToolId::ScrollCapture, payload});
        exporting = false;
        if (result == Status::Ok) finishAndRewarm();
        else if (wnd) {
            if (visible) ShowWindow(wnd, SW_SHOW);
            feedback("common.failed", ui::ToastTone::Error);
        }
        return;
    }
    if (action == Tool::Pin || action == Tool::Ocr || action == Tool::Translate) {
        transfer(action);
        return;
    }
    if (action == Tool::Copy || action == Tool::Save) {
        if (sandboxed) return;
        exporting = true;
        const bool save = action == Tool::Save;
        try {
            const auto result = exportImage(wnd, preview, save);
            if (result == ExportResult::Complete) {
                feedback(save ? "toast.snip.saved" : "toast.snip.copied", ui::ToastTone::Success);
            } else if (result != ExportResult::Cancelled) {
                ui::ToastOptions warning{};
                warning.tone = ui::ToastTone::Warning;
                const bool dib = result == ExportResult::DibOnly;
                ui::GlobalToastHud().Show(dib
                    ? (hud.zh ? L"已复制位图，PNG 写入失败，透明度可能丢失" : L"Bitmap copied. PNG failed, transparency may be lost.")
                    : (hud.zh ? L"已复制 PNG，部分应用可能无法粘贴" : L"PNG copied. Some apps require a bitmap."), warning);
            }
            exporting = false;
            if (result != ExportResult::Cancelled) finishAndRewarm();
        } catch (...) {
            exporting = false;
            feedback("common.failed", ui::ToastTone::Error);
        }
        return;
    }
    if (action == Tool::Undo) {
        if (!doc.undo()) return;
    } else if (action == Tool::Redo) {
        if (!doc.redo()) return;
    }
    else if (action <= Tool::Eraser) {
        if (std::find(primaryTools.begin(), primaryTools.end(), action) != primaryTools.end()) {
            const auto kids = children(action);
            const bool childActive = std::find(kids.begin(), kids.end(), hud.selected) != kids.end();
            if (childActive && hud.group != action) hud.expand(action, hud.focus == action);
            else if (childActive && hud.group == action) hud.selected = action;
            else { hud.selected = action; hud.expand(action, hud.focus == action); }
        } else {
            hud.selected = action;
        }
        invalidate();
        return;
    }
    refresh();
}
void Overlay::resetIme() {
    composition.clear();
    if (!wnd) return;
    if (std::exchange(composing, false)) {
        if (auto context = ImmGetContext(wnd)) {
            ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            ImmReleaseContext(wnd, context);
        }
    }
    if (!sandboxed) ImmAssociateContextEx(wnd,nullptr,0);
}
bool Overlay::ime(UINT msg, LPARAM flags) {
    if (!editing || !pending) return false;
    if (msg == WM_IME_ENDCOMPOSITION) {
        composing = false;
        composition.clear();
        refresh();
        return true;
    }
    struct Context {
        HWND window;
        HIMC value;
        ~Context() { if (value) ImmReleaseContext(window, value); }
    } context{wnd, ImmGetContext(wnd)};
    const auto im = context.value;
    if (!im) return false;
    if (msg == WM_IME_STARTCOMPOSITION) {
        composing = true;
        composition.clear();
        const auto r = pending->box();
        POINT caret{selection.left + r.left, selection.top + r.bottom};
        if (preview.w > 0 && preview.h > 0 && crop.w > 0 && crop.h > 0) {
            const int ox = (preview.w - crop.w) / 2;
            int oy = (preview.h - crop.h) / 2;
            if (doc.current.shell.enabled && doc.current.shell.style == BeautyShellStyle::MacOsWindow) {
                int left{}, top{}, bottom{};
                resolveBeautyMargins(doc.current.shell, crop.w, crop.h, left, top, bottom);
                oy = top + kBeautyMacTitleBarHeight;
            }
            caret = {selection.left + MulDiv(r.left + ox, width(selection), preview.w),
                     selection.top + MulDiv(r.bottom + oy, height(selection), preview.h)};
        }
        COMPOSITIONFORM form{CFS_POINT, caret};
        ImmSetCompositionWindow(im, &form);
        CANDIDATEFORM candidate{0, CFS_CANDIDATEPOS, caret};
        ImmSetCandidateWindow(im, &candidate);
        return true;
    }
    auto read = [&](DWORD kind) {
        wchar_t buffer[1024]{};
        const LONG n = ImmGetCompositionStringW(im, kind, buffer, sizeof(buffer));
        if (n <= 0 || size_t(n) > sizeof(buffer)) return std::wstring{};
        size_t count = std::min(size_t(n) / sizeof(wchar_t), 1024 - pending->text.size());
        if (count && IS_HIGH_SURROGATE(buffer[count - 1])) --count;
        return std::wstring(buffer, count);
    };
    composition.clear();
    if (flags & GCS_RESULTSTR) pending->text += read(GCS_RESULTSTR);
    if (flags & GCS_COMPSTR) {
        composing = true;
        composition = read(GCS_COMPSTR);
    }
    refresh();
    // Consuming RESULTSTR here prevents DefWindowProc from generating duplicate WM_CHAR.
    return true;
}
void Overlay::resetDrag() {
    if (grip != Grip::None) selection = original;
    grip = Grip::None;
    dragging = false;
    pending.reset();
    if (!sandboxed && GetCapture() == wnd) ReleaseCapture();
}
void Overlay::reselect() {
    editing = dirty = clickMark = false;
    resetIme(); resetDrag(); glyphs.reset(); hud.collapse();
    hud.pressed = hud.hover = hud.focus = hud.selected = Tool::Count;
    hud.panel = {}; hud.buttons = {}; hud.page = 0;
    hud.cards.clear(); hud.thumbnails.clear(); hud.shell = {};
    hud.canUndo = hud.canRedo = false;
    crop = {}; preview = {}; hud.edited.Reset(); hud.backdrops = {};
    clearTextCache(); refiner.reset();
    doc = {}; snapDepth = 0; selection = {};
    invalidate();
}
static constexpr UINT_PTR hintTimer = 0x534e;
void Overlay::mouse(UINT msg, POINT p) {
    if (exporting)
        return;
    if (styleImport) return;
    const int card = hud.beautyAt(p);
    if (msg == WM_MOUSEMOVE && card != hud.hotCard) {
        hud.hotCard = card;
        invalidate();
    }
    if (msg == WM_LBUTTONUP && hud.pressedCard >= 0) {
        const int pressed = std::exchange(hud.pressedCard,-1);
        if (!sandboxed && GetCapture() == wnd) ReleaseCapture();
        if (pressed == card) beautyAction(card);
        invalidate();
        return;
    }
    auto hit = hud.hit(p);
    const auto preset = hud.weightAt(p);
    hud.pointer = p;
    const bool overBar = crop.w && (PtInRect(&hud.panel, p) || PtInRect(&hud.flyout, p));
    const bool moving = hud.selected == Tool::Count || GetKeyState(VK_MENU) < 0;
    const auto handle = crop.w && !overBar && !editing && (moving || !PtInRect(&selection, p))
                            ? gripAt(selection, p, moving) : Grip::None;
    if (msg == WM_LBUTTONDBLCLK) {
        if (crop.w && !overBar && PtInRect(&selection, p)) {
            // The first click may already have committed a dot or a numbered badge.
            if (std::exchange(clickMark, false) && doc.undo()) refresh();
            change(Tool::Copy);
            return;
        }
        msg = WM_LBUTTONDOWN;
    }
    if (msg == WM_MOUSEMOVE && !sandboxed) {
        static const LPCWSTR cursors[]{IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE,
                                       IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE, IDC_SIZEALL};
        const auto g = dragging ? grip : handle;
        SetCursor(LoadCursorW(nullptr, g != Grip::None ? cursors[size_t(g)] :
                              overBar ? IDC_ARROW : editing ? IDC_IBEAM : IDC_CROSS));
    }
    if (msg == WM_LBUTTONDOWN) {
        clickMark = false;
        if (hud.focus != Tool::Count) {
            hud.focus = Tool::Count;
            invalidate();
        }
        if (overBar) {
            hud.pressedCard = hud.hotCard = card;
            hud.pressed = hud.hover = hit;
            hud.pressedWeight = hud.hoverWeight = preset;
            if ((hit != Tool::Count || preset || card >= 0) && !sandboxed) SetCapture(wnd);
            invalidate();
            return;
        }
        if (hud.group != Tool::Count) {
            hud.collapse();
            invalidate();
        }
        if (editing) {
            change(hud.selected);
            return;
        }
        start = p;
        if (handle != Grip::None) {
            original = selection;
            grip = handle;
        } else if (crop.w) {
            if (!PtInRect(&selection, p)) return;
            auto q = map(p);
            pending = Mark{hud.selected, {q, q}, L"", colors[hud.color], hud.weight};
        }
        dragging = true;
        if (!sandboxed) SetCapture(wnd);
        return;
    }
    if (msg == WM_LBUTTONUP && hud.pressedWeight) {
        const int pressed = std::exchange(hud.pressedWeight, 0);
        if (!sandboxed && GetCapture() == wnd) ReleaseCapture();
        if (pressed == preset) hud.weight = pressed;
        invalidate();
        return;
    }
    if (msg == WM_LBUTTONUP && hud.pressed != Tool::Count) {
        const auto pressed = std::exchange(hud.pressed, Tool::Count);
        if (!sandboxed && GetCapture() == wnd) ReleaseCapture();
        invalidate();
        if (pressed == hit) change(hit);
        return;
    }
    if (!dragging) {
        if (msg != WM_MOUSEMOVE) return;
        if (!crop.w) {
            selection = snap(p);
            invalidate();
        } else if (hit != hud.hover || preset != hud.hoverWeight) {
            hud.hoverWeight = preset;
            hud.hover = hit;
            if (wnd) KillTimer(wnd, hintTimer);
            hud.hintPending = (hit != Tool::Count || preset != 0) && wnd && SetTimer(wnd, hintTimer, 100, nullptr);
            if (hit != Tool::Count) hud.focus = Tool::Count;
            invalidate();
        }
        return;
    }
    bool up = msg == WM_LBUTTONUP;
    if (up) {
        dragging = false;
        if (!sandboxed && GetCapture() == wnd) ReleaseCapture();
    }
    if (grip != Grip::None) {
        selection = adjust(original, grip, start, p, screen.bounds());
        if (up) {
            grip = Grip::None;
            if (!EqualRect(&original, &selection)) {
                const int dx = original.left - selection.left, dy = original.top - selection.top;
                if (!doc.canCrop(selection, original)) {
                    selection = original;
                    feedback("common.failed", ui::ToastTone::Warning);
                    invalidate();
                    return;
                }
                doc.rebase(dx, dy);
                if (!cropSelection()) return;
                clearTextCache();
                refresh();
            }
        }
        invalidate();
        return;
    }
    if (!crop.w) {
        selection = clip(box(start, p), screen.bounds());
        if (up) {
            // A one-pixel move can already select a two-pixel strip.
            if (start.x == p.x && start.y == p.y)
                selection = snap(start);
            if (IsRectEmpty(&selection)) return;
            if (!sandboxed) refiner.open(wnd);
            if (!cropSelection()) return;
            refresh();
        } else
            invalidate();
        return;
    }
    auto &m = *pending;
    auto t = m.tool;
    auto q = map(p);
    if (t == Tool::Pen || t == Tool::Eraser)
        m.points.push_back(q);
    else {
        q = constrain(m.points.front(), q, t);
        m.points.back() = {std::clamp<int>(q.x, 0, crop.w - 1), std::clamp<int>(q.y, 0, crop.h - 1)};
    }
    if (up) {
        if (t == Tool::Inpaint || t == Tool::TextReplace) {
            RECT region = m.box(), bounds = crop.bounds();
            if (EqualRect(&region, &bounds)) {
                pending.reset();
                if (!screen.data.empty() && IsWindowVisible(wnd))
                    feedback("common.failed", ui::ToastTone::Warning);
                refresh();
                return;
            }
        }
        if (t == Tool::Text || t == Tool::TextReplace || t == Tool::Watermark) {
            if (t == Tool::TextReplace) {
                if (!doc.current.marks.empty()) {
                    auto unframed = doc.current;
                    unframed.shell.enabled = false;
                    glyphs = readOriginal(wnd, render(crop, unframed, &refiner), m.box());
                } else {
                    glyphs = readOriginal(wnd, crop, m.box());
                }
            }
            editing = true;
            if (!sandboxed) {
                ImmAssociateContextEx(wnd,nullptr,IACE_DEFAULT);
                SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
            }
        } else {
            if (doc.apply(std::move(m))) {
                clickMark = start.x == p.x && start.y == p.y;
                if (t == Tool::Inpaint)
                    refiner.requested = doc.current.marks.back().get();
            }
            pending.reset();
        }
        refresh();
    } else {
        // Let WM_PAINT coalesce mouse events without dropping stroke samples.
        dirty = true;
        invalidate();
    }
}
void Overlay::key(WPARAM k) {
    clickMark = false;
    if (dragging && k == VK_ESCAPE) {
        resetDrag();
        if (crop.w)
            refresh();
        else {
            selection = snap(start);
            invalidate();
        }
        return;
    }
    if (exporting || dragging || styleImport)
        return;
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (editing) {
        if (composing) return;
        if (k == VK_ESCAPE) {
            resetIme();
            editing = false;
            glyphs.reset();
            pending.reset();
            refresh();
        } else if (k == VK_RETURN)
            change(hud.selected);
        else if (k == VK_BACK && pending && !pending->text.empty()) {
            auto &text = pending->text;
            const bool pair = text.size() > 1 && IS_SURROGATE_PAIR(text[text.size()-2], text.back());
            text.resize(text.size() - (pair ? 2 : 1));
            refresh();
        }
        return;
    }
    if (k == VK_ESCAPE && hud.group != Tool::Count) {
        hud.collapse();
        invalidate();
    } else if (k == VK_ESCAPE)
        finishAndRewarm();
    else if (k == VK_SHIFT && !crop.w) {
        hud.rgbFormat = !hud.rgbFormat;
        invalidate();
    } else if (k == 'C' && !ctrl) {
        Pixel pixel{};
        if (sampleColor(hud.pointer, pixel))
            Hud::copyColor(wnd, pixel, hud.rgbFormat, sandboxed);
        else if (screen.w)
            feedback("common.failed", ui::ToastTone::Warning);
    } else if ((k == VK_LEFT || k == VK_RIGHT || k == VK_UP || k == VK_DOWN) && !ctrl && (!crop.w || hud.focus == Tool::Count)) {
        const int dx = k == VK_LEFT ? -1 : k == VK_RIGHT ? 1 : 0, dy = k == VK_UP ? -1 : k == VK_DOWN ? 1 : 0;
        if (!crop.w) {
            hud.pointer = {std::clamp<LONG>(hud.pointer.x + dx, 0L, LONG(screen.w - 1)), std::clamp<LONG>(hud.pointer.y + dy, 0L, LONG(screen.h - 1))};
            if (!sandboxed) SetCursorPos(desktop.left + hud.pointer.x, desktop.top + hud.pointer.y);
            selection = snap(hud.pointer);
            invalidate();
        } else if (const RECT moved = adjust(selection, Grip::Move, {0, 0}, {dx, dy}, screen.bounds());
                   !EqualRect(&moved, &selection) && doc.canCrop(moved, selection)) {
            doc.rebase(-dx, -dy);
            selection = moved;
            if (!cropSelection()) return;
            clearTextCache();
            refresh();
        }
    } else if ((k == VK_TAB || k == VK_LEFT || k == VK_RIGHT || k == VK_UP || k == VK_DOWN) && crop.w && !ctrl) {
        hud.tab(k == VK_LEFT || k == VK_UP || (k == VK_TAB && GetKeyState(VK_SHIFT) < 0));
        invalidate();
    } else if (k == VK_RETURN && !crop.w && !IsRectEmpty(&selection)) {
        if (!sandboxed) refiner.open(wnd);
        if (!cropSelection()) return;
        refresh();
    } else if ((k == VK_RETURN || k == VK_SPACE) && hud.focus != Tool::Count)
        change(hud.focus);
    else if (k == VK_RETURN || (ctrl && k == 'C'))
        change(Tool::Copy);
    else if (ctrl && k == 'Z')
        change(Tool::Undo);
    else if (ctrl && k == 'Y')
        change(Tool::Redo);
    else if (ctrl && k == 'S')
        change(Tool::Save);
    else if (k == 'B')
        change(Tool::Beauty);
    else if (k == 'O' && !ctrl)
        change(Tool::Ocr);
    else if (k == 'T' && !ctrl)
        change(Tool::Translate);
    else if (k == 'S' && !ctrl)
        change(Tool::Scroll);
    else if (k == 'P' && !ctrl)
        change(Tool::Pin);
    else if (k >= '1' && k <= '6')
        change(Tool(int(Tool::Red) + int(k - '1')));
    else if (k == VK_OEM_PLUS || k == VK_ADD)
        change(Tool::Thicker);
    else if (k == VK_OEM_MINUS || k == VK_SUBTRACT)
        change(Tool::Thinner);
    else if (k == VK_F1 && crop.w)
        reselect();
}
LRESULT Overlay::message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case glyphReady:
        if (editing && glyphs) {
            auto text = glyphText(glyphs);
            if (!text.empty()) {
                pending->originalText = std::move(text);
                glyphs.reset();
                refresh();
            }
        }
        return 0;
    case refined:
        if (crop.w && !exporting) refresh();
        return 0;
    case appearanceChanged:
        hud.updateAppearance();
        invalidate();
        return 0;
    case WM_DPICHANGED:
    case WM_SETTINGCHANGE:
        if (msg == WM_SETTINGCHANGE) ui::RefreshSystemThemeIfNeeded();
        hud.updateAppearance(false);
        // The popup spans the physical virtual desktop, never scale its frozen pixels.
        if (!sandboxed) hud.monitors = ui::HudAvoidanceEngine::EnumerateSystemMonitors();
        hud.panel = hud.flyout = {};
        hud.buttons = {};
        hud.reset();
        invalidate();
        return 0;
    case ready: {
        // A late driver completion must never activate an expired hidden window.
        if (showDeadline == CaptureTrace::Clock::time_point{}) return 0;
        if (CaptureTrace::Clock::now() >= showDeadline) {
            trace.log("ui.expired", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
            if (wnd) feedback("common.failed", ui::ToastTone::Error);
            close();
            return 0;
        }
        std::shared_ptr<FrozenFrame> direct;
        auto result = capture.take(&direct);
        if (!result) return 0;
        auto failClose = [&](bool toast) {
            direct.reset();
            hud.reset();
            if (toast) feedback("common.failed", ui::ToastTone::Error);
            if (wnd) close();
            return LRESULT(0);
        };
        trace.log("ui.ready", result->w ? S_OK : E_FAIL);
        const auto deadline = showDeadline;
        showDeadline = {};
        screen = std::move(*result);
        unreadFrame = direct;
        if (!screen.w) return failClose(true);
        POINT p{};
        GetCursorPos(&p);
        ScreenToClient(wnd, &p);
        if (direct) p = direct->probe;
        hud.pointer = p;
        try { selection = snap(p, bool(direct)); }
        catch (...) { return failClose(true); }
        preparedSnap.reset();
        auto prewarmedChain = std::move(warmChain);
        auto prewarmedDevice = std::move(warmDevice);
        HRESULT hr = E_FAIL;
        if (direct) {
            CaptureSpan paint(trace, "dxgi.freeze");
            hr = direct->attachDesktopSurface(wnd, hud.background, prewarmedChain, prewarmedDevice.Get());
            if (SUCCEEDED(hr)) {
                hud.target = direct->renderer.context;
                hud.frameBrush = direct->renderer.brush;
                hud.frozen = std::move(direct);
                hr = hud.paint(wnd, desktop, screen, selection, nullptr, false, trace, true);
                if (hr != S_OK) { direct = std::move(hud.frozen); hud.reset(); }
            }
            paint.hr = hr;
            if (hr != S_OK) {
                const bool ok = ensureScreenPixels();
                direct.reset();
                if (!ok) return failClose(false);
            }
        }
        prewarmedChain.Reset();
        prewarmedDevice.Reset();
        if (hr != S_OK && wnd) {
            for (int retry = 0; retry < 2; ++retry) {
                CaptureSpan paint(trace, "d2d.paint");
                hr = paint.result(hud.paint(wnd, desktop, screen, selection, nullptr, false, trace, true));
                if (hr != D2DERR_RECREATE_TARGET) break;
            }
        }
        if (!wnd || FAILED(hr) || CaptureTrace::Clock::now() >= deadline || !inputDesktopActive())
            return failClose(true);
        const HWND showing = wnd;
        auto sameSession = [&] {
            return wnd == showing && !closing && showDeadline == CaptureTrace::Clock::time_point{};
        };
        CaptureSpan show(trace, "window.show");
        ShowWindow(wnd, SW_SHOWNOACTIVATE);
        if (!sameSession()) return 0;
        if (!wnd || !IsWindowVisible(wnd)) { show.hr = E_FAIL; return failClose(true); }
        if (snapProbeFailed) { show.hr = E_FAIL; return failClose(true); }
        if (hud.frozen) {
            CaptureSpan present(trace, "dxgi.present");
            if (present.result(hud.frozen->chain->Present(0, 0)) != S_OK) {
                show.hr = E_FAIL;
                return failClose(false);
            }
            ValidateRect(wnd, nullptr);
        } else {
            // An ID2D1HwndRenderTarget EndDraw before ShowWindow can be skipped by DWM;
            // repaint once visibly using the already-uploaded backdrop before SetForegroundWindow.
            CaptureSpan visiblePaint(trace, "d2d.visiblePaint");
            if (FAILED(visiblePaint.result(hud.paint(wnd, desktop, screen, selection, nullptr, false, trace, true)))) {
                show.hr = E_FAIL;
                return failClose(true);
            }
            ValidateRect(wnd, nullptr);
        }
        if (PtInRect(&desktop, {p.x + desktop.left, p.y + desktop.top})) {
            hud.lensPresented = true;
            trace.log("ui.lensPresented");
        }
        trace.log("ui.firstShown");
        // The HWND swap chain submitted the visible frame in Present. There
        // is no DirectComposition visual tree or pending Commit on this path.
        if (!hud.frozen) trace.log("window.flush", DwmFlush());
        if (!sameSession() || !wnd || !IsWindowVisible(wnd)) return 0;
        const BOOL activated = SetForegroundWindow(wnd);
        if (!sameSession() || !IsWindowVisible(wnd)) return 0;
        SetFocus(wnd);
        if (!sameSession() || !IsWindowVisible(wnd)) return 0;
        trace.log("window.foreground", activated && wnd && GetForegroundWindow() == wnd ? S_OK : S_FALSE);
        // Activation can synchronously close/reopen the overlay. Do not publish
        // a snapshot or operate on a HWND belonging to a different request.
        if (snapProbeFailed) return failClose(true);
        {
            CaptureSpan enumerate(trace, "ui.enumerate");
            SnapCollection list{wnd, GetShellWindow(), desktop};
            const BOOL complete = EnumWindows(collect, reinterpret_cast<LPARAM>(&list));
            if (!sameSession() || !IsWindowVisible(wnd)) return 0;
            if (!complete) {
                enumerate.hr = E_FAIL;
                return failClose(true);
            }
            if (snapProbeFailed) return failClose(true);
            // Complete snapshot for subsequent hover/keyboard snapping only.
            // Keep the real pre-show hit already displayed at the capture probe.
            windows.swap(list.windows);
            roots.swap(list.roots);
            snapListReady = true;
        }
        // A stationary lens already has its exact texel and GPU backdrop. No
        // full-frame CPU copy or deferred timer until a real consumer needs it.
        if (manageBeauty && wnd) PostMessageW(wnd, WM_APP + 516, 0, 0);
        initialHintPending = !sandboxed && wnd && SetTimer(wnd, initialHintTimer, 120, nullptr) != 0;
        if (!initialHintPending) invalidate();
        return 0;
    }
    case WM_PAINT: {
        if (dirty && crop.w)
            refresh();
        PAINTSTRUCT ps{};
        HWND window = wnd;
        BeginPaint(window, &ps);
        HRESULT hr = S_OK;
        if (screen.w) {
            for (int retry = 0; retry < 2; ++retry) {
                // Same-position repaint is free; a moved GPU lens samples one
                // texel. Target loss, edits, or failed GPU sampling need CPU pixels.
                const RECT bounds = screen.bounds();
                if (unreadFrame && (!hud.frozen || crop.w ||
                    (PtInRect(&bounds, hud.pointer) && !unreadFrame->readTexel(hud.pointer, screen, trace))) &&
                    !ensureScreenPixels()) {
                    hr = E_FAIL;
                    break;
                }
                const bool firstFrameOnly = !crop.w && initialHintPending;
                hr = hud.paint(window, desktop, screen, selection, crop.w && grip == Grip::None ? &preview : nullptr,
                               doc.current.shell.enabled, {}, firstFrameOnly);
                if (hr != D2DERR_RECREATE_TARGET)
                    break;
            }
        }
        EndPaint(window, &ps);
        if (trace.id && SUCCEEDED(hr) && screen.w && IsWindowVisible(window)) {
            if (!crop.w && PtInRect(&ps.rcPaint, hud.pointer) && !std::exchange(hud.lensPresented, true))
                trace.log("ui.lensPresented");
            if (crop.w && !IsRectEmpty(&hud.panel) && !std::exchange(hud.toolbarPresented, true))
                trace.log("ui.toolbarPresented");
        }
        if (FAILED(hr)) {
            feedback("common.failed", ui::ToastTone::Error);
            close();
        }
        return 0;
    }
    case warmReadyMessage:
    case warmExpireMessage:
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DISPLAYCHANGE:
        releaseWarmWindow();
        capture.trim();
        close();
        return 0;
    case WM_CLOSE:
        finishAndRewarm();
        return 0;
    case WM_APP+517:
        finishStyleImport();
        return 0;
    case WM_APP+516:
        if (manageBeauty && screen.w && !crop.w && !dragging) {
            manageBeauty=false;
            selection=screen.bounds();
            InflateRect(&selection,-screen.w/4,-screen.h/3);
            key(VK_RETURN);
            change(Tool::Beauty);
        }
        return 0;
    case WM_RBUTTONDOWN:
        if (styleImport) return 0;
        if (hud.group==Tool::Beauty && PtInRect(&hud.flyout,{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)})) {
            beautyAction(hud.beautyAt({GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}),true);
            return 0;
        }
        if (!exporting) {
            if (crop.w) reselect();
            else finishAndRewarm();
        }
        return 0;
    case WM_TIMER:
        if (wp == initialHintTimer) {
            KillTimer(wnd, initialHintTimer);
            initialHintPending = false;
            invalidate();
            return 0;
        }
        if (wp == hintTimer) {
            KillTimer(wnd, hintTimer);
            hud.hintPending = false;
            invalidate();
            return 0;
        }
        break;
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_COMPOSITION:
    case WM_IME_ENDCOMPOSITION:
        if (ime(msg, lp)) return 0;
        break;
    case WM_KILLFOCUS:
        if (styleImport) return 0;
        hud.collapse();
        hud.focus = Tool::Count;
        invalidate();
        return 0;
    case WM_KEYDOWN:
        if (!(lp & (1LL << 30)) || (wp != VK_RETURN && wp != VK_ESCAPE && wp != VK_F1))
            key(wp);
        return 0;
    case WM_CHAR:
        if (editing && pending && !composing && wp >= 32 && pending->text.size() < 1024) {
            pending->text.push_back(wchar_t(wp));
            refresh();
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (!editing && !dragging && !crop.w && screen.w) {
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(wnd, &p);
            hud.pointer = p;
            snapDepth = std::clamp(snapDepth + (GET_WHEEL_DELTA_WPARAM(wp) < 0 ? 1 : -1), 0, 32);
            selection = snap(p);
            invalidate();
        } else if (!editing && !dragging)
            change(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? Tool::Thicker : Tool::Thinner);
        return 0;
    case WM_CAPTURECHANGED:
        hud.pressedCard=-1;
        if (hud.pressed != Tool::Count || hud.pressedWeight) {
            hud.pressedWeight = 0;
            hud.pressed = Tool::Count;
            invalidate();
        }
        if (dragging) {
            resetDrag();
            if (crop.w)
                refresh();
        }
        return 0;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
        if (screen.w)
            mouse(msg, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    }
    return DefWindowProcW(wnd, msg, wp, lp);
}
LRESULT CALLBACK Overlay::proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    auto *self = reinterpret_cast<Overlay *>(GetWindowLongPtrW(w, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        if (auto *param = reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams) {
            self = static_cast<Overlay *>(param);
            self->wnd = w;
            SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
    }
    if (self && w == self->warmWnd)
        return self->handleWarmMessage(w, msg, wp, lp);
    if (msg == WM_NCDESTROY && self) {
        SetWindowLongPtrW(w, GWLP_USERDATA, 0);
        self->wnd = nullptr;
        // External destruction bypasses WM_CLOSE. Reentry from DestroyWindow
        // is covered by the same close guard as nested COM callbacks.
        self->close();
        self = nullptr;
    }
    if (!self)
        return DefWindowProcW(w, msg, wp, lp);
    try {
        return self->message(msg, wp, lp);
    } catch (...) {
        self->feedback("common.failed", ui::ToastTone::Error);
        PostMessageW(w, WM_CLOSE, 0, 0);
        return 0;
    }
}
} // namespace coop::capture_snip
