// Purpose: Thread-local WIC factory, EXIF parser and missing-codec fallback.
// Entry: decoder_wic.h functions.
// Layer: L5 ui_host
// Thread: thread-local COM/WIC lifecycle; releases COM before CoUninitialize.
// Ownership: 100% Microsoft::WRL::ComPtr and RAII PROPVARIANT/HBITMAP guards.
// License: GPL-3.0

#include "decoder_wic.h"
#include "decoder_common.h"
#include "decoder_extra.h"
#include "viewer_constants.h"
#include "viewer_folder.h"
#include "viewer_file_io.h"

#include <coop/foundation.h>
#include <aclapi.h>
#include <objbase.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <limits>
#include <memory>
#include <vector>

namespace coop::viewer {
namespace {

using Microsoft::WRL::ComPtr;

struct PropVarGuard {
    PROPVARIANT pv{};
    PropVarGuard() { PropVariantInit(&pv); }
    ~PropVarGuard() { PropVariantClear(&pv); }
    PropVarGuard(const PropVarGuard&) = delete;
    PropVarGuard& operator=(const PropVarGuard&) = delete;
};

struct HBitmapGuard {
    HBITMAP h = nullptr;
    HBitmapGuard() = default;
    ~HBitmapGuard() { if (h) DeleteObject(h); }
    HBitmapGuard(const HBitmapGuard&) = delete;
    HBitmapGuard& operator=(const HBitmapGuard&) = delete;
};

struct WicThreadContext;
thread_local WicThreadContext* gWicThreadCtx = nullptr;

struct WicThreadContext {
    // Declare COM guard before ComPtr so factory releases prior to CoUninitialize.
    ScopedComApartment com;
    ComPtr<IWICImagingFactory> factory;
    WicThreadContext() noexcept { gWicThreadCtx = this; }
    ~WicThreadContext() noexcept {
        factory.Reset();
        if (gWicThreadCtx == this) gWicThreadCtx = nullptr;
    }
    IWICImagingFactory* get() noexcept {
        if (!factory && com.inited) {
            (void)CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&factory));
        }
        return factory.Get();
    }
    void reset() noexcept { factory.Reset(); }
};

bool query_prop(IWICMetadataQueryReader* reader, const wchar_t* const* queries, size_t count, PropVarGuard& out) noexcept {
    if (!reader) return false;
    for (size_t i = 0; i < count; ++i) {
        PropVariantClear(&out.pv);
        if (SUCCEEDED(reader->GetMetadataByName(queries[i], &out.pv)) && out.pv.vt != VT_EMPTY) {
            return true;
        }
    }
    return false;
}

std::wstring prop_to_wstring(const PROPVARIANT& pv) {
    std::wstring s;
    if (pv.vt == VT_LPWSTR && pv.pwszVal) s = pv.pwszVal;
    else if (pv.vt == VT_LPSTR && pv.pszVal) s = utf8_to_wide(pv.pszVal);
    else if (pv.vt == VT_BSTR && pv.bstrVal) s = pv.bstrVal;
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\0' || s.back() == L'\t')) s.pop_back();
    size_t start = 0;
    while (start < s.size() && (s[start] == L' ' || s[start] == L'\t')) ++start;
    return start > 0 ? s.substr(start) : s;
}

bool prop_to_double(const PROPVARIANT& pv, double& out) noexcept {
    if (pv.vt == VT_UI8) {
        const uint64_t raw = pv.uhVal.QuadPart;
        const double num = static_cast<double>(raw & 0xFFFFFFFFu);
        const double den = static_cast<double>((raw >> 32) & 0xFFFFFFFFu);
        out = den > 0.0 ? (num / den) : num;
        return std::isfinite(out);
    }
    if (pv.vt == VT_R8) { out = pv.dblVal; return std::isfinite(out); }
    if (pv.vt == VT_R4) { out = pv.fltVal; return std::isfinite(out); }
    if (pv.vt == VT_UI4) { out = pv.ulVal; return true; }
    if (pv.vt == VT_UI2) { out = pv.uiVal; return true; }
    return false;
}

} // namespace

namespace {

uint16_t read_exif_orientation(IWICBitmapFrameDecode* frame) noexcept {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader)) || !reader) return 1u;
    static constexpr const wchar_t* kQ[] = {
        L"/app1/ifd/{ushort=274}", L"app1/ifd/{ushort=274}", L"/ifd/{ushort=274}", L"System.Photo.Orientation"
    };
    PropVarGuard pv;
    if (query_prop(reader.Get(), kQ, std::size(kQ), pv)) {
        if (pv.pv.vt == VT_UI2 && pv.pv.uiVal >= 1 && pv.pv.uiVal <= 8) return pv.pv.uiVal;
        if (pv.pv.vt == VT_UI4 && pv.pv.ulVal >= 1 && pv.pv.ulVal <= 8) return static_cast<uint16_t>(pv.pv.ulVal);
    }
    return 1u;
}

WICBitmapTransformOptions orientation_to_transform(uint16_t o) noexcept {
    switch (o) {
        case 2: return WICBitmapTransformFlipHorizontal;
        case 3: return WICBitmapTransformRotate180;
        case 4: return WICBitmapTransformFlipVertical;
        case 5: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
        case 6: return WICBitmapTransformRotate90;
        case 7: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
        case 8: return WICBitmapTransformRotate270;
        default: return WICBitmapTransformRotate0;
    }
}

