// Purpose: Implements safe allocation, zero-lock I/O and downscaling.
// Entry: decoder_common.h functions.
// Layer: L5 ui_host
// Thread: thread-safe stateless helpers.
// Ownership: RAII UniqueHandle for file descriptors; owning vectors.
// License: GPL-3.0

#include "decoder_common.h"
#include "viewer_constants.h"
#include "viewer_folder.h"

#include <coop/foundation.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <new>

#if defined(COOP_PV_HAS_ZLIB)
#include <zlib.h>
#endif

namespace coop::viewer {

bool resolve_safe_disk_path(std::wstring_view path, std::wstring& out) noexcept {
    out.clear();
    try {
        auto lp = coop::foundation::long_path(path);
        if (!lp) return false;
        const std::wstring& candidate = lp.value();
        constexpr std::wstring_view kGlobalRoot = L"\\\\?\\GLOBALROOT";
        if (candidate.size() >= kGlobalRoot.size() &&
            _wcsnicmp(candidate.c_str(), kGlobalRoot.data(), kGlobalRoot.size()) == 0) {
            return false;
        }
        out = candidate;
        return true;
    } catch (...) {
        out.clear();
        return false;
    }
}

DecodeErrorCode validate_image_dimensions(uint32_t w, uint32_t h, size_t* outPixels) noexcept {
    if (w == 0 || h == 0) return DecodeErrorCode::ZeroDimensions;
    if (w > kMaxDecodeDimension || h > kMaxDecodeDimension) return DecodeErrorCode::DimensionsTooLarge;
    const uint64_t pixels = uint64_t(w) * uint64_t(h);
    if (pixels > kMaxDecodePixels || pixels > (std::numeric_limits<size_t>::max)() / 4u) {
        return DecodeErrorCode::DimensionsTooLarge;
    }
    if (outPixels) *outPixels = static_cast<size_t>(pixels);
    return DecodeErrorCode::None;
}

bool try_alloc_buffer(std::vector<uint8_t>& out, size_t bytes, uint8_t fill) noexcept {
    try {
        out.clear();
        if (bytes == 0) return true;
        out.resize(bytes, fill);
        return true;
    } catch (const std::bad_alloc&) {
        out.clear();
        return false;
    } catch (...) {
        out.clear();
        return false;
    }
}

bool rgba_straight_to_bgra_premul(
    std::span<const uint8_t> rgba, std::vector<uint8_t>& outBgra, bool& outHasAlpha) noexcept {
    outHasAlpha = false;
    if ((rgba.size() % 4u) != 0) return false;
    if (!try_alloc_buffer(outBgra, rgba.size(), 0)) return false;
    for (size_t i = 0; i < rgba.size(); i += 4u) {
        const uint32_t r = rgba[i + 0];
        const uint32_t g = rgba[i + 1];
        const uint32_t b = rgba[i + 2];
        const uint32_t a = rgba[i + 3];
        if (a < 255u) outHasAlpha = true;
        if (a == 255u) {
            outBgra[i + 0] = static_cast<uint8_t>(b);
            outBgra[i + 1] = static_cast<uint8_t>(g);
            outBgra[i + 2] = static_cast<uint8_t>(r);
            outBgra[i + 3] = 255u;
        } else if (a == 0u) {
            outBgra[i + 0] = outBgra[i + 1] = outBgra[i + 2] = outBgra[i + 3] = 0u;
        } else {
            outBgra[i + 0] = static_cast<uint8_t>((b * a + 127u) / 255u);
            outBgra[i + 1] = static_cast<uint8_t>((g * a + 127u) / 255u);
            outBgra[i + 2] = static_cast<uint8_t>((r * a + 127u) / 255u);
            outBgra[i + 3] = static_cast<uint8_t>(a);
        }
    }
    return true;
}

bool read_file_zero_lock(
    std::wstring_view path, uint64_t maxFullBytes, size_t fallbackPrefixBytes,
    std::vector<uint8_t>& outBytes, uint64_t* outActualSize,
    bool* outTruncatedPrefix, DecodeErrorCode* outErr) noexcept {
    outBytes.clear();
    if (outActualSize) *outActualSize = 0;
    if (outTruncatedPrefix) *outTruncatedPrefix = false;
    if (outErr) *outErr = DecodeErrorCode::OpenFailed;
    try {
        std::wstring target;
        if (!resolve_safe_disk_path(path, target)) {
            if (outErr) *outErr = DecodeErrorCode::OpenFailed;
            return false;
        }
        coop::foundation::UniqueHandle hFile(CreateFileW(
            target.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!hFile) {
            const DWORD gle = GetLastError();
            if (outErr) {
                *outErr = (gle == ERROR_FILE_NOT_FOUND || gle == ERROR_PATH_NOT_FOUND)
                    ? DecodeErrorCode::FileNotFound : DecodeErrorCode::OpenFailed;
            }
            return false;
        }
        if (GetFileType(hFile.get()) != FILE_TYPE_DISK) {
            if (outErr) *outErr = DecodeErrorCode::OpenFailed;
            return false;
        }
        LARGE_INTEGER fsz{};
        if (!GetFileSizeEx(hFile.get(), &fsz) || fsz.QuadPart < 0) {
            if (outErr) *outErr = DecodeErrorCode::ReadFailed;
            return false;
        }
        const uint64_t total = static_cast<uint64_t>(fsz.QuadPart);
        if (outActualSize) *outActualSize = total;
        if (total == 0) {
            if (outErr) *outErr = DecodeErrorCode::EmptyFile;
            return false;
        }
        size_t want = 0;
        if (total <= maxFullBytes) {
            want = static_cast<size_t>(total);
        } else if (fallbackPrefixBytes > 0) {
            want = static_cast<size_t>((std::min<uint64_t>)(fallbackPrefixBytes, total));
            if (outTruncatedPrefix) *outTruncatedPrefix = true;
        } else {
            if (outErr) *outErr = DecodeErrorCode::DimensionsTooLarge;
            return false;
        }
        if (!try_alloc_buffer(outBytes, want, 0)) {
            if (outErr) *outErr = DecodeErrorCode::OutOfMemory;
            return false;
        }
        size_t off = 0;
        while (off < want) {
            const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(want - off, 1024u * 1024u));
            DWORD got = 0;
            if (!ReadFile(hFile.get(), outBytes.data() + off, chunk, &got, nullptr) || got == 0) break;
            off += got;
        }
        if (off == 0) { outBytes.clear(); if (outErr) *outErr = DecodeErrorCode::ReadFailed; return false; }
        outBytes.resize(off);
        if (outErr) *outErr = DecodeErrorCode::None;
        return true;
    } catch (...) {
        outBytes.clear();
        if (outErr) *outErr = DecodeErrorCode::ReadFailed;
        return false;
    }
}

bool read_file_prefix(
    std::wstring_view path, size_t maxBytes, std::vector<uint8_t>& outBytes,
    uint64_t* outActualSize, DecodeErrorCode* outErr) noexcept {
    return read_file_zero_lock(path, maxBytes, maxBytes, outBytes, outActualSize, nullptr, outErr);
}

bool downscale_bgra_box(
    std::span<const uint8_t> srcBgra, uint32_t srcW, uint32_t srcH, uint32_t maxSide,
    uint32_t& outW, uint32_t& outH, std::vector<uint8_t>& outDst) noexcept {
    if (srcW == 0 || srcH == 0 || maxSide == 0) return false;
    const uint64_t need = uint64_t(srcW) * uint64_t(srcH) * 4ull;
    if (srcBgra.size() < need) return false;
    const uint32_t longSide = (std::max)(srcW, srcH);
    if (longSide <= maxSide) {
        outW = srcW; outH = srcH;
        if (!try_alloc_buffer(outDst, static_cast<size_t>(need), 0)) return false;
        std::memcpy(outDst.data(), srcBgra.data(), static_cast<size_t>(need));
        return true;
    }
    const double scale = static_cast<double>(maxSide) / static_cast<double>(longSide);
    outW = std::clamp(static_cast<uint32_t>(srcW * scale), 1u, maxSide);
    outH = std::clamp(static_cast<uint32_t>(srcH * scale), 1u, maxSide);
    if (!try_alloc_buffer(outDst, size_t(outW) * size_t(outH) * 4u, 0)) return false;
    for (uint32_t dy = 0; dy < outH; ++dy) {
        const size_t sy0 = static_cast<size_t>((uint64_t(dy) * srcH) / outH);
        const size_t sy1 = (std::max)(sy0 + 1u, static_cast<size_t>(std::min<uint64_t>(srcH, (uint64_t(dy + 1) * srcH + outH - 1) / outH)));
        for (uint32_t dx = 0; dx < outW; ++dx) {
            const size_t sx0 = static_cast<size_t>((uint64_t(dx) * srcW) / outW);
            const size_t sx1 = (std::max)(sx0 + 1u, static_cast<size_t>(std::min<uint64_t>(srcW, (uint64_t(dx + 1) * srcW + outW - 1) / outW)));
            uint64_t sb = 0, sg = 0, sr = 0, sa = 0, cnt = 0;
            for (size_t sy = sy0; sy < sy1; ++sy) {
                for (size_t sx = sx0; sx < sx1; ++sx) {
                    const size_t i = (sy * srcW + sx) * 4u;
                    sb += srcBgra[i]; sg += srcBgra[i + 1]; sr += srcBgra[i + 2]; sa += srcBgra[i + 3]; ++cnt;
                }
            }
            const size_t oi = (size_t(dy) * outW + dx) * 4u;
            if (cnt > 0) {
                outDst[oi] = static_cast<uint8_t>((sb + cnt / 2) / cnt);
                outDst[oi + 1] = static_cast<uint8_t>((sg + cnt / 2) / cnt);
                outDst[oi + 2] = static_cast<uint8_t>((sr + cnt / 2) / cnt);
                outDst[oi + 3] = static_cast<uint8_t>((sa + cnt / 2) / cnt);
            }
        }
    }
    return true;
}

ThumbnailBitmap make_thumbnail_from_bgra(
    std::span<const uint8_t> srcBgra, uint32_t srcW, uint32_t srcH, uint32_t maxSide) noexcept {
    ThumbnailBitmap tb;
    tb.origWidth = srcW; tb.origHeight = srcH;
    (void)downscale_bgra_box(srcBgra, srcW, srcH, maxSide, tb.width, tb.height, tb.bgraPremul);
    return tb;
}

DecodedImage make_static_image_from_rgba(
    std::wstring_view path, uint64_t fileSize, std::string_view formatLabel,
    std::string_view decoderUsed, uint32_t w, uint32_t h, std::span<const uint8_t> rgba) noexcept {
    DecodedImage img;
    if (auto ec = validate_image_dimensions(w, h); ec != DecodeErrorCode::None) {
        return make_error_image(path, ec, L"", std::string(formatLabel));
    }
    std::vector<uint8_t> bgra;
    bool hasAlpha = false;
    if (!rgba_straight_to_bgra_premul(rgba, bgra, hasAlpha)) {
        return make_error_image(path, DecodeErrorCode::OutOfMemory, L"", std::string(formatLabel));
    }
    try {
        img.path = std::wstring(path);
        img.formatLabel = std::string(formatLabel);
        img.decoderUsed = std::string(decoderUsed);
        img.fileSizeBytes = fileSize;
        img.width = w; img.height = h; img.hasAlpha = hasAlpha;
        img.frames.push_back(ImageFrame{w, h, 0u, std::move(bgra)});
        img.exif.push_back({L"格式", utf8_to_wide(formatLabel)});
        img.exif.push_back({L"尺寸", std::to_wstring(w) + L" × " + std::to_wstring(h)});
        img.exif.push_back({L"透明通道", hasAlpha ? L"是" : L"否"});
        img.exif.push_back({L"解码器", utf8_to_wide(decoderUsed)});
    } catch (...) {
        return make_error_image(path, DecodeErrorCode::OutOfMemory);
    }
    return img;
}

DecodedImage make_error_image(
    std::wstring_view path, DecodeErrorCode code, std::wstring detail, std::string formatLabel) noexcept {
    DecodedImage img;
    try {
        img.path = std::wstring(path);
        img.error = code;
        img.errorDetail = std::move(detail);
        img.formatLabel = std::move(formatLabel);
    } catch (...) {
        img.error = code;
    }
    return img;
}

static bool contains_ci(std::span<const uint8_t> hay, std::string_view needle) noexcept {
    if (needle.empty() || hay.size() < needle.size()) return false;
    auto lc = [](uint8_t c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<uint8_t>(c + 32) : c; };
    for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        size_t j = 0;
        for (; j < needle.size(); ++j) {
            if (lc(hay[i + j]) != lc(static_cast<uint8_t>(needle[j]))) break;
        }
        if (j == needle.size()) return true;
    }
    return false;
}

