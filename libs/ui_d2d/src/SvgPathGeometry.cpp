// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: Full SVG 1.1 path parser into ID2D1PathGeometry and cached vector icon/brand renderer.
// Dependencies: SvgPathGeometry.h, IconRegistry.h, d2d1.h, wrl/client.h.
// Thread Affinity: UI-Thread (ID2D1Factory / ID2D1RenderTarget).
// Ownership: Owns ComPtr geometries and stroke styles; zero bare Release().
// Invariants: Supports M/L/H/V/C/S/Q/T/A/Z abs+rel, implicit repeats, and compact arc flags.

#include "coop/ui_d2d/SvgPathGeometry.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>

namespace coop::ui_d2d {
namespace {

class SvgPathCursor {
public:
    explicit SvgPathCursor(std::string_view s) noexcept : s_(s) {}

    void SkipWhitespaceAndCommas() noexcept {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' ||
                s_[pos_] == '\n' || s_[pos_] == ',')) {
            ++pos_;
        }
    }

    [[nodiscard]] bool Eof() noexcept {
        SkipWhitespaceAndCommas();
        return pos_ >= s_.size();
    }

    [[nodiscard]] bool PeekIsCommand() noexcept {
        SkipWhitespaceAndCommas();
        return pos_ < s_.size() && std::isalpha(static_cast<unsigned char>(s_[pos_])) != 0;
    }

    [[nodiscard]] char ReadCommand() noexcept {
        SkipWhitespaceAndCommas();
        return pos_ < s_.size() ? s_[pos_++] : '\0';
    }

    [[nodiscard]] bool ReadFlag(int& outFlag) noexcept {
        SkipWhitespaceAndCommas();
        if (pos_ >= s_.size()) {
            return false;
        }
        if (s_[pos_] == '0' || s_[pos_] == '1') {
            outFlag = (s_[pos_++] == '1') ? 1 : 0;
            return true;
        }
        return false;
    }

    [[nodiscard]] size_t Position() const noexcept { return pos_; }

    [[nodiscard]] bool ReadNumber(float& outValue) noexcept {
        SkipWhitespaceAndCommas();
        if (pos_ >= s_.size()) {
            return false;
        }
        const size_t start = pos_;
        if (s_[pos_] == '+' || s_[pos_] == '-') {
            ++pos_;
        }
        bool hasDigits = false;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_])) != 0) {
            hasDigits = true;
            ++pos_;
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_])) != 0) {
                hasDigits = true;
                ++pos_;
            }
        }
        if (!hasDigits) {
            pos_ = start;
            return false;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) {
                ++pos_;
            }
            bool expDigits = false;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_])) != 0) {
                expDigits = true;
                ++pos_;
            }
            if (!expDigits) {
                return false;
            }
        }

        constexpr size_t kMaxNumberLength = 63u;
        const size_t len = pos_ - start;
        if (len == 0u || len > kMaxNumberLength) {
            return false;
        }

        const char* first = s_.data() + start;
        const char* const last = first + len;
        if (*first == '+') {
            ++first;
        }
        float value = 0.0f;
        const auto [ptr, ec] = std::from_chars(first, last, value);
        if (ec != std::errc{} || ptr != last || !std::isfinite(value)) {
            return false;
        }
        outValue = value;
        return true;
    }

private:
    std::string_view s_;
    size_t pos_ = 0;
};

