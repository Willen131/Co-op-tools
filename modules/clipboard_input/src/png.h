// Purpose: Decode a bounded PNG into Win32 clipboard bitmap representations
// Entry: PngBitmaps
// Layer: L4
// Thread: STA caller before opening the clipboard
// Ownership: owns bitmap until SetClipboardData succeeds
// License: GPL-3.0
#pragma once
#include "core.h"
#include <coop/foundation.h>
#include <wincodec.h>
#include <cstring>

namespace coop::clipboard_input {
struct PngBitmaps {
    std::string v5, dib;
    HBITMAP bitmap{};
    ~PngBitmaps() { if (bitmap) DeleteObject(bitmap); }
    PngBitmaps(const PngBitmaps&) = delete;
    explicit PngBitmaps(const std::string& png) {
        using foundation::ComPtr;
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> convert;
        GUID format{};
        UINT w{}, h{};
        require(!png.empty() && png.size() <= maxBlob);
        check(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                         IID_PPV_ARGS(&factory))) &&
              SUCCEEDED(factory->CreateStream(&stream)) &&
              SUCCEEDED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(png.data())),
                                                      static_cast<DWORD>(png.size()))) &&
              SUCCEEDED(factory->CreateDecoder(GUID_ContainerFormatPng, &GUID_VendorMicrosoft, &decoder)) &&
              SUCCEEDED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) &&
              SUCCEEDED(decoder->GetContainerFormat(&format)) && format == GUID_ContainerFormatPng &&
              SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) &&
              w && h && w <= 16384 && h <= 16384 && uint64_t{w} * h <= maxBlob / 2 &&
              SUCCEEDED(factory->CreateFormatConverter(&convert)) &&
              SUCCEEDED(convert->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                  WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)));
        const UINT bytes = w * h * 4;
        BITMAPV5HEADER header{};
        header.bV5Size = sizeof(header);
        header.bV5Width = static_cast<LONG>(w);
        header.bV5Height = -static_cast<LONG>(h);
        header.bV5Planes = 1;
        header.bV5BitCount = 32;
        header.bV5Compression = BI_BITFIELDS;
        header.bV5SizeImage = bytes;
        header.bV5RedMask = 0x00ff0000;
        header.bV5GreenMask = 0x0000ff00;
        header.bV5BlueMask = 0x000000ff;
        header.bV5AlphaMask = 0xff000000;
        header.bV5CSType = LCS_sRGB;
        header.bV5Intent = LCS_GM_IMAGES;
        v5.resize(sizeof(header) + bytes);
        std::memcpy(v5.data(), &header, sizeof(header));
        auto pixels = reinterpret_cast<BYTE*>(v5.data() + sizeof(header));
        check(SUCCEEDED(convert->CopyPixels(nullptr, w * 4, bytes, pixels)));

        // Classic DIB consumers expect bottom-up BI_RGB without transparency.
        BITMAPINFO info{};
        auto& b = info.bmiHeader;
        b.biSize = sizeof(b);
        b.biWidth = header.bV5Width;
        b.biHeight = static_cast<LONG>(h);
        b.biPlanes = 1;
        b.biBitCount = 32;
        b.biCompression = BI_RGB;
        b.biSizeImage = bytes;
        dib.resize(sizeof(b) + bytes);
        std::memcpy(dib.data(), &b, sizeof(b));
        for (UINT y = 0; y < h; ++y) {
            auto row = reinterpret_cast<BYTE*>(dib.data() + sizeof(b) + (h - 1 - y) * w * 4);
            for (UINT x = 0; x < w; ++x, pixels += 4, row += 4) {
                for (int c = 0; c < 3; ++c)
                    row[c] = static_cast<BYTE>(255 - (255 - pixels[c]) * pixels[3] / 255);
                row[3] = 255;
            }
        }
        void* bits{};
        bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        check(bitmap != nullptr && bits != nullptr);
        std::memcpy(bits, dib.data() + sizeof(b), bytes);
    }
};
}
