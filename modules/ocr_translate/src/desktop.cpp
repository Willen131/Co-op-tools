// Purpose: Drag a physical desktop region without blocking the host message loop
// Entry: Desktop::select, Desktop::procedure
// Layer: L4 ocr_translate
// Thread: UI-Thread
// Ownership: Desktop owns HWNDs and pending callbacks
// License: GPL-3.0
#include "desktop.h"
#include <dwmapi.h>
#include <objbase.h>
#include <windowsx.h>
#include <algorithm>
#if defined(COOP_OCR_HAS_UI_D2D)
#include <coop/ui_d2d/Acrylic.h>
#endif

namespace coop::ocr_translate {
namespace {
constexpr auto className = L"CoopTools.Ocr.Selection";
constexpr UINT complete = WM_APP + 87;
constexpr UINT armSweep = WM_APP + 88;
constexpr UINT teardownCheck = WM_APP + 89;
struct DpiScope {
    DPI_AWARENESS_CONTEXT prev{};
    DpiScope() noexcept {
        prev = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
    ~DpiScope() noexcept {
        if (prev) SetThreadDpiAwarenessContext(prev);
    }
};
UINT monitorDpi(HMONITOR mon, HWND fallback = nullptr) noexcept {
    using Fn = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
    static const auto fn = []() noexcept -> Fn {
        HMODULE mod = GetModuleHandleW(L"shcore.dll");
        if (!mod) mod = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return mod ? reinterpret_cast<Fn>(GetProcAddress(mod, "GetDpiForMonitor")) : nullptr;
    }();
    UINT dx = 0, dy = 0;
    if (mon && fn && SUCCEEDED(fn(mon, 0, &dx, &dy)) && dx > 0) return dx;
    const UINT wdpi = fallback ? GetDpiForWindow(fallback) : 0;
    return wdpi ? wdpi : 96u;
}
}

Desktop::~Desktop() {
    cancel();
    HWND old{};
    {
        std::lock_guard lock(mutex);
        old = std::exchange(sink, nullptr);
    }
    if (old) {
        KillTimer(old, 1);
        DestroyWindow(old);
    }
}

void Desktop::beginAsync() noexcept {
    activeJobs.fetch_add(1, std::memory_order_acq_rel);
}

void Desktop::endAsync() noexcept {
    if (activeJobs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard lock(mutex);
        if (sink && ready.empty() && shots.empty())
            PostMessageW(sink, teardownCheck, 0, 0);
    }
}

void Desktop::tryTeardownSink() noexcept {
    HWND old{};
    {
        std::lock_guard lock(mutex);
        if (!sink || picker || !shots.empty() || !ready.empty() ||
            activeJobs.load(std::memory_order_acquire) != 0)
            return;
        old = std::exchange(sink, nullptr);
    }
    KillTimer(old, 1);
    DestroyWindow(old);
}

void Desktop::prepare() {
    {
        std::lock_guard lock(mutex);
        if (sink) return;
    }
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.lpfnWndProc = procedure;
    wc.lpszClassName = className;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        winrt::throw_last_error();
    HWND created = CreateWindowExW(0, className, nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, this);
    if (!created) winrt::throw_last_error();
    std::lock_guard lock(mutex);
    sink = created;
}

void Desktop::post(std::function<void()> fn) {
    std::lock_guard lock(mutex);
    if (!sink) throw std::runtime_error("sink_unavailable");
    ready.push_back(std::move(fn));
    if (!PostMessageW(sink, complete, 0, 0)) {
        ready.pop_back();
        winrt::throw_last_error();
    }
}

bool Desktop::preparePicker() {
    RECT bounds{};
    if (!GetClientRect(picker,&bounds) || bounds.right <= 0 || bounds.bottom <= 0) return false;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER),bounds.right,-bounds.bottom,1,32,BI_RGB};
    canvas = CreateCompatibleDC(nullptr);
    if (!canvas) return false;
    void* data{};
    pixels = CreateDIBSection(canvas,&info,DIB_RGB_COLORS,&data,nullptr,0);
    if (!pixels || !(previousBitmap = SelectObject(canvas,pixels))) return false;
    winrt::com_ptr<ID2D1Factory> factory;
    winrt::com_ptr<IDWriteFactory> write;
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96.f,96.f);
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,factory.put())) ||
        FAILED(factory->CreateDCRenderTarget(&props,target.put())) || FAILED(target->BindDC(canvas,&bounds)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(write.put()))) ||
        FAILED(write->CreateTextFormat(L"Cascadia Mono",nullptr,DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,12,L"en-US",dimensions.put()))) return false;
    dimensions->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    dimensions->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    dimensions->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    return drawPicker();
}

