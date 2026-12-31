// Purpose: decode real PNGs and serialize synthetic RGB test patterns.
// Entry: read_png, save_png.
// Scope: bounded WIC operations on the test fixtures.
// Thread: COM initialized by the suite.
// Ownership: WIC interfaces are local smart pointers.
// Failure: malformed images produce empty output.
#include "suite_b.h"
#include <wincodec.h>
#include <wrl/client.h>
namespace physical::first {
using Microsoft::WRL::ComPtr;
namespace {
ComPtr<IWICImagingFactory> factory() {
    ComPtr<IWICImagingFactory> f;
    CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&f));
    return f;
}
bool valid(UINT w,UINT h) { return w && h && w<=16384 && h<=65536 && uint64_t(w)*h<=32000000; }
}
Raster read_png(const fs::path& file) {
    auto f=factory();
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> rgb;
    GUID type{};
    Raster result;
    if(!f || FAILED(f->CreateDecoderFromFilename(file.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&decoder)) ||
       FAILED(decoder->GetContainerFormat(&type)) || type!=GUID_ContainerFormatPng ||
       FAILED(decoder->GetFrame(0,&frame)) || FAILED(frame->GetSize(&result.w,&result.h)) ||
       !valid(result.w,result.h) || FAILED(f->CreateFormatConverter(&rgb)) ||
       FAILED(rgb->Initialize(frame.Get(),GUID_WICPixelFormat32bppBGR,WICBitmapDitherTypeNone,nullptr,
                              0,WICBitmapPaletteTypeCustom))) return {};
    result.pixels.resize(result.w*result.h);
    if(FAILED(rgb->CopyPixels(nullptr,result.w*4,UINT(result.pixels.size()*4),
                              reinterpret_cast<BYTE*>(result.pixels.data())))) return {};
    return result;
}
bool save_png(const fs::path& path,const Raster& r) {
    if(!valid(r.w,r.h) || r.pixels.size()!=r.w*r.h || fs::exists(path)) return false;
    auto f=factory();
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    GUID format=GUID_WICPixelFormat24bppBGR;
    std::vector<BYTE> data;
    data.reserve(r.pixels.size()*3);
    for(auto p:r.pixels) {
        data.push_back(BYTE(p));
        data.push_back(BYTE(p>>8));
        data.push_back(BYTE(p>>16));
    }
    return f && SUCCEEDED(f->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE)) &&
        SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame,nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(r.w,r.h)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
        format==GUID_WICPixelFormat24bppBGR && SUCCEEDED(frame->WritePixels(r.h,r.w*3,UINT(data.size()),data.data())) &&
        SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}
}