SvgPathBuildResult ParsePath(
    ID2D1Factory* factory,
    std::string_view svgPathData,
    D2D1_FIGURE_BEGIN figureBegin,
    D2D1_FILL_MODE fillMode) noexcept {
    SvgPathBuildResult result{};
    if (factory == nullptr || svgPathData.empty()) {
        result.hr = E_INVALIDARG;
        return result;
    }

    Microsoft::WRL::ComPtr<ID2D1PathGeometry> geom;
    result.hr = factory->CreatePathGeometry(&geom);
    if (FAILED(result.hr)) {
        return result;
    }

    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    result.hr = geom->Open(&sink);
    if (FAILED(result.hr)) {
        return result;
    }
    sink->SetFillMode(fillMode);

    SvgPathCursor cur(svgPathData);
    D2D1_POINT_2F pt{0.0f, 0.0f};
    D2D1_POINT_2F startPt{0.0f, 0.0f};
    D2D1_POINT_2F lastCtrl{0.0f, 0.0f};
    char prevCmd = '\0';
    char cmd = '\0';
    bool figureOpen = false;

    auto closeFigureIfOpen = [&](D2D1_FIGURE_END endKind) noexcept {
        if (figureOpen) {
            sink->EndFigure(endKind);
            figureOpen = false;
        }
    };
    auto isFinitePoint = [](D2D1_POINT_2F p) noexcept -> bool {
        return std::isfinite(p.x) && std::isfinite(p.y);
    };

    while (!cur.Eof()) {
        const size_t iterStartPos = cur.Position();
        if (cur.PeekIsCommand()) {
            cmd = cur.ReadCommand();
        } else if (cmd == '\0') {
            result.hr = E_INVALIDARG;
            return result;
        }
        const bool rel = (cmd >= 'a' && cmd <= 'z');
        const char upper = static_cast<char>(std::toupper(static_cast<unsigned char>(cmd)));
        ++result.commandCount;

        if (upper == 'M') {
            float x = 0.0f, y = 0.0f;
            if (!cur.ReadNumber(x) || !cur.ReadNumber(y)) {
                result.hr = E_INVALIDARG;
                return result;
            }
            const D2D1_POINT_2F nextPt = rel ? D2D1::Point2F(pt.x + x, pt.y + y) : D2D1::Point2F(x, y);
            if (!isFinitePoint(nextPt)) {
                result.hr = E_INVALIDARG;
                return result;
            }
            closeFigureIfOpen(D2D1_FIGURE_END_OPEN);
            pt = nextPt;
            startPt = pt;
            sink->BeginFigure(pt, figureBegin);
            figureOpen = true;
            ++result.figureCount;
            lastCtrl = pt;
            prevCmd = upper;
            cmd = rel ? 'l' : 'L';
        } else if (upper == 'Z') {
            closeFigureIfOpen(D2D1_FIGURE_END_CLOSED);
            pt = startPt;
            lastCtrl = pt;
            prevCmd = 'Z';
            cmd = '\0';
        } else {
            if (!figureOpen) {
                sink->BeginFigure(pt, figureBegin);
                startPt = pt;
                figureOpen = true;
                ++result.figureCount;
            }

            if (upper == 'L') {
                float x = 0.0f, y = 0.0f;
                if (!cur.ReadNumber(x) || !cur.ReadNumber(y)) { result.hr = E_INVALIDARG; return result; }
                const D2D1_POINT_2F nextPt = rel ? D2D1::Point2F(pt.x + x, pt.y + y) : D2D1::Point2F(x, y);
                if (!isFinitePoint(nextPt)) { result.hr = E_INVALIDARG; return result; }
                pt = nextPt;
                sink->AddLine(pt);
                lastCtrl = pt;
            } else if (upper == 'H') {
                float x = 0.0f;
                if (!cur.ReadNumber(x)) { result.hr = E_INVALIDARG; return result; }
                const float nextX = rel ? (pt.x + x) : x;
                if (!std::isfinite(nextX)) { result.hr = E_INVALIDARG; return result; }
                pt.x = nextX;
                sink->AddLine(pt);
                lastCtrl = pt;
            } else if (upper == 'V') {
                float y = 0.0f;
                if (!cur.ReadNumber(y)) { result.hr = E_INVALIDARG; return result; }
                const float nextY = rel ? (pt.y + y) : y;
                if (!std::isfinite(nextY)) { result.hr = E_INVALIDARG; return result; }
                pt.y = nextY;
                sink->AddLine(pt);
                lastCtrl = pt;
            } else if (upper == 'C' || upper == 'S') {
                float x1 = 0.0f, y1 = 0.0f, x2 = 0.0f, y2 = 0.0f, x = 0.0f, y = 0.0f;
                if (upper == 'C') {
                    if (!cur.ReadNumber(x1) || !cur.ReadNumber(y1) ||
                        !cur.ReadNumber(x2) || !cur.ReadNumber(y2) ||
                        !cur.ReadNumber(x) || !cur.ReadNumber(y)) { result.hr = E_INVALIDARG; return result; }
                    if (rel) { x1 += pt.x; y1 += pt.y; x2 += pt.x; y2 += pt.y; x += pt.x; y += pt.y; }
                } else {
                    if (!cur.ReadNumber(x2) || !cur.ReadNumber(y2) ||
                        !cur.ReadNumber(x) || !cur.ReadNumber(y)) { result.hr = E_INVALIDARG; return result; }
                    if (rel) { x2 += pt.x; y2 += pt.y; x += pt.x; y += pt.y; }
                    if (prevCmd == 'C' || prevCmd == 'S') {
                        x1 = 2.0f * pt.x - lastCtrl.x;
                        y1 = 2.0f * pt.y - lastCtrl.y;
                    } else {
                        x1 = pt.x;
                        y1 = pt.y;
                    }
                }
                const D2D1_POINT_2F c1 = D2D1::Point2F(x1, y1);
                const D2D1_POINT_2F c2 = D2D1::Point2F(x2, y2);
                const D2D1_POINT_2F endPt = D2D1::Point2F(x, y);
                if (!isFinitePoint(c1) || !isFinitePoint(c2) || !isFinitePoint(endPt)) {
                    result.hr = E_INVALIDARG;
                    return result;
                }
                sink->AddBezier(D2D1::BezierSegment(c1, c2, endPt));
                lastCtrl = c2;
                pt = endPt;
            } else if (upper == 'Q' || upper == 'T') {
                float qx = 0.0f, qy = 0.0f, x = 0.0f, y = 0.0f;
                if (upper == 'Q') {
                    if (!cur.ReadNumber(qx) || !cur.ReadNumber(qy) ||
                        !cur.ReadNumber(x) || !cur.ReadNumber(y)) { result.hr = E_INVALIDARG; return result; }
                    if (rel) { qx += pt.x; qy += pt.y; x += pt.x; y += pt.y; }
                } else {
                    if (!cur.ReadNumber(x) || !cur.ReadNumber(y)) { result.hr = E_INVALIDARG; return result; }
                    if (rel) { x += pt.x; y += pt.y; }
                    if (prevCmd == 'Q' || prevCmd == 'T') {
                        qx = 2.0f * pt.x - lastCtrl.x;
                        qy = 2.0f * pt.y - lastCtrl.y;
                    } else {
                        qx = pt.x;
                        qy = pt.y;
                    }
                }
                const D2D1_POINT_2F ctrl = D2D1::Point2F(qx, qy);
                const D2D1_POINT_2F endPt = D2D1::Point2F(x, y);
                if (!isFinitePoint(ctrl) || !isFinitePoint(endPt)) {
                    result.hr = E_INVALIDARG;
                    return result;
                }
                sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(ctrl, endPt));
                lastCtrl = ctrl;
                pt = endPt;
            } else if (upper == 'A') {
                float rx = 0.0f, ry = 0.0f, rot = 0.0f, x = 0.0f, y = 0.0f;
                int largeArc = 0, sweep = 0;
                if (!cur.ReadNumber(rx) || !cur.ReadNumber(ry) || !cur.ReadNumber(rot) ||
                    !cur.ReadFlag(largeArc) || !cur.ReadFlag(sweep) ||
                    !cur.ReadNumber(x) || !cur.ReadNumber(y)) { result.hr = E_INVALIDARG; return result; }
                const D2D1_POINT_2F endPt = rel ? D2D1::Point2F(pt.x + x, pt.y + y) : D2D1::Point2F(x, y);
                if (!isFinitePoint(endPt)) { result.hr = E_INVALIDARG; return result; }
                rx = std::fabs(rx);
                ry = std::fabs(ry);
                if (rx < 1e-4f || ry < 1e-4f) {
                    sink->AddLine(endPt);
                } else {
                    sink->AddArc(D2D1::ArcSegment(
                        endPt, D2D1::SizeF(rx, ry), rot,
                        sweep != 0 ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                        largeArc != 0 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
                }
                pt = endPt;
                lastCtrl = pt;
            } else {
                result.hr = E_INVALIDARG;
                return result;
            }
            prevCmd = upper;
        }
        if (cur.Position() <= iterStartPos) {
            result.hr = E_INVALIDARG;
            return result;
        }
    }

    closeFigureIfOpen(D2D1_FIGURE_END_OPEN);
    result.hr = sink->Close();
    if (SUCCEEDED(result.hr)) {
        result.geometry = std::move(geom);
    }
    return result;
}

// SVG gradients live in the unit square. Transform the brush along with the
// bounding box so the direction remains correct for non-square glyphs.
template<size_t N>
HRESULT MakeBrandGradient(
    ID2D1RenderTarget* rt, ID2D1Geometry* geometry, float endX,
    const D2D1_GRADIENT_STOP (&stops)[N], ID2D1LinearGradientBrush** brush) noexcept {
    D2D1_RECT_F bounds{};
    HRESULT hr = geometry->GetBounds(nullptr, &bounds);
    if (FAILED(hr)) return hr;
    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> collection;
    hr = rt->CreateGradientStopCollection(stops, static_cast<UINT32>(N), &collection);
    if (FAILED(hr)) return hr;
    const auto box = D2D1::Matrix3x2F::Scale(bounds.right - bounds.left, bounds.bottom - bounds.top)
        * D2D1::Matrix3x2F::Translation(bounds.left, bounds.top);
    return rt->CreateLinearGradientBrush(
        D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(endX, 1)),
        D2D1::BrushProperties(1.0f, box), collection.Get(), brush);
}

} // namespace

