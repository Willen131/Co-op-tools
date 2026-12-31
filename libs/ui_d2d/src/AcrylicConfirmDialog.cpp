// Purpose: Self-drawn acrylic default-cancel confirmation dialog replacing all system MessageBox prompts.
// Entry: AcrylicConfirmState, MeasureConfirmDialog, DrawConfirmDialog, ShowAcrylicConfirm.
// Layer: L2 libs/ui_d2d
// Thread: AcrylicConfirmState is pure state; Measure/Draw/ShowAcrylicConfirm are UI-Thread affine.
// Ownership: RAII AcrylicSurface, SvgIconCache, HWND, and owner enable-state guard.
// License: GPL-3.0

#include "coop/ui_d2d/Acrylic.h"

#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>

namespace coop::ui_d2d {
namespace {

using Microsoft::WRL::ComPtr;

constexpr const wchar_t* kConfirmWindowClass = L"CoopTools_AcrylicConfirmDialog_v1";
constexpr UINT kMsgConfirmTheme = WM_APP + 0x71;

bool PointInRectF(D2D1_RECT_F r, float x, float y) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

HRESULT CreateWrappedLayout(
    IDWriteFactory* dwrite,
    std::wstring_view text,
    std::wstring_view fontFamily,
    float fontSizeDip,
    DWRITE_FONT_WEIGHT weight,
    float maxWidthDip,
    IDWriteTextLayout** outLayout,
    DWRITE_TEXT_METRICS* outMetrics) noexcept {
    if (!dwrite || !outLayout || !outMetrics) return E_INVALIDARG;
    ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = CreateHudTextFormat(dwrite, text, fontFamily, fontSizeDip, weight, false, &fmt);
    if (FAILED(hr)) return hr;
    hr = fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    if (FAILED(hr)) return hr;
    ComPtr<IDWriteTextLayout> layout;
    hr = dwrite->CreateTextLayout(
        text.data(), static_cast<UINT32>(text.size()), fmt.Get(),
        std::max(40.0f, maxWidthDip), 4000.0f, &layout);
    if (FAILED(hr)) return hr;
    hr = layout->GetMetrics(outMetrics);
    if (FAILED(hr)) return hr;
    *outLayout = layout.Detach();
    return S_OK;
}

std::wstring EffectiveCancelLabel(const AcrylicConfirmRequest& req) {
    return req.cancelLabel.empty() ? ResolveHudText("common.cancel") : req.cancelLabel;
}

std::wstring EffectiveConfirmLabel(const AcrylicConfirmRequest& req) {
    return req.confirmLabel.empty() ? ResolveHudText("common.confirm") : req.confirmLabel;
}

} // namespace

AcrylicConfirmState::AcrylicConfirmState(std::function<bool()> revalidate) noexcept
    : focus_(ConfirmFocusTarget::Cancel), revalidate_(std::move(revalidate)) {}

void AcrylicConfirmState::OnKeyDown(UINT vk) noexcept {
    if (outcome_.has_value()) return;
    switch (vk) {
        case VK_ESCAPE:
            outcome_ = AcrylicConfirmResult::Cancelled;
            break;
        case VK_TAB:
        case VK_LEFT:
        case VK_RIGHT:
            focus_ = (focus_ == ConfirmFocusTarget::Cancel)
                ? ConfirmFocusTarget::Confirm
                : ConfirmFocusTarget::Cancel;
            break;
        case VK_RETURN:
        case VK_SPACE:
            if (focus_ == ConfirmFocusTarget::Cancel) {
                outcome_ = AcrylicConfirmResult::Cancelled;
            } else {
                TryCommitConfirm();
            }
            break;
        default:
            break;
    }
}

void AcrylicConfirmState::OnClick(ConfirmFocusTarget target) noexcept {
    if (outcome_.has_value()) return;
    focus_ = target;
    if (target == ConfirmFocusTarget::Cancel) {
        outcome_ = AcrylicConfirmResult::Cancelled;
    } else {
        TryCommitConfirm();
    }
}

void AcrylicConfirmState::OnCancelRequested() noexcept {
    if (!outcome_.has_value()) {
        outcome_ = AcrylicConfirmResult::Cancelled;
    }
}

void AcrylicConfirmState::TryCommitConfirm() noexcept {
    if (revalidate_) {
        bool ok = false;
        try {
            ok = revalidate_();
        } catch (...) {
            ok = false;
        }
        outcome_ = ok ? AcrylicConfirmResult::Confirmed : AcrylicConfirmResult::RevalidationFailed;
    } else {
        outcome_ = AcrylicConfirmResult::Confirmed;
    }
}

HRESULT MeasureConfirmDialog(
    IDWriteFactory* dwrite,
    const AcrylicConfirmRequest& req,
    const ThemeTokens& theme,
    float dpiScale,
    ConfirmDialogLayout* outLayout) noexcept {
    if (!dwrite || !outLayout) return E_INVALIDARG;
    const float dpi = dpiScale > 0.1f ? dpiScale : 1.0f;
    (void)dpi;

    ConfirmDialogLayout lay{};
    const float width = 440.0f;
    const float pad = 22.0f;
    const float iconSize = 22.0f;
    const float iconGap = 10.0f;
    const float contentW = width - pad * 2.0f;

    float y = pad;
    lay.iconRectDip = D2D1::RectF(pad, y + 1.0f, pad + iconSize, y + 1.0f + iconSize);

    const std::wstring title = req.title.empty() ? ResolveHudText("common.confirm") : req.title;
    ComPtr<IDWriteTextLayout> titleLayout;
    DWRITE_TEXT_METRICS tm{};
    HRESULT hr = CreateWrappedLayout(
        dwrite, title, theme.typography.uiFontFamily, 15.0f,
        DWRITE_FONT_WEIGHT_SEMI_BOLD, contentW - iconSize - iconGap, &titleLayout, &tm);
    if (FAILED(hr)) return hr;
    const float titleH = std::max(iconSize, std::ceil(tm.height));
    lay.titleRectDip = D2D1::RectF(pad + iconSize + iconGap, y, width - pad, y + titleH);
    y += titleH + 12.0f;

    if (!req.message.empty()) {
        ComPtr<IDWriteTextLayout> msgLayout;
        DWRITE_TEXT_METRICS mm{};
        hr = CreateWrappedLayout(
            dwrite, req.message, theme.typography.uiFontFamily, 13.0f,
            DWRITE_FONT_WEIGHT_NORMAL, contentW, &msgLayout, &mm);
        if (FAILED(hr)) return hr;
        const float msgH = std::ceil(mm.height);
        lay.messageRectDip = D2D1::RectF(pad, y, width - pad, y + msgH);
        y += msgH + 14.0f;
    }

    if (!req.details.empty()) {
        const float rowH = 22.0f;
        const float boxH = 16.0f + static_cast<float>(req.details.size()) * rowH;
        lay.detailsBoxDip = D2D1::RectF(pad, y, width - pad, y + boxH);
        y += boxH + 16.0f;
    } else {
        lay.detailsBoxDip = D2D1::RectF(0, 0, 0, 0);
    }

    const float btnH = 34.0f;
    const float btnGap = 10.0f;
    auto measureActionW = [&](const std::wstring& label, float minW) -> float {
        ComPtr<IDWriteTextLayout> bl;
        DWRITE_TEXT_METRICS bm{};
        if (SUCCEEDED(CreateWrappedLayout(dwrite, label, theme.typography.uiFontFamily,
                                          13.0f, DWRITE_FONT_WEIGHT_NORMAL, contentW, &bl, &bm))) {
            return std::max(minW, std::ceil(bm.widthIncludingTrailingWhitespace) + 32.0f);
        }
        return minW;
    };
    const float cancelW = measureActionW(EffectiveCancelLabel(req), 92.0f);
    const float confirmW = measureActionW(EffectiveConfirmLabel(req), 108.0f);
    const float minRequiredW = cancelW + confirmW + btnGap + pad * 2.0f;
    const float finalWidth = std::max(width, minRequiredW);
    const float rightEdge = finalWidth - pad;

    // Cancel sits to the left of Confirm, and always receives default focus.
    lay.confirmButtonDip = D2D1::RectF(rightEdge - confirmW, y, rightEdge, y + btnH);
    lay.cancelButtonDip = D2D1::RectF(
        lay.confirmButtonDip.left - btnGap - cancelW, y,
        lay.confirmButtonDip.left - btnGap, y + btnH);
    y += btnH + pad;

    lay.widthDip = finalWidth;
    lay.heightDip = std::ceil(y);
    *outLayout = lay;
    return S_OK;
}

HRESULT DrawConfirmDialog(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    SvgIconCache* iconCache,
    const AcrylicConfirmRequest& req,
    const ConfirmDialogLayout& layout,
    const AcrylicConfirmState& state,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    bool useWin10Tint) noexcept {
    if (!rt || !dwrite) return E_INVALIDARG;

    const D2D1_RECT_F fullRect = D2D1::RectF(0.0f, 0.0f, layout.widthDip, layout.heightDip);
    HRESULT hr = DrawAcrylicPanel(rt, fullRect, mat, mat.cornerRadiusDip, nullptr, false, useWin10Tint);
    if (FAILED(hr)) return hr;

    ComPtr<ID2D1SolidColorBrush> textBrush;
    ComPtr<ID2D1SolidColorBrush> text2Brush;
    ComPtr<ID2D1SolidColorBrush> borderBrush;
    hr = rt->CreateSolidColorBrush(mat.text, &textBrush);
    if (FAILED(hr)) return hr;
    hr = rt->CreateSolidColorBrush(mat.textSecondary, &text2Brush);
    if (FAILED(hr)) return hr;
    hr = rt->CreateSolidColorBrush(mat.outerBorder, &borderBrush);
    if (FAILED(hr)) return hr;

    if (iconCache) {
        const IconId id = req.icon.value_or(req.destructive ? IconId::ToolLocksmith : IconId::ActCheck);
        const D2D1_COLOR_F iconColor = req.destructive ? mat.dangerFill : mat.accentColor;
        (void)iconCache->DrawIcon(rt, id, layout.iconRectDip, iconColor, 1.9f);
    }

    const std::wstring title = req.title.empty() ? ResolveHudText("common.confirm") : req.title;
    {
        ComPtr<IDWriteTextLayout> tl;
        DWRITE_TEXT_METRICS tm{};
        hr = CreateWrappedLayout(
            dwrite, title, theme.typography.uiFontFamily, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            layout.titleRectDip.right - layout.titleRectDip.left, &tl, &tm);
        if (FAILED(hr)) return hr;
        rt->DrawTextLayout(D2D1::Point2F(layout.titleRectDip.left, layout.titleRectDip.top),
                           tl.Get(), textBrush.Get());
    }

    if (!req.message.empty()) {
        ComPtr<IDWriteTextLayout> ml;
        DWRITE_TEXT_METRICS mm{};
        hr = CreateWrappedLayout(
            dwrite, req.message, theme.typography.uiFontFamily, 13.0f, DWRITE_FONT_WEIGHT_NORMAL,
            layout.messageRectDip.right - layout.messageRectDip.left, &ml, &mm);
        if (FAILED(hr)) return hr;
        rt->DrawTextLayout(D2D1::Point2F(layout.messageRectDip.left, layout.messageRectDip.top),
                           ml.Get(), text2Brush.Get());
    }

    if (!req.details.empty() && layout.detailsBoxDip.bottom > layout.detailsBoxDip.top) {
        ComPtr<ID2D1SolidColorBrush> boxBg;
        hr = rt->CreateSolidColorBrush(mat.hoverFill, &boxBg);
        if (FAILED(hr)) return hr;
        const auto radius = theme.radii.control;
        const D2D1_ROUNDED_RECT drr = D2D1::RoundedRect(layout.detailsBoxDip, radius, radius);
        rt->FillRoundedRectangle(drr, boxBg.Get());

        float ry = layout.detailsBoxDip.top + 8.0f;
        const float lx = layout.detailsBoxDip.left + 10.0f;
        const float vx = lx + 86.0f;
        const float vw = std::max(40.0f, layout.detailsBoxDip.right - vx - 10.0f);
        for (const auto& row : req.details) {
            ComPtr<IDWriteTextLayout> ll, vl;
            DWRITE_TEXT_METRICS lm{}, vm{};
            if (SUCCEEDED(CreateWrappedLayout(dwrite, row.label, theme.typography.uiFontFamily,
                                              12.0f, DWRITE_FONT_WEIGHT_NORMAL, 80.0f, &ll, &lm))) {
                rt->DrawTextLayout(D2D1::Point2F(lx, ry), ll.Get(), text2Brush.Get());
            }
            if (SUCCEEDED(CreateWrappedLayout(dwrite, row.value, theme.typography.monoFontFamily,
                                              12.0f, DWRITE_FONT_WEIGHT_NORMAL, vw, &vl, &vm))) {
                ComPtr<IDWriteInlineObject> ellipsis;
                const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                if (SUCCEEDED(dwrite->CreateEllipsisTrimmingSign(vl.Get(), &ellipsis))) {
                    (void)vl->SetTrimming(&trim, ellipsis.Get());
                    (void)vl->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                }
                rt->DrawTextLayout(D2D1::Point2F(vx, ry), vl.Get(), textBrush.Get());
            }
            ry += 22.0f;
        }
    }

    auto drawBtn = [&](D2D1_RECT_F r, const std::wstring& label, bool isConfirm,
                       bool focused, bool hovered) -> HRESULT {
        D2D1_COLOR_F bg = hovered ? mat.hoverFill : mat.keycapBg;
        D2D1_COLOR_F fg = mat.text;
        if (isConfirm) {
            bg = req.destructive
                ? (hovered ? mat.dangerHoverFill : mat.dangerFill)
                : (hovered ? mat.primaryHoverFill : mat.primaryFill);
            fg = req.destructive ? mat.dangerText : mat.primaryText;
        }
        ComPtr<ID2D1SolidColorBrush> bgB, fgB;
        HRESULT bhr = rt->CreateSolidColorBrush(bg, &bgB);
        if (FAILED(bhr)) return bhr;
        bhr = rt->CreateSolidColorBrush(fg, &fgB);
        if (FAILED(bhr)) return bhr;
        const D2D1_ROUNDED_RECT brr = D2D1::RoundedRect(r, mat.controlRadiusDip, mat.controlRadiusDip);
        rt->FillRoundedRectangle(brr, bgB.Get());
        if (!isConfirm && !focused) {
            rt->DrawRoundedRectangle(brr, borderBrush.Get(), 1.0f);
        }
        if (focused) {
            ComPtr<ID2D1SolidColorBrush> focusB;
            const D2D1_COLOR_F fc = isConfirm ? fg : mat.text;
            if (SUCCEEDED(rt->CreateSolidColorBrush(fc, &focusB))) {
                const D2D1_RECT_F fr = D2D1::RectF(r.left + 1.5f, r.top + 1.5f, r.right - 1.5f, r.bottom - 1.5f);
                rt->DrawRoundedRectangle(
                    D2D1::RoundedRect(fr, std::max(1.0f, mat.controlRadiusDip - 1.0f),
                                      std::max(1.0f, mat.controlRadiusDip - 1.0f)),
                    focusB.Get(), 1.75f);
            }
        }
        ComPtr<IDWriteTextFormat> fmt;
        bhr = CreateHudTextFormat(dwrite, label, theme.typography.uiFontFamily, 13.0f,
                                  DWRITE_FONT_WEIGHT_NORMAL, false, &fmt);
        if (FAILED(bhr)) return bhr;
        (void)fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        (void)fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        (void)fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        rt->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), fmt.Get(), r, fgB.Get());
        return S_OK;
    };

    hr = drawBtn(layout.cancelButtonDip, EffectiveCancelLabel(req), false,
                 state.Focus() == ConfirmFocusTarget::Cancel,
                 state.Hovered() == ConfirmFocusTarget::Cancel);
    if (FAILED(hr)) return hr;

    return drawBtn(layout.confirmButtonDip, EffectiveConfirmLabel(req), true,
                   state.Focus() == ConfirmFocusTarget::Confirm,
                   state.Hovered() == ConfirmFocusTarget::Confirm);
}

