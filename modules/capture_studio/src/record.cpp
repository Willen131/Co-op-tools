// Purpose: Explicit monitor capture with WASAPI audio on a shared QPC clock
// Entry: recordMonitor
// Layer: L4 capture_studio
// Thread: Recording worker, COM MTA
// Ownership: Worker-local GDI objects, audio client, timer and callbacks
// License: GPL-3.0
#include "media.h"
#include "desktop.h"
#include <cmath>
#include <cerrno>
#include <new>
#include <thread>
#include <audioclient.h>
#include <mmsystem.h>
#include <array>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <stdexcept>
extern "C" {
#include <libavutil/error.h>
#include <libswresample/swresample.h>
}
namespace coop::capture_studio {
namespace {
using Microsoft::WRL::ComPtr;
void ok(bool condition,const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void hr(HRESULT result) {
    if (result==E_OUTOFMEMORY) throw std::bad_alloc();
    if (FAILED(result)) throw StudioException(StudioError::AudioDevice,"WASAPI",DWORD(result));
}
void checkAudio(int result) {
    if (result==AVERROR(ENOMEM)) throw std::bad_alloc();
    if (result<0) throw StudioException(StudioError::AudioDevice,"resample",0,result);
}
struct Apartment {
    HRESULT init=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    Apartment() { if (init!=RPC_E_CHANGED_MODE) hr(init); }
    ~Apartment() { if (SUCCEEDED(init)) CoUninitialize(); }
};
struct Event {
    HANDLE handle;
    explicit Event(HANDLE h):handle(h) { ok(h!=nullptr,"event"); }
    ~Event() { CloseHandle(handle); }
};
int64_t clock100ns() {
    LARGE_INTEGER ticks{},frequency{};
    QueryPerformanceCounter(&ticks);
    QueryPerformanceFrequency(&frequency);
    return (ticks.QuadPart/frequency.QuadPart)*10000000 +
           (ticks.QuadPart%frequency.QuadPart)*10000000/frequency.QuadPart;
}

class Sound {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    struct Release { void operator()(SwrContext* s) const { swr_free(&s); } };
    std::unique_ptr<SwrContext,Release> resampler;
    int bytes=0, hz=0;
    int64_t next=-1, written=0;
    std::vector<float> stereo;
    std::vector<uint8_t> silence;
    std::vector<uint32_t> expanded;
    bool packed24=false;
public:
    Sound(Audio mode,Event& ready) {
        ComPtr<IMMDeviceEnumerator> devices;
        hr(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&devices)));
        ComPtr<IMMDevice> device;
        const bool loop=mode==Audio::Loopback;
        hr(devices->GetDefaultAudioEndpoint(loop?eRender:eCapture,eConsole,&device));
        hr(device->Activate(__uuidof(IAudioClient),CLSCTX_INPROC_SERVER,nullptr,
                            reinterpret_cast<void**>(client.GetAddressOf())));
        WAVEFORMATEX* mix=nullptr;
        hr(client->GetMixFormat(&mix));
        std::unique_ptr<WAVEFORMATEX,decltype(&CoTaskMemFree)> parent(mix,CoTaskMemFree);
        hr(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_EVENTCALLBACK|(loop?AUDCLNT_STREAMFLAGS_LOOPBACK:0),1000000,0,mix,nullptr));
        hr(client->SetEventHandle(ready.handle));
        hr(client->GetService(IID_PPV_ARGS(&capture)));
        DWORD tag=mix->wFormatTag;
        if (tag==WAVE_FORMAT_EXTENSIBLE) {
            if (mix->cbSize<22) throw StudioException(StudioError::AudioDevice,"audio extensible format");
            tag=reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->SubFormat.Data1;
        }
        AVSampleFormat format=AV_SAMPLE_FMT_NONE;
        if (tag==WAVE_FORMAT_IEEE_FLOAT && mix->wBitsPerSample==32) format=AV_SAMPLE_FMT_FLT;
        if (tag==WAVE_FORMAT_PCM && mix->wBitsPerSample==16) format=AV_SAMPLE_FMT_S16;
        if (tag==WAVE_FORMAT_PCM && mix->wBitsPerSample==32) format=AV_SAMPLE_FMT_S32;
        if (tag==WAVE_FORMAT_PCM && mix->wBitsPerSample==24 && mix->nBlockAlign==3*mix->nChannels) {
            packed24=true;
            format=AV_SAMPLE_FMT_S32;
        }
        if (format==AV_SAMPLE_FMT_NONE || !mix->nSamplesPerSec || !mix->nChannels || !mix->nBlockAlign)
            throw StudioException(StudioError::AudioDevice,"audio sample format");
        bytes=mix->nBlockAlign;
        hz=int(mix->nSamplesPerSec);
        AVChannelLayout src{},dst{};
        av_channel_layout_default(&src,mix->nChannels);
        av_channel_layout_default(&dst,2);
        SwrContext* s=nullptr;
        int status=swr_alloc_set_opts2(&s,&dst,AV_SAMPLE_FMT_FLT,rate,&src,format,hz,0,nullptr);
        av_channel_layout_uninit(&src);
        av_channel_layout_uninit(&dst);
        resampler.reset(s);
        checkAudio(status);
        checkAudio(swr_init(s));
    }
    void start() { hr(client->Start()); }
    ~Sound() { client->Stop(); }
    void discontinuity() {
        next=-1;
        swr_close(resampler.get());
        checkAudio(swr_init(resampler.get()));
    }
    void drain(Recording& r,int64_t start,int64_t resume,bool mix,CaptureControl& control,
               const CaptureControl::Snapshot& state) {
        for (;;) {
            if (state.paused ? !control.paused.load() : !control.active(state.generation)) return;
            BYTE* data=nullptr;
            UINT32 n=0;
            DWORD flags=0;
            UINT64 qpc=0;
            HRESULT result=capture->GetBuffer(&data,&n,&flags,nullptr,&qpc);
            if (result==AUDCLNT_S_BUFFER_EMPTY) return;
            hr(result);
            struct Buffer {
                IAudioCaptureClient* c;
                UINT32 frames;
                void finish() {
                    auto* owner=c;
                    c=nullptr;
                    hr(owner->ReleaseBuffer(frames));
                }
                ~Buffer(){ if (c) c->ReleaseBuffer(frames); }
            } release{capture.Get(),n};
            if (state.paused || !control.active(state.generation)) {
                release.finish();
                next=-1;
                if (!state.paused || !control.paused.load()) return;
                continue;
            }
            auto stamp=(flags&AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || !qpc ?
                clock100ns()-int64_t(n)*10000000/hz : int64_t(qpc);
            // Keep pre-resume samples out of the resampler's filter history.
            // ReleaseBuffer must still receive the original packet length.
            if (stamp<resume) {
                const int64_t gap=resume-stamp;
                if (gap>int64_t(n)*10000000/hz) {
                    release.finish();
                    continue;
                }
                const auto skip=UINT32((gap*hz+9999999)/10000000);
                if (skip>=n) {
                    release.finish();
                    continue;
                }
                if (!(flags&AUDCLNT_BUFFERFLAGS_SILENT)) data+=size_t(skip)*bytes;
                stamp+=int64_t(skip)*10000000/hz;
                n-=skip;
            }
            if (flags&AUDCLNT_BUFFERFLAGS_SILENT) {
                silence.assign(size_t(n)*bytes,0);
                data=silence.data();
            }
            if (packed24) {
                expanded.resize(size_t(n)*bytes/3);
                for (size_t i=0;i<expanded.size();++i)
                    expanded[i]=(uint32_t(data[i*3])<<8)|(uint32_t(data[i*3+1])<<16)|(uint32_t(data[i*3+2])<<24);
                data=reinterpret_cast<BYTE*>(expanded.data());
            }
            const uint8_t* src=data;
            int cap=swr_get_out_samples(resampler.get(),int(n));
            checkAudio(cap);
            if (!cap) throw StudioException(StudioError::AudioDevice,"audio length");
            stereo.resize(2*size_t(cap));
            auto* dst=reinterpret_cast<uint8_t*>(stereo.data());
            int length=swr_convert(resampler.get(),&dst,cap,&src,int(n));
            checkAudio(length);
            release.finish();
            if (flags&AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) next=-1;
            int64_t at=(stamp-start)*rate/10000000;
            if (next!=-1 && std::abs(next-at)<rate/100) at=next;
            next=at+length;
            const int64_t first=std::max({at,(resume-start)*rate/10000000,written});
            if (next>first) {
                auto block=std::span(stereo).subspan(size_t(first-at)*2,size_t(next-first)*2);
                if (!control.active(state.generation)) return;
                if (mix) r.mix(first,block);
                else r.sound(first,block);
                written=next;
                float peak=0;
                for (float value:block) peak=std::max(peak,std::abs(value));
                control.publishPeak(state.generation,peak);
            }
        }
    }
};

// The startup probe becomes the endpoint's owner. Only a synchronous drain
// borrows the recorder, so the two endpoints never write concurrently.
struct AudioWorker {
    struct Channel {
        Event ready{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
        Event opened{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
        std::atomic_bool requested=false;
        std::exception_ptr failure;
        Recording* recording=nullptr;
        CaptureControl* control=nullptr;
        CaptureControl::Snapshot state{};
        int64_t start=0,resume=0;
        bool mix=false,reset=false;

        void run(Audio endpoint,std::atomic_int& inflight) noexcept {
            bool started=false;
            try {
                Apartment mta;
                Sound input(endpoint,ready);
                if (!requested.load()) input.start();
                started=true;
                --inflight;
                SetEvent(opened.handle);
                for (;;) {
                    requested.wait(false);
                    if (!recording) return;
                    if (reset) input.discontinuity();
                    input.drain(*recording,start,resume,mix,*control,state);
                    requested.store(false);
                    requested.notify_one();
                }
            } catch (...) {
                failure=std::current_exception();
                if (!started) {
                    --inflight;
                    SetEvent(opened.handle);
                } else {
                    requested.store(false);
                    requested.notify_one();
                }
            }
        }
    };
    std::shared_ptr<Channel> channel=std::make_shared<Channel>();
    std::thread worker;
    ~AudioWorker() {
        if (!worker.joinable()) return;
        channel->recording=nullptr;
        request();
        worker.join();
    }
    void request() noexcept {
        channel->requested.store(true);
        channel->requested.notify_one();
    }
    HANDLE ready() const { return channel->ready.handle; }
    void drain(Recording& recording,CaptureControl& control,const CaptureControl::Snapshot& state,
               int64_t start,int64_t resume,bool mix,bool reset) {
        channel->recording=&recording;
        channel->control=&control;
        channel->state=state;
        channel->start=start;
        channel->resume=resume;
        channel->mix=mix;
        channel->reset=reset;
        request();
        channel->requested.wait(true);
        channel->recording=nullptr;
        channel->control=nullptr;
        if (channel->failure) std::rethrow_exception(channel->failure);
    }
};

struct Dib {
    HDC screen=GetDC(nullptr);
    HDC memory=CreateCompatibleDC(screen);
    HBITMAP bitmap=nullptr;
    HGDIOBJ old=nullptr;
    void* pixels=nullptr;
    ~Dib() {
        if (old) SelectObject(memory,old);
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        if (screen) ReleaseDC(nullptr,screen);
    }
    void init(int w,int h) {
        BITMAPINFO info{};
        info.bmiHeader={sizeof(BITMAPINFOHEADER),w,-h,1,32,BI_RGB};
        bitmap=CreateDIBSection(memory,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        ok(screen && memory && bitmap,"monitor DIB");
        old=SelectObject(memory,bitmap);
        ok(old!=nullptr,"select DIB");
    }
};

// BitBlt may stall inside the display driver. Complete the synchronous GDI
// transaction on a spare DIB before the next frame deadline. Only swap DCs
// after the worker has flushed and signalled, never read an in-flight DIB.
struct Screen {
    Desktop desktop;
    bool ready=false, pending=false, validCopy=false, staticGdi=false;
    ULONGLONG retry=0;
    int transientFailures=0;
    void scheduleTransientRetry() noexcept {
        constexpr int maxTransientRetries=5;
        if (++transientFailures>maxTransientRetries) {
            staticGdi=true;
            retry=ULLONG_MAX;
            return;
        }
        const ULONGLONG backoff=std::min<ULONGLONG>(16000,2000ULL<<(transientFailures-1));
        retry=GetTickCount64()+backoff;
    }
    void tryOpen(RECT region) {
        if (staticGdi) return;
        ready=desktop.open(region);
        if (ready) { retry=0; return; }
        const bool isStatic=desktop.staticFallback();
        desktop.reset();
        if (isStatic) {
            staticGdi=true;
            retry=ULLONG_MAX;
            return;
        }
        scheduleTransientRetry();
    }
    Dib buffers[2];
    Dib *current=&buffers[0],*spare=&buffers[1];
    Event request{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    Event complete{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    int64_t scheduled=0, captured=0, lastDesktop=0;
    std::jthread worker;
    ~Screen() {
        if (worker.joinable()) {
            worker.request_stop();
            SetEvent(request.handle);
            worker.join();
        }
    }
    void queue(int64_t when) {
        scheduled=when;
        pending=true;
        SetEvent(request.handle);
    }
    void init(int w,int h,RECT region,CaptureControl& control) {
        current->init(w,h);
        spare->init(w,h);
        worker=std::jthread([this,region,w,h,&control](std::stop_token stop) {
            auto dc=GetDC(nullptr);
            HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
            while (WaitForSingleObject(request.handle,INFINITE)==WAIT_OBJECT_0 && !stop.stop_requested()) {
                LARGE_INTEGER due{};
                due.QuadPart=clock100ns()-scheduled;
                if (timer && due.QuadPart<0 && SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE))
                    WaitForSingleObject(timer,40);
                captured=clock100ns();
                validCopy=false;
                if (dc && !control.paused && !stop.stop_requested()) {
                    GdiFlush();
                    BOOL copied=BitBlt(spare->memory,0,0,w,h,dc,region.left,region.top,SRCCOPY|CAPTUREBLT);
                    GdiFlush();
                    auto duration=clock100ns()-captured;
                    control.blitTime+=duration;
                    control.worstBlit=std::max(control.worstBlit,duration);
                    ++control.blits;
                    validCopy=copied!=FALSE;
                }
                SetEvent(complete.handle);
            }
            if (timer) CloseHandle(timer);
            if (dc) ReleaseDC(nullptr,dc);
        });
        if (control.gdiOnly) { staticGdi=true; retry=ULLONG_MAX; }
        else tryOpen(region);
    }
    bool acquire(RECT region,Recording& r,CaptureControl& control,int64_t deadline,int64_t resume) {
        if (control.trimRequested.exchange(false)) desktop.trim();
        if (!ready && !staticGdi && GetTickCount64()>=retry) tryOpen(region);
        auto pixels=current->pixels;
        if (ready) {
            HRESULT result=desktop.read(pixels);
            if (SUCCEEDED(result)) {
                transientFailures=0;
                lastDesktop=clock100ns();
                ++control.duplicated;
                return true;
            }
            if (FAILED(result) && result!=DXGI_ERROR_WAIT_TIMEOUT) {
                desktop.reset();
                ready=false;
                if (result==DXGI_ERROR_UNSUPPORTED) {
                    staticGdi=true;
                    retry=ULLONG_MAX;
                } else {
                    scheduleTransientRetry();
                }
            }
        }
        const auto before=clock100ns();
        bool usable=false;
        if (pending && WaitForSingleObject(complete.handle,0)==WAIT_OBJECT_0) {
            pending=false;
            if (captured>=resume && captured>lastDesktop && before-captured<=20000000/r.frameRate) {
                if (validCopy) {
                    std::swap(current,spare);
                    ++control.fallback;
                    usable=true;
                } else ++control.rejected;
            }
        }
        if (!pending) queue(r.count() || usable?deadline-110000:before);
        if (!usable) ++control.late;
        control.worstPickup=std::max(control.worstPickup,clock100ns()-before);
        return usable;
    }
    void grab(RECT region,Recording& r,int frame,bool& down,CaptureControl& control,
              int64_t deadline,int64_t resume,uint64_t generation) {
        bool fresh=acquire(region,r,control,deadline,resume);
        if (!r.count() && !fresh) {
            // A new duplication session can report success before DWM presents.
            // Seed from the visible desktop without classifying pixels by brightness.
            HDC dc=GetDC(nullptr);
            const BOOL copied=dc && BitBlt(current->memory,0,0,r.width,r.height,dc,
                region.left,region.top,SRCCOPY|CAPTUREBLT);
            GdiFlush();
            if (dc) ReleaseDC(nullptr,dc);
            if (!copied) return;
            fresh=true;
            ++control.fallback;
        }
        if (!control.active(generation)) return;
        CURSORINFO cursor{sizeof(CURSORINFO)};
        bool pressed=GetAsyncKeyState(VK_LBUTTON)<0;
        if (GetCursorInfo(&cursor) && PtInRect(&region,cursor.ptScreenPos)) {
            const int x=cursor.ptScreenPos.x-region.left, y=cursor.ptScreenPos.y-region.top;
            if (pressed && !down) r.clicks.push_back({frame,double(x)/r.width,double(y)/r.height});
            ICONINFO info{};
            Click point{frame,double(x)/r.width,double(y)/r.height};
            if (!r.motion.empty()) {
                auto last=r.motion.back();
                double alpha=1.-std::exp(-24.*(frame-last.frame)/r.frameRate);
                point.x=std::lerp(last.x,point.x,alpha);
                point.y=std::lerp(last.y,point.y,alpha);
            }
            r.motion.push_back(point);
            if (fresh && control.cursor && (cursor.flags&CURSOR_SHOWING) && GetIconInfo(cursor.hCursor,&info)) {
                DrawIconEx(current->memory,x-int(info.xHotspot),y-int(info.yHotspot),cursor.hCursor,0,0,0,nullptr,DI_NORMAL);
                if (info.hbmMask) DeleteObject(info.hbmMask);
                if (info.hbmColor) DeleteObject(info.hbmColor);
            }
        }
        down=pressed;
        if (!fresh) { r.repeat(frame); return; }
        GdiFlush();
        r.append(static_cast<const uint32_t*>(current->pixels),frame);
    }
};
}

int64_t CaptureControl::beginClock() {
    std::lock_guard guard(lock);
    auto now=clock100ns();
    origin=now;
    clock={paused.load()?now:0,0,0};
    ++generation;
    peak=0.f;
    return now;
}

CaptureControl::Snapshot CaptureControl::snapshot() const noexcept {
    std::lock_guard guard(lock);
    const bool frozen=paused.load();
    const int64_t elapsed=origin==0 ? 0 :
        std::max<int64_t>(0,(frozen?clock.pause:clock100ns())-origin-clock.excluded);
    return {clock,elapsed,generation,frozen};
}

int64_t CaptureControl::elapsed100ns() const noexcept {
    return snapshot().elapsed;
}

bool CaptureControl::active(uint64_t expected) const {
    std::lock_guard guard(lock);
    return generation==expected && !paused.load();
}

void CaptureControl::publishPeak(uint64_t expected,float value) {
    std::lock_guard guard(lock);
    if (generation!=expected || paused.load()) return;
    float previous=peak.load();
    while (value>previous && !peak.compare_exchange_weak(previous,value)) {}
}

// Stamp transitions on the caller, even when both arrive during a single
// slow encode. Never round the resumed clock to the last frame boundary.
void CaptureControl::set(bool state) {
    std::lock_guard guard(lock);
    if (state==paused.load()) return;
    if (state) clock.pause=clock100ns();
    else {
        clock.resume=clock100ns();
        clock.excluded+=clock.resume-clock.pause;
    }
    ++generation;
    peak=0.f;
    paused=state;
    SetEvent(changed);
}

std::unique_ptr<Recording> recordMonitor(std::stop_token stop,const fs::path& dir,RECT rect,
                                         Audio mode,std::atomic_int& elapsed,CaptureControl& control) {
    return recordFrames(stop,dir,rect,mode,elapsed,control,nullptr);
}

std::unique_ptr<Recording> recordFrames(std::stop_token stop,const fs::path& dir,RECT rect,
                                        Audio mode,std::atomic_int& elapsed,CaptureControl& control,FrameSource grab) {
    Apartment apartment;
    int w=(rect.right-rect.left)&~1, h=(rect.bottom-rect.top)&~1;
    const int hz=control.frameRate;
    Event cancelled(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    std::stop_callback wake(stop,[&] { SetEvent(cancelled.handle); });
    std::unique_ptr<AudioWorker> sound,mic;
    if (mode!=Audio::Off) {
        if (control.stage) control.stage(mode==Audio::Microphone?"microphone":"loopback");
        auto open=[&](Audio endpoint) -> std::unique_ptr<AudioWorker> {
            static std::atomic_int inflight[2]{};
            static std::atomic<ULONGLONG> busySince[2]{};
            const auto slot=endpoint==Audio::Microphone?1:0;
            auto input=std::make_unique<AudioWorker>();
            auto job=input->channel;
            int expected=inflight[slot].load();
            while (!stop.stop_requested()) {
                const ULONGLONG now=GetTickCount64();
                const auto since=busySince[slot].load();
                if (expected>0 && (expected!=1 || now<since || now-since<10000)) break;
                if (!inflight[slot].compare_exchange_weak(expected,expected+1)) continue;
                busySince[slot]=now;
                try {
                    input->worker=std::thread([job,endpoint,slot]{ job->run(endpoint,inflight[slot]); });
                } catch (...) {
                    --inflight[slot];
                    throw;
                }
                HANDLE waits[]{cancelled.handle,job->opened.handle};
                if (WaitForMultipleObjects(2,waits,FALSE,1200)!=WAIT_OBJECT_0+1) {
                    // Timed-out startup owns no recording or control references.
                    input->request();
                    input->worker.detach();
                } else if (!job->failure) return input;
                else {
                    try { std::rethrow_exception(job->failure); }
                    catch (const StudioException& e) { if (e.code!=StudioError::AudioDevice) throw; }
                }
                break;
            }
            control.audioDegraded=true;
            return {};
        };
        sound=open(mode==Audio::Both?Audio::Loopback:mode);
        if (mode==Audio::Both && !stop.stop_requested()) {
            if (control.stage) control.stage("microphone");
            mic=open(Audio::Microphone);
            if (!sound) sound=std::move(mic);
        }
        if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"audio setup cancelled");
    }
    auto r=std::make_unique<Recording>(dir,w,h,sound!=nullptr,hz);
    rect.right=rect.left+w;
    rect.bottom=rect.top+h;
    std::unique_ptr<Screen> screen;
    if (!grab) {
        if (control.stage) control.stage("desktop");
        screen=std::make_unique<Screen>();
        screen->init(w,h,rect,control);
    }
    Event timer(CreateWaitableTimerW(nullptr,FALSE,nullptr));
    if (control.stage) control.stage("recording");
    const auto origin=control.beginClock();
    int64_t resume=origin;
    uint64_t audioGeneration=0;
    HANDLE events[]{cancelled.handle,control.changed,timer.handle,
                    sound?sound->ready():nullptr,mic?mic->ready():nullptr};
    bool down=true;
    auto drain=[&] {
        const auto state=control.snapshot();
        const bool reset=audioGeneration!=0 && audioGeneration!=state.generation && !state.paused;
        if (!state.paused) audioGeneration=state.generation;
        auto read=[&](auto& endpoint,bool mix) {
            if (!endpoint) return;
            try {
                endpoint->drain(*r,control,state,origin+state.timing.excluded,
                                std::max(origin,state.timing.resume),mix,reset);
            } catch (const StudioException& e) {
                if (e.code!=StudioError::AudioDevice) throw;
                endpoint.reset();
                control.audioDegraded=true;
            }
        };
        read(sound,mic!=nullptr);
        read(mic,true);
        if (!sound) sound=std::move(mic);
        events[3]=sound?sound->ready():nullptr;
        events[4]=mic?mic->ready():nullptr;
    };
    ok(control.changed!=nullptr,"pause event");
    while (!stop.stop_requested()) {
        const auto state=control.snapshot();
        if (state.paused) {
            CancelWaitableTimer(timer.handle);
            if (screen && control.trimRequested.exchange(false)) screen->desktop.trim();
            drain();
            HANDLE waiting[]{events[0],events[1],events[3],events[4]};
            ok(WaitForMultipleObjects(mic?4:sound?3:2,waiting,FALSE,INFINITE)!=WAIT_FAILED,"pause");
            continue;
        }
        const auto start=origin+state.timing.excluded;
        if (state.timing.resume>resume) {
            resume=state.timing.resume;
            down=true;
        }
        const auto now=state.elapsed;
        if (control.frameLimit && now*hz>=int64_t(control.frameLimit)*10000000) {
            if (r->count() && r->count()<control.frameLimit) r->repeat(control.frameLimit-1);
            break;
        }
        int frame=r->count()?int(now*hz/10000000):0;
        if (frame>=r->count()) {
            if (!control.active(state.generation)) continue;
            if (grab) grab(*r,frame);
            else screen->grab(rect,*r,frame,down,control,start+int64_t(frame+1)*10000000/hz,
                              resume,state.generation);
            elapsed=r->count();
        }
        drain();
        const auto after=control.snapshot();
        if (after.generation!=state.generation) continue;
        LARGE_INTEGER due{};
        due.QuadPart=r->count()?-std::max<int64_t>(1,int64_t(r->count())*10000000/hz-after.elapsed):-100000;
        ok(SetWaitableTimer(timer.handle,&due,0,nullptr,nullptr,FALSE)!=0,"frame timer");
        ok(WaitForMultipleObjects(mic?5:sound?4:3,events,FALSE,INFINITE)!=WAIT_FAILED,"capture wait");
    }
    screen.reset();
    elapsed=r->count();
    drain();
    mic.reset();
    sound.reset();
    r->finish();
    return r;
}

// Only the audio reader touches the sample file during playback. WaveOut
// signals completions on a kernel event, with at most three buffers in flight.
void previewAudio(std::stop_token stop,Recording& r,const Edit& edit,int first,AudioClock* clock) {
    if (clock) {
        clock->playedSamples.store(0,std::memory_order_release);
        clock->active.store(false,std::memory_order_release);
    }
    struct ClockGuard {
        AudioClock* c;
        ~ClockGuard() { if (c) c->active.store(false,std::memory_order_release); }
    } clockGuard{clock};
    Event completed(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    std::stop_callback wake(stop,[&]{SetEvent(completed.handle);});
    struct Player {
        HWAVEOUT device=nullptr;
        std::array<WAVEHDR,3> headers{};
        std::array<std::array<float,2*samplesPerFrame>,3> samples{};
        ~Player() {
            if (!device) return;
            waveOutReset(device);
            for (auto& h:headers) if (h.dwFlags&WHDR_PREPARED)
                waveOutUnprepareHeader(device,&h,sizeof h);
            waveOutClose(device);
        }
    } player;
    WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT,2,rate,rate*8,8,32,0};
    ok(waveOutOpen(&player.device,WAVE_MAPPER,&format,reinterpret_cast<DWORD_PTR>(completed.handle),
                   0,CALLBACK_EVENT)==MMSYSERR_NOERROR,"audio preview");
    for (size_t i=0;i<player.headers.size();++i) {
        auto& header=player.headers[i];
        header.lpData=reinterpret_cast<char*>(player.samples[i].data());
        header.dwBufferLength=DWORD(r.frameSamples*8);
        ok(waveOutPrepareHeader(player.device,&header,sizeof header)==MMSYSERR_NOERROR,"prepare");
    }
    uint32_t lastRaw=0;
    int64_t totalPairs=0;
    auto pollClock=[&] {
        if (!clock || !player.device) return;
        MMTIME mm{};
        mm.wType=TIME_SAMPLES;
        if (waveOutGetPosition(player.device,&mm,sizeof mm)!=MMSYSERR_NOERROR) return;
        uint32_t raw=0;
        if (mm.wType==TIME_SAMPLES) raw=mm.u.sample;
        else if (mm.wType==TIME_BYTES) raw=mm.u.cb/8u;
        else return;
        const uint32_t delta=raw-lastRaw;
        lastRaw=raw;
        totalPairs+=int64_t(delta);
        clock->playedSamples.store(totalPairs,std::memory_order_release);
    };
    const int startFrame=std::max(first,edit.first);
    size_t slot=0;
    bool started=false;
    for (int i=startFrame;!stop.stop_requested();++i) {
        auto& header=player.headers[slot];
        while (header.dwFlags&WHDR_INQUEUE) {
            if (stop.stop_requested()) return;
            const DWORD waited=WaitForSingleObject(completed.handle,8);
            ok(waited==WAIT_OBJECT_0 || waited==WAIT_TIMEOUT,"audio wait");
            pollClock();
        }
        pollClock();
        if (i>=edit.end) {
            bool anyQueued=false;
            for (const auto& h:player.headers) if (h.dwFlags&WHDR_INQUEUE) anyQueued=true;
            if (!anyQueued) break;
            const DWORD waited=WaitForSingleObject(completed.handle,8);
            ok(waited==WAIT_OBJECT_0 || waited==WAIT_TIMEOUT,"audio wait");
            pollClock();
        } else {
            r.editedAudio(edit,int64_t(i-edit.first)*r.frameSamples,
                          std::span(player.samples[slot]).first(size_t(2*r.frameSamples)));
            ok(waveOutWrite(player.device,&header,sizeof header)==MMSYSERR_NOERROR,"audio output");
            if (!started) {
                started=true;
                if (clock) clock->active.store(true,std::memory_order_release);
            }
            pollClock();
        }
        slot=(slot+1)%player.headers.size();
    }
}
}
