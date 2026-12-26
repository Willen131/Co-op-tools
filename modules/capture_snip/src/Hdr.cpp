// Purpose: Adapted from upstream capture/CaptureBackend.cpp
// Entry: toneMapScRgbFp16RowToBgra8
// Layer: L4 capture_snip
// Thread: capture worker
// Ownership: caller-owned buffers
// License: GPL-3.0
#include "Backend.h"
#include <array>
#include <cmath>
#include <algorithm>
namespace coop::capture_snip {
using Microsoft::WRL::ComPtr;
constexpr float kDefaultSdrWhiteNits = 240.0f;
constexpr float kScRgbReferenceWhiteNits = 80.0f;

float halfFloatToFloat(std::uint16_t bits) noexcept {
    const std::uint32_t sign = (static_cast<std::uint32_t>(bits) & 0x8000u) << 16u;
    const std::uint32_t exp = (static_cast<std::uint32_t>(bits) >> 10u) & 0x1Fu;
    const std::uint32_t mant = static_cast<std::uint32_t>(bits) & 0x03FFu;

    std::uint32_t f32Bits = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            f32Bits = sign;
        } else {
            // Subnormal half-float: normalize mantissa into IEEE-754 float32
            std::uint32_t m = mant;
            int e = -14;
            while ((m & 0x0400u) == 0u) {
                m <<= 1u;
                --e;
            }
            m &= 0x03FFu;
            const std::uint32_t fExp = static_cast<std::uint32_t>(e + 127) << 23u;
            f32Bits = sign | fExp | (m << 13u);
        }
    } else if (exp == 31u) {
        // NaN or Inf: sanitize to finite display-safe range
        if (mant != 0u || sign != 0u) {
            return 0.0f;
        }
        return 65504.0f;
    } else {
        f32Bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
    }

    float out = 0.0f;
    std::memcpy(&out, &f32Bits, sizeof(out));
    return out;
}

bool isHdrColorSpace(DXGI_COLOR_SPACE_TYPE colorSpace) noexcept {
    return colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
           colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
}

float queryDisplaySdrWhiteNits(const wchar_t *gdiDeviceName) noexcept {
    if (!gdiDeviceName || gdiDeviceName[0] == L'\0') {
        return kDefaultSdrWhiteNits;
    }
    UINT32 pathCount = 0;
    UINT32 modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS ||
        pathCount == 0) {
        return kDefaultSdrWhiteNits;
    }

    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) !=
        ERROR_SUCCESS) {
        return kDefaultSdrWhiteNits;
    }

    for (UINT32 i = 0; i < pathCount; ++i) {
        const auto &path = paths[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
        sourceName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        sourceName.header.size = sizeof(sourceName);
        sourceName.header.adapterId = path.sourceInfo.adapterId;
        sourceName.header.id = path.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS) {
            continue;
        }
        if (_wcsicmp(sourceName.viewGdiDeviceName, gdiDeviceName) != 0) {
            continue;
        }
        // DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL is an enum constant (not a macro) in wingdi.h.
        DISPLAYCONFIG_SDR_WHITE_LEVEL whiteLevel{};
        whiteLevel.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        whiteLevel.header.size = sizeof(whiteLevel);
        whiteLevel.header.adapterId = path.targetInfo.adapterId;
        whiteLevel.header.id = path.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&whiteLevel.header) == ERROR_SUCCESS && whiteLevel.SDRWhiteLevel > 0) {
            const float nits = kScRgbReferenceWhiteNits * (static_cast<float>(whiteLevel.SDRWhiteLevel) / 1000.0f);
            return std::clamp(nits, 80.0f, 1000.0f);
        }
        break;
    }
    return kDefaultSdrWhiteNits;
}

const std::array<float, 65536> &fp16DecodeLut() noexcept {
    static const std::array<float, 65536> table = []() {
        std::array<float, 65536> lut{};
        for (std::uint32_t i = 0; i < 65536u; ++i) {
            lut[i] = halfFloatToFloat(static_cast<std::uint16_t>(i));
        }
        return lut;
    }();
    return table;
}

constexpr int kSrgbLutSize = 4096;

