// Purpose: Synthetic A/V capture, edit and round-trip tests
// Entry: main
// Layer: L4 tests
// Thread: Test process only
// Ownership: Files isolated in portable test directory
// License: GPL-3.0
#include "../src/media.h"
#include "../src/desktop.h"
#include "memory.h"
#include <algorithm>
#include <cmath>
#include <thread>
#include <fstream>
#include <iostream>
#include <stdexcept>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <webp/demux.h>
}
using namespace coop::capture_studio;
static void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct Motion {
    std::vector<int> previous;
    int changes=0;
    void inspect(const uint8_t* pixels,int pitch,int step) {
        std::vector<int> values;
        int lit=0,changed=0;
        for (int y=0;y<180;y+=3) for (int x=0;x<320;x+=3) {
            auto p=pixels+y*pitch+x*step;
            int value=step==1?p[0]:(p[0]+p[1]+p[2])/3;
            if (value>24) ++lit;
            if (!previous.empty() && std::abs(value-previous[values.size()])>10) ++changed;
            values.push_back(value);
        }
        check(lit>100,"black decoded frame");
        if (changed>10) ++changes;
        previous.swap(values);
    }
};
static void verifyWebP() {
    std::ifstream file("sample.webp",std::ios::binary);
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file),{}};
    WebPData data{bytes.data(),bytes.size()};
    WebPAnimDecoder* decoder=WebPAnimDecoderNew(&data,nullptr);
    WebPAnimInfo info{};
    check(decoder && WebPAnimDecoderGetInfo(decoder,&info) && info.frame_count==30,"WebP");
    int ms=0,count=0;
    uint8_t* frame=nullptr;
    Motion motion;
    while (WebPAnimDecoderHasMoreFrames(decoder)) {
        check(WebPAnimDecoderGetNext(decoder,&frame,&ms)!=0,"WebP decode");
        motion.inspect(frame,320*4,4);
        ++count;
    }
    WebPAnimDecoderDelete(decoder);
    check(count==30 && ms==1000,"WebP time");
    check(motion.changes>20,"WebP motion");
    std::cout<<"sample.webp lit="<<count<<" changes="<<motion.changes<<"\n";
}
static void verifyMux(const char* path,AVCodecID video,int expected=30) {
    const bool webm=video==AV_CODEC_ID_VP9;
    const bool audio=video!=AV_CODEC_ID_GIF;
    AVFormatContext* f=nullptr;
    check(avformat_open_input(&f,path,nullptr,nullptr)>=0 && avformat_find_stream_info(f,nullptr)>=0,"open");
    check(f->nb_streams==(audio?2u:1u),"streams");
    AVCodecContext* decoders[2]{};
    for (unsigned i=0;i<f->nb_streams;++i) {
        auto* params=f->streams[i]->codecpar;
        if (i) check(params->sample_rate==48000 && params->ch_layout.nb_channels==2,"48k stereo");
        check(params->codec_id==(i?(webm?AV_CODEC_ID_OPUS:AV_CODEC_ID_AAC):video),"codec");
        const auto* codec=avcodec_find_decoder(params->codec_id);
        auto*& d=decoders[i];
        d=avcodec_alloc_context3(codec);
        check(d && avcodec_parameters_to_context(d,params)>=0 && avcodec_open2(d,codec,nullptr)>=0,"decoder");
        if (webm) check(std::abs(double(f->duration)/AV_TIME_BASE-1.)<.021,"webm duration");
        else check(std::abs(f->streams[i]->duration*av_q2d(f->streams[i]->time_base)-1.)<.021,"duration");
    }
    AVFrame* frame=av_frame_alloc();
    AVPacket* packet=av_packet_alloc();
    int count=0,samples=0;
    Motion motion;
    double energy=0,difference=0;
    auto send=[&](int i,AVPacket* p) {
        check(avcodec_send_packet(decoders[i],p)>=0,"send");
        while (avcodec_receive_frame(decoders[i],frame)==0) {
            if (i==0) {
                check(frame->width==320 && frame->height==180,"size");
                motion.inspect(frame->data[0],frame->linesize[0],frame->format==AV_PIX_FMT_BGRA?4:1);
                ++count;
            }
            else {
                check(frame->format==AV_SAMPLE_FMT_FLTP || frame->format==AV_SAMPLE_FMT_FLT,"float");
                auto* values=reinterpret_cast<float*>(frame->data[0]);
                bool planar=frame->format==AV_SAMPLE_FMT_FLTP;
                auto* right=planar?reinterpret_cast<float*>(frame->data[1]):values+1;
                for (int j=0;j<frame->nb_samples;++j) {
                    int k=planar?j:2*j;
                    energy+=values[k]*values[k];
                    difference+=std::abs(values[k]-right[k]);
                }
                samples+=frame->nb_samples;
            }
        }
    };
    while (av_read_frame(f,packet)>=0) {
        send(packet->stream_index,packet);
        av_packet_unref(packet);
    }
    for (unsigned i=0;i<f->nb_streams;++i) {
        send(int(i),nullptr);
        avcodec_free_context(&decoders[i]);
    }
    av_packet_free(&packet);
    av_frame_free(&frame);
    avformat_close_input(&f);
    check(count==expected,"frame count");
    std::cout<<path<<" lit="<<count<<" changes="<<motion.changes<<"\n";
    check(motion.changes>expected/2,"video motion");
    if (audio) check(samples>=48000 && samples<49024 && energy>100 && difference>100,"trim stereo audio");
}

