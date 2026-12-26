// Purpose: worker apartment and bounded memory-only image previews
// Entry: WorkerApartment, ImageSlot, PreviewImage
// Layer: L4
// Thread: MTA workers share two decode slots
// Ownership: source Clip must outlive PreviewImage and its memory stream
// License: GPL-3.0
#pragma once
#include "core.h"
#include <coop/foundation.h>
#include <wincodec.h>
#include <semaphore>
#include <chrono>

namespace coop::clipboard_input {
struct WorkerApartment {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    WorkerApartment() = default;
    WorkerApartment(const WorkerApartment&) = delete;
    ~WorkerApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};
class ImageSlot {
    inline static std::counting_semaphore<2> slots{2};
public:
    explicit ImageSlot(HANDLE cancel) {
        const auto until = GetTickCount64() + 4000;
        do {
            check(!cancel || WaitForSingleObject(cancel, 0) == WAIT_TIMEOUT);
            if (slots.try_acquire_for(std::chrono::milliseconds(20))) return;
        } while (GetTickCount64() < until);
        check(false);
    }
    ImageSlot(const ImageSlot&) = delete;
    ~ImageSlot() { slots.release(); }
};
struct Dimensions { UINT width{}, height{}; };
Dimensions pngDimensions(std::string_view);
class PreviewImage {
    std::string bmp;
    foundation::ComPtr<IWICImagingFactory> factory;
    foundation::ComPtr<IWICStream> stream;
    foundation::ComPtr<IWICBitmapDecoder> decoder;
    foundation::ComPtr<IWICBitmapFrameDecode> frame;
    foundation::ComPtr<IWICFormatConverter> pixels;
public:
    Dimensions size;
    explicit PreviewImage(const Clip&);
    PreviewImage(const PreviewImage&) = delete;
    std::string png(UINT edge) const;
};
std::string encodeBase64(std::string_view);
}
