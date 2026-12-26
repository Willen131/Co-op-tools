// Purpose: FFmpeg H.264 capture cache, random access and synchronized export
// Entry: Recording, Renderer, exportClip
// Layer: L4 capture_studio
// Thread: One owner at a time, cancellable worker
// Ownership: RAII codecs, delete-on-close cache, atomic destination commit
// License: GPL-3.0
#include "media.h"
#include <objbase.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
#include <webp/encode.h>
}

namespace coop::capture_studio {
StudioError classifyException(std::exception_ptr ep) noexcept {
    if (!ep) return StudioError::Unknown;
    try {
        std::rethrow_exception(ep);
    } catch (const StudioException& e) {
        return e.code;
    } catch (const std::exception& e) {
        const std::string_view msg = e.what() ? e.what() : "";
        if (msg.find("cancelled") != msg.npos) return StudioError::Cancelled;
        if (msg.find("no captions") != msg.npos) return StudioError::NoSubtitlesInRange;
        if (msg.find("chat GIF") != msg.npos) return StudioError::ChatGifTooLarge;
        if (msg.find("hevc") != msg.npos || msg.find("HEVC") != msg.npos) return StudioError::HevcUnsupported;
        if (msg.find("no frames") != msg.npos) return StudioError::NoFrames;
        if (msg.find("dimensions") != msg.npos) return StudioError::InvalidDimensions;
        return StudioError::Unknown;
    } catch (...) {
        return StudioError::Unknown;
    }
}

namespace {
void require(bool ok, const char* what, StudioError code = StudioError::Unknown) {
    if (!ok) throw StudioException(code, what);
}
[[noreturn]] void throwWin32(DWORD err, const char* what) {
    StudioError code = StudioError::Unknown;
    if (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL) code = StudioError::DiskFull;
    else if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) code = StudioError::DestinationLocked;
    else if (err == ERROR_ACCESS_DENIED || err == ERROR_WRITE_PROTECT ||
             err == ERROR_PATH_NOT_FOUND || err == ERROR_INVALID_NAME) code = StudioError::AccessDenied;
    else if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS) code = StudioError::DestinationExists;
    throw StudioException(code, what, err, 0);
}
void av(int code) {
    if (code >= 0) return;
    char error[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, error, sizeof error);
    const StudioError kind = code == AVERROR(ENOSPC) ? StudioError::DiskFull : StudioError::Unknown;
    throw StudioException(kind, error, 0, code);
}

class File {
    HANDLE handle = INVALID_HANDLE_VALUE;
    static fs::path tempPath(const fs::path& dir, const wchar_t* ext) {
        GUID id{};
        require(SUCCEEDED(CoCreateGuid(&id)), "GUID");
        wchar_t name[48]{};
        StringFromGUID2(id, name, 48);
        return dir / (std::wstring(name) + ext);
    }
public:
    fs::path path;
    DWORD lastError = 0;
    explicit File(const fs::path& dir, bool temporary = true, const wchar_t* ext = L".tmp") {
        path = tempPath(dir, ext);
        handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            temporary ? FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE : FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            lastError = GetLastError();
            throwWin32(lastError, "CreateFile");
        }
    }
    File(const File&) = delete;
    ~File() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
    void discard() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }
    void flushAndClose() {
        if (!FlushFileBuffers(handle)) {
            lastError = GetLastError();
            throwWin32(lastError, "Flush");
        }
        if (!CloseHandle(handle)) throwWin32(GetLastError(), "Close");
        handle = INVALID_HANDLE_VALUE;
    }
    void commit(const fs::path& output, bool allowOverwrite, std::stop_token stop) {
        flushAndClose();
        const DWORD flags = MOVEFILE_WRITE_THROUGH | (allowOverwrite ? MOVEFILE_REPLACE_EXISTING : 0u);
        if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
        if (MoveFileExW(path.c_str(), output.c_str(), flags) != 0) return;
        DWORD err = GetLastError();
        if (err == ERROR_NOT_SAME_DEVICE) {
            // Only enter the cleanup scope after CREATE_NEW proves ownership.
            File staged(output.parent_path(),false,L".part");
            try {
                handle=CreateFileW(path.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,
                                   FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
                if (handle==INVALID_HANDLE_VALUE) throwWin32(GetLastError(),"Open export");
                std::vector<unsigned char> buffer(256*1024);
                for (;;) {
                    if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
                    DWORD bytes=0;
                    if (!ReadFile(handle,buffer.data(),DWORD(buffer.size()),&bytes,nullptr))
                        throwWin32(GetLastError(),"Read export");
                    if (!bytes) break;
                    staged.write(buffer.data(),bytes);
                }
                discard();
                staged.flushAndClose();
                if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
                if (!MoveFileExW(staged.path.c_str(),output.c_str(),flags))
                    throwWin32(GetLastError(),"Destination exists or inaccessible");
            } catch (...) {
                staged.discard();
                DeleteFileW(staged.path.c_str());
                throw;
            }
            DeleteFileW(path.c_str());
            return;
        }
        lastError = err;
        throwWin32(err, "Destination exists or inaccessible");
    }
    int64_t seek(int64_t pos, DWORD from = FILE_BEGIN) {
        LARGE_INTEGER offset{}, result{};
        offset.QuadPart = pos;
        if (!SetFilePointerEx(handle, offset, &result, from)) {
            lastError = GetLastError();
            throwWin32(lastError, "seek");
        }
        return result.QuadPart;
    }
    void write(const void* bytes, size_t size) {
        DWORD done = 0;
        if (size > MAXDWORD || !WriteFile(handle, bytes, DWORD(size), &done, nullptr) || done != size) {
            lastError = GetLastError();
            throwWin32(lastError, "write");
        }
    }
    void read(void* bytes, size_t size) {
        DWORD done = 0;
        if (size > MAXDWORD || !ReadFile(handle, bytes, DWORD(size), &done, nullptr) || done != size) {
            lastError = GetLastError();
            throwWin32(lastError, "read");
        }
    }
};
template<auto Release> struct Free {
    template<class T> void operator()(T* p) const { Release(&p); }
};
template<class T> T* allocated(T* p) {
    if (!p) throw std::bad_alloc();
    return p;
}
using Context=std::unique_ptr<AVCodecContext,Free<avcodec_free_context>>;
using Frame=std::unique_ptr<AVFrame,Free<av_frame_free>>;
using Packet=std::unique_ptr<AVPacket,Free<av_packet_free>>;
using Scale=std::unique_ptr<SwsContext,decltype(&sws_freeContext)>;
struct Encoder {
    Context ctx;
    Frame frame{allocated(av_frame_alloc())};
    Packet packet{allocated(av_packet_alloc())};
    Scale scale{nullptr,sws_freeContext};
    AVStream* stream=nullptr;
    int srcWidth=0,srcHeight=0;

