// Purpose: Pure C++20 QOI, TGA, PNM, RGB DDS and BMP fallback decoders.
// Entry: decoder_extra.h functions.
// Layer: L5 ui_host
// Thread: safe on any worker thread.
// Ownership: owning vectors returned inside DecodedImage.
// License: GPL-3.0

#include "decoder_extra.h"
#include "decoder_common.h"
#include "viewer_constants.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <limits>
#include <optional>
#include <string>

namespace coop::viewer {

DecodedImage decode_qoi_bytes(
    std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> data) noexcept {
    if (data.size() < 22 || std::memcmp(data.data(), "qoif", 4) != 0) {
        return make_error_image(path, DecodeErrorCode::InvalidHeader, L"无效 QOI 文件头", "QOI");
    }
    const uint32_t w = read_be32(data.data() + 4);
    const uint32_t h = read_be32(data.data() + 8);
    const uint8_t ch = data[12];
    if (ch != 3 && ch != 4) {
        return make_error_image(path, DecodeErrorCode::UnsupportedFormat, L"不支持的 QOI 通道数", "QOI");
    }
    size_t totalPixels = 0;
    if (auto ec = validate_image_dimensions(w, h, &totalPixels); ec != DecodeErrorCode::None) {
        return make_error_image(path, ec, L"QOI 图像尺寸越界", "QOI");
    }
    const size_t payloadLen = data.size() - 22u;
    if (totalPixels > payloadLen * 62u) {
        return make_error_image(path, DecodeErrorCode::TruncatedData, L"QOI 数据被截断", "QOI");
    }
    std::vector<uint8_t> rgba;
    if (!try_alloc_buffer(rgba, totalPixels * 4u, 0)) {
        return make_error_image(path, DecodeErrorCode::OutOfMemory, L"QOI 内存不足", "QOI");
    }
    std::array<std::array<uint8_t, 4>, 64> index{};
    std::array<uint8_t, 4> px = {0, 0, 0, 255};
    size_t p = 14u;
    const size_t end = data.size() - 8u;
    size_t run = 0;
    for (size_t i = 0; i < totalPixels; ++i) {
        if (run > 0) {
            --run;
        } else {
            if (p >= end) {
                return make_error_image(path, DecodeErrorCode::TruncatedData, L"QOI 数据被截断", "QOI");
            }
            const uint8_t b1 = data[p++];
            if (b1 == 0xFE) {
                if (p + 3u > end) return make_error_image(path, DecodeErrorCode::TruncatedData, L"QOI 数据被截断", "QOI");
                px[0] = data[p]; px[1] = data[p + 1]; px[2] = data[p + 2]; p += 3;
            } else if (b1 == 0xFF) {
                if (p + 4u > end) return make_error_image(path, DecodeErrorCode::TruncatedData, L"QOI 数据被截断", "QOI");
                px = {data[p], data[p + 1], data[p + 2], data[p + 3]}; p += 4;
            } else if ((b1 & 0xC0) == 0x00) {
                px = index[b1 & 0x3F];
            } else if ((b1 & 0xC0) == 0x40) {
                px[0] = static_cast<uint8_t>(px[0] + ((b1 >> 4) & 3) - 2);
                px[1] = static_cast<uint8_t>(px[1] + ((b1 >> 2) & 3) - 2);
                px[2] = static_cast<uint8_t>(px[2] + (b1 & 3) - 2);
            } else if ((b1 & 0xC0) == 0x80) {
                if (p >= end) return make_error_image(path, DecodeErrorCode::TruncatedData, L"QOI 数据被截断", "QOI");
                const uint8_t b2 = data[p++];
                const int vg = int(b1 & 0x3F) - 32;
                px[0] = static_cast<uint8_t>(px[0] + vg - 8 + ((b2 >> 4) & 0x0F));
                px[1] = static_cast<uint8_t>(px[1] + vg);
                px[2] = static_cast<uint8_t>(px[2] + vg - 8 + (b2 & 0x0F));
            } else {
                run = b1 & 0x3F;
            }
            const size_t hash = (size_t(px[0]) * 3u + size_t(px[1]) * 5u + size_t(px[2]) * 7u + size_t(px[3]) * 11u) % 64u;
            index[hash] = px;
        }
        std::memcpy(rgba.data() + i * 4u, px.data(), 4u);
    }
    return make_static_image_from_rgba(path, fileSize, "QOI", "native-qoi", w, h, rgba);
}

DecodedImage decode_tga_bytes(
    std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> data) noexcept {
    if (data.size() < 18u) {
        return make_error_image(path, DecodeErrorCode::InvalidHeader, L"无效 TGA 文件头", "TGA");
    }
    const size_t idLen = data[0];
    const uint8_t cmType = data[1];
    const uint8_t imgType = data[2];
    const size_t cmLen = read_le16(data.data() + 5);
    const size_t cmDepth = data[7];
    const uint32_t w = read_le16(data.data() + 12);
    const uint32_t h = read_le16(data.data() + 14);
    const uint8_t bpp = data[16];
    const uint8_t desc = data[17];
    size_t total = 0;
    if (auto ec = validate_image_dimensions(w, h, &total); ec != DecodeErrorCode::None) {
        return make_error_image(path, ec, L"TGA 图像尺寸越界", "TGA");
    }
    if (cmType != 0) return make_error_image(path, DecodeErrorCode::UnsupportedFormat, L"不支持调色板 TGA", "TGA");
    const bool isRle = (imgType == 10 || imgType == 11);
    const bool isGray = (imgType == 3 || imgType == 11);
    const bool isRgb = (imgType == 2 || imgType == 10);
    if (!isGray && !isRgb) return make_error_image(path, DecodeErrorCode::UnsupportedFormat, L"不支持的 TGA 类型", "TGA");
    size_t bytesPerPx = 0;
    if (bpp == 8 && isGray) bytesPerPx = 1;
    else if (bpp == 16 && isRgb) bytesPerPx = 2;
    else if (bpp == 24 && isRgb) bytesPerPx = 3;
    else if (bpp == 32 && isRgb) bytesPerPx = 4;
    else return make_error_image(path, DecodeErrorCode::UnsupportedFormat, L"不支持的 TGA 位深", "TGA");
    const size_t cmBytes = cmLen * ((cmDepth + 7u) / 8u);
    if (18u + idLen + cmBytes >= data.size()) return make_error_image(path, DecodeErrorCode::TruncatedData, L"TGA 数据被截断", "TGA");
    size_t pos = 18u + idLen + cmBytes;
    const size_t rem = data.size() - pos;
    if (!isRle && total > rem / bytesPerPx) return make_error_image(path, DecodeErrorCode::TruncatedData, L"TGA 像素数据不足", "TGA");
    if (isRle && total > (rem / (1u + bytesPerPx)) * 128u) return make_error_image(path, DecodeErrorCode::TruncatedData, L"TGA RLE 数据不足", "TGA");
    std::vector<uint8_t> rgba;
    if (!try_alloc_buffer(rgba, total * 4u, 0)) return make_error_image(path, DecodeErrorCode::OutOfMemory, L"TGA 内存不足", "TGA");
    auto readPx = [bytesPerPx](const uint8_t* src) noexcept -> std::array<uint8_t, 4> {
        if (bytesPerPx == 1) return {src[0], src[0], src[0], 255};
        if (bytesPerPx == 2) {
            const uint16_t v = read_le16(src);
            return {static_cast<uint8_t>(((v >> 10) & 0x1F) * 255 / 31),
                    static_cast<uint8_t>(((v >> 5) & 0x1F) * 255 / 31),
                    static_cast<uint8_t>((v & 0x1F) * 255 / 31), 255};
        }
        if (bytesPerPx == 3) return {src[2], src[1], src[0], 255};
        return {src[2], src[1], src[0], src[3]};
    };
    if (!isRle) {
        for (size_t i = 0; i < total; ++i) {
            const auto px = readPx(data.data() + pos + i * bytesPerPx);
            std::memcpy(rgba.data() + i * 4u, px.data(), 4u);
        }
    } else {
        size_t outIdx = 0;
        while (outIdx < total && pos < data.size()) {
            const uint8_t hdr = data[pos++];
            const size_t count = (std::min)(size_t(hdr & 0x7F) + 1u, total - outIdx);
            if (hdr & 0x80) {
                if (pos + bytesPerPx > data.size()) {
                    return make_error_image(path, DecodeErrorCode::TruncatedData, L"TGA RLE 数据不足", "TGA");
                }
                const auto px = readPx(data.data() + pos); pos += bytesPerPx;
                for (size_t k = 0; k < count; ++k, ++outIdx) std::memcpy(rgba.data() + outIdx * 4u, px.data(), 4u);
            } else {
                for (size_t k = 0; k < count; ++k) {
                    if (pos + bytesPerPx > data.size()) {
                        return make_error_image(path, DecodeErrorCode::TruncatedData, L"TGA RLE 数据不足", "TGA");
                    }
                    const auto px = readPx(data.data() + pos); pos += bytesPerPx;
                    std::memcpy(rgba.data() + outIdx * 4u, px.data(), 4u); ++outIdx;
                }
            }
        }
        if (outIdx < total) {
            return make_error_image(path, DecodeErrorCode::TruncatedData, L"TGA RLE 数据不足", "TGA");
        }
    }
    const bool topOrigin = (desc & 0x20) != 0;
    const bool rightOrigin = (desc & 0x10) != 0;
    if (!topOrigin || rightOrigin) {
        std::vector<uint8_t> flipped;
        if (!try_alloc_buffer(flipped, total * 4u, 0)) return make_error_image(path, DecodeErrorCode::OutOfMemory, L"TGA 内存不足", "TGA");
        for (uint32_t y = 0; y < h; ++y) {
            const uint32_t sy = topOrigin ? y : (h - 1u - y);
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t sx = rightOrigin ? (w - 1u - x) : x;
                std::memcpy(flipped.data() + (size_t(y) * w + x) * 4u,
                            rgba.data() + (size_t(sy) * w + sx) * 4u, 4u);
            }
        }
        rgba.swap(flipped);
    }
    return make_static_image_from_rgba(path, fileSize, "TGA", "native-tga", w, h, rgba);
}