void read_camera_exif(IWICBitmapFrameDecode* frame, std::vector<ExifEntry>& out) noexcept {
    try {
        ComPtr<IWICMetadataQueryReader> reader;
        if (FAILED(frame->GetMetadataQueryReader(&reader)) || !reader) return;
        PropVarGuard pv;
        static constexpr const wchar_t* kMake[] = {L"System.Photo.CameraManufacturer", L"/app1/ifd/{ushort=271}", L"/ifd/{ushort=271}"};
        static constexpr const wchar_t* kModel[] = {L"System.Photo.CameraModel", L"/app1/ifd/{ushort=272}", L"/ifd/{ushort=272}"};
        std::wstring mk, md;
        if (query_prop(reader.Get(), kMake, std::size(kMake), pv)) mk = prop_to_wstring(pv.pv);
        if (query_prop(reader.Get(), kModel, std::size(kModel), pv)) md = prop_to_wstring(pv.pv);
        if (!md.empty() || !mk.empty()) {
            out.push_back({L"相机", (!mk.empty() && !md.empty() && md.find(mk) == std::wstring::npos) ? (mk + L" " + md) : (!md.empty() ? md : mk)});
        }
        static constexpr const wchar_t* kLens[] = {L"System.Photo.LensModel", L"/app1/ifd/exif/{ushort=42036}", L"/ifd/exif/{ushort=42036}"};
        if (query_prop(reader.Get(), kLens, std::size(kLens), pv)) {
            if (auto s = prop_to_wstring(pv.pv); !s.empty()) out.push_back({L"镜头", std::move(s)});
        }
        static constexpr const wchar_t* kDate[] = {L"/app1/ifd/exif/{ushort=36867}", L"/ifd/exif/{ushort=36867}", L"/app1/ifd/{ushort=306}", L"System.Photo.DateTaken"};
        if (query_prop(reader.Get(), kDate, std::size(kDate), pv)) {
            if (auto s = prop_to_wstring(pv.pv); !s.empty()) out.push_back({L"拍摄时间", std::move(s)});
        }
        std::wstring exp;
        double val = 0.0;
        static constexpr const wchar_t* kFn[] = {L"/app1/ifd/exif/{ushort=33437}", L"/ifd/exif/{ushort=33437}", L"System.Photo.FNumber"};
        if (query_prop(reader.Get(), kFn, std::size(kFn), pv) && prop_to_double(pv.pv, val) && val > 0.1 && val < 128.0) {
            wchar_t buf[32]{}; std::swprintf(buf, 32, L"f/%.1f", val); exp += buf;
        }
        static constexpr const wchar_t* kEt[] = {L"/app1/ifd/exif/{ushort=33434}", L"/ifd/exif/{ushort=33434}", L"System.Photo.ExposureTime"};
        if (query_prop(reader.Get(), kEt, std::size(kEt), pv) && prop_to_double(pv.pv, val) && val > 0.0) {
            wchar_t buf[32]{};
            if (val < 0.5) std::swprintf(buf, 32, L"1/%us", static_cast<unsigned>(std::lround(1.0 / val)));
            else std::swprintf(buf, 32, L"%.1fs", val);
            if (!exp.empty()) exp += L" · ";
            exp += buf;
        }
        static constexpr const wchar_t* kIso[] = {L"/app1/ifd/exif/{ushort=34855}", L"/ifd/exif/{ushort=34855}", L"System.Photo.ISOSpeed"};
        if (query_prop(reader.Get(), kIso, std::size(kIso), pv) && prop_to_double(pv.pv, val) && val >= 10.0 && val <= 1000000.0) {
            if (!exp.empty()) exp += L" · ";
            exp += L"ISO " + std::to_wstring(static_cast<uint32_t>(std::lround(val)));
        }
        if (!exp.empty()) out.push_back({L"曝光", std::move(exp)});
        static constexpr const wchar_t* kFl[] = {L"/app1/ifd/exif/{ushort=37386}", L"/ifd/exif/{ushort=37386}", L"System.Photo.FocalLength"};
        if (query_prop(reader.Get(), kFl, std::size(kFl), pv) && prop_to_double(pv.pv, val) && val > 0.5 && val < 5000.0) {
            wchar_t buf[32]{}; std::swprintf(buf, 32, L"%.1f mm", val); out.push_back({L"焦距", buf});
        }
    } catch (...) {}
}

