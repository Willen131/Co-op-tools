// Purpose: Implements GIF (WIC anim), WebP (libwebp), APNG and SVG/SVGZ decoders.
// Entry: decoder_anim.h functions.
// Layer: L5 ui_host
// Thread: safe on worker threads; D2D SVG uses isolated per-call target.
// Ownership: 100% RAII (ComPtr, WebPData/Demuxer guards, UniqueHandle).
// License: GPL-3.0

#include "decoder_anim.h"
#include "decoder_common.h"
#include "decoder_wic.h"
#include "viewer_constants.h"
#include "viewer_folder.h"

#include <coop/foundation.h>
#include <d2d1_3.h>
#include <d2d1svg.h>
#include <d3d11.h>
#include <objbase.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

#if defined(COOP_PV_HAS_WEBP)
#include <webp/decode.h>
#include <webp/demux.h>
#endif

namespace coop::viewer {
namespace {

using Microsoft::WRL::ComPtr;

bool query_u16(IWICMetadataQueryReader* r, const wchar_t* name, uint16_t& out) noexcept {
    if (!r) return false;
    PROPVARIANT pv{};
    PropVariantInit(&pv);
    const bool ok = SUCCEEDED(r->GetMetadataByName(name, &pv)) && (pv.vt == VT_UI2 || pv.vt == VT_UI1 || pv.vt == VT_UI4);
    if (ok) out = (pv.vt == VT_UI1) ? pv.bVal : ((pv.vt == VT_UI2) ? pv.uiVal : static_cast<uint16_t>(pv.ulVal));
    PropVariantClear(&pv);
    return ok;
}

void composite_bgra_rect(
    std::vector<uint8_t>& canvas, uint32_t cw, uint32_t ch,
    const std::vector<uint8_t>& src, uint32_t left, uint32_t top, uint32_t fw, uint32_t fh) noexcept {
    for (uint32_t fy = 0; fy < fh; ++fy) {
        const uint64_t cy = uint64_t(top) + fy;
        if (cy >= ch) break;
        for (uint32_t fx = 0; fx < fw; ++fx) {
            const uint64_t cx = uint64_t(left) + fx;
            if (cx >= cw) break;
            const size_t si = (size_t(fy) * fw + fx) * 4u;
            const size_t di = (static_cast<size_t>(cy) * cw + static_cast<size_t>(cx)) * 4u;
            if (si + 3u >= src.size() || di + 3u >= canvas.size()) continue;
            const uint32_t sa = src[si + 3];
            if (sa == 0u) continue;
            if (sa == 255u) {
                std::memcpy(canvas.data() + di, src.data() + si, 4u);
            } else {
                const uint32_t inv = 255u - sa;
                for (size_t c = 0; c < 4u; ++c) {
                    canvas[di + c] = static_cast<uint8_t>((std::min)(255u, src[si + c] + ((uint32_t(canvas[di + c]) * inv + 127u) / 255u)));
                }
            }
        }
    }
}

void clear_bgra_rect(std::vector<uint8_t>& canvas, uint32_t cw, uint32_t ch,
                     uint32_t left, uint32_t top, uint32_t fw, uint32_t fh) noexcept {
    for (uint32_t fy = 0; fy < fh; ++fy) {
        const uint64_t cy = uint64_t(top) + fy;
        if (cy >= ch) break;
        const uint64_t sx = (std::min<uint64_t>)(left, cw);
        const uint64_t ex = (std::min<uint64_t>)(uint64_t(left) + fw, cw);
        if (ex > sx) {
            const size_t off = (static_cast<size_t>(cy) * cw + static_cast<size_t>(sx)) * 4u;
            const size_t bytes = static_cast<size_t>(ex - sx) * 4u;
            if (off <= canvas.size() && bytes <= canvas.size() - off) {
                std::memset(canvas.data() + off, 0, bytes);
            }
        }
    }
}

} // namespace

bool is_animated_png_file(std::wstring_view path) noexcept {
    std::vector<uint8_t> head;
    if (!read_file_prefix(path, 65536u, head) || head.size() < 24u) return false;
    static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (std::memcmp(head.data(), kSig, 8) != 0) return false;
    size_t pos = 8u;
    for (int i = 0; i < 32 && pos + 8u <= head.size(); ++i) {
        const uint32_t len = read_be32(head.data() + pos);
        const uint8_t* type = head.data() + pos + 4u;
        if (std::memcmp(type, "acTL", 4) == 0) return true;
        if (std::memcmp(type, "IDAT", 4) == 0 || std::memcmp(type, "IEND", 4) == 0) return false;
        const size_t step = 12u + size_t(len);
        if (step > head.size() - pos) break;
        pos += step;
    }
    return false;
}

DecodedImage decode_gif_file(std::wstring_view path, uint64_t fileSize) noexcept {
    IWICImagingFactory* factory = thread_wic_factory();
    if (!factory) {
        return make_error_image(path, DecodeErrorCode::MissingCodec, L"WIC 不可用", "GIF");
    }
    std::wstring target;
    if (!resolve_safe_disk_path(path, target)) {
        return make_error_image(path, DecodeErrorCode::OpenFailed, L"GIF 路径无效", "GIF");
    }
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(target.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) || !decoder) {
        return make_error_image(path, DecodeErrorCode::InvalidHeader, L"GIF 文件损坏或无法解码", "GIF");
    }
    UINT frameCount = 0;
    if (FAILED(decoder->GetFrameCount(&frameCount)) || frameCount == 0) {
        return make_error_image(path, DecodeErrorCode::NoValidFrames, L"GIF 无有效帧", "GIF");
    }
    uint16_t cw16 = 0, ch16 = 0;
    ComPtr<IWICMetadataQueryReader> glob;
    if (SUCCEEDED(decoder->GetMetadataQueryReader(&glob)) && glob) {
        (void)query_u16(glob.Get(), L"/logscrdesc/Width", cw16);
        (void)query_u16(glob.Get(), L"/logscrdesc/Height", ch16);
    }
    ComPtr<IWICBitmapFrameDecode> firstFrame;
    if (FAILED(decoder->GetFrame(0, &firstFrame)) || !firstFrame) {
        return make_error_image(path, DecodeErrorCode::NoValidFrames, L"GIF 首帧读取失败", "GIF");
    }
    UINT fw0 = 0, fh0 = 0;
    (void)firstFrame->GetSize(&fw0, &fh0);
    const uint32_t canvasW = cw16 ? cw16 : fw0;
    const uint32_t canvasH = ch16 ? ch16 : fh0;
    size_t totalPx = 0;
    if (auto ec = validate_image_dimensions(canvasW, canvasH, &totalPx); ec != DecodeErrorCode::None) {
        return make_error_image(path, ec, L"GIF 尺寸越界", "GIF");
    }
    std::vector<uint8_t> canvas;
    if (!try_alloc_buffer(canvas, totalPx * 4u, 0)) return make_error_image(path, DecodeErrorCode::OutOfMemory, L"GIF 内存不足", "GIF");
    DecodedImage img;
    img.path = std::wstring(path); img.fileSizeBytes = fileSize;
    img.width = canvasW; img.height = canvasH;
    const size_t frameBytes = totalPx * 4u;
    size_t totalBytes = 0;
    const size_t budgetFrames = (frameCount > 1u && frameBytes > kMaxAnimTotalBytes)
        ? 1u
        : (std::max<size_t>)(1u, kMaxAnimTotalBytes / frameBytes);
    const UINT limit = (std::min<UINT>)(frameCount, static_cast<UINT>((std::min)(kMaxAnimFrames, budgetFrames)));
    for (UINT i = 0; i < limit; ++i) {
        if (!img.frames.empty() && frameBytes > kMaxAnimTotalBytes - totalBytes) break;
        ComPtr<IWICBitmapFrameDecode> fr;
        if (FAILED(decoder->GetFrame(i, &fr)) || !fr) break;
        UINT fw = 0, fh = 0;
        if (FAILED(fr->GetSize(&fw, &fh)) || validate_image_dimensions(fw, fh) != DecodeErrorCode::None) break;
        uint16_t left = 0, top = 0, delayCs = 10, disposal = 0;
        ComPtr<IWICMetadataQueryReader> mr;
        if (SUCCEEDED(fr->GetMetadataQueryReader(&mr)) && mr) {
            (void)query_u16(mr.Get(), L"/imgdesc/Left", left);
            (void)query_u16(mr.Get(), L"/imgdesc/Top", top);
            (void)query_u16(mr.Get(), L"/grctlext/Delay", delayCs);
            (void)query_u16(mr.Get(), L"/grctlext/Disposal", disposal);
        }
        std::vector<uint8_t> prev;
        if (disposal == 3u) {
            if (!try_alloc_buffer(prev, canvas.size(), 0)) break;
            std::memcpy(prev.data(), canvas.data(), canvas.size());
        }
        ComPtr<IWICFormatConverter> conv;
        if (FAILED(factory->CreateFormatConverter(&conv)) || !conv ||
            FAILED(conv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA,
                                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) break;
        std::vector<uint8_t> framePx;
        if (!try_alloc_buffer(framePx, size_t(fw) * fh * 4u, 0)) break;
        if (FAILED(conv->CopyPixels(nullptr, fw * 4u, static_cast<UINT>(framePx.size()), framePx.data()))) break;
        composite_bgra_rect(canvas, canvasW, canvasH, framePx, left, top, fw, fh);
        const uint32_t rawMs = uint32_t(delayCs) * 10u;
        const uint32_t delayMs = rawMs < kMinFrameDelayMs ? kDefaultFrameDelayMs : rawMs;
        std::vector<uint8_t> snap;
        if (!try_alloc_buffer(snap, canvas.size(), 0)) break;
        std::memcpy(snap.data(), canvas.data(), canvas.size());
        for (size_t a = 3; a < snap.size(); a += 4u) { if (snap[a] < 255u) { img.hasAlpha = true; break; } }
        try {
            img.frames.push_back(ImageFrame{canvasW, canvasH, delayMs, std::move(snap)});
        } catch (...) { break; }
        totalBytes += frameBytes;
        img.totalDurationMs += delayMs;
        if (disposal == 2u) clear_bgra_rect(canvas, canvasW, canvasH, left, top, fw, fh);
        else if (disposal == 3u && !prev.empty()) canvas.swap(prev);
    }
    if (img.frames.empty()) return make_error_image(path, DecodeErrorCode::NoValidFrames, L"GIF 解码无有效帧", "GIF");
    img.isAnimated = img.frames.size() > 1u;
    img.formatLabel = img.isAnimated ? "GIF (Anim)" : "GIF";
    img.decoderUsed = "wic-gif-anim";
    img.exif.push_back({L"格式", utf8_to_wide(img.formatLabel)});
    img.exif.push_back({L"尺寸", std::to_wstring(canvasW) + L" × " + std::to_wstring(canvasH)});
    if (img.isAnimated) img.exif.push_back({L"帧数", std::to_wstring(img.frames.size())});
    return img;
}

DecodedImage decode_webp_file(std::wstring_view path, uint64_t fileSize) noexcept {
#if defined(COOP_PV_HAS_WEBP)
    std::vector<uint8_t> bytes;
    DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_file_zero_lock(path, kMaxAnimTotalBytes, 0, bytes, &fileSize, nullptr, &err)) {
        return make_error_image(path, err, L"读取 WebP 文件失败", "WebP");
    }
    WebPData wd{bytes.data(), bytes.size()};
    struct DemuxGuard { WebPDemuxer* d = nullptr; ~DemuxGuard() { if (d) WebPDemuxDelete(d); } } dg{WebPDemux(&wd)};
    if (!dg.d) return decode_wic_file(path, fileSize, false);
    const uint32_t cw = WebPDemuxGetI(dg.d, WEBP_FF_CANVAS_WIDTH);
    const uint32_t ch = WebPDemuxGetI(dg.d, WEBP_FF_CANVAS_HEIGHT);
    size_t totalPx = 0;
    if (auto ec = validate_image_dimensions(cw, ch, &totalPx); ec != DecodeErrorCode::None) {
        return make_error_image(path, ec, L"WebP 尺寸越界", "WebP");
    }
    std::vector<uint8_t> canvas;
    if (!try_alloc_buffer(canvas, totalPx * 4u, 0)) return make_error_image(path, DecodeErrorCode::OutOfMemory, L"WebP 内存不足", "WebP");
    WebPIterator iter{};
    if (!WebPDemuxGetFrame(dg.d, 1, &iter)) return decode_wic_file(path, fileSize, false);
    struct IterGuard { WebPIterator* it; ~IterGuard() { WebPDemuxReleaseIterator(it); } } ig{&iter};
    DecodedImage img;
    img.path = std::wstring(path); img.fileSizeBytes = fileSize; img.width = cw; img.height = ch;
    const size_t frameBytes = totalPx * 4u;
    size_t totalBytes = 0;
    do {
        if (img.frames.size() >= kMaxAnimFrames ||
            (!img.frames.empty() && frameBytes > kMaxAnimTotalBytes - totalBytes)) break;
        if (iter.width <= 0 || iter.height <= 0 || iter.x_offset < 0 || iter.y_offset < 0) break;
        const uint32_t fw = static_cast<uint32_t>(iter.width);
        const uint32_t fh = static_cast<uint32_t>(iter.height);
        const uint32_t fx = static_cast<uint32_t>(iter.x_offset);
        const uint32_t fy = static_cast<uint32_t>(iter.y_offset);
        if (validate_image_dimensions(fw, fh) != DecodeErrorCode::None ||
            uint64_t(fx) + fw > cw || uint64_t(fy) + fh > ch ||
            uint64_t(fw) * 4ull > static_cast<uint64_t>((std::numeric_limits<int>::max)())) break;
        std::vector<uint8_t> framePx;
        if (!try_alloc_buffer(framePx, size_t(fw) * fh * 4u, 0)) break;
        if (!WebPDecodeBGRAInto(iter.fragment.bytes, iter.fragment.size, framePx.data(), framePx.size(), static_cast<int>(fw * 4u))) {
            break;
        }
        // Premultiply framePx in place for D2D.
        for (size_t i = 0; i < framePx.size(); i += 4u) {
            const uint32_t a = framePx[i + 3];
            if (a < 255u) {
                img.hasAlpha = true;
                framePx[i + 0] = static_cast<uint8_t>((uint32_t(framePx[i + 0]) * a + 127u) / 255u);
                framePx[i + 1] = static_cast<uint8_t>((uint32_t(framePx[i + 1]) * a + 127u) / 255u);
                framePx[i + 2] = static_cast<uint8_t>((uint32_t(framePx[i + 2]) * a + 127u) / 255u);
            }
        }
        if (iter.blend_method == WEBP_MUX_NO_BLEND) {
            clear_bgra_rect(canvas, cw, ch, static_cast<uint32_t>(iter.x_offset), static_cast<uint32_t>(iter.y_offset), fw, fh);
        }
        composite_bgra_rect(canvas, cw, ch, framePx, static_cast<uint32_t>(iter.x_offset), static_cast<uint32_t>(iter.y_offset), fw, fh);
        const uint32_t dms = iter.duration < static_cast<int>(kMinFrameDelayMs) ? kDefaultFrameDelayMs : static_cast<uint32_t>(iter.duration);
        std::vector<uint8_t> snap;
        if (!try_alloc_buffer(snap, canvas.size(), 0)) break;
        std::memcpy(snap.data(), canvas.data(), canvas.size());
        try {
            img.frames.push_back(ImageFrame{cw, ch, dms, std::move(snap)});
        } catch (...) { break; }
        totalBytes += frameBytes;
        img.totalDurationMs += dms;
        if (iter.dispose_method == WEBP_MUX_DISPOSE_BACKGROUND) {
            clear_bgra_rect(canvas, cw, ch, static_cast<uint32_t>(iter.x_offset), static_cast<uint32_t>(iter.y_offset), fw, fh);
        }
    } while (WebPDemuxNextFrame(&iter));
    if (img.frames.empty()) return decode_wic_file(path, fileSize, false);
    img.isAnimated = img.frames.size() > 1u;
    img.formatLabel = img.isAnimated ? "WebP (Anim)" : "WebP";
    img.decoderUsed = "libwebp";
    img.exif.push_back({L"格式", utf8_to_wide(img.formatLabel)});
    img.exif.push_back({L"尺寸", std::to_wstring(cw) + L" × " + std::to_wstring(ch)});
    if (img.isAnimated) img.exif.push_back({L"帧数", std::to_wstring(img.frames.size())});
    return img;
#else
    return decode_wic_file(path, fileSize, false);
#endif
}

