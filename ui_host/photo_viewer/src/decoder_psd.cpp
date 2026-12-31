// Purpose: Implements PSD/PSB composite decode and 0x040C/0x0409 fallback.
// Entry: decode_psd_bytes, decode_psd_file.
// Layer: L5 ui_host
// Thread: safe on any worker thread (COM/Shell fallback only if opted in).
// Ownership: owning vectors returned; zero-lock Win32 reads via RAII.
// License: GPL-3.0

#include "decoder_psd.h"
#include "decoder_common.h"
#include "decoder_wic.h"
#include "viewer_constants.h"
#include "viewer_folder.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace coop::viewer {
namespace {

const char* psd_color_mode_label(uint16_t mode) noexcept {
    switch (mode) {
        case 0: return "Bitmap";
        case 1: return "Grayscale";
        case 2: return "Indexed";
        case 3: return "RGB";
        case 4: return "CMYK";
        case 7: return "Multichannel";
        case 8: return "Duotone";
        case 9: return "Lab";
        default: return "Unknown";
    }
}

// ZIP prediction restarts per scanline. Float scanlines store four byte planes.
void undo_prediction(uint8_t* row, size_t bytes, size_t bps) noexcept {
    if (bps == 2) {
        uint16_t value = 0;
        for (size_t x = 0; x < bytes; x += 2) {
            value = static_cast<uint16_t>(value + read_be16(row + x));
            row[x] = static_cast<uint8_t>(value >> 8);
            row[x + 1] = static_cast<uint8_t>(value);
        }
    } else {
        for (size_t x = 1; x < bytes; ++x) row[x] = static_cast<uint8_t>(row[x] + row[x - 1]);
    }
}

uint8_t float_sample(uint32_t bits, bool alpha) noexcept {
    // SDR preview of linear samples. Alpha is coverage, not a color channel.
    const float v = std::bit_cast<float>(bits);
    if (!(v > 0.f)) return 0;
    if (v >= 1.f) return 255;
    const float s = alpha ? v : (v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f);
    return static_cast<uint8_t>(s * 255.f + 0.5f);
}

bool decode_packbits_row(const uint8_t* src, size_t compLen, uint8_t* dst, size_t expected) noexcept {
    size_t inPos = 0, outPos = 0;
    while (inPos < compLen && outPos < expected) {
        const int8_t hdr = static_cast<int8_t>(src[inPos++]);
        if (hdr >= 0) {
            const size_t count = size_t(hdr) + 1u;
            if (count > compLen - inPos || count > expected - outPos) return false;
            std::memcpy(dst + outPos, src + inPos, count);
            inPos += count;
            outPos += count;
        } else if (hdr != -128) {
            if (inPos >= compLen) break;
            const uint8_t val = src[inPos++];
            const size_t count = static_cast<size_t>(1 - int(hdr));
            if (count > expected - outPos) return false;
            std::memset(dst + outPos, val, count);
            outPos += count;
        }
    }
    return outPos == expected;
}

bool extract_psd_thumbnail_resource(
    std::wstring_view path, const uint8_t* resData, size_t resLen,
    DecodedImage& outImg) noexcept {
    size_t pos = 0;
    while (pos + 12u <= resLen) {
        if (std::memcmp(resData + pos, "8BIM", 4) != 0) break;
        const uint16_t resId = read_be16(resData + pos + 4);
        const uint8_t nameLen = resData[pos + 6];
        const size_t paddedName = ((size_t(nameLen) + 1u) + 1u) & ~size_t(1u);
        if (pos + 6u + paddedName + 4u > resLen) break;
        const uint32_t blockLen = read_be32(resData + pos + 6u + paddedName);
        const size_t dataOff = pos + 6u + paddedName + 4u;
        if (dataOff + blockLen > resLen) break;
        if ((resId == 0x040Cu || resId == 0x0409u) && blockLen > 28u) {
            const uint8_t* blk = resData + dataOff;
            const uint32_t fmt = read_be32(blk);
            const uint32_t tw = read_be32(blk + 4);
            const uint32_t th = read_be32(blk + 8);
            const uint8_t* payload = blk + 28;
            const size_t payloadLen = blockLen - 28u;
            if (fmt == 1u && payloadLen > 4u && payload[0] == 0xFF && payload[1] == 0xD8 && resId == 0x040Cu) {
                auto jpg = decode_wic_bytes(path, {payload, payloadLen}, "PSD-Thumb");
                if (jpg.ok()) {
                    outImg = std::move(jpg);
                    outImg.isSnapshotFallback = true;
                    outImg.decoderUsed = "psd-res-040c-jpeg";
                    return true;
                }
            } else if (fmt == 0u && tw > 0 && th > 0 && tw <= 4096u && th <= 4096u) {
                const uint32_t widthBytes = read_be32(blk + 12);
                const size_t stride = widthBytes ? widthBytes : (((size_t(tw) * 24u + 31u) / 32u) * 4u);
                if (stride <= payloadLen / th) {
                    std::vector<uint8_t> rgba;
                    if (try_alloc_buffer(rgba, size_t(tw) * th * 4u, 255u)) {
                        for (uint32_t y = 0; y < th; ++y) {
                            const uint8_t* sr = payload + size_t(y) * stride;
                            uint8_t* dr = rgba.data() + size_t(y) * tw * 4u;
                            for (uint32_t x = 0; x < tw; ++x) {
                                if (size_t(x) * 3u + 2u < stride) {
                                    dr[x * 4 + 0] = sr[resId == 0x0409u ? x * 3 + 2 : x * 3 + 0];
                                    dr[x * 4 + 1] = sr[x * 3 + 1];
                                    dr[x * 4 + 2] = sr[resId == 0x0409u ? x * 3 + 0 : x * 3 + 2];
                                }
                            }
                        }
                        outImg = make_static_image_from_rgba(
                            path, payloadLen, "PSD",
                            resId == 0x0409u ? "psd-res-0409-rawbgr" : "psd-res-040c-rawrgb", tw, th, rgba);
                        if (outImg.ok()) { outImg.isSnapshotFallback = true; return true; }
                    }
                }
            }
        }
        const size_t paddedBlk = (size_t(blockLen) + 1u) & ~size_t(1u);
        pos = dataOff + paddedBlk;
    }
    return false;
}

} // namespace