DecodedImage decode_from_wic_decoder(
    IWICImagingFactory* factory, IWICBitmapDecoder* decoder,
    std::wstring_view path, uint64_t fileSize, std::string_view fmtLabel) noexcept {
    UINT frameCount = 1;
    (void)decoder->GetFrameCount(&frameCount);
    if (frameCount == 0) frameCount = 1;
    UINT bestIdx = 0;
    if (frameCount > 1 && (fmtLabel == "ICO" || fmtLabel == "CUR")) {
        uint64_t bestArea = 0;
        const UINT capped = (std::min<UINT>)(frameCount, 256u);
        for (UINT i = 0; i < capped; ++i) {
            ComPtr<IWICBitmapFrameDecode> f;
            UINT fw = 0, fh = 0;
            if (SUCCEEDED(decoder->GetFrame(i, &f)) && f && SUCCEEDED(f->GetSize(&fw, &fh)) &&
                validate_image_dimensions(fw, fh) == DecodeErrorCode::None) {
                const uint64_t area = uint64_t(fw) * uint64_t(fh);
                if (area >= bestArea) { bestArea = area; bestIdx = i; }
            }
        }
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(bestIdx, &frame)) || !frame) {
        return make_error_image(path, DecodeErrorCode::NoValidFrames, L"WIC 未找到可用图像帧", std::string(fmtLabel));
    }
    UINT rawW = 0, rawH = 0;
    if (FAILED(frame->GetSize(&rawW, &rawH))) {
        return make_error_image(path, DecodeErrorCode::WicFailed, L"读取尺寸失败", std::string(fmtLabel));
    }
    if (auto ec = validate_image_dimensions(rawW, rawH); ec != DecodeErrorCode::None) {
        return make_error_image(path, ec, L"图像尺寸超出安全上限", std::string(fmtLabel));
    }
    const uint16_t orientation = read_exif_orientation(frame.Get());
    ComPtr<IWICBitmapSource> src = frame;
    if (const auto opt = orientation_to_transform(orientation); opt != WICBitmapTransformRotate0) {
        ComPtr<IWICBitmapFlipRotator> rot;
        if (SUCCEEDED(factory->CreateBitmapFlipRotator(&rot)) && rot && SUCCEEDED(rot->Initialize(frame.Get(), opt))) {
            src = rot;
        }
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv)) || !conv ||
        FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return make_error_image(path, DecodeErrorCode::WicFailed, L"WIC 像素格式转换失败", std::string(fmtLabel));
    }
    UINT w = 0, h = 0;
    if (FAILED(conv->GetSize(&w, &h))) return make_error_image(path, DecodeErrorCode::WicFailed, L"读取尺寸失败", std::string(fmtLabel));
    size_t totalPixels = 0;
    if (auto ec = validate_image_dimensions(w, h, &totalPixels); ec != DecodeErrorCode::None) {
        return make_error_image(path, ec, L"图像尺寸超出安全上限", std::string(fmtLabel));
    }
    std::vector<uint8_t> pixels;
    if (!try_alloc_buffer(pixels, totalPixels * 4u, 0)) {
        return make_error_image(path, DecodeErrorCode::OutOfMemory, L"像素缓冲内存不足", std::string(fmtLabel));
    }
    if (uint64_t(w) * 4ull > (std::numeric_limits<UINT>::max)() ||
        pixels.size() > (std::numeric_limits<UINT>::max)() ||
        FAILED(conv->CopyPixels(nullptr, w * 4u, static_cast<UINT>(pixels.size()), pixels.data()))) {
        return make_error_image(path, DecodeErrorCode::WicFailed, L"WIC 解码像素数据失败", std::string(fmtLabel));
    }
    bool hasAlpha = false;
    for (size_t i = 3; i < pixels.size(); i += 4u) { if (pixels[i] < 255u) { hasAlpha = true; break; } }
    double dx = 0.0, dy = 0.0;
    const float dpi = SUCCEEDED(frame->GetResolution(&dx, &dy)) && std::isfinite((std::max)(dx, dy)) && (std::max)(dx, dy) > 1.0
        ? static_cast<float>((std::max)(dx, dy)) : 0.0f;
    DecodedImage img;
    try {
        img.path = std::wstring(path);
        img.formatLabel = std::string(fmtLabel);
        img.decoderUsed = "wic";
        img.fileSizeBytes = fileSize;
        img.width = w; img.height = h; img.hasAlpha = hasAlpha; img.sourceDpi = dpi;
        img.frames.push_back(ImageFrame{w, h, 0u, std::move(pixels)});
        img.exif.push_back({L"格式", utf8_to_wide(fmtLabel)});
        img.exif.push_back({L"尺寸", std::to_wstring(w) + L" × " + std::to_wstring(h)});
        img.exif.push_back({L"透明通道", hasAlpha ? L"是" : L"否"});
        if (frameCount > 1) img.exif.push_back({L"多帧", std::to_wstring(frameCount) + L" 帧"});
        if (orientation != 1) img.exif.push_back({L"EXIF 方向", std::to_wstring(orientation) + L"（已自动校正）"});
        read_camera_exif(frame.Get(), img.exif);
    } catch (...) { return make_error_image(path, DecodeErrorCode::OutOfMemory); }
    return img;
}

} // namespace

IWICImagingFactory* thread_wic_factory() noexcept {
    thread_local WicThreadContext ctx;
    return ctx.get();
}

void release_thread_wic_factory() noexcept {
    if (gWicThreadCtx) gWicThreadCtx->reset();
}

bool is_wic_missing_codec_hr(long hr) noexcept {
    const HRESULT h = static_cast<HRESULT>(hr);
    return h == WINCODEC_ERR_COMPONENTNOTFOUND ||
           h == WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT ||
           h == WINCODEC_ERR_UNSUPPORTEDVERSION ||
           h == WINCODEC_ERR_CODECNOTHUMBNAIL ||
           h == WINCODEC_ERR_WRONGSTATE ||
           h == WINCODEC_ERR_BADHEADER ||
           h == WINCODEC_ERR_BADIMAGE ||
           h == WINCODEC_ERR_UNKNOWNIMAGEFORMAT ||
           h == REGDB_E_CLASSNOTREG;
}

DecodedImage decode_wic_bytes(
    std::wstring_view path, std::span<const uint8_t> bytes, std::string_view formatHint) noexcept {
    if (bytes.empty()) return make_error_image(path, DecodeErrorCode::EmptyFile, L"空图像数据", std::string(formatHint));
    if (bytes.size() > (std::numeric_limits<DWORD>::max)()) {
        return make_error_image(path, DecodeErrorCode::DimensionsTooLarge, L"图像数据超出内存流上限", std::string(formatHint));
    }
    IWICImagingFactory* factory = thread_wic_factory();
    if (!factory) return make_error_image(path, DecodeErrorCode::MissingCodec, L"WIC 工厂不可用", std::string(formatHint));
    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream)) || !stream ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())))) {
        return make_error_image(path, DecodeErrorCode::WicFailed, L"创建内存流失败", std::string(formatHint));
    }
    ComPtr<IWICBitmapDecoder> decoder;
    const HRESULT hr = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || !decoder) {
        return make_error_image(path, is_wic_missing_codec_hr(hr) ? DecodeErrorCode::MissingCodec : DecodeErrorCode::WicFailed,
                                L"WIC 内存解码失败", std::string(formatHint));
    }
    return decode_from_wic_decoder(factory, decoder.Get(), path, bytes.size(), formatHint.empty() ? "IMAGE" : formatHint);
}

