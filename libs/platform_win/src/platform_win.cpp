// Purpose: Windows composition and low-latency system interfaces
// Layer: L1
// Thread: See platform_win.h
// Ownership: COM, hook and pipe lifetimes are scoped
// Entry: CompositionHost::render, HookBus::publish, create_user_pipe
// Contract: No allocation on hook path, no periodic idle work

#include <coop/platform_win.h>
#include "paste_detail.h"
#include <dwmapi.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <stdexcept>
#include <vector>

namespace coop::platform_win {
namespace {
constexpr UINT modifiers[]{VK_LSHIFT,VK_RSHIFT,VK_LCONTROL,VK_RCONTROL,VK_LMENU,VK_RMENU,
                           VK_LWIN,VK_RWIN,VK_SHIFT,VK_CONTROL,VK_MENU};

INPUT key_event(UINT vk, bool up, ULONG_PTR extra) noexcept {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = static_cast<WORD>(vk);
    input.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    input.ki.dwExtraInfo = extra;
    if (up) input.ki.dwFlags = KEYEVENTF_KEYUP;
    if ((vk >= VK_PRIOR && vk <= VK_DOWN) || (vk >= VK_LWIN && vk <= VK_APPS) ||
        vk == VK_INSERT || vk == VK_DELETE || vk == VK_RCONTROL || vk == VK_RMENU ||
        vk == VK_NUMLOCK || vk == VK_DIVIDE || vk == VK_SNAPSHOT || vk == VK_CANCEL ||
        (vk >= VK_BROWSER_BACK && vk <= VK_LAUNCH_APP2))
        input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    return input;
}

INPUT release_event(UINT vk, ULONG_PTR extra) noexcept {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwExtraInfo = extra;
    switch (vk) {
    case VK_LBUTTON: input.mi.dwFlags = MOUSEEVENTF_LEFTUP; break;
    case VK_RBUTTON: input.mi.dwFlags = MOUSEEVENTF_RIGHTUP; break;
    case VK_MBUTTON: input.mi.dwFlags = MOUSEEVENTF_MIDDLEUP; break;
    case VK_XBUTTON1: case VK_XBUTTON2:
        input.mi.dwFlags = MOUSEEVENTF_XUP;
        input.mi.mouseData = vk == VK_XBUTTON1 ? XBUTTON1 : XBUTTON2;
        break;
    default: return key_event(vk,true,extra);
    }
    return input;
}
}

void HeldKeyLedger::MarkDown(UINT vk) noexcept {
    if (vk < 256) words_[vk/64].fetch_or(std::uint64_t{1} << (vk%64),std::memory_order_acq_rel);
}

void HeldKeyLedger::MarkUp(UINT vk) noexcept {
    if (vk < 256) words_[vk/64].fetch_and(~(std::uint64_t{1} << (vk%64)),std::memory_order_acq_rel);
}

bool HeldKeyLedger::IsHeld(UINT vk) const noexcept {
    return vk < 256 && (words_[vk/64].load(std::memory_order_acquire) & (std::uint64_t{1} << (vk%64)));
}

bool HeldKeyLedger::ReleaseAllHeldKeys(Sender send, ULONG_PTR extra) noexcept {
    if (!send) return false;
    INPUT events[256];
    BYTE keys[256];
    UINT count = 0;
    for (UINT i=0; i<words_.size(); ++i) {
        auto bits = words_[i].exchange(0,std::memory_order_acq_rel);
        for (; bits; bits &= bits-1) {
            const auto vk = static_cast<BYTE>(64*i + std::countr_zero(bits));
            keys[count] = vk;
            events[count++] = release_event(vk,extra);
        }
    }
    if (!count) return true;
    const UINT sent = send(count,events,sizeof(INPUT));
    for (UINT i=sent; i<count; ++i) MarkDown(keys[i]);
    return sent == count;
}

namespace {
bool class_is(std::wstring_view name, std::wstring_view expected) noexcept {
    return name.size() == expected.size() && name.size() < 256 &&
        CompareStringOrdinal(name.data(),static_cast<int>(name.size()),
                             expected.data(),static_cast<int>(expected.size()),TRUE) == CSTR_EQUAL;
}

bool same_window(HWND window, DWORD thread, DWORD process, const wchar_t* name) noexcept {
    DWORD pid{};
    wchar_t actual[256]{};
    return window && thread && name && GetWindowThreadProcessId(window,&pid) == thread && pid == process &&
        GetClassNameW(window,actual,256) &&
        std::wstring_view(actual) == std::wstring_view(name, wcsnlen(name, 256));
}

bool valid_target(const FocusSnapshot& s) noexcept {
    return same_window(s.window,s.thread,s.process,s.window_class) &&
        (!s.focus || (same_window(s.focus,s.focus_thread,s.focus_process,s.focus_class) &&
                      (s.focus == s.window || IsChild(s.window,s.focus))));
}

bool focused(const FocusSnapshot& s) noexcept {
    GUITHREADINFO gui{sizeof(gui)};
    return valid_target(s) && GetGUIThreadInfo(s.thread,&gui) && gui.hwndActive == s.window &&
        gui.hwndFocus == s.focus && !(gui.flags & (GUI_INMENUMODE | GUI_INMOVESIZE)) &&
        GetForegroundWindow() == s.window;
}

}

bool detail::ReadSelection(const FocusSnapshot& s, DWORD& start, DWORD& end) noexcept {
    if (!s.focus) return false;
    if (!class_is(s.focus_class,L"Edit") && !class_is(s.focus_class,L"RichEdit20W") &&
        !class_is(s.focus_class,L"RICHEDIT50W") && !class_is(s.focus_class,L"RichEdit20A")) return false;
    // Never lend stack pointers to another local thread that could outlive a timeout.
    if (s.focus_thread == GetCurrentThreadId()) {
        SendMessageW(s.focus,EM_GETSEL,reinterpret_cast<WPARAM>(&start),reinterpret_cast<LPARAM>(&end));
        return true;
    }
    DWORD_PTR packed{};
    if (!SendMessageTimeoutW(s.focus,EM_GETSEL,0,0,SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT,
                             10,&packed) || static_cast<DWORD>(packed) == MAXDWORD) return false;
    start = LOWORD(packed);
    end = HIWORD(packed);
    return true;
}

PasteShortcut ClassifyPasteShortcut(std::wstring_view name) noexcept {
    if (class_is(name,L"CASCADIA_HOSTING_WINDOW_CLASS") ||
        class_is(name,L"org.wezfurlong.wezterm")) return PasteShortcut::CtrlShiftV;
    if (class_is(name,L"ConsoleWindowClass") || class_is(name,L"mintty") ||
        class_is(name,L"PuTTY") || class_is(name,L"KiTTY") || class_is(name,L"VirtualConsoleClass") ||
        class_is(name,L"VirtualConsoleClassMain")) return PasteShortcut::ShiftInsert;
    return PasteShortcut::CtrlV;
}

FocusSnapshot CaptureFocusSnapshot() noexcept {
    FocusSnapshot s{};
    s.window = GetForegroundWindow();
    if (!s.window) return {};
    s.thread = GetWindowThreadProcessId(s.window,&s.process);
    GUITHREADINFO gui{sizeof(gui)};
    if (!s.thread || !GetGUIThreadInfo(s.thread,&gui) || !GetClassNameW(s.window,s.window_class,256))
        return {};
    s.focus = gui.hwndFocus;
    s.caret = gui.hwndCaret;
    s.caret_rect = gui.rcCaret;
    s.has_cursor = GetCursorPos(&s.cursor) != FALSE;
    if (s.focus) {
        s.focus_thread = GetWindowThreadProcessId(s.focus,&s.focus_process);
        if (!s.focus_thread || !GetClassNameW(s.focus,s.focus_class,256)) return {};
        s.has_selection = detail::ReadSelection(s,s.selection_start,s.selection_end);
    }
    return focused(s) ? s : FocusSnapshot{};
}

namespace {
bool modifiers_up() noexcept {
    for (const UINT vk : modifiers)
        if (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) return false;
    return true;
}

bool release_modifiers(HeldKeyLedger& owned, ULONG_PTR extra) noexcept {
    INPUT events[std::size(modifiers)];
    UINT count = 0;
    for (const UINT vk : modifiers)
        if (owned.IsHeld(vk)) events[count++] = key_event(vk,true,extra);
    if (!count) return true;
    const UINT sent = SendInput(count,events,sizeof(INPUT));
    for (UINT i=0; i<sent; ++i) owned.MarkUp(events[i].ki.wVk);
    return sent == count;
}

bool unchanged_selection(const FocusSnapshot& s) noexcept {
    DWORD start{}, end{};
    return !s.has_selection || (detail::ReadSelection(s,start,end) &&
        start == s.selection_start && end == s.selection_end);
}
}

bool RestoreFocusAndSettle(const FocusSnapshot& s, HeldKeyLedger* owned, ULONG_PTR extra) noexcept {
    if (!valid_target(s) || !IsWindowVisible(s.window) || IsIconic(s.window) ||
        !IsWindowEnabled(s.window)) return false;
    const auto previous = GetForegroundWindow();
    if (previous != s.window) {
        DWORD pid{};
        if (previous && (!GetWindowThreadProcessId(previous,&pid) || pid != GetCurrentProcessId()))
            return false;
        // Activation can finish asynchronously. Never bypass the foreground lock.
        SetForegroundWindow(s.window);
    }
    if (s.focus && s.focus_thread == GetCurrentThreadId() && GetForegroundWindow() == s.window &&
        GetFocus() != s.focus && valid_target(s)) SetFocus(s.focus);

    using namespace std::chrono;
    const auto begin = steady_clock::now();
    std::this_thread::sleep_until(begin + milliseconds(15));
    bool attempted = false;
    for (;;) {
        const auto foreground = GetForegroundWindow();
        if (foreground && foreground != previous && foreground != s.window) return false;
        if (focused(s)) {
            if (!attempted && owned) {
                attempted = true;
                if (!release_modifiers(*owned,extra)) return false;
            }
            if (modifiers_up()) return unchanged_selection(s) && focused(s) && modifiers_up();
        }
        if (steady_clock::now() >= begin + milliseconds(35)) return false;
        std::this_thread::sleep_for(milliseconds(2));
    }
}

bool SendPasteShortcut(const FocusSnapshot& s, HeldKeyLedger& owned, ULONG_PTR extra) noexcept {
    if (!RestoreFocusAndSettle(s,&owned,extra)) return false;
    auto shortcut = ClassifyPasteShortcut(s.window_class);
    if (shortcut == PasteShortcut::CtrlV) shortcut = ClassifyPasteShortcut(s.focus_class);
    const int key = shortcut == PasteShortcut::ShiftInsert ? VK_INSERT : 'V';
    if (owned.IsHeld(key) || (GetAsyncKeyState(key) & 0x8000) || !modifiers_up() || !focused(s))
        return false;
    return detail::SendChord(shortcut,owned,extra,::SendInput);
}

bool detail::SendChord(PasteShortcut shortcut, HeldKeyLedger& owned, ULONG_PTR extra,
                       HeldKeyLedger::Sender send) noexcept {
    if (!send) return false;
    UINT keys[3];
    UINT n = 0;
    if (shortcut != PasteShortcut::ShiftInsert) keys[n++] = VK_LCONTROL;
    if (shortcut != PasteShortcut::CtrlV) keys[n++] = VK_LSHIFT;
    keys[n++] = shortcut == PasteShortcut::ShiftInsert ? VK_INSERT : 'V';
    INPUT chord[6];
    for (UINT i=0; i<n; ++i) {
        chord[i] = key_event(keys[i],false,extra);
        chord[2*n-1-i] = key_event(keys[i],true,extra);
    }
    const UINT sent = send(2*n,chord,sizeof(INPUT));
    if (sent >= 2*n) return sent == 2*n;
    // Only unwind the inserted prefix, never release unrelated remappings.
    const UINT remaining = sent <= n ? sent : 2*n-sent;
    if (remaining) {
        const UINT released = send(remaining,chord+2*n-remaining,sizeof(INPUT));
        for (UINT i=released; i<remaining; ++i) owned.MarkDown(keys[remaining-1-i]);
    }
    return false;
}

HRESULT TrimDxgiDevice(IUnknown* device) noexcept {
    if (!device) return E_POINTER;
    ComPtr<IDXGIDevice3> dxgi;
    const auto hr = device->QueryInterface(IID_PPV_ARGS(dxgi.GetAddressOf()));
    if (FAILED(hr)) return hr;
    dxgi->Trim();
    return S_OK;
}

HRESULT apply_mica(HWND window, bool dark) noexcept {
    if (!window || !IsWindow(window)) return E_INVALIDARG;
    const BOOL mode = dark ? TRUE : FALSE;
    HRESULT dark_hr = DwmSetWindowAttribute(window,20,&mode,sizeof(mode));
    if (FAILED(dark_hr)) dark_hr = DwmSetWindowAttribute(window,19,&mode,sizeof(mode));
    const DWORD main_window = 2;
    const MARGINS glass{-1,-1,-1,-1};
    const HRESULT mica_hr = DwmSetWindowAttribute(window,38,&main_window,sizeof(main_window));
    if (SUCCEEDED(mica_hr)) return DwmExtendFrameIntoClientArea(window,&glass);

    // Win10 / pre-22H2 fallback: try SetWindowCompositionAttribute accent, or degrade gracefully.
    struct AccentPolicy { DWORD state, flags, color, animation; };
    struct CompositionAttrib { DWORD attrib; void* data; SIZE_T size; };
    using SetWcaFn = BOOL(WINAPI*)(HWND,CompositionAttrib*);
    bool applied_fallback = false;
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        if (const auto set_wca = reinterpret_cast<SetWcaFn>(
                GetProcAddress(user32,"SetWindowCompositionAttribute"))) {
            const DWORD color = dark ? 0xC21E1C1Cu : 0xCCF2F5F6u;
            AccentPolicy policy{4 /*ACCENT_ENABLE_ACRYLICBLURBEHIND*/,2,color,0};
            CompositionAttrib data{19 /*WCA_ACCENT_POLICY*/,&policy,sizeof(policy)};
            applied_fallback = set_wca(window,&data) != FALSE;
            if (!applied_fallback) {
                policy.state = 3 /*ACCENT_ENABLE_BLURBEHIND*/;
                applied_fallback = set_wca(window,&data) != FALSE;
            }
        }
    }
    if (applied_fallback) {
        (void)DwmExtendFrameIntoClientArea(window,&glass);
        return S_FALSE;
    }
    return SUCCEEDED(dark_hr) ? S_FALSE : mica_hr;
}