bool has_xmp_gpano_marker(std::span<const uint8_t> bytes) noexcept {
    if (bytes.size() < 24) return false;
    if (contains_ci(bytes, "gpano:projectiontype") && contains_ci(bytes, "equirectangular")) return true;
    if (contains_ci(bytes, "gpano:usepanoramaviewer") &&
        (contains_ci(bytes, "usepanoramaviewer=\"true\"") || contains_ci(bytes, "usepanoramaviewer='true'") ||
         contains_ci(bytes, "usepanoramaviewer>true<") || contains_ci(bytes, "usepanoramaviewer=\"1\""))) {
        return true;
    }
    return false;
}

PanoramaKind detect_panorama(std::wstring_view path, uint32_t width, uint32_t height) noexcept {
    if (width == 0 || height == 0) return PanoramaKind::None;
    std::vector<uint8_t> head;
    if (read_file_prefix(path, 128u * 1024u, head) && has_xmp_gpano_marker(head)) {
        return PanoramaKind::EquirectangularXmp;
    }
    const double ratio = static_cast<double>(width) / static_cast<double>(height);
    if (width >= 1024u && height >= 512u && ratio >= 1.97 && ratio <= 2.03) {
        return PanoramaKind::EquirectangularAspect;
    }
    return PanoramaKind::None;
}