DecodedImage decode_embedded_jpeg_fallback(
    std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> fileBytes,
    std::string_view formatLabel) noexcept {
    // Scan bounded prefix for embedded EXIF/RAW JPEG preview (FF D8 FF ... FF D9).
    DecodedImage best;
    uint64_t bestArea = 0;
    const size_t limit = (std::min<size_t>)(fileBytes.size(), 16u * 1024u * 1024u);
    size_t pos = 0;
    int tries = 0;
    while (pos + 16u < limit && tries < 6) {
        size_t soi = limit;
        for (size_t i = pos; i + 3u < limit; ++i) {
            if (fileBytes[i] == 0xFF && fileBytes[i + 1] == 0xD8 && fileBytes[i + 2] == 0xFF &&
                ((fileBytes[i + 3] & 0xF0) == 0xE0 || fileBytes[i + 3] == 0xDB || fileBytes[i + 3] == 0xC0 ||
                 fileBytes[i + 3] == 0xC2 || fileBytes[i + 3] == 0xC4 || fileBytes[i + 3] == 0xFE)) {
                soi = i;
                break;
            }
        }
        if (soi >= limit) break;
        // A preview may contain an EXIF thumbnail, or precede a larger preview.
        // Bound every scan, even when the candidate has no end marker.
        ++tries;
        pos = soi + 3u;
        size_t eoi = 0;
        const size_t searchEnd = (std::min<size_t>)(limit, soi + 8u * 1024u * 1024u);
        for (size_t i = soi + 4u; i + 1u < searchEnd; ++i) {
            if (fileBytes[i] == 0xFF && fileBytes[i + 1] == 0xD9) { eoi = i + 2u; }
        }
        if (eoi > soi + 64u) {
            auto cand = decode_wic_bytes(path, fileBytes.subspan(soi, eoi - soi), formatLabel);
            if (cand.ok()) {
                const uint64_t area = uint64_t(cand.width) * uint64_t(cand.height);
                if (area > bestArea) {
                    bestArea = area;
                    best = std::move(cand);
                    best.fileSizeBytes = fileSize;
                    best.isSnapshotFallback = true;
                    best.decoderUsed = "embedded-jpeg-fallback";
                    best.exif.push_back({L"回退模式", L"内嵌 JPEG 预览（系统缺少原生解码器）"});
                }
            }
        }
    }
    return best;
}

