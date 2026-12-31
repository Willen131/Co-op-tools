// Purpose: Local MI-GAN WinML refinement with owned DirectML device and CPU retry
// Entry: Refiner::lookup
// Layer: L4 capture_snip
// Thread: UI and single background worker
// Ownership: session-local resources
// License: GPL-3.0
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.AI.MachineLearning.h>

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <memory>

namespace waml = winrt::Windows::AI::MachineLearning;

#include "Refiner.h"
#include "MarkupInpaintPipeline.h"
#include <condition_variable>
#include <list>
#include <filesystem>
#include <thread>
namespace coop::capture_snip {
namespace {
// COM IMemoryBufferByteAccess 定义，用于零拷贝访问 WinML 张量缓冲区
struct __declspec(uuid("5b0d3235-4dba-4d44-865e-8f1d0e4fd04d")) IMemoryBufferByteAccessLocal : ::IUnknown {
    virtual HRESULT __stdcall GetBuffer(uint8_t **value, uint32_t *capacity) = 0;
};

struct WinMlByteBufferLock {
    winrt::Windows::Foundation::IMemoryBufferReference ref{nullptr};
    uint8_t *data = nullptr;
    uint32_t byteCount = 0;

    explicit WinMlByteBufferLock(const waml::TensorUInt8Bit &tensor) {
        try {
            auto memBuf = tensor.as<winrt::Windows::Foundation::IMemoryBuffer>();
            if (!memBuf)
                return;
            ref = memBuf.CreateReference();
            if (!ref)
                return;
            auto byteAccess = ref.try_as<IMemoryBufferByteAccessLocal>();
            if (!byteAccess)
                return;
            uint8_t *raw = nullptr;
            uint32_t cap = 0;
            if (SUCCEEDED(byteAccess->GetBuffer(&raw, &cap)) && raw && cap > 0) {
                data = raw;
                byteCount = cap;
            }
        } catch (...) {
            data = nullptr;
            byteCount = 0;
        }
    }

    ~WinMlByteBufferLock() { release(); }

    void release() noexcept {
        if (ref) {
            try {
                ref.Close();
            } catch (...) {
            }
            ref = nullptr;
        }
        data = nullptr;
        byteCount = 0;
    }
};

struct WinMlInpaintContext {
    // 绑定独占 D3D11/DXGI 设备（规避 WinML 全局共享 DirectML 设备在卸载会话后永久扣留数百 MB PrivateCommit）
    Microsoft::WRL::ComPtr<ID3D11Device> ownedD3d11Device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ownedD3d11Context;
    Microsoft::WRL::ComPtr<IDXGIDevice3> ownedDxgiDevice;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice ownedWinrtD3dDevice{nullptr};

    waml::LearningModel model{nullptr};
    waml::LearningModelDevice device{nullptr};
    waml::LearningModelSession session{nullptr};
    winrt::hstring imageInName;
    winrt::hstring maskInName;
    winrt::hstring outName;
    bool usingGpu = false;
    int maxInferSide = 256;