bool Desktop::drawPicker() {
    RECT bounds{};
    if (!GetWindowRect(picker,&bounds)) return false;
    SIZE size{bounds.right-bounds.left,bounds.bottom-bounds.top};
    const auto extent = target->GetPixelSize();
    if (extent.width != static_cast<UINT>(size.cx) || extent.height != static_cast<UINT>(size.cy)) return false;
    target->BeginDraw();
    target->SetTransform(D2D1::Matrix3x2F::Identity());
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->Clear(D2D1::ColorF(0x151412,0.36f));
    if (dragging) {
        const auto box = D2D1::RectF(
            static_cast<float>(std::min(anchor.x,pointer.x)),static_cast<float>(std::min(anchor.y,pointer.y)),
            static_cast<float>(std::max(anchor.x,pointer.x)),static_cast<float>(std::max(anchor.y,pointer.y)));
        // Clear only the chosen region. Capture keeps receiving mouse-up over transparent pixels.
        target->PushAxisAlignedClip(box,D2D1_ANTIALIAS_MODE_ALIASED);
        target->Clear(D2D1::ColorF(0u,0.f));
        target->PopAxisAlignedClip();
#if defined(COOP_OCR_HAS_UI_D2D)
        const auto& colors = ui_d2d::CurrentThemeTokens().colors;
        const auto accent = colors.accent;
        const auto primary = colors.pri;
#else
        const auto accent = D2D1::ColorF(0xc96442);
        const auto primary = accent;
#endif
        winrt::com_ptr<ID2D1SolidColorBrush> brush;
        if (FAILED(target->CreateSolidColorBrush(accent,brush.put()))) {
            (void)target->EndDraw();
            return false;
        }
        const POINT screenPt{bounds.left+pointer.x,bounds.top+pointer.y};
        const HMONITOR mon = MonitorFromPoint(screenPt,MONITOR_DEFAULTTONEAREST);
        const float scale = static_cast<float>(monitorDpi(mon,picker))/96.f;
        MONITORINFO mi{sizeof(mi)};
        float viewL = 0.f, viewT = 0.f, viewR = static_cast<float>(size.cx), viewB = static_cast<float>(size.cy);
        if (mon && GetMonitorInfoW(mon,&mi)) {
            viewL = static_cast<float>(mi.rcMonitor.left-bounds.left);
            viewT = static_cast<float>(mi.rcMonitor.top-bounds.top);
            viewR = static_cast<float>(mi.rcMonitor.right-bounds.left);
            viewB = static_cast<float>(mi.rcMonitor.bottom-bounds.top);
        }
        target->DrawRectangle(box,brush.get(),1.5f*scale);
        const float handleR = 4.f*scale;
        for (float x : {box.left,box.right}) for (float y : {box.top,box.bottom}) {
            auto handle = D2D1::Ellipse({x,y},handleR,handleR);
            brush->SetColor(D2D1::ColorF(0xffffff));
            target->FillEllipse(handle,brush.get());
            brush->SetColor(accent);
            target->DrawEllipse(handle,brush.get(),1.f*scale);
        }
        wchar_t caption[48]{};
        swprintf_s(caption,L"%ld × %ld",std::abs(pointer.x-anchor.x),std::abs(pointer.y-anchor.y));
        const float bw = 118.f*scale, bh = 24.f*scale;
        const float bx = std::clamp(box.left,viewL,std::max(viewL,viewR-bw));
        const float by = (box.top-viewT >= 34.f*scale)
            ? (box.top-32.f*scale)
            : std::clamp(box.top+8.f*scale,viewT,std::max(viewT,viewB-bh));
        target->SetTransform(D2D1::Matrix3x2F::Scale(scale,scale)*D2D1::Matrix3x2F::Translation(bx,by));
        const auto badge = D2D1::RectF(0.f,0.f,118.f,24.f);
        brush->SetColor(primary);
        target->FillRoundedRectangle(D2D1::RoundedRect(badge,12.f,12.f),brush.get());
        brush->SetColor(D2D1::ColorF(0xffffff));
        target->DrawText(caption,static_cast<UINT32>(wcslen(caption)),dimensions.get(),badge,brush.get());
        target->SetTransform(D2D1::Matrix3x2F::Identity());
    }
    if (FAILED(target->EndDraw())) return false;
    POINT origin{}, dest{bounds.left,bounds.top};
    BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
    return UpdateLayeredWindow(picker,nullptr,&dest,&size,canvas,&origin,0,&blend,ULW_ALPHA) != FALSE;
}

