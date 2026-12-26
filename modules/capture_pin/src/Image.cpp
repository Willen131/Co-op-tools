// Purpose: WIC animation composition and lossless cold slots adapted from PinGifDecoder and PinMemoryGovernor.
// Entry: Image.
// Thread: Host UI.
// Ownership: Module instance.
// Dependencies: Win32, C++20.
// Failure: propagate errors at the module boundary.
#include "Image.h"
#include <shellapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <fstream>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace coop::capture_pin {
namespace {
using Microsoft::WRL::ComPtr;
void check(HRESULT hr) {
    if(FAILED(hr)) throw std::runtime_error("WIC codec failure");
}
struct Codec {
    HRESULT init=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    ComPtr<IWICImagingFactory> factory;
    Codec() {
        if(init!=RPC_E_CHANGED_MODE) check(init);
        const HRESULT hr=CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&factory));
        if(FAILED(hr) && SUCCEEDED(init)) CoUninitialize();
        check(hr);
    }
    ~Codec() {
        factory.Reset();
        if(SUCCEEDED(init)) CoUninitialize();
    }
    std::vector<DWORD> pixels(IWICBitmapSource* src,UINT w,UINT h) const {
        ComPtr<IWICFormatConverter> cv;
        check(factory->CreateFormatConverter(&cv));
        check(cv->Initialize(src,GUID_WICPixelFormat32bppBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom));
        std::vector<DWORD> data(size_t(w)*h);
        check(cv->CopyPixels(nullptr,w*4,w*h*4,reinterpret_cast<BYTE*>(data.data())));
        return data;
    }
    std::vector<BYTE> compress(const std::vector<DWORD>& pixels,UINT w,UINT h,bool cold=true,bool jpeg=false) const {
        ComPtr<IStream> stream;
        check(CreateStreamOnHGlobal(nullptr,TRUE,&stream));
        ComPtr<IWICBitmapEncoder> encoder;
        check(factory->CreateEncoder(jpeg?GUID_ContainerFormatJpeg:GUID_ContainerFormatPng,nullptr,&encoder));
        check(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache));
        ComPtr<IWICBitmapFrameEncode> frame;
        check(encoder->CreateNewFrame(&frame,nullptr));
        check(frame->Initialize(nullptr));
        check(frame->SetSize(w,h));
        auto fmt=jpeg?GUID_WICPixelFormat24bppBGR:GUID_WICPixelFormat32bppBGRA;
        check(frame->SetPixelFormat(&fmt));
        if(jpeg) {
            if(fmt!=GUID_WICPixelFormat24bppBGR) return {};
            std::vector<BYTE> row(w*3);
            for(UINT y=0;y<h;++y) {
                for(UINT x=0;x<w;++x) {
                    DWORD p=pixels[y*w+x],a=p>>24;
                    for(UINT c=0;c<3;++c) row[3*x+c]=BYTE((((p>>(8*c))&255)*a+127)/255+255-a);
                }
                check(frame->WritePixels(1,w*3,w*3,row.data()));
            }
        } else {
            if(fmt!=GUID_WICPixelFormat32bppBGRA) return {};
            check(frame->WritePixels(h,w*4,w*h*4,reinterpret_cast<BYTE*>(const_cast<DWORD*>(pixels.data()))));
        }
        check(frame->Commit());
        check(encoder->Commit());
        STATSTG stat{};
        check(stream->Stat(&stat,STATFLAG_NONAME));
        if(cold && stat.cbSize.QuadPart>=pixels.size()*4) return {};
        std::vector<BYTE> result(stat.cbSize.LowPart);
        check(stream->Seek({},STREAM_SEEK_SET,nullptr));
        ULONG got{};
        check(stream->Read(result.data(),stat.cbSize.LowPart,&got));
        if(got!=result.size()) return {};
        return result;
    }
};
UINT meta(IWICMetadataQueryReader* reader,const wchar_t* key,UINT fallback=0) {
    PROPVARIANT v{};
    if(reader && SUCCEEDED(reader->GetMetadataByName(key,&v))) {
        if(v.vt==VT_UI1) fallback=v.bVal;
        if(v.vt==VT_UI2) fallback=v.uiVal;
        if(v.vt==VT_UI4) fallback=v.ulVal;
    }
    PropVariantClear(&v);
    return fallback;
}
bool fits(UINT w,UINT h) {
    return w && h && w<=131072 && h<=1048576 && uint64_t(w)*h<=64ull*1024*1024;
}
Image decodeFrames(Codec& codec,IWICBitmapDecoder* dec) {
    GUID format{};
    check(dec->GetContainerFormat(&format));
    UINT count{};
    check(dec->GetFrameCount(&count));
    if(!count) return {};
    const bool gif=format==GUID_ContainerFormatGif;
    count=gif?std::min(300u,count):1;
    Image result;
    UINT width{},height{};
    if(gif) {
        ComPtr<IWICMetadataQueryReader> reader;
        check(dec->GetMetadataQueryReader(&reader));
        width=meta(reader.Get(),L"/logscrdesc/Width");
        height=meta(reader.Get(),L"/logscrdesc/Height");
        PROPVARIANT loop{};
        if(SUCCEEDED(reader->GetMetadataByName(L"/appext/Data",&loop)) &&
           loop.vt==(VT_UI1|VT_VECTOR) && loop.caub.cElems>=4 && loop.caub.pElems[1]==1) {
            auto p=loop.caub.pElems;
            result.loops=p[2]+256u*p[3];
        }
        PropVariantClear(&loop);
    }
    std::vector<DWORD> canvas;
    double scale=1;
    for(UINT i=0;i<count;++i) {
        ComPtr<IWICBitmapFrameDecode> frame;
        check(dec->GetFrame(i,&frame));
        UINT w{},h{};
        check(frame->GetSize(&w,&h));
        if(!fits(w,h)) return {};
        if(!gif) {
            result.w=w;result.h=h;
            result.frames.push_back({codec.pixels(frame.Get(),w,h),{},100});
            return result;
        }
        if(!i) {
            if(!width || !height) {width=w;height=h;}
            scale=std::min({1.0,2048.0/std::max(width,height),
                            std::sqrt((64.0*1024*1024)/(4.0*width*height*count))});
            result.w=std::max(1u,UINT(width*scale));
            result.h=std::max(1u,UINT(height*scale));
            canvas.resize(size_t(result.w)*result.h);
        }
        ComPtr<IWICMetadataQueryReader> md;
        check(frame->GetMetadataQueryReader(&md));
        const UINT x=meta(md.Get(),L"/imgdesc/Left"),y=meta(md.Get(),L"/imgdesc/Top");
        if(x>=width || y>=height || w>width-x || h>height-y) return {};
        const UINT dx=UINT(x*scale),dy=UINT(y*scale);
        const UINT sw=std::min(result.w-dx,std::max(1u,UINT((x+w)*scale)-dx));
        const UINT sh=std::min(result.h-dy,std::max(1u,UINT((y+h)*scale)-dy));
        if(!sw || !sh) return {};
        ComPtr<IWICBitmapScaler> scaler;
        IWICBitmapSource* source=frame.Get();
        if(sw!=w || sh!=h) {
            check(codec.factory->CreateBitmapScaler(&scaler));
            check(scaler->Initialize(source,sw,sh,WICBitmapInterpolationModeNearestNeighbor));
            source=scaler.Get();
        }
        auto patch=codec.pixels(source,sw,sh);
        const UINT disposal=meta(md.Get(),L"/grctlext/Disposal");
        UINT delay=meta(md.Get(),L"/grctlext/Delay")*10;
        delay=delay<20?100:std::min(10000u,delay);
        auto display=canvas;
        for(UINT row=0;row<sh;++row) for(UINT col=0;col<sw;++col) {
            const DWORD p=patch[row*sw+col];
            if(p>>24) display[(row+dy)*result.w+dx+col]=p;
        }
        if(disposal!=3) {
            canvas=display;
            if(disposal==2) for(UINT row=0;row<sh;++row)
                std::fill_n(canvas.begin()+(row+dy)*result.w+dx,sw,0u);
        }
        result.frames.push_back({std::move(display),{},delay});
    }
    return result;
}
}
Image Image::load(const std::filesystem::path& path) {
    Codec codec;
    ComPtr<IWICBitmapDecoder> dec;
    check(codec.factory->CreateDecoderFromFilename(path.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&dec));
    return decodeFrames(codec,dec.Get());
}
Image Image::decode(std::vector<BYTE>& data) {
    if(data.empty() || data.size()>(256u<<20)) return {};
    Codec codec;
    ComPtr<IWICStream> stream;
    check(codec.factory->CreateStream(&stream));
    check(stream->InitializeFromMemory(data.data(),static_cast<DWORD>(data.size())));
    ComPtr<IWICBitmapDecoder> dec;
    check(codec.factory->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnDemand,&dec));
    return decodeFrames(codec,dec.Get());
}
Image Image::clipboard() {
    // NULL readers can accidentally share the same open clipboard. Use a
    // distinct message-only window and never retry onto a different copy.
    const auto sequence=GetClipboardSequenceNumber();
    struct Reader {
        HWND window=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
        ~Reader(){if(window) DestroyWindow(window);}
    } reader;
    if(!reader.window) return {};
    const auto deadline=GetTickCount64()+32;
    while(!OpenClipboard(reader.window)) {
        if(!sequence || GetClipboardSequenceNumber()!=sequence || GetTickCount64()>=deadline) return {};
        Sleep(1);
    }
    struct Close {~Close(){CloseClipboard();}};
    std::wstring text;
    std::filesystem::path path;
    std::vector<BYTE> encoded;
    {
        Close guard;
        if(sequence && GetClipboardSequenceNumber()!=sequence) return {};
        for(auto name:{L"GIF",L"image/gif",L"PNG",L"image/png"}) {
            const UINT format=RegisterClipboardFormatW(name);
            if(!format || !IsClipboardFormatAvailable(format)) continue;
            auto handle=static_cast<HGLOBAL>(GetClipboardData(format));
            if(!handle) continue;
            const auto size=GlobalSize(handle);
            if(!size || size>(256u<<20)) continue;
            encoded.resize(size);
            if(auto data=GlobalLock(handle)) {
                memcpy(encoded.data(),data,size);
                GlobalUnlock(handle);
                break;
            }
            encoded.clear();
        }
        if(auto drop=static_cast<HDROP>(GetClipboardData(CF_HDROP))) {
            wchar_t name[32768]{};
            if(DragQueryFileW(drop,0,name,32768)) path=name;
        }
        if(path.empty() && encoded.empty()) {
            auto bmp=static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
            if(!bmp) {
                auto handle=GetClipboardData(CF_UNICODETEXT);
                if(!handle) return {};
                const auto count=GlobalSize(handle)/sizeof(wchar_t);
                if(!count || count>65536) return {};
                text.resize(count);
                auto raw=GlobalLock(handle);
                if(!raw) return {};
                memcpy(text.data(),raw,count*sizeof(wchar_t));
                GlobalUnlock(handle);
                text.resize(wcsnlen_s(text.data(),count));
            } else {
                Codec codec;
                ComPtr<IWICBitmap> source;
                check(codec.factory->CreateBitmapFromHBITMAP(bmp,nullptr,WICBitmapIgnoreAlpha,&source));
                Image result;
                check(source->GetSize(&result.w,&result.h));
                if(!fits(result.w,result.h)) return {};
                result.frames.push_back({codec.pixels(source.Get(),result.w,result.h),{},100});
                return result;
            }
        }
    }
    if(!text.empty()) return card(text);
    if(!encoded.empty()) return decode(encoded);
    return path.empty()?Image{}:load(path);
}
Image Image::card(std::wstring_view text) {
    const auto start=text.find_first_not_of(L" \r\n\t");
    if(start==text.npos || text.size()>65536) return {};
    auto label=text.substr(start,text.find_last_not_of(L" \r\n\t")-start+1);
    bool color=label[0]=='#' && (label.size()==4 || label.size()==7 || label.size()==9);
    UINT rgb=0;
    for(size_t i=1;color && i<label.size();++i) {
        int c=towupper(label[i]);
        if(!iswxdigit(wint_t(c))) {color=false;break;}
        UINT v=c>='A'?10+c-'A':c-'0';
        if(i<=6) rgb=label.size()==4?rgb*256+v*17:rgb*16+v;
    }
    if(color) text=label;
    Codec codec;
    ComPtr<IDWriteFactory> write;
    check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
                              reinterpret_cast<IUnknown**>(write.GetAddressOf())));
    ComPtr<IDWriteTextFormat> format;
    check(write->CreateTextFormat(L"Microsoft YaHei UI",nullptr,DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,24,L"zh-CN",&format));
    ComPtr<IDWriteTextLayout> layout;
    check(write->CreateTextLayout(text.data(),UINT(text.size()),format.Get(),880,4096,&layout));
    DWRITE_TEXT_METRICS metrics{};
    check(layout->GetMetrics(&metrics));
    const UINT width=color?336:std::clamp(UINT(std::ceil(metrics.width))+64,200u,944u);
    const UINT height=color?208:std::min(4160u,UINT(std::ceil(metrics.height))+64);
    ComPtr<IWICBitmap> bitmap;
    check(codec.factory->CreateBitmap(width,height,GUID_WICPixelFormat32bppPBGRA,WICBitmapCacheOnLoad,&bitmap));
    ComPtr<ID2D1Factory> factory;
    check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,factory.GetAddressOf()));
    auto props=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
    ComPtr<ID2D1RenderTarget> rt;
    check(factory->CreateWicBitmapRenderTarget(bitmap.Get(),props,&rt));
    ComPtr<ID2D1SolidColorBrush> brush;
    check(rt->CreateSolidColorBrush(D2D1::ColorF(0xf8fafc),&brush));
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0,0.f));
    rt->FillRoundedRectangle({{0,0,float(width),float(height)},20,20},brush.Get());
    if(color) {
        brush->SetColor(D2D1::ColorF(rgb));
        rt->FillRoundedRectangle({{16,16,320,140},12,12},brush.Get());
    }
    brush->SetColor(D2D1::ColorF(0x1f2937));
    rt->DrawTextLayout({color?20.f:32.f,color?154.f:32.f},layout.Get(),brush.Get());
    check(rt->EndDraw());
    rt.Reset();
    Image image{width,height,{},0};
    image.frames.push_back({codec.pixels(bitmap.Get(),width,height),{},100});
    return image;
}