namespace {

struct ConfirmModalCtx {
    const AcrylicConfirmRequest* req = nullptr;
    ConfirmDialogLayout layout{};
    AcrylicConfirmState state;
    std::optional<ConfirmFocusTarget> pressed;
    ComPtr<IDWriteFactory> dwrite;
    AcrylicSurface surface;
    SvgIconCache icons;
    AppearanceSubscription themeSub;
    HWND hwnd = nullptr;
    float dpiScale = 1.0f;
    bool running = true;

    explicit ConfirmModalCtx(const AcrylicConfirmRequest* r)
        : req(r), state(r ? r->revalidateBeforeConfirm : std::function<bool()>{}) {}

    ~ConfirmModalCtx() {
        themeSub.Reset();
        icons.Reset();
        surface.Reset();
        if (hwnd) {
            CancelPointerPress(hwnd);
            DestroyWindow(hwnd);
        }
    }

    std::optional<ConfirmFocusTarget> ButtonAt(LPARAM lp) const noexcept {
        const float x = static_cast<float>(GET_X_LPARAM(lp)) / dpiScale;
        const float y = static_cast<float>(GET_Y_LPARAM(lp)) / dpiScale;
        if (PointInRectF(layout.cancelButtonDip, x, y)) return ConfirmFocusTarget::Cancel;
        if (PointInRectF(layout.confirmButtonDip, x, y)) return ConfirmFocusTarget::Confirm;
        return std::nullopt;
    }

