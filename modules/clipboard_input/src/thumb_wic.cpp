// Purpose: validate clipboard image headers and encode scaled PNGs in memory
// Entry: PreviewImage, pngDimensions, encodeBase64
// Layer: L4
// Thread: MTA, within an ImageSlot
// Ownership: COM interfaces released before source buffers and apartment
// License: GPL-3.0
#include "thumb_wic.h"
#include <bit>
#include <cstring>
#include <cstdlib>
#include <limits>

namespace coop::clipboard_input {
using foundation::ComPtr;
namespace {
void decoded(HRESULT result) { require(SUCCEEDED(result)); }
Dimensions bounded(UINT w, UINT h) {
    require(w && h && w <= 16384 && h <= 16384 && uint64_t{w} * h <= maxBlob / 2);
    return {w,h};
}
DWORD readWord(std::string_view data, size_t offset) {
    DWORD value{};
    require(offset <= data.size() && data.size() - offset >= sizeof(value));
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
}
Dimensions wrapBitmap(std::string_view data, std::string& bmp) {
    BITMAPINFOHEADER info{};
    require(data.size() >= sizeof(info) && data.size() <= maxBlob);
    std::memcpy(&info, data.data(), sizeof(info));
    require((info.biSize == 40 || info.biSize == 108 || info.biSize == 124) && info.biSize <= data.size());
    require(info.biPlanes == 1 && info.biWidth > 0 && info.biHeight &&
            info.biHeight != std::numeric_limits<LONG>::min());
    const auto size = bounded(static_cast<UINT>(info.biWidth),
        static_cast<UINT>(info.biHeight < 0 ? -int64_t{info.biHeight} : info.biHeight));
    const UINT bits = info.biBitCount;
    const bool fields = info.biCompression == BI_BITFIELDS;
    require(fields ? bits == 16 || bits == 32 :
        info.biCompression == BI_RGB &&
        (bits == 1 || bits == 4 || bits == 8 || bits == 16 || bits == 24 || bits == 32));
    if (info.biSize >= 108) {
        const DWORD colorSpace = readWord(data, 56);
        // Reject linked/embedded profiles before passing any bytes to WIC.
        require(colorSpace == LCS_CALIBRATED_RGB || colorSpace == LCS_sRGB ||
                colorSpace == LCS_WINDOWS_COLOR_SPACE);
    }
    if (info.biSize == 124) require(!readWord(data, 112) && !readWord(data, 116));
    if (fields) {
        DWORD used{};
        for (unsigned i = 0; i < (info.biSize == 40 ? 3u : 4u); ++i) {
            const auto mask = readWord(data, 40 + 4 * i);
            if (i == 3 && !mask) break;
            require(mask && !(mask & used) && (uint64_t{mask} >> bits) == 0);
            const auto run = mask >> std::countr_zero(mask);
            require((run & (run + 1u)) == 0);
            used |= mask;
        }
    }
    const uint64_t maximum = uint64_t{1} << bits;
    const uint64_t colors = info.biClrUsed ? info.biClrUsed : (bits <= 8 ? maximum : 0);
    require(colors <= maximum && (!info.biClrImportant || info.biClrImportant <= colors));
    const uint64_t offset = info.biSize + (fields && info.biSize == 40 ? 12u : 0u) + colors * 4;
    const uint64_t stride = ((uint64_t{size.width} * bits + 31) / 32) * 4;
    const uint64_t pixels = stride * size.height;
    require(offset <= data.size() && pixels <= data.size() - offset &&
            (!info.biSizeImage || info.biSizeImage == pixels));
    BITMAPFILEHEADER header{};
    static_assert(sizeof(header) == 14);
    header.bfType = 0x4d42;
    header.bfOffBits = static_cast<DWORD>(sizeof(header) + offset);
    header.bfSize = static_cast<DWORD>(header.bfOffBits + pixels);
    bmp.assign(reinterpret_cast<const char*>(&header), sizeof(header));
    bmp.append(data.data(), static_cast<size_t>(offset + pixels));
    return size;
}
}
Dimensions pngDimensions(std::string_view data) {
    require(data.size() >= 33 && data.size() <= maxBlob &&
            data.starts_with(std::string_view("\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR", 16)));
    return bounded(_byteswap_ulong(readWord(data, 16)), _byteswap_ulong(readWord(data, 20)));
}

PreviewImage::PreviewImage(const Clip& clip) {
    const bool pngSource = clip.kind == "png";
    require(pngSource || clip.kind == "dib");
    size = pngSource ? pngDimensions(clip.bytes) : wrapBitmap(clip.bytes, bmp);
    const auto& input = pngSource ? clip.bytes : bmp;
    check(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&factory))));
    decoded(factory->CreateStream(&stream));
    decoded(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(input.data())),
                                         static_cast<DWORD>(input.size())));
    const auto& format = pngSource ? GUID_ContainerFormatPng : GUID_ContainerFormatBmp;
    decoded(factory->CreateDecoder(format, &GUID_VendorMicrosoft, &decoder));
    decoded(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand));
    GUID actual{};
    decoded(decoder->GetContainerFormat(&actual));
    require(actual == format);
    decoded(decoder->GetFrame(0, &frame));
    UINT width{}, height{};
    decoded(frame->GetSize(&width, &height));
    require(width == size.width && height == size.height);
    decoded(factory->CreateFormatConverter(&pixels));
    decoded(pixels->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                              WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
}