const std::array<std::uint8_t, kSrgbLutSize + 1> &linearToSrgbLut() noexcept {
    static const std::array<std::uint8_t, kSrgbLutSize + 1> table = []() {
        std::array<std::uint8_t, kSrgbLutSize + 1> lut{};
        for (int i = 0; i <= kSrgbLutSize; ++i) {
            const float lin = static_cast<float>(i) / static_cast<float>(kSrgbLutSize);
            const float srgb =
                (lin <= 0.0031308f) ? (lin * 12.92f) : (1.055f * std::pow(lin, 1.0f / 2.4f) - 0.055f);
            const int byteVal = static_cast<int>(std::lround(std::clamp(srgb, 0.0f, 1.0f) * 255.0f));
            lut[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(std::clamp(byteVal, 0, 255));
        }
        return lut;
    }();
    return table;
}

inline std::uint8_t encodeLinearToSrgb8(float linearVal,
                                        const std::array<std::uint8_t, kSrgbLutSize + 1> &srgbLut) noexcept {
    const float clamped = std::clamp(linearVal, 0.0f, 1.0f);
    const int idx = static_cast<int>(clamped * static_cast<float>(kSrgbLutSize) + 0.5f);
    return srgbLut[static_cast<std::size_t>(std::clamp(idx, 0, kSrgbLutSize))];
}

inline float applyFilmicShoulder(float x) noexcept {
    if (x <= 0.0f)
        return 0.0f;
    // C1-continuous filmic highlight shoulder (inspired by ACES / Hable):
    // - Keeps [0, 0.78] linear (90% of sRGB tones and UI text) exact with zero darkening;
    // - Maps SDR white (1.0) cleanly to bright neutral white (~242/255) without graying;
    // - Smoothly rolls off HDR specular/video peaks (1.0..12.5x) without washing out.
    constexpr float kKnee = 0.78f;
    constexpr float kHead = 1.0f - kKnee;
    if (x <= kKnee)
        return x;
    const float t = x - kKnee;
    return kKnee + kHead * (t / (t + kHead));
}

bool detectHdrHighlightsInFp16Surface(const std::uint8_t *basePtr, int rowPitchBytes, int width, int height,
                                      float sdrWhiteNits) noexcept {
    if (!basePtr || width <= 0 || height <= 0 || rowPitchBytes < width * 8) {
        return false;
    }
    const float safeNits =
        (sdrWhiteNits >= 40.0f && sdrWhiteNits <= 2000.0f) ? sdrWhiteNits : kDefaultSdrWhiteNits;
    const float invSdrScale = kScRgbReferenceWhiteNits / safeNits;
    const auto &fp16Lut = fp16DecodeLut();
    const int stepY = (std::max)(1, height / 64);
    const int stepX = (std::max)(1, width / 64);
    for (int y = 0; y < height; y += stepY) {
        const auto *row = reinterpret_cast<const std::uint16_t *>(
            basePtr + static_cast<std::size_t>(y) * static_cast<std::size_t>(rowPitchBytes));
        for (int x = 0; x < width; x += stepX) {
            const std::uint16_t *px = row + static_cast<std::size_t>(x) * 4u;
            const float r = fp16Lut[px[0]] * invSdrScale;
            const float g = fp16Lut[px[1]] * invSdrScale;
            const float b = fp16Lut[px[2]] * invSdrScale;
            if (r > 1.05f || g > 1.05f || b > 1.05f) {
                return true;
            }
        }
    }
    return false;
}

bool queryOutputHdrState(IDXGIOutput *output, float &outSdrWhiteNits) noexcept {
    outSdrWhiteNits = kDefaultSdrWhiteNits;
    if (!output)
        return false;
    ComPtr<IDXGIOutput6> output6;
    if (FAILED(output->QueryInterface(IID_PPV_ARGS(&output6))) || !output6) {
        return false;
    }
    DXGI_OUTPUT_DESC1 desc1{};
    if (FAILED(output6->GetDesc1(&desc1)) || !desc1.AttachedToDesktop) {
        return false;
    }
    if (!isHdrColorSpace(desc1.ColorSpace)) {
        return false;
    }
    outSdrWhiteNits = queryDisplaySdrWhiteNits(desc1.DeviceName);
    return true;
}

HRESULT createDevice(IDXGIAdapter *adapter, ComPtr<ID3D11Device> &device, ComPtr<ID3D11DeviceContext> &context) {
    constexpr std::array featureLevels{D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                       D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL selected{};
    HRESULT result = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       featureLevels.data(), static_cast<UINT>(featureLevels.size()),
                                       D3D11_SDK_VERSION, &device, &selected, &context);
    if (result == E_INVALIDARG) {
        result = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   featureLevels.data() + 1, static_cast<UINT>(featureLevels.size() - 1),
                                   D3D11_SDK_VERSION, &device, &selected, &context);
    }
    return result;
}
void toneMapScRgbFp16RowToBgra8(const std::uint16_t *srcRgba16f, std::uint8_t *dstBgra8, int pixelCount,
                                float sdrWhiteNits, bool hasHdrHighlights) noexcept {
    if (!srcRgba16f || !dstBgra8 || pixelCount <= 0) {
        return;
    }
    const float safeNits =
        (sdrWhiteNits >= 40.0f && sdrWhiteNits <= 2000.0f) ? sdrWhiteNits : kDefaultSdrWhiteNits;
    const float invSdrScale = kScRgbReferenceWhiteNits / safeNits;
    const auto &fp16Lut = fp16DecodeLut();
    const auto &srgbLut = linearToSrgbLut();

    for (int i = 0; i < pixelCount; ++i) {
        const std::uint16_t *sp = srcRgba16f + static_cast<std::size_t>(i) * 4u;
        float r = fp16Lut[sp[0]] * invSdrScale;
        float g = fp16Lut[sp[1]] * invSdrScale;
        float b = fp16Lut[sp[2]] * invSdrScale;

        // Wide-gamut scRGB (BT.2020 / P3) may contain negative sRGB components;
        // desaturate smoothly toward Rec.709 luminance to prevent harsh hue clipping.
        const float minC = (std::min)({r, g, b});
        if (minC < 0.0f) {
            const float luma = (std::max)(0.0f, 0.2126f * r + 0.7152f * g + 0.0722f * b);
            if (luma <= 0.0f) {
                r = g = b = 0.0f;
            } else {
                const float denom = luma - minC;
                const float t = (denom > 1e-6f) ? (luma / denom) : 0.0f;
                r = luma + (r - luma) * t;
                g = luma + (g - luma) * t;
                b = luma + (b - luma) * t;
            }
        }

        if (hasHdrHighlights) {
            r = applyFilmicShoulder(r);
            g = applyFilmicShoulder(g);
            b = applyFilmicShoulder(b);
        }

        std::uint8_t *dp = dstBgra8 + static_cast<std::size_t>(i) * 4u;
        dp[0] = encodeLinearToSrgb8(b, srgbLut);
        dp[1] = encodeLinearToSrgb8(g, srgbLut);
        dp[2] = encodeLinearToSrgb8(r, srgbLut);
        dp[3] = 0xFFu;
    }
}
} // namespace coop::capture_snip