    void CancelPointerPress(HWND h) noexcept {
        // ReleaseCapture synchronously notifies this window; clear before releasing.
        pressed.reset();
        if (GetCapture() == h) ReleaseCapture();
    }

    void Render() noexcept {
        if (!hwnd || !surface.IsInitialized() || !dwrite) return;
        const auto app = CurrentAppearance();
        const auto& theme = GetThemeTokens(app.accent, app.resolvedMode);
        const auto mat = GetHudWindowMaterial(app);
        ID2D1RenderTarget* rt = nullptr;
        if (FAILED(surface.BeginDraw(&rt)) || !rt) return;
        const float dpi = dpiScale * 96.0f;
        rt->SetDpi(dpi, dpi);
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        const bool win10 = (surface.ActiveTier() != WindowsBackdropTier::Win11DwmAcrylic);
        (void)DrawConfirmDialog(rt, dwrite.Get(), &icons, *req, layout, state, mat, theme, win10);
        (void)surface.EndDraw(nullptr, 255);
    }

    static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        auto* ctx = reinterpret_cast<ConfirmModalCtx*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (!ctx) return DefWindowProcW(h, msg, wp, lp);

        switch (msg) {
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                BeginPaint(h, &ps);
                ctx->Render();
                EndPaint(h, &ps);
                return 0;
            }
            case kMsgConfirmTheme: {
                AcrylicWindowOptions opts{};
                opts.mode = CurrentAppearance().resolvedMode;
                opts.backdrop = ctx->req->backdrop;
                (void)ctx->surface.UpdateTheme(opts);
                ctx->Render();
                return 0;
            }
            case WM_KEYDOWN:
                ctx->state.OnKeyDown(static_cast<UINT>(wp));
                if (ctx->state.Outcome().has_value()) {
                    ctx->CancelPointerPress(h);
                    ctx->running = false;
                } else {
                    ctx->Render();
                }
                return 0;
            case WM_MOUSEMOVE: {
                if (ctx->pressed && !(wp & MK_LBUTTON)) ctx->CancelPointerPress(h);
                const auto next = ctx->ButtonAt(lp);
                if (next != ctx->state.Hovered()) {
                    ctx->state.SetHovered(next);
                    ctx->Render();
                }
                return 0;
            }
            case WM_LBUTTONDOWN:
                ctx->CancelPointerPress(h);
                if (!ctx->state.Outcome().has_value()) {
                    ctx->pressed = ctx->ButtonAt(lp);
                    if (ctx->pressed) {
                        SetCapture(h);
                        if (GetCapture() != h) ctx->pressed.reset();
                    }
                }
                return 0;
            case WM_LBUTTONUP: {
                const auto target = ctx->ButtonAt(lp);
                // Only a captured gesture that began on this same button can commit.
                const bool clicked = target && ctx->pressed == target && GetCapture() == h;
                ctx->CancelPointerPress(h);
                if (clicked) ctx->state.OnClick(*target);
                if (ctx->state.Outcome().has_value()) ctx->running = false;
                else ctx->Render();
                return 0;
            }
            case WM_CAPTURECHANGED:
                ctx->pressed.reset();
                return 0;
            case WM_CANCELMODE:
            case WM_KILLFOCUS:
                ctx->CancelPointerPress(h);
                return DefWindowProcW(h, msg, wp, lp);
            case WM_NCDESTROY:
                ctx->CancelPointerPress(h);
                SetWindowLongPtrW(h, GWLP_USERDATA, 0);
                ctx->hwnd = nullptr;
                ctx->running = false;
                return DefWindowProcW(h, msg, wp, lp);
            case WM_SHOWWINDOW:
                if (!wp) {
                    ctx->CancelPointerPress(h);
                    if (ctx->req->cancelOnDeactivate) {
                        ctx->state.OnCancelRequested();
                        ctx->running = false;
                    }
                }
                return DefWindowProcW(h, msg, wp, lp);
            case WM_ACTIVATE:
                if (LOWORD(wp) == WA_INACTIVE) {
                    ctx->CancelPointerPress(h);
                    if (ctx->req->cancelOnDeactivate) {
                        ctx->state.OnCancelRequested();
                        ctx->running = false;
                        ShowWindow(h, SW_HIDE);
                    }
                }
                return 0;
            case WM_CLOSE:
                ctx->CancelPointerPress(h);
                ctx->state.OnCancelRequested();
                ctx->running = false;
                return 0;
            default:
                return DefWindowProcW(h, msg, wp, lp);
        }
    }
};

} // namespace

