// Purpose: Spill and stream top-down BMP output without rebuilding a full canvas.
// Entry: Stitch::append and save.
// Thread: Capture worker.
// Ownership: Module instance.
// Dependencies: Win32, C++20.
// Failure: propagate errors at the module boundary.
#include "Stitch.h"
#include <algorithm>
#include <array>
#include <objbase.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <fstream>

namespace coop::capture_scroll {
namespace {
bool writeAll(HANDLE file,const void* data,size_t size) {
    DWORD done{};
    return size<=MAXDWORD && WriteFile(file,data,static_cast<DWORD>(size),&done,nullptr) && done==size;
}
bool seek(HANDLE file,size_t offset) {
    LARGE_INTEGER pos{};
    pos.QuadPart=static_cast<LONGLONG>(offset);
    return SetFilePointerEx(file,pos,nullptr,FILE_BEGIN)!=FALSE;
}
}
Stitch::~Stitch() {
    if(spilled()) CloseHandle(file);
}
bool Stitch::spill() {
    GUID id{};
    wchar_t name[40]{};
    if(FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id,name,40)) return false;
    file=CreateFileW((directory/name).c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,
                     CREATE_NEW,FILE_FLAG_DELETE_ON_CLOSE|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    if(!spilled()) return false;
    // Unlink on our close even if a metadata handle remains open. Older volumes
    // retain the original FILE_FLAG_DELETE_ON_CLOSE when this is unsupported.
    FILE_DISPOSITION_INFO_EX disposition{FILE_DISPOSITION_FLAG_DELETE |
                                         FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
                                         FILE_DISPOSITION_FLAG_ON_CLOSE};
    SetFileInformationByHandle(file,FileDispositionInfoEx,&disposition,sizeof(disposition));
    if(!staged.empty() && !writeAll(file,staged.data(),staged.size()*4)) return false;
    Pixels().swap(staged);
    return true;
}

// Resample only the overwritten overlap and new rows. Doubling the vertical
// sample interval keeps all retained rows aligned, even after spilling to disk.
void Stitch::sample(const uint32_t* first,int width,int start,int end) {
    const int w=std::min(144,width);
    auto& pixels=thumbnail.pixels;
    while(end>512*stride) {
        for(int y=2;y<thumbnail.h;y+=2)
            std::copy_n(pixels.data()+y*w,w,pixels.data()+y/2*w);
        thumbnail.h=(thumbnail.h+1)/2;
        stride*=2;
    }
    thumbnail.w=w;
    thumbnail.h=(end+stride-1)/stride;
    pixels.resize(size_t(w)*thumbnail.h);
    for(int y=(start+stride-1)/stride;y<thumbnail.h;++y) {
        const auto row=first+size_t(y*stride-start)*width;
        for(int x=0;x<w;++x) pixels[y*w+x]=0xff000000u|row[x*width/w];
    }
}

Match Stitch::append(Frame frame) {
    if(failed || frame.w<32 || frame.h<32 || frame.w>16384 || frame.h>16384 ||
       frame.pixels.size()!=size_t(frame.w)*frame.h || frame.pixels.size()>(16u<<20))
        return {Motion::Error};
    Match m{Motion::Added,frame.h};
    if(height) m=match(previous,frame);
    if(m.motion!=Motion::Added) return m;
    const size_t total=size_t(height+m.delta)*frame.w;
    if(total>(64u<<20) || count>=250) return {Motion::Limit};
    // Place the cut inside the verified overlap. This also removes animated
    // controls and blank padding just above a sticky input box.
    const int overlap=frame.h-m.top-m.bottom-m.delta;
    const int trim=m.bottom+overlap/2;
    const size_t kept=size_t(height-trim)*frame.w;
    const auto first=frame.pixels.data()+size_t(frame.h-trim-m.delta)*frame.w;
    if(!spilled() && total*4>budget && !spill()) {
        failed=true;
        return {Motion::Error};
    }
    if(spilled()) {
        if(!seek(file,kept*4) || !writeAll(file,first,(total-kept)*4)) {
            failed=true;
            return {Motion::Error};
        }
    } else {
        if(staged.empty()) staged.reserve(std::min<size_t>(budget/4,64u<<20));
        staged.resize(total);
        std::copy_n(first,total-kept,staged.data()+kept);
    }
    sample(first,frame.w,height-trim,height+m.delta);
    height+=m.delta;
    ++count;
    previous=std::move(frame);
    return m;
}

bool Stitch::readRows(int y,int rows,void* destination) {
    const size_t offset=size_t(previous.w)*y;
    const DWORD bytes=DWORD(rows)*previous.w*4;
    if(!spilled()) {
        memcpy(destination,staged.data()+offset,bytes);
        return true;
    }
    DWORD got{};
    return seek(file,offset*4) && ReadFile(file,destination,bytes,&got,nullptr) && got==bytes;
}
bool Stitch::png(const std::filesystem::path& path) {
    using Microsoft::WRL::ComPtr;
    struct Apartment {
        HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        ~Apartment(){if(SUCCEEDED(hr)) CoUninitialize();}
    } apartment;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    const int width=previous.w;
    const int lines=std::min(height,std::max(1,262144/width));
    Pixels block(size_t(width)*lines);
    ComPtr<IStream> out;
    if(FAILED(SHCreateStreamOnFileEx(path.c_str(),STGM_WRITE|STGM_SHARE_EXCLUSIVE|STGM_FAILIFTHERE,
                                    FILE_ATTRIBUTE_NORMAL,TRUE,nullptr,&out))) return false;
    auto encode=[&] {
        auto format=GUID_WICPixelFormat32bppBGRA;
        if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))) ||
           FAILED(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder)) ||
           FAILED(encoder->Initialize(out.Get(),WICBitmapEncoderNoCache)) ||
           FAILED(encoder->CreateNewFrame(&frame,nullptr)) || FAILED(frame->Initialize(nullptr)) ||
           FAILED(frame->SetSize(width,height)) || FAILED(frame->SetPixelFormat(&format)) ||
           format!=GUID_WICPixelFormat32bppBGRA) return false;
        for(int y=0;y<height;y+=lines) {
            int n=std::min(lines,height-y);
            if(!readRows(y,n,block.data())) return false;
            for(int i=0;i<n*width;++i) block[i]|=0xff000000u;
            if(FAILED(frame->WritePixels(n,width*4,n*width*4,reinterpret_cast<BYTE*>(block.data())))) return false;
        }
        return SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()) && SUCCEEDED(out->Commit(STGC_DEFAULT));
    };
    if(encode()) return true;
    frame.Reset();encoder.Reset();out.Reset();
    DeleteFileW(path.c_str());
    return false;
}

