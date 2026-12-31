// Purpose: DirectWrite keycaps, SVG controls and render-target recovery
// Entry: Hud::paint
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#include "Hud.h"
#include "FrozenDimRects.h"
#include "Backend.h"
#include "Selection.h"
#include <coop/foundation.h>
#include <dwmapi.h>
#include <cfloat>
#include <memory>
#include <type_traits>
namespace coop::capture_snip {
namespace {
using I = ui::IconId;
struct Action {
    I icon;
    const wchar_t *en;
    const wchar_t *zh;
    const wchar_t *key = L"";
};
constexpr Action actions[] = {{I::ActRect, L"Rectangle", L"矩形"},
                              {I::ActLine, L"Line", L"直线"},
                              {I::ActArrow, L"Arrow", L"箭头"},
                              {I::ActEllipse, L"Ellipse", L"椭圆"},
                              {I::ActPen, L"Pen", L"画笔"},
                              {I::ActHighlight, L"Highlight", L"高亮"},
                              {I::ActMosaic, L"Mosaic", L"马赛克"},
                              {I::ActText, L"Text", L"文字"},
                              {I::NavSearch, L"Magnifier", L"放大镜"},
                              {I::ActNumber, L"Number", L"序号"},
                              {I::ToolSpotlight, L"Spotlight", L"聚光灯"},
                              {I::ToolWatermark, L"Watermark", L"水印"},
                              {I::ActInpaint, L"Remove object", L"智能消除"},
                              {I::ActBlur, L"Blur", L"模糊"},
                              {I::ToolPhrase, L"Replace text", L"原位改字"},
                              {I::ActEraser, L"Eraser", L"橡皮擦"},
                              {I::ToolBeautyShell, L"Styles", L"美化", L"B"},
                              {I::ActUndo, L"Undo", L"撤销", L"Ctrl+Z"},
                              {I::ActRedo, L"Redo", L"重做", L"Ctrl+Y"},
                              {I::ActSave, L"Save as", L"另存为", L"Ctrl+S"},
                              {I::ActCheck, L"Done · Copy", L"完成并复制", L"Enter"},
                              {I::ActClose, L"Cancel", L"取消", L"Esc"},
                              {I::ToolPin, L"Pin", L"贴图", L"P"},
                              {I::ToolOcr, L"Recognize text", L"识别文字", L"O"},
                              {I::ToolScrollCapture, L"Scrolling capture", L"长截屏", L"S"},
                              {I::ToolBeautyShell, L"", L""},
                              {I::ToolColorPicker, L"Red", L"红色", L"1"},
                              {I::ToolColorPicker, L"Blue", L"蓝色", L"2"},
                              {I::ToolColorPicker, L"Green", L"绿色", L"3"},
                              {I::ToolColorPicker, L"Yellow", L"黄色", L"4"},
                              {I::ToolColorPicker, L"Black", L"黑色", L"5"},
                              {I::ToolColorPicker, L"White", L"白色", L"6"},
                              {I::ActLine, L"Thinner", L"减细", L"-"},
                              {I::ActLine, L"Thicker", L"加粗", L"+"},
                              {I::ToolTranslate, L"Translate image", L"译图", L"T"}};
static_assert(std::size(actions) == size_t(Tool::Count));
ui::RectF area(RECT r) { return {f(r.left), f(r.top), f(r.right), f(r.bottom)}; }
D2D1_RECT_F box(RECT r) { return {f(r.left), f(r.top), f(r.right), f(r.bottom)}; }
HRESULT upload(ID2D1RenderTarget *rt, const Image &im, ComPtr<ID2D1Bitmap> &cache, bool alpha = false, bool dirty = false) {
    if (cache && !dirty)
        return S_OK;
    if (!im.hasPixels()) return E_FAIL;
    auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                    alpha ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE);
    std::vector<Pixel> pixels;
    if (alpha) {
        pixels = im.data;
        for (auto &px : pixels) {
            if (px >= 0xff000000u)
                continue;
            float a = channel(px, 24) / 255;
            px = rgb(channel(px, 16) * a, channel(px, 8) * a, channel(px, 0) * a, channel(px, 24));
        }
    }
    if (cache) {
        const auto size = cache->GetPixelSize();
        if (size.width == UINT(im.w) && size.height == UINT(im.h) && cache->GetPixelFormat().alphaMode == format.alphaMode)
            return cache->CopyFromMemory(nullptr, alpha ? pixels.data() : im.data.data(), im.w * 4);
        cache.Reset();
    }
    return rt->CreateBitmap(D2D1::SizeU(im.w, im.h), alpha ? pixels.data() : im.data.data(), im.w * 4,
                            D2D1::BitmapProperties(format), &cache);
}
} // namespace
namespace {
constexpr std::array styleTools{Tool::Red, Tool::Blue, Tool::Green, Tool::Yellow, Tool::Black,
                                Tool::White, Tool::Thinner, Tool::Thicker};
bool hasStyle(Tool group) { return group <= Tool::Eraser; }
bool in(std::span<const Tool> list, Tool tool) {
    return std::find(list.begin(), list.end(), tool) != list.end();
}
void appendGroupSummary(Tool tool, Tool group, Tool selected, bool zh, std::wstring &label) {
    const auto sub = children(tool);
    if (group == tool || sub.empty()) return;
    if (in(sub, selected)) {
        const auto &active = actions[size_t(selected)];
        label = std::wstring(zh ? active.zh : active.en) + L" · " + label;
        return;
    }
    for (size_t i = 0; i < sub.size(); ++i) {
        label += i ? L" / " : L" · ";
        const auto &child = actions[size_t(sub[i])];
        label += zh ? child.zh : child.en;
    }
}
// All inputs are overlay-local pixels. Keep the owner separate from the other
// row so a submenu hint never jumps above the main bar just because it is open.
RECT outside(RECT safe, RECT anchor, RECT owner, RECT other, RECT selection,
             LONG w, LONG h, LONG gx, LONG gy, bool preferBelow) {
    if (w > width(safe) || h > height(safe)) return {};
    const LONG x = std::clamp((anchor.left + anchor.right - w) / 2, safe.left, safe.right - w);
    const LONG y = std::clamp((anchor.top + anchor.bottom - h) / 2, safe.top, safe.bottom - h);
    std::array obstacles{owner, other, selection};
    for (auto &r : obstacles)
        if (!IsRectEmpty(&r)) InflateRect(&r, gx, gy);
    auto candidate = [&](LONG left, LONG top) -> RECT {
        RECT r{left, top, left + w, top + h}, overlap{};
        if (left < safe.left || top < safe.top || r.right > safe.right || r.bottom > safe.bottom) return {};
        for (const auto &block : obstacles)
            if (IntersectRect(&overlap, &r, &block)) return {};
        // Do not jump across a second row of commands to reach the far side.
        if (!IsRectEmpty(&other) && r.left < other.right && r.right > other.left &&
            ((owner.bottom <= other.top && r.top >= other.bottom) ||
             (owner.top >= other.bottom && r.bottom <= other.top))) return {};
        return r;
    };
    const LONG above = owner.top - gy - h, below = owner.bottom + gy;
    for (LONG top : {preferBelow ? below : above, preferBelow ? above : below}) {
        auto r = candidate(x, top);
        if (!IsRectEmpty(&r)) return r;
    }
    // In a corner or between stacked rows, the nearest available slot lies
    // along an obstacle edge or on the button's centre line.
    RECT best{};
    double distance = DBL_MAX;
    std::array<LONG, 7> xs{x}, ys{y};
    size_t count = 1;
    for (const auto &block : obstacles) {
        if (IsRectEmpty(&block)) continue;
        xs[count] = block.left - w;
        ys[count++] = block.bottom;
        xs[count] = block.right;
        ys[count++] = block.top - h;
    }
    for (auto left : std::span(xs).first(count)) {
        for (auto top : std::span(ys).first(count)) {
            auto r = candidate(left, top);
            if (IsRectEmpty(&r)) continue;
            const double dx = left - x, dy = top - y;
            if (dx * dx + dy * dy < distance) {
                best = r;
                distance = dx * dx + dy * dy;
            }
        }
    }
    return best;
}

HRESULT drawSwatch(ID2D1RenderTarget *rt, ui::SvgIconCache &icons, Tool tool, float x, float y, bool checked) {
    const auto fill = D2D1::ColorF(colors[int(tool) - int(Tool::Red)] & 0xffffff);
    const bool light = tool == Tool::Yellow || tool == Tool::White || tool == Tool::Red;
    const auto ink = D2D1::ColorF(light ? 0x000000 : 0xffffff);
    ComPtr<ID2D1SolidColorBrush> brush;
    auto hr = rt->CreateSolidColorBrush(fill, &brush);
    if (FAILED(hr)) return hr;
    const auto disc = D2D1::Ellipse(D2D1::Point2F(x, y), 11, 11);
    rt->FillEllipse(disc, brush.Get());
    brush->SetColor(D2D1::ColorF(ink.r, ink.g, ink.b, 0.65f));
    rt->DrawEllipse(disc, brush.Get(), 1);
    if (!checked) return S_OK;
    return icons.DrawIcon(rt, I::ActCheck, D2D1::RectF(x - 8, y - 8, x + 8, y + 8), ink, 2);
}
}
std::span<const Tool> children(Tool tool) {
    static constexpr std::array shapes{Tool::Line, Tool::Magnifier, Tool::Spotlight};
    static constexpr std::array brushes{Tool::Highlight, Tool::Eraser};
    static constexpr std::array labels{Tool::TextReplace, Tool::Watermark};
    static constexpr std::array privacy{Tool::Blur, Tool::Inpaint};
    switch (tool) {
    case Tool::Rectangle: return shapes;
    case Tool::Pen: return brushes;
    case Tool::Text: return labels;
    case Tool::Mosaic: return privacy;
    default: return {};
    }
}
void Hud::updateAppearance(bool follow) {
    const auto appearance = ui::CurrentAppearance();
    if (follow) {
        accent = appearance.accent;
        mode = appearance.mode;
    }
    systemDark = mode == ui::ThemeMode::System &&
        (follow ? appearance.resolvedMode == ui::ResolvedThemeMode::Dark : ui::QuerySystemDarkMode());
    zh = appearance.language.starts_with("zh");
}
void Hud::collapse() {
    if (focus != Tool::Count && !in(primaryTools, focus)) focus = group;
    hover = group = Tool::Count;
    hintPending = false;
    flyout = tooltip = {};
    cardRects.clear();
    options = {};
    prevPage = nextPage = {};
    hotCard = pressedCard = -1;
    presets = {};
    pressedWeight = hoverWeight = 0;
    for (size_t i = 0; i < buttons.size(); ++i)
        if (!in(primaryTools, Tool(i))) buttons[i] = {};
}
void Hud::expand(Tool tool, bool keyboard) {
    const bool opening = group != tool;
    collapse();
    if (opening) {
        group = tool;
        if (keyboard) focus = group == Tool::Beauty ? group : children(group).empty() ? styleTools.front() : children(group).front();
    }
}
void Hud::tab(bool reverse) {
    std::array<Tool, size_t(Tool::Count)> visible{};
    auto end = std::copy(primaryTools.begin(), primaryTools.end(), visible.begin());
    const auto sub = children(group);
    end = std::copy(sub.begin(), sub.end(), end);
    if (hasStyle(group)) end = std::copy(styleTools.begin(), styleTools.end(), end);
    auto pos = std::find(visible.begin(), end, focus);
    if (reverse) focus = *(pos == visible.begin() ? end - 1 : pos - 1);
    else focus = pos == end || pos + 1 == end ? visible.front() : *(pos + 1);
    hover = Tool::Count;
}
ui::GhostButtonState Hud::state(Tool tool, bool beauty) const {
    using State = ui::GhostButtonState;
    if ((tool == Tool::Undo && !canUndo) || (tool == Tool::Redo && !canRedo)) return State::Disabled;
    if (pressed == tool && hover == tool)
        return tool == Tool::Copy ? State::PrimaryPressed : State::Pressed;
    if (tool == Tool::Copy)
        return tool == hover ? State::PrimaryHovered : State::Primary;
    const bool swatch = tool >= Tool::Red && tool <= Tool::White;
    if (tool == selected || in(children(tool), selected) || ((beauty || group == Tool::Beauty) && tool == Tool::Beauty) ||
        (swatch && color == int(tool) - int(Tool::Red)))
        return tool == hover ? State::SelectedHovered : State::Selected;
    return tool == hover ? State::Hovered : State::Normal;
}
Tool Hud::hit(POINT p) const {
    for (size_t i = 0; i < buttons.size(); ++i)
        if (PtInRect(&buttons[i], p))
            return Tool(i);
    return Tool::Count;
}
void Hud::warmup() {
    // Called on the host STA at idle. Never create a hidden capture window or
    // touch the desktop here. Geometry and font formats are pixel-independent.
    if (!factory) {
        ComPtr<ID2D1Factory1> f1;
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                     nullptr, reinterpret_cast<void **>(f1.GetAddressOf())))) return;
        factory = std::move(f1);
    }
    if (!icons.IsInitialized() && SUCCEEDED(icons.Initialize(factory.Get()))) {
        std::vector<ComPtr<ID2D1PathGeometry>> paths;
        for (auto tool : primaryTools)
            (void)icons.GetOrBuildIcon(actions[size_t(tool)].icon, &paths);
    }
    (void)prepareLens();
}
void Hud::reset() {
    lockedBar.reset();
    frameBrush.Reset();
    background.Reset();
    edited.Reset();
    target.Reset();
    if (editContext) {
        editContext->SetTarget(nullptr);
        (void)editContext->Flush();
    }
    editBackBuffer.Reset();
    editChain.Reset();
    editContext.Reset();
    editD2d.Reset();
    if (editDevice) {
        ComPtr<ID3D11DeviceContext> d3dCtx;
        editDevice->GetImmediateContext(&d3dCtx);
        if (d3dCtx) {
            d3dCtx->ClearState();
            d3dCtx->Flush();
        }
        ComPtr<IDXGIDevice3> dxgi3;
        if (SUCCEEDED(editDevice.As(&dxgi3))) dxgi3->Trim();
        editDevice.Reset();
    }
    thumbnails.clear();
    backdrops = {};
    frozen.reset();
}
HRESULT Hud::finish(HRESULT result) {
    if (result == D2DERR_RECREATE_TARGET || result == DXGI_ERROR_DEVICE_REMOVED ||
        result == DXGI_ERROR_DEVICE_RESET || result == DXGI_ERROR_DEVICE_HUNG) {
        reset();
        return D2DERR_RECREATE_TARGET;
    }
    return result;
}
HRESULT Hud::prepare(HWND wnd, int w, int h, CaptureTrace trace) {
    if (!target) {
        if (!factory) {
            ComPtr<ID2D1Factory1> f1;
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                         nullptr, reinterpret_cast<void **>(f1.GetAddressOf()))))
                return E_FAIL;
            factory = std::move(f1);
        }
        CaptureSpan targetTime(trace, "d2d.target");
        if (wnd && wnd == flipHwnd) {
            ComPtr<ID2D1Factory1> f1;
            HRESULT hr = factory.As(&f1);
            ComPtr<ID3D11Device> dev;
            if (SUCCEEDED(hr)) {
                const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
                hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                       nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr);
                if (FAILED(hr))
                    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                                           nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr);
            }
            ComPtr<IDXGIDevice> dxgi;
            ComPtr<IDXGIAdapter> adapter;
            ComPtr<IDXGIFactory2> dxgiFactory;
            if (SUCCEEDED(hr)) hr = dev.As(&dxgi);
            if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
            if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&dxgiFactory));
            ComPtr<IDXGISwapChain1> sc;
            if (SUCCEEDED(hr)) {
                DXGI_SWAP_CHAIN_DESC1 desc{};
                desc.Width = UINT(w);
                desc.Height = UINT(h);
                desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                desc.SampleDesc.Count = 1;
                desc.BufferCount = 2;
                desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                desc.Scaling = DXGI_SCALING_STRETCH;
                desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
                hr = dxgiFactory->CreateSwapChainForHwnd(dev.Get(), wnd, &desc, nullptr, nullptr, &sc);
                for (int retry = 0; (hr == E_ACCESSDENIED || hr == DXGI_ERROR_INVALID_CALL) && retry < 8; ++retry) {
                    if (FAILED(DwmFlush()) || retry >= 2) Sleep(2);
                    hr = dxgiFactory->CreateSwapChainForHwnd(dev.Get(), wnd, &desc, nullptr, nullptr, &sc);
                }
            }
            ComPtr<ID2D1Device> d2dDev;
            ComPtr<ID2D1DeviceContext> dc;
            ComPtr<IDXGISurface> backSurf;
            ComPtr<ID2D1Bitmap1> backBmp;
            if (SUCCEEDED(hr)) hr = f1->CreateDevice(dxgi.Get(), &d2dDev);
            if (SUCCEEDED(hr)) hr = d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc);
            if (SUCCEEDED(hr)) hr = sc->GetBuffer(0, IID_PPV_ARGS(&backSurf));
            if (SUCCEEDED(hr)) {
                const auto props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
                hr = dc->CreateBitmapFromDxgiSurface(backSurf.Get(), &props, &backBmp);
            }
            targetTime.hr = hr;
            if (FAILED(hr)) return hr;
            dc->SetTarget(backBmp.Get());
            dc->SetDpi(96, 96);
            editDevice = std::move(dev);
            editD2d = std::move(d2dDev);
            editContext = std::move(dc);
            editChain = std::move(sc);
            editBackBuffer = std::move(backBmp);
            target = editContext;
            return S_OK;
        }
        ComPtr<ID2D1HwndRenderTarget> hwndTarget;
        const auto rtProps = D2D1::RenderTargetProperties();
        const auto hwndProps = D2D1::HwndRenderTargetProperties(wnd, D2D1::SizeU(w, h), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
        auto hr = factory->CreateHwndRenderTarget(rtProps, hwndProps, &hwndTarget);
        for (int retry = 0;
             (hr == E_ACCESSDENIED || hr == DXGI_ERROR_INVALID_CALL ||
              hr == DXGI_ERROR_WAS_STILL_DRAWING || hr == D2DERR_RECREATE_TARGET) &&
             retry < 16;
             ++retry) {
            if (FAILED(DwmFlush()) || retry >= 2)
                Sleep(2);
            hr = factory->CreateHwndRenderTarget(rtProps, hwndProps, &hwndTarget);
        }
        targetTime.hr = hr;
        if (FAILED(hr))
            return hr;
        target = std::move(hwndTarget);
        target->SetDpi(96, 96);
    }
    return S_OK;
}
HRESULT Hud::paint(HWND wnd, RECT desktop, const Image &source, RECT selection, const Image *preview,
                   bool beauty, CaptureTrace trace, bool frameOnly) {
    // Annotation icons use the UI factory. Only switch resource domains
    // once the user has selected a crop, never for a magnifier movement.
    if (wnd && frozen && frozen->chain) {
        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        if (SUCCEEDED(frozen->chain->GetDesc1(&scDesc)) &&
            (scDesc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL ||
             scDesc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD)) {
            flipHwnd = wnd;
        }
    }
    if (preview && frozen) reset();
    const auto init = prepare(wnd, source.w, source.h, trace);
    if (FAILED(init)) return finish(init);
    if (!frameOnly || !preview) {
        if (!write && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                 reinterpret_cast<IUnknown **>(write.GetAddressOf()))))
            return E_FAIL;
        if (preview && !icons.IsInitialized() && FAILED(icons.Initialize(factory.Get())))
            return E_FAIL;
    }
    auto *rt = target.Get();
    HRESULT hr = S_OK;
    if (!background) {
        CaptureSpan uploadTime(trace, "d2d.upload");
        hr = uploadTime.result(upload(rt, source, background));
    }
    // For an immutable GPU lease the backdrop depends only on rect/selection.
    // Keep the hint patch across stationary exposures, not across target resets.
    if (preview ? editedDirty : !frozen) backdrops = {};
    if (SUCCEEDED(hr) && preview) {
        hr = upload(rt, *preview, edited, beauty, editedDirty);
        if (SUCCEEDED(hr)) editedDirty = false;
    }
    const auto dim = D2D1::ColorF(0x111111, 0.46f);
    auto &brush = frameBrush;
    if (SUCCEEDED(hr) && !brush) hr = rt->CreateSolidColorBrush(dim, &brush);
    if (brush) brush->SetColor(dim);
    if (FAILED(hr))
        return finish(hr);
    rt->BeginDraw();
    const bool splitBackdrop = frozen && !preview && drawFrozenBackdrop(
        rt, background.Get(), brush.Get(), source.bounds(), selection);
    if (!splitBackdrop) {
        rt->DrawBitmap(background.Get());
        rt->FillRectangle(box(source.bounds()), brush.Get());
    }
    if (!IsRectEmpty(&selection)) {
        auto b = box(selection);
        if (preview)
            rt->DrawBitmap(edited.Get(), b);
        else if (!splitBackdrop)
            rt->DrawBitmap(background.Get(), b, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, b);
        brush->SetColor(ui::GetThemeTokens(accent, mode, systemDark).colors.accent);
        rt->DrawRectangle(b, brush.Get(), 2);
        if (preview && !frameOnly) {
            if (!IsRectEmpty(&caret) && preview->w > 0 && preview->h > 0) {
                const float x = b.left + f(caret.left) * f(width(selection)) / f(preview->w);
                const float scaleY = f(height(selection)) / f(preview->h);
                rt->DrawLine(D2D1::Point2F(x, b.top + f(caret.top) * scaleY),
                             D2D1::Point2F(x, b.top + f(caret.bottom) * scaleY), brush.Get(), 2.f);
            }
            for (auto p : handles(selection)) {
                const auto center = D2D1::Point2F(f(p.x), f(p.y));
                brush->SetColor(D2D1::ColorF(0xffffff));
                rt->FillEllipse(D2D1::Ellipse(center, 4.5f, 4.5f), brush.Get());
                brush->SetColor(ui::GetThemeTokens(accent, mode, systemDark).colors.accent);
                rt->DrawEllipse(D2D1::Ellipse(center, 4.5f, 4.5f), brush.Get(), 2);
            }
        }
    }
    try {
        if (!frameOnly) hr = drawBar(desktop, selection, source, preview, beauty);
        if (SUCCEEDED(hr) && !preview)
            hr = drawLens(desktop, source, selection, brush.Get());
    } catch (...) {
        hr = E_FAIL;
    }
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    CaptureSpan present(trace, "d2d.present");
    auto end = present.result(rt->EndDraw());
    // A discard swap chain may discard an invisible HWND's first Present.
    // Leave the completed back buffer intact until Overlay shows the window.
    if (SUCCEEDED(end) && SUCCEEDED(hr) && !(frameOnly && !IsWindowVisible(wnd))) {
        if (frozen) {
            CaptureSpan flip(trace, "dxgi.present");
            end = flip.result(frozen->chain->Present(0, 0));
        } else if (editChain) {
            CaptureSpan flip(trace, "dxgi.present");
            end = flip.result(editChain->Present(0, 0));
        }
    }
    return finish(FAILED(end) ? end : hr);
}
HRESULT Hud::prepareLens() {
    if (!write && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                             reinterpret_cast<IUnknown **>(write.GetAddressOf()))))
        return E_FAIL;
    if (!lensText) {
        auto hr = ui::CreateHudTextFormat(write.Get(), L"RGB", L"Cascadia Mono", 12,
                                          DWRITE_FONT_WEIGHT_NORMAL, true, &lensText);
        if (FAILED(hr)) return hr;
        lensText->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        lensText->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        lensText->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    if (!lensHex) {
        auto hr = ui::CreateHudTextFormat(write.Get(), L"#FFFFFF", L"Cascadia Mono", 14,
                                          DWRITE_FONT_WEIGHT_SEMI_BOLD, true, &lensHex);
        if (FAILED(hr)) return hr;
        lensHex->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        lensHex->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    return S_OK;
}
HRESULT Hud::drawLens(RECT desktop, const Image &source, RECT selection, ID2D1SolidColorBrush *brush) {
    RECT view = source.bounds();
    if (!PtInRect(&view, pointer)) return S_OK;
    float scale = 1;
    for (auto &m : monitors) {
        const auto b = m.boundsPx;
        RECT rect = local({LONG(b.left), LONG(b.top), LONG(b.right), LONG(b.bottom)}, desktop);
        if (PtInRect(&rect, pointer)) {
            view = clip(rect, view);
            scale = m.ScaleX();
            break;
        }
    }
    if (const auto hr = prepareLens(); FAILED(hr)) return hr;
    constexpr float w = 212, h = 192;
    scale = std::min({scale, f(width(view)) / w, f(height(view)) / h});
    auto place = [&](LONG p, LONG lo, LONG hi, float size) {
        const float gap = 20 * scale, span = size * scale;
        const float pos = p + gap + span <= hi ? p + gap : p - gap - span;
        return std::clamp(pos, f(lo), std::max(f(lo), f(hi) - span));
    };
    const auto x = place(pointer.x, view.left, view.right, w);
    const auto y = place(pointer.y, view.top, view.bottom, h);
    auto *rt = target.Get();
    rt->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(x, y));
    const auto &theme = ui::GetThemeTokens(accent, mode, systemDark);
    brush->SetColor(D2D1::ColorF(0x232220, 0.96f));
    rt->FillRoundedRectangle(D2D1::RoundedRect({0, 0, w, h}, theme.radii.card, theme.radii.card), brush);
    brush->SetColor(D2D1::ColorF(0xffffff, 0.14f));
    rt->DrawRoundedRectangle(D2D1::RoundedRect({.5f, .5f, w-.5f, h-.5f}, theme.radii.card, theme.radii.card), brush);
    // Sample the frozen surface, never the dimmed back buffer. At an edge
    // replicate the nearest texel using up to three spans along each axis.
    // In the interior this reduces to exactly one nearest-neighbour blit.
    struct Axis {
        std::array<LONG,4> edges;
        Axis(LONG p, LONG lo, LONG hi) : edges{p-5, std::max(lo,p-5), std::min(hi,p+6), p+6} {}
    };
    const Axis cols(pointer.x, view.left, view.right), rows(pointer.y, view.top, view.bottom);
    for (int j = 0; j < 3; ++j) {
        const LONG y0 = rows.edges[j], y1 = rows.edges[j+1];
        if (y1 <= y0) continue;
        for (int i = 0; i < 3; ++i) {
            const LONG x0 = cols.edges[i], x1 = cols.edges[i+1];
            if (x1 <= x0) continue;
            const D2D1_RECT_F src{f(std::clamp(x0,view.left,view.right-1)),
                                  f(std::clamp(y0,view.top,view.bottom-1)),
                                  f(std::clamp(x1,view.left+1,view.right)),
                                  f(std::clamp(y1,view.top+1,view.bottom))};
            const D2D1_RECT_F dst{101+10*f(x0-pointer.x),58+10*f(y0-pointer.y),
                                  101+10*f(x1-pointer.x),58+10*f(y1-pointer.y)};
            rt->DrawBitmap(background.Get(), &dst, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, &src);
        }
    }
    for (int pass = 0; pass < 2; ++pass) {
        const float stroke = pass ? 1.f : 3.f;
        if (pass) brush->SetColor(theme.colors.accent);
        else brush->SetColor(D2D1::ColorF(0x111111));
        rt->DrawLine({51, 63}, {101, 63}, brush, stroke);
        rt->DrawLine({111, 63}, {161, 63}, brush, stroke);
        rt->DrawLine({106, 8}, {106, 58}, brush, stroke);
        rt->DrawLine({106, 68}, {106, 118}, brush, stroke);
        rt->DrawRectangle({101, 58, 111, 68}, brush, stroke);
    }
    Pixel pixel{};
    if (source.hasPixels()) pixel = source.row(pointer.y)[pointer.x];
    else if (frozen && pointer.x == frozen->probe.x && pointer.y == frozen->probe.y)
        pixel = frozen->probePixel;
    else return E_FAIL; // No placeholder color at an unsampled coordinate.
    const auto c = pixel & 0xffffffu;
    wchar_t label[96]{};
    swprintf_s(label, L"%d × %d", width(selection), height(selection));
    brush->SetColor(D2D1::ColorF(0xf2f0ea));
    rt->DrawText(label, UINT(wcslen(label)), lensText.Get(), {8, 122, 120, 146}, brush);
    swprintf_s(label, L"#%06X", c);
    brush->SetColor(D2D1::ColorF(rgbFormat ? 0xa9a6a0 : 0xf2f0ea));
    rt->DrawText(label, UINT(wcslen(label)), lensHex.Get(), {120, 122, w - 8, 146}, brush);
    swprintf_s(label, L"RGB %u, %u, %u", c >> 16, (c >> 8) & 255, c & 255);
    brush->SetColor(D2D1::ColorF(rgbFormat ? 0xf2f0ea : 0xd4d1cc));
    rt->DrawText(label, UINT(wcslen(label)), rgbFormat ? lensHex.Get() : lensText.Get(), {8, 146, w - 8, 166}, brush);
    const std::wstring_view tipText = zh ? L"C 复制色值 · Shift 切格式" : L"C Copy · Shift HEX/RGB";
    brush->SetColor(D2D1::ColorF(0x9e9b95));
    rt->DrawText(tipText.data(), UINT(tipText.size()), lensText.Get(), {8, 168, w - 8, 188}, brush);
    return S_OK;
}
int Hud::beautyAt(POINT p) const {
    if (group != Tool::Beauty || !PtInRect(&flyout, p)) return -1;
    for (int i = 0; i < int(options.size()); ++i)
        if (PtInRect(&options[i], p)) return i;
    if (PtInRect(&prevPage, p)) return 9;
    if (PtInRect(&nextPage, p)) return 10;
    for (int i = 0; i < int(cardRects.size()); ++i)
        if (PtInRect(&cardRects[i], p)) return 11+i;
    return -1;
}