DecodedImage decode_pnm_bytes(
    std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> data) noexcept {
    if (data.size() < 3u || data[0] != 'P' || data[1] < '1' || data[1] > '6') {
        return make_error_image(path, DecodeErrorCode::InvalidHeader, L"无效 PNM 文件头", "PNM");
    }
    const uint8_t kind = data[1];
    size_t pos = 2u;
    auto nextToken = [&]() noexcept -> std::optional<uint32_t> {
        while (pos < data.size()) {
            const uint8_t b = data[pos];
            if (b == '#') { while (pos < data.size() && data[pos] != '\n') ++pos; }
            else if (b == ' ' || b == '\t' || b == '\r' || b == '\n' || b == '\f' || b == '\v') ++pos;
            else break;
        }
        const size_t start = pos;
        while (pos < data.size() && data[pos] >= '0' && data[pos] <= '9') ++pos;
        if (pos == start) return std::nullopt;
        uint32_t val = 0;
        auto [ptr, ec] = std::from_chars(reinterpret_cast<const char*>(data.data() + start),
                                         reinterpret_cast<const char*>(data.data() + pos), val);
        return ec == std::errc{} ? std::optional<uint32_t>(val) : std::nullopt;
    };
    const auto wo = nextToken();
    const auto ho = nextToken();
    if (!wo || !ho) return make_error_image(path, DecodeErrorCode::InvalidHeader, L"PNM 缺少宽高", "PNM");
    const uint32_t w = *wo, h = *ho;
    size_t total = 0;
    if (auto ec = validate_image_dimensions(w, h, &total); ec != DecodeErrorCode::None) {
        return make_error_image(path, ec, L"PNM 图像尺寸越界", "PNM");
    }
    const uint32_t maxval = (kind == '1' || kind == '4') ? 1u : nextToken().value_or(0u);
    if (maxval == 0 || maxval > 65535u) return make_error_image(path, DecodeErrorCode::InvalidHeader, L"PNM maxval 无效", "PNM");
    if (kind == '4' || kind == '5' || kind == '6') {
        if (pos + 1u < data.size() && data[pos] == '\r' && data[pos + 1u] == '\n') {
            pos += 2u;
        } else if (pos < data.size() &&
                   (data[pos] == ' ' || data[pos] == '\t' || data[pos] == '\r' || data[pos] == '\n')) {
            ++pos;
        }
    }
    const size_t rem = data.size() - pos;
    const size_t bpc = maxval > 255u ? 2u : 1u;
    size_t minReq = 0;
    if (kind == '6') minReq = total * 3u * bpc;
    else if (kind == '5') minReq = total * bpc;
    else if (kind == '4') minReq = ((size_t(w) + 7u) / 8u) * size_t(h);
    else if (kind == '3') minReq = total * 5u;
    else if (kind == '2') minReq = total;
    else minReq = total;
    if (rem < minReq) return make_error_image(path, DecodeErrorCode::TruncatedData, L"PNM 数据被截断", "PNM");
    std::vector<uint8_t> rgba;
    if (!try_alloc_buffer(rgba, total * 4u, 255u)) return make_error_image(path, DecodeErrorCode::OutOfMemory, L"PNM 内存不足", "PNM");
    auto scale = [maxval](uint32_t v) noexcept -> uint8_t {
        return static_cast<uint8_t>(((std::min)(v, maxval) * 255u + maxval / 2u) / maxval);
    };
    if (kind == '6') {
        for (size_t i = 0; i < total; ++i) {
            const uint8_t* p = data.data() + pos + i * 3u * bpc;
            rgba[i * 4 + 0] = scale(bpc == 1 ? p[0] : read_be16(p));
            rgba[i * 4 + 1] = scale(bpc == 1 ? p[1] : read_be16(p + 2));
            rgba[i * 4 + 2] = scale(bpc == 1 ? p[2] : read_be16(p + 4));
        }
    } else if (kind == '5') {
        for (size_t i = 0; i < total; ++i) {
            const uint8_t* p = data.data() + pos + i * bpc;
            const uint8_t g = scale(bpc == 1 ? p[0] : read_be16(p));
            rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = g;
        }
    } else if (kind == '4') {
        const size_t rowBytes = (size_t(w) + 7u) / 8u;
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t c = ((data[pos + y * rowBytes + x / 8u] >> (7u - (x % 8u))) & 1u) ? 0u : 255u;
                const size_t idx = (size_t(y) * w + x) * 4u;
                rgba[idx] = rgba[idx + 1] = rgba[idx + 2] = c;
            }
        }
    } else {
        for (size_t i = 0; i < total; ++i) {
            if (kind == '3') {
                const auto r = nextToken(), g = nextToken(), b = nextToken();
                if (!r || !g || !b) return make_error_image(path, DecodeErrorCode::TruncatedData, L"PNM 数据被截断", "PNM");
                rgba[i * 4 + 0] = scale(*r);
                rgba[i * 4 + 1] = scale(*g);
                rgba[i * 4 + 2] = scale(*b);
            } else {
                const auto v = nextToken();
                if (!v) return make_error_image(path, DecodeErrorCode::TruncatedData, L"PNM 数据被截断", "PNM");
                const uint8_t g = (kind == '1') ? (*v ? 0u : 255u) : scale(*v);
                rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = g;
            }
        }
    }
    const char* lbl = (kind == '1' || kind == '4') ? "PBM" : ((kind == '2' || kind == '5') ? "PGM" : "PPM");
    return make_static_image_from_rgba(path, fileSize, lbl, "native-pnm", w, h, rgba);
}

