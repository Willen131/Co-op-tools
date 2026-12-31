// Purpose: Port StudioTimeline camera dynamics and waveform profile
// Entry: Camera::advance, waveform, project, parseSrt
// Layer: L4 capture_studio
// Thread: Single editor or worker
// Ownership: Per-session vectors
// License: GPL-3.0
#include "timeline.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>

namespace coop::capture_studio {
double Spring::step(double target, double omega, double dt) {
    if (dt <= 1e-6) return position;
    dt = std::min(.25, dt);
    omega = std::max(.5, omega);
    const double wd = omega * dt, decay = std::exp(-wd), delta = position - target;
    position = target + (delta * (1 + wd) + velocity * dt) * decay;
    velocity = (velocity - (delta * omega + velocity) * wd) * decay;
    return position;
}

Pose Camera::advance(int frame, std::span<const Click> clicks, bool tilt,double factor,
                     int frequency,const Click* pointer) {
    while (next < clicks.size() && clicks[next].frame <= frame + frequency*7/30) ++next;
    const bool active = next && frame < clicks[next - 1].frame + frequency*54/30;
    double cx=.5,cy=.5;
    if (active) {
        auto focus=clicks[next-1];
        cx=focus.x;
        cy=focus.y;
        size_t count=1;
        for (size_t i=next-1;i>0;--i) {
            auto previous=clicks[i-1];
            if (focus.frame-previous.frame>frequency/2 ||
                std::hypot(previous.x-focus.x,previous.y-focus.y)>.16) break;
            ++count;
            cx+=(previous.x-cx)/double(count);
            cy+=(previous.y-cy)/double(count);
        }
        if (pointer) {
            double follow=std::clamp(3.*(frame-focus.frame)/frequency,0.,1.);
            cx=std::lerp(cx,pointer->x,follow);
            cy=std::lerp(cy,pointer->y,follow);
        }
    }
    const double dx = std::clamp((cx - .5) / .45, -1., 1.);
    const double dy = std::clamp((cy - .5) / .45, -1., 1.);
    const bool center = std::abs(dx) < .14 && std::abs(dy) < .14;
    const double dt = frame ? 1. / frequency : 0.;
    const double omega = 2.6 + .75 * 4.8;
    return {zoom.step(active ? factor : 1., active ? omega : omega * .78, dt),
            x.step(cx, 9, dt), y.step(cy, 9, dt),
            yaw.step(active && tilt ? (center ? 3.4 : -6 * dx) : 0., 6, dt),
            pitch.step(active && tilt ? (center ? -1.6 : 4 * dy) : 0., 6, dt)};
}

void Edit::trim(int left, int right, int total) {
    if (total <= 0) throw std::invalid_argument("empty recording");
    if (clips.empty()) clips.push_back({0, total});
    const int len = length();
    if (len <= 0) throw std::invalid_argument("empty timeline");
    first = std::clamp(left, 0, len - 1);
    end = std::clamp(right, first + 1, len);
}

int Edit::length() const {
    int result = 0;
    for (const auto& c : clips) result += c.size();
    return result;
}

int Edit::source(int frame) const {
    if (clips.empty()) return 0;
    int lastActiveEnd = clips.back().end;
    if (frame < 0) frame = 0;
    for (const auto& c : clips) {
        if (c.deleted) continue;
        lastActiveEnd = c.end;
        const int sz = c.size();
        if (frame < sz) {
            const int offset = int((int64_t(frame) * c.num()) / c.den());
            return std::min(c.end - 1, c.begin + offset);
        }
        frame -= sz;
    }
    return lastActiveEnd;
}
int Edit::output(int index) const {
    int frame = 0;
    for (const auto& c : clips) {
        if (c.deleted) {
            if (index < c.end) return frame;
            continue;
        }
        if (index < c.end) {
            const int delta = std::max(0, index - c.begin);
            const int64_t n = c.num(), d = c.den();
            return frame + int((int64_t(delta) * d + (n > d ? d - 1 : 0)) / n);
        }
        frame += c.size();
    }
    return frame;
}
int Edit::selected(int index) const {
    for (int i = 0; i < int(clips.size()); ++i)
        if (!clips[size_t(i)].deleted && index >= clips[size_t(i)].begin && index < clips[size_t(i)].end) return i;
    return -1;
}
int Edit::segmentAtSource(int index) const {
    for (int i = 0; i < int(clips.size()); ++i)
        if (index >= clips[size_t(i)].begin && index < clips[size_t(i)].end) return i;
    return -1;
}
int Edit::clipIndexAtOutput(int frame) const {
    if (frame < 0) return -1;
    int offset = 0;
    for (int i = 0; i < int(clips.size()); ++i) {
        if (clips[size_t(i)].deleted) continue;
        const int sz = clips[size_t(i)].size();
        if (frame < offset + sz) return i;
        offset += sz;
    }
    return -1;
}
Segment* Edit::segmentAt(int outputFrame) noexcept {
    const int i = clipIndexAtOutput(outputFrame);
    return i >= 0 ? &clips[size_t(i)] : nullptr;
}
const Segment* Edit::segmentAt(int outputFrame) const noexcept {
    const int i = clipIndexAtOutput(outputFrame);
    return i >= 0 ? &clips[size_t(i)] : nullptr;
}
int Edit::activeCount() const noexcept {
    int count = 0;
    for (const auto& c : clips) if (!c.deleted && c.size() > 0) ++count;
    return count;
}
bool Edit::hasDeleted() const noexcept {
    for (const auto& c : clips) if (c.deleted) return true;
    return false;
}
bool Edit::split(int frame) {
    if (frame <= first || frame >= end) return false;
    const int i = clipIndexAtOutput(frame);
    if (i < 0) return false;
    const int index = source(frame);
    if (index <= clips[size_t(i)].begin || index >= clips[size_t(i)].end) return false;
    auto right = clips[size_t(i)];
    right.begin = index;
    clips.insert(clips.begin() + i + 1, right);
    clips[size_t(i)].end = index;
    return true;
}
bool Edit::remove(int frame) {
    const int i = clipIndexAtOutput(frame);
    if (i < 0 || activeCount() < 2) return false;
    int start = 0;
    for (int k = 0; k < i; ++k) start += clips[size_t(k)].size();
    const int sz = clips[size_t(i)].size();
    auto shift = [&](int f) { return f - std::clamp(f - start, 0, sz); };
    if (shift(first) == shift(end)) return false;
    first = shift(first);
    end = shift(end);
    clips.erase(clips.begin() + i);
    return true;
}

bool Edit::softDelete(int frame) {
    const int i = clipIndexAtOutput(frame);
    if (i < 0 || activeCount() < 2) return false;
    int start = 0;
    for (int k = 0; k < i; ++k) start += clips[size_t(k)].size();
    const int sz = clips[size_t(i)].size();
    auto shift = [&](int f) { return f - std::clamp(f - start, 0, sz); };
    if (shift(first) == shift(end)) return false;
    first = shift(first);
    end = shift(end);
    clips[size_t(i)].deleted = true;
    return true;
}
bool Edit::rippleDelete(int clipIndex, int* outSpliceFrame) {
    if (clipIndex < 0 || clipIndex >= int(clips.size()) || clips[size_t(clipIndex)].deleted || activeCount() < 2)
        return false;
    int start = 0;
    for (int k = 0; k < clipIndex; ++k) start += clips[size_t(k)].size();
    const int sz = clips[size_t(clipIndex)].size();
    if (sz <= 0) return false;
    auto shift = [&](int f) { return f - std::clamp(f - start, 0, sz); };
    if (shift(first) >= shift(end)) return false;
    first = shift(first);
    end = shift(end);
    clips.erase(clips.begin() + clipIndex);
    if (outSpliceFrame) *outSpliceFrame = std::clamp(start, first, std::max(first, end - 1));
    return true;
}
bool Edit::rippleDeleteAt(int outputFrame, int* outSpliceFrame) {
    const int idx = clipIndexAtOutput(outputFrame);
    return idx >= 0 && rippleDelete(idx, outSpliceFrame);
}
bool Edit::trimHeadTo(int outputFrame, int* outNewPlayhead) {
    const int idx = clipIndexAtOutput(outputFrame);
    if (idx < 0) return false;
    int segStart = 0;
    for (int k = 0; k < idx; ++k) segStart += clips[size_t(k)].size();
    const int oldSz = clips[size_t(idx)].size();
    if (outputFrame <= segStart || outputFrame >= segStart + oldSz) return false;
    int newBegin = source(outputFrame);
    if (newBegin <= clips[size_t(idx)].begin) newBegin = clips[size_t(idx)].begin + 1;
    if (newBegin >= clips[size_t(idx)].end) return false;
    Segment cand = clips[size_t(idx)];
    cand.begin = newBegin;
    const int newSz = cand.size();
    const int removed = oldSz - newSz;
    if (newSz <= 0 || removed <= 0) return false;
    auto shift = [&](int f) { return f - std::clamp(f - segStart, 0, removed); };
    if (shift(first) >= shift(end)) return false;
    clips[size_t(idx)].begin = newBegin;
    first = shift(first);
    end = shift(end);
    if (outNewPlayhead) *outNewPlayhead = std::clamp(segStart, first, std::max(first, end - 1));
    return true;
}
bool Edit::trimTailTo(int outputFrame, int* outNewPlayhead) {
    const int idx = clipIndexAtOutput(outputFrame);
    if (idx < 0) return false;
    int segStart = 0;
    for (int k = 0; k < idx; ++k) segStart += clips[size_t(k)].size();
    const int oldSz = clips[size_t(idx)].size();
    const int segEnd = segStart + oldSz;
    if (outputFrame <= segStart || outputFrame >= segEnd) return false;
    int newEnd = source(outputFrame);
    if (newEnd <= clips[size_t(idx)].begin) newEnd = clips[size_t(idx)].begin + 1;
    if (newEnd >= clips[size_t(idx)].end) newEnd = clips[size_t(idx)].end - 1;
    if (newEnd <= clips[size_t(idx)].begin) return false;
    Segment cand = clips[size_t(idx)];
    cand.end = newEnd;
    const int newSz = cand.size();
    const int removed = oldSz - newSz;
    if (newSz <= 0 || removed <= 0) return false;
    const int cutStart = segStart + newSz;
    auto shift = [&](int f) { return f - std::clamp(f - cutStart, 0, removed); };
    if (shift(first) >= shift(end)) return false;
    clips[size_t(idx)].end = newEnd;
    first = shift(first);
    end = shift(end);
    if (outNewPlayhead) *outNewPlayhead = std::clamp(cutStart - 1, first, std::max(first, end - 1));
    return true;
}
bool Edit::restoreSegment(int clipIndex) {
    if (clipIndex < 0 || clipIndex >= int(clips.size()) || !clips[size_t(clipIndex)].deleted)
        return false;
    int insertPos = 0;
    for (int k = 0; k < clipIndex; ++k) insertPos += clips[size_t(k)].size();
    clips[size_t(clipIndex)].deleted = false;
    const int added = clips[size_t(clipIndex)].size();
    if (added <= 0) return true;
    if (insertPos < first) {
        first += added;
        end += added;
    } else if (insertPos <= end) {
        end += added;
    }
    const int len = length();
    if (len > 0) {
        first = std::clamp(first, 0, len - 1);
        end = std::clamp(end, first + 1, len);
    }
    return true;
}
bool Edit::restoreNear(int frame) {
    int best = -1, bestDist = INT_MAX, pos = 0;
    for (int i = 0; i < int(clips.size()); ++i) {
        if (clips[size_t(i)].deleted) {
            const int dist = std::abs(pos - frame);
            if (dist < bestDist) { bestDist = dist; best = i; }
        } else {
            pos += clips[size_t(i)].size();
        }
    }
    return best >= 0 && restoreSegment(best);
}
bool Edit::isClickEnabled(size_t clickIndex) const noexcept {
    return clickIndex >= disabledClicks.size() || disabledClicks[clickIndex] == 0;
}
void Edit::toggleClick(size_t clickIndex) {
    if (clickIndex >= disabledClicks.size()) disabledClicks.resize(clickIndex + 1, 0);
    disabledClicks[clickIndex] = disabledClicks[clickIndex] ? 0 : 1;
}
std::pair<int, int> Edit::outputDimensions(int srcW, int srcH) const noexcept {
    static constexpr int limit = 16382;
    auto even = [](int64_t v) { return (int(std::clamp<int64_t>(v, 16, limit)) + 1) & ~1; };
    const int w = std::clamp(srcW, 16, limit), h = std::clamp(srcH, 16, limit);
    constexpr std::pair<int, int> ratios[] = {{0,0}, {16,9}, {9,16}, {1,1}, {4,3}, {3,4}, {21,9}};
    int64_t num = 0, den = 0;
    if (aspectMode == 7 && customAspectW > 0 && customAspectH > 0) {
        if (customAspectW >= 240 && customAspectH >= 240)
            return {even(std::clamp(customAspectW, 64, 4096)), even(std::clamp(customAspectH, 64, 4096))};
        num = customAspectW;
        den = customAspectH;
    } else if (aspectMode >= 1 && aspectMode <= 6) {
        num = ratios[aspectMode].first;
        den = ratios[aspectMode].second;
    } else return {even(w), even(h)};

    // Enclose the source before rounding. At the codec limit fit the same ratio inside the limit.
    auto ceilDiv = [](int64_t n, int64_t d) { return (n + d - 1) / d; };
    if (w * den < h * num) {
        const auto width = ceilDiv(h * num, den);
        if (width > limit) return {limit, even(ceilDiv(limit * den, num))};
        return {even(width), even(h)};
    }
    const auto height = ceilDiv(w * den, num);
    if (height > limit) return {even(ceilDiv(limit * num, den)), limit};
    return {even(w), even(height)};
}

static std::string stamp(int64_t ms) {
    char buf[40]{};
    sprintf_s(buf,"%02lld:%02lld:%02lld,%03lld",ms/3600000,ms/60000%60,ms/1000%60,ms%1000);
    return buf;
}
std::string Edit::subtitles() const {
    std::string result;
    int number=0, offset=0;
    for (const auto& c : clips) {
        if (c.deleted) continue;
        const int64_t n = c.num(), d = c.den();
        auto map=[&](int64_t ms) {
            const auto pos=(offset-first)*1000LL+(ms*frameRate-c.begin*1000LL)*d/n;
            return std::clamp((pos+frameRate/2)/frameRate,0LL,(end-first)*1000LL/frameRate);
        };
        for (const auto& cue:cues) {
            if (cue.start*frameRate>=c.end*1000LL) break;
            if (cue.end*frameRate<=c.begin*1000LL) continue;
            auto start=map(std::max(cue.start,(c.begin*1000LL+frameRate/2)/frameRate));
            auto stop=map(std::min(cue.end,(c.end*1000LL+frameRate/2)/frameRate));
            if (stop<=start) continue;
            std::string utf8(cue.text.size()*4,0);
            int bytes=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,cue.text.data(),int(cue.text.size()),
                                          utf8.data(),int(utf8.size()),nullptr,nullptr);
            if (!bytes) throw std::invalid_argument("invalid caption");
            utf8.resize(bytes);
            result+=std::to_string(++number)+"\r\n"+stamp(start)+" --> "+stamp(stop)+"\r\n"+utf8+"\r\n\r\n";
        }
        offset+=c.size();
    }
    return result;
}

