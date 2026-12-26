// Purpose: verify product audio effects and restore the original endpoint state.
// Entry: audioEvidence, only in a dedicated, interactive verifier run.
// Scope: default render roles, capture mutes and edge-wheel master volume.
// Thread: verifier STA, no capture streams.
// Ownership: retain the original endpoint COM objects until restoration.
// Failure: missing devices, unsupported input, failed restore or wrong effect stay red.
#include "suite_tail.h"
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <endpointvolume.h>
#include <wrl/client.h>
#include <cmath>

namespace physical::tail {
namespace {
using Microsoft::WRL::ComPtr;
using Devices=ComPtr<IMMDeviceEnumerator>;
using Volume=ComPtr<IAudioEndpointVolume>;
using Roles=std::array<std::wstring,3>;

Volume endpoint(IMMDevice* device) {
    Volume v;
    if(device) device->Activate(__uuidof(IAudioEndpointVolume),CLSCTX_ALL,nullptr,
                               reinterpret_cast<void**>(v.GetAddressOf()));
    return v;
}
std::wstring identity(IMMDevice* d) {
    LPWSTR raw{};
    if(!d || FAILED(d->GetId(&raw)) || !raw) return {};
    std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> release(raw,CoTaskMemFree);
    return raw;
}
Roles roles(const Devices& devices) {
    Roles ids;
    for(auto role:{eConsole,eMultimedia,eCommunications}) {
        ComPtr<IMMDevice> d;
        if(SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender,role,&d))) ids[role]=identity(d.Get());
    }
    return ids;
}
std::vector<ComPtr<IMMDevice>> active(const Devices& devices,EDataFlow flow) {
    ComPtr<IMMDeviceCollection> list;
    UINT n{};
    if(FAILED(devices->EnumAudioEndpoints(flow,DEVICE_STATE_ACTIVE,&list)) ||
       FAILED(list->GetCount(&n))) return {};
    std::vector<ComPtr<IMMDevice>> entries(n);
    for(UINT i=0;i<n;++i) if(FAILED(list->Item(i,&entries[i]))) return {};
    return entries;
}

// The optional Windows policy interface is used ONLY for rolling back roles.
// Match the ten methods preceding SetDefaultEndpoint in dev_inspector/audio.cpp.
struct __declspec(uuid("F8679F50-850A-41CF-9C72-430F290290C8")) Policy : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR,WAVEFORMATEX**)=0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR,INT,WAVEFORMATEX**)=0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR)=0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR,WAVEFORMATEX*,WAVEFORMATEX*)=0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR,INT,PINT64,PINT64)=0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR,PINT64)=0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR,void*)=0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR,void*)=0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR,const PROPERTYKEY&,PROPVARIANT*)=0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR,const PROPERTYKEY&,PROPVARIANT*)=0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR,ERole)=0;
};
struct __declspec(uuid("CA286FC3-91FD-42C3-8E9B-CAAFA66242E3")) Policy10 : Policy {};
struct Rollback {
    ComPtr<Policy> policy;
    Roles original;
    bool armed{};
    void restore() noexcept {
        if(!armed) return;
        for(auto role:{eConsole,eMultimedia,eCommunications})
            policy->SetDefaultEndpoint(original[role].c_str(),role);
    }
    ~Rollback(){restore();}
};
Result cycle(Context& c,const Devices& d) {
    auto entries=active(d,eRender);
    if(entries.size()<2) return {false,"two active render endpoints required"};
    Rollback back;
    back.original=roles(d);
    for(auto& id:back.original) if(id.empty()) return {false,"render role snapshot unavailable"};
    Roles expected;
    for(size_t i=0;i<entries.size();++i)
        if(identity(entries[i].Get())==back.original[eConsole])
            expected.fill(identity(entries[(i+1)%entries.size()].Get()));
    if(expected[0].empty() || expected[0]==back.original[0]) return {false,"render endpoint rotation ambiguous"};
    constexpr CLSID cls{0x870af99c,0x171d,0x4f9e,{0xaf,0x0d,0xe6,0x3d,0xf4,0x0c,0x2b,0xc9}};
    if(FAILED(CoCreateInstance(cls,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&back.policy)))) {
        ComPtr<Policy10> modern;
        if(FAILED(CoCreateInstance(cls,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&modern))))
            return {false,"no role rollback interface"};
        back.policy=modern;
    }
    if(roles(d)!=back.original || !input_desktop()) return {false,"render role changed before test"};
    back.armed=true;
    bool ack=summon(c,32,"next render");
    bool changed=until(1200,[&]{return roles(d)==expected;});
    if(roles(d)!=back.original) back.restore();
    bool restored=until(2000,[&]{return roles(d)==back.original;});
    if(restored) back.armed=false;
    return {ack && changed && restored,J{{"devices",entries.size()},{"ack",ack},
        {"all_roles_next",changed},{"all_roles_restored",restored}}.dump()};
}
Result mic(Context& c,const Devices& d) {
    auto inputs=active(d,eCapture);
    if(inputs.empty()) return {false,"no active capture endpoint"};
    struct Mutes {
        std::vector<Volume> channels;
        bool armed{};
        bool all(bool muted) const {
            for(auto& v:channels) {
                BOOL value{};
                if(FAILED(v->GetMute(&value)) || !!value!=muted) return false;
            }
            return true;
        }
        void restore() noexcept {
            if(!armed) return;
            for(auto& v:channels) {
                BOOL muted{};
                if(SUCCEEDED(v->GetMute(&muted)) && muted) v->SetMute(FALSE,nullptr);
            }
        }
        ~Mutes(){restore();}
    } saved;
    for(auto& device:inputs) {
        auto v=endpoint(device.Get());
        if(!v) return {false,"capture endpoint volume unavailable"};
        saved.channels.push_back(v);
    }
    // Never unmute a pre-muted microphone. The product command toggles ALL inputs.
    if(!saved.all(false) || !input_desktop()) return {false,"pre-muted or unreadable capture device"};
    saved.armed=true;
    bool ack=summon(c,32,"mic");
    bool changed=until(800,[&]{return saved.all(true);});
    saved.restore();
    bool restored=until(1200,[&]{return saved.all(false);});
    if(restored) saved.armed=false;
    return {ack && changed && restored,J{{"inputs",inputs.size()},{"ack",ack},
        {"all_muted",changed},{"all_restored",restored}}.dump()};
}