void CompositionHost::release() noexcept {
    if (dc_) dc_->SetTarget(nullptr);
    if (visual_) (void)visual_->SetContent(nullptr);
    if (target_) (void)target_->SetRoot(nullptr);
    if (composition_) (void)composition_->Commit();
    visual_.Reset();
    target_.Reset();
    composition_.Reset();
    swap_.Reset();
    dc_.Reset();
    if (gpu_) (void)TrimDxgiDevice(gpu_.Get());
    gpu_.Reset();
    text_.Reset();
    width_ = height_ = dpi_ = 0;
}

void CompositionHost::trim() noexcept {
    if (rendering_) return;
    if (dc_) {
        ComPtr<ID2D1Device> device;
        dc_->GetDevice(&device);
        if (device) device->ClearResources(0);
    }
    if (gpu_) (void)TrimDxgiDevice(gpu_.Get());
}

#define COOP_CHECK_HR(expr) do { const HRESULT status_ = (expr); if (FAILED(status_)) return status_; } while (false)

HRESULT CompositionHost::create(UINT width, UINT height, UINT dpi) noexcept {
    auto make_gpu = [&](D3D_DRIVER_TYPE driver) {
        return D3D11CreateDevice(nullptr,driver,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,0,D3D11_SDK_VERSION,gpu_.ReleaseAndGetAddressOf(),nullptr,nullptr);
    };
    if (FAILED(make_gpu(D3D_DRIVER_TYPE_HARDWARE))) COOP_CHECK_HR(make_gpu(D3D_DRIVER_TYPE_WARP));
    ComPtr<IDXGIDevice> dxgi;
    COOP_CHECK_HR(gpu_.As(&dxgi));
    ComPtr<IDXGIAdapter> adapter;
    COOP_CHECK_HR(dxgi->GetAdapter(&adapter));
    ComPtr<IDXGIFactory2> factory;
    COOP_CHECK_HR(adapter->GetParent(IID_PPV_ARGS(&factory)));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    COOP_CHECK_HR(factory->CreateSwapChainForComposition(gpu_.Get(),&desc,nullptr,&swap_));
    ComPtr<ID2D1Device> device;
    COOP_CHECK_HR(D2D1CreateDevice(dxgi.Get(),nullptr,&device));
    ComPtr<ID2D1DeviceContext> base;
    COOP_CHECK_HR(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,&base));
    COOP_CHECK_HR(base.As(&dc_));
    COOP_CHECK_HR(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(text_.GetAddressOf())));
    COOP_CHECK_HR(attach_buffer(dpi));
    COOP_CHECK_HR(DCompositionCreateDevice(dxgi.Get(),IID_PPV_ARGS(&composition_)));
    COOP_CHECK_HR(composition_->CreateTargetForHwnd(window_,TRUE,&target_));
    COOP_CHECK_HR(composition_->CreateVisual(&visual_));
    COOP_CHECK_HR(visual_->SetContent(swap_.Get()));
    COOP_CHECK_HR(target_->SetRoot(visual_.Get()));
    COOP_CHECK_HR(composition_->Commit());
    width_ = width;
    height_ = height;
    dpi_ = dpi;
    ++generation_;
    return S_OK;
}