// Use the production stop/pause/wait path with a synthetic source. No HDC,
// default audio endpoint or desktop pixel is accessed by this provider.
static HANDLE firstFrame, resumedFrame;
static CaptureControl* active;
static void produce(Recording& r,int index) {
    Pixels pixels(r.width*r.height,index?0xff2040a0:0xffa07020);
    r.append(pixels.data(),index);
    if (!index) {
        active->set(true);
        SetEvent(firstFrame);
    } else SetEvent(resumedFrame);
}
static void captureTest() {
    CaptureControl control;
    active=&control;
    firstFrame=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    resumedFrame=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    std::unique_ptr<Recording> result;
    std::exception_ptr failure;
    std::atomic_int elapsed{};
    std::jthread worker([&](std::stop_token stop) {
        try { result=recordFrames(stop,"cache",{0,0,320,180},Audio::Off,elapsed,control,produce); }
        catch (...) { failure=std::current_exception(); }
    });
    check(WaitForSingleObject(firstFrame,5000)==WAIT_OBJECT_0,"synthetic capture");
    check(WaitForSingleObject(resumedFrame,200)==WAIT_TIMEOUT,"pause");
    control.set(false);
    check(control.timing().excluded>=1900000,"pause QPC compensation");
    check(WaitForSingleObject(resumedFrame,5000)==WAIT_OBJECT_0,"resume");
    worker.request_stop();
    worker.join();
    CloseHandle(firstFrame);
    CloseHandle(resumedFrame);
    if (failure) std::rethrow_exception(failure);
    check(result && result->count()>=2 && result->count()==elapsed,"capture stop");
    Pixels a,b;
    result->decode(0,a);
    result->decode(1,b);
    check(a!=b,"paused time excluded");
}
static void mixTest() {
    Recording r("cache",320,180,true);
    Pixels pixels(320*180,0xff123456);
    r.append(pixels.data(),0);
    std::vector<float> a(1200,.75f),b(1200,.5f);
    r.mix(400,a);
    r.mix(0,b);
    r.finish();
    std::vector<float> block(samplesPerFrame*2);
    r.readAudio(0,block);
    check(block[0]==.5f && block[800]==1.f && block[1600]==.75f && block[2000]==0.f,"mix");
    check(r.peaks[0]==1.f,"mixed peak");
    check(r.rms[0]>0 && r.rms[0]<r.peaks[0],"RMS envelope");
}
static void fastAudioTest() {
    Recording r("cache",320,180,true,60);
    constexpr int spf=rate/60;
    Pixels pixels(320*180);
    std::vector<float> source(99*spf*2);
    for (int i=0;i<99;++i) {
        for (int y=0;y<180;++y) for (int x=0;x<320;++x)
            pixels[y*320+x]=std::abs(x-3*i)<12?0xffffffff:0xff276687;
        r.append(pixels.data(),i);
    }
    for (int j=0;j<99*spf;++j) {
        source[2*j]=float(.3*sin(j*440.*6.283185307/rate));
        source[2*j+1]=source[2*j]*.3f;
    }
    r.sound(0,source);
    r.finish();

    Edit edit;
    edit.frameRate=60;
    edit.clips={{0,65,2},{69,99,1}};
    edit.trim(2,62,r.count());
    // Trim two output frames, play 61 source frames at 2x, pad half a
    // frame, then play 29 unmodified frames from the second segment.
    std::vector<float> expected(2*(rate+spf));
    for (int j=0;j<61*spf/2;++j) for (int ch=0;ch<2;++ch) {
        const int index=2*(4*spf+2*j)+ch;
        expected[2*j+ch]=(source[index]+source[index+2])*.5f;
    }
    std::copy_n(source.begin()+2*69*spf,2*29*spf,expected.begin()+2*31*spf);
    for (int block:{1024,960,rate+spf}) {
        std::vector<float> actual(expected.size(),1.f);
        for (int at=0;at<rate+spf;at+=block)
            r.editedAudio(edit,at,std::span(actual).subspan(2*at,2*std::min(block,rate+spf-at)));
        check(actual==expected,"60 fps 2x stereo samples, cut and trim padding");
    }
    std::atomic_int progress{};
    fs::remove("fast.mp4");
    fs::remove("fast.webm");
    exportClip({},r,edit,Format::Mp4,L"fast.mp4",progress);
    verifyMux("fast.mp4",AV_CODEC_ID_H264,60);
    exportClip({},r,edit,Format::WebM,L"fast.webm",progress);
    verifyMux("fast.webm",AV_CODEC_ID_VP9,60);
}
static void guardTest() {
    Pixels pixels(320*180,0xff000000);
    check(!nonBlack(pixels.data(),320,180),"ignore alpha");
    for (int i=0;i<64;++i) {
        int offset=((i/8*2+1)*180/16)*320+(i%8*2+1)*320/16;
        pixels[offset]=0xff009955;
        check(nonBlack(pixels.data(),320,180),"grid sample");
        pixels[offset]=0xff000000;
    }
    Recording r("cache",320,180,false,60);
    std::fill(pixels.begin(),pixels.end(),0xff006699);
    r.append(pixels.data(),0);
    r.repeat(2);
    r.finish();
    Pixels a,b;
    r.decode(0,a);
    r.decode(2,b);
    check(a==b && r.frameSamples==800 && nonBlack(b.data(),320,180),"validated fallback frame");
}
static void allSpeedsTest() {
    Recording r("cache",320,180,true,30);
    constexpr int spf=samplesPerFrame;
    Pixels pixels(320*180);
    std::vector<float> source(36*spf*2);
    for (int i=0;i<36;++i) {
        const int bar=20+7*i;
        for (int y=0;y<180;++y) for (int x=0;x<320;++x)
            pixels[size_t(y)*320+x]=(std::abs(x-bar)<12 && y>40 && y<130)?0xffffffff:0xff276687;
        r.append(pixels.data(),i);
    }
    for (int j=0;j<36*spf;++j) {
        source[size_t(2*j)]=float(.35*sin(j*440.*6.283185307/rate));
        source[size_t(2*j+1)]=source[size_t(2*j)]*.25f;
    }
    r.sound(0,source);
    r.finish();
    Edit edit;
    edit.clips={{0,4},{4,12},{12,24},{24,36}};
    edit.clips[0].setSpeed(1,2);
    edit.clips[1].setSpeed(1,1);
    edit.clips[2].setSpeed(3,2);
    edit.clips[3].setSpeed(2,1);
    edit.trim(0,edit.length(),r.count());
    check(edit.length()==30 && edit.end==30,"4-speed length");
    std::vector<float> expected(size_t(rate)*2,0.f);
    for (int i=0;i<8*spf;++i) {
        const int s=i>>1;
        for (int ch=0;ch<2;++ch) {
            const float a=source[size_t(2*s+ch)];
            expected[size_t(2*i+ch)]=(i&1)==0?a:(a+(s+1<4*spf?source[size_t(2*(s+1)+ch)]:a))*.5f;
        }
    }
    std::copy_n(source.begin()+2*4*spf,2*8*spf,expected.begin()+2*8*spf);
    for (int i=0;i<8*spf;++i) {
        const int sb=12*spf+(i>>1)*3;
        for (int ch=0;ch<2;++ch)
            expected[size_t(2*(16*spf+i)+ch)]=(i&1)==0
                ?(2.f*source[size_t(2*sb+ch)]+source[size_t(2*(sb+1)+ch)])*(1.f/3.f)
                :(source[size_t(2*(sb+1)+ch)]+2.f*source[size_t(2*(sb+2)+ch)])*(1.f/3.f);
    }
    for (int i=0;i<6*spf;++i) {
        const int s=24*spf+i*2;
        for (int ch=0;ch<2;++ch)
            expected[size_t(2*(24*spf+i)+ch)]=(source[size_t(2*s+ch)]+source[size_t(2*(s+1)+ch)])*.5f;
    }
    for (int block : {1024,960,777,rate}) {
        std::vector<float> actual(expected.size(),1.f);
        for (int at=0;at<rate;at+=block)
            r.editedAudio(edit,at,std::span(actual).subspan(size_t(2*at),size_t(2*std::min(block,rate-at))));
        check(actual==expected,"all-4-speeds editedAudio");
    }
    std::atomic_int progress{};
    fs::remove("speeds.mp4");
    exportClip({},r,edit,Format::Mp4,L"speeds.mp4",progress);
    verifyMux("speeds.mp4",AV_CODEC_ID_H264,30);
}
static void clickToggleZoomTest() {
    Recording r("cache",320,180,false,30);
    Pixels pixels(320*180,0xff203040);
    for (int y=20;y<80;++y) for (int x=200;x<300;++x) pixels[size_t(y)*320+x]=0xffffffff;
    for (int i=0;i<45;++i) r.append(pixels.data(),i);
    r.clicks.push_back({10,.85,.25});
    r.finish();
    Edit edit;
    edit.trim(0,45,45);
    edit.canvas=false;
    edit.tilt=false;
    edit.ripples=false;
    edit.zoom=true;
    edit.factor=1.85;
    Renderer renderer;
    Pixels src35, expectedUnzoomed, enabledPx, disabledPx, reEnabledPx;
    r.decode(35,src35);
    project(src35,expectedUnzoomed,320,180,Pose{},false);
    renderer.render(r,edit,35,enabledPx);
    auto countBright=[](const Pixels& p) {
        size_t n=0;
        for (uint32_t px : p) if (((px>>16)&255u)>200u && ((px>>8)&255u)>200u && (px&255u)>200u) ++n;
        return n;
    };
    const size_t brightEnabled=countBright(enabledPx);
    check(((enabledPx[90*320+160]>>16)&255u)>200u,"click zoom center bright");
    edit.toggleClick(0);
    check(!edit.isClickEnabled(0),"click toggled off");
    renderer.render(r,edit,35,disabledPx);
    const size_t brightDisabled=countBright(disabledPx);
    check(disabledPx!=enabledPx && disabledPx==expectedUnzoomed,"disabled click suppresses zoom");
    check(((disabledPx[90*320+160]>>16)&255u)<80u,"disabled click center dark");
    check(brightEnabled>brightDisabled*2,"enabled click amplifies zoom area");
    edit.toggleClick(0);
    check(edit.isClickEnabled(0),"click toggled back on");
    renderer.render(r,edit,35,reEnabledPx);
    check(reEnabledPx==enabledPx,"re-enabled click restores zoom");
    std::jthread trimmer([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            r.trimDecoder();
            std::this_thread::yield();
        }
    });
    Pixels tmp;
    for (int i=0;i<20;++i) {
        r.decodeScaled((i*7)%45,160,90,tmp);
        check(tmp.size()==160*90 && nonBlack(tmp.data(),160,90),"concurrent decodeScaled");
        r.decode((i*11)%45,tmp);
        check(tmp.size()==320*180 && nonBlack(tmp.data(),320,180),"concurrent decode");
    }
    trimmer.request_stop();
    trimmer.join();

    // Exercise the encoder with a custom background and an odd exact size.
    auto bg=std::make_shared<CustomCanvasImage>();
    bg->width=2;
    bg->height=1;
    bg->pixels={0xff1060a0,0xfff08040};
    edit.customBg=bg;
    edit.useCustomBg=edit.canvas=true;
    edit.bgBlur=.5f;
    edit.aspectMode=7;
    edit.customAspectW=1365;
    edit.customAspectH=767;
    edit.trim(0,2,r.count());
    std::atomic_int progress{};
    fs::remove("custom.mp4");
    exportClip({},r,edit,Format::Mp4,L"custom.mp4",progress);
    AVFormatContext* file=nullptr;
    check(avformat_open_input(&file,"custom.mp4",nullptr,nullptr)==0,"open custom MP4");
    const bool valid=avformat_find_stream_info(file,nullptr)>=0 && file->nb_streams==1 &&
        file->streams[0]->codecpar->codec_id==AV_CODEC_ID_H264 &&
        file->streams[0]->codecpar->width==1366 && file->streams[0]->codecpar->height==768 &&
        file->streams[0]->codecpar->format==AV_PIX_FMT_YUV420P;
    avformat_close_input(&file);
    check(valid,"custom 1366x768 H.264 4:2:0");
}