Result edge(Context& c,const Devices& d) {
    Window w(c);
    int x=GetSystemMetrics(SM_CXSCREEN)/2,y=GetSystemMetrics(SM_CYSCREEN)-1;
    Off cleanup{c,18};
    auto toast=[&]{return visible(c.host_pid,L"CoopTools_AcrylicToastHud_v1");};
    if(!w.h || !SetWindowPos(w.h,HWND_TOPMOST,x-target_w/2,y-target_h+20,target_w,target_h,SWP_SHOWWINDOW) ||
       !activate(w.h) || !summon(c,18,"on") || !until(3000,[&]{return !toast();}) ||
       !SetCursorPos(x,y) || WindowFromPoint({x,y})!=w.h || !foreground(w.h) || !released())
        return {false,"isolated monitor edge unavailable"};
    ComPtr<IMMDevice> device;
    if(FAILED(d->GetDefaultAudioEndpoint(eRender,eMultimedia,&device)))
        return {false,"render device unavailable"};
    auto id=identity(device.Get());
    auto v=endpoint(device.Get());
    float before{},during{},after{};
    if(id.empty() || !v || FAILED(v->GetMasterVolumeLevelScalar(&before)))
        return {false,"master volume unavailable"};
    struct Level {
        Volume v;
        float value{};
        bool armed{};
        void restore() noexcept { if(armed) v->SetMasterVolumeLevelScalar(value,nullptr); }
        ~Level(){restore();}
    } back{v,before};
    bool up=before<.02f;
    float expected=before+(up?.02f:-.02f);
    INPUT wheel{};
    wheel.type=INPUT_MOUSE;
    wheel.mi.dwFlags=MOUSEEVENTF_WHEEL;
    wheel.mi.mouseData=DWORD(up?WHEEL_DELTA:-WHEEL_DELTA);
    bool sent=foreground(w.h) && input_desktop() && WindowFromPoint({x,y})==w.h &&
        sendFixtureInput(1,&wheel,sizeof(wheel))==1;
    // Restoration must not depend on whether the visual assertion succeeds.
    back.armed=sent;
    bool effect=sent && until(900,[&]{
        if(FAILED(v->GetMasterVolumeLevelScalar(&during))) return false;
        return toast()!=nullptr && std::abs(during-expected)<=.001f;
    });
    back.restore();
    bool restored=until(1000,[&]{return SUCCEEDED(v->GetMasterVolumeLevelScalar(&after)) &&
                                      std::abs(after-before)<.0001f;});
    if(restored) back.armed=false;
    bool same=roles(d)[eMultimedia]==id;
    return {effect && restored && same,J{{"wheel",sent},{"before",before},{"during",during},
        {"after",after},{"same_device",same},{"product_toast_and_step",effect},{"restored",restored}}.dump()};
}
}
void audioEvidence(Context& c,bool volume) {
    Devices devices;
    CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&devices));
    auto probe=[&](const char* key,auto run) {
        Result result{false,"Core Audio or dedicated session unavailable"};
        try {
            CaseGuard reset{c,result};
            if(devices && reset.ready() && clipboard::unchanged()) {
                ShowWindow(c.target,SW_HIDE);
                result=run(c,devices);
            }
        } catch(...) {result={false,"audio observation interrupted, scoped rollback attempted"};}
        c.record(key,result.pass,result.detail);
    };
    if(volume) probe("B18.edge_volume",edge);
    else {
        probe("B32.endpoint",cycle);
        probe("B32.mic",mic);
    }
}
}