void ClipboardImage::clear() noexcept {
    for(auto h:{png,v5,dib}) if(h) GlobalFree(h);
    png=v5=dib=nullptr;
}
bool ClipboardImage::publish(HWND owner) {
    UINT format=RegisterClipboardFormatW(L"PNG");
    if(!format || !png || !owner || !OpenClipboard(owner)) return false;
    auto put=[](UINT id,HGLOBAL& h) {
        if(!h) return true;
        if(!SetClipboardData(id,h)) return false;
        h=nullptr;
        return true;
    };
    bool ok=EmptyClipboard() && put(format,png) && put(CF_DIBV5,v5) && put(CF_DIB,dib);
    CloseClipboard();
    return ok;
}
bool Stitch::prepareClipboard(const std::filesystem::path& path,ClipboardImage& clip) {
    clip.clear();
    if(!height || failed) return false;
    std::ifstream in(path,std::ios::binary|std::ios::ate);
    const std::streamoff size=in.tellg();
    if(size<=0 || size>(270u<<20)) return false;
    auto allocate=[](HGLOBAL& h,size_t bytes,auto fill) {
        h=GlobalAlloc(GHND,bytes);
        auto data=h?static_cast<BYTE*>(GlobalLock(h)):nullptr;
        if(!data) {
            if(h) {GlobalFree(h);h=nullptr;}
            return false;
        }
        const bool ok=fill(data);
        GlobalUnlock(h);
        if(!ok) {GlobalFree(h);h=nullptr;}
        return ok;
    };
    in.seekg(0);
    if(!allocate(clip.png,size_t(size),[&](BYTE* data){return bool(in.read(reinterpret_cast<char*>(data),size));}))
        return false;
    const uint64_t pixelCount=uint64_t(height)*uint64_t(previous.w);
    const DWORD bytes=DWORD(pixelCount*4);
    auto initHeader=[&](bool extended) {
        BITMAPV5HEADER header{};
        header.bV5Size=extended?sizeof(header):sizeof(BITMAPINFOHEADER);
        header.bV5Width=previous.w;
        header.bV5Height=-height;
        header.bV5Planes=1;
        header.bV5BitCount=32;
        header.bV5Compression=extended?BI_BITFIELDS:BI_RGB;
        header.bV5SizeImage=bytes;
        header.bV5RedMask=0xff0000;
        header.bV5GreenMask=0xff00;
        header.bV5BlueMask=0xff;
        header.bV5AlphaMask=0xff000000;
        header.bV5CSType=LCS_sRGB;
        header.bV5Intent=LCS_GM_IMAGES;
        return header;
    };
    const auto v5Header=initHeader(true);
    const bool hasV5=allocate(clip.v5,v5Header.bV5Size+bytes,[&](BYTE* data) {
        memcpy(data,&v5Header,v5Header.bV5Size);
        auto pixels=reinterpret_cast<DWORD*>(data+v5Header.bV5Size);
        if(!readRows(0,height,pixels)) return false;
        for(DWORD i=0;i<bytes/4;++i) pixels[i]|=0xff000000u;
        return true;
    });
    // Standard captures (<=16M pixels / 64 MiB): copy pixels once from CF_DIBV5 into top-down CF_DIB.
    // Giant scrolls (>16M pixels): skip duplicate CF_DIB to halve DIB peak RAM (Windows synthesizes on demand).
    if(hasV5 && pixelCount<=16'777'216ULL) {
        const auto dibHeader=initHeader(false);
        if(auto* srcV5=static_cast<const BYTE*>(GlobalLock(clip.v5))) {
            (void)allocate(clip.dib,dibHeader.bV5Size+bytes,[&](BYTE* data) {
                memcpy(data,&dibHeader,dibHeader.bV5Size);
                memcpy(data+dibHeader.bV5Size,srcV5+v5Header.bV5Size,bytes);
                return true;
            });
            GlobalUnlock(clip.v5);
        }
    }
    // Always preserve clip.png even if large DIB allocation falls back under memory pressure.
    return clip.png!=nullptr;
}