int main() try {
    check(fs::exists("portable.flag"),"sandbox");
    const auto before=videoMemory();
    av_log_set_level(AV_LOG_ERROR);
    captureTest();
    guardTest();
    mixTest();
    fastAudioTest();
    allSpeedsTest();
    clickToggleZoomTest();
    for (auto name:{"sample.mp4","sample.gif","sample.webp","sample.webm","chat.gif","sample.srt","hevc.mp4","cuts.mp4"}) fs::remove(name);
    {
        Recording r("cache",320,180,true);
        Pixels pixels(320*180);
        std::vector<float> tone(samplesPerFrame*2);
        for (int i=0;i<60;++i) {
            for (int y=0;y<180;++y) for(int x=0;x<320;++x)
                pixels[y*320+x]=(std::abs(x-5*i)<12 && y>40 && y<130)?0xffffffff:0xff276687;
            if (i!=13) r.append(pixels.data(),i);
            for (int j=0;j<samplesPerFrame;++j) {
                tone[2*j]=i>=15 && i<45 ? float(.3*sin((i*samplesPerFrame+j)*440.*6.283185307/rate)) : 0.f;
                tone[2*j+1]=tone[2*j]*.3f;
            }
            r.sound(i*samplesPerFrame,tone);
        }
        r.clicks.push_back({20,.31,.48});
        r.finish();
        check(r.count()==60 && r.peaks[14]==0 && r.peaks[15]>.29f,"peak");
        Edit edit;
        edit.trim(15,45,r.count());
        Renderer renderer;
        Pixels a,b;
        renderer.render(r,edit,20,a);
        edit.cues=parseSrt("1\n00:00:00,500 --> 00:00:01,200\nStudio test");
        renderer.render(r,edit,20,b);
        check(a!=b,"subtitles");
        r.decode(13,a);
        r.decode(12,b);
        check(a==b,"missed frame");
        std::atomic_int progress{};
        exportClip({},r,edit,Format::Mp4,L"sample.mp4",progress);
        verifyMux("sample.mp4",AV_CODEC_ID_H264);
        exportClip({},r,edit,Format::Gif,L"sample.gif",progress);
        verifyMux("sample.gif",AV_CODEC_ID_GIF);
        exportClip({},r,edit,Format::WebP,L"sample.webp",progress);
        verifyWebP();
        exportClip({},r,edit,Format::ChatGif,L"chat.gif",progress);
        verifyMux("chat.gif",AV_CODEC_ID_GIF,15);
        check(fs::file_size("chat.gif")<=4850000,"chat GIF budget");
        exportClip({},r,edit,Format::WebM,L"sample.webm",progress);
        verifyMux("sample.webm",AV_CODEC_ID_VP9);
        exportClip({},r,edit,Format::Srt,L"sample.srt",progress);
        std::ifstream subtitles("sample.srt",std::ios::binary);
        auto cues=parseSrt({std::istreambuf_iterator<char>(subtitles),{}});
        check(cues.size()==1 && cues.front().start==0 && cues.front().end==700,"retime SRT");
        Edit cut;
        cut.trim(0,60,60);
        check(cut.split(10) && cut.split(20) && cut.remove(10),"cuts");
        cut.clips[1].speed=2;
        cut.trim(0,cut.length(),60);
        check(cut.length()==30 && cut.source(10)==20 && cut.output(44)==22,"2x map");
        exportClip({},r,cut,Format::Mp4,L"cuts.mp4",progress);
        verifyMux("cuts.mp4",AV_CODEC_ID_H264);
        std::cout<<"Decoded MP4 H264/AAC, GIF, WebP, VP9/Opus, chat GIF and cut MP4\n";
        exportClip({},r,edit,Format::Hevc,L"hevc.mp4",progress);
        verifyMux("hevc.mp4",AV_CODEC_ID_HEVC);
        std::cout<<"Decoded HEVC/AAC\n";
        const auto size=fs::file_size("sample.mp4");
        Edit one=edit;
        one.trim(30,31,r.count());
        bool rejected=false;
        try { exportClip({},r,one,Format::Mp4,L"sample.mp4",progress); }
        catch(const std::runtime_error&) { rejected=true; }
        check(rejected && fs::file_size("sample.mp4")==size,"no overwrite");
        std::stop_source stop;
        stop.request_stop();
        bool cancelled=false;
        try { exportClip(stop.get_token(),r,edit,Format::Mp4,L"cancel.mp4",progress); }
        catch(const std::runtime_error&) { cancelled=true; }
        check(cancelled && !fs::exists("cancel.mp4"),"cancel");
    }
    check(fs::is_empty("cache"),"cache cleanup");
    const auto after=videoMemory();
    if (before!=UINT64_MAX && after!=UINT64_MAX) {
        std::cout<<"Export DXGI local bytes before="<<before<<" after="<<after<<"\n";
        check(after<=before,"DXGI residue");
    }
    for (const auto& entry:fs::directory_iterator(".")) check(entry.path().extension()!=L".tmp","temp");
    std::cout<<"Six formats decoded, 1000 ms each, including 60 fps 2x MP4 and WebM\n";
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