DecodedImage decode_bmp_bytes(
    std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> data) noexcept {
    if (data.size() < 54u || data[0] != 'B' || data[1] != 'M') {
        return make_error_image(path, DecodeErrorCode::InvalidHeader, L"无效 BMP 文件头", "BMP");
    }
    const uint32_t dataOff = read_le32(data.data() + 10);
    const uint32_t hdrSize = read_le32(data.data() + 14);
    if (hdrSize < 40u || size_t(14u) + hdrSize > data.size() || dataOff < 54u) {
        return make_error_image(path, DecodeErrorCode::InvalidHeader, L"无效 BMP 信息头", "BMP");
    }
    const int32_t sw = static_cast<int32_t>(read_le32(data.data() + 18));
    const int32_t sh = static_cast<int32_t>(read_le32(data.data() + 22));
    const uint16_t planes = read_le16(data.data() + 26);
    const uint16_t bpp = read_le16(data.data() + 28);
    const uint32_t comp = read_le32(data.data() + 30);
    if (planes != 1u || sw <= 0 || sh == 0 || (bpp != 24 && bpp != 32) || (comp != 0 && comp != 3)) {
        return make_error_image(path, DecodeErrorCode::UnsupportedFormat, L"不支持的 BMP 格式", "BMP");
    }
    const uint32_t w = static_cast<uint32_t>(sw);
    const bool topDown = sh < 0;
    const uint32_t h = static_cast<uint32_t>(sh < 0 ? -int64_t(sh) : int64_t(sh));
    size_t total = 0;
    if (auto ec = validate_image_dimensions(w, h, &total); ec != DecodeErrorCode::None) {
        return make_error_image(path, ec, L"BMP 尺寸越界", "BMP");
    }
    const size_t srcStride = ((size_t(w) * bpp + 31u) / 32u) * 4u;
    if (dataOff >= data.size() || srcStride > (data.size() - dataOff) / h) {
        return make_error_image(path, DecodeErrorCode::TruncatedData, L"BMP 像素数据不足", "BMP");
    }
    std::vector<uint8_t> rgba;
    if (!try_alloc_buffer(rgba, total * 4u, 255u)) {
        return make_error_image(path, DecodeErrorCode::OutOfMemory, L"BMP 内存不足", "BMP");
    }
    const size_t step = bpp / 8u;
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t sy = topDown ? y : (h - 1u - y);
        const uint8_t* row = data.data() + dataOff + size_t(sy) * srcStride;
        uint8_t* dst = rgba.data() + size_t(y) * w * 4u;
        for (uint32_t x = 0; x < w; ++x) {
            dst[x * 4 + 0] = row[x * step + 2];
            dst[x * 4 + 1] = row[x * step + 1];
            dst[x * 4 + 2] = row[x * step + 0];
            dst[x * 4 + 3] = (bpp == 32) ? row[x * step + 3] : 255u;
        }
    }
    return make_static_image_from_rgba(path, fileSize, "BMP", "native-bmp-fallback", w, h, rgba);
}