namespace {

uint8_t paeth(uint8_t a, uint8_t b, uint8_t c) noexcept {
    const int p = int(a) + int(b) - int(c);
    const int pa = std::abs(p - int(a));
    const int pb = std::abs(p - int(b));
    const int pc = std::abs(p - int(c));
    return (pa <= pb && pa <= pc) ? a : ((pb <= pc) ? b : c);
}

bool decode_png_stream_to_rgba(
    std::span<const uint8_t> zdata, uint32_t w, uint32_t h, uint8_t colorType,
    uint8_t bitDepth, std::vector<uint8_t>& outRgba) noexcept {
    if (bitDepth != 8 || (colorType != 6 && colorType != 2 && colorType != 0 && colorType != 4)) return false;
    const size_t bpp = (colorType == 6) ? 4u : ((colorType == 2) ? 3u : ((colorType == 4) ? 2u : 1u));
    const size_t stride = size_t(w) * bpp;
    const size_t expect = (1u + stride) * size_t(h);
    std::vector<uint8_t> raw;
    if (!inflate_bounded(zdata, expect, false, raw, expect) || raw.size() < expect) return false;
    if (!try_alloc_buffer(outRgba, size_t(w) * h * 4u, 255u)) return false;
    std::vector<uint8_t> prev(stride, 0), cur(stride, 0);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* src = raw.data() + size_t(y) * (1u + stride);
        const uint8_t filter = src[0];
        for (size_t i = 0; i < stride; ++i) {
            const uint8_t x = src[1u + i];
            const uint8_t a = i >= bpp ? cur[i - bpp] : 0;
            const uint8_t b = prev[i];
            const uint8_t c = i >= bpp ? prev[i - bpp] : 0;
            if (filter == 0) cur[i] = x;
            else if (filter == 1) cur[i] = static_cast<uint8_t>(x + a);
            else if (filter == 2) cur[i] = static_cast<uint8_t>(x + b);
            else if (filter == 3) cur[i] = static_cast<uint8_t>(x + ((int(a) + int(b)) >> 1));
            else if (filter == 4) cur[i] = static_cast<uint8_t>(x + paeth(a, b, c));
            else return false;
        }
        uint8_t* dst = outRgba.data() + size_t(y) * w * 4u;
        for (uint32_t x = 0; x < w; ++x) {
            if (colorType == 6) std::memcpy(dst + x * 4u, cur.data() + x * 4u, 4u);
            else if (colorType == 2) { dst[x * 4] = cur[x * 3]; dst[x * 4 + 1] = cur[x * 3 + 1]; dst[x * 4 + 2] = cur[x * 3 + 2]; dst[x * 4 + 3] = 255u; }
            else if (colorType == 4) { dst[x * 4] = dst[x * 4 + 1] = dst[x * 4 + 2] = cur[x * 2]; dst[x * 4 + 3] = cur[x * 2 + 1]; }
            else { dst[x * 4] = dst[x * 4 + 1] = dst[x * 4 + 2] = cur[x]; dst[x * 4 + 3] = 255u; }
        }
        prev.swap(cur);
    }
    return true;
}

} // namespace