bool Stitch::save(const std::filesystem::path& path) {
    if(!height || failed || (spilled() && !seek(file,0))) return false;
    if(!_wcsicmp(path.extension().c_str(),L".png")) return png(path);
    BITMAPINFOHEADER h{};
    h.biSize=sizeof(h);
    h.biWidth=previous.w;
    h.biHeight=-height;
    h.biPlanes=1;
    h.biBitCount=32;
    h.biSizeImage=DWORD(height)*previous.w*4;
    BITMAPFILEHEADER header{};
    header.bfType=0x4d42;
    header.bfOffBits=sizeof(header)+sizeof(h);
    header.bfSize=header.bfOffBits+h.biSizeImage;
    const auto out=CreateFileW(path.c_str(),GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL,nullptr);
    if(out==INVALID_HANDLE_VALUE) return false;
    bool ok=writeAll(out,&header,sizeof(header)) && writeAll(out,&h,sizeof(h));
    std::array<unsigned char,64*1024> block;
    if(!spilled()) ok=ok && writeAll(out,staged.data(),staged.size()*4);
    else for(DWORD left=h.biSizeImage;ok && left;) {
        const DWORD bytes=std::min<DWORD>(left,static_cast<DWORD>(block.size()));
        DWORD got{};
        ok=ReadFile(file,block.data(),bytes,&got,nullptr) && got==bytes && writeAll(out,block.data(),got);
        left-=bytes;
    }
    ok=ok && FlushFileBuffers(out);
    if(!ok) {
        FILE_DISPOSITION_INFO remove{TRUE};
        SetFileInformationByHandle(out,FileDispositionInfo,&remove,sizeof(remove));
    }
    return CloseHandle(out) && ok;
}
}