    Encoder(const char* name, int w, int h, int frequency, AVFormatContext* mux=nullptr,int inputW=0,int inputH=0) {
        const bool isHevc = std::string_view(name) == "hevc_mf";
        const AVCodec* codec=avcodec_find_encoder_by_name(name);
        require(codec!=nullptr,name,isHevc?StudioError::HevcUnsupported:StudioError::Unknown);
        ctx.reset(allocated(avcodec_alloc_context3(codec)));
        if (mux && (mux->oformat->flags & AVFMT_GLOBALHEADER)) ctx->flags|=AV_CODEC_FLAG_GLOBAL_HEADER;
        if (codec->type==AVMEDIA_TYPE_AUDIO) {
            ctx->sample_rate=rate;
            av_channel_layout_default(&ctx->ch_layout,2);
            ctx->sample_fmt=codec->id==AV_CODEC_ID_OPUS?AV_SAMPLE_FMT_FLT:AV_SAMPLE_FMT_FLTP;
            ctx->bit_rate=128000;
            ctx->time_base={1,rate};
            av(avcodec_open2(ctx.get(),codec,nullptr));
            frame->format=ctx->sample_fmt;
            frame->sample_rate=rate;
            av(av_channel_layout_copy(&frame->ch_layout,&ctx->ch_layout));
            frame->nb_samples=ctx->frame_size;
        } else {
            ctx->width=w;
            ctx->height=h;
            ctx->time_base={1,frequency};
            ctx->framerate={frequency,1};
            ctx->gop_size=frequency;
            ctx->max_b_frames=0;
            ctx->thread_count=4;
            ctx->pix_fmt=codec->id==AV_CODEC_ID_GIF ? AV_PIX_FMT_PAL8 :
                codec->id==AV_CODEC_ID_HEVC?AV_PIX_FMT_NV12:AV_PIX_FMT_YUV420P;
            if (codec->id==AV_CODEC_ID_H264) {
                av(av_opt_set(ctx->priv_data,"preset",mux?"veryfast":"ultrafast",0));
                av(av_opt_set(ctx->priv_data,"tune","zerolatency",0));
                av(av_opt_set(ctx->priv_data,"crf",mux?"18":"14",0));
            } else if (codec->id==AV_CODEC_ID_HEVC) {
                ctx->bit_rate=std::clamp<int64_t>(int64_t(w)*h*4,1000000,50000000);
                const int optErr = av_opt_set(ctx->priv_data,"hw_encoding","1",0);
                if (optErr < 0) throw StudioException(StudioError::HevcUnsupported,"HEVC hardware encoder unavailable",0,optErr);
            } else if (codec->id==AV_CODEC_ID_VP9) {
                ctx->bit_rate=0;
                av(av_opt_set(ctx->priv_data,"crf","28",0));
                av(av_opt_set(ctx->priv_data,"cpu-used","5",0));
                av(av_opt_set(ctx->priv_data,"deadline","realtime",0));
                av(av_opt_set(ctx->priv_data,"lag-in-frames","0",0));
            }
            const int openErr = avcodec_open2(ctx.get(),codec,nullptr);
            if (openErr < 0) {
                if (isHevc || codec->id == AV_CODEC_ID_HEVC)
                    throw StudioException(StudioError::HevcUnsupported,"HEVC hardware encoder unavailable",0,openErr);
                av(openErr);
            }
            frame->format=ctx->pix_fmt;
            frame->width=w;
            frame->height=h;
            srcWidth=inputW?inputW:w;
            srcHeight=inputH?inputH:h;
            if (ctx->pix_fmt!=AV_PIX_FMT_PAL8)
                scale.reset(allocated(sws_getContext(srcWidth,srcHeight,AV_PIX_FMT_BGRA,w,h,ctx->pix_fmt,
                                                SWS_BILINEAR,nullptr,nullptr,nullptr)));
        }
        av(av_frame_get_buffer(frame.get(),32));
        if (mux) {
            stream=allocated(avformat_new_stream(mux,nullptr));
            stream->time_base=ctx->time_base;
            if (w) stream->avg_frame_rate=ctx->framerate;
            av(avcodec_parameters_from_context(stream->codecpar,ctx.get()));
        }
    }
    template<class F> void send(AVFrame* input, F&& receive) {
        av(avcodec_send_frame(ctx.get(),input));
        for (;;) {
            const int r=avcodec_receive_packet(ctx.get(),packet.get());
            if (r==AVERROR(EAGAIN) || r==AVERROR_EOF) break;
            av(r);
            receive(packet.get());
            av_packet_unref(packet.get());
        }
    }
    // A stable color cube plus a finer neutral ramp keeps UI grays neutral.
    // Screen-space ordered dithering avoids crawling noise on static gradients.
    void palette(const uint32_t* pixels) {
        auto colors=reinterpret_cast<uint32_t*>(frame->data[1]);
        for (int i=0;i<216;++i)
            colors[i]=0xff000000u | ((i/36*51)<<16) | ((i/6%6*51)<<8) | (i%6*51);
        for (int i=0;i<40;++i) colors[216+i]=0xff000000u | (i*255/39)*0x10101;
        constexpr int bayer[4][4]={{0,8,2,10},{12,4,14,6},{3,11,1,9},{15,7,13,5}};
        for (int y=0;y<ctx->height;++y) {
            auto row=frame->data[0]+y*frame->linesize[0];
            auto src=pixels+(y*srcHeight/ctx->height)*srcWidth;
            for (int x=0;x<ctx->width;++x) {
                auto pixel=src[x*srcWidth/ctx->width];
                int r=(pixel>>16)&255,g=(pixel>>8)&255,b=pixel&255;
                int threshold=bayer[y%4][x%4]*16+7;
                auto quant=[&](int channel){return (channel*5+threshold)/255;};
                row[x]=uint8_t(std::max({r,g,b})-std::min({r,g,b})<12?
                    216+((r+g+b)*13+threshold)/255:quant(r)*36+quant(g)*6+quant(b));
            }
        }
    }
    template<class F> void video(const uint32_t* pixels,int index,F&& receive) {
        av(av_frame_make_writable(frame.get()));
        const uint8_t* src[]{reinterpret_cast<const uint8_t*>(pixels)};
        int pitch[]{srcWidth*4};
        if (ctx->pix_fmt==AV_PIX_FMT_PAL8) palette(pixels);
        else require(sws_scale(scale.get(),src,pitch,0,srcHeight,frame->data,frame->linesize)==ctx->height,"sws");
        frame->pts=index;
        frame->duration=1;
        send(frame.get(),receive);
    }
};
}

struct Recording::Data {
    File video, audio;
    std::mutex videoIoLock, audioIoLock;
    mutable std::mutex decoderLock;
    struct Entry { int64_t offset; int bytes, key; };
    std::vector<Entry> entries;
    int64_t samples=0;
    std::vector<float> audioPeak;
    std::vector<double> audioEnergy;
    std::vector<uint8_t> peakDirty;
    std::unique_ptr<Encoder> encoder;
    Context decoder;
    Frame frame{allocated(av_frame_alloc())};
    Packet packet{allocated(av_packet_alloc())};
    Scale scale{nullptr,sws_freeContext};
    int scaleW=0, scaleH=0;
    int64_t decodedOffset=-1;
    int next=-1;
    struct Job { int index; Pixels pixels; };
    std::deque<Job> jobs;
    std::mutex lock;
    std::condition_variable changed;
    bool closing=false;
    std::exception_ptr error;
    std::thread worker;
    void readAudioUnlocked(int64_t start, std::span<float> dst) {
        std::fill(dst.begin(), dst.end(), 0.f);
        if (start >= samples) return;
        audio.seek(start * 8);
        audio.read(dst.data(), std::min(size_t(samples - start) * 2, dst.size()) * 4);
    }
    void accumulateAudio(int frameSamples, int64_t startPair, std::span<const float> cur, std::span<const float> prev) {
        const size_t totalPairs = cur.size() / 2;
        size_t offset = 0;
        while (offset < totalPairs) {
            const int64_t pair = startPair + int64_t(offset);
            const size_t f = size_t(pair / frameSamples);
            if (f >= audioPeak.size()) {
                audioPeak.resize(f + 1, 0.f);
                audioEnergy.resize(f + 1, 0.0);
                peakDirty.resize(f + 1, 0);
            }
            const size_t inFrame = size_t(pair % frameSamples);
            const size_t n = std::min(totalPairs - offset, size_t(frameSamples) - inFrame);
            const float origPeak = audioPeak[f];
            float blockMaxNew = 0.f;
            double energyDelta = 0.0;
            bool loweredPeak = false;
            for (size_t i = 0; i < n; ++i) {
                const size_t idx = (offset + i) * 2;
                const float nl = cur[idx], nr = cur[idx + 1];
                const float nAbs = std::max(std::abs(nl), std::abs(nr));
                if (nAbs > blockMaxNew) blockMaxNew = nAbs;
                energyDelta += double(nl) * nl + double(nr) * nr;
                if (!prev.empty()) {
                    const float ol = prev[idx], orr = prev[idx + 1];
                    energyDelta -= double(ol) * ol + double(orr) * orr;
                    if (origPeak > 0.f && std::max(std::abs(ol), std::abs(orr)) >= origPeak && nAbs < origPeak)
                        loweredPeak = true;
                }
            }
            audioEnergy[f] = std::max(0.0, audioEnergy[f] + energyDelta);
            if (blockMaxNew > origPeak) {
                audioPeak[f] = blockMaxNew;
                peakDirty[f] = 0;
            } else if (blockMaxNew < origPeak && loweredPeak) {
                peakDirty[f] = 1;
            }
            offset += n;
        }
    }
    void store(AVPacket* encoded) {
        const bool key=(encoded->flags&AV_PKT_FLAG_KEY)!=0;
        require(encoded->pts>=int64_t(entries.size()) && encoded->pts<INT_MAX &&
                (entries.empty()?key && encoded->pts==0:true),"invalid capture timestamp");
        const int index=int(encoded->pts);
        if (!entries.empty()) entries.resize(index,entries.back());
        entries.push_back({video.seek(0,FILE_CURRENT),encoded->size,key?index:entries.back().key});
        video.write(encoded->data,encoded->size);
    }
    void encode() noexcept {
        try {
            auto write=[this](AVPacket* pkt){store(pkt);};
            for (;;) {
                std::unique_lock guard(lock);
                changed.wait(guard,[&]{return closing || !jobs.empty();});
                if (jobs.empty()) break;
                auto job=std::move(jobs.front());
                jobs.pop_front();
                guard.unlock();
                changed.notify_one();
                encoder->video(job.pixels.data(),job.index,write);
            }
            encoder->send(nullptr,write);
        } catch (...) {
            std::lock_guard guard(lock);
            error=std::current_exception();
            changed.notify_all();
        }
    }
    void join() {
        { std::lock_guard guard(lock); closing=true; }
        changed.notify_all();
        if (worker.joinable()) worker.join();
    }
    ~Data() { join(); }
    Data(const fs::path& dir,int w,int h,int frequency):video(dir),audio(dir),
        encoder(std::make_unique<Encoder>("libx264",w,h,frequency)), worker([this]{encode();}) {}
};