HRESULT Hud::drawBeauty(float sx, float sy) {
    auto *rt = target.Get();
    const auto &theme = ui::GetThemeTokens(accent, mode, systemDark);
    const auto &mat = ui::GetAcrylicMaterial(theme);
    auto hr = ui::DrawAcrylicPanel(rt, {0,0,576,204}, mat);
    if (FAILED(hr)) return hr;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(hr = rt->CreateSolidColorBrush(mat.text, &brush))) return hr;
    ComPtr<IDWriteTextFormat> font;
    hr = ui::CreateHudTextFormat(write.Get(), zh ? L"美化" : L"Styles", L"Segoe UI Variable Text",
                                 12, DWRITE_FONT_WEIGHT_NORMAL, false, &font);
    if (FAILED(hr)) return hr;
    font->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    font->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    auto label = [&](D2D1_RECT_F r, std::wstring_view caption, D2D1_COLOR_F color) {
        brush->SetColor(color);
        rt->DrawText(caption.data(), UINT(caption.size()), font.Get(), r, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    auto fill = [&](D2D1_RECT_F r, D2D1_COLOR_F color) {
        brush->SetColor(color);
        rt->FillRoundedRectangle(D2D1::RoundedRect(r,5,5),brush.Get());
    };
    auto hitBox = [&](D2D1_RECT_F r) -> RECT {
        return {flyout.left+LONG(r.left*sx), flyout.top+LONG(r.top*sy),
                flyout.left+LONG(r.right*sx), flyout.top+LONG(r.bottom*sy)};
    };
    auto hoverBox = [&](D2D1_RECT_F r, int id) {
        if (id == hotCard) fill(r, pressedCard == id ? mat.pressFill : mat.hoverFill);
        return hitBox(r);
    };
    static constexpr const wchar_t *cn[]{L"原图", L"画布", L"窗口 · 自动", L"浅色", L"深色",
                                          L"紧凑", L"标准", L"宽松", L"智能"};
    static constexpr const wchar_t *en[]{L"None", L"Canvas", L"Window", L"Light", L"Dark",
                                          L"Tight", L"Regular", L"Wide", L"Auto"};
    const int form = !shell.enabled ? 0 : shell.style == BeautyShellStyle::Canvas ? 1 : 2+int(shell.macTheme);
    static constexpr float edges[]{14,66,126,214,266,318,338,392,454,508,562};
    fill({12,10,320,42}, theme.colors.tile);
    fill({336,10,564,42}, theme.colors.tile);
    for (int i=0; i<9; ++i) {
        const int j = i + (i>=5);
        D2D1_RECT_F r{edges[j],12,edges[j+1],40};
        const bool active = form == i || (i>=5 && shell.enabled && shell.padding == beautyPads[i-5]);
        const bool dimTheme = (i == 3 || i == 4) && (!shell.enabled || shell.style != BeautyShellStyle::MacOsWindow);
        options[i] = hoverBox(r,i);
        if (active) fill(r,theme.colors.surface);
        auto txtColor = active ? mat.text : mat.textSecondary;
        if (dimTheme && !active) txtColor.a *= 0.48f;
        label(r,zh ? cn[i] : en[i],txtColor);
    }
    const int pages = std::max(1,(int(cards.size())+perPage-1)/perPage);
    page = std::clamp(page,0,pages-1);
    cardRects.assign(cards.size()+1,{});
    thumbnails.resize(cards.size());
    const int start = page * perPage;
    const int n = std::min(perPage,int(cards.size())-start);
    static constexpr const wchar_t *names[]{L"Clay paper",L"Pure white",L"Cashmere",L"Mist",L"Mint",
        L"Indigo",L"Obsidian",L"Dusk",L"Dawn",L"Chalk"};
    for (int i=0; i<=n; ++i) {
        const bool add = i==n;
        const int idx = add ? int(cards.size()) : start+i;
        const float x = 12+92*f(i%6), y = 49+60*f(i/6);
        cardRects[idx] = hoverBox({x,y,x+92,y+58},11+idx);
        D2D1_RECT_F tile{x+26,y+5,x+66,y+33};
        if (add) {
            fill(tile,theme.colors.tile);
            label(tile,L"＋",mat.text);
            label({x,y+35,x+92,y+55},zh ? L"导入样式" : L"Import",mat.text);
            continue;
        }
        const auto &card = cards[idx];
        if (FAILED(hr=upload(rt,card.thumbnail,thumbnails[idx]))) return hr;
        rt->DrawBitmap(thumbnails[idx].Get(),tile);
        const bool active = shell.enabled && card.id == shell.id;
        if (active) {
            brush->SetColor(mat.accentColor);
            rt->DrawRoundedRectangle(D2D1::RoundedRect({x+24,y+3,x+68,y+35},4,4),brush.Get(),2);
            brush->SetColor(mat.primaryFill);
            rt->FillEllipse({{x+66,y+8},7,7},brush.Get());
            brush->SetColor(mat.primaryText);
            rt->DrawLine({x+62,y+8},{x+65,y+11},brush.Get(),1.5f);
            rt->DrawLine({x+65,y+11},{x+70,y+5},brush.Get(),1.5f);
        }
        auto caption = zh || card.custom || idx>=int(std::size(names)) ? card.name : std::wstring(names[idx]);
        if (caption.size()>12) {
            caption.resize(IS_HIGH_SURROGATE(caption[10]) ? 10 : 11);
            caption += L"…";
        }
        label({x+1,y+35,x+91,y+55},caption,active ? mat.text : mat.textSecondary);
    }
    prevPage = nextPage = {};
    if (page>0) {
        prevPage=hoverBox({442,170,500,199},9);
        label({442,170,500,199},zh ? L"上一页" : L"Prev",mat.text);
    }
    if (page+1<pages) {
        nextPage=hoverBox({502,170,562,199},10);
        label({502,170,562,199},zh ? L"下一页" : L"Next",mat.text);
    }
    label({12,170,442,199},zh ? L"图片 / JSON  ·  右键移除自定义样式  ·  Ctrl+Z 撤销" :
          L"Image / JSON  ·  Right-click a custom style to remove  ·  Ctrl+Z undo",mat.textSecondary);
    return S_OK;
}
HRESULT Hud::drawBar(RECT desktop, RECT selection, const Image &source, const Image *preview, bool beauty) {
    auto *rt = target.Get();
    const auto &theme = ui::GetThemeTokens(accent, mode, systemDark);
    const auto &mat = ui::GetAcrylicMaterial(theme);
    auto btnMat = mat;
    if (btnMat.mode == ui::ResolvedThemeMode::Dark)
        btnMat.hoverFill = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f);
    RECT anchor = selection;
    OffsetRect(&anchor, desktop.left, desktop.top);
    ui::HudPlacementRequest req;
    req.anchorRectPx = area(anchor);
    const auto *monitor = ui::HudAvoidanceEngine::SelectMonitorForAnchor(monitors, req.anchorRectPx);
    if (!monitor) return E_FAIL;
    const auto work = monitor->workAreaPx;
    ui::RectF view{work.left - f(desktop.left), work.top - f(desktop.top),
                   work.right - f(desktop.left), work.bottom - f(desktop.top)};
    // Keep both action groups reachable at high DPI; wrap instead of hiding commands.
    const bool wrap = view.Width() < 718.f * monitor->ScaleX();
    const bool wide = view.Width() >= 988.f * monitor->ScaleX();
    const float barWidth = wide ? 962.f : wrap ? 362.f : 692.f;
    const float barHeight = wide ? 48.f : wrap ? 84.f : 46.f;
    const float sx = std::min(monitor->ScaleX(), view.Width() / (barWidth + 26.f));
    // Leave room to round the menu height, gaps and shadow padding up to pixels.
    const float sy = std::min(monitor->ScaleY(), (view.Height() - 6) / 248.f);
    if (sx <= 0 || sy <= 0) return E_INVALIDARG;
    // The acrylic shadow extends 3 DIP sideways and 6 DIP down.
    const LONG gx = LONG(std::ceil(8 * sx)), gy = LONG(std::ceil(8 * sy));
    const RECT safe{LONG(view.left) + gx, LONG(view.top) + gy,
                    LONG(view.right) - gx, LONG(view.bottom) - gy};
    if (width(safe) < 322 * sx || height(safe) < 46 * sy) return E_INVALIDARG;
    auto transform = [&](float left, float top, float x, float y) {
        rt->SetTransform(D2D1::Matrix3x2F::Scale(x, y) * D2D1::Matrix3x2F::Translation(left, top));
    };
    auto frost = [&](size_t index, RECT r, float radius) -> HRESULT {
        auto &cache = backdrops[index];
        if (!EqualRect(&r, &cache.bounds) || !EqualRect(&selection, &cache.selection) || !cache.bitmap) {
            Image patch;
            if (source.hasPixels()) patch = blurPatch(source, selection, preview, r, sx);
            else if (frozen && !preview) patch = frozenBlurPatch(*frozen, source, selection, r, sx);
            if (!patch.hasPixels()) return D2DERR_RECREATE_TARGET; // Retry from the frozen full source.

            auto hr = upload(rt, patch, cache.bitmap, false, true);
            if (FAILED(hr)) return hr;
            cache.bounds = r;
            cache.selection = selection;
        }
        ComPtr<ID2D1BitmapBrush> brush;
        auto hr = rt->CreateBitmapBrush(cache.bitmap.Get(), &brush);
        if (FAILED(hr)) return hr;
        const auto size = cache.bitmap->GetSize();
        brush->SetTransform(D2D1::Matrix3x2F::Scale(f(width(r)) / size.width, f(height(r)) / size.height) *
                            D2D1::Matrix3x2F::Translation(f(r.left), f(r.top)));
        rt->SetTransform(D2D1::Matrix3x2F::Identity());
        rt->FillRoundedRectangle(D2D1::RoundedRect(box(r), radius * sx, radius * sy), brush.Get());
        return S_OK;
    };
    buttons = {};
    panel = flyout = tooltip = {};
    presets = {};
    if (!preview || IsRectEmpty(&selection)) lockedBar.reset();
    if (preview) {
        float left, top;
        if (lockedBar && EqualRect(&selection, &lockedBar->selection) && EqualRect(&desktop, &lockedBar->desktop) &&
            barWidth == lockedBar->width && barHeight == lockedBar->height) {
            left = lockedBar->left;
            top = lockedBar->top;
        } else {
            std::array<ui::RectF, 8> handleObs{};
            if (!IsRectEmpty(&selection)) {
                const float hrad = 8.f * monitor->ScaleX();
                const auto pts = handles(selection);
                for (size_t i = 0; i < pts.size(); ++i) {
                    const float hx = f(pts[i].x + desktop.left), hy = f(pts[i].y + desktop.top);
                    handleObs[i] = {hx - hrad, hy - hrad, hx + hrad, hy + hrad};
                }
                req.obstaclesPx = handleObs;
            }
            req.hudWidthDip = barWidth * sx / monitor->ScaleX();
            req.hudHeightDip = barHeight * sy / monitor->ScaleY();
            const auto rect = ui::HudAvoidanceEngine::ComputePlacement(monitors, req).hudRectPx;
            left = std::clamp(rect.left - f(desktop.left), f(safe.left), f(safe.right) - barWidth * sx);
            top = std::clamp(rect.top - f(desktop.top), f(safe.top), f(safe.bottom) - barHeight * sy);
            if (!IsRectEmpty(&selection)) lockedBar = BarPlacement{selection, desktop, barWidth, barHeight, left, top};
        }
        auto bounds = [&](float x, float y, float w, float h) -> RECT {
            return {LONG(x), LONG(y), LONG(x + w * sx), LONG(y + h * sy)};
        };
        auto surface = [&](size_t index, RECT r, float w, float h) {
            auto hr = frost(index, r, mat.cornerRadiusDip);
            if (FAILED(hr)) return hr;
            transform(f(r.left), f(r.top), sx, sy);
            return ui::DrawAcrylicPanel(rt, {0, 0, w, h}, mat);
        };
        auto span = [wide](Tool tool) {
            if (!wide) return tool == Tool::Copy ? 72.f : tool >= Tool::Red && tool <= Tool::White ? 30.f : 34.f;
            if (tool >= Tool::Red && tool <= Tool::White) return 32.f;
            switch (tool) {
            case Tool::Beauty: case Tool::Copy: return 74.f;
            case Tool::Scroll: return 86.f;
            case Tool::Ocr: case Tool::Translate: case Tool::Pin: case Tool::Save: return 69.f;
            default: return 36.f;
            }
        };
        auto button = [&](Tool tool, RECT parent, float x, float y, bool split, float subWidth) -> HRESULT {
            const auto &action = actions[size_t(tool)];
            const bool swatch = tool >= Tool::Red && tool <= Tool::White;
            const auto visual = state(tool, beauty);
            const float buttonWidth = subWidth ? subWidth : span(tool);
            const float buttonHeight = wide && !subWidth && in(primaryTools, tool) ? 36.f : 34.f;
            std::wstring caption;
            ui::GhostButtonSpec spec{};
            // Keep a chosen subtool visible after its flyout closes.
            spec.icon = group != tool && in(children(tool), selected) ? actions[size_t(selected)].icon : action.icon;
            spec.iconSizeDip = 18;
            if (visual == ui::GhostButtonState::Disabled) {
                auto muted = mat.text;
                muted.a = .38f;
                spec.iconTintOverride = muted;
            }
            spec.focused = focus == tool;
            if (subWidth) caption = zh ? action.zh : action.en;
            if (wide) {
                switch (tool) {
                case Tool::Beauty: caption = zh ? L"美化" : L"Styles"; break;
                case Tool::Scroll: caption = ui::ResolveHudText("capture.scroll"); break;
                case Tool::Ocr: caption = ui::ResolveHudText("viewer.ocr"); break;
                case Tool::Translate: caption = ui::ResolveHudText("capture.translate"); break;
                case Tool::Pin: caption = ui::ResolveHudText("viewer.pin"); break;
                case Tool::Save: caption = ui::ResolveHudText("common.save"); break;
                default: break;
                }
            }
            if (tool == Tool::Copy) caption = ui::ResolveHudText("capture.done");
            if (!caption.empty()) {
                ui::PillMetrics metrics{};
                if (SUCCEEDED(ui::MeasureDynamicPill(write.Get(), {{}, caption, {}}, {}, theme, &metrics)) &&
                    metrics.labelTextWidthDip <= buttonWidth - 32)
                    spec.label = caption;
            } else if (swatch) {
                spec.icon.reset();
            } else if (tool == Tool::Thinner || tool == Tool::Thicker) {
                spec.icon.reset();
                spec.label = action.key;
                spec.fontSizeDip = 18;
            }
            if (split) {
                auto hr = ui::DrawAcrylicSeparator(rt, {x - 7, y, x - 5, y + 34}, true, mat);
                if (FAILED(hr)) return hr;
            }
            buttons[size_t(tool)] = bounds(f(parent.left) + x * sx, f(parent.top) + y * sy, buttonWidth, buttonHeight);
            auto hr = ui::DrawGhostIconButton(rt, write.Get(), &icons, {x, y, x + buttonWidth, y + buttonHeight}, spec, btnMat, theme, visual);
            if (SUCCEEDED(hr) && !subWidth && !children(tool).empty() && factory) {
                ComPtr<ID2D1PathGeometry> tri;
                ComPtr<ID2D1GeometrySink> sink;
                ComPtr<ID2D1SolidColorBrush> tb;
                const bool lit = group == tool || visual == ui::GhostButtonState::Hovered ||
                                 visual == ui::GhostButtonState::Selected ||
                                 visual == ui::GhostButtonState::SelectedHovered;
                if (SUCCEEDED(factory->CreatePathGeometry(&tri)) && SUCCEEDED(tri->Open(&sink)) &&
                    SUCCEEDED(rt->CreateSolidColorBrush(lit ? mat.accentColor : mat.textSecondary, &tb))) {
                    const float rx = x + buttonWidth - 2.5f, by = y + buttonHeight - 2.5f;
                    sink->BeginFigure({rx - 4.5f, by}, D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine({rx, by});
                    sink->AddLine({rx, by - 4.5f});
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    if (SUCCEEDED(sink->Close())) rt->FillGeometry(tri.Get(), tb.Get());
                }
            }
            if (FAILED(hr) || !swatch) return hr;
            return drawSwatch(rt, icons, tool, x + buttonWidth * .5f, y + 16, color == int(tool) - int(Tool::Red));
        };
        panel = bounds(left, top, barWidth, barHeight);
        auto hr = surface(0, panel, barWidth, barHeight);
        if (FAILED(hr)) return hr;
        float x = 6, row = 6;
        for (auto tool : primaryTools) {
            if (wrap && tool == Tool::Beauty) {
                x = 6;
                row += 38;
            }
            const bool split = (!wrap && tool == Tool::Beauty) || tool == Tool::Scroll || tool == Tool::Save ||
                               (wide && (tool == Tool::Mosaic || tool == Tool::Copy));
            if (split) x += tool == Tool::Mosaic ? 6.f : 10.f;
            hr = button(tool, panel, x, row, split, 0.f);
            if (FAILED(hr)) return hr;
            x += span(tool) + 2;
        }
        if (group == Tool::Beauty) {
            const float mx = std::min(sx, (f(width(safe))-1) / 576.f);
            const LONG room = std::max(panel.top-safe.top, safe.bottom-panel.bottom) - gy;
            const float my = std::min(sy, f(room-1) / 204.f);
            if (mx <= 0 || my <= 0) return S_OK;
            const LONG bw = LONG(std::ceil(576 * mx)), bh = LONG(std::ceil(204 * my));
            const bool preferBelow = panel.top >= selection.bottom;
            flyout = outside(safe, buttons[size_t(group)], panel, {}, selection, bw, bh, gx, gy, preferBelow);
            if (IsRectEmpty(&flyout)) {
                flyout = outside(safe, buttons[size_t(group)], panel, {}, {}, bw, bh, gx, gy, preferBelow);
            }
            if (IsRectEmpty(&flyout)) return S_OK;
            hr = frost(1, flyout, mat.cornerRadiusDip);
            if (FAILED(hr)) return hr;
            transform(f(flyout.left), f(flyout.top), mx, my);
            hr = drawBeauty(mx,my);
            if (FAILED(hr)) return hr;
        } else if (group != Tool::Count) {
            const auto sub = children(group);
            const bool style = hasStyle(group);
            const float w = wide ? 446.f : style ? 308.f : 118.f;
            const float h = style && !sub.empty() ? 84.f : 46.f;
            auto placeMenu = [&](RECT avoid) {
                RECT anchorButton = buttons[size_t(group)];
                if (wide) {
                    // Align the first swatch with the active tool on a wide toolbar.
                    anchorButton.right = anchorButton.left + LONG(std::lround(w * sx));
                }
                return outside(safe, anchorButton, panel, {}, avoid,
                               LONG(std::ceil(w * sx)), LONG(std::ceil(h * sy)), gx,
                               LONG(std::ceil(6 * sy)), true);
            };
            flyout = placeMenu(selection);
            // A full-screen crop must still expose every command.
            if (IsRectEmpty(&flyout)) flyout = placeMenu({});
            if (IsRectEmpty(&flyout)) return E_FAIL;
            hr = surface(1, flyout, w, h);
            if (FAILED(hr)) return hr;
            const float stride = wide ? 134.f : 36.f;
            x = (w - stride * f(int(sub.size()))) / 2;
            for (auto tool : sub) {
                hr = button(tool, flyout, x, style ? 44.f : 6.f, false, wide ? stride - 2 : 0.f);
                if (FAILED(hr)) return hr;
                x += stride;
            }
            if (style) {
                x = 6;
                for (auto tool : styleTools) {
                    const bool split = tool == Tool::Thinner;
                    if (split) x += 10;
                    if (tool == Tool::Thicker) {
                        const auto value = std::to_wstring(weight) + (wide ? L" px" : L"");
                        const float numberWidth = wide ? 48.f : 34.f;
                        ui::GhostButtonSpec thickness{};
                        thickness.label = value;
                        hr = ui::DrawGhostIconButton(rt, write.Get(), &icons, {x, 6, x + numberWidth, 40},
                                                     thickness, mat, theme, ui::GhostButtonState::Normal);
                        if (FAILED(hr)) return hr;
                        x += numberWidth;
                    }
                    hr = button(tool, flyout, x, 6, split, 0.f);
                    if (FAILED(hr)) return hr;
                    x += (tool == Tool::Thinner || tool == Tool::Thicker) ? 36.f : span(tool);
                }
                if (wide) {
                    x += 10;
                    for (size_t i = 0; i < weights.size(); ++i) {
                        using State = ui::GhostButtonState;
                        const int value = weights[i];
                        const bool hot = hoverWeight == value;
                        auto visual = hot && pressedWeight == value ? State::Pressed :
                            value == weight ? (hot ? State::SelectedHovered : State::Selected) :
                            hot ? State::Hovered : State::Normal;
                        const auto text = std::to_wstring(value);
                        ui::GhostButtonSpec preset{};
                        preset.label = text;
                        presets[i] = bounds(f(flyout.left) + x * sx, f(flyout.top) + 6 * sy, 32, 34);
                        hr = ui::DrawGhostIconButton(rt, write.Get(), &icons, {x, 6, x + 32, 40}, preset, mat, theme, visual);
                        if (FAILED(hr)) return hr;
                        x += 34;
                    }
                }
            }
        }
    }
    if (preview && !IsRectEmpty(&selection) && lensText) {
        wchar_t dims[32]{};
        swprintf_s(dims, L"%d × %d", width(selection), height(selection));
        const LONG dw = LONG(std::ceil(86.f * sx)), dh = LONG(std::ceil(24.f * sy));
        const LONG dy = selection.top - dh - 6 >= safe.top ? selection.top - dh - 6 : selection.top + 6;
        const LONG dx = std::clamp(selection.left, safe.left, std::max(safe.left, safe.right - dw));
        RECT badge{dx, dy, dx + dw, dy + dh}, ov{};
        if (!IntersectRect(&ov, &badge, &panel) && !IntersectRect(&ov, &badge, &flyout)) {
            rt->SetTransform(D2D1::Matrix3x2F::Identity());
            ComPtr<ID2D1SolidColorBrush> bb;
            if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0x1f1e1c, 0.86f), &bb))) {
                rt->FillRoundedRectangle(D2D1::RoundedRect(box(badge), 6.f * sx, 6.f * sy), bb.Get());
                bb->SetColor(D2D1::ColorF(0xf2f0ea));
                transform(f(badge.left), f(badge.top), sx, sy);
                rt->DrawText(dims, UINT(wcslen(dims)), lensText.Get(), {0, 0, 86.f, 24.f}, bb.Get());
            }
        }
    }
    ui::TooltipSpec tip{};
    tip.dpiScale = std::min(sx, sy);
    tip.viewportRectPx = view;
    std::wstring label;
    const auto tool = focus != Tool::Count ? focus : hover;
    const bool main = in(primaryTools, tool);
    RECT weightAnchor{};
    bool isWeightTip = false;
    if (preview) {
        if (tool == Tool::Count && hoverWeight != 0 && focus == Tool::Count && !hintPending) {
            for (size_t i = 0; i < weights.size(); ++i) {
                if (weights[i] == hoverWeight && !IsRectEmpty(&presets[i])) {
                    weightAnchor = presets[i];
                    isWeightTip = true;
                    break;
                }
            }
        }
        if (isWeightTip) {
            label = (zh ? L"线宽预设 · " : L"Stroke width · ") + std::to_wstring(hoverWeight) + L" px";
            tip.anchorRectPx = area(weightAnchor);
            tip.toolbarRectPx = area(flyout);
            tip.secondaryObstaclePx = area(selection);
        } else {
            if (tool == Tool::Count || IsRectEmpty(&buttons[size_t(tool)]) ||
                (focus == Tool::Count && hintPending)) return S_OK;
            const auto &action = actions[size_t(tool)];
            label = zh ? action.zh : action.en;
            switch (tool) {
            case Tool::Scroll: label = ui::ResolveHudText("capture.scroll"); break;
            case Tool::Ocr: label = ui::ResolveHudText("viewer.ocr"); break;
            case Tool::Translate: label = ui::ResolveHudText("capture.translate"); break;
            case Tool::Pin: label = ui::ResolveHudText("viewer.pin"); break;
            case Tool::Save: label = ui::ResolveHudText("common.save"); break;
            case Tool::Close: label = ui::ResolveHudText("common.cancel"); break;
            case Tool::Copy: label = ui::ResolveHudText("capture.done") + L" · " + ui::ResolveHudText("common.copy"); break;
            default: break;
            }
            appendGroupSummary(tool, group, selected, zh, label);
            if (tool == Tool::Thicker || tool == Tool::Thinner) label += L" · " + std::to_wstring(weight) + L" px";
            if (tool >= Tool::Red && tool <= Tool::White) {
                wchar_t hex[12]{};
                swprintf_s(hex, L" · #%06X", colors[int(tool) - int(Tool::Red)] & 0xffffffu);
                label += hex;
            }
            tip.shortcut = action.key;
            tip.anchorRectPx = area(buttons[size_t(tool)]);
            tip.toolbarRectPx = area(main ? panel : flyout);
            tip.secondaryObstaclePx = area(selection);
        }
    } else {
        label = zh ? L"拖动框选 · 单击窗口" : L"Drag or click a window";
        if (!IsRectEmpty(&selection)) label += zh ? L" · Enter 确认" : L" · Enter to select";
        label += zh ? L" · 取消" : L" · Cancel";
        tip.shortcut = L"Esc";
        tip.anchorRectPx = area(selection);
    }
    tip.label = label;
    ui::TooltipLayout layout{};
    auto hr = ui::ComputeExternalTooltipLayout(write.Get(), tip, theme, &layout);
    if (FAILED(hr)) return hr;
    auto pos = layout.windowRectPx;
    auto p = layout.panelRectDip;
    const auto scale = tip.dpiScale;
    if (preview) {
        const RECT anchorBox = isWeightTip ? weightAnchor : buttons[size_t(tool)];
        const bool fromMain = !isWeightTip && main;
        tooltip = outside(safe, anchorBox, fromMain ? panel : flyout, fromMain ? flyout : panel,
                          selection, std::lround((p.right - p.left) * scale),
                          std::lround((p.bottom - p.top) * scale), gx, gy, true);
        if (IsRectEmpty(&tooltip)) return S_OK;
        pos.left = f(tooltip.left) - p.left * scale;
        pos.top = f(tooltip.top) - p.top * scale;
    } else {
        tooltip = {LONG(pos.left + p.left * scale), LONG(pos.top + p.top * scale),
                   LONG(pos.left + p.right * scale), LONG(pos.top + p.bottom * scale)};
        if (IsRectEmpty(&tooltip)) return S_OK;
    }
    hr = frost(2, tooltip, 7);
    if (FAILED(hr)) return hr;
    transform(pos.left, pos.top, scale, scale);
    auto tipMat = mat;
    if (tipMat.mode == ui::ResolvedThemeMode::Dark) {
        tipMat.outerBorder = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.32f);
        tipMat.innerRim = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f);
    }
    return ui::DrawAcrylicTooltip(rt, write.Get(), tip, layout, tipMat, theme);
}
static bool publishColor(HWND wnd, const std::wstring &text) {
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    std::unique_ptr<std::remove_pointer_t<HGLOBAL>, decltype(&GlobalFree)> data(
        GlobalAlloc(GMEM_MOVEABLE, bytes), GlobalFree);
    if (!data) return false;
    auto *p = GlobalLock(data.get());
    if (!p) return false;
    memcpy(p, text.c_str(), bytes);
    GlobalUnlock(data.get());

    std::unique_lock clipLock(foundation::process_clipboard_mutex(), std::try_to_lock);
    if (!clipLock || !wnd || !OpenClipboard(wnd)) return false;
    const bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data.get());
    if (copied) data.release();
    CloseClipboard();
    return copied;
}
void Hud::copyColor(HWND wnd, Pixel pixel, bool rgb, bool sandboxed) {
    const auto c = pixel & 0xffffffu;
    wchar_t buf[32]{};
    if (rgb) swprintf_s(buf, L"rgb(%u, %u, %u)", c >> 16, (c >> 8) & 255, c & 255);
    else swprintf_s(buf, L"#%06X", c);
    const std::wstring text(buf);
    if (sandboxed) return;
    if (!publishColor(wnd, text)) {
        ui::GlobalToastHud().ShowKey("common.failed", {ui::ToastTone::Error});
        return;
    }
    const std::wstring_view arg(text);
    ui::GlobalToastHud().Show(ui::FormatHudText("toast.color.copied", {&arg, 1}), {ui::ToastTone::Success});
}
} // namespace coop::capture_snip
