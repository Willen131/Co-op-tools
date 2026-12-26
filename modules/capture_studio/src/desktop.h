// Purpose: Region readback from the DXGI output owning the capture rectangle
// Entry: Desktop::open, read, reset
// Layer: L4 capture_studio
// Thread: Recording worker
// Ownership: One duplication session and staging surface per recording
// License: GPL-3.0
#pragma once
#include <d3d11.h>
#include <dxgi1_5.h>
#include <DirectXPackedVector.h>
#include <array>
#include <cmath>
#include <wrl/client.h>
#include <cstdint>
#include <cstring>

namespace coop::capture_studio {
class Desktop {
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11Device> device;
    Ptr<ID3D11DeviceContext> context;
    Ptr<IDXGIOutputDuplication> session;
    Ptr<ID3D11Texture2D> staging;
    D3D11_BOX box{};
    DXGI_FORMAT format{};
    enum class OpenStatus { Ok, Transient, StaticUnsupported };
    OpenStatus lastStatus=OpenStatus::Ok;
    bool presented=false;
    static bool isStaticHresult(HRESULT hr) noexcept {
        return hr==DXGI_ERROR_UNSUPPORTED || hr==E_NOTIMPL || hr==E_NOINTERFACE;
    }
    static const auto& toneCurve() {
        static const auto table=[] {
            std::array<uint8_t,65536> lut{};
            for (unsigned i=0;i<0x7c00;++i) {
                const float linear=DirectX::PackedVector::XMConvertHalfToFloat(static_cast<uint16_t>(i));
                const float x=linear/(1.f+linear);
                const float srgb=x<=.0031308f ? 12.92f*x : 1.055f*std::pow(x,1.f/2.4f)-.055f;
                lut[i]=static_cast<uint8_t>(srgb*255.f+.5f);
            }
            return lut;
        }();
        return table;
    }
public:
    void trim() noexcept {
        Ptr<IDXGIDevice3> dxgi;
        if (context) { context->ClearState(); context->Flush(); }
        if (device && SUCCEEDED(device.As(&dxgi))) dxgi->Trim();
    }
    void reset() noexcept {
        presented=false;
        staging.Reset();
        session.Reset();
        trim();
        context.Reset();
        device.Reset();
    }
    ~Desktop() { reset(); }
    bool staticFallback() const noexcept { return lastStatus==OpenStatus::StaticUnsupported; }
    bool open(RECT r) {
        auto fail=[&](OpenStatus status) noexcept {
            reset();
            lastStatus=status;
            return false;
        };
        reset();
        lastStatus=OpenStatus::Transient;
        Ptr<IDXGIFactory1> factory;
        const HRESULT fhr=CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(fhr))
            return fail(isStaticHresult(fhr)?OpenStatus::StaticUnsupported:OpenStatus::Transient);
        for (UINT i=0;;++i) {
            Ptr<IDXGIAdapter1> adapter;
            const HRESULT ahr=factory->EnumAdapters1(i,&adapter);
            if (ahr==DXGI_ERROR_NOT_FOUND) break;
            if (FAILED(ahr))
                return fail(isStaticHresult(ahr)?OpenStatus::StaticUnsupported:OpenStatus::Transient);
            for (UINT j=0;;++j) {
                Ptr<IDXGIOutput> output;
                const auto result=adapter->EnumOutputs(j,&output);
                if (result==DXGI_ERROR_NOT_FOUND) break;
                if (FAILED(result))
                    return fail(isStaticHresult(result)?OpenStatus::StaticUnsupported:OpenStatus::Transient);
                DXGI_OUTPUT_DESC desc{};
                if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;
                auto area=desc.DesktopCoordinates;
                if (r.left<area.left || r.top<area.top || r.right>area.right || r.bottom>area.bottom) continue;
                if (desc.Rotation!=DXGI_MODE_ROTATION_IDENTITY)
                    return fail(OpenStatus::StaticUnsupported);
                Ptr<IDXGIOutput1> source;
                if (FAILED(output.As(&source)))
                    return fail(OpenStatus::StaticUnsupported);
                const HRESULT dhr=D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,
                    nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context);
                if (FAILED(dhr))
                    return fail(isStaticHresult(dhr)?OpenStatus::StaticUnsupported:OpenStatus::Transient);
                Ptr<IDXGIOutput5> advanced;
                constexpr DXGI_FORMAT formats[]{DXGI_FORMAT_R16G16B16A16_FLOAT,DXGI_FORMAT_B8G8R8A8_UNORM};
                HRESULT dupHr=E_NOINTERFACE;
                if (SUCCEEDED(output.As(&advanced)))
                    dupHr=advanced->DuplicateOutput1(device.Get(),0,2,formats,&session);
                if (FAILED(dupHr)) {
                    const HRESULT dup0Hr=source->DuplicateOutput(device.Get(),&session);
                    if (FAILED(dup0Hr))
                        return fail(isStaticHresult(dup0Hr)?OpenStatus::StaticUnsupported:OpenStatus::Transient);
                }
                DXGI_OUTDUPL_DESC actual{};
                session->GetDesc(&actual);
                format=actual.ModeDesc.Format;
                if (format!=formats[0] && format!=formats[1])
                    return fail(OpenStatus::StaticUnsupported);
                box={UINT(r.left-area.left),UINT(r.top-area.top),0,UINT(r.right-area.left),UINT(r.bottom-area.top),1};
                D3D11_TEXTURE2D_DESC texture{};
                texture.Width=box.right-box.left;
                texture.Height=box.bottom-box.top;
                texture.Format=format;
                texture.MipLevels=texture.ArraySize=texture.SampleDesc.Count=1;
                texture.Usage=D3D11_USAGE_STAGING;
                texture.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                const HRESULT shr=device->CreateTexture2D(&texture,nullptr,&staging);
                if (FAILED(shr))
                    return fail(isStaticHresult(shr)?OpenStatus::StaticUnsupported:OpenStatus::Transient);
                lastStatus=OpenStatus::Ok;
                return true;
            }
        }
        // Cross-monitor selection or session without a DXGI desktop output (e.g., RDP).
        return fail(OpenStatus::StaticUnsupported);
    }
    HRESULT read(void* dst) {
        DXGI_OUTDUPL_FRAME_INFO info{};
        Ptr<IDXGIResource> resource;
        HRESULT result=session->AcquireNextFrame(0,&info,&resource);
        if (FAILED(result)) return result;
        struct Lease {
            IDXGIOutputDuplication* owner;
            ~Lease() { owner->ReleaseFrame(); }
        } lease{session.Get()};
        if (info.LastPresentTime.QuadPart!=0 || info.AccumulatedFrames>0)
            presented=true;
        if (!presented) return DXGI_ERROR_WAIT_TIMEOUT;
        Ptr<ID3D11Texture2D> frame;
        if (FAILED(resource.As(&frame))) return E_FAIL;
        D3D11_TEXTURE2D_DESC desc{};
        frame->GetDesc(&desc);
        if (desc.Format!=format || desc.Width<box.right || desc.Height<box.bottom) return E_FAIL;
        context->CopySubresourceRegion(staging.Get(),0,0,0,0,frame.Get(),0,&box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        result=context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped);
        if (FAILED(result)) return result;
        const size_t pitch=(box.right-box.left)*4;
        for (size_t y=0;y<box.bottom-box.top;++y) {
            auto* out=static_cast<uint8_t*>(dst)+pitch*y;
            auto* row=static_cast<uint8_t*>(mapped.pData)+mapped.RowPitch*y;
            if (format==DXGI_FORMAT_B8G8R8A8_UNORM) memcpy(out,row,pitch);
            else {
                const auto& lut=toneCurve();
                auto* in=reinterpret_cast<const uint16_t*>(row);
                for (size_t x=0;x<pitch;x+=4) {
                    out[x]=lut[in[x+2]]; out[x+1]=lut[in[x+1]];
                    out[x+2]=lut[in[x]]; out[x+3]=255;
                }
            }
        }
        context->Unmap(staging.Get(),0);
        return S_OK;
    }
};
// Diagnostic used by export tests only. Black images are valid capture frames.
inline bool nonBlack(const uint32_t* frame,int w,int h) {
    uint32_t channels=0;
    for (int y=1;y<16;y+=2) for (int x=1;x<16;x+=2)
        channels|=frame[(y*h/16)*w+x*w/16];
    return (channels&0x00fcfcfc)!=0;
}
}