DecodedImage decode_shell_thumbnail_fallback(std::wstring_view path, uint32_t maxSide) noexcept {
    ScopedComApartment com;
    ComPtr<IShellItem> item;
    std::wstring wp(path);
    if (FAILED(SHCreateItemFromParsingName(wp.c_str(), nullptr, IID_PPV_ARGS(&item))) || !item) {
        return make_error_image(path, DecodeErrorCode::MissingCodec);
    }
    ComPtr<IShellItemImageFactory> factory;
    if (FAILED(item.As(&factory)) || !factory) {
        return make_error_image(path, DecodeErrorCode::MissingCodec);
    }
    HBitmapGuard hbmp;
    SIZE sz{static_cast<LONG>(maxSide), static_cast<LONG>(maxSide)};
    if (FAILED(factory->GetImage(sz, SIIGBF_BIGGERSIZEOK | SIIGBF_THUMBNAILONLY, &hbmp.h)) || !hbmp.h) {
        return make_error_image(path, DecodeErrorCode::MissingCodec);
    }
    BITMAP bm{};
    size_t pixels = 0;
    if (!GetObjectW(hbmp.h, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        validate_image_dimensions(static_cast<uint32_t>(bm.bmWidth), static_cast<uint32_t>(bm.bmHeight), &pixels) != DecodeErrorCode::None) {
        return make_error_image(path, DecodeErrorCode::MissingCodec);
    }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = bm.bmWidth;
    bi.bmiHeader.biHeight = -bm.bmHeight;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    std::vector<uint8_t> rgba;
    if (!try_alloc_buffer(rgba, pixels * 4u, 255u)) return make_error_image(path, DecodeErrorCode::OutOfMemory);
    HDC hdc = GetDC(nullptr);
    struct DcGuard { HDC h; ~DcGuard() { if (h) ReleaseDC(nullptr, h); } } dcg{hdc};
    if (!hdc || !GetDIBits(hdc, hbmp.h, 0, static_cast<UINT>(bm.bmHeight), rgba.data(), &bi, DIB_RGB_COLORS)) {
        return make_error_image(path, DecodeErrorCode::MissingCodec);
    }
    for (size_t i = 0; i < rgba.size(); i += 4u) std::swap(rgba[i], rgba[i + 2]);
    auto res = make_static_image_from_rgba(path, 0, "THUMB", "shell-thumbnail-fallback",
                                           static_cast<uint32_t>(bm.bmWidth), static_cast<uint32_t>(bm.bmHeight), rgba);
    if (res.ok()) { res.isSnapshotFallback = true; res.exif.push_back({L"回退模式", L"系统缩略图回退"}); }
    return res;
}

DecodedImage decode_wic_file(
    std::wstring_view path, uint64_t fileSize, bool allowShellFallback) noexcept try {
    std::wstring extW = file_extension_lower(path);
    for (auto& c : extW) c = static_cast<wchar_t>(std::towupper(c));
    const std::string fmtLabel = extW.empty() ? "IMAGE" : wide_to_utf8(extW);

    std::wstring target;
    if (!resolve_safe_disk_path(path, target)) {
        return make_error_image(path, DecodeErrorCode::OpenFailed, L"文件路径无效", fmtLabel);
    }
    IWICImagingFactory* factory = thread_wic_factory();
    if (factory) {
        ComPtr<IWICBitmapDecoder> decoder;
        const HRESULT hr = factory->CreateDecoderFromFilename(
            target.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
        if (SUCCEEDED(hr) && decoder) {
            return decode_from_wic_decoder(factory, decoder.Get(), path, fileSize, fmtLabel);
        }
        if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
            return make_error_image(path, DecodeErrorCode::FileNotFound, L"文件不存在", fmtLabel);
        }
        // Packed BI_RGB DIBs omit the file header required by the WIC BMP decoder.
        if (fmtLabel == "DIB") {
            std::vector<uint8_t> data;
            DecodeErrorCode err{};
            if (read_file_zero_lock(path, kMaxDecodePixels * 4u + sizeof(BITMAPINFOHEADER), 0,
                                    data, &fileSize, nullptr, &err) && data.size() >= sizeof(BITMAPINFOHEADER)) {
                BITMAPINFOHEADER info{};
                std::memcpy(&info, data.data(), sizeof(info));
                if (info.biSize == sizeof(info) && info.biPlanes == 1 && info.biCompression == BI_RGB &&
                    info.biWidth > 0 && info.biHeight != 0 && info.biHeight != (std::numeric_limits<LONG>::min)() &&
                    (info.biBitCount == 24 || info.biBitCount == 32) && info.biClrUsed == 0 &&
                    data.size() <= (std::numeric_limits<DWORD>::max)() - sizeof(BITMAPFILEHEADER)) {
                    const auto height = static_cast<uint32_t>(std::abs(int64_t(info.biHeight)));
                    if (auto ec = validate_image_dimensions(static_cast<uint32_t>(info.biWidth), height);
                        ec != DecodeErrorCode::None)
                        return make_error_image(path, ec, L"DIB 尺寸越界", fmtLabel);
                    const size_t stride = ((size_t(info.biWidth) * info.biBitCount + 31u) / 32u) * 4u;
                    if (stride > (data.size() - sizeof(info)) / height)
                        return make_error_image(path, DecodeErrorCode::TruncatedData, L"DIB 像素数据不足", fmtLabel);
                    BITMAPFILEHEADER header{};
                    header.bfType = 0x4d42;
                    header.bfSize = static_cast<DWORD>(sizeof(header) + data.size());
                    header.bfOffBits = sizeof(header) + sizeof(info);
                    std::vector<uint8_t> bmp;
                    if (!try_alloc_buffer(bmp, header.bfSize, 0))
                        return make_error_image(path, DecodeErrorCode::OutOfMemory, L"DIB 内存不足", fmtLabel);
                    std::memcpy(bmp.data(), &header, sizeof(header));
                    std::memcpy(bmp.data() + sizeof(header), data.data(), data.size());
                    std::vector<uint8_t>().swap(data);
                    auto img = decode_wic_bytes(path, bmp, fmtLabel);
                    img.fileSizeBytes = fileSize;
                    return img;
                }
            }
        }
        // Fallback chain for missing WIC component / unsupported container (e.g. RAW/HEIC/AVIF).
        std::vector<uint8_t> prefix;
        DecodeErrorCode rerr = DecodeErrorCode::None;
        if (!read_file_prefix(path, 16u * 1024u * 1024u, prefix, &fileSize, &rerr)) {
            return make_error_image(path, rerr, L"无法读取图像文件", fmtLabel);
        }
        if (prefix.size() >= 2u && prefix[0] == 'B' && prefix[1] == 'M') {
            auto bmp = decode_bmp_bytes(path, fileSize, prefix);
            if (bmp.ok()) return bmp;
        }
        if (is_wic_missing_codec_hr(hr)) {
            auto emb = decode_embedded_jpeg_fallback(path, fileSize, prefix, fmtLabel);
            if (emb.ok()) return emb;
            if (allowShellFallback) {
                auto sh = decode_shell_thumbnail_fallback(path, 1600u);
                if (sh.ok()) { sh.formatLabel = fmtLabel; sh.fileSizeBytes = fileSize; return sh; }
            }
            const bool isCodecAbsent = (hr == WINCODEC_ERR_COMPONENTNOTFOUND || hr == WINCODEC_ERR_UNSUPPORTEDVERSION || hr == REGDB_E_CLASSNOTREG);
            if (isCodecAbsent || fmtLabel == "HEIC" || fmtLabel == "HEIF" || fmtLabel == "HIF" || fmtLabel == "AVIF" ||
                fmtLabel == "CR2" || fmtLabel == "CR3" || fmtLabel == "NEF" || fmtLabel == "ARW" || fmtLabel == "DNG" ||
                fmtLabel == "ORF" || fmtLabel == "RW2" || fmtLabel == "PEF" || fmtLabel == "RAF" || fmtLabel == "SRW") {
                return make_error_image(
                    path, DecodeErrorCode::MissingCodec,
                    L"系统缺少 " + utf8_to_wide(fmtLabel) + L" 解码组件（已尝试内嵌预览与缩略图回退）",
                    fmtLabel);
            }
        }
        return make_error_image(path, DecodeErrorCode::WicFailed, L"文件可能已损坏或格式不受支持", fmtLabel);
    }
    // No WIC factory available: fallback to pure-memory BMP if applicable.
    std::vector<uint8_t> raw;
    DecodeErrorCode rerr = DecodeErrorCode::None;
    if (!read_file_prefix(path, 32u * 1024u * 1024u, raw, &fileSize, &rerr)) {
        return make_error_image(path, rerr, L"WIC 不可用且无法读取文件", fmtLabel);
    }
    if (raw.size() >= 2u && raw[0] == 'B' && raw[1] == 'M') return decode_bmp_bytes(path, fileSize, raw);
    return make_error_image(path, DecodeErrorCode::MissingCodec, L"WIC 图像组件不可用", fmtLabel);
} catch (...) {
    DecodedImage err;
    err.error = DecodeErrorCode::OutOfMemory;
    return err;
}

bool decode_wic_thumbnail(
    std::wstring_view path, uint32_t maxSide, ThumbnailBitmap& outThumb) noexcept try {
    IWICImagingFactory* factory = thread_wic_factory();
    if (!factory || maxSide == 0) return false;
    std::wstring target;
    if (!resolve_safe_disk_path(path, target)) return false;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(
            target.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) || !decoder) {
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame) return false;
    UINT sw = 0, sh = 0;
    if (FAILED(frame->GetSize(&sw, &sh)) || validate_image_dimensions(sw, sh) != DecodeErrorCode::None) return false;
    const uint16_t orient = read_exif_orientation(frame.Get());
    const float scale = (std::min)(1.0f, static_cast<float>(maxSide) / static_cast<float>((std::max)(sw, sh)));
    const UINT dw = (std::max)(1u, static_cast<UINT>(std::lround(sw * scale)));
    const UINT dh = (std::max)(1u, static_cast<UINT>(std::lround(sh * scale)));
    ComPtr<IWICBitmapSource> src = frame;
    if (dw < sw || dh < sh) {
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) && scaler &&
            SUCCEEDED(scaler->Initialize(frame.Get(), dw, dh, WICBitmapInterpolationModeFant))) src = scaler;
    }
    if (const auto opt = orientation_to_transform(orient); opt != WICBitmapTransformRotate0) {
        ComPtr<IWICBitmapFlipRotator> rot;
        if (SUCCEEDED(factory->CreateBitmapFlipRotator(&rot)) && rot && SUCCEEDED(rot->Initialize(src.Get(), opt))) src = rot;
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv)) || !conv ||
        FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
    UINT rw = 0, rh = 0;
    if (FAILED(conv->GetSize(&rw, &rh)) || validate_image_dimensions(rw, rh) != DecodeErrorCode::None) return false;
    if (!try_alloc_buffer(outThumb.bgraPremul, size_t(rw) * rh * 4u, 0)) return false;
    if (FAILED(conv->CopyPixels(nullptr, rw * 4u, static_cast<UINT>(outThumb.bgraPremul.size()), outThumb.bgraPremul.data()))) {
        outThumb.bgraPremul.clear(); return false;
    }
    outThumb.width = rw; outThumb.height = rh;
    outThumb.origWidth = (orient >= 5 && orient <= 8) ? sh : sw;
    outThumb.origHeight = (orient >= 5 && orient <= 8) ? sw : sh;
    return true;
} catch (...) {
    outThumb.bgraPremul.clear();
    return false;
}