AcrylicConfirmResult ShowAcrylicConfirm(const AcrylicConfirmRequest& request) noexcept {
    try {
        ConfirmModalCtx ctx(&request);
        if (FAILED(DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(ctx.dwrite.GetAddressOf())))) {
            return AcrylicConfirmResult::Error;
        }

        const auto monitors = HudAvoidanceEngine::EnumerateSystemMonitors();
        std::optional<RectF> anchor;
        if (request.ownerHwnd && !IsIconic(request.ownerHwnd)) {
            RECT rc{};
            if (GetWindowRect(request.ownerHwnd, &rc) && !IsRectEmpty(&rc)) {
                anchor = RectF{static_cast<float>(rc.left), static_cast<float>(rc.top),
                               static_cast<float>(rc.right), static_cast<float>(rc.bottom)};
            }
        }
        if (!anchor) {
            std::vector<RectF> obstacles;
            HudAvoidanceEngine::QueryForegroundInputObstacles(obstacles, &anchor);
        }
        const auto* mon = HudAvoidanceEngine::SelectActiveMonitor(monitors, anchor);
        if (!mon || mon->workAreaPx.IsEmpty()) return AcrylicConfirmResult::Error;
        const MonitorWorkArea& activeMon = *mon;
        ctx.dpiScale = activeMon.ScaleX();

        const auto app = CurrentAppearance();
        const auto& theme = GetThemeTokens(app.accent, app.resolvedMode);
        if (FAILED(MeasureConfirmDialog(ctx.dwrite.Get(), request, theme, ctx.dpiScale, &ctx.layout))) {
            return AcrylicConfirmResult::Error;
        }

        const uint32_t wPx = std::max<uint32_t>(1u, static_cast<uint32_t>(std::ceil(ctx.layout.widthDip * ctx.dpiScale)));
        const uint32_t hPx = std::max<uint32_t>(1u, static_cast<uint32_t>(std::ceil(ctx.layout.heightDip * ctx.dpiScale)));
        const int xPx = static_cast<int>(std::lround(
            activeMon.workAreaPx.left + (activeMon.workAreaPx.Width() - static_cast<float>(wPx)) * 0.5f));
        const int yPx = static_cast<int>(std::lround(
            activeMon.workAreaPx.top + (activeMon.workAreaPx.Height() - static_cast<float>(hPx)) * 0.5f));

        const HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = ConfirmModalCtx::WndProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kConfirmWindowClass;
        RegisterClassExW(&wc);

        ctx.hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
            kConfirmWindowClass,
            request.title.empty() ? L"Co-op Tools" : request.title.c_str(),
            WS_POPUP,
            xPx, yPx, static_cast<int>(wPx), static_cast<int>(hPx),
            request.ownerHwnd, nullptr, inst, nullptr);
        if (!ctx.hwnd) return AcrylicConfirmResult::Error;

        SetWindowLongPtrW(ctx.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&ctx));

        AcrylicWindowOptions opts{};
        opts.mode = app.resolvedMode;
        opts.backdrop = request.backdrop;
        opts.corners = WindowCornerStyle::Round;
        if (FAILED(ctx.surface.Initialize(ctx.hwnd, wPx, hPx, opts))) {
            return AcrylicConfirmResult::Error;
        }
        if (ctx.surface.D2DFactory()) {
            (void)ctx.icons.Initialize(ctx.surface.D2DFactory());
        }
        ctx.themeSub = SubscribeAppearanceWindow(ctx.hwnd, kMsgConfirmTheme);
        if (request.cancelOnDeactivate) (void)ctx.surface.SetDismissOnOutsideClick(true);

        struct OwnerEnableGuard {
            HWND owner{};
            bool disabled{};
            explicit OwnerEnableGuard(HWND h) noexcept {
                if (h && IsWindow(h) && IsWindowEnabled(h)) {
                    EnableWindow(h, FALSE);
                    owner = h;
                    disabled = true;
                }
            }
            void Restore() noexcept {
                if (disabled && owner && IsWindow(owner)) {
                    EnableWindow(owner, TRUE);
                }
                disabled = false;
            }
            ~OwnerEnableGuard() { Restore(); }
        } ownerGuard(request.ownerHwnd);

        ctx.Render();
        ShowWindow(ctx.hwnd, SW_SHOW);
        SetForegroundWindow(ctx.hwnd);
        SetFocus(ctx.hwnd);
        MSG msg{};
        while (ctx.running) {
            const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
            if (got <= 0) {
                if (!got) PostQuitMessage(static_cast<int>(msg.wParam));
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        // Re-enable owner before hiding modal so Windows returns focus to owner.
        const HWND ownerToFocus = ownerGuard.disabled ? ownerGuard.owner : nullptr;
        ownerGuard.Restore();
        if (ctx.hwnd) ShowWindow(ctx.hwnd, SW_HIDE);
        if (ownerToFocus && IsWindow(ownerToFocus)) {
            SetForegroundWindow(ownerToFocus);
        }
        return ctx.state.Outcome().value_or(AcrylicConfirmResult::Cancelled);
    } catch (...) {
        return AcrylicConfirmResult::Error;
    }
}

} // namespace coop::ui_d2d