bool has_zlib_support() noexcept {
#if defined(COOP_PV_HAS_ZLIB)
    return true;
#else
    return false;
#endif
}

bool inflate_bounded(
    std::span<const uint8_t> src, size_t maxOutBytes, bool gzipMode,
    std::vector<uint8_t>& out, size_t exactExpected) noexcept {
    out.clear();
#if defined(COOP_PV_HAS_ZLIB)
    if (src.empty() || maxOutBytes == 0) return false;
    z_stream strm{};
    const int wbits = gzipMode ? (15 + 16) : 15;
    if (inflateInit2(&strm, wbits) != Z_OK) return false;
    struct StreamGuard {
        z_stream* s;
        ~StreamGuard() { inflateEnd(s); }
    } guard{&strm};

    strm.next_in = const_cast<Bytef*>(src.data());
    strm.avail_in = static_cast<uInt>((std::min<size_t>)(src.size(), 0x40000000u));
    const size_t est = src.size() <= maxOutBytes / 4u ? (std::max<size_t>)(4096u, src.size() * 4u) : maxOutBytes;
    const size_t initial = exactExpected > 0 && exactExpected <= maxOutBytes
        ? exactExpected : (std::min<size_t>)(maxOutBytes, est);
    if (!try_alloc_buffer(out, initial, 0)) return false;

    size_t produced = 0;
    size_t consumed = strm.avail_in;
    for (;;) {
        if (produced >= out.size()) {
            if (out.size() >= maxOutBytes) { out.clear(); return false; }
            const size_t nextCap = (std::min<size_t>)(maxOutBytes, out.size() <= maxOutBytes / 2u ? out.size() * 2u : maxOutBytes);
            try { out.resize(nextCap); } catch (...) { out.clear(); return false; }
        }
        strm.next_out = out.data() + produced;
        const size_t room = out.size() - produced;
        strm.avail_out = static_cast<uInt>((std::min<size_t>)(room, 0x40000000u));
        const uInt prevIn = strm.avail_in;
        const uInt prevOut = strm.avail_out;
        const int rc = inflate(&strm, Z_NO_FLUSH);
        produced += static_cast<size_t>(prevOut - strm.avail_out);
        if (rc == Z_STREAM_END) {
            out.resize(produced);
            return true;
        }
        if (rc == Z_OK) {
            if (strm.avail_in == 0 && consumed < src.size()) {
                const size_t more = (std::min<size_t>)(src.size() - consumed, 0x40000000u);
                strm.next_in = const_cast<Bytef*>(src.data() + consumed);
                strm.avail_in = static_cast<uInt>(more);
                consumed += more;
                continue;
            }
            if (prevIn == strm.avail_in && prevOut == strm.avail_out) { out.clear(); return false; }
            continue;
        }
        out.clear();
        return false;
    }
#else
    (void)src; (void)maxOutBytes; (void)gzipMode; (void)exactExpected;
    return false;
#endif
}

} // namespace coop::viewer