SvgPathBuildResult ParseSvgPathToD2D(
    ID2D1Factory* factory,
    std::string_view svgPathData,
    D2D1_FIGURE_BEGIN figureBegin) noexcept {
    return ParsePath(factory, svgPathData, figureBegin, D2D1_FILL_MODE_WINDING);
}

SvgIconCache::SvgIconCache(ID2D1Factory* factory) noexcept {
    (void)Initialize(factory);
}

HRESULT SvgIconCache::Initialize(ID2D1Factory* factory) noexcept {
    if (factory == nullptr) {
        return E_INVALIDARG;
    }
    Reset();
    factory_ = factory;

    const D2D1_STROKE_STYLE_PROPERTIES strokeProps = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND,
        4.0f,
        D2D1_DASH_STYLE_SOLID,
        0.0f);
    const HRESULT hr = factory_->CreateStrokeStyle(strokeProps, nullptr, 0, &roundStroke_);
    if (FAILED(hr)) {
        Reset();
    }
    return hr;
}

void SvgIconCache::Reset() noexcept {
    for (auto& entry : iconCache_) {
        entry.built = false;
        entry.paths.clear();
    }
    brand_ = {};
    customCache_.clear();
    roundStroke_.Reset();
    factory_.Reset();
}

HRESULT SvgIconCache::EnsureIconBuilt(
    IconId id,
    const CachedIconEntry** outEntry) noexcept {
    if (factory_ == nullptr || outEntry == nullptr) {
        return E_INVALIDARG;
    }
    const auto idx = static_cast<size_t>(id);
    if (idx >= iconCache_.size()) {
        return E_INVALIDARG;
    }
    auto& entry = iconCache_[idx];
    if (!entry.built) {
        const IconDescriptor& desc = GetIconDescriptor(id);
        const D2D1_FIGURE_BEGIN figBegin = desc.fillMode
            ? D2D1_FIGURE_BEGIN_FILLED
            : D2D1_FIGURE_BEGIN_HOLLOW;
        std::vector<Microsoft::WRL::ComPtr<ID2D1PathGeometry>> built;
        built.reserve(desc.pathCount);
        for (std::string_view p : desc.PathSpan()) {
            auto parsed = ParseSvgPathToD2D(factory_.Get(), p, figBegin);
            if (!parsed.Succeeded()) {
                return FAILED(parsed.hr) ? parsed.hr : E_FAIL;
            }
            built.push_back(std::move(parsed.geometry));
        }
        entry.paths = std::move(built);
        entry.built = true;
    }
    *outEntry = &entry;
    return S_OK;
}