DecodedImage decode_apng_file(std::wstring_view path, uint64_t fileSize) noexcept {
    if (!has_zlib_support()) return decode_wic_file(path, fileSize, false);
    std::vector<uint8_t> bytes;
    DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_file_zero_lock(path, kMaxAnimTotalBytes, 0, bytes, &fileSize, nullptr, &err)) {
        return make_error_image(path, err, L"读取 APNG 文件失败", "APNG");
    }
    static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (bytes.size() < 33u || std::memcmp(bytes.data(), kSig, 8) != 0) {
        return make_error_image(path, DecodeErrorCode::InvalidHeader, L"无效 APNG 文件头", "APNG");
    }
    struct ChunkSlice { size_t offset; size_t len; };
    struct ApngFrameRec { uint32_t w, h, x, y, delayMs; uint8_t dispose, blend; std::vector<ChunkSlice> chunks; };
    uint32_t cw = 0, ch = 0; uint8_t depth = 8, ctype = 6;
    size_t canvasPx = 0;
    size_t frameCap = kMaxAnimFrames;
    std::vector<ApngFrameRec> recs;
    ApngFrameRec cur{}; bool hasCur = false; bool seenActl = false;
    size_t pos = 8u;
    while (pos + 12u <= bytes.size()) {
        const uint32_t len = read_be32(bytes.data() + pos);
        const uint8_t* type = bytes.data() + pos + 4u;
        if (len > bytes.size() - pos - 12u) break;
        const uint8_t* pl = bytes.data() + pos + 8u;
        if (std::memcmp(type, "IHDR", 4) == 0 && len >= 13u) {
            if (canvasPx != 0 || pl[10] != 0 || pl[11] != 0 || pl[12] != 0) {
                return decode_wic_file(path, fileSize, false);
            }
            cw = read_be32(pl); ch = read_be32(pl + 4); depth = pl[8]; ctype = pl[9];
            if (validate_image_dimensions(cw, ch, &canvasPx) != DecodeErrorCode::None) {
                return make_error_image(path, DecodeErrorCode::DimensionsTooLarge, L"APNG 尺寸越界", "APNG");
            }
            const size_t fb = canvasPx * 4u;
            frameCap = (fb > 0) ? (std::min)(kMaxAnimFrames, (std::max<size_t>)(1u, kMaxAnimTotalBytes / fb)) : 1u;
        } else if (std::memcmp(type, "acTL", 4) == 0) {
            seenActl = true;
        } else if (std::memcmp(type, "fcTL", 4) == 0 && len >= 26u) {
            if (hasCur && !cur.chunks.empty()) {
                try { recs.push_back(std::move(cur)); } catch (...) { break; }
            }
            if (recs.size() >= frameCap) { hasCur = false; break; }
            cur = ApngFrameRec{};
            cur.w = read_be32(pl + 4); cur.h = read_be32(pl + 8);
            cur.x = read_be32(pl + 12); cur.y = read_be32(pl + 16);
            const uint16_t num = read_be16(pl + 20), den = read_be16(pl + 22);
            const uint32_t dms = uint32_t(num) * 1000u / (den ? den : 100u);
            cur.delayMs = dms < kMinFrameDelayMs ? kDefaultFrameDelayMs : dms;
            cur.dispose = pl[24]; cur.blend = pl[25]; hasCur = true;
        } else if (std::memcmp(type, "IDAT", 4) == 0 && hasCur && len > 0u) {
            try { cur.chunks.push_back(ChunkSlice{pos + 8u, len}); } catch (...) { break; }
        } else if (std::memcmp(type, "fdAT", 4) == 0 && len > 4u && hasCur) {
            try { cur.chunks.push_back(ChunkSlice{pos + 12u, len - 4u}); } catch (...) { break; }
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        pos += 12u + size_t(len);
    }
    if (hasCur && !cur.chunks.empty() && recs.size() < frameCap) {
        try { recs.push_back(std::move(cur)); } catch (...) {}
    }
    if (!seenActl || recs.empty() || canvasPx == 0) return decode_wic_file(path, fileSize, false);
    const size_t frameBytes = canvasPx * 4u;
    std::vector<uint8_t> canvas;
    if (!try_alloc_buffer(canvas, frameBytes, 0)) return decode_wic_file(path, fileSize, false);
    DecodedImage img;
    img.path = std::wstring(path); img.fileSizeBytes = fileSize; img.width = cw; img.height = ch;
    size_t totalBytes = 0;
    for (const auto& r : recs) {
        if (!img.frames.empty() && frameBytes > kMaxAnimTotalBytes - totalBytes) break;
        if (validate_image_dimensions(r.w, r.h) != DecodeErrorCode::None ||
            uint64_t(r.x) + r.w > cw || uint64_t(r.y) + r.h > ch) break;
        std::vector<uint8_t> zbuf;
        std::span<const uint8_t> zspan;
        if (r.chunks.size() == 1u) {
            zspan = std::span<const uint8_t>(bytes.data() + r.chunks[0].offset, r.chunks[0].len);
        } else {
            size_t totalZ = 0;
            for (const auto& sl : r.chunks) totalZ += sl.len;
            if (!try_alloc_buffer(zbuf, totalZ, 0)) break;
            size_t dstOff = 0;
            for (const auto& sl : r.chunks) {
                std::memcpy(zbuf.data() + dstOff, bytes.data() + sl.offset, sl.len);
                dstOff += sl.len;
            }
            zspan = zbuf;
        }
        std::vector<uint8_t> rgba, bgra; bool ha = false;
        if (!decode_png_stream_to_rgba(zspan, r.w, r.h, ctype, depth, rgba) ||
            !rgba_straight_to_bgra_premul(rgba, bgra, ha)) continue;
        std::vector<uint8_t> prev;
        if (r.dispose == 2u) {
            if (!try_alloc_buffer(prev, canvas.size(), 0)) break;
            std::memcpy(prev.data(), canvas.data(), canvas.size());
        }
        if (r.blend == 0u) clear_bgra_rect(canvas, cw, ch, r.x, r.y, r.w, r.h);
        composite_bgra_rect(canvas, cw, ch, bgra, r.x, r.y, r.w, r.h);
        if (ha) img.hasAlpha = true;
        std::vector<uint8_t> snap;
        if (!try_alloc_buffer(snap, canvas.size(), 0)) break;
        std::memcpy(snap.data(), canvas.data(), canvas.size());
        try {
            img.frames.push_back(ImageFrame{cw, ch, r.delayMs, std::move(snap)});
        } catch (...) { break; }
        totalBytes += frameBytes;
        img.totalDurationMs += r.delayMs;
        if (r.dispose == 1u) clear_bgra_rect(canvas, cw, ch, r.x, r.y, r.w, r.h);
        else if (r.dispose == 2u && !prev.empty()) canvas.swap(prev);
    }
    if (img.frames.empty()) return decode_wic_file(path, fileSize, false);
    img.isAnimated = img.frames.size() > 1u;
    img.formatLabel = img.isAnimated ? "APNG" : "PNG";
    img.decoderUsed = "native-apng";
    img.exif.push_back({L"格式", utf8_to_wide(img.formatLabel)});
    img.exif.push_back({L"尺寸", std::to_wstring(cw) + L" × " + std::to_wstring(ch)});
    if (img.isAnimated) img.exif.push_back({L"帧数", std::to_wstring(img.frames.size())});
    return img;
}