    ~WinMlInpaintContext() noexcept {
        if (session) {
            try {
                session.Close();
            } catch (...) {
            }
            session = nullptr;
        }
        if (model) {
            try {
                model.Close();
            } catch (...) {
            }
            model = nullptr;
        }
        device = nullptr;
        if (ownedWinrtD3dDevice) {
            try {
                ownedWinrtD3dDevice.Close();
            } catch (...) {
            }
            ownedWinrtD3dDevice = nullptr;
        }
        if (ownedD3d11Context) {
            try {
                ownedD3d11Context->ClearState();
                ownedD3d11Context->Flush();
            } catch (...) {
            }
            ownedD3d11Context.Reset();
        }
        if (ownedDxgiDevice) {
            try {
                ownedDxgiDevice->Trim();
            } catch (...) {
            }
            ownedDxgiDevice.Reset();
        }
        ownedD3d11Device.Reset();
    }
};

struct Model {
    std::unique_ptr<WinMlInpaintContext> m_winMl;
    bool gpuFailed{};
    bool loaded() const noexcept { return m_winMl && m_winMl->session; }
    void unload() noexcept { m_winMl.reset(); }
    bool load(const std::filesystem::path &modelPath);
    bool run(const std::filesystem::path &modelPath, const cv::Mat &bgrCanvas, const cv::Mat &eraseMask255,
             cv::Mat &outRepairedRoiBgr);
};

bool Model::load(const std::filesystem::path &modelPath) {
    if (m_winMl && m_winMl->session)
        return true;
    try {
        auto ctx = std::make_unique<WinMlInpaintContext>();
        ctx->model = waml::LearningModel::LoadFromFilePath(modelPath.wstring());
        if (!ctx->model)
            return false;

        for (const auto &feat : ctx->model.InputFeatures()) {
            const std::wstring n(feat.Name().c_str());
            if (n.find(L"mask") != std::wstring::npos || n.find(L"Mask") != std::wstring::npos) {
                ctx->maskInName = feat.Name();
            } else if (ctx->imageInName.empty()) {
                ctx->imageInName = feat.Name();
            }
        }
        for (const auto &feat : ctx->model.OutputFeatures()) {
            if (ctx->outName.empty()) {
                ctx->outName = feat.Name();
            }
        }
        if (ctx->imageInName.empty() || ctx->maskInName.empty() || ctx->outName.empty()) {
            return false;
        }

        const bool tryGpu = !gpuFailed;
        bool gpuLoaded = false;
        if (tryGpu) {
            try {
                waml::LearningModelDevice gpuDev{nullptr};
                Microsoft::WRL::ComPtr<IDXGIFactory1> dxgiFactory;
                if (SUCCEEDED(::CreateDXGIFactory1(IID_PPV_ARGS(dxgiFactory.GetAddressOf()))) && dxgiFactory) {
                    Microsoft::WRL::ComPtr<IDXGIAdapter1> bestAdapter;
                    SIZE_T bestVram = 0;
                    for (UINT ai = 0;; ++ai) {
                        Microsoft::WRL::ComPtr<IDXGIAdapter1> ad;
                        if (FAILED(dxgiFactory->EnumAdapters1(ai, ad.GetAddressOf())) || !ad)
                            break;
                        DXGI_ADAPTER_DESC1 desc{};
                        if (FAILED(ad->GetDesc1(&desc)))
                            continue;
                        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || desc.VendorId == 0x1414u)
                            continue;
                        if (!bestAdapter || desc.DedicatedVideoMemory > bestVram) {
                            bestVram = desc.DedicatedVideoMemory;
                            bestAdapter = ad;
                        }
                    }
                    if (bestAdapter) {
                        Microsoft::WRL::ComPtr<ID3D11Device> d3d11;
                        Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dCtx;
                        const D3D_FEATURE_LEVEL reqFl = D3D_FEATURE_LEVEL_11_0;
                        if (SUCCEEDED(::D3D11CreateDevice(bestAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                                          D3D11_CREATE_DEVICE_BGRA_SUPPORT, &reqFl, 1,
                                                          D3D11_SDK_VERSION, d3d11.GetAddressOf(), nullptr,
                                                          d3dCtx.GetAddressOf())) &&
                            d3d11) {
                            Microsoft::WRL::ComPtr<IDXGIDevice3> dxgiDev;
                            winrt::com_ptr<IInspectable> inspectable;
                            if (SUCCEEDED(d3d11.As(&dxgiDev)) && dxgiDev &&
                                SUCCEEDED(
                                    ::CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.Get(), inspectable.put())) &&
                                inspectable) {
                                auto winrtD3d =
                                    inspectable
                                        .as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
                                gpuDev = waml::LearningModelDevice::CreateFromDirect3D11Device(winrtD3d);
                                ctx->ownedD3d11Device = std::move(d3d11);
                                ctx->ownedD3d11Context = std::move(d3dCtx);
                                ctx->ownedDxgiDevice = std::move(dxgiDev);
                                ctx->ownedWinrtD3dDevice = std::move(winrtD3d);
                            }
                        }
                    }
                }
                if (gpuDev) {
                    ctx->device = std::move(gpuDev);
                    ctx->session = waml::LearningModelSession(ctx->model, ctx->device);
                    ctx->usingGpu = true;
                    ctx->maxInferSide = 512;
                    gpuLoaded = true;
                }
            } catch (...) {
                ctx->session = nullptr;
                ctx->device = nullptr;
                if (ctx->ownedWinrtD3dDevice) {
                    try {
                        ctx->ownedWinrtD3dDevice.Close();
                    } catch (...) {
                    }
                    ctx->ownedWinrtD3dDevice = nullptr;
                }
                if (ctx->ownedD3d11Context) {
                    ctx->ownedD3d11Context->ClearState();
                    ctx->ownedD3d11Context->Flush();
                    ctx->ownedD3d11Context.Reset();
                }
                if (ctx->ownedDxgiDevice)
                    ctx->ownedDxgiDevice->Trim();
                ctx->ownedDxgiDevice.Reset();
                ctx->ownedD3d11Device.Reset();
                gpuLoaded = false;
            }
        }