Recording::Recording(const fs::path& dir,int w,int h,bool soundEnabled,int frequency):
    width(w),height(h),frameRate(frequency),frameSamples(frequency==60?800:1600),audio(soundEnabled) {
    require(frequency==30 || frequency==60,"frame rate",StudioError::InvalidDimensions);
    require(w>=16 && h>=16 && w<=16382 && h<=16382 && !(w%2 || h%2),"dimensions",StudioError::InvalidDimensions);
    fs::create_directories(dir);
    data=std::make_unique<Data>(dir,w,h,frequency);
}
Recording::~Recording()=default;

void Recording::append(const uint32_t* pixels,int index) {
    auto& d=*data;
    require(d.encoder && pixels && index>=count() && index<frameRate*86400,"frame");
    if (!count()) index=0;
    {
        std::unique_lock guard(d.lock);
        d.changed.wait(guard,[&]{return d.error || d.jobs.size()<3;});
        if (d.error) std::rethrow_exception(d.error);
        d.jobs.push_back({index, Pixels(pixels,pixels+size_t(width)*height)});
    }
    d.changed.notify_one();
    peaks.resize(index+1);
}

void Recording::repeat(int frame) {
    require(data->encoder && count() && frame>=count() && frame<frameRate*86400,"repeat");
    peaks.resize(frame+1);
}

void Recording::sound(int64_t at,std::span<const float> input) {
    auto& d=*data;
    require(audio && d.encoder && at>=0 && at<=86400LL*rate,"audio clock");
    require(input.size()%2==0,"stereo");
    if (at<d.samples) input=input.subspan(std::min(input.size(),2*size_t(d.samples-at)));
    if (input.empty()) return;
    const int64_t writeAt=std::max(at,d.samples);
    d.audio.seek(writeAt*8);
    d.audio.write(input.data(),input.size_bytes());
    d.accumulateAudio(frameSamples,writeAt,input,{});
    d.samples=writeAt+int64_t(input.size()/2);
}

void Recording::readAudio(int64_t start,std::span<float> dst) {
    auto& d=*data;
    require(start>=0 && dst.size()%2==0,"audio start");
    std::lock_guard guard(d.audioIoLock);
    d.readAudioUnlocked(start,dst);
}
void Recording::mix(int64_t at,std::span<float> input) {
    auto& d=*data;
    require(audio && d.encoder && at>=0 && at<=86400LL*rate && input.size()%2==0,"mix clock");
    if (input.empty()) return;
    std::array<float,4096> old{};
    while (!input.empty()) {
        auto block=input.first(std::min(old.size(),input.size()));
        const bool overlap=at<d.samples;
        if (overlap) {
            d.readAudioUnlocked(at,std::span(old).first(block.size()));
            for (size_t i=0;i<block.size();++i) block[i]=std::clamp(old[i]+block[i],-1.f,1.f);
        }
        d.audio.seek(at*8);
        d.audio.write(block.data(),block.size_bytes());
        d.accumulateAudio(frameSamples,at,block,overlap?std::span<const float>(old).first(block.size()):std::span<const float>{});
        at+=int64_t(block.size()/2);
        d.samples=std::max(at,d.samples);
        input=input.subspan(block.size());
    }
}

void Recording::editedAudio(const Edit& edit,int64_t at,std::span<float> out) {
    require(at>=0 && out.size()%2==0,"edited audio range");
    std::fill(out.begin(),out.end(),0.f);
    const auto available=int64_t(edit.end-edit.first)*frameSamples-at;
    if (available<=0 || out.empty()) return;
    out=out.first(2*std::min(size_t(available),out.size()/2));
    at+=int64_t(edit.first)*frameSamples;
    std::array<float,4096> scratch{};
    for (const auto& c : edit.clips) {
        if (c.deleted) continue;
        const int num=c.num(), den=c.den();
        require((num==1 && den==2) || (num==1 && den==1) || (num==3 && den==2) || (num==2 && den==1),"speed");
        const auto length=int64_t(c.size())*frameSamples;
        if (at>=length) { at-=length; continue; }
        const auto n=std::min(size_t(length-at),out.size()/2);
        const auto segStart=int64_t(c.begin)*frameSamples;
        const auto segEnd=int64_t(c.end)*frameSamples;
        if (num==1 && den==1) {
            readAudio(segStart+at,out.first(2*n));
        } else if (num==2 && den==1) {
            // An odd source frame count leaves half a frame of silence at 2x.
            const auto pos=segStart+at*2;
            const auto remaining=std::max<int64_t>(0,segEnd-pos);
            const auto valid=std::min(n,size_t(remaining/2));
            for (size_t offset=0;offset<valid;) {
                const auto chunk=std::min(valid-offset,scratch.size()/4);
                readAudio(pos+int64_t(offset)*2,std::span(scratch).first(4*chunk));
                for (size_t i=0;i<chunk;++i) for (size_t ch=0;ch<2;++ch)
                    out[2*(offset+i)+ch]=(scratch[4*i+ch]+scratch[4*i+2+ch])*.5f;
                offset+=chunk;
            }
        } else if (num==1 && den==2) {
            for (size_t offset=0;offset<n;) {
                const auto chunk=std::min<size_t>(n-offset,1024);
                const int64_t outBase=at+int64_t(offset);
                const int64_t sFirst=segStart+(outBase>>1);
                const int64_t sLast=segStart+((outBase+int64_t(chunk)-1)>>1)+1;
                const size_t toRead=size_t(std::max<int64_t>(0,std::min(sLast+1,segEnd)-sFirst));
                if (toRead>0) readAudio(sFirst,std::span(scratch).first(2*toRead));
                auto sampleAt=[&](int64_t s,size_t ch) -> float {
                    return (s>=sFirst && s<sFirst+int64_t(toRead))?scratch[2*size_t(s-sFirst)+ch]:0.f;
                };
                for (size_t i=0;i<chunk;++i) {
                    const int64_t outIdx=outBase+int64_t(i);
                    const int64_t s=segStart+(outIdx>>1);
                    for (size_t ch=0;ch<2;++ch) {
                        const float a=sampleAt(s,ch);
                        if ((outIdx&1)==0) out[2*(offset+i)+ch]=a;
                        else out[2*(offset+i)+ch]=(a+(s+1<segEnd?sampleAt(s+1,ch):a))*.5f;
                    }
                }
                offset+=chunk;
            }
        } else {
            // 1.5x (3/2): stateless anti-aliased 3-to-2 box filter.
            for (size_t offset=0;offset<n;) {
                const auto chunk=std::min<size_t>(n-offset,1024);
                const int64_t outBase=at+int64_t(offset);
                const int64_t sFirst=segStart+(outBase>>1)*3;
                const int64_t sLast=segStart+((outBase+int64_t(chunk)-1)>>1)*3+2;
                const size_t toRead=size_t(std::max<int64_t>(0,std::min(sLast+1,segEnd)-sFirst));
                if (toRead>0) readAudio(sFirst,std::span(scratch).first(2*toRead));
                auto sampleAt=[&](int64_t s,size_t ch) -> float {
                    return (s>=sFirst && s<sFirst+int64_t(toRead))?scratch[2*size_t(s-sFirst)+ch]:0.f;
                };
                for (size_t i=0;i<chunk;++i) {
                    const int64_t outIdx=outBase+int64_t(i);
                    const int64_t sBase=segStart+(outIdx>>1)*3;
                    for (size_t ch=0;ch<2;++ch) {
                        if ((outIdx&1)==0)
                            out[2*(offset+i)+ch]=(2.f*sampleAt(sBase,ch)+sampleAt(sBase+1,ch))*(1.f/3.f);
                        else
                            out[2*(offset+i)+ch]=(sampleAt(sBase+1,ch)+2.f*sampleAt(sBase+2,ch))*(1.f/3.f);
                    }
                }
                offset+=chunk;
            }
        }
        out=out.subspan(2*n);
        if (out.empty()) return;
        at=0;
    }
}