DecodedImage decode_psd_bytes(
    std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> raw,
    bool allowShellFallback) noexcept {
    if (raw.size() < 26u || std::memcmp(raw.data(), "8BPS", 4) != 0) {
        return make_error_image(path, DecodeErrorCode::InvalidHeader, L"无效 PSD/PSB 文件签名", "PSD");
    }
    const uint16_t version = read_be16(raw.data() + 4);
    if (version != 1 && version != 2) {
        return make_error_image(path, DecodeErrorCode::UnsupportedFormat, L"不支持的 PSD 版本", "PSD");
    }
    const uint16_t channels = read_be16(raw.data() + 12);
    const uint32_t height = read_be32(raw.data() + 14);
    const uint32_t width = read_be32(raw.data() + 18);
    const uint16_t depth = read_be16(raw.data() + 22);
    const uint16_t colorMode = read_be16(raw.data() + 24);
    const char* fmtLabel = (version == 2) ? "PSB" : "PSD";
    if (channels == 0 || channels > 64u || width == 0 || height == 0 || width > 300000u || height > 300000u) {
        return make_error_image(path, DecodeErrorCode::DimensionsTooLarge, L"PSD 尺寸或通道数越界", fmtLabel);
    }
    size_t cursor = 26u;
    if (cursor + 4u > raw.size()) return make_error_image(path, DecodeErrorCode::TruncatedData, L"PSD 缺少色彩表段", fmtLabel);
    const uint32_t cmLen = read_be32(raw.data() + cursor);
    cursor += 4u;
    if (cmLen > raw.size() - cursor) return make_error_image(path, DecodeErrorCode::TruncatedData, L"PSD 色彩表截断", fmtLabel);
    const uint8_t* palettePtr = (colorMode == 2 && cmLen >= 768u) ? (raw.data() + cursor) : nullptr;
    cursor += cmLen;

    if (cursor + 4u > raw.size()) return make_error_image(path, DecodeErrorCode::TruncatedData, L"PSD 缺少资源段", fmtLabel);
    const uint32_t imgResLen = read_be32(raw.data() + cursor);
    cursor += 4u;
    const uint8_t* imgResPtr = raw.data() + cursor;
    const size_t availResLen = (std::min<size_t>)(imgResLen, raw.size() - cursor);
    uint32_t layerCount = 0;
    bool hasMergedAlpha = false;
    bool hasComposite = false;
    DecodedImage result;
    const std::string baseMeta = std::to_string(width) + "×" + std::to_string(height) + " · " +
                                 psd_color_mode_label(colorMode) + "/" + std::to_string(depth);

    if (imgResLen <= raw.size() - cursor) {
        cursor += imgResLen;
        const size_t lf = (version == 2) ? 8u : 4u;
        if (cursor + lf <= raw.size()) {
            const uint64_t layerMaskLen = (version == 2) ? read_be64(raw.data() + cursor) : read_be32(raw.data() + cursor);
            cursor += lf;
            if (layerMaskLen >= lf + 2u && cursor + lf + 2u <= raw.size()) {
                const uint64_t layerInfoLen = (version == 2) ? read_be64(raw.data() + cursor) : read_be32(raw.data() + cursor);
                if (layerInfoLen >= 2u) {
                    const int16_t rawLc = static_cast<int16_t>(read_be16(raw.data() + cursor + lf));
                    if (rawLc < 0) { layerCount = static_cast<uint32_t>(-int32_t(rawLc)); hasMergedAlpha = true; }
                    else layerCount = static_cast<uint32_t>(rawLc);
                }
            }
            if (layerMaskLen <= raw.size() - cursor) {
                cursor += static_cast<size_t>(layerMaskLen);
                const bool floatMode = depth == 32 && (colorMode == 1 || colorMode == 3);
                if (cursor + 2u <= raw.size() && (depth == 8 || depth == 16 || floatMode) &&
                    (colorMode == 1 || (colorMode == 2 && palettePtr) || colorMode == 3 || colorMode == 4)) {
                    const uint16_t comp = read_be16(raw.data() + cursor);
                    cursor += 2u;
                    uint16_t needCh = 1;
                    bool modeOk = true;
                    if (colorMode == 1) needCh = (channels >= 2 && hasMergedAlpha) ? 2 : 1;
                    else if (colorMode == 2) needCh = 1;
                    else if (colorMode == 3) { modeOk = channels >= 3; needCh = (channels >= 4 && hasMergedAlpha) ? 4 : 3; }
                    else if (colorMode == 4) { modeOk = channels >= 4; needCh = (channels >= 5 && hasMergedAlpha) ? 5 : 4; }

                    const size_t bps = depth / 8u;
                    const size_t rowBytes = size_t(width) * bps;
                    const uint32_t maxDim = 4096u;
                    const uint32_t maxSide = (std::max)(width, height);
                    const uint32_t outW = maxSide > maxDim ? (std::max)(1u, static_cast<uint32_t>(std::lround(double(width) * maxDim / maxSide))) : width;
                    const uint32_t outH = maxSide > maxDim ? (std::max)(1u, static_cast<uint32_t>(std::lround(double(height) * maxDim / maxSide))) : height;
                    std::vector<std::vector<uint8_t>> planes;
                    std::vector<uint32_t> sx(outW), sy(outH);
                    for (uint32_t x = 0; x < outW; ++x) sx[x] = (std::min)(width - 1u, static_cast<uint32_t>((uint64_t(x) * width) / outW));
                    for (uint32_t y = 0; y < outH; ++y) sy[y] = (std::min)(height - 1u, static_cast<uint32_t>((uint64_t(y) * height) / outH));
                    const auto storeRow = [&](const uint8_t* src, uint16_t channel, uint32_t oy) {
                        auto* dst = planes[channel].data() + size_t(oy) * outW;
                        const bool alpha = channel == (colorMode == 1 ? 1 : 3);
                        for (uint32_t ox = 0; ox < outW; ++ox) {
                            const size_t x = sx[ox];
                            if (!floatMode) {
                                dst[ox] = src[x * bps];
                            } else if (comp == 3) {
                                const uint32_t bits = (uint32_t(src[x]) << 24) | (uint32_t(src[x + width]) << 16) |
                                    (uint32_t(src[x + 2u * width]) << 8) | src[x + 3u * width];
                                dst[ox] = float_sample(bits, alpha);
                            } else {
                                dst[ox] = float_sample(read_be32(src + x * 4), alpha);
                            }
                        }
                    };
                    bool decOk = false;
                    const char* decLabel = "native-psd";
                    if (modeOk && (comp == 0 || comp == 1 || (comp == 2 || comp == 3))) {
                        planes.resize(needCh);
                        for (auto& pl : planes) if (!try_alloc_buffer(pl, size_t(outW) * outH, 0)) { modeOk = false; break; }
                    }
                    if (modeOk && comp == 0) {
                        const uint64_t req = uint64_t(needCh) * uint64_t(height) * uint64_t(rowBytes);
                        if (req <= raw.size() - cursor) {
                            decOk = true; decLabel = "native-psd-raw";
                            for (uint16_t c = 0; c < needCh; ++c) {
                                const uint8_t* cb = raw.data() + cursor + size_t(c) * height * rowBytes;
                                for (uint32_t oy = 0; oy < outH; ++oy) {
                                    const uint8_t* sr = cb + size_t(sy[oy]) * rowBytes;
                                    storeRow(sr, c, oy);
                                }
                            }
                        }
                    } else if (modeOk && comp == 1) {
                        const size_t ce = (version == 2) ? 4u : 2u;
                        const uint64_t rows = uint64_t(channels) * uint64_t(height);
                        if (rows <= 8'000'000ull && rows * ce <= raw.size() - cursor) {
                            const uint8_t* tbl = raw.data() + cursor;
                            size_t dp = cursor + static_cast<size_t>(rows * ce);
                            std::vector<uint8_t> rowBuf;
                            if (try_alloc_buffer(rowBuf, rowBytes, 0)) {
                                decOk = true; decLabel = "native-psd-packbits";
                                for (uint16_t c = 0; c < needCh && decOk; ++c) {
                                    uint32_t ny = 0;
                                    for (uint32_t y = 0; y < height; ++y) {
                                        const size_t ti = (size_t(c) * height + y) * ce;
                                        const uint32_t cl = (version == 2) ? read_be32(tbl + ti) : read_be16(tbl + ti);
                                        if (cl > raw.size() - dp) { decOk = false; break; }
                                        if (ny < outH && sy[ny] == y) {
                                            if (!decode_packbits_row(raw.data() + dp, cl, rowBuf.data(), rowBytes)) {
                                                decOk = false;
                                                break;
                                            }
                                            while (ny < outH && sy[ny] == y) {
                                                storeRow(rowBuf.data(), c, ny);
                                                ++ny;
                                            }
                                        }
                                        dp += cl;
                                    }
                                }
                            }
                        }
                    } else if (modeOk && (comp == 2 || comp == 3) && has_zlib_support()) {
                        const uint64_t totalExpected = uint64_t(channels) * uint64_t(height) * uint64_t(rowBytes);
                        const uint64_t needBytes = uint64_t(needCh) * uint64_t(height) * uint64_t(rowBytes);
                        if (totalExpected <= kMaxDecodePixels * 4ull) {
                            std::vector<uint8_t> inflated;
                            if (inflate_bounded(raw.subspan(cursor), static_cast<size_t>(totalExpected), false, inflated, static_cast<size_t>(totalExpected)) &&
                                inflated.size() >= needBytes) {
                                decOk = true; decLabel = (comp == 3) ? "native-psd-zip-pred" : "native-psd-zip";
                                for (uint16_t c = 0; c < needCh; ++c) {
                                    uint8_t* cb = inflated.data() + size_t(c) * height * rowBytes;
                                    for (uint32_t oy = 0; oy < outH; ++oy) {
                                        uint8_t* sr = cb + size_t(sy[oy]) * rowBytes;
                                        if (comp == 3) undo_prediction(sr, rowBytes, bps);
                                        storeRow(sr, c, oy);
                                    }
                                }
                            }
                        }
                    }
                    if (decOk) {
                        std::vector<uint8_t> rgba;
                        const size_t pc = size_t(outW) * outH;
                        if (try_alloc_buffer(rgba, pc * 4u, 255u)) {
                            for (size_t i = 0; i < pc; ++i) {
                                if (colorMode == 1) {
                                    const uint8_t g = planes[0][i];
                                    rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = g;
                                    rgba[i * 4 + 3] = needCh >= 2 ? planes[1][i] : 255u;
                                } else if (colorMode == 2 && palettePtr) {
                                    const uint8_t idx = planes[0][i];
                                    rgba[i * 4] = palettePtr[idx];
                                    rgba[i * 4 + 1] = palettePtr[256u + idx];
                                    rgba[i * 4 + 2] = palettePtr[512u + idx];
                                } else if (colorMode == 3) {
                                    rgba[i * 4] = planes[0][i]; rgba[i * 4 + 1] = planes[1][i];
                                    rgba[i * 4 + 2] = planes[2][i]; rgba[i * 4 + 3] = needCh >= 4 ? planes[3][i] : 255u;
                                } else if (colorMode == 4) {
                                    const uint32_t c = planes[0][i], m = planes[1][i], yv = planes[2][i], k = planes[3][i];
                                    rgba[i * 4] = static_cast<uint8_t>((c * k + 127u) / 255u);
                                    rgba[i * 4 + 1] = static_cast<uint8_t>((m * k + 127u) / 255u);
                                    rgba[i * 4 + 2] = static_cast<uint8_t>((yv * k + 127u) / 255u);
                                    rgba[i * 4 + 3] = needCh >= 5 ? planes[4][i] : 255u;
                                }
                            }
                            result = make_static_image_from_rgba(path, fileSize, fmtLabel, decLabel, outW, outH, rgba);
                            hasComposite = result.ok();
                        }
                    }
                }
            }
        }
    }
    if (!hasComposite && availResLen > 0) {
        hasComposite = extract_psd_thumbnail_resource(path, imgResPtr, availResLen, result);
    }
    if (!hasComposite && allowShellFallback) {
        auto sh = decode_shell_thumbnail_fallback(path, 1600u);
        if (sh.ok()) { result = std::move(sh); result.isSnapshotFallback = true; hasComposite = true; }
    }
    if (!hasComposite) {
        return make_error_image(path, DecodeErrorCode::UnsupportedFormat,
                                L"无法解码 PSD 合成图像（未找到有效 0x040C/0x0409 缩略图）", fmtLabel);
    }
    result.layerCount = layerCount;
    result.formatLabel = fmtLabel;
    result.metaSummary = baseMeta + (layerCount > 0 ? (" · " + std::to_string(layerCount) + " layers") : "");
    result.exif.push_back({L"PSD 规格", utf8_to_wide(result.metaSummary)});
    if (result.isSnapshotFallback) result.exif.push_back({L"回退模式", L"内嵌/系统预览缩略图"});
    return result;
}

DecodedImage decode_psd_file(std::wstring_view path, uint64_t fileSize, bool allowShellFallback) noexcept {
    std::vector<uint8_t> raw;
    DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_file_zero_lock(path, kMaxPsdFileBytes, kPsdFallbackPrefixBytes, raw, &fileSize, nullptr, &err)) {
        return make_error_image(path, err, L"读取 PSD 文件失败", "PSD");
    }
    return decode_psd_bytes(path, fileSize, raw, allowShellFallback);
}

} // namespace coop::viewer