        if (!gpuLoaded) {
            ctx->device = waml::LearningModelDevice(waml::LearningModelDeviceKind::Cpu);
            ctx->session = waml::LearningModelSession(ctx->model, ctx->device);
            ctx->usingGpu = false;
            ctx->maxInferSide = 256;
        }

        m_winMl = std::move(ctx);
        return true;
    } catch (const winrt::hresult_error &) {
        return false;
    } catch (const std::exception &) {
        return false;
    }
}

bool Model::run(const std::filesystem::path &modelPath, const cv::Mat &bgrCanvas, const cv::Mat &eraseMask255,
                cv::Mat &outRepairedRoiBgr) {
    const cv::Rect safeRoi(0, 0, bgrCanvas.cols, bgrCanvas.rows);
    if (safeRoi.width < 16 || safeRoi.height < 16)
        return false;
    bool ok = false;
    {
        // 最多 2 次尝试：若 DirectML GPU 推理遇驱动异常/TDR，自动熔断并当场无感降级 CPU 重试 1 次
        for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
            if (!load(modelPath)) {
                break;
            }
            const bool wasGpu = m_winMl && m_winMl->usingGpu;
            try {
                const int maxInferSide = std::clamp(m_winMl->maxInferSide, 256, 512);
                const cv::Mat cropBgr = bgrCanvas(safeRoi);
                const int maxSide = (std::max)(safeRoi.width, safeRoi.height);
                const float scale = (maxSide > maxInferSide)
                                        ? (static_cast<float>(maxInferSide) / static_cast<float>(maxSide))
                                        : 1.0f;
                const int targetW =
                    (std::max)(64, ((static_cast<int>(std::round(safeRoi.width * scale)) + 7) / 8) * 8);
                const int targetH =
                    (std::max)(64, ((static_cast<int>(std::round(safeRoi.height * scale)) + 7) / 8) * 8);

                cv::Mat resizedBgr, resizedMask;
                if (targetW != safeRoi.width || targetH != safeRoi.height) {
                    cv::resize(cropBgr, resizedBgr, cv::Size(targetW, targetH), 0.0, 0.0, cv::INTER_AREA);
                    cv::resize(eraseMask255, resizedMask, cv::Size(targetW, targetH), 0.0, 0.0, cv::INTER_NEAREST);
                } else {
                    resizedBgr = cropBgr;
                    resizedMask = eraseMask255;
                }

                // 每次推理新建 TensorUInt8Bit（严格遵守 DirectML GPU 不可跨次复写同一 Tensor 铁律）
                auto imgTensor =
                    waml::TensorUInt8Bit::Create(winrt::single_threaded_vector<int64_t>({1, 3, targetH, targetW}));
                auto maskTensor =
                    waml::TensorUInt8Bit::Create(winrt::single_threaded_vector<int64_t>({1, 1, targetH, targetW}));

                const size_t plane = static_cast<size_t>(targetH) * static_cast<size_t>(targetW);
                {
                    WinMlByteBufferLock imgLock(imgTensor);
                    WinMlByteBufferLock maskLock(maskTensor);
                    if (!imgLock.data || imgLock.byteCount < plane * 3 || !maskLock.data ||
                        maskLock.byteCount < plane) {
                        return false;
                    }
                    uint8_t *rCh = imgLock.data;
                    uint8_t *gCh = imgLock.data + plane;
                    uint8_t *bCh = imgLock.data + plane * 2;
                    uint8_t *mCh = maskLock.data;
                    for (int y = 0; y < targetH; ++y) {
                        const auto *bgrRow = resizedBgr.ptr<cv::Vec3b>(y);
                        const auto *mRow = resizedMask.ptr<uint8_t>(y);
                        const size_t base = static_cast<size_t>(y) * static_cast<size_t>(targetW);
                        for (int x = 0; x < targetW; ++x) {
                            rCh[base + x] = bgrRow[x][2];
                            gCh[base + x] = bgrRow[x][1];
                            bCh[base + x] = bgrRow[x][0];
                            // MI-GAN 协议：255 = 保留原图，0 = 需要 AI 修复填充
                            mCh[base + x] = (mRow[x] >= 128) ? 0u : 255u;
                        }
                    }
                }

                waml::LearningModelBinding binding(m_winMl->session);
                binding.Bind(m_winMl->imageInName, imgTensor);
                binding.Bind(m_winMl->maskInName, maskTensor);
                auto evalRes = m_winMl->session.Evaluate(binding, L"");
                auto outTensor = evalRes.Outputs().Lookup(m_winMl->outName).as<waml::TensorUInt8Bit>();
                const auto shape = outTensor.Shape();
                if (shape.Size() != 4 || shape.GetAt(0) != 1 || shape.GetAt(1) != 3 || shape.GetAt(2) <= 0 ||
                    shape.GetAt(3) <= 0 || shape.GetAt(2) > 4096 || shape.GetAt(3) > 4096)
                    return false;
                const int outH = static_cast<int>(shape.GetAt(2));
                const int outW = static_cast<int>(shape.GetAt(3));
                const size_t outPlane = static_cast<size_t>(outH) * static_cast<size_t>(outW);

                cv::Mat outBgr(outH, outW, CV_8UC3);
                {
                    WinMlByteBufferLock outLock(outTensor);
                    std::vector<uint8_t> hostBuf;
                    const uint8_t *srcPtr = nullptr;
                    if (outLock.data && outLock.byteCount >= outPlane * 3) {
                        // 单次整块 memcpy 规避 D3D12 Readback 标量停顿
                        hostBuf.resize(outPlane * 3);
                        std::memcpy(hostBuf.data(), outLock.data, outPlane * 3);
                        srcPtr = hostBuf.data();
                    } else {
                        outLock.release();
                        hostBuf.resize(outPlane * 3);
                        auto vv = outTensor.GetAsVectorView();
                        if (vv.GetMany(0, winrt::array_view<uint8_t>(hostBuf)) != hostBuf.size())
                            return false;
                        srcPtr = hostBuf.data();
                    }
                    const uint8_t *rCh = srcPtr;
                    const uint8_t *gCh = srcPtr + outPlane;
                    const uint8_t *bCh = srcPtr + outPlane * 2;
                    for (int y = 0; y < outH; ++y) {
                        auto *dstRow = outBgr.ptr<cv::Vec3b>(y);
                        const size_t base = static_cast<size_t>(y) * static_cast<size_t>(outW);
                        for (int x = 0; x < outW; ++x) {
                            dstRow[x] = cv::Vec3b(bCh[base + x], gCh[base + x], rCh[base + x]);
                        }
                    }
                }

                if (outW != safeRoi.width || outH != safeRoi.height) {
                    cv::resize(outBgr, outRepairedRoiBgr, cv::Size(safeRoi.width, safeRoi.height), 0.0, 0.0,
                               cv::INTER_CUBIC);
                } else {
                    outRepairedRoiBgr = std::move(outBgr);
                }
                ok = !outRepairedRoiBgr.empty();
            } catch (const winrt::hresult_error &) {
                ok = false;
                if (wasGpu) {
                    gpuFailed = true;
                    m_winMl.reset();
                    continue;
                }
                break;
            }
        }
    }
    return ok;
}

