// Purpose: Vector rasterizer, stroke splitting and 50-step history
// Entry: render, Document::apply
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#include "Markup.h"
#include "BeautyStore.h"
#include "MarkupCurveGeometry.h"
#include <objidl.h>
#include <gdiplus.h>
#include <unordered_map>
namespace coop::capture_snip {
RECT Mark::box() const {
    if (points.empty())
        return {};
    POINT a = points.front(), b = points.back();
    if (tool == Tool::Number)
        return {a.x - 14, a.y - 14, a.x + 15, a.y + 15};
    if ((tool == Tool::Text || tool == Tool::Watermark) && std::abs(a.x - b.x) < 6) {
        b.x = a.x + int(text.size()) * 24 + 8;
        b.y = a.y + 32;
    }
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x) + 1, std::max(a.y, b.y) + 1};
}
namespace {
using Marks = decltype(Scene::marks);
float distanceSq(POINT p, POINT a, POINT b) noexcept {
    const float dx = f(b.x - a.x), dy = f(b.y - a.y);
    const float px = f(p.x - a.x), py = f(p.y - a.y);
    const float t = std::clamp((px * dx + py * dy) / std::max(1.f, dx * dx + dy * dy), 0.f, 1.f);
    const float rx = px - t * dx, ry = py - t * dy;
    return rx * rx + ry * ry;
}
template <class F> bool sampleUntil(const std::vector<POINT> &pts, F fn) {
    if (pts.empty())
        return false;
    if (fn(pts.front()))
        return true;
    for (size_t i = 1; i < pts.size(); ++i) {
        auto a = pts[i - 1], b = pts[i];
        int steps = std::max(1, int(std::hypot(b.x - a.x, b.y - a.y) / 2));
        for (int j = 1; j <= steps; ++j)
            if (fn(POINT{a.x + MulDiv(b.x - a.x, j, steps), a.y + MulDiv(b.y - a.y, j, steps)}))
                return true;
    }
    return false;
}
template <class F> void sample(const std::vector<POINT> &pts, F fn) {
    sampleUntil(pts, [&](POINT p) {
        fn(p);
        return false;
    });
}
RECT pointsBounds(const std::vector<POINT> &pts, LONG pad = 0) noexcept {
    if (pts.empty())
        return {};
    LONG minX = pts[0].x, maxX = pts[0].x, minY = pts[0].y, maxY = pts[0].y;
    for (size_t i = 1; i < pts.size(); ++i) {
        minX = std::min(minX, pts[i].x);
        maxX = std::max(maxX, pts[i].x);
        minY = std::min(minY, pts[i].y);
        maxY = std::max(maxY, pts[i].y);
    }
    return {minX - pad, minY - pad, maxX + pad + 1, maxY + pad + 1};
}
bool erase(Marks &marks, const Mark &eraser) {
    Marks next;
    next.reserve(marks.size());
    bool changed = false;
    const float radius = f(eraser.weight + 6);
    const float radiusSq = radius * radius;
    const LONG inflate = LONG(std::ceil(radius)) + 1;
    const auto &path = eraser.points;
    const RECT eraserBox = pointsBounds(path, inflate);
    struct Chunk {
        RECT box;
        size_t begin, end;
    };
    std::vector<Chunk> chunks;
    if (path.size() > 1) {
        chunks.reserve((path.size() + 14) / 16);
        for (size_t segBegin = 1; segBegin < path.size(); segBegin += 16) {
            const size_t segEnd = std::min(path.size(), segBegin + 16);
            LONG minX = path[segBegin - 1].x, maxX = minX;
            LONG minY = path[segBegin - 1].y, maxY = minY;
            for (size_t i = segBegin; i < segEnd; ++i) {
                minX = std::min(minX, path[i].x);
                maxX = std::max(maxX, path[i].x);
                minY = std::min(minY, path[i].y);
                maxY = std::max(maxY, path[i].y);
            }
            chunks.push_back({{minX - inflate, minY - inflate, maxX + inflate + 1, maxY + inflate + 1}, segBegin, segEnd});
        }
    }
    for (auto &item : marks) {
        const auto &m = *item;
        RECT ov{};
        if (m.tool == Tool::Pen) {
            const RECT penBox = pointsBounds(m.points);
            if (!IntersectRect(&ov, &penBox, &eraserBox)) {
                next.push_back(item);
                continue;
            }
            Mark fragment = m;
            fragment.points.clear();
            bool cut = false;
            auto flush = [&] {
                if (fragment.points.empty())
                    return;
                next.push_back(std::make_shared<Mark>(fragment));
                fragment.points.clear();
            };
            sample(m.points, [&](POINT p) {
                bool hit = false;
                if (PtInRect(&eraserBox, p)) {
                    if (chunks.empty()) {
                        hit = distanceSq(p, path[0], path[0]) <= radiusSq;
                    } else {
                        for (const auto &ch : chunks) {
                            if (!PtInRect(&ch.box, p))
                                continue;
                            for (size_t i = ch.begin; i < ch.end; ++i) {
                                if (distanceSq(p, path[i - 1], path[i]) <= radiusSq) {
                                    hit = true;
                                    break;
                                }
                            }
                            if (hit)
                                break;
                        }
                    }
                }
                if (hit) {
                    cut = true;
                    flush();
                } else
                    fragment.points.push_back(p);
            });
            if (cut) {
                changed = true;
                flush();
            } else
                next.push_back(item);
            continue;
        }
        const RECT markBox = m.box();
        if (!IntersectRect(&ov, &markBox, &eraserBox)) {
            next.push_back(item);
            continue;
        }
        RECT r = markBox;
        InflateRect(&r, LONG(radius), LONG(radius));
        const bool isSegment = m.tool == Tool::Line || m.tool == Tool::Arrow;
        const bool hit = sampleUntil(path, [&](POINT p) {
            if (isSegment)
                return PtInRect(&r, p) && distanceSq(p, m.points.front(), m.points.back()) <= radiusSq;
            return PtInRect(&r, p) != FALSE;
        });
        if (!hit)
            next.push_back(item);
        else
            changed = true;
    }
    if (changed)
        marks = std::move(next);
    return changed;
}
void draw(Image &dst, const Mark &m, int sequence, Refiner *refiner, RECT *caret) {
    if (m.points.empty() || !dst.hasPixels())
        return;
    namespace g = Gdiplus;
    Pixel ink = m.ink;
    switch (m.tool) {
    case Tool::Magnifier:
        ink = effect(dst, m, refiner);
        break;
    case Tool::Mosaic:
    case Tool::Highlight:
    case Tool::Blur:
    case Tool::Spotlight:
    case Tool::TextReplace:
    case Tool::Inpaint:
        effect(dst, m, refiner, caret);
        return;
    default:
        break;
    }
    g::Bitmap bitmap(dst.w, dst.h, 4 * dst.w, PixelFormat32bppARGB, reinterpret_cast<BYTE *>(dst.data.data()));
    g::Graphics canvas(&bitmap);
    canvas.SetSmoothingMode(g::SmoothingModeAntiAlias);
    canvas.SetTextRenderingHint(g::TextRenderingHintAntiAliasGridFit);
    g::Pen pen(g::Color(ink), f(m.weight));
    pen.SetLineJoin(g::LineJoinRound);
    pen.SetLineCap(g::LineCapRound, g::LineCapRound, g::DashCapRound);
    RECT r = m.box();
    int x = r.left, y = r.top, w = width(r), h = height(r);
    auto a = m.points.front(), b = m.points.back();
    switch (m.tool) {
    case Tool::Rectangle:
        canvas.DrawRectangle(&pen, x, y, w - 1, h - 1);
        break;
    case Tool::Magnifier:
    case Tool::Ellipse:
        canvas.DrawEllipse(&pen, x, y, w - 1, h - 1);
        break;
    case Tool::Line:
    case Tool::Arrow: {
        g::AdjustableArrowCap cap(4, 5, true);
        if (m.tool == Tool::Arrow)
            pen.SetCustomEndCap(&cap);
        canvas.DrawLine(&pen, int(a.x), int(a.y), int(b.x), int(b.y));
        break;
    }
    case Tool::Pen: {
        std::vector<FloatPoint2D> anchors;
        for (auto p : m.points)
            anchors.push_back({f(p.x), f(p.y)});
        if (anchors.size() > 2)
            anchors = sampleCentripetalCatmullRom(anchors);
        std::vector<g::PointF> pts;
        for (auto p : anchors)
            pts.emplace_back(p.x, p.y);
        if (pts.size() > 1)
            canvas.DrawLines(&pen, pts.data(), int(pts.size()));
        else {
            g::SolidBrush brush{g::Color(ink)};
            canvas.FillEllipse(&brush, int(a.x) - 2, int(a.y) - 2, 5, 5);
        }
        break;
    }
    case Tool::Text:
    case Tool::Watermark:
    case Tool::Number: {
        bool badge = m.tool == Tool::Number;
        if (badge) {
            g::SolidBrush fill{g::Color(ink)};
            canvas.FillEllipse(&fill, x, y, w, h);
            ink = 0xffffffff;
        }
        if (m.tool == Tool::Watermark)
            ink = (ink & 0xffffff) | 0x80000000;
        auto text = badge ? std::to_wstring(sequence) : m.text;
        float size =
            badge ? 15.f
                  : std::clamp(std::min(f(h) * 0.75f, f(w) / float(std::max<size_t>(1, text.size()))), 6.f, 96.f);
        g::Font font(L"Segoe UI", size, g::FontStyleRegular, g::UnitPixel);
        g::SolidBrush brush{g::Color(ink)};
        g::StringFormat fmt;
        fmt.SetAlignment(g::StringAlignmentCenter);
        fmt.SetLineAlignment(g::StringAlignmentCenter);
        fmt.SetFormatFlags(g::StringFormatFlagsNoWrap);
        const g::RectF layout(f(x), f(y), f(w), f(h));
        if (!text.empty())
            canvas.DrawString(text.c_str(), -1, &font, layout, &fmt, &brush);
        if (caret) {
            g::RectF bounds(layout.X + layout.Width / 2, layout.Y + (layout.Height - size) / 2, 0, size);
            if (!text.empty()) {
                fmt.SetFormatFlags(g::StringFormatFlagsNoWrap | g::StringFormatFlagsMeasureTrailingSpaces);
                canvas.MeasureString(text.c_str(), -1, &font, layout, &fmt, &bounds);
            }
            const int cx = std::clamp<int>(int(std::round(bounds.GetRight())), x, x + w - 1);
            *caret = clip({cx, LONG(bounds.Y), cx + 1, LONG(bounds.GetBottom())}, dst.bounds());
        }
        break;
    }
    default:
        break;
    }
    if (canvas.GetLastStatus() != g::Ok)
        throw std::runtime_error("Markup failed");
}
} // namespace
bool Document::canCrop(RECT selection, RECT original) const {
    const auto region = local(selection, original);
    auto valid = [&](const Scene &scene) {
        for (const auto &mark : scene.marks) {
            if (mark->tool != Tool::Inpaint && mark->tool != Tool::TextReplace) continue;
            // Both repair tools require some source context, including after Undo.
            const auto covered = clip(mark->box(), region);
            if (EqualRect(&covered, &region)) return false;
        }
        return true;
    };
    return valid(current) && std::all_of(past.begin(), past.end(), valid) &&
           std::all_of(future.begin(), future.end(), valid);
}
void Document::rebase(int dx, int dy) {
    if (!dx && !dy) return;
    // Undo and redo share immutable marks. Translate each original just once.
    using Item = std::shared_ptr<const Mark>;
    std::unordered_map<Item, Item> translated;
    auto shift = [&](Scene &scene) {
        for (auto &item : scene.marks) {
            auto &copy = translated[item];
            if (!copy) {
                auto mark = std::make_shared<Mark>(*item);
                for (auto &p : mark->points) {
                    p.x += dx;
                    p.y += dy;
                }
                copy = std::move(mark);
            }
            item = copy;
        }
    };
    shift(current);
    for (auto &scene : past) shift(scene);
    for (auto &scene : future) shift(scene);
}
void Document::commit(Scene next) {
    past.push_back(std::move(current));
    if (past.size() > 50)
        past.pop_front();
    current = std::move(next);
    future.clear();
}
bool Document::apply(Mark mark) {
    if (mark.points.empty() || mark.tool > Tool::Eraser)
        return false;
    Scene next = current;
    if (mark.tool == Tool::Eraser) {
        if (!erase(next.marks, mark))
            return false;
    } else
        next.marks.push_back(std::make_shared<Mark>(std::move(mark)));
    commit(std::move(next));
    return true;
}
bool Document::beauty(BeautyShellOptions options) {
    // Pin selected pixels before committing. Undo/redo survives library deletion.
    if (options.enabled && options.picture && !options.pixels)
        options.pixels = loadBeautyPicture(*options.picture);
    if (options == current.shell || (!options.enabled && !current.shell.enabled))
        return false;
    auto next = current;
    next.shell = std::move(options);
    commit(std::move(next));
    return true;
}
bool Document::undo() {
    if (past.empty())
        return false;
    future.push_back(std::move(current));
    current = std::move(past.back());
    past.pop_back();
    return true;
}
bool Document::redo() {
    if (future.empty())
        return false;
    past.push_back(std::move(current));
    current = std::move(future.back());
    future.pop_back();
    return true;
}
Image render(const Image &source, const Scene &scene, Refiner *refiner, RECT *caret) {
    Image result = source;
    if (caret) *caret = {};
    int sequence = 0;
    for (auto &mark : scene.marks) {
        if (mark->tool == Tool::Number)
            ++sequence;
        draw(result, *mark, sequence, refiner, &mark == &scene.marks.back() ? caret : nullptr);
    }
    if (scene.shell.enabled)
        return applyBeautyShell(result, scene.shell, caret);
    return result;
}
} // namespace coop::capture_snip