bool Image::save(size_t index,const std::filesystem::path& path) {
    auto ext=path.extension();
    const bool jpeg=!_wcsicmp(ext.c_str(),L".jpg") || !_wcsicmp(ext.c_str(),L".jpeg");
    if(!jpeg && _wcsicmp(ext.c_str(),L".png")) return false;
    auto& s=frames.at(index);
    std::vector<BYTE> encoded;
    if(jpeg || s.png.empty()) {
        if(!warm(index)) return false;
        encoded=Codec().compress(s.pixels,w,h,false,jpeg);
        if(encoded.empty()) return false;
    }
    auto& bytes=encoded.empty()?s.png:encoded;
    std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()),std::streamsize(bytes.size()));
    file.close();
    return bool(file);
}

bool Image::copy(size_t index,HWND owner) {
    if(!warm(index)) return false;
    auto& surface=frames[index];
    auto png=Codec().compress(surface.pixels,w,h,false);
    auto format=RegisterClipboardFormatW(L"PNG");
    if(png.empty() || !format || !OpenClipboard(owner)) return false;
    auto put=[](UINT id,const void* data,size_t size,const BITMAPV5HEADER* header=nullptr) {
        const size_t offset=header?header->bV5Size:0;
        auto handle=GlobalAlloc(GHND,size+offset);
        if(!handle) return false;
        if(auto raw=static_cast<BYTE*>(GlobalLock(handle))) {
            if(header) memcpy(raw,header,offset);
            memcpy(raw+offset,data,size);
            GlobalUnlock(handle);
            if(SetClipboardData(id,handle)) return true;
        }
        GlobalFree(handle);
        return false;
    };
    BITMAPV5HEADER info{};
    info.bV5Size=sizeof(info);
    info.bV5Width=LONG(w);
    info.bV5Height=-LONG(h);
    info.bV5BitCount=32;
    info.bV5Planes=1;
    info.bV5Compression=BI_BITFIELDS;
    info.bV5RedMask=0xff0000;
    info.bV5GreenMask=0xff00;
    info.bV5BlueMask=0xff;
    info.bV5AlphaMask=0xff000000;
    info.bV5CSType=LCS_sRGB;
    bool ok=EmptyClipboard() && put(format,png.data(),png.size()) &&
        put(CF_DIBV5,surface.pixels.data(),surface.pixels.size()*4,&info);
    info.bV5Size=sizeof(BITMAPINFOHEADER);
    info.bV5Compression=BI_RGB;
    ok=ok && put(CF_DIB,surface.pixels.data(),surface.pixels.size()*4,&info);
    CloseClipboard();
    return ok;
}