namespace {

bool read_svg_bytes(std::wstring_view path, uint64_t& fileSize, std::vector<uint8_t>& out, DecodeErrorCode& outErr) noexcept {
    std::vector<uint8_t> raw;
    if (!read_file_zero_lock(path, kMaxSvgDecompressedBytes, 0, raw, &fileSize, nullptr, &outErr)) return false;
    if (raw.size() >= 2u && raw[0] == 0x1F && raw[1] == 0x8B) {
        if (!has_zlib_support()) { outErr = DecodeErrorCode::MissingCodec; return false; }
        if (!inflate_bounded(raw, kMaxSvgDecompressedBytes, true, out, 0)) {
            outErr = DecodeErrorCode::SvgTooLarge;
            return false;
        }
        return !out.empty();
    }
    if (raw.size() > kMaxSvgDecompressedBytes) { outErr = DecodeErrorCode::SvgTooLarge; return false; }
    out.swap(raw);
    return true;
}

struct SvgD2dThreadContext;
thread_local SvgD2dThreadContext* gSvgThreadCtx = nullptr;

struct SvgD2dThreadContext {
    ScopedComApartment com;
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> d3dCtx;
    ComPtr<ID2D1Factory6> d2dFactory;
    ComPtr<ID2D1Device5> d2dDev;
    ComPtr<ID2D1DeviceContext5> dc;

