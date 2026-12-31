// Purpose: Spill and stream top-down BMP output without rebuilding a full canvas.
// Entry: Stitch::append and save.
// Thread: Capture worker.
// Ownership: Module instance.
// Layer: L4 capture_scroll, Win32 and C++20.
// Failure: propagate errors at the module boundary.
#include "Stitch.h"
#include <coop/foundation.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <objbase.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <fstream>

namespace coop::capture_scroll {
namespace {
constexpr int kMatchSamples=128;
int rowSad(const uint8_t* a,const uint8_t* b,int len) noexcept {
    int x=0,sum=0;
#if defined(_M_X64) || defined(__SSE2__)
    __m128i acc=_mm_setzero_si128();
    for(;x+16<=len;x+=16) {
        const __m128i va=_mm_loadu_si128(reinterpret_cast<const __m128i*>(a+x));
        const __m128i vb=_mm_loadu_si128(reinterpret_cast<const __m128i*>(b+x));
        acc=_mm_add_epi64(acc,_mm_sad_epu8(va,vb));
    }
    sum=_mm_cvtsi128_si32(acc)+_mm_cvtsi128_si32(_mm_srli_si128(acc,8));
#endif
    for(;x<len;++x) sum+=std::abs(int(a[x])-int(b[x]));
    return sum;
}
void computeProfile(const Frame& f,std::vector<uint8_t>& out,
                    std::array<int,kMatchSamples>& colX,int& cachedW) {
    if(cachedW!=f.w) {
        for(int i=0;i<kMatchSamples;++i) colX[size_t(i)]=(i+2)*f.w/(kMatchSamples+4);
        cachedW=f.w;
    }
    out.resize(size_t(f.h)*kMatchSamples);
    for(int y=0;y<f.h;++y) {
        const uint32_t* src=f.pixels.data()+size_t(y)*size_t(f.w);
        uint8_t* dst=out.data()+size_t(y)*kMatchSamples;
        for(int i=0;i<kMatchSamples;++i) {
            const uint32_t p=src[colX[size_t(i)]];
            const uint32_t weighted=((p>>16)&255u)*3u+((p>>8)&255u)*6u+(p&255u);
            dst[i]=static_cast<uint8_t>((weighted*6554u)>>16);
        }
    }
}
bool writeAll(HANDLE file,const void* data,size_t size) {
    DWORD done{};
    return size<=MAXDWORD && WriteFile(file,data,static_cast<DWORD>(size),&done,nullptr) && done==size;
}
bool seek(HANDLE file,size_t offset) {
    LARGE_INTEGER pos{};
    pos.QuadPart=static_cast<LONGLONG>(offset);
    return SetFilePointerEx(file,pos,nullptr,FILE_BEGIN)!=FALSE;
}
std::filesystem::path winPath(const std::filesystem::path& path) {
    const auto& s=path.native();
    if(s.size()<248 || s.starts_with(L"\\\\?\\") || !path.is_absolute()) return path;
    auto norm=path.lexically_normal().native();
    if(norm.starts_with(L"\\\\")) return std::filesystem::path(L"\\\\?\\UNC\\"+norm.substr(2));
    return std::filesystem::path(L"\\\\?\\"+norm);
}
}
struct Stitch::MatchCache {
    std::vector<uint8_t> prevProfile,currProfile;
    std::array<int,kMatchSamples> colX{};
    int colW{},prevW{},prevH{};
    std::vector<int> activity,votes,rowSumA,rowSumB;
    std::vector<uint8_t> rowActiveA,rowActiveB,rowSame;
};
Stitch::Stitch(std::filesystem::path dir,size_t limit)
    : directory(std::move(dir)), budget(limit) {}
Stitch::~Stitch() {
    if(spilled()) CloseHandle(file);
}
Match Stitch::matchWithCache(const Frame& next) {
    const int h=previous.h;
    if(h!=next.h || previous.w!=next.w || h<32) return {};
    if(std::memcmp(previous.pixels.data(),next.pixels.data(),previous.pixels.size()*sizeof(uint32_t))==0)
        return {Motion::Still};
    if(!matchCache) matchCache=std::make_unique<MatchCache>();
    auto& c=*matchCache;
    if(c.prevW!=previous.w || c.prevH!=h || c.prevProfile.size()!=size_t(h)*kMatchSamples) {
        computeProfile(previous,c.prevProfile,c.colX,c.colW);
        c.prevW=previous.w; c.prevH=h;
    }
    computeProfile(next,c.currProfile,c.colX,c.colW);
    const uint8_t* a=c.prevProfile.data();
    const uint8_t* b=c.currProfile.data();
    std::array<int,kMatchSamples> changed{};
    for(int y=0;y<h;++y) {
        const uint8_t* ra=a+size_t(y)*kMatchSamples;
        const uint8_t* rb=b+size_t(y)*kMatchSamples;
        for(int x=0;x<kMatchSamples;++x) changed[size_t(x)]+=std::abs(int(ra[x])-int(rb[x]))>7;
    }
    int left=0,right=kMatchSamples;
    const int threshold=std::max(1,h/100);
    while(left<kMatchSamples && changed[size_t(left)]<threshold) ++left;
    while(right>left && changed[size_t(right-1)]<threshold) --right;
    if(left==right) return {Motion::Still};
    const int roiLen=right-left,sameLimit=2*roiLen;
    const size_t hSz=static_cast<size_t>(h);
    c.activity.resize(hSz); c.rowSumA.resize(hSz); c.rowSumB.resize(hSz);
    c.rowActiveA.resize(hSz); c.rowActiveB.resize(hSz); c.rowSame.resize(hSz);
    int maxAct=0;
    for(int y=0;y<h;++y) {
        const uint8_t* ra=a+size_t(y)*kMatchSamples+left;
        const uint8_t* rb=b+size_t(y)*kMatchSamples+left;
        int act=0,sad=0,sumA=0,sumB=0;
        uint8_t loA=255,hiA=0,loB=255,hiB=0;
        for(int x=0;x<roiLen;++x) {
            const uint8_t va=ra[x],vb=rb[x];
            const int diff=std::abs(int(va)-int(vb));
            act+=diff>9; sad+=diff; sumA+=va; sumB+=vb;
            if(va<loA) loA=va;
            if(va>hiA) hiA=va;
            if(vb<loB) loB=vb;
            if(vb>hiB) hiB=vb;
        }
        c.activity[size_t(y)]=act;
        if(act>maxAct) maxAct=act;
        c.rowSame[size_t(y)]=static_cast<uint8_t>(sad<sameLimit);
        c.rowSumA[size_t(y)]=sumA; c.rowSumB[size_t(y)]=sumB;
        c.rowActiveA[size_t(y)]=static_cast<uint8_t>(int(hiA)-int(loA)>=10);
        c.rowActiveB[size_t(y)]=static_cast<uint8_t>(int(hiB)-int(loB)>=10);
    }
    const int floor=std::max(2,maxAct/10);
    auto moving=[&](int y) {
        if(c.activity[size_t(y)]<floor) return false;
        int movingRows=0;
        for(int j=std::max(0,y-4);j<=std::min(h-1,y+4);++j) movingRows+=c.activity[size_t(j)]>=floor;
        return movingRows>=3;
    };
    int top=0,end=h;
    while(top<h && !moving(top)) ++top;
    while(end>top && !moving(end-1)) --end;
    if(end-top<8) return {Motion::Still};
    top=std::min(top,h*48/100);
    end=std::max(end,h-h*48/100);
    const int n=end-top;
    if(n<20) return {};
    const int reach=n-std::max(10,n/7);
    c.votes.assign(size_t(2*reach+1),0);
    const int band=std::clamp(n/6,8,68),stepJ=std::max(1,band/6),mad10=10*roiLen;
    for(int i=0;i<10;++i) {
        const int y=top+(n-band)*i/9;
        for(int j=0;j<band;j+=stepJ) {
            const int r=y+j;
            if(!c.rowActiveA[size_t(r)] && c.rowSame[size_t(r)]) continue;
            const uint8_t* ra=a+size_t(r)*kMatchSamples+left;
            const int sumA=c.rowSumA[size_t(r)];
            for(int k=std::max(top,r-reach),kMax=std::min(end-1,r+reach);k<=kMax;++k) {
                if(std::abs(sumA-c.rowSumB[size_t(k)])>=mad10) continue;
                const int sad=rowSad(ra,b+size_t(k)*kMatchSamples+left,roiLen);
                if(sad<mad10) c.votes[size_t(r-k+reach)]+=10-sad/roiLen;
            }
        }
    }
    struct Cand { int d,v; };
    std::array<Cand,12> top12{};
    size_t topCount=0;
    auto better=[](const Cand& x,const Cand& y) noexcept {
        if(x.v!=y.v) return x.v>y.v;
        const int ax=std::abs(x.d),ay=std::abs(y.d);
        return ax!=ay?ax<ay:x.d<y.d;
    };
    for(int d=-reach;d<=reach;++d) {
        const int v=c.votes[size_t(d+reach)];
        if(v<=0) continue;
        const Cand cand{d,v};
        if(topCount<top12.size()) {
            size_t pos=topCount++;
            while(pos>0 && better(cand,top12[pos-1])) { top12[pos]=top12[pos-1]; --pos; }
            top12[pos]=cand;
        } else if(better(cand,top12.back())) {
            size_t pos=top12.size()-1;
            while(pos>0 && better(cand,top12[pos-1])) { top12[pos]=top12[pos-1]; --pos; }
            top12[pos]=cand;
        }
    }
    double best=0;
    int delta=0;
    const int mad8=8*roiLen,mad12=12*roiLen;
    for(size_t ci=0;ci<topCount;++ci) {
        const int d=top12[ci].d;
        int good=0,active=0,inliers=0;
        double quality=0;
        for(int y=top+std::max(0,d),yEnd=end+std::min(0,d);y<yEnd;++y) {
            const bool isAct=c.rowActiveA[size_t(y)] || c.rowActiveB[size_t(y-d)] || !c.rowSame[size_t(y)];
            const int sumDiff=std::abs(c.rowSumA[size_t(y)]-c.rowSumB[size_t(y-d)]);
            if(!isAct) {
                if(sumDiff<mad8 && rowSad(a+size_t(y)*kMatchSamples+left,b+size_t(y-d)*kMatchSamples+left,roiLen)<mad8) ++good;
                continue;
            }
            ++active;
            if(sumDiff>=mad12) continue;
            const int sad=rowSad(a+size_t(y)*kMatchSamples+left,b+size_t(y-d)*kMatchSamples+left,roiLen);
            if(sad<mad12) {
                const int error=sad/roiLen;
                const bool ok=error<=7;
                good+=ok; inliers+=ok; quality+=12-error;
            }
        }
        if(active<4 || good*100<(n-std::abs(d))*83 || inliers*100<active*78) continue;
        const double score=quality/(12*active)+0.08*good/n;
        if(score>best) { best=score; delta=d; }
    }
    if(best==0) return {};
    if(!delta) return {Motion::Still};
    if(delta<0) return {Motion::Backward};
    return {Motion::Added,delta,top,h-end};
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
    if(!staged.empty() && !writeAll(file,staged.data(),staged.size()*4)) {
        CloseHandle(file);
        file=INVALID_HANDLE_VALUE;
        return false;
    }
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
    std::array<int,144> xMap{};
    for(int x=0;x<w;++x) xMap[size_t(x)]=x*width/w;
    for(int y=(start+stride-1)/stride;y<thumbnail.h;++y) {
        const auto row=first+size_t(y*stride-start)*width;
        uint32_t* dst=pixels.data()+size_t(y)*size_t(w);
        for(int x=0;x<w;++x) dst[x]=0xff000000u|row[xMap[size_t(x)]];
    }
}

Match Stitch::append(Frame frame) {
    if(failed || frame.w<32 || frame.h<32 || frame.w>16384 || frame.h>16384 ||
       frame.pixels.size()!=size_t(frame.w)*frame.h || frame.pixels.size()>(16u<<20))
        return {Motion::Error};
    Match m{Motion::Added,frame.h};
    if(height) m=matchWithCache(frame);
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
        matchCache.reset();
        return {Motion::Error};
    }
    if(spilled()) {
        if(!seek(file,kept*4) || !writeAll(file,first,(total-kept)*4)) {
            failed=true;
            matchCache.reset();
            return {Motion::Error};
        }
    } else {
        if(total>staged.capacity()) {
            const size_t cap=std::min<size_t>(budget/sizeof(uint32_t),64u<<20);
            const size_t current=staged.capacity();
            // In this branch current < total <= cap. Request only the needed
            // first-frame storage, then amortize growth without over-reserving.
            const size_t grown=current+std::min(current/2,cap-current);
            staged.reserve(std::max(total,grown));
        }
        staged.resize(total);
        std::copy_n(first,total-kept,staged.data()+kept);
    }
    sample(first,frame.w,height-trim,height+m.delta);
    height+=m.delta;
    ++count;
    previous=std::move(frame);
    if(matchCache && matchCache->currProfile.size()==size_t(previous.h)*kMatchSamples) {
        matchCache->prevProfile.swap(matchCache->currProfile);
        matchCache->prevW=previous.w;
        matchCache->prevH=previous.h;
    }
    return m;
}