static int64_t timestamp(std::wstring_view s) {
    if (s.size() != 12 || s[2] != ':' || s[5] != ':' || (s[8] != ',' && s[8] != '.'))
        throw std::invalid_argument("SRT timestamp");
    auto digits = [&](size_t start, size_t count) {
        int value = 0;
        for (auto ch : s.substr(start, count)) {
            if (ch < '0' || ch > '9') throw std::invalid_argument("SRT digits");
            value = value * 10 + ch - '0';
        }
        return value;
    };
    const int m = digits(3,2), sec = digits(6,2);
    if (m > 59 || sec > 59) throw std::invalid_argument("SRT time");
    return ((digits(0,2)*60 + m)*60 + sec)*1000 + digits(9,3);
}

std::vector<Cue> parseSrt(std::string bytes) {
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.erase(0,3);
    if (bytes.empty() || bytes.size() > 4*1024*1024 || bytes.find('\0') != bytes.npos)
        throw std::invalid_argument("SRT size");
    std::wstring decoded(bytes.size(), 0);
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), int(bytes.size()),
                                decoded.data(), int(decoded.size()));
    if (!n) throw std::invalid_argument("SRT UTF-8");
    decoded.resize(n);
    std::erase(decoded, L'\r');
    std::wistringstream in(decoded);
    std::vector<Cue> result;
    std::wstring line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        if (line.find_first_not_of(L"0123456789") == line.npos) std::getline(in, line);
        if (line.size() < 29 || line.substr(12,5) != L" --> ") throw std::invalid_argument("SRT arrow");
        Cue cue{timestamp(line.substr(0,12)), timestamp(line.substr(17,12)), {}};
        while (std::getline(in,line) && !line.empty()) {
            if (!cue.text.empty()) cue.text += L'\n';
            cue.text += line;
        }
        if (cue.text.empty() || cue.text.size() > 4096 || cue.end <= cue.start)
            throw std::invalid_argument("SRT cue");
        result.push_back(std::move(cue));
    }
    if (result.empty()) throw std::invalid_argument("SRT empty");
    std::stable_sort(result.begin(), result.end(), [](auto& a, auto& b){ return a.start < b.start; });
    return result;
}