bool Image::store(std::ostream& out,size_t index) const {
    const auto& s=frames.at(index);
    std::vector<BYTE> encoded;
    if(s.png.empty()) encoded=Codec().compress(s.pixels,w,h,false);
    const auto& bytes=encoded.empty()?s.png:encoded;
    if(bytes.empty() || bytes.size()>(256u<<20)) return false;
    const UINT header[]={UINT(bytes.size()),s.delay};
    out.write(reinterpret_cast<const char*>(header),sizeof(header));
    out.write(reinterpret_cast<const char*>(bytes.data()),std::streamsize(bytes.size()));
    return bool(out);
}

Image Image::restore(std::istream& in,size_t count,uint64_t& budget) {
    Image image;
    for(size_t i=0;i<count;++i) {
        UINT header[2]{};
        if(!in.read(reinterpret_cast<char*>(header),sizeof(header)) || !header[0] ||
           header[0]>(256u<<20) || header[0]>budget || header[1]<20 || header[1]>10000) return {};
        Surface surface;
        surface.delay=header[1];
        surface.png.resize(header[0]);
        if(!in.read(reinterpret_cast<char*>(surface.png.data()),header[0])) return {};
        Codec codec;
        ComPtr<IWICStream> stream;
        check(codec.factory->CreateStream(&stream));
        check(stream->InitializeFromMemory(surface.png.data(),header[0]));
        ComPtr<IWICBitmapDecoder> decoder;
        check(codec.factory->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnDemand,&decoder));
        GUID type{};
        check(decoder->GetContainerFormat(&type));
        if(type!=GUID_ContainerFormatPng) return {};
        ComPtr<IWICBitmapFrameDecode> frame;
        check(decoder->GetFrame(0,&frame));
        UINT width{},height{};
        check(frame->GetSize(&width,&height));
        if(!fits(width,height) || (i && (image.w!=width || image.h!=height))) return {};
        uint64_t cost=std::max<uint64_t>(header[0],uint64_t(width)*height*4);
        if(cost>budget) return {};
        budget-=cost;
        image.w=width;
        image.h=height;
        image.frames.push_back(std::move(surface));
    }
    return image;
}

