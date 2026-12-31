// Purpose: Process or timer bound power request and excluded soft night overlay
// Entry: awake
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#include "hud.h"
#include "actions.h"
#include "feedback.h"
#include "process.h"
#include <dwmapi.h>
namespace coop::dev_inspector {
namespace {
class Shade final : public Window {
    bool position() {
        return SetWindowPos(hwnd, HWND_TOPMOST, GetSystemMetrics(SM_XVIRTUALSCREEN),
                            GetSystemMetrics(SM_YVIRTUALSCREEN), GetSystemMetrics(SM_CXVIRTUALSCREEN),
                            GetSystemMetrics(SM_CYVIRTUALSCREEN), SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE;
    }
    LRESULT message(UINT msg, WPARAM w, LPARAM l) override {
        if (msg == WM_NCHITTEST)
            return HTTRANSPARENT;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps{};
            const auto dc = BeginPaint(hwnd, &ps);
            SetDCBrushColor(dc, RGB(28, 14, 6));
            FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            EndPaint(hwnd, &ps);
            return 0;
        }
        if (msg == WM_DISPLAYCHANGE || msg == WM_DWMCOMPOSITIONCHANGED || msg == WM_DPICHANGED) {
            if (!excluded(hwnd) || !position()) {
                close();
                failure();
            }
            return 0;
        }
        return Window::message(msg, w, l);
    }