HRESULT CompositionHost::attach_buffer(UINT dpi) noexcept {
    ComPtr<IDXGISurface> surface;
    COOP_CHECK_HR(swap_->GetBuffer(0,IID_PPV_ARGS(&surface)));
    const auto scale = static_cast<float>(dpi);
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),scale,scale);
    ComPtr<ID2D1Bitmap1> bitmap;
    COOP_CHECK_HR(dc_->CreateBitmapFromDxgiSurface(surface.Get(),&props,&bitmap));
    dc_->SetTarget(bitmap.Get());
    dc_->SetDpi(scale,scale);
    return S_OK;
}
#undef COOP_CHECK_HR

HRESULT CompositionHost::render(UINT width, UINT height, UINT dpi, Draw draw, void* state) noexcept {
    if (rendering_) return D2DERR_WRONG_STATE;
    if (!draw || !dpi || !IsWindow(window_)) return E_INVALIDARG;
    if (!width || !height) return S_FALSE;
    rendering_ = true;
    struct Finish {
        CompositionHost& host;
        ~Finish() {
            if (host.invalidated_) host.release();
            host.invalidated_ = host.rendering_ = false;
        }
    } finish{*this};
    if (dc_) {
        if (width != width_ || height != height_) {
            dc_->SetTarget(nullptr);
            const auto resized = swap_->ResizeBuffers(0,width,height,DXGI_FORMAT_UNKNOWN,0);
            if (FAILED(resized) || FAILED(attach_buffer(dpi))) {
                release();
            } else {
                width_ = width;
                height_ = height;
                dpi_ = dpi;
                ++generation_;
            }
        } else if (dpi != dpi_) {
            const auto scale = static_cast<float>(dpi);
            dc_->SetDpi(scale,scale);
            dpi_ = dpi;
        }
    }
    HRESULT hr = E_FAIL;
    for (int attempt=0; attempt<2; ++attempt) {
        if (!dc_) {
            hr = create(width,height,dpi);
            if (FAILED(hr)) { release(); return hr; }
        }
        BOOL valid{};
        hr = composition_->CheckDeviceState(&valid);
        if (SUCCEEDED(hr) && !valid) hr = DXGI_ERROR_DEVICE_REMOVED;
        if (SUCCEEDED(hr)) {
            dc_->BeginDraw();
            draw(dc_.Get(),text_.Get(),generation_,state);
            hr = dc_->EndDraw();
            if (std::exchange(invalidated_,false) && SUCCEEDED(hr)) hr = D2DERR_RECREATE_TARGET;
            if (SUCCEEDED(hr)) hr = swap_->Present(1,0);
        }
        if (SUCCEEDED(hr)) return hr;
        const bool lost = hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_RESET ||
            hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_HUNG ||
            (gpu_ && FAILED(gpu_->GetDeviceRemovedReason()));
        release();
        if (!lost) break;
    }
    return hr;
}

