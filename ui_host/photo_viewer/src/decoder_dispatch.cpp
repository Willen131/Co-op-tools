// Purpose: Polymorphic decode dispatch, thumbnail and clipboard export.
// Entry: decoder_dispatch.h functions.
// Layer: L5 ui_host
// Thread: decode_* worker-safe; copy_frame_to_clipboard UI-thread.
// Ownership: RAII GlobalAlloc/CloseClipboard/UniqueHandle.
// License: GPL-3.0

#include "decoder_dispatch.h"
#include "decoder_anim.h"
#include "decoder_common.h"
#include "decoder_extra.h"
#include "decoder_psd.h"
#include "decoder_wic.h"
#include "viewer_constants.h"
#include "viewer_folder.h"
#include "viewer_file_io.h"

#include <coop/foundation.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

namespace coop::viewer {
namespace {

enum class Sniffed { Gif, WebP, Apng, Svg, Psd, Qoi, Tga, Pnm, DdsRgb, WicNative };

Sniffed sniff_format(std::wstring_view path, const std::vector<uint8_t>& h) noexcept {
    // Keep FourCC textures (including DXT and DX10) on the WIC path.
    if (h.size() >= 128 && std::memcmp(h.data(), "DDS ", 4) == 0 &&
        (read_le32(h.data() + 80) & 0x44u) == 0x40u) return Sniffed::DdsRgb;
    if (h.size() >= 6u && (std::memcmp(h.data(), "GIF87a", 6) == 0 || std::memcmp(h.data(), "GIF89a", 6) == 0)) return Sniffed::Gif;
    if (h.size() >= 12u && std::memcmp(h.data(), "RIFF", 4) == 0 && std::memcmp(h.data() + 8, "WEBP", 4) == 0) return Sniffed::WebP;
    if (h.size() >= 4u && std::memcmp(h.data(), "8BPS", 4) == 0) return Sniffed::Psd;
    if (h.size() >= 4u && std::memcmp(h.data(), "qoif", 4) == 0) return Sniffed::Qoi;
    static constexpr uint8_t kPng[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (h.size() >= 8u && std::memcmp(h.data(), kPng, 8) == 0) {
        return is_animated_png_file(path) ? Sniffed::Apng : Sniffed::WicNative;
    }
    if (h.size() >= 3u && h[0] == 'P' && h[1] >= '1' && h[1] <= '6' &&
        (h[2] == ' ' || h[2] == '\t' || h[2] == '\r' || h[2] == '\n')) return Sniffed::Pnm;
    const auto ext = file_extension_lower(path);
    if (ext == L"svg" || ext == L"svgz") return Sniffed::Svg;
    if (ext == L"psd" || ext == L"psb") return Sniffed::Psd;
    if (ext == L"gif") return Sniffed::Gif;
    if (ext == L"webp") return Sniffed::WebP;
    if (ext == L"apng") return Sniffed::Apng;
    if (ext == L"qoi") return Sniffed::Qoi;
    if (ext == L"tga") return Sniffed::Tga;
    if (ext == L"ppm" || ext == L"pgm" || ext == L"pbm") return Sniffed::Pnm;
    return Sniffed::WicNative;
}

} // namespace

std::optional<FileStamp> probe_file_stamp(std::wstring_view path) noexcept try {
    if (path.empty() || path.find(L'\0') != std::wstring_view::npos) return std::nullopt;
    const std::wstring name(path);
    const coop::foundation::UniqueHandle file(CreateFileW(name.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!file || GetFileType(file.get()) != FILE_TYPE_DISK) return std::nullopt;

    FILE_BASIC_INFO basic{};
    FILE_STANDARD_INFO standard{};
    FILE_ID_INFO identity{};
    if (!GetFileInformationByHandleEx(file.get(), FileBasicInfo, &basic, sizeof(basic)) ||
        (basic.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        !GetFileInformationByHandleEx(file.get(), FileStandardInfo, &standard, sizeof(standard)) ||
        standard.Directory || standard.DeletePending || standard.EndOfFile.QuadPart < 0 ||
        !GetFileInformationByHandleEx(file.get(), FileIdInfo, &identity, sizeof(identity))) {
        return std::nullopt;
    }

    FileStamp stamp{};
    stamp.volumeSerial = identity.VolumeSerialNumber;
    std::memcpy(stamp.fileId.data(), identity.FileId.Identifier, stamp.fileId.size());
    if (std::all_of(stamp.fileId.begin(), stamp.fileId.end(), [](uint8_t b) { return b == 0; }))
        return std::nullopt;
    stamp.size = static_cast<uint64_t>(standard.EndOfFile.QuadPart);
    stamp.lastWrite = basic.LastWriteTime.QuadPart;
    return stamp;
} catch (...) {
    return std::nullopt;
}

DecodedImage decode_image_file(std::wstring_view path, bool allowShellFallback) noexcept {
    const auto before = probe_file_stamp(path);
    std::vector<uint8_t> head;
    uint64_t fileSize = 0;
    DecodeErrorCode err = DecodeErrorCode::None;
    if (!read_file_prefix(path, 128u, head, &fileSize, &err)) {
        return make_error_image(path, err, err == DecodeErrorCode::EmptyFile ? L"文件为空 (0 字节)" : L"无法打开文件");
    }
    DecodedImage img;
    switch (sniff_format(path, head)) {
        case Sniffed::Gif:
            img = decode_gif_file(path, fileSize);
            if (!img.ok()) img = decode_wic_file(path, fileSize, allowShellFallback);
            break;
        case Sniffed::WebP:
            img = decode_webp_file(path, fileSize);
            break;
        case Sniffed::Apng:
            img = decode_apng_file(path, fileSize);
            break;
        case Sniffed::Svg:
            img = decode_svg_file(path, fileSize);
            break;
        case Sniffed::Psd:
            img = decode_psd_file(path, fileSize, allowShellFallback);
            break;
        case Sniffed::Qoi:
            img = decode_qoi_file(path, fileSize);
            break;
        case Sniffed::Tga:
            img = decode_tga_file(path, fileSize);
            break;
        case Sniffed::Pnm:
            img = decode_pnm_file(path, fileSize);
            break;
        case Sniffed::DdsRgb:
            img = decode_dds_rgb_file(path, fileSize, head);
            if (img.error == DecodeErrorCode::UnsupportedFormat)
                img = decode_wic_file(path, fileSize, allowShellFallback);
            break;
        case Sniffed::WicNative:
            img = decode_wic_file(path, fileSize, allowShellFallback);
            break;
    }
    if (img.ok()) {
        // An image can still be displayed when stat information is unavailable,
        // but an unidentified or changed disk file is not safe to recycle.
        if (before && before->size == fileSize && probe_file_stamp(path) == before)
            img.fileStamp = before;
        img.panoramaKind = detect_panorama(path, img.width, img.height);
        if (is_panorama(img.panoramaKind)) img.exif.push_back({L"全景", L"检测到 360° 等距柱状全景（按 P 切换）"});
    }
    return img;
}

bool decode_thumbnail(std::wstring_view path, uint32_t maxSide, ThumbnailBitmap& outThumb) noexcept {
    std::vector<uint8_t> head;
    if (!read_file_prefix(path, 128u, head)) return false;
    const auto fmt = sniff_format(path, head);
    if (fmt == Sniffed::Svg) return decode_svg_thumbnail(path, maxSide, outThumb);
    if (fmt == Sniffed::WicNative || fmt == Sniffed::Gif || fmt == Sniffed::WebP || fmt == Sniffed::Apng) {
        if (decode_wic_thumbnail(path, maxSide, outThumb)) return true;
    }
    auto full = decode_image_file(path, false);
    if (!full.ok()) return false;
    outThumb = make_thumbnail_from_bgra(full.frames[0].bgraPremul, full.frames[0].width, full.frames[0].height, maxSide);
    return !outThumb.bgraPremul.empty();
}

bool copy_frame_to_clipboard(HWND hwnd, const ImageFrame& frame) noexcept {
    size_t pixels = 0;
    if (validate_image_dimensions(frame.width, frame.height, &pixels) != DecodeErrorCode::None ||
        frame.bgraPremul.size() < pixels * 4u) return false;
    const size_t pixelBytes = pixels * 4u;
    if (pixelBytes > (std::numeric_limits<size_t>::max)() - sizeof(BITMAPINFOHEADER)) return false;
    const size_t total = sizeof(BITMAPINFOHEADER) + pixelBytes;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, total);
    if (!mem) return false;
    void* locked = GlobalLock(mem);
    if (!locked) { GlobalFree(mem); return false; }
    auto* bi = static_cast<BITMAPINFOHEADER*>(locked);
    std::memset(bi, 0, sizeof(*bi));
    bi->biSize = sizeof(BITMAPINFOHEADER);
    bi->biWidth = static_cast<LONG>(frame.width);
    bi->biHeight = static_cast<LONG>(frame.height);
    bi->biPlanes = 1;
    bi->biBitCount = 32;
    bi->biCompression = BI_RGB;
    auto* dst = static_cast<uint8_t*>(locked) + sizeof(BITMAPINFOHEADER);
    const size_t rowBytes = size_t(frame.width) * 4u;
    for (uint32_t y = 0; y < frame.height; ++y) {
        std::memcpy(dst + size_t(frame.height - 1u - y) * rowBytes, frame.bgraPremul.data() + size_t(y) * rowBytes, rowBytes);
    }
    GlobalUnlock(mem);
    if (!OpenClipboard(hwnd)) { GlobalFree(mem); return false; }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_DIB, mem) != nullptr;
    CloseClipboard();
    if (!ok) GlobalFree(mem);
    return ok;
}

} // namespace coop::viewer