std::wstring Edit::caption(int frame) const {
    if (!subtitlesEnabled || cues.empty()) return {};
    const auto ms = frame * 1000LL / frameRate;
    if (ms < cues.front().start) return {};
    std::wstring text;
    for (const auto& cue : cues) {
        if (cue.start > ms) break;
        if (ms < cue.end) {
            if (!text.empty()) text += L'\n';
            text += cue.text;
        }
    }
    return text;
}

std::vector<float> waveform(std::span<const float> peaks, size_t columns) {
    std::vector<float> output(columns), active;
    for (float v : peaks) if (v >= .014f) active.push_back(v);
    if (active.empty()) return output;
    std::sort(active.begin(),active.end());
    const float low = active[(active.size()-1)*12/100], high = active[(active.size()-1)*98/100];
    float floor = std::min(std::max(.008f,low*.55f), high*.24f);
    float reference = std::max(.20f,high), gamma = 1.06f;
    if (high < .115f && high-low < .022f) {
        floor = low*.88f;
        reference = std::max(.38f, high*5);
        gamma = 1.15f;
    } else if (low > .13f && low/high > .40f) {
        floor = low*.80f;
        reference = std::max(floor+.10f,high);
        gamma = 1.35f;
    }
    for (size_t i=0; i<columns; ++i) {
        auto range = peaks.subspan(i*peaks.size()/columns,
            ((i+1)*peaks.size()+columns-1)/columns-i*peaks.size()/columns);
        float peak = *std::max_element(range.begin(),range.end());
        if (peak > floor+.004f)
            output[i] = std::pow(std::clamp((peak-floor)/(reference-floor),0.f,1.f),gamma);
    }
    return output;
}