namespace {

// IStream over the already-owned CREATE_NEW handle. WIC never reopens a
// temporary name, and the owner can publish or discard that exact file.
class PngOutputStream final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    Microsoft::WRL::ChainInterfaces<IStream, ISequentialStream>> {
public:
    explicit PngOutputStream(HANDLE file) noexcept : file_(file) {}

    HRESULT STDMETHODCALLTYPE Read(void* data, ULONG count, ULONG* read) override {
        if (read) *read = 0;
        if (!count) return S_OK;
        if (!data) return STG_E_INVALIDPOINTER;
        DWORD actual = 0;
        const BOOL ok = ReadFile(file_, data, count, &actual, nullptr);
        if (read) *read = actual;
        if (!ok) return HRESULT_FROM_WIN32(GetLastError());
        return actual == count ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Write(const void* data, ULONG count, ULONG* written) override {
        if (written) *written = 0;
        if (!count) return S_OK;
        if (!data) return STG_E_INVALIDPOINTER;
        DWORD actual = 0;
        const BOOL ok = WriteFile(file_, data, count, &actual, nullptr);
        if (written) *written = actual;
        if (!ok) return HRESULT_FROM_WIN32(GetLastError());
        return actual == count ? S_OK : STG_E_WRITEFAULT;
    }

    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* result) override {
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        LARGE_INTEGER pos{};
        if (!SetFilePointerEx(file_, move, &pos, origin)) return HRESULT_FROM_WIN32(GetLastError());
        if (result) result->QuadPart = static_cast<ULONGLONG>(pos.QuadPart);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER size) override {
        if (size.QuadPart > static_cast<ULONGLONG>((std::numeric_limits<LONGLONG>::max)()))
            return STG_E_INVALIDFUNCTION;
        LARGE_INTEGER zero{}, previous{}, end{};
        if (!SetFilePointerEx(file_, zero, &previous, FILE_CURRENT)) return HRESULT_FROM_WIN32(GetLastError());
        end.QuadPart = static_cast<LONGLONG>(size.QuadPart);
        if (!SetFilePointerEx(file_, end, nullptr, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());
        const HRESULT result = SetEndOfFile(file_) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
        if (!SetFilePointerEx(file_, previous, nullptr, FILE_BEGIN) && SUCCEEDED(result))
            return HRESULT_FROM_WIN32(GetLastError());
        return result;
    }

    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER* read,
                                      ULARGE_INTEGER* written) override {
        if (read) read->QuadPart = 0;
        if (written) written->QuadPart = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override {
        return FlushFileBuffers(file_) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    HRESULT STDMETHODCALLTYPE Revert() override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override {
        return STG_E_INVALIDFUNCTION;
    }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override {
        return STG_E_INVALIDFUNCTION;
    }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat, DWORD) override {
        if (!stat) return STG_E_INVALIDPOINTER;
        *stat = {};
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file_, &size)) return HRESULT_FROM_WIN32(GetLastError());
        stat->type = STGTY_STREAM;
        stat->cbSize.QuadPart = static_cast<ULONGLONG>(size.QuadPart);
        stat->grfMode = STGM_READWRITE | STGM_SHARE_EXCLUSIVE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IStream** stream) override {
        if (stream) *stream = nullptr;
        return E_NOTIMPL;
    }

private:
    HANDLE file_;
};

// Read only security metadata accessible through READ_CONTROL. Never encode
// into a replacement whose access policy cannot be reproduced before writing.
struct PngAccess {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    PSID owner = nullptr;
    PSID group = nullptr;
    PACL dacl = nullptr;
    SECURITY_DESCRIPTOR_CONTROL control{};

    PngAccess() = default;
    PngAccess(const PngAccess&) = delete;
    PngAccess& operator=(const PngAccess&) = delete;
    ~PngAccess() { if (descriptor) LocalFree(descriptor); }