DecodedImage decode_dds_rgb_file(std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> header) noexcept {
    // Only the first surface at full resolution is displayed.
    std::vector<uint8_t> bytes;
    DecodeErrorCode err{};
    const auto field = [&](size_t offset) { return read_le32(header.data() + offset); };
    if (header.size() < 128 || fileSize < 128 || field(0) != 0x20534444 || field(4) != 124 || field(76) != 32)
        return make_error_image(path, DecodeErrorCode::InvalidHeader, L"DDS 文件头无效", "DDS");
    const uint32_t h = field(12), w = field(16), flags = field(80), bits = field(88);
    const bool alpha = (flags & 1u) != 0;
    const bool bgr = field(92) == 0xff0000 && field(100) == 0xff;
    const bool rgb = field(92) == 0xff && field(100) == 0xff0000;
    if ((flags & 0x44u) != 0x40u || (bits != 24 && bits != 32) || (!bgr && !rgb) ||
        field(96) != 0xff00 || (alpha && (bits != 32 || field(104) != 0xff000000)))
        return make_error_image(path, DecodeErrorCode::UnsupportedFormat, L"DDS 像素格式不支持", "DDS");
    size_t count = 0;
    if (auto ec = validate_image_dimensions(w, h, &count); ec != DecodeErrorCode::None)
        return make_error_image(path, ec, L"DDS 尺寸越界", "DDS");
    const size_t step = bits / 8u, packed = w * step;
    const size_t pitch = (field(8) & 8u) ? field(20) : packed;
    if (pitch < packed || pitch > (kMaxDecodePixels * 4u) / h || pitch > (fileSize - 128u) / h)
        return make_error_image(path, DecodeErrorCode::TruncatedData, L"DDS 行距无效或数据不足", "DDS");
    const size_t required = 128u + pitch * h;
    if (!read_file_prefix(path, required, bytes, &fileSize, &err))
        return make_error_image(path, err, L"读取 DDS 失败", "DDS");
    if (bytes.size() != required || std::memcmp(header.data(), bytes.data(), 128) != 0)
        return make_error_image(path, DecodeErrorCode::TruncatedData, L"DDS 数据截断", "DDS");
    std::vector<uint8_t> rgba;
    if (!try_alloc_buffer(rgba, count * 4u, 255))
        return make_error_image(path, DecodeErrorCode::OutOfMemory, L"DDS 内存不足", "DDS");
    for (size_t y = 0; y < h; ++y) {
        const auto* src = bytes.data() + 128u + y * pitch;
        auto* dst = rgba.data() + y * w * 4u;
        for (size_t x = 0; x < w; ++x, src += step, dst += 4) {
            dst[0] = src[bgr ? 2 : 0];
            dst[1] = src[1];
            dst[2] = src[bgr ? 0 : 2];
            if (alpha) dst[3] = src[3];
        }
    }
    std::vector<uint8_t>().swap(bytes);
    return make_static_image_from_rgba(path, fileSize, "DDS", "native-dds-rgb", w, h, rgba);
}