// Invert the perspective projection of a yawed, pitched plane for each pixel.
// The crop is clamped before projection so clicks near a corner remain visible.
void project(const Pixels& src, Pixels& dst, int w, int h, Pose p, bool canvas, int theme,
             std::span<const Click> rings, int frame, int frequency,
             int dstW, int dstH, double insetScale, double canvasScale,
             const CanvasImage& customBg, float bgBlur) {
    if (w <= 0 || h <= 0 || src.size() < size_t(w) * h) return;
    const int outW = dstW > 0 ? dstW : w;
    const int outH = dstH > 0 ? dstH : h;
    if (outW > 16382 || outH > 16382) return;
    dst.resize(size_t(outW) * outH);
    const auto background = canvas && customBg ? canvasBackground(customBg, outW, outH, bgBlur) : nullptr;
    const double a = p.yaw * .01745329252, b = p.pitch * .01745329252;
    const double sa = sin(a), ca = cos(a), sb = sin(b), cb = cos(b);
    const double invCa = 1. / ca, invCb = 1. / cb, saSb = sa * sb, caSb = ca * sb;
    const double srcAspect = double(h) / w, invSrcAspect = 1. / srcAspect;
    const double inset = std::clamp(insetScale, 0.25, 1.75);
    const double cScale = std::clamp(canvasScale, 0.70, 1.10);
    const double half = .5 / p.zoom;
    const double scale = canvas ? std::clamp((1.0 - 0.12 * inset) * cScale, 0.35, 1.0) : 1.0;
    const double cx = std::clamp(p.x, half, 1. - half), cy = std::clamp(p.y, half, 1. - half);
    const double fitScale = std::min(double(outW) / w, double(outH) / h);
    const double cardW = w * fitScale, cardH = h * fitScale;
    const double halfCardW = .5 * cardW, halfCardH = .5 * cardH;
    const double invCardWScale = 1. / (cardW * scale), invCardHScale = srcAspect / (cardH * scale);
    const double halfOutW = .5 * outW, halfOutH = .5 * outH;
    const double invOutW = 1. / outW, invOutH = 1. / outH;
    const double unit = std::max(0.5, std::min(w, h) / 720.) * fitScale;
    const double radius = canvas ? 18. * inset * unit : 0.;
    constexpr uint32_t tones[][2]={{0xf6e7df,0xcfaa96},{0x211e36,0xad6088},{0x9bded8,0x245877},
        {0xfad3a1,0xe97166},{0xc5d8ff,0x544497},{0x153b38,0x71ae79},{0xf5f1df,0xb6c6ab},{0x374052,0x101318}};
    const auto& pair = tones[unsigned(theme) % 8];
    auto distance = [&](double x, double y) {
        const double qx = std::abs(x) - halfCardW + radius, qy = std::abs(y) - halfCardH + radius;
        return (qx > 0 && qy > 0 ? std::sqrt(qx * qx + qy * qy) : std::max(qx, qy)) - radius;
    };
    auto blend = [](uint32_t base, uint32_t layer, double opacity) {
        const unsigned alpha = unsigned(256 * std::clamp(opacity, 0., 1.));
        uint32_t result = 0xff000000;
        for (int shift : {0, 8, 16})
            result |= ((((base >> shift) & 255) * (256 - alpha) + ((layer >> shift) & 255) * alpha) >> 8) << shift;
        return result;
    };
    auto mix = [](uint32_t l, uint32_t r, unsigned f) {
        constexpr unsigned mask = 0xff00ff;
        return (((l & mask) * (256 - f) + (r & mask) * f) >> 8 & mask) |
            ((((l >> 8) & 255) * (256 - f) + ((r >> 8) & 255) * f) & 0xff00);
    };
    for (int y = 0; y < outH; ++y) {
        const double v = ((y + .5) - halfOutH) * invCardHScale;
        const double j = v * invCb;
        const double saSbJ = saSb * j, caSbJ = caSb * j;
        const double yFrac = y * invOutH;
        uint32_t* dstRow = dst.data() + size_t(y) * outW;
        const auto* bgRow = background ? background->data() + size_t(y) * outW : nullptr;
        for (int x = 0; x < outW; ++x) {
            const double u = ((x + .5) - halfOutW) * invCardWScale;
            const double i = (u - saSbJ) * invCa;
            const double depth = 1. / (1. + (sa * i - caSbJ) * .65);
            const double dx = i * depth, dy = j * depth * invSrcAspect;
            uint32_t color;
            const double edge = distance(dx * cardW, dy * cardH);
            if (edge > 0) {
                if (!canvas) {
                    dstRow[x] = 0xff0c0c0fu;
                    continue;
                }
                if (bgRow) color = bgRow[x];
                else {
                    const unsigned k = unsigned(128. * (x * invOutW + yFrac));
                    color = 0xff000000u;
                    for (int shift : {0, 8, 16})
                        color |= ((((pair[0] >> shift) & 255) * (256 - k) + ((pair[1] >> shift) & 255) * k) >> 8) << shift;
                }
                auto shadow = [&](double offset, double blur) {
                    const double d = std::max(0., distance(dx * cardW, dy * cardH - offset * unit)) / (blur * unit);
                    return 1. / (1. + d * d);
                };
                color = blend(color, 0x0a0c18, .18 * shadow(9, 17) + .17 * shadow(4, 8) + .14 * shadow(1, 2));
                color = blend(color, 0xffffff, .35 * std::clamp(1. - edge, 0., 1.));
            } else {
                const double sx = std::clamp((cx + dx / p.zoom) * w - .5, 0., double(w - 1));
                const double sy = std::clamp((cy + dy / p.zoom) * h - .5, 0., double(h - 1));
                const int ix = int(sx), iy = int(sy), nx = std::min(w - 1, ix + 1), ny = std::min(h - 1, iy + 1);
                const unsigned fx = unsigned((sx - ix) * 256), fy = unsigned((sy - iy) * 256);
                const uint32_t r0 = mix(src[size_t(iy) * w + ix], src[size_t(iy) * w + nx], fx);
                const uint32_t r1 = mix(src[size_t(ny) * w + ix], src[size_t(ny) * w + nx], fx);
                color = 0xff000000u | mix(r0, r1, fy);
                for (auto click : rings) {
                    const double t = 2. * (frame - click.frame) / frequency;
                    const double rx = (sx + .5 - click.x * w) * p.zoom * fitScale;
                    const double ry = (sy + .5 - click.y * h) * p.zoom * fitScale;
                    const double size = (8. + 38. * t * (2. - t)) * unit;
                    if (std::abs(rx) > size + 4 * unit || std::abs(ry) > size + 4 * unit) continue;
                    const double delta = (std::sqrt(rx * rx + ry * ry) - size) / unit;
                    const double halo = std::clamp(2.5 - std::abs(delta), 0., 1.);
                    color = blend(color, 0xffca4b, (1. - t) * (.8 * halo + (delta < 0 ? .17 : 0.)));
                }
                if (canvas && edge > -1.5) color = blend(color, 0xffffff, .45 * (1. + edge / 1.5));
            }
            dstRow[x] = color;
        }
    }
}
}