    SvgD2dThreadContext() noexcept { gSvgThreadCtx = this; }
    ~SvgD2dThreadContext() noexcept {
        reset();
        if (gSvgThreadCtx == this) gSvgThreadCtx = nullptr;
    }
    void reset() noexcept {
        if (dc) dc->SetTarget(nullptr);
        dc.Reset();
        d2dDev.Reset();
        d2dFactory.Reset();
        d3dCtx.Reset();
        d3d.Reset();
    }
    bool ensure() noexcept {
        if (d3d && FAILED(d3d->GetDeviceRemovedReason())) reset();
        if (dc && d3d && d3dCtx) return true;
        reset();
        if (!com.inited) return false;
        D3D_FEATURE_LEVEL fl{};
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &d3d, &fl, &d3dCtx)) || !d3d || !d3dCtx) {
            reset();
            return false;
        }
        ComPtr<IDXGIDevice> dxgi;
        if (FAILED(d3d.As(&dxgi)) || !dxgi) { reset(); return false; }
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2dFactory))) || !d2dFactory) {
            reset();
            return false;
        }
        if (FAILED(d2dFactory->CreateDevice(dxgi.Get(), &d2dDev)) || !d2dDev) { reset(); return false; }
        if (FAILED(d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc)) || !dc) { reset(); return false; }
        return true;
    }
};