struct Patch {
    cv::Mat source, mask, result;
    bool matches(const cv::Mat &bgr, const cv::Mat &erase) const {
        return source.size() == bgr.size() && std::memcmp(mask.data, erase.data, mask.total()) == 0 &&
               std::memcmp(source.data, bgr.data, source.total() * 3) == 0;
    }
};
} // namespace

struct Refiner::State {
    HWND window;
    std::filesystem::path path;
    std::mutex mutex;
    std::condition_variable_any ready;
    std::deque<Patch> pending;
    std::list<Patch> cache;
    size_t bytes{};
    std::jthread worker;

    State(HWND w, std::filesystem::path file) : window(w), path(std::move(file)) {}
    void run(std::stop_token token) noexcept {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            struct Exit {
                ~Exit() { winrt::uninit_apartment(); }
            } exitApartment;
            Model model;
            while (!token.stop_requested()) {
                Patch job;
                {
                    std::unique_lock lock(mutex);
                    if (model.loaded()) {
                        if (!ready.wait_for(lock, token, std::chrono::seconds(10), [&] { return !pending.empty(); })) {
                            if (token.stop_requested())
                                break;
                            lock.unlock();
                            model.unload();
                            continue;
                        }
                    } else if (!ready.wait(lock, token, [&] { return !pending.empty(); })) {
                        break;
                    }
                    job = std::move(pending.front());
                    pending.pop_front();
                }
                cv::Mat raw;
                if (!model.run(path, job.source, job.mask, raw) || token.stop_requested())
                    continue;
                calibrateAiColorShift(job.source, job.mask, raw);
                if (!validateAiInpaintQuality(job.source, raw, job.mask))
                    continue;
                blendInpaintResultFeathered(job.source, raw, job.mask, 3, job.result);
                {
                    std::lock_guard lock(mutex);
                    bytes += job.source.total() * 7;
                    cache.push_front(std::move(job));
                    while (cache.size() > 32 || bytes > 24 * 1024 * 1024) {
                        bytes -= cache.back().source.total() * 7;
                        cache.pop_back();
                    }
                }
                if (!token.stop_requested())
                    PostMessageW(window, refined, 0, 0);
            }
        } catch (...) {
            // The synchronous Telea result remains valid if the optional backend fails.
        }
    }
};
Refiner::Refiner() = default;
Refiner::~Refiner() = default;
void Refiner::open(HWND window) {
    reset();
    wchar_t exe[32768];
    auto length = GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe)));
    if (!length || length >= std::size(exe))
        return;
    auto path = std::filesystem::path(exe).parent_path() / L"models" / L"migan_pipeline_v2.onnx";
    std::error_code ec;
    const bool regular = std::filesystem::is_regular_file(path, ec) && !ec;
    const auto bytes = regular ? std::filesystem::file_size(path, ec) : 0ULL;
    if (regular && !ec && bytes >= (1ULL << 20) && bytes <= (256ULL << 20))
        state = std::make_unique<State>(window, std::move(path));
}
void Refiner::reset() noexcept {
    state.reset();
    requested = nullptr;
}
cv::Mat Refiner::lookup(const cv::Mat &bgr, const cv::Mat &mask, const Mark &mark) {
    if (!state || bgr.empty() || mask.empty() || bgr.type() != CV_8UC3 || mask.type() != CV_8UC1 ||
        bgr.size() != mask.size() || bgr.total() > (24 * 1024 * 1024) / 7 ||
        !bgr.isContinuous() || !mask.isContinuous())
        return {};
    std::lock_guard lock(state->mutex);
    auto &cache = state->cache;
    for (auto it = cache.begin(); it != cache.end(); ++it) {
        if (it->matches(bgr, mask)) {
            cache.splice(cache.begin(), cache, it);
            return cache.front().result;
        }
    }
    if (&mark == requested) {
        if (!state->worker.joinable())
            state->worker = std::jthread([s = state.get()](std::stop_token stop) { s->run(stop); });
        if (state->pending.size() >= 4)
            state->pending.pop_front();
        state->pending.push_back({bgr, mask, {}});
        state->ready.notify_one();
    }
    return {};
}
} // namespace coop::capture_snip