HRESULT SvgIconCache::GetOrBuildIcon(
    IconId id,
    std::vector<Microsoft::WRL::ComPtr<ID2D1PathGeometry>>* outPaths) noexcept {
    if (outPaths == nullptr) {
        return E_INVALIDARG;
    }
    const CachedIconEntry* entry = nullptr;
    const HRESULT hr = EnsureIconBuilt(id, &entry);
    if (FAILED(hr)) {
        return hr;
    }
    *outPaths = entry->paths;
    return S_OK;
}

HRESULT SvgIconCache::GetOrBuildCustomPath(
    std::string_view svgPathData,
    bool filled,
    ID2D1PathGeometry** outGeometry) noexcept {
    if (factory_ == nullptr || svgPathData.empty() || outGeometry == nullptr) {
        return E_INVALIDARG;
    }
    std::string key;
    key.reserve(svgPathData.size() + 2u);
    key.push_back(filled ? 'F' : 'S');
    key.push_back(':');
    key.append(svgPathData);

    auto it = customCache_.find(key);
    if (it != customCache_.end()) {
        *outGeometry = it->second.Get();
        (*outGeometry)->AddRef();
        return S_OK;
    }
    auto parsed = ParseSvgPathToD2D(
        factory_.Get(),
        svgPathData,
        filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
    if (!parsed.Succeeded()) {
        return FAILED(parsed.hr) ? parsed.hr : E_FAIL;
    }
    auto [inserted, ok] = customCache_.emplace(std::move(key), parsed.geometry);
    *outGeometry = inserted->second.Get();
    (*outGeometry)->AddRef();
    return S_OK;
}

HRESULT SvgIconCache::DrawIcon(
    ID2D1RenderTarget* rt,
    IconId id,
    D2D1_RECT_F destRect,
    D2D1_COLOR_F color,
    float strokeWidth) noexcept {
    if (rt == nullptr || factory_ == nullptr) {
        return E_INVALIDARG;
    }
    const float w = destRect.right - destRect.left;
    const float h = destRect.bottom - destRect.top;
    if (w <= 0.0f || h <= 0.0f) {
        return S_OK;
    }

    const CachedIconEntry* entry = nullptr;
    HRESULT hr = EnsureIconBuilt(id, &entry);
    if (FAILED(hr)) {
        return hr;
    }

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    hr = rt->CreateSolidColorBrush(color, &brush);
    if (FAILED(hr)) {
        return hr;
    }

    const IconDescriptor& desc = GetIconDescriptor(id);
    const float vb = desc.viewBoxSize > 0.0f ? desc.viewBoxSize : 24.0f;
    const float scale = std::min(w, h) / vb;
    const float offsetX = destRect.left + (w - vb * scale) * 0.5f;
    const float offsetY = destRect.top + (h - vb * scale) * 0.5f;

    D2D1_MATRIX_3X2_F prevTransform{};
    rt->GetTransform(&prevTransform);
    const D2D1_MATRIX_3X2_F iconTransform =
        D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(offsetX, offsetY);
    rt->SetTransform(iconTransform * prevTransform);

    for (const auto& geom : entry->paths) {
        if (desc.fillMode) {
            rt->FillGeometry(geom.Get(), brush.Get());
        } else {
            rt->DrawGeometry(geom.Get(), brush.Get(), strokeWidth, roundStroke_.Get());
        }
    }

    rt->SetTransform(prevTransform);
    return S_OK;
}

HRESULT SvgIconCache::DrawBrandBadge(
    ID2D1RenderTarget* rt,
    D2D1_RECT_F destRect,
    const ThemeTokens& /*tokens*/) noexcept {
    if (rt == nullptr || factory_ == nullptr) {
        return E_INVALIDARG;
    }
    const float w = destRect.right - destRect.left;
    const float h = destRect.bottom - destRect.top;
    if (w <= 0.0f || h <= 0.0f) {
        return S_OK;
    }

    // The full-color 64-unit artwork is shared across accents. Keep it separate
    // from the tintable 24-unit registry icon and caller-owned custom paths.
    using Microsoft::WRL::ComPtr;
    using Matrix = D2D1::Matrix3x2F;
    if (!brand_.keycap) {
        auto keycap = ParsePath(factory_.Get(),
            "M28 0C39 0 45 0 49.5 3.5C55 7.5 56 13 56 26S55 44.5 49.5 48.5C45 52 39 52 28 52"
            "S11 52 6.5 48.5C1 44.5 0 39 0 26S1 7.5 6.5 3.5C11 0 17 0 28 0Z",
            D2D1_FIGURE_BEGIN_FILLED, D2D1_FILL_MODE_WINDING);
        if (!keycap.Succeeded()) return keycap.hr;
        auto letterC = ParsePath(factory_.Get(),
            "M30.3 16.1C34.6 18.7 31.9 24.1 27.6 22.2C23.6 20.4 19.2 22.9 19.2 27S23.6 33.6 27.6 31.8"
            "C31.9 29.9 34.6 35.3 30.3 37.9A13.1 13.1 0 1 1 30.3 16.1Z",
            D2D1_FIGURE_BEGIN_FILLED, D2D1_FILL_MODE_WINDING);
        if (!letterC.Succeeded()) return letterC.hr;
        auto letterO = ParsePath(factory_.Get(),
            "M51.6891 23.8500A8.3 8.3 0 0 1 51.6891 32.1500L50.9386 33.4500"
            "A8.3 8.3 0 0 1 43.7506 37.6000L42.2494 37.6000A8.3 8.3 0 0 1 35.0614 33.4500"
            "L34.3109 32.1500A8.3 8.3 0 0 1 34.3109 23.8500L35.0614 22.5500"
            "A8.3 8.3 0 0 1 42.2494 18.4000L43.7506 18.4000A8.3 8.3 0 0 1 50.9386 22.5500Z M47.55 28"
            "A4.55 4.55 0 1 0 38.45 28A4.55 4.55 0 1 0 47.55 28Z",
            D2D1_FIGURE_BEGIN_FILLED, D2D1_FILL_MODE_ALTERNATE);
        if (!letterO.Succeeded()) return letterO.hr;
        brand_ = {std::move(keycap.geometry), std::move(letterC.geometry), std::move(letterO.geometry)};
    }

    static const D2D1_GRADIENT_STOP baseStops[] = {
        {0.0f, D2D1::ColorF(0xFFDB92u)},
        {0.17f, D2D1::ColorF(0xFFAB51u)},
        {0.5f, D2D1::ColorF(0xF87527u)},
        {0.85f, D2D1::ColorF(0xFF9740u)},
        {1.0f, D2D1::ColorF(0xFFCB79u)},
    };
    static const D2D1_GRADIENT_STOP edgeStops[] = {
        {0.0f, D2D1::ColorF(0xFFFFFFu)},
        {1.0f, D2D1::ColorF(0xBEBBC0u)},
    };
    static const D2D1_GRADIENT_STOP porcelainStops[] = {
        {0.0f, D2D1::ColorF(0xFFFFFFu)},
        {1.0f, D2D1::ColorF(0xE8E6E5u)},
    };
    static const D2D1_GRADIENT_STOP inkStops[] = {
        {0.0f, D2D1::ColorF(0x667387u)},
        {0.52f, D2D1::ColorF(0x39465Cu)},
        {1.0f, D2D1::ColorF(0x233047u)},
    };
    static const D2D1_GRADIENT_STOP amberStops[] = {
        {0.0f, D2D1::ColorF(0xFFA161u)},
        {0.52f, D2D1::ColorF(0xFA7545u)},
        {1.0f, D2D1::ColorF(0xDE4832u)},
    };

    ComPtr<ID2D1SolidColorBrush> white;
    HRESULT hr = rt->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &white);
    if (FAILED(hr)) return hr;
    ComPtr<ID2D1LinearGradientBrush> base, edge, porcelain, ink, amber;
    hr = MakeBrandGradient(rt, brand_.keycap.Get(), 1.0f, baseStops, &base);
    if (FAILED(hr)) return hr;
    hr = MakeBrandGradient(rt, brand_.keycap.Get(), 0.14f, edgeStops, &edge);
    if (FAILED(hr)) return hr;
    hr = MakeBrandGradient(rt, brand_.keycap.Get(), 0.24f, porcelainStops, &porcelain);
    if (FAILED(hr)) return hr;
    hr = MakeBrandGradient(rt, brand_.letterC.Get(), 0.45f, inkStops, &ink);
    if (FAILED(hr)) return hr;
    hr = MakeBrandGradient(rt, brand_.letterO.Get(), 0.45f, amberStops, &amber);
    if (FAILED(hr)) return hr;

    D2D1_MATRIX_3X2_F previous{};
    rt->GetTransform(&previous);
    const auto antialias = rt->GetAntialiasMode();
    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const float side = std::min(w, h);
    const auto badge = Matrix::Rotation(-9.0f, D2D1::Point2F(32, 32))
        * Matrix::Scale(side / 64.0f, side / 64.0f)
        * Matrix::Translation(destRect.left + (w - side) * 0.5f, destRect.top + (h - side) * 0.5f)
        * previous;
    auto layer = [&](float x, float y, float width, float height, ID2D1Brush* brush) {
        rt->SetTransform(Matrix::Scale(width / 56.0f, height / 52.0f) * Matrix::Translation(x, y) * badge);
        rt->FillGeometry(brand_.keycap.Get(), brush);
    };
    layer(4, 10, 56, 51, base.Get());
    layer(4, 3, 56, 53, edge.Get());
    layer(4, 3, 56, 50.5f, white.Get());
    layer(4.75f, 4, 54.5f, 49, porcelain.Get());

    const auto letters = Matrix::Translation(0.4f, 0.7f) * badge;
    rt->SetTransform(Matrix::Translation(0, 0.55f) * letters);
    rt->FillGeometry(brand_.letterC.Get(), white.Get());
    rt->FillGeometry(brand_.letterO.Get(), white.Get());
    rt->SetTransform(letters);
    rt->FillGeometry(brand_.letterC.Get(), ink.Get());
    rt->FillGeometry(brand_.letterO.Get(), amber.Get());
    rt->SetTransform(previous);
    rt->SetAntialiasMode(antialias);
    return S_OK;
}

size_t SvgIconCache::CachedIconCount() const noexcept {
    size_t count = 0;
    for (const auto& entry : iconCache_) {
        if (entry.built) {
            ++count;
        }
    }
    return count;
}

} // namespace coop::ui_d2d