bool render_svg_via_d2d(
    const std::vector<uint8_t>& svgBytes, uint32_t maxSide,
    uint32_t& outW, uint32_t& outH, uint32_t& origW, uint32_t& origH,
    std::vector<uint8_t>& outBgra) noexcept {
    // Minimal sanity guard: must contain '<svg'.
    const std::string_view sv(reinterpret_cast<const char*>(svgBytes.data()), svgBytes.size());
    if (sv.find("<svg") == std::string_view::npos && sv.find("<SVG") == std::string_view::npos) return false;
    thread_local SvgD2dThreadContext ctx;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!ctx.ensure()) return false;
        ID2D1DeviceContext5* dc = ctx.dc.Get();
        ID3D11Device* d3d = ctx.d3d.Get();
        ID3D11DeviceContext* d3dCtx = ctx.d3dCtx.Get();
        ComPtr<IStream> stream;
        stream.Attach(SHCreateMemStream(svgBytes.data(), static_cast<UINT>(svgBytes.size())));
        if (!stream) return false;
        ComPtr<ID2D1SvgDocument> doc;
        if (FAILED(dc->CreateSvgDocument(stream.Get(), D2D1::SizeF(512.0f, 512.0f), &doc)) || !doc) return false;
        ComPtr<ID2D1SvgElement> root;
        doc->GetRoot(&root);
        float vw = 512.0f, vh = 512.0f;
        if (root) {
            D2D1_SVG_LENGTH len{};
            if (SUCCEEDED(root->GetAttributeValue(L"width", &len)) && len.value > 0.0f) vw = len.value;
            if (SUCCEEDED(root->GetAttributeValue(L"height", &len)) && len.value > 0.0f) vh = len.value;
            D2D1_SVG_VIEWBOX vb{};
            if (SUCCEEDED(root->GetAttributeValue(L"viewBox", D2D1_SVG_ATTRIBUTE_POD_TYPE_VIEWBOX, &vb, sizeof(vb)))) {
                if (vb.width > 0.0f && vb.height > 0.0f) {
                    if (!root->IsAttributeSpecified(L"width")) vw = vb.width;
                    if (!root->IsAttributeSpecified(L"height")) vh = vb.height;
                }
            }
        }
        const double safeW = (!std::isfinite(vw) || vw < 1.0f) ? 512.0 : std::clamp(static_cast<double>(vw), 1.0, static_cast<double>(kMaxDecodeDimension));
        const double safeH = (!std::isfinite(vh) || vh < 1.0f) ? 512.0 : std::clamp(static_cast<double>(vh), 1.0, static_cast<double>(kMaxDecodeDimension));
        origW = static_cast<uint32_t>(std::lround(safeW));
        origH = static_cast<uint32_t>(std::lround(safeH));
        const double scale = std::clamp(static_cast<double>(maxSide) / (std::max)(safeW, safeH), 0.25, 16.0);
        const double clampedW = std::clamp(safeW * scale, 1.0, static_cast<double>(maxSide));
        const double clampedH = std::clamp(safeH * scale, 1.0, static_cast<double>(maxSide));
        outW = static_cast<uint32_t>(std::lround(clampedW));
        outH = static_cast<uint32_t>(std::lround(clampedH));
        (void)doc->SetViewportSize(D2D1::SizeF(static_cast<float>(outW), static_cast<float>(outH)));

        D3D11_TEXTURE2D_DESC td{};
        td.Width = outW; td.Height = outH; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> gpuTex;
        if (FAILED(d3d->CreateTexture2D(&td, nullptr, &gpuTex)) || !gpuTex) return false;
        ComPtr<IDXGISurface> surf;
        if (FAILED(gpuTex.As(&surf)) || !surf) return false;
        ComPtr<ID2D1Bitmap1> targetBmp;
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &targetBmp)) || !targetBmp) return false;
        HRESULT endHr = E_FAIL;
        {
            struct TargetReset { ID2D1DeviceContext5* d; ~TargetReset() { if (d) d->SetTarget(nullptr); } } tr{dc};
            dc->SetTarget(targetBmp.Get());
            dc->BeginDraw();
            dc->Clear(D2D1::ColorF(0, 0, 0, 0));
            dc->DrawSvgDocument(doc.Get());
            endHr = dc->EndDraw();
        }
        if (FAILED(endHr)) {
            if (attempt == 0 && (endHr == D2DERR_RECREATE_TARGET || FAILED(d3d->GetDeviceRemovedReason()))) {
                ctx.reset();
                continue;
            }
            return false;
        }
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> stage;
        if (FAILED(d3d->CreateTexture2D(&td, nullptr, &stage)) || !stage) return false;
        d3dCtx->CopyResource(stage.Get(), gpuTex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(d3dCtx->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        const size_t rowBytes = size_t(outW) * 4u;
        const bool allocOk = mapped.pData != nullptr && mapped.RowPitch >= rowBytes &&
                             try_alloc_buffer(outBgra, rowBytes * outH, 0);
        if (allocOk) {
            const auto* src = static_cast<const uint8_t*>(mapped.pData);
            for (uint32_t y = 0; y < outH; ++y) {
                std::memcpy(outBgra.data() + size_t(y) * rowBytes, src + size_t(y) * mapped.RowPitch, rowBytes);
            }
        }
        d3dCtx->Unmap(stage.Get(), 0);
        return allocOk;
    }
    return false;
}

} // namespace