bool Stitch::readRows(int y,int rows,void* destination) {
    if(!destination || previous.w<=0 || y<0 || rows<=0 || y>height || rows>height-y) return false;
    const size_t offset=size_t(previous.w)*y;
    const uint64_t totalBytes=uint64_t(rows)*uint64_t(previous.w)*4ull;
    if(totalBytes>MAXDWORD) return false;
    const DWORD bytes=static_cast<DWORD>(totalBytes);
    if(!spilled()) {
        if(offset+size_t(rows)*previous.w>staged.size()) return false;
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
    const auto target=winPath(path);
    ComPtr<IStream> out;
    if(FAILED(SHCreateStreamOnFileEx(target.c_str(),STGM_WRITE|STGM_SHARE_EXCLUSIVE|STGM_FAILIFTHERE,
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
    DeleteFileW(target.c_str());
    return false;
}

void ClipboardImage::clear() noexcept {
    for(auto h:{png,v5,dib}) if(h) GlobalFree(h);
    png=v5=dib=nullptr;
}
bool ClipboardImage::publish(HWND owner,ClipboardPublishGuard* guard) {
    UINT format=RegisterClipboardFormatW(L"PNG");
    if(!format || !png || !owner) return false;
    std::unique_lock clipLock(foundation::process_clipboard_mutex(),std::defer_lock);
    const auto deadline=GetTickCount64()+(guard?0ULL:32ULL);
    for(;;) {
        if(clipLock.try_lock()) {
            if(OpenClipboard(owner)) break;
            clipLock.unlock();
        }
        if(GetTickCount64()>=deadline) return false;
        Sleep(1);
    }
    auto put=[](UINT id,HGLOBAL& h) {
        if(!h) return true;
        if(!SetClipboardData(id,h)) return false;
        h=nullptr;
        return true;
    };
    const bool replaced=(!guard || guard->mayReplaceLocked(owner)) && EmptyClipboard();
    bool ok=replaced && put(format,png) && put(CF_DIBV5,v5) && put(CF_DIB,dib);
    // Capture even a partial publication so a guarded caller can clean up its own data.
    if(guard && replaced && !guard->recordLocked(owner)) ok=false;
    const bool closed=CloseClipboard()!=FALSE;
    return ok && (!guard || closed);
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
    const auto target=winPath(path);
    const auto out=CreateFileW(target.c_str(),GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,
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