struct VSyncClock::State {
    std::mutex mutex;
    std::condition_variable wake;
    bool pending{}, stopping{}, waiting_for_frame{};
    std::uint64_t epoch{}, completed{};
    std::thread::id ticking;

    void run(Tick tick, void* state) {
        std::unique_lock lock(mutex);
        unsigned fast_streak = 0;
        for (;;) {
            wake.wait(lock,[this] { return stopping || pending; });
            if (stopping) return;
            pending = false;
            waiting_for_frame = true;
            const auto stamp = epoch;
            lock.unlock();
            const auto before = std::chrono::steady_clock::now();
            const auto hr = DwmFlush();
            const auto elapsed = std::chrono::steady_clock::now() - before;
            lock.lock();
            const bool fast = SUCCEEDED(hr) && elapsed < std::chrono::milliseconds(2);
            fast_streak = fast ? (fast_streak < 8 ? fast_streak + 1 : 8) : 0;
            if (FAILED(hr) || fast_streak >= 2) {
                const auto backoff = (FAILED(hr) || fast_streak >= 3)
                    ? std::chrono::milliseconds(16)
                    : std::chrono::milliseconds(8);
                wake.wait_for(lock,backoff,[this,stamp] { return stopping || stamp != epoch; });
            }
            waiting_for_frame = false;
            if (stopping) return;
            if (stamp != epoch) continue;
            ticking = std::this_thread::get_id();
            lock.unlock();
            tick(state);
            lock.lock();
            ticking = {};
            ++completed;
            wake.notify_all();
        }
    }
};