bool Image::transform(Transform op) {
    for(size_t i=0;i<frames.size();++i) if(!warm(i)) return false;
    std::vector<DWORD> out(size_t(w)*h);
    for(auto& s:frames) {
        for(UINT y=0;y<h;++y) for(UINT x=0;x<w;++x) {
            size_t dest=op==Transform::Rotate?x*h+h-1-y:
                        op==Transform::MirrorX?y*w+w-1-x:(h-1-y)*w+x;
            out[dest]=s.pixels[y*w+x];
        }
        s.pixels.swap(out);
    }
    if(op==Transform::Rotate) std::swap(w,h);
    return true;
}

size_t Image::bytes() const {
    size_t n=0;
    for(const auto& f:frames) n+=f.pixels.capacity()*4+f.png.capacity();
    return n;
}
std::vector<BYTE> Image::compressFrame(const std::vector<DWORD>& pixels,UINT w,UINT h,bool cold) {
    if(pixels.empty() || !w || !h || pixels.size()!=size_t(w)*h) return {};
    return Codec().compress(pixels,w,h,cold,false);
}
bool Image::cool() {
    Codec codec;
    bool changed=false;
    for(auto& s:frames) {
        if(s.pixels.empty()) continue;
        auto png=codec.compress(s.pixels,w,h);
        if(png.empty()) continue;
        s.png=std::move(png);
        std::vector<DWORD>().swap(s.pixels);
        changed=true;
    }
    return changed;
}
bool Image::warm(size_t index) {
    auto& s=frames.at(index);
    if(!s.pixels.empty()) return true;
    if(s.png.empty()) return false;
    Codec codec;
    ComPtr<IWICStream> stream;
    check(codec.factory->CreateStream(&stream));
    check(stream->InitializeFromMemory(s.png.data(),static_cast<DWORD>(s.png.size())));
    ComPtr<IWICBitmapDecoder> dec;
    check(codec.factory->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnLoad,&dec));
    ComPtr<IWICBitmapFrameDecode> frame;
    check(dec->GetFrame(0,&frame));
    UINT width{},height{};
    check(frame->GetSize(&width,&height));
    if(width!=w || height!=h) return false;
    s.pixels=codec.pixels(frame.Get(),w,h);
    frame.Reset();dec.Reset();stream.Reset();
    std::vector<BYTE>().swap(s.png);
    return true;
}
}