    bool read(HANDLE file) noexcept {
        if (GetSecurityInfo(file, SE_FILE_OBJECT,
                OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                &owner, &group, &dacl, nullptr, &descriptor) != ERROR_SUCCESS ||
            !descriptor || !IsValidSecurityDescriptor(descriptor) ||
            !owner || !IsValidSid(owner) || !group || !IsValidSid(group) ||
            !dacl || !IsValidAcl(dacl)) return false;
        DWORD revision{};
        if (!GetSecurityDescriptorControl(descriptor, &control, &revision) ||
            (control & SE_SACL_PROTECTED)) return false;

        // A mandatory label, resource attribute or central access policy can
        // further restrict access beyond the DACL. We cannot safely copy those
        // via this save path, so refuse the overwrite instead of dropping them.
        PSECURITY_DESCRIPTOR policyDescriptor = nullptr;
        const DWORD status = GetSecurityInfo(file, SE_FILE_OBJECT,
            LABEL_SECURITY_INFORMATION | ATTRIBUTE_SECURITY_INFORMATION | SCOPE_SECURITY_INFORMATION,
            nullptr, nullptr, nullptr, nullptr, &policyDescriptor);
        const bool ordinary = status == ERROR_SUCCESS &&
            png_policy_descriptor_is_empty(policyDescriptor);
        if (policyDescriptor) LocalFree(policyDescriptor);
        return ordinary;
    }
};

bool same_png_access(const PngAccess& a, const PngAccess& b) noexcept {
    constexpr auto protection = SE_DACL_PROTECTED | SE_DACL_AUTO_INHERITED;
    if ((a.control & protection) != (b.control & protection) ||
        !EqualSid(a.owner, b.owner) || !EqualSid(a.group, b.group) ||
        a.dacl->AclRevision != b.dacl->AclRevision || a.dacl->AceCount != b.dacl->AceCount) return false;

    for (DWORD i = 0; i < a.dacl->AceCount; ++i) {
        void* left = nullptr;
        void* right = nullptr;
        if (!GetAce(a.dacl, i, &left) || !GetAce(b.dacl, i, &right)) return false;
        const auto* l = static_cast<const ACE_HEADER*>(left);
        const auto* r = static_cast<const ACE_HEADER*>(right);
        if (l->AceSize != r->AceSize || std::memcmp(l, r, l->AceSize) != 0) return false;
    }
    return true;
}

bool has_only_default_stream(HANDLE file) noexcept {
    // A single default data stream fits easily. Any other entry, a too-small
    // buffer, or unsupported enumeration is not safe to overwrite.
    alignas(FILE_STREAM_INFO) std::array<std::byte, 256> buffer{};
    if (!GetFileInformationByHandleEx(file, FileStreamInfo, buffer.data(), static_cast<DWORD>(buffer.size())))
        return GetLastError() == ERROR_HANDLE_EOF;

    const auto* info = reinterpret_cast<const FILE_STREAM_INFO*>(buffer.data());
    constexpr std::wstring_view defaultName = L"::$DATA";
    return info->NextEntryOffset == 0 &&
        (info->StreamNameLength == 0 ||
         (info->StreamNameLength == defaultName.size() * sizeof(wchar_t) &&
          std::wstring_view(info->StreamName, defaultName.size()) == defaultName));
}

struct PngTarget {
    coop::foundation::UniqueHandle file;
    FileStamp stamp;
    DWORD attributes = 0;
    PngAccess access;

    bool read(const std::wstring& path) noexcept {
        file.reset(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!file) return GetLastError() == ERROR_FILE_NOT_FOUND;

        FILE_BASIC_INFO basic{};
        FILE_STANDARD_INFO standard{};
        FILE_ID_INFO identity{};
        if (GetFileType(file.get()) != FILE_TYPE_DISK ||
            !GetFileInformationByHandleEx(file.get(), FileBasicInfo, &basic, sizeof(basic)) ||
            !png_replaceable_attributes(basic.FileAttributes) ||
            !GetFileInformationByHandleEx(file.get(), FileStandardInfo, &standard, sizeof(standard)) ||
            standard.Directory || standard.DeletePending || standard.NumberOfLinks != 1 ||
            standard.EndOfFile.QuadPart < 0 ||
            !GetFileInformationByHandleEx(file.get(), FileIdInfo, &identity, sizeof(identity)) ||
            !has_only_default_stream(file.get()) || !access.read(file.get())) return false;

        attributes = basic.FileAttributes;
        stamp.volumeSerial = identity.VolumeSerialNumber;
        std::memcpy(stamp.fileId.data(), identity.FileId.Identifier, stamp.fileId.size());
        if (std::all_of(stamp.fileId.begin(), stamp.fileId.end(), [](uint8_t b) { return b == 0; }))
            return false;
        stamp.size = static_cast<uint64_t>(standard.EndOfFile.QuadPart);
        stamp.lastWrite = basic.LastWriteTime.QuadPart;
        return true;
    }
};

bool verify_png_access(HANDLE file, const PngAccess& required) noexcept {
    FILE_BASIC_INFO basic{};
    PngAccess actual;
    return GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic)) &&
        png_replaceable_attributes(basic.FileAttributes) &&
        has_only_default_stream(file) && actual.read(file) && same_png_access(required, actual);
}

struct PendingPng {
    explicit PendingPng(HANDLE h) noexcept : file(h) {}
    ~PendingPng() {
        if (file && !published) {
            FILE_DISPOSITION_INFO remove{TRUE};
            (void)SetFileInformationByHandle(file.get(), FileDispositionInfo, &remove, sizeof(remove));
        }
    }
    coop::foundation::UniqueHandle file;
    bool published = false;
};