VSyncClock::VSyncClock(Tick tick, void* state) {
    if (!tick) throw std::invalid_argument("missing VSync callback");
    state_ = std::make_shared<State>();
    worker_ = std::thread(&State::run,state_,tick,state);
}
VSyncClock::~VSyncClock() {
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping = true;
        state_->wake.notify_all();
    }
    // The worker owns its State until run returns, even on self-destruction.
    if (worker_.joinable()) {
        if (worker_.get_id()==std::this_thread::get_id()) worker_.detach();
        else worker_.join();
    }
}
void VSyncClock::request() {
    const auto s = state_;
    std::lock_guard lock(s->mutex);
    if (s->stopping || s->pending) return;
    s->pending = true;
    s->wake.notify_one();
}
void VSyncClock::cancel() {
    const auto s = state_;
    std::unique_lock lock(s->mutex);
    s->pending = false;
    ++s->epoch;
    if (s->waiting_for_frame) s->wake.notify_all();
    if (s->ticking != std::thread::id{} && s->ticking != std::this_thread::get_id()) {
        const auto before = s->completed;
        s->wake.wait(lock,[&] { return s->completed != before; });
    }
}

// The SPSC queue checks its index atomics. Keep the overflow path lock-free too.
static_assert(std::atomic_uint64_t::is_always_lock_free && std::is_trivially_copyable_v<InputEvent>);