std::string PreviewImage::png(UINT edge) const {
    require(edge && edge <= 480);
    const auto longest = std::max(size.width, size.height);
    auto scale = [&](UINT axis) {
        return std::max(1u, (axis * std::min(edge, longest) + longest / 2) / longest);
    };
    const auto w = scale(size.width), h = scale(size.height);
    ComPtr<IWICBitmapScaler> scaler;
    IWICBitmapSource* source = pixels.Get();
    if (edge < longest) {
        decoded(factory->CreateBitmapScaler(&scaler));
        decoded(scaler->Initialize(source, w, h, WICBitmapInterpolationModeFant));
        source = scaler.Get();
    }
    ComPtr<IWICFormatConverter> straight;
    decoded(factory->CreateFormatConverter(&straight));
    decoded(straight->Initialize(source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                 nullptr, 0, WICBitmapPaletteTypeCustom));
    ComPtr<IStream> memory;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> output;
    decoded(CreateStreamOnHGlobal(nullptr, TRUE, &memory));
    decoded(factory->CreateEncoder(GUID_ContainerFormatPng, &GUID_VendorMicrosoft, &encoder));
    decoded(encoder->Initialize(memory.Get(), WICBitmapEncoderNoCache));
    decoded(encoder->CreateNewFrame(&output, nullptr));
    decoded(output->Initialize(nullptr));
    decoded(output->SetSize(w,h));
    auto format = GUID_WICPixelFormat32bppBGRA;
    decoded(output->SetPixelFormat(&format));
    require(format == GUID_WICPixelFormat32bppBGRA);
    decoded(output->WriteSource(straight.Get(), nullptr));
    decoded(output->Commit());
    decoded(encoder->Commit());
    STATSTG stat{};
    decoded(memory->Stat(&stat, STATFLAG_NONAME));
    require(stat.cbSize.QuadPart && stat.cbSize.QuadPart <= (edge <= 160 ? 131072u : 1048576u));
    std::string bytes(stat.cbSize.LowPart, '\0');
    decoded(memory->Seek({}, STREAM_SEEK_SET, nullptr));
    ULONG read{};
    decoded(memory->Read(bytes.data(), stat.cbSize.LowPart, &read));
    require(read == bytes.size());
    return bytes;
}

std::string encodeBase64(std::string_view data) {
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    uint32_t buffer{};
    unsigned bits{};
    for (unsigned char octet : data) {
        buffer = (buffer << 8) | octet;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out += alphabet[(buffer >> bits) & 63];
        }
    }
    if (bits) out += alphabet[(buffer << (6 - bits)) & 63];
    while (out.size() % 4) out += '=';
    return out;
}
}
