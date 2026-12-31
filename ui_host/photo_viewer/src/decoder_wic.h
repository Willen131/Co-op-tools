#pragma once
// Purpose: WIC decoder, EXIF reader and missing-codec fallback chain.
// Entry: decode_wic_file, decode_wic_bytes, decode_wic_thumbnail.
// Layer: L5 ui_host
// Thread: safe on any worker thread via thread-local RAII COM/WIC context.
// Ownership: owns ComPtr internally; returns owning DecodedImage.
// License: GPL-3.0

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include "viewer_types.h"

namespace coop::viewer {

struct ScopedComApartment {
    bool inited = false;
    explicit ScopedComApartment(DWORD preferred = COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE) noexcept {
        HRESULT hr = CoInitializeEx(nullptr, preferred);
        if (hr == RPC_E_CHANGED_MODE) {
            const DWORD alt = (preferred & COINIT_APARTMENTTHREADED)
                ? COINIT_MULTITHREADED
                : (COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            hr = CoInitializeEx(nullptr, alt);
        }
        inited = SUCCEEDED(hr);
    }
    ~ScopedComApartment() noexcept {
        if (inited) CoUninitialize();
    }
    ScopedComApartment(const ScopedComApartment&) = delete;
    ScopedComApartment& operator=(const ScopedComApartment&) = delete;
};

[[nodiscard]] IWICImagingFactory* thread_wic_factory() noexcept;
void release_thread_wic_factory() noexcept;
void release_thread_svg_context() noexcept;

[[nodiscard]] bool is_wic_missing_codec_hr(long hr) noexcept;

[[nodiscard]] DecodedImage decode_wic_file(
    std::wstring_view path, uint64_t fileSize, bool allowShellFallback = false) noexcept;

[[nodiscard]] DecodedImage decode_wic_bytes(
    std::wstring_view path, std::span<const uint8_t> bytes,
    std::string_view formatHint = {}) noexcept;

[[nodiscard]] bool decode_wic_thumbnail(
    std::wstring_view path, uint32_t maxSide, ThumbnailBitmap& outThumb) noexcept;

[[nodiscard]] DecodedImage decode_embedded_jpeg_fallback(
    std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> fileBytes,
    std::string_view formatLabel) noexcept;

[[nodiscard]] DecodedImage decode_shell_thumbnail_fallback(
    std::wstring_view path, uint32_t maxSide) noexcept;

[[nodiscard]] bool save_frame_as_png(
    std::wstring_view path, const ImageFrame& frame) noexcept;

} // namespace coop::viewer