void Recording::trimDecoder() {
    auto& d=*data;
    std::lock_guard decLock(d.decoderLock);
    d.decoder.reset();
    av_frame_unref(d.frame.get());
    av_packet_unref(d.packet.get());
    d.scale.reset();
    d.scaleW=d.scaleH=0;
    d.decodedOffset=-1;
    d.next=-1;
}

void Recording::finish() {
    require(count()>0 && data->encoder,"no frames",StudioError::NoFrames);
    data->join();
    if (data->error) std::rethrow_exception(data->error);
    auto& d=*data;
    require(!d.entries.empty() && d.entries.size()<=peaks.size(),"capture length");
    d.entries.resize(peaks.size(),d.entries.back());
    d.encoder.reset();
    if (audio) {
        rms.assign(peaks.size(),0.f);
        std::vector<float> buf;
        const size_t n=std::min(peaks.size(),d.audioPeak.size());
        const double denom=double(2*frameSamples);
        for (size_t f=0;f<n;++f) {
            if (d.peakDirty[f]) {
                if (buf.empty()) buf.resize(size_t(2*frameSamples));
                readAudio(int64_t(f)*frameSamples,buf);
                float p=0.f;
                double e=0.0;
                for (float v:buf) { p=std::max(p,std::abs(v)); e+=double(v)*v; }
                peaks[f]=p;
                rms[f]=float(std::sqrt(e/denom));
            } else {
                peaks[f]=d.audioPeak[f];
                rms[f]=float(std::sqrt(std::max(0.0,d.audioEnergy[f])/denom));
            }
        }
        std::vector<float>{}.swap(d.audioPeak);
        std::vector<double>{}.swap(d.audioEnergy);
        std::vector<uint8_t>{}.swap(d.peakDirty);
    }
}

void Recording::decodeScaled(int index,int outW,int outH,Pixels& out) {
    auto& d=*data;
    std::lock_guard decLock(d.decoderLock);
    require(!d.encoder && index>=0 && index<count(),"decode index");
    const int targetW=outW>0?outW:width;
    const int targetH=outH>0?outH:height;
    try {
        if (!d.decoder) {
            const AVCodec* codec=avcodec_find_decoder(AV_CODEC_ID_H264);
            require(codec!=nullptr,"h264");
            Context dec(allocated(avcodec_alloc_context3(codec)));
            dec->thread_type=FF_THREAD_SLICE;
            dec->thread_count=std::clamp<int>(int(std::thread::hardware_concurrency()),1,4);
            av(avcodec_open2(dec.get(),codec,nullptr));
            d.decoder=std::move(dec);
            d.decodedOffset=-1;
            d.next=-1;
        }
        const int64_t targetOffset=d.entries[size_t(index)].offset;
        if (!d.frame->data[0] || d.decodedOffset!=targetOffset) {
            const int key=d.entries[size_t(index)].key;
            if (d.next>index || d.next<key) {
                avcodec_flush_buffers(d.decoder.get());
                d.decodedOffset=-1;
                d.next=key;
            }
            while (d.next<=index) {
                const auto& item=d.entries[size_t(d.next)];
                if (item.offset!=d.decodedOffset) {
                    av_packet_unref(d.packet.get());
                    av(av_new_packet(d.packet.get(),item.bytes));
                    {
                        std::lock_guard guard(d.videoIoLock);
                        d.video.seek(item.offset);
                        d.video.read(d.packet->data,size_t(item.bytes));
                    }
                    av(avcodec_send_packet(d.decoder.get(),d.packet.get()));
                    av(avcodec_receive_frame(d.decoder.get(),d.frame.get()));
                    d.decodedOffset=item.offset;
                }
                ++d.next;
            }
        }
        if (!d.scale || d.scaleW!=targetW || d.scaleH!=targetH) {
            d.scale.reset(allocated(sws_getContext(width,height,AVPixelFormat(d.frame->format),
                targetW,targetH,AV_PIX_FMT_BGRA,SWS_BILINEAR,nullptr,nullptr,nullptr)));
            d.scaleW=targetW;
            d.scaleH=targetH;
        }
        out.resize(size_t(targetW)*targetH+16);
        uint8_t* dst[]{reinterpret_cast<uint8_t*>(out.data())};
        int pitch[]{targetW*4};
        require(sws_scale(d.scale.get(),d.frame->data,d.frame->linesize,0,height,dst,pitch)==targetH,"decode scale");
        out.resize(size_t(targetW)*targetH);
    } catch (...) {
        d.next=-1;
        d.decodedOffset=-1;
        throw;
    }
}

void Recording::decode(int index,Pixels& out) {
    decodeScaled(index,width,height,out);
}