namespace {
using Pipe = Result<UniqueHandle>;
std::wstring pipe_name(std::wstring_view endpoint) {
    if (endpoint.empty() || endpoint.size()>200 ||
        endpoint.find_first_of(L"\\/:") != endpoint.npos || endpoint.find(L'\0') != endpoint.npos) return {};
    return LR"(\\.\pipe\CoopTools.)" + std::wstring(endpoint);
}
DWORD verify_pipe_owner(HANDLE pipe) noexcept {
    alignas(SECURITY_DESCRIPTOR) BYTE inline_sd[256]{};
    PSECURITY_DESCRIPTOR sd = inline_sd;
    std::vector<std::byte> heap_sd;
    DWORD needed{};
    if (!GetKernelObjectSecurity(pipe,OWNER_SECURITY_INFORMATION,sd,
                                 static_cast<DWORD>(sizeof(inline_sd)),&needed)) {
        const DWORD err = GetLastError();
        if (err != ERROR_INSUFFICIENT_BUFFER || !needed) return err ? err : ERROR_ACCESS_DENIED;
        try { heap_sd.resize(needed); } catch (...) { return ERROR_OUTOFMEMORY; }
        sd = heap_sd.data();
        if (!GetKernelObjectSecurity(pipe,OWNER_SECURITY_INFORMATION,sd,needed,&needed)) {
            const DWORD retry_err = GetLastError();
            return retry_err ? retry_err : ERROR_ACCESS_DENIED;
        }
    }
    PSID owner{};
    BOOL defaulted = FALSE;
    if (!GetSecurityDescriptorOwner(sd,&owner,&defaulted)) {
        const DWORD err = GetLastError();
        return err ? err : ERROR_ACCESS_DENIED;
    }
    if (!owner) return ERROR_ACCESS_DENIED;
    alignas(TOKEN_USER) BYTE token[sizeof(TOKEN_USER)+SECURITY_MAX_SID_SIZE]{};
    DWORD size{};
    if (!GetTokenInformation(GetCurrentProcessToken(),TokenUser,token,sizeof(token),&size)) {
        const DWORD err = GetLastError();
        return err ? err : ERROR_ACCESS_DENIED;
    }
    const PSID self = reinterpret_cast<TOKEN_USER*>(token)->User.Sid;
    return EqualSid(owner,self) ? ERROR_SUCCESS : ERROR_ACCESS_DENIED;
}
}
Pipe create_user_pipe(std::wstring_view endpoint, bool overlapped) {
    const auto name = pipe_name(endpoint);
    if (name.empty()) return Pipe::fail(ERROR_INVALID_NAME);
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&raw)) return Pipe::fail(GetLastError());
    UniqueHandle token(raw);
    DWORD bytes{};
    GetTokenInformation(raw,TokenUser,nullptr,0,&bytes);
    if (!bytes) return Pipe::fail(GetLastError());
    std::vector<std::byte> storage(bytes);
    if (!GetTokenInformation(raw,TokenUser,storage.data(),bytes,&bytes)) return Pipe::fail(GetLastError());
    const auto sid = reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid;
    alignas(ACL) BYTE acl_bytes[sizeof(ACL)+sizeof(ACCESS_ALLOWED_ACE)+SECURITY_MAX_SID_SIZE]{};
    auto* acl = reinterpret_cast<ACL*>(acl_bytes);
    SECURITY_DESCRIPTOR sd{};
    if (!InitializeAcl(acl,sizeof(acl_bytes),ACL_REVISION) ||
        !AddAccessAllowedAce(acl,ACL_REVISION,FILE_GENERIC_READ | FILE_GENERIC_WRITE,sid) ||
        !InitializeSecurityDescriptor(&sd,SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&sd,TRUE,acl,FALSE) ||
        !SetSecurityDescriptorControl(&sd,SE_DACL_PROTECTED,SE_DACL_PROTECTED))
        return Pipe::fail(GetLastError());
    SECURITY_ATTRIBUTES sa{sizeof(sa),&sd,FALSE};
    const DWORD flags = PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | (overlapped ? FILE_FLAG_OVERLAPPED : 0);
    UniqueHandle pipe(CreateNamedPipeW(name.c_str(),flags,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,65536,65536,0,&sa));
    if (!pipe) return Pipe::fail(GetLastError());
    return Pipe::ok(std::move(pipe));
}
Pipe open_user_pipe(std::wstring_view endpoint, bool overlapped) {
    const auto name = pipe_name(endpoint);
    if (name.empty()) return Pipe::fail(ERROR_INVALID_NAME);
    const DWORD flags = SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION | (overlapped ? FILE_FLAG_OVERLAPPED : 0);
    constexpr ULONGLONG kBusyBudgetMs = 250;
    const ULONGLONG deadline = GetTickCount64() + kBusyBudgetMs;
    UniqueHandle pipe;
    for (;;) {
        pipe.reset(CreateFileW(name.c_str(),GENERIC_READ | GENERIC_WRITE,0,nullptr,OPEN_EXISTING,flags,nullptr));
        if (pipe) break;
        const DWORD err = GetLastError();
        if (err != ERROR_PIPE_BUSY) return Pipe::fail(err);
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) return Pipe::fail(ERROR_PIPE_BUSY);
        const DWORD slice = static_cast<DWORD>((std::min<ULONGLONG>)(50,deadline - now));
        if (!WaitNamedPipeW(name.c_str(),slice)) {
            const DWORD wait_err = GetLastError();
            if (wait_err != ERROR_SEM_TIMEOUT && wait_err != ERROR_PIPE_BUSY)
                return Pipe::fail(wait_err);
        }
    }
    if (const DWORD owner_err = verify_pipe_owner(pipe.get()); owner_err != ERROR_SUCCESS)
        return Pipe::fail(owner_err);
    return Pipe::ok(std::move(pipe));
}
}