bool Desktop::select(std::function<void(Rect)> submit) {
    DpiScope dpi;
    prepare();
    if (picker) return false;
    selected = std::move(submit);
    picker = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, className, L"OCR",
        WS_POPUP, GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN),
        nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!picker || !preparePicker()) {
        cancel();
        tryTeardownSink();
        return false;
    }
    ShowWindow(picker, SW_SHOW);
    SetForegroundWindow(picker);
    SetFocus(picker);
    return picker != nullptr;
}

void Desktop::cancel() noexcept {
    selected = {};
    dragging = false;
    if (auto w = std::exchange(picker, nullptr))
        DestroyWindow(w);
    target = nullptr;
    dimensions = nullptr;
    if (previousBitmap) SelectObject(canvas,std::exchange(previousBitmap,nullptr));
    if (pixels) DeleteObject(std::exchange(pixels,nullptr));
    if (canvas) DeleteDC(std::exchange(canvas,nullptr));
}

LRESULT CALLBACK Desktop::procedure(HWND w, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    auto self = reinterpret_cast<Desktop *>(GetWindowLongPtrW(w, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        self = static_cast<Desktop *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
        SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(w, msg, wp, lp);
    try {
        if (w == self->sink && msg == WM_TIMER && wp == 1) {
            self->releaseUnused(false);
            self->tryTeardownSink();
            return 0;
        }
        if (w == self->sink && msg == armSweep) {
            std::lock_guard lock(self->mutex);
            if (!self->shots.empty()) SetTimer(w, 1, 30000, nullptr);
            return 0;
        }
        if (w == self->sink && msg == teardownCheck) {
            self->tryTeardownSink();
            return 0;
        }
        if (w == self->sink && msg == complete) {
            std::function<void()> fn;
            {
                std::lock_guard lock(self->mutex);
                if (self->ready.empty()) return 0;
                fn = std::move(self->ready.front());
                self->ready.pop_front();
                if (!self->shots.empty()) SetTimer(w, 1, 30000, nullptr);
            }
            fn();
            self->tryTeardownSink();
            return 0;
        }
        if (w != self->picker) return DefWindowProcW(w, msg, wp, lp);
        if (msg == WM_DPICHANGED) {
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        if (msg == WM_CLOSE || msg == WM_DISPLAYCHANGE || msg == WM_RBUTTONDOWN || msg == WM_KILLFOCUS ||
            (msg == WM_KEYDOWN && wp == VK_ESCAPE) || (msg == WM_CAPTURECHANGED && self->dragging)) {
            self->cancel();
            self->tryTeardownSink();
            return 0;
        }
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (msg == WM_LBUTTONDOWN) {
            self->dragging = true;
            self->anchor = self->pointer = pt;
            SetCapture(w);
            return 0;
        }
        if (msg == WM_MOUSEMOVE && self->dragging) {
            self->pointer = pt;
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        auto a = self->anchor;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps{};
            BeginPaint(w, &ps);
            const bool drawn = self->drawPicker();
            EndPaint(w, &ps);
            if (!drawn) {
                self->cancel();
                self->tryTeardownSink();
            }
            return 0;
        }
        if (msg == WM_LBUTTONUP && self->dragging) {
            ClientToScreen(w, &a);
            ClientToScreen(w, &pt);
            auto submit = std::move(self->selected);
            self->cancel();
            if (a.x != pt.x && a.y != pt.y) {
                DwmFlush();
                submit({std::min(a.x, pt.x), std::min(a.y, pt.y), abs(pt.x-a.x), abs(pt.y-a.y)});
            } else {
                self->tryTeardownSink();
            }
            return 0;
        }
    } catch (...) {
#if defined(COOP_OCR_HAS_UI_D2D)
        ui_d2d::ShowGlobalToastKey("common.failed", {ui_d2d::ToastTone::Error});
#endif
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

fs::path Desktop::transfer(const Image &image, Rect area) {
    auto bytes = encodePng(image);
    GUID id{};
    winrt::check_hresult(CoCreateGuid(&id));
    wchar_t name[40]{};
    if (!StringFromGUID2(id, name, 40))
        throw std::runtime_error("capture_guid");
    auto dir = fs::temp_directory_path();
    if (!dir.is_absolute() || dir.native()[1] != L':' || GetDriveTypeW(dir.root_path().c_str()) == DRIVE_REMOTE)
        throw std::runtime_error("capture_path");
    auto path = dir / (std::wstring(L"CoopTools-Snip-") + name + L".png");
    winrt::handle file(CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ,
        nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    DWORD n{};
    if (!file || !WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &n, nullptr) ||
        n != bytes.size())
        throw std::runtime_error("capture_file");
    std::lock_guard lock(mutex);
    if (shots.size() >= 4)
        throw std::runtime_error("capture_leases_busy");
    if (!sink || !PostMessageW(sink, armSweep, 0, 0))
        throw std::runtime_error("sink_unavailable");
    shots.push_back({path, area, std::move(file), GetTickCount64()});
    return path;
}

void Desktop::adoptPinLease(const fs::path &path) {
    releaseUnused(false);
    {
        std::lock_guard lock(mutex);
        if (shots.size() >= 4) return;
    }
    prepare();
    winrt::handle file(CreateFileW(path.c_str(), GENERIC_READ | DELETE,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (!file) {
        tryTeardownSink();
        return;
    }
    std::lock_guard lock(mutex);
    shots.push_back({path, {}, std::move(file), GetTickCount64()});
    if (sink) SetTimer(sink, 1, 30000, nullptr);
}

void Desktop::releaseUnused(bool immediate) {
    HWND timerWindow{};
    {
        std::lock_guard lock(mutex);
        // Give the shell 30 s to open the PNG on periodic ticks. Its shared file lock
        // protects active previews and rescans. Probe past EOF to avoid blocking WIC.
        const ULONGLONG now = GetTickCount64();
        std::erase_if(shots, [immediate, now](const Shot &shot) {
            if (!immediate && now - shot.created < 30000) return false;
            OVERLAPPED range{};
            range.Offset = MAXDWORD;
            return LockFileEx(shot.file.get(), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                              0, 1, 0, &range) != FALSE;
        });
        if (shots.empty()) timerWindow = sink;
    }
    if (timerWindow) KillTimer(timerWindow, 1);
}

std::optional<Rect> Desktop::origin(const fs::path &path) const {
    std::lock_guard lock(mutex);
    for (auto &shot : shots)
        if (shot.path == path)
            return shot.area;
    return {};
}

void Desktop::pin(const fs::path &file, Rect bounds, bool position) {
    auto payload = "place " + std::to_string(bounds.x) + " " + std::to_string(bounds.y) + " " +
                   std::to_string(bounds.width) + " " + std::to_string(bounds.height) + " " +
                   (position ? "1 " : "0 ") + winrt::to_string(file.native());
    if (bus.Dispatch(Summon{ToolId::Pin, payload}) != Status::Ok)
        throw std::runtime_error("pin_unavailable");
}
} // namespace coop::ocr_translate