namespace {
struct CaptionBandCache {
    std::wstring text;
    int w{},h{},bandTop{},bandHeight{};
    int minX{},maxX{},minY{},maxY{};
    std::vector<uint32_t> premulBgra;
    const Cue* cuesData{};
    size_t cuesSize{},cursor{};
    int64_t lastMs{-1};
};
CaptionBandCache& captionCache() {
    thread_local CaptionBandCache cache;
    return cache;
}
void rasterizeCaptionBand(CaptionBandCache& cache,int w,int h,std::wstring_view text) {
    HDC dc=CreateCompatibleDC(nullptr);
    HFONT font=CreateFontW(-std::max(12,h/24),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    HBITMAP bitmap=nullptr;
    bool ok=false;
    if (dc && font) {
        auto oldFont=SelectObject(dc,font);
        const UINT flags=DT_CENTER|DT_WORDBREAK|DT_NOPREFIX;
        RECT measure{w/12,0,w-w/12,h};
        const int textH=DrawTextW(dc,text.data(),int(text.size()),&measure,flags|DT_CALCRECT);
        const int outline=std::max(1,h/500);
        const int rectTop=std::max(0,h-h/14-textH);
        const int rectBottom=h-h/14;
        const int bandTop=std::max(0,rectTop-outline);
        const int bandBottom=std::min(h,rectBottom+outline);
        const int bandH=bandBottom-bandTop;
        if (bandH>0) {
            BITMAPINFO info{};
            info.bmiHeader={sizeof(BITMAPINFOHEADER),w,-bandH,1,32,BI_RGB};
            void* bits=nullptr;
            bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
            if (bitmap && bits) {
                auto oldBmp=SelectObject(dc,bitmap);
                const size_t bandPixels=size_t(w)*bandH;
                RECT local{w/12,rectTop-bandTop,w-w/12,rectBottom-bandTop};
                auto drawGlyphs=[&] {
                    SetBkMode(dc,TRANSPARENT);
                    SetTextColor(dc,RGB(20,20,20));
                    for (int ox:{-outline,0,outline}) for (int oy:{-outline,0,outline}) {
                        RECT shadow=local;
                        OffsetRect(&shadow,ox,oy);
                        DrawTextW(dc,text.data(),int(text.size()),&shadow,flags);
                    }
                    SetTextColor(dc,RGB(255,255,255));
                    DrawTextW(dc,text.data(),int(text.size()),&local,flags);
                    GdiFlush();
                };
                memset(bits,0x00,bandPixels*4);
                drawGlyphs();
                std::vector<uint32_t> onBlack(bandPixels);
                memcpy(onBlack.data(),bits,bandPixels*4);
                memset(bits,0xff,bandPixels*4);
                drawGlyphs();
                const auto* onWhite=static_cast<const uint32_t*>(bits);
                cache.premulBgra.assign(bandPixels,0u);
                int minX=w,maxX=0,minY=bandH,maxY=0;
                for (int y=0;y<bandH;++y) {
                    const size_t rowOff=size_t(y)*w;
                    for (int x=0;x<w;++x) {
                        const uint32_t bk=onBlack[rowOff+x],wh=onWhite[rowOff+x];
                        const int bb=int(bk&255u),bg=int((bk>>8)&255u),br=int((bk>>16)&255u);
                        const int wb=int(wh&255u),wg=int((wh>>8)&255u),wr=int((wh>>16)&255u);
                        const int ab=std::clamp(255-(wb-bb),0,255);
                        const int ag=std::clamp(255-(wg-bg),0,255);
                        const int ar=std::clamp(255-(wr-br),0,255);
                        const uint32_t a=uint32_t((ar+ag+ab+1)/3);
                        if (!a) continue;
                        const uint32_t pb=uint32_t(std::min(bb,int(a)));
                        const uint32_t pg=uint32_t(std::min(bg,int(a)));
                        const uint32_t pr=uint32_t(std::min(br,int(a)));
                        cache.premulBgra[rowOff+x]=(a<<24)|(pr<<16)|(pg<<8)|pb;
                        minX=std::min(minX,x);maxX=std::max(maxX,x+1);
                        minY=std::min(minY,y);maxY=std::max(maxY,y+1);
                    }
                }
                cache.text.assign(text);
                cache.w=w;cache.h=h;
                cache.bandTop=bandTop;cache.bandHeight=bandH;
                cache.minX=minX<maxX?minX:0;cache.maxX=minX<maxX?maxX:0;
                cache.minY=minY<maxY?minY:0;cache.maxY=minY<maxY?maxY:0;
                SelectObject(dc,oldBmp);
                ok=true;
            }
        }
        SelectObject(dc,oldFont);
    }
    if (dc) DeleteDC(dc);
    if (bitmap) DeleteObject(bitmap);
    if (font) DeleteObject(font);
    require(ok,"caption bitmap");
}
void burnCaption(Pixels& pixels,int w,int h,const Edit& edit,int sourceFrame) {
    if (!edit.subtitlesEnabled || edit.cues.empty() || w<=0 || h<=0 || pixels.size()<size_t(w)*h) return;
    const auto ms=sourceFrame*1000LL/edit.frameRate;
    auto& cache=captionCache();
    if (cache.cuesData!=edit.cues.data() || cache.cuesSize!=edit.cues.size() || ms<cache.lastMs ||
        (cache.cursor>0 && cache.cursor<=edit.cues.size() && edit.cues[cache.cursor-1].end>ms)) {
        cache.cursor=0;
        cache.cuesData=edit.cues.data();
        cache.cuesSize=edit.cues.size();
    }
    cache.lastMs=ms;
    while (cache.cursor<edit.cues.size() && edit.cues[cache.cursor].end<=ms) ++cache.cursor;
    size_t firstActive=0,activeCount=0;
    for (size_t i=cache.cursor;i<edit.cues.size();++i) {
        const auto& cue=edit.cues[i];
        if (cue.start>ms) break;
        if (ms<cue.end) {
            if (!activeCount) firstActive=i;
            ++activeCount;
        }
    }
    if (!activeCount) return;
    std::wstring combined;
    std::wstring_view activeText;
    if (activeCount==1) {
        activeText=edit.cues[firstActive].text;
    } else {
        for (size_t i=firstActive;i<edit.cues.size();++i) {
            const auto& cue=edit.cues[i];
            if (cue.start>ms) break;
            if (ms<cue.end) {
                if (!combined.empty()) combined+=L'\n';
                combined+=cue.text;
            }
        }
        activeText=combined;
    }
    if (activeText.empty()) return;
    if (cache.w!=w || cache.h!=h || cache.text!=activeText)
        rasterizeCaptionBand(cache,w,h,activeText);
    for (int y=cache.minY;y<cache.maxY;++y) {
        uint32_t* dstRow=pixels.data()+size_t(cache.bandTop+y)*w;
        const uint32_t* srcRow=cache.premulBgra.data()+size_t(y)*w;
        for (int x=cache.minX;x<cache.maxX;++x) {
            const uint32_t px=srcRow[x],a=px>>24;
            if (!a) continue;
            if (a==255u) { dstRow[x]=px; continue; }
            const uint32_t d=dstRow[x],inv=255u-a;
            const uint32_t b=std::min(255u,(px&255u)+(((d&255u)*inv+127u)/255u));
            const uint32_t g=std::min(255u,((px>>8)&255u)+((((d>>8)&255u)*inv+127u)/255u));
            const uint32_t r=std::min(255u,((px>>16)&255u)+((((d>>16)&255u)*inv+127u)/255u));
            dstRow[x]=0xff000000u|(r<<16)|(g<<8)|b;
        }
    }
}
}

void Renderer::reset() noexcept {
    camera={};
    track.clear();
    next=0;
    lastPose={};
    owner=nullptr;
    cachedClips.clear();
    cachedDisabledClicks.clear();
    cachedFrameRate=0;
    cachedZoom=cachedTilt=false;
    cachedFactor=0;
    cachedClicksSize=0;
}

void Renderer::render(Recording& r,const Edit& edit,int index,Pixels& result,int outWidth,int outHeight) {
    auto clipsEqual=[](const std::vector<Segment>& a,const std::vector<Segment>& b) {
        if (a.size()!=b.size()) return false;
        for (size_t i=0;i<a.size();++i)
            if (a[i].begin!=b[i].begin || a[i].end!=b[i].end || a[i].num()!=b[i].num() ||
                a[i].den()!=b[i].den() || a[i].deleted!=b[i].deleted) return false;
        return true;
    };
    const bool sameConfig=owner==&r && cachedFrameRate==r.frameRate &&
        cachedZoom==edit.zoom && cachedTilt==edit.tilt && cachedFactor==edit.factor &&
        cachedClicksSize==r.clicks.size() && cachedDisabledClicks==edit.disabledClicks &&
        clipsEqual(cachedClips,edit.clips);
    if (!sameConfig) {
        reset();
        owner=&r;
        cachedClips=edit.clips;
        cachedDisabledClicks=edit.disabledClicks;
        cachedFrameRate=r.frameRate;
        cachedZoom=edit.zoom;
        cachedTilt=edit.tilt;
        cachedFactor=edit.factor;
        cachedClicksSize=r.clicks.size();
    }
    if (index<next-1) { camera={}; next=0; lastPose={}; }
    if (!next && edit.zoom) {
        track.clear();
        for (size_t ci=0;ci<r.clicks.size();++ci) {
            if (!edit.isClickEnabled(ci)) continue;
            auto click=r.clicks[ci];
            if (edit.selected(click.frame)<0) continue;
            click.frame=edit.output(click.frame);
            track.push_back(click);
        }
    }
    Pose pose=lastPose;
    if (edit.zoom && next<=index) {
        const int lead=r.frameRate*7/30;
        const int settle=r.frameRate*6;
        auto earliestRelevant=[&](int target) -> int {
            if (track.empty()) return target;
            auto it=std::upper_bound(track.begin(),track.end(),target+lead,
                [](int value,const Click& c){ return value<c.frame; });
            if (it==track.begin()) return target;
            --it;
            if (target-it->frame>=settle) return target;
            while (it!=track.begin() && it->frame-std::prev(it)->frame<settle) --it;
            return std::max(0,it->frame-lead);
        };
        if (!next) {
            next=std::min(index,earliestRelevant(index));
        } else if (index-next>settle) {
            const int jumpTo=earliestRelevant(index);
            if (jumpTo>next+settle) {
                camera={};
                next=std::min(index,jumpTo);
            }
        }
        while (next<=index) {
            int frame=edit.source(next);
            auto after=std::upper_bound(r.motion.begin(),r.motion.end(),frame,
                [](int value,const Click& point){return value<point.frame;});
            const Click* pointer=after==r.motion.begin()?nullptr:&*std::prev(after);
            if (pointer && (frame-pointer->frame>r.frameRate/6 ||
                            edit.selected(pointer->frame)!=edit.selected(frame))) pointer=nullptr;
            pose=camera.advance(next++,track,edit.tilt,edit.factor,r.frameRate,pointer);
        }
        lastPose=pose;
    } else if (!edit.zoom) {
        pose={};
    }
    const auto [autoW,autoH]=edit.outputDimensions(r.width,r.height);
    const int targetW=(outWidth>0 && outHeight>0)?outWidth:autoW;
    const int targetH=(outWidth>0 && outHeight>0)?outHeight:autoH;
    const int srcFrame=edit.source(index);
    const bool needProject=edit.canvas || edit.zoom || edit.aspectMode!=0;
    if (needProject) {
        r.decode(srcFrame,source);
        std::span<const Click> rings{};
        if (edit.zoom && edit.ripples && !track.empty()) {
            auto before=[](int value,const Click& point){return value<point.frame;};
            auto endIt=std::upper_bound(track.begin(),track.end(),index,before);
            auto beginIt=std::upper_bound(track.begin(),endIt,index-r.frameRate/2,before);
            rings=std::span<const Click>(beginIt,endIt);
        }
        project(source,result,r.width,r.height,pose,edit.canvas,edit.theme,
                rings,index,r.frameRate,targetW,targetH,edit.canvasInset,edit.canvasScale);
    } else {
        r.decodeScaled(srcFrame,targetW,targetH,result);
    }
    if (edit.subtitlesEnabled && !edit.cues.empty())
        burnCaption(result,targetW,targetH,edit,srcFrame);
}

namespace {
struct FileCleanup {
    File& file;
    bool committed=false;
    ~FileCleanup() {
        if (!committed) {
            const auto path=file.path.c_str();
            // File is still exclusively owned, close it before unlinking.
            file.discard();
            DeleteFileW(path);
        }
    }
};
std::vector<uint8_t> extractAnnexBSpsPps(std::span<const uint8_t> data) {
    std::vector<uint8_t> out;
    const size_t n=data.size();
    auto findStart=[&](size_t from,size_t& prefixLen) -> size_t {
        for (size_t i=from;i+3<n;++i) {
            if (data[i]==0 && data[i+1]==0) {
                if (data[i+2]==1) { prefixLen=3; return i; }
                if (i+4<n && data[i+2]==0 && data[i+3]==1) { prefixLen=4; return i; }
            }
        }
        return n;
    };
    size_t prefix=0;
    size_t pos=findStart(0,prefix);
    while (pos<n) {
        const size_t nalStart=pos+prefix;
        size_t nextPrefix=0;
        const size_t nextPos=findStart(nalStart,nextPrefix);
        if (nalStart<nextPos) {
            const uint8_t nalType=data[nalStart]&0x1fu;
            if (nalType==7 || nalType==8) {
                const uint8_t sc[4]{0,0,0,1};
                out.insert(out.end(),sc,sc+4);
                out.insert(out.end(),data.begin()+ptrdiff_t(nalStart),data.begin()+ptrdiff_t(nextPos));
            }
        }
        pos=nextPos;
        prefix=nextPrefix;
    }
    return out;
}

struct Mux {
    std::unique_ptr<AVFormatContext,decltype(&avformat_free_context)> ctx{nullptr,avformat_free_context};
    struct IoFree {
        void operator()(AVIOContext* p) const { av_freep(&p->buffer); avio_context_free(&p); }
    };
    std::unique_ptr<AVIOContext,IoFree> io;
    static int write(void* file,const uint8_t* bytes,int n) noexcept {
        auto* f=static_cast<File*>(file);
        try { f->write(bytes,size_t(n)); return n; }
        catch (...) {
            if (f->lastError==ERROR_DISK_FULL || f->lastError==ERROR_HANDLE_DISK_FULL)
                return AVERROR(ENOSPC);
            return AVERROR(EIO);
        }
    }
    static int64_t seek(void* file,int64_t offset,int whence) noexcept {
        try {
            if (whence<0 || whence>2) return AVERROR(ENOSYS);
            return static_cast<File*>(file)->seek(offset,DWORD(whence));
        } catch (...) { return AVERROR(EIO); }
    }
    Mux(File& file,const char* name) {
        AVFormatContext* raw=nullptr;
        av(avformat_alloc_output_context2(&raw,nullptr,name,nullptr));
        ctx.reset(raw);
        auto buf=static_cast<uint8_t*>(allocated(av_malloc(65536)));
        io.reset(avio_alloc_context(buf,65536,1,&file,nullptr,write,seek));
        if (!io) { av_free(buf); throw std::bad_alloc(); }
        ctx->pb=io.get();
        ctx->flags|=AVFMT_FLAG_CUSTOM_IO;
    }
    void put(Encoder& encoder,AVPacket* p) {
        p->stream_index=encoder.stream->index;
        av_packet_rescale_ts(p,encoder.ctx->time_base,encoder.stream->time_base);
        av(av_interleaved_write_frame(ctx.get(),p));
    }
};

// WebP animation is RIFF with independently decodable VP8 keyframes.
// Keep only one encoded frame resident and patch the container length at close.
struct WebP {
    File& file;
    int width,height,frequency;
    int frames=0;
    void tag(const char* s) { file.write(s,4); }
    void le(unsigned value,int n=4) { file.write(&value,n); }
    WebP(File& f,int w,int h,int hz):file(f),width(w),height(h),frequency(hz) {
        tag("RIFF"); le(0); tag("WEBP"); tag("VP8X"); le(10); le(2); le(w-1,3); le(h-1,3);
        tag("ANIM"); le(6); le(0); le(0,2);
    }
    void put(Pixels& pixels) {
        uint8_t* bytes=nullptr;
        // GDI text leaves zero alpha. Studio exports an opaque screen surface.
        for (auto& pixel:pixels) pixel|=0xff000000;
        const size_t n=WebPEncodeBGRA(reinterpret_cast<const uint8_t*>(pixels.data()),width,height,width*4,86,&bytes);
        std::unique_ptr<uint8_t,decltype(&WebPFree)> encoded(bytes,WebPFree);
        require(n>=20 && n<MAXDWORD-16 && !memcmp(bytes+12,"VP8 ",4),"WebP frame");
        tag("ANMF"); le(unsigned(n-12+16));
        le(0,3); le(0,3); le(width-1,3); le(height-1,3);
        le(unsigned(((frames+1)*1000LL+frequency/2)/frequency-(frames*1000LL+frequency/2)/frequency),3);
        le(2,1);
        file.write(bytes+12,n-12);
        ++frames;
        require(file.seek(0,FILE_CURRENT)<=0xfffffffeLL,"WebP exceeds RIFF limit",StudioError::MediaLimit);
    }
    void finish(int n) {
        require(frames==n,"WebP count");
        auto length=file.seek(0,FILE_CURRENT);
        file.seek(4);
        le(unsigned(length-8));
    }
};
}

void Recording::streamCopyMp4(std::stop_token stop,const fs::path& output,bool allowOverwrite) {
    auto& d=*data;
    require(!d.encoder && count()>0,"no frames",StudioError::NoFrames);
    if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
    File file(output.parent_path(),false);
    FileCleanup cleanup{file};
    try {
        Mux mux(file,"mp4");
        AVStream* vstream=allocated(avformat_new_stream(mux.ctx.get(),nullptr));
        vstream->codecpar->codec_type=AVMEDIA_TYPE_VIDEO;
        vstream->codecpar->codec_id=AV_CODEC_ID_H264;
        vstream->codecpar->width=width;
        vstream->codecpar->height=height;
        vstream->codecpar->format=AV_PIX_FMT_YUV420P;
        vstream->time_base={1,frameRate};
        vstream->avg_frame_rate={frameRate,1};
        {
            const auto& firstEntry=d.entries[0];
            std::vector<uint8_t> firstPkt(size_t(firstEntry.bytes));
            {
                std::lock_guard guard(d.videoIoLock);
                d.video.seek(firstEntry.offset);
                d.video.read(firstPkt.data(),firstPkt.size());
            }
            const auto extra=extractAnnexBSpsPps(firstPkt);
            if (!extra.empty()) {
                vstream->codecpar->extradata=static_cast<uint8_t*>(
                    allocated(av_mallocz(extra.size()+AV_INPUT_BUFFER_PADDING_SIZE)));
                memcpy(vstream->codecpar->extradata,extra.data(),extra.size());
                vstream->codecpar->extradata_size=int(extra.size());
            }
        }
        std::unique_ptr<Encoder> aenc;
        if (audio) aenc=std::make_unique<Encoder>("aac",0,0,frameRate,mux.ctx.get());
        av(avformat_write_header(mux.ctx.get(),nullptr));
        auto putAudio=[&](AVPacket* p){ mux.put(*aenc,p); };
        Packet pkt{allocated(av_packet_alloc())};
        const int totalFrames=count();
        const int64_t totalSamples=int64_t(totalFrames)*frameSamples;
        int64_t sample=0;
        std::vector<float> stereo(aenc?size_t(2*aenc->ctx->frame_size):0);
        for (int i=0;i<totalFrames;) {
            if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
            int j=i+1;
            const auto& item=d.entries[size_t(i)];
            while (j<totalFrames && d.entries[size_t(j)].offset==item.offset) ++j;
            av_packet_unref(pkt.get());
            av(av_new_packet(pkt.get(),item.bytes));
            {
                std::lock_guard guard(d.videoIoLock);
                d.video.seek(item.offset);
                d.video.read(pkt->data,size_t(item.bytes));
            }
            pkt->stream_index=vstream->index;
            pkt->pts=i;
            pkt->dts=i;
            pkt->duration=j-i;
            pkt->flags=(item.key==i)?AV_PKT_FLAG_KEY:0;
            av_packet_rescale_ts(pkt.get(),AVRational{1,frameRate},vstream->time_base);
            av(av_interleaved_write_frame(mux.ctx.get(),pkt.get()));
            av_packet_unref(pkt.get());
            while (aenc && sample<int64_t(j)*frameSamples) {
                AVFrame* aframe=aenc->frame.get();
                av(av_frame_make_writable(aframe));
                aframe->nb_samples=int(std::min<int64_t>(totalSamples-sample,aenc->ctx->frame_size));
                aframe->pts=sample;
                auto block=std::span(stereo).first(size_t(2*aframe->nb_samples));
                readAudio(sample,block);
                for (int ch=0;ch<2;++ch) for (int k=0;k<aframe->nb_samples;++k)
                    reinterpret_cast<float*>(aframe->data[ch])[k]=block[size_t(2*k+ch)];
                sample+=aframe->nb_samples;
                aenc->send(aframe,putAudio);
            }
            i=j;
        }
        if (aenc) aenc->send(nullptr,putAudio);
        av(av_write_trailer(mux.ctx.get()));
        avio_flush(mux.io.get());
        av(mux.io->error);
    } catch (const StudioException& e) {
        if (e.code!=StudioError::Cancelled && file.lastError!=0) throwWin32(file.lastError,"disk I/O");
        throw;
    } catch (...) {
        if (file.lastError!=0) throwWin32(file.lastError,"disk I/O");
        throw;
    }
    if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
    file.commit(output,allowOverwrite,stop);
    cleanup.committed=true;
}

void Recording::appendRecording(Recording& extra) {
    require(this!=&extra && !data->encoder && !extra.data->encoder,"append state");
    require(extra.count()>0 && frameRate==extra.frameRate,"append rate");
    const int baseFrames=count(), extraFrames=extra.count();
    require(int64_t(baseFrames)+extraFrames<=int64_t(frameRate)*86400,"append length");
    trimDecoder();
    extra.trimDecoder();
    if (width==extra.width && height==extra.height) {
        std::scoped_lock guard(data->videoIoLock,extra.data->videoIoLock);
        data->entries.reserve(size_t(baseFrames+extraFrames));
        std::vector<uint8_t> pktBuf;
        for (int i=0;i<extraFrames;++i) {
            const auto& srcItem=extra.data->entries[size_t(i)];
            if (i==0 || srcItem.offset!=extra.data->entries[size_t(i-1)].offset) {
                pktBuf.resize(size_t(srcItem.bytes));
                extra.data->video.seek(srcItem.offset);
                extra.data->video.read(pktBuf.data(),pktBuf.size());
                const int64_t dstOffset=data->video.seek(0,FILE_END);
                data->video.write(pktBuf.data(),pktBuf.size());
                data->entries.push_back({dstOffset,srcItem.bytes,baseFrames+srcItem.key});
            } else {
                data->entries.push_back(data->entries.back());
            }
        }
    } else {
        Encoder transcode("libx264",width,height,frameRate);
        std::vector<Data::Entry> appended;
        appended.reserve(size_t(extraFrames));
        int64_t writePos=0;
        {
            std::lock_guard guard(data->videoIoLock);
            writePos=data->video.seek(0,FILE_END);
        }
        auto writePkt=[&](AVPacket* encoded) {
            const bool key=(encoded->flags&AV_PKT_FLAG_KEY)!=0;
            const int idx=int(encoded->pts);
            require(idx>=int(appended.size()) && (appended.empty()?(key && idx==0):true),"append timestamp");
            if (!appended.empty()) appended.resize(size_t(idx),appended.back());
            {
                std::lock_guard guard(data->videoIoLock);
                data->video.seek(writePos);
                data->video.write(encoded->data,size_t(encoded->size));
            }
            const int keyIdx=key?(baseFrames+idx):appended.back().key;
            appended.push_back({writePos,encoded->size,keyIdx});
            writePos+=encoded->size;
        };
        Pixels scaled;
        for (int i=0;i<extraFrames;++i) {
            if (i==0 || extra.data->entries[size_t(i)].offset!=extra.data->entries[size_t(i-1)].offset) {
                extra.decodeScaled(i,width,height,scaled);
                transcode.video(scaled.data(),i,writePkt);
            }
        }
        transcode.send(nullptr,writePkt);
        require(!appended.empty(),"append transcode");
        appended.resize(size_t(extraFrames),appended.back());
        data->entries.insert(data->entries.end(),appended.begin(),appended.end());
        extra.trimDecoder();
    }
    if (audio || extra.audio) {
        if (!audio) {
            audio=true;
            rms.assign(size_t(baseFrames),0.f);
        }
        const int64_t baseSamples=int64_t(baseFrames)*frameSamples;
        if (extra.audio && extra.data->samples>0) {
            std::vector<float> buf(8192,0.f);
            std::lock_guard guard(data->audioIoLock);
            for (int64_t pos=data->samples;pos<baseSamples;) {
                const size_t chunk=size_t(std::min<int64_t>(baseSamples-pos,4096));
                data->audio.seek(pos*8);
                data->audio.write(buf.data(),chunk*8);
                pos+=int64_t(chunk);
            }
            for (int64_t pos=0;pos<extra.data->samples;) {
                const size_t chunk=size_t(std::min<int64_t>(extra.data->samples-pos,4096));
                extra.readAudio(pos,std::span(buf).first(chunk*2));
                data->audio.seek((baseSamples+pos)*8);
                data->audio.write(buf.data(),chunk*8);
                pos+=int64_t(chunk);
            }
            data->samples=std::max(data->samples,baseSamples+extra.data->samples);
            for (int i=0;i<extraFrames;++i)
                rms.push_back(i<int(extra.rms.size())?extra.rms[size_t(i)]:0.f);
        } else {
            rms.insert(rms.end(),size_t(extraFrames),0.f);
        }
    }
    peaks.insert(peaks.end(),extra.peaks.begin(),extra.peaks.end());
    for (auto c:extra.clicks) { c.frame+=baseFrames; clicks.push_back(c); }
    for (auto m:extra.motion) { m.frame+=baseFrames; motion.push_back(m); }
}

static int64_t exportPass(std::stop_token stop,Recording& r,const Edit& edit,Format format,
                          const fs::path& output,std::atomic_int& progress,double ratio,bool allowOverwrite) {
    require(edit.first>=0 && !edit.clips.empty() && edit.clips.back().end<=r.count() && edit.end<=edit.length() && edit.first<edit.end,"trim");
    if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
    File file(output.parent_path(),false);
    FileCleanup cleanup{file};
    if (format==Format::Srt) {
        auto bytes=edit.subtitles();
        require(!bytes.empty(),"no captions in range",StudioError::NoSubtitlesInRange);
        file.write(bytes.data(),bytes.size());
        if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
        file.commit(output,allowOverwrite,stop);
        cleanup.committed=true;
        progress=100;
        return 0;
    }
    struct ReleaseDecode {
        Recording& recording;
        ~ReleaseDecode() {
            recording.trimDecoder();
            captionCache()={};
        }
    } release{r};
    const int n=edit.end-edit.first;
    const bool webm=format==Format::WebM, chat=format==Format::ChatGif;
    const bool gif=chat || format==Format::Gif;
    const int stride=chat?std::max(2,(n+259)/260):1;
    require(stride<=19660,"GIF frame delay",StudioError::MediaLimit);
    const auto [baseW,baseH]=edit.outputDimensions(r.width,r.height);
    const int w=std::max(2,int(baseW*ratio)&~1), h=std::max(2,int(baseH*ratio)&~1);
    try {
        std::unique_ptr<Mux> mux;
        std::unique_ptr<WebP> webp;
        std::unique_ptr<Encoder> video,audio;
        const int hz=r.frameRate;
        if (format==Format::WebP) webp=std::make_unique<WebP>(file,w,h,hz);
        else {
            mux=std::make_unique<Mux>(file,webm?"webm":gif?"gif":"mp4");
            auto name=webm?"libvpx-vp9":gif?"gif":format==Format::Hevc?"hevc_mf":"libx264";
            video=std::make_unique<Encoder>(name,w,h,hz,mux->ctx.get(),baseW,baseH);
            if (!gif && r.audio) audio=std::make_unique<Encoder>(webm?"libopus":"aac",0,0,hz,mux->ctx.get());
            if (gif) av(av_opt_set_int(mux->ctx->priv_data,"final_delay",
                (n*100LL+hz/2)/hz-(((n-1)/stride)*stride*100LL+hz/2)/hz,0));
            av(avformat_write_header(mux->ctx.get(),nullptr));
        }
        auto putVideo=[&](AVPacket* packet){ mux->put(*video,packet); };
        auto putAudio=[&](AVPacket* packet){ mux->put(*audio,packet); };
        Renderer renderer;
        Pixels pixels;
        int64_t sample=0;
        const int64_t total=int64_t(n)*r.frameSamples;
        std::vector<float> stereo(audio?size_t(2*audio->ctx->frame_size):0);
        for (int i=0;i<n;i+=stride) {
            if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
            renderer.render(r,edit,edit.first+i,pixels);
            if (webp) webp->put(pixels);
            else video->video(pixels.data(),i,putVideo);
            while (audio && sample<int64_t(i+1)*r.frameSamples) {
                AVFrame* frame=audio->frame.get();
                av(av_frame_make_writable(frame));
                frame->nb_samples=int(std::min<int64_t>(total-sample,audio->ctx->frame_size));
                frame->pts=sample;
                auto block=std::span(stereo).first(size_t(2*frame->nb_samples));
                r.editedAudio(edit,sample,block);
                if (frame->format==AV_SAMPLE_FMT_FLT) memcpy(frame->data[0],block.data(),block.size_bytes());
                else for (int ch=0;ch<2;++ch) for (int j=0;j<frame->nb_samples;++j)
                    reinterpret_cast<float*>(frame->data[ch])[j]=block[size_t(2*j+ch)];
                sample+=frame->nb_samples;
                audio->send(frame,putAudio);
            }
            progress=(i+1)*100/n;
        }
        if (video) video->send(nullptr,putVideo);
        if (audio) audio->send(nullptr,putAudio);
        if (webp) webp->finish(n);
        else {
            av(av_write_trailer(mux->ctx.get()));
            avio_flush(mux->io.get());
            av(mux->io->error);
        }
    } catch (const StudioException& e) {
        if (e.code!=StudioError::Cancelled && file.lastError!=0) throwWin32(file.lastError,"disk I/O");
        throw;
    } catch (...) {
        if (file.lastError!=0) throwWin32(file.lastError,"disk I/O");
        throw;
    }
    if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
    if (chat) {
        auto bytes=file.seek(0,FILE_END);
        if (bytes>4850000) return bytes;
    }
    file.commit(output,allowOverwrite,stop);
    cleanup.committed=true;
    progress=100;
    return 0;
}

void exportClip(std::stop_token stop,Recording& r,const Edit& edit,Format format,
                const fs::path& output,std::atomic_int& progress,bool allowOverwrite) {
    const auto [baseW,baseH]=edit.outputDimensions(r.width,r.height);
    double ratio=format==Format::ChatGif?std::min(1.,640./std::max(baseW,baseH)):1.;
    for (int pass=0;pass<3;++pass) {
        auto bytes=exportPass(stop,r,edit,format,output,progress,ratio,allowOverwrite);
        if (!bytes) return;
        // Refit a chat GIF using the actual compressed size. Preserve the
        // time base, frame count and edit points on every retry.
        ratio*=std::sqrt(4850000.*.85/double(bytes));
    }
    throw StudioException(StudioError::ChatGifTooLarge,"chat GIF size limit");
}
}