DecodedImage decode_qoi_file(std::wstring_view path, uint64_t fileSize) noexcept {
    std::vector<uint8_t> bytes;
    DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_file_zero_lock(path, kMaxDecodePixels * 4ull + 1024ull, 0, bytes, &fileSize, nullptr, &err)) {
        return make_error_image(path, err, L"读取 QOI 文件失败", "QOI");
    }
    return decode_qoi_bytes(path, fileSize, bytes);
}

DecodedImage decode_tga_file(std::wstring_view path, uint64_t fileSize) noexcept {
    std::vector<uint8_t> bytes;
    DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_file_zero_lock(path, kMaxDecodePixels * 4ull + 65536ull, 0, bytes, &fileSize, nullptr, &err)) {
        return make_error_image(path, err, L"读取 TGA 文件失败", "TGA");
    }
    return decode_tga_bytes(path, fileSize, bytes);
}

DecodedImage decode_pnm_file(std::wstring_view path, uint64_t fileSize) noexcept {
    std::vector<uint8_t> bytes;
    DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_file_zero_lock(path, kMaxDecodePixels * 8ull + 65536ull, 0, bytes, &fileSize, nullptr, &err)) {
        return make_error_image(path, err, L"读取 PNM 文件失败", "PNM");
    }
    return decode_pnm_bytes(path, fileSize, bytes);
}

DecodedImage decode_bmp_fallback_file(std::wstring_view path, uint64_t fileSize) noexcept {
    std::vector<uint8_t> bytes;
    DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_file_zero_lock(path, kMaxDecodePixels * 4ull + 65536ull, 0, bytes, &fileSize, nullptr, &err)) {
        return make_error_image(path, err, L"读取 BMP 文件失败", "BMP");
    }
    return decode_bmp_bytes(path, fileSize, bytes);
}

} // namespace coop::viewer