  public:
    ~Shade() override { close(); }
    Status status() const noexcept {
        if (!hwnd)
            return Status::Unsupported;
        DWORD affinity{};
        return IsWindowVisible(hwnd) && GetWindowDisplayAffinity(hwnd, &affinity) &&
                       affinity == WDA_EXCLUDEFROMCAPTURE ? ok : fail;
    }
    Status show(unsigned percent) {
        if (!percent) {
            close();
            return hwnd ? fail : ok;
        }
        BOOL composition = FALSE;
        if (FAILED(DwmIsCompositionEnabled(&composition)) || !composition)
            return Status::Unsupported;
        if (!hwnd &&
            !create(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST))
            return fail;
        if (!SetLayeredWindowAttributes(hwnd, 0, shadeAlpha(percent), LWA_ALPHA) ||
            !excluded(hwnd) || !position()) {
            close();
            return Status::Unsupported;
        }
        if (status() != ok) {
            close();
            return fail;
        }
        return ok;
    }
};
class Slider final : public Hud {
  public:
    void unhook() noexcept {
        if (open == this)
            open = nullptr;
        if (hook)
            UnhookWindowsHookEx(std::exchange(hook, nullptr));
    }
  private:
    Shade &shade;
    unsigned percent{};
    ComPtr<IDWriteTextFormat> font;
    inline static thread_local Slider *open{};
    HHOOK hook{};
    static LRESULT CALLBACK outside(int code, WPARAM msg, LPARAM data) noexcept {
        // A non-activating window can lose mouse delivery outside its bounds.
        if (code == HC_ACTION && open && (msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP) &&
            GetCapture() == open->hwnd) {
            auto point = reinterpret_cast<const MSLLHOOKSTRUCT *>(data)->pt;
            RECT client{};
            if (ScreenToClient(open->hwnd, &point) && GetClientRect(open->hwnd, &client) &&
                !PtInRect(&client, point))
                PostMessageW(open->hwnd, static_cast<UINT>(msg), 0, MAKELPARAM(point.x, point.y));
        }
        if (code == HC_ACTION && open && (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN ||
                                          msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN)) {
            RECT bounds{};
            if (!GetWindowRect(open->hwnd, &bounds) ||
                !PtInRect(&bounds, reinterpret_cast<const MSLLHOOKSTRUCT *>(data)->pt))
                PostMessageW(open->hwnd, WM_CLOSE, 0, 0);
        }
        return CallNextHookEx(nullptr, code, msg, data);
    }
    void draw(ID2D1RenderTarget *canvas) override {
        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(canvas->CreateSolidColorBrush(theme->colors.text, &brush)))
            throw std::runtime_error("slider");
        auto label = local("dimmer.level", L"暗屏强度", L"Dimming");
        label += std::format(L"   {}%", percent);
        canvas->DrawText(label.data(), static_cast<UINT32>(label.size()), font.Get(),
                         D2D1::RectF(20, 10, 244, 34), brush.Get());
        const float x = 20.f + 224.f * (percent - 1) / 94.f;
        brush->SetColor(theme->colors.text2);
        canvas->DrawLine({20, 51}, {244, 51}, brush.Get(), 3);
        brush->SetColor(theme->colors.accent);
        canvas->DrawLine({20, 51}, {x, 51}, brush.Get(), 4);
        canvas->FillEllipse({{x, 51}, 8, 8}, brush.Get());
    }
    LRESULT message(UINT msg, WPARAM w, LPARAM l) override {
        if (msg == WM_DESTROY) {
            unhook();
            font.Reset();
        }
        if (msg == WM_DISPLAYCHANGE || msg == WM_DWMCOMPOSITIONCHANGED || msg == WM_DPICHANGED) {
            if (!excluded(hwnd)) {
                close();
                failure();
                return 0;
            }
            if (msg == WM_DWMCOMPOSITIONCHANGED) {
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        if (msg == WM_MOUSEACTIVATE)
            return MA_NOACTIVATE;
        if (msg == WM_LBUTTONDOWN)
            SetCapture(hwnd);
        if (msg == WM_LBUTTONDOWN || ((msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP) && GetCapture() == hwnd)) {
            auto value = shadePercent(MulDiv(static_cast<short>(LOWORD(l)), 96, GetDpiForWindow(hwnd)));
            if (msg == WM_LBUTTONUP)
                ReleaseCapture();
            if (!shade.hwnd || !SetLayeredWindowAttributes(shade.hwnd, 0, shadeAlpha(value), LWA_ALPHA)) {
                close();
                failure();
            } else {
                percent = value;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        return Hud::message(msg, w, l);
    }
  public:
    explicit Slider(Shade &owner) : shade(owner) {}
    ~Slider() override { clear(); }
    bool show(unsigned value) {
        percent = value;
        if (hwnd) {
            InvalidateRect(hwnd, nullptr, FALSE);
            return SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) != FALSE;
        }
        POINT anchor{};
        // Keep the control above its owner and dispose it with the shade on display loss.
        if (open || !GetCursorPos(&anchor) ||
            !create(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, WS_POPUP, L"Co-op Tools", shade.hwnd) ||
            !warmSurface(264, 76) || !excluded(hwnd) ||
            FAILED(ui_d2d::CreateHudTextFormat(write.Get(), L"暗屏 Dimming", theme->typography.uiFontFamily,
                                               14, DWRITE_FONT_WEIGHT_NORMAL, false, font.ReleaseAndGetAddressOf())))
            return false;
        open = this;
        hook = SetWindowsHookExW(WH_MOUSE_LL, outside, GetModuleHandleW(nullptr), 0);
        if (!hook || !place(anchor, 264, 76)) {
            unhook();
            clear();
            return false;
        }
        return true;
    }
};
class Caffeine final : public Module, public Window {
    Shade shade;
    Slider slider{shade};
    Handle power;
    AwakeExpiry expiry;
    ConfirmGate confirmGate;
    unsigned defaultDim{25}, defaultMinutes{60};
    bool releasePower() noexcept {
        expiry.cancel();
        if (!power)
            return true;
        const auto reset = SetThreadExecutionState(ES_CONTINUOUS);
        const auto cleared = PowerClearRequest(power.get(), PowerRequestSystemRequired);
        power.reset();
        return reset && cleared;
    }
    bool stop() noexcept {
        const bool cleared = releasePower();
        close();
        return cleared;
    }
    Status start(unsigned minutes, Handle process = {}) {
        if (!hwnd && !create(0, 0, L"", HWND_MESSAGE))
            return fail;
        if (!power) {
            auto reason = local("awake.reason", L"Co-op Tools · 保持唤醒", L"Co-op Tools · Keep awake");
            REASON_CONTEXT context{};
            context.Version = POWER_REQUEST_CONTEXT_VERSION;
            context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
            context.Reason.SimpleReasonString = reason.data();
            Handle request(PowerCreateRequest(&context));
            if (!request || request.get() == INVALID_HANDLE_VALUE ||
                !PowerSetRequest(request.get(), PowerRequestSystemRequired)) {
                close();
                return fail;
            }
            power = std::move(request);
        }
        if (!SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED) ||
            !expiry.arm(hwnd, 60000U * minutes, std::move(process))) {
            stop();
            return fail;
        }
        return ok;
    }
    LRESULT message(UINT msg, WPARAM w, LPARAM l) override {
        if (msg == WM_DESTROY)
            releasePower();
        if (msg == AwakeExpiry::signal) {
            if (power && expiry.consume(w))
                report(stop() ? ok : fail, false);
            return 0;
        }
        return Window::message(msg, w, l);
    }
    Status report(Status result, bool enabled, bool dim = false) noexcept {
        if (result != ok)
            return failure(result);
        if (dim)
            toast(enabled ? "toast.dimmer.on" : "toast.dimmer.off");
        else
            toast(enabled ? "toast.awake.on" : "toast.awake.off");
        return ok;
    }
    Status dimmer(unsigned value) {
        if (!value) {
            slider.clear();
            return shade.hwnd ? report(shade.show(0), false, true) : ok;
        }
        const auto status = shade.show(value);
        if (status == ok && slider.show(value))
            return ok;
        slider.clear();
        shade.close();
        return failure(status == ok ? fail : status);
    }
  public:
    void OnUnhook() noexcept override { slider.unhook(); }
    ~Caffeine() override { OnDismiss(); }
    void OnDismiss() noexcept override {
        confirmGate.invalidate();
        stop();
        slider.clear();
        shade.close();
    }
    Status run(View s) override {
        unsigned value{};
        if (s.starts_with("config ")) {
            s.remove_prefix(7);
            if (s.starts_with("dimmer_percent "))
                s.remove_prefix(15);
            else if (s.starts_with("dim "))
                s.remove_prefix(4);
            else if (s.starts_with("awake_minutes ")) {
                if (!parse(s.substr(14), value) || !value || value > 1440)
                    return invalid;
                defaultMinutes = value;
                return power && !expiry.processBound() ? start(value) : ok;
            }
            if (!parse(s, value) || !value || value > 95)
                return invalid;
            defaultDim = value;
            if (!shade.hwnd)
                return ok;
            const auto status = shade.show(value);
            if (status != ok) {
                slider.clear();
                shade.close();
                return failure(status);
            }
            if (slider.hwnd && IsWindowVisible(slider.hwnd) && !slider.show(value)) {
                slider.clear();
                return failure();
            }
            return ok;
        }
        if (s == "status awake")
            return power && expiry.active() ? ok : Status::Unsupported;
        if (s == "status dim")
            return shade.status();
        if (s == "off") {
            confirmGate.invalidate();
            const bool dimmed = shade.hwnd != nullptr;
            const bool awakeNow = power != nullptr;
            const bool cleared = stop();
            slider.clear();
            if (shade.show(0) != ok || !cleared)
                return failure();
            if (dimmed && awakeNow) {
                const auto text = ui_d2d::ResolveHudText("toast.awake.off") + L" · " +
                                  ui_d2d::ResolveHudText("toast.dimmer.off");
                ui_d2d::ShowGlobalToast(text);
            } else if (awakeNow || dimmed)
                report(ok, false, dimmed);
            return ok;
        }
        if (s == "sleep" || ((s.empty() || s == "awake") && power)) {
            confirmGate.invalidate();
            return report(stop() ? ok : fail, false);
        }
        if (s.empty() || s == "awake") {
            if (confirmGate.busy())
                return Status::Busy;
            return report(start(defaultMinutes), true);
        }
        if (s == "dim")
            return dimmer(shade.hwnd ? 0 : defaultDim);
        if (s.starts_with("dim ") && parse(s.substr(4), value) && value <= 95)
            return dimmer(value);
        if (s.starts_with("awake ") && parse(s.substr(6), value) && value && value <= 1440) {
            if (confirmGate.busy())
                return Status::Busy;
            return report(start(value), true);
        }
        if (s.starts_with("bind ") && parse(s.substr(5), value) && value > 4) {
            auto scope = confirmGate.enter();
            if (!scope)
                return Status::Busy;
            Handle h(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, value));
            const auto id = identify(h.get());
            if (!id || id->pid != value)
                return failure();
            ui_d2d::AcrylicConfirmRequest request;
            request.title = local("confirm.awake.title", L"绑定防休眠进程", L"Keep awake for a process");
            request.message = local("confirm.awake.body", L"保持唤醒直到此进程退出？",
                                    L"Keep the computer awake until this process exits?");
            request.message += std::format(L"\nPID {}\n{}", value, id->path);
            request.confirmLabel = local("confirm.awake.action", L"绑定进程", L"Bind process");
            request.destructive = false;
            request.cancelOnDeactivate = true;
            request.revalidateBeforeConfirm = [&] { return scope.valid() && identify(h.get()) == id; };
            const auto answer = ui_d2d::ShowAcrylicConfirm(request);
            if (!scope.valid())
                return Status::Busy;
            if (answer == ui_d2d::AcrylicConfirmResult::Cancelled) {
                cancelled();
                return Status::Busy;
            }
            if (answer != ui_d2d::AcrylicConfirmResult::Confirmed || identify(h.get()) != id)
                return failure();
            return report(start(0, std::move(h)), true);
        }
        return invalid;
    }
};
} // namespace
std::unique_ptr<IToolModule> awake() { return std::make_unique<Caffeine>(); }
} // namespace coop::dev_inspector
