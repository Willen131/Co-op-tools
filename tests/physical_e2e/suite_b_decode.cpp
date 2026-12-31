// Purpose: inspect every frame of a locally exported MP4.
// Entry: verify_video.
// Scope: media foundation software reader, local fixtures only.
// Thread: synchronous controller.
// Ownership: frame pointers are valid only while buffers are locked.
// Failure: short, black, static or undecodable video fails.
#include "suite_b.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#pragma comment(lib,"mfplat.lib")
#pragma comment(lib,"mfreadwrite.lib")
#pragma comment(lib,"mfuuid.lib")
namespace physical::first {
using Microsoft::WRL::ComPtr;
Result verify_video(const fs::path& path) {
    if(!fs::is_regular_file(path) || fs::file_size(path)<128 || FAILED(MFStartup(MF_VERSION)))
        return {false,"MP4 unavailable"};
    struct Stop {~Stop(){MFShutdown();}} stop;
    ComPtr<IMFAttributes> settings;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type,actual;
    constexpr DWORD stream=static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    UINT w{},h{};
    if(FAILED(MFCreateAttributes(&settings,1)) ||
       FAILED(settings->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING,TRUE)) ||
       FAILED(MFCreateSourceReaderFromURL(path.c_str(),settings.Get(),&reader)) ||
       FAILED(MFCreateMediaType(&type)) || FAILED(type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video)) ||
       FAILED(type->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_RGB32)) ||
       FAILED(reader->SetCurrentMediaType(stream,nullptr,type.Get())) ||
       FAILED(reader->GetCurrentMediaType(stream,&actual)) ||
       FAILED(MFGetAttributeSize(actual.Get(),MF_MT_FRAME_SIZE,&w,&h)) || w!=448 || h!=288)
        return {false,"unexpected video format or crop dimensions"};
    int frames=0,black=0,moving=0,markers=0;
    int low=int(w),high=0;
    std::vector<BYTE> previous;
    bool ended=false;
    for(int iteration=0;iteration<600;++iteration) {
        DWORD flags{};
        LONGLONG timestamp{};
        ComPtr<IMFSample> sample;
        if(FAILED(reader->ReadSample(stream,0,nullptr,&flags,&timestamp,&sample)) ||
           flags&(MF_SOURCE_READERF_ERROR|MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) break;
        if(flags&MF_SOURCE_READERF_ENDOFSTREAM) {ended=true;break;}
        if(!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        BYTE* pixels{};
        DWORD bytes{};
        if(FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&pixels,nullptr,&bytes))) break;
        struct Unlock {IMFMediaBuffer* b;~Unlock(){b->Unlock();}} unlock{buffer.Get()};
        if(bytes!=w*h*4) break;
        int bright=0,delta=0,marker=0,sum=0;
        for(UINT i=0;i<bytes;i+=4) {
            auto p=pixels+i;
            if(p[0]+p[1]+p[2]>68) ++bright;
            if(!previous.empty() && std::abs(int(previous[i+2])-p[2])>60) ++delta;
            if(p[2]>180 && p[0]>140 && p[1]<90) {++marker;sum+=int(i/4%w);}
        }
        if(marker>120) {
            ++markers;
            low=std::min(low,sum/marker);
            high=std::max(high,sum/marker);
        }
        ++frames;
        black+=bright<128;
        moving+=delta>=80;
        previous.assign(pixels,pixels+bytes);
    }
    return {ended && frames>=30 && !black && moving>=8 && markers>=15 && high-low>45,
        J{{"end_of_stream",ended},{"frames",frames},{"black",black},{"changed_frames",moving},
          {"marker_frames",markers},{"motion_px",high-low},{"bytes",fs::file_size(path)}}.dump()};
}
}