bool publish_png(HANDLE file, const std::wstring& destination, bool replacing) {
    if (destination.size() > (MAXDWORD - sizeof(FILE_RENAME_INFO)) / sizeof(wchar_t)) return false;
    const size_t nameBytes = destination.size() * sizeof(wchar_t);
    const DWORD infoBytes = static_cast<DWORD>(sizeof(FILE_RENAME_INFO) + nameBytes);
    const std::unique_ptr<FILE_RENAME_INFO, decltype(&std::free)> info(
        static_cast<FILE_RENAME_INFO*>(std::calloc(1, infoBytes)), &std::free);
    if (!info) return false;
    info->ReplaceIfExists = static_cast<BOOLEAN>(replacing);
    info->FileNameLength = static_cast<DWORD>(nameBytes);
    std::memcpy(info->FileName, destination.c_str(), nameBytes + sizeof(wchar_t));
    return SetFileInformationByHandle(file, FileRenameInfo, info.get(), infoBytes) != FALSE;
}

bool encode_png_stream(IStream* stream, const ImageFrame& frame, std::span<uint8_t> row) {
    IWICImagingFactory* factory = thread_wic_factory();
    if (!factory) return false;
    const UINT stride = frame.width * 4u;
    ComPtr<IWICBitmapEncoder> enc;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || !enc ||
        FAILED(enc->Initialize(stream, WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> fe;
    ComPtr<IPropertyBag2> props;
    if (FAILED(enc->CreateNewFrame(&fe, &props)) || !fe || FAILED(fe->Initialize(props.Get()))) return false;
    if (FAILED(fe->SetSize(frame.width, frame.height))) return false;
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(fe->SetPixelFormat(&pf)) || pf != GUID_WICPixelFormat32bppBGRA) return false;
    // PNG stores straight alpha. Keep the shared display frame premultiplied.
    for (UINT y = 0; y < frame.height; ++y) {
        const auto* src = frame.bgraPremul.data() + size_t(y) * stride;
        for (UINT x = 0; x < stride; x += 4) {
            const UINT a = src[x + 3];
            for (UINT c = 0; c < 3; ++c) {
                const UINT value = a ? (src[x + c] * 255u + a / 2u) / a : 0u;
                row[x + c] = static_cast<uint8_t>((std::min)(value, 255u));
            }
            row[x + 3] = src[x + 3];
        }
        if (FAILED(fe->WritePixels(1, stride, stride, row.data()))) return false;
    }
    return SUCCEEDED(fe->Commit()) && SUCCEEDED(enc->Commit());
}

} // namespace

bool png_policy_descriptor_is_empty(PSECURITY_DESCRIPTOR descriptor) noexcept {
    if (!descriptor || !IsValidSecurityDescriptor(descriptor)) return false;
    // ppSacl is valid only for SACL_SECURITY_INFORMATION. LABEL/ATTRIBUTE/SCOPE
    // queries return their policy ACEs in the descriptor itself.
    BOOL present = FALSE, defaulted = FALSE;
    PACL policy = nullptr;
    if (!GetSecurityDescriptorSacl(descriptor, &present, &policy, &defaulted)) return false;
    return !present || !policy || (IsValidAcl(policy) && policy->AceCount == 0);
}

bool png_replaceable_attributes(DWORD attributes) noexcept {
    // EFS, reparse points, sparse/compressed data, read-only/hidden/system and
    // other special metadata cannot be guaranteed by this replacement path.
    constexpr DWORD plain = FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE;
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & ~plain) == 0;
}

bool save_png_with_writer(std::wstring_view path, const ImageFrame& frame,
                          const PngStreamWriter& writer) noexcept try {
    size_t pixels = 0;
    if (validate_image_dimensions(frame.width, frame.height, &pixels) != DecodeErrorCode::None ||
        frame.bgraPremul.size() < pixels * 4u) return false;
    const UINT stride = frame.width * 4u;
    std::vector<uint8_t> row;
    if (!try_alloc_buffer(row, stride, 0)) return false;
    if (!thread_wic_factory() || path.empty() || path.find(L'\0') != std::wstring_view::npos) return false;
    std::wstring safeTarget;
    if (!resolve_safe_disk_path(path, safeTarget)) return false;
    const std::wstring destination = normalize_full_path(path);
    const std::filesystem::path finalPath(destination);
    if (!finalPath.is_absolute() || !finalPath.has_parent_path() || !finalPath.has_filename() ||
        finalPath.filename().native().find(L':') != std::wstring::npos) return false;
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, static_cast<int>(std::size(name)))) return false;
    PngTarget original;
    if (!original.read(destination)) return false;
    const bool replacing = static_cast<bool>(original.file);

    // Use the original security descriptor at CREATE_NEW, not after writing.
    // Verify actual inherited/explicit ACEs, owner/group and protection before
    // encoding any data, and once more when the completed file is published.
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), original.access.descriptor, FALSE};
    const auto tempPath = finalPath.parent_path() / (L".CoopPV-" + std::wstring(name) + L".tmp");
    PendingPng temp(CreateFileW(tempPath.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0,
        replacing ? &security : nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!temp.file || (replacing && !verify_png_access(temp.file.get(), original.access))) return false;

    auto stream = Microsoft::WRL::Make<PngOutputStream>(temp.file.get());
    if (!stream || !writer(stream.Get(), frame, row)) return false;
    stream.Reset(); // Encoder and stream released before publishing completed bytes.
    if (!FlushFileBuffers(temp.file.get())) return false;

    if (replacing) {
        PngTarget current;
        // Do not publish over a file that changed or acquired special metadata
        // during encoding. A path-based target rename still has a final race.
        if (!verify_png_access(temp.file.get(), original.access) ||
            !current.read(destination) || !current.file || current.stamp != original.stamp ||
            current.attributes != original.attributes ||
            !same_png_access(original.access, current.access)) return false;
        current.file.reset();
        original.file.reset();
    }
    // An absent destination must still be absent at rename time.
    if (!publish_png(temp.file.get(), destination, replacing)) return false;
    temp.published = true;
    return true;
} catch (...) {
    return false;
}

bool save_frame_as_png(std::wstring_view path, const ImageFrame& frame) noexcept try {
    return save_png_with_writer(path, frame, encode_png_stream);
} catch (...) {
    return false;
}

} // namespace coop::viewer
