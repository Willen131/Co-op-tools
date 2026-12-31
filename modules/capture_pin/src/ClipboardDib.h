// Purpose: Decode bounded, packed clipboard DIB bytes into straight BGRA Pin pixels.
// Entry: clipboard_dib::decode and readGlobal, with the clipboard locked for readGlobal.
// Scope: uncompressed 24/32-bit RGB and contiguous channel bitfields only.
// Thread: caller; no GDI contexts, window operations or implicit format conversion.
// Ownership: the clipboard owns the HGLOBAL; the Image owns its independent pixels.
// Failure: invalid dimensions, ranges, masks or unsupported encoding yield no image.
#pragma once
#include "Image.h"
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>

namespace coop::capture_pin::clipboard_dib {
inline bool fitsPixels(UINT w,UINT h) {
    return w && h && w<=131072 && h<=1048576 && uint64_t(w)*h<=64ull*1024*1024;
}
struct Channel {
    DWORD mask{},maximum{};
    unsigned shift{};
    bool set(DWORD value,DWORD limit) {
        if(!value || (value&~limit)) return false;
        mask=value;
        shift=static_cast<unsigned>(std::countr_zero(value));
        maximum=value>>shift;
        return (maximum&(maximum+1u))==0; // channel bits must be contiguous
    }
    DWORD sample(DWORD pixel) const {
        const DWORD value=(pixel&mask)>>shift;
        return maximum==255?value:static_cast<DWORD>((uint64_t(value)*255u+maximum/2u)/maximum);
    }
};
struct Layout {
    BITMAPINFOHEADER info{};
    UINT width{},height{},pixelBytes{};
    size_t offset{},stride{};
    std::array<Channel,4> channels{};
    bool standard{},alpha{};
};
inline bool readChannels(std::span<const BYTE> bytes,Layout& out,size_t& offset) {
    const auto& info=out.info;
    if(info.biCompression==BI_RGB) {
        // In a BI_RGB DWORD the high byte is reserved, not transparency.
        out.standard=true;
        return true;
    }
    if(info.biCompression!=BI_BITFIELDS) return false;
    const size_t count=info.biSize>=56?4:3;
    if(bytes.size()<sizeof(BITMAPINFOHEADER)+count*sizeof(DWORD)) return false;
    std::array<DWORD,4> masks{};
    std::memcpy(masks.data(),bytes.data()+sizeof(BITMAPINFOHEADER),count*sizeof(DWORD));
    if(info.biSize==sizeof(BITMAPINFOHEADER)) offset+=count*sizeof(DWORD);
    const DWORD limit=out.pixelBytes==4?0xfffffffful:0xfffffful;
    DWORD used{};
    for(size_t i=0;i<masks.size();++i) {
        if(i==3 && !masks[i]) continue;
        if((used&masks[i]) || !out.channels[i].set(masks[i],limit)) return false;
        used|=masks[i];
    }
    out.alpha=masks[3]!=0;
    out.standard=masks[0]==0xff0000 && masks[1]==0xff00 && masks[2]==0xff &&
        (!out.alpha || masks[3]==0xff000000);
    return true;
}
inline bool layout(std::span<const BYTE> bytes,Layout& out) {
    if(bytes.size()<sizeof(out.info)) return false;
    auto& info=out.info;
    std::memcpy(&info,bytes.data(),sizeof(info));
    switch(info.biSize) {
    case 40: case 52: case 56: case 108: case 124: break;
    default: return false;
    }
    if(info.biSize>bytes.size() || info.biPlanes!=1 || info.biWidth<=0 ||
       !info.biHeight || (info.biBitCount!=24 && info.biBitCount!=32)) return false;
    out.width=static_cast<UINT>(info.biWidth);
    out.height=static_cast<UINT>(info.biHeight<0?-int64_t(info.biHeight):int64_t(info.biHeight));
    if(!fitsPixels(out.width,out.height)) return false;
    out.pixelBytes=info.biBitCount/8u;
    size_t meta=info.biSize;
    if(!readChannels(bytes,out,meta)) return false;
    const uint64_t off=meta+uint64_t(info.biClrUsed)*sizeof(RGBQUAD);
    if(off>bytes.size()) return false;
    out.offset=static_cast<size_t>(off);
    out.stride=(size_t(out.width)*out.pixelBytes+3u)&~size_t(3);
    const uint64_t length=uint64_t(out.stride)*out.height;
    const auto available=bytes.size()-out.offset;
    if(length>available || (info.biSizeImage &&
        (info.biSizeImage<length || info.biSizeImage>available))) return false;
    if(info.biSize==sizeof(BITMAPV5HEADER)) {
        BITMAPV5HEADER v5{};
        std::memcpy(&v5,bytes.data(),sizeof(v5));
        if(v5.bV5CSType==PROFILE_LINKED || v5.bV5CSType==PROFILE_EMBEDDED) {
            // In a packed DIB the profile follows the pixels; never open a linked path.
            const uint64_t end=uint64_t(v5.bV5ProfileData)+v5.bV5ProfileSize;
            if(!v5.bV5ProfileSize || v5.bV5ProfileData<off+length || end>bytes.size()) return false;
        }
    }
    return true;
}
inline DWORD unpack(DWORD value,const Layout& l) {
    if(l.standard) return l.alpha?value:(value|0xff000000u);
    const auto& c=l.channels;
    return (l.alpha?c[3].sample(value)<<24:0xff000000u) |
        (c[0].sample(value)<<16) | (c[1].sample(value)<<8) | c[2].sample(value);
}
inline Image decode(std::span<const BYTE> bytes) {
    Layout l{};
    if(!layout(bytes,l)) return {};
    Image img{l.width,l.height,{},0};
    auto& dst=img.frames.emplace_back().pixels;
    dst.resize(size_t(l.width)*l.height);
    for(UINT y=0;y<l.height;++y) {
        const UINT row=l.info.biHeight<0?y:l.height-y-1;
        const auto* src=bytes.data()+l.offset+size_t(row)*l.stride;
        auto* dest=dst.data()+size_t(y)*l.width;
        if(l.standard && l.alpha && l.pixelBytes==4) {
            std::memcpy(dest,src,size_t(l.width)*4);
            continue;
        }
        for(UINT x=0;x<l.width;++x,src+=l.pixelBytes) {
            DWORD value{};
            std::memcpy(&value,src,l.pixelBytes);
            dest[x]=unpack(value,l);
        }
    }
    return img;
}

inline Image readGlobal(UINT format) {
    if(!IsClipboardFormatAvailable(format)) return {};
    const auto handle=static_cast<HGLOBAL>(GetClipboardData(format));
    const auto size=handle?GlobalSize(handle):0;
    if(size<sizeof(BITMAPINFOHEADER)) return {};
    const auto* data=static_cast<const BYTE*>(GlobalLock(handle));
    if(!data) return {};
    struct Unlock { HGLOBAL h; ~Unlock(){GlobalUnlock(h);} } guard{handle};
    DWORD headerSize{};
    std::memcpy(&headerSize,data,sizeof(headerSize));
    if(format==CF_DIBV5 && headerSize!=sizeof(BITMAPV5HEADER)) return {};
    return decode({data,size});
}
} // namespace coop::capture_pin::clipboard_dib