void release_thread_svg_context() noexcept {
    if (gSvgThreadCtx) gSvgThreadCtx->reset();
}

DecodedImage decode_svg_file(std::wstring_view path, uint64_t fileSize) noexcept {
    std::vector<uint8_t> svgBytes;
    DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_svg_bytes(path, fileSize, svgBytes, err)) {
        return make_error_image(path, err, err == DecodeErrorCode::SvgTooLarge ? L"SVGZ 解压超出安全上限" : L"读取 SVG 失败", "SVG");
    }
    uint32_t ow = 0, oh = 0, srcW = 0, srcH = 0;
    std::vector<uint8_t> bgra;
    if (!render_svg_via_d2d(svgBytes, kSvgTargetLongSide, ow, oh, srcW, srcH, bgra)) {
        return make_error_image(path, DecodeErrorCode::SvgParseFailed, L"SVG 矢量解析失败或格式损坏", "SVG");
    }
    DecodedImage img;
    img.path = std::wstring(path); img.formatLabel = "SVG"; img.decoderUsed = "d2d-svg";
    img.fileSizeBytes = fileSize; img.width = ow; img.height = oh;
    img.hasAlpha = true; img.isVector = true;
    img.frames.push_back(ImageFrame{ow, oh, 0u, std::move(bgra)});
    img.exif.push_back({L"格式", L"SVG 矢量图"});
    img.exif.push_back({L"画板", std::to_wstring(srcW) + L" × " + std::to_wstring(srcH)});
    img.exif.push_back({L"光栅化", std::to_wstring(ow) + L" × " + std::to_wstring(oh)});
    return img;
}

bool decode_svg_thumbnail(std::wstring_view path, uint32_t maxSide, ThumbnailBitmap& outThumb) noexcept {
    std::vector<uint8_t> svgBytes; uint64_t fs = 0; DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_svg_bytes(path, fs, svgBytes, err)) return false;
    uint32_t ow = 0, oh = 0, srcW = 0, srcH = 0;
    if (!render_svg_via_d2d(svgBytes, maxSide, ow, oh, srcW, srcH, outThumb.bgraPremul)) return false;
    outThumb.width = ow; outThumb.height = oh; outThumb.origWidth = srcW; outThumb.origHeight = srcH;
    return true;
}

} // namespace coop::viewer
