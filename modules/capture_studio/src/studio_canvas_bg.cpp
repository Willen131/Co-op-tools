// Purpose: Import custom studio images and render cover backgrounds
// Entry: chooseCanvasImage, pasteCanvasImage, canvasBackground
// Layer: L4 capture_studio
// Thread: Dialog and clipboard on UI, synchronized cache for render workers
// Ownership: Scoped COM interfaces and clipboard access, immutable pixel buffers
// License: GPL-3.0
#include "studio_canvas_bg.h"
#include <coop/foundation.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <webp/decode.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <list>
#include <mutex>

namespace coop::capture_studio {
namespace {
using Microsoft::WRL::ComPtr;
using Bitmap = std::vector<uint32_t>;
constexpr size_t maxBytes = 512ull * 1024 * 1024;
constexpr int maxEdge = 3840;
constexpr int thumbSize = 64;

struct Apartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};

bool validSource(UINT w, UINT h) {
    return w && h && w <= 65536 && h <= 65536 && uint64_t(w) * h <= maxBytes / 4;
}

void setSize(CustomCanvasImage& image, UINT w, UINT h) {
    const double scale = std::min(1., double(maxEdge) / std::max(w, h));
    image.width = std::max(1, int(std::lround(w * scale)));
    image.height = std::max(1, int(std::lround(h * scale)));
    image.pixels.resize(size_t(image.width) * image.height);
}

Bitmap cover(const CustomCanvasImage& image, int w, int h);

CanvasImage finish(std::shared_ptr<CustomCanvasImage> image) {
    uint64_t hash = 14695981039346656037ull;
    auto add = [&](uint32_t value) { hash = (hash ^ value) * 1099511628211ull; };
    add(image->width);
    add(image->height);
    for (uint32_t pixel : image->pixels) add(pixel);
    image->id = hash ? hash : 1;
    image->thumbnail = cover(*image, thumbSize, thumbSize);
    constexpr double radius = thumbSize / 2.;
    for (int y = 0; y < thumbSize; ++y) {
        for (int x = 0; x < thumbSize; ++x) {
            const double distance = std::hypot(x + .5 - radius, y + .5 - radius);
            const auto alpha = uint32_t(std::lround(255 * std::clamp(radius + .5 - distance, 0., 1.)));
            auto& pixel = image->thumbnail[size_t(y) * thumbSize + x];
            pixel = alpha ? (pixel & 0xffffffu) | (alpha << 24) : 0;
        }
    }
    return image;
}

ComPtr<IWICImagingFactory> imagingFactory() {
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory)))) return {};
    return factory;
}

CanvasImage readBitmap(IWICImagingFactory* factory, IWICBitmapSource* source, bool bottomUp = false) {
    UINT w = 0, h = 0;
    if (FAILED(source->GetSize(&w, &h)) || !validSource(w, h)) return {};
    auto image = std::make_shared<CustomCanvasImage>();
    setSize(*image, w, h);
    ComPtr<IWICBitmapScaler> scaler;
    if (std::max(w, h) > UINT(maxEdge)) {
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source, image->width, image->height, WICBitmapInterpolationModeFant)))
            return {};
        source = scaler.Get();
    }
    ComPtr<IWICFormatConverter> converter;
    auto& pixels = image->pixels;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0., WICBitmapPaletteTypeCustom)) ||
        FAILED(converter->CopyPixels(nullptr, UINT(image->width * 4), UINT(pixels.size() * 4),
                                     reinterpret_cast<BYTE*>(pixels.data())))) return {};
    if (bottomUp) {
        for (int y = 0; y < image->height / 2; ++y) {
            auto* top = pixels.data() + y * image->width;
            auto* bottom = pixels.data() + (image->height - 1 - y) * image->width;
            std::swap_ranges(top, top + image->width, bottom);
        }
    }
    return finish(std::move(image));
}

CanvasImage readFrame(IWICImagingFactory* factory, IWICBitmapDecoder* decoder, bool pngOnly) {
    GUID type{};
    if (FAILED(decoder->GetContainerFormat(&type))) return {};
    if (type != GUID_ContainerFormatPng && (pngOnly || (type != GUID_ContainerFormatJpeg &&
        type != GUID_ContainerFormatBmp && type != GUID_ContainerFormatWebp))) return {};
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return {};
    return readBitmap(factory, frame.Get());
}

// Windows installations without the optional WebP codec can still import a background.
CanvasImage readWebP(const std::wstring& path) {
    std::ifstream input(path.c_str(), std::ios::binary | std::ios::ate);
    const std::streamoff length = input.tellg();
    if (length < 12 || length > std::streamoff(maxBytes)) return {};
    input.seekg(0);
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    if (!input.read(reinterpret_cast<char*>(bytes.data()), length)) return {};
    WebPDecoderConfig config{};
    if (!WebPInitDecoderConfig(&config) ||
        WebPGetFeatures(bytes.data(), bytes.size(), &config.input) != VP8_STATUS_OK ||
        !validSource(config.input.width, config.input.height)) return {};
    auto image = std::make_shared<CustomCanvasImage>();
    setSize(*image, config.input.width, config.input.height);
    config.options.use_scaling = image->width != config.input.width || image->height != config.input.height;
    config.options.scaled_width = image->width;
    config.options.scaled_height = image->height;
    config.output.colorspace = MODE_BGRA;
    config.output.is_external_memory = 1;
    config.output.u.RGBA.rgba = reinterpret_cast<uint8_t*>(image->pixels.data());
    config.output.u.RGBA.stride = image->width * 4;
    config.output.u.RGBA.size = image->pixels.size() * 4;
    const auto status = WebPDecode(bytes.data(), bytes.size(), &config);
    WebPFreeDecBuffer(&config.output);
    return status == VP8_STATUS_OK ? finish(std::move(image)) : CanvasImage{};
}
}

CanvasImage loadCanvasImage(const std::wstring& path) {
    if (path.empty()) return {};
    Apartment apartment;
    auto factory = imagingFactory();
    ComPtr<IWICBitmapDecoder> decoder;
    if (factory && SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                                WICDecodeMetadataCacheOnDemand, &decoder))) {
        if (auto image = readFrame(factory.Get(), decoder.Get(), false)) return image;
        decoder.Reset();
    }
    const auto dot = path.find_last_of(L'.');
    if (dot != path.npos && !_wcsicmp(path.c_str() + dot, L".webp")) return readWebP(path);
    return {};
}

CanvasImage decodeCanvasPng(std::span<const uint8_t> bytes) {
    constexpr uint8_t magic[] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (bytes.size() < sizeof(magic) || bytes.size() > maxBytes ||
        std::memcmp(bytes.data(), magic, sizeof(magic))) return {};
    Apartment apartment;
    auto factory = imagingFactory();
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    if (!factory || FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), DWORD(bytes.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                &decoder))) return {};
    return readFrame(factory.Get(), decoder.Get(), true);
}

CanvasImage decodeCanvasDib(std::span<const uint8_t> bytes) {
    BITMAPINFOHEADER header{};
    if (bytes.size() < sizeof(header) || bytes.size() > maxBytes) return {};
    std::memcpy(&header, bytes.data(), sizeof(header));
    const size_t size = header.biSize;
    if ((size != sizeof(header) && size != 52 && size != 56 &&
         size != sizeof(BITMAPV4HEADER) && size != sizeof(BITMAPV5HEADER)) || size > bytes.size() ||
        header.biPlanes != 1 || header.biWidth <= 0 || !header.biHeight ||
        (header.biBitCount != 24 && header.biBitCount != 32) ||
        (header.biCompression != BI_RGB && header.biCompression != BI_BITFIELDS)) return {};
    const UINT w = UINT(header.biWidth), h = UINT(std::abs(int64_t(header.biHeight)));
    if (!validSource(w, h)) return {};
    size_t offset = size;
    bool alpha = false;
    if (header.biCompression == BI_BITFIELDS) {
        if (header.biBitCount != 32) return {};
        DWORD masks[4]{};
        const size_t maskBytes = size >= 56 ? 16 : 12;
        if (bytes.size() - sizeof(header) < maskBytes) return {};
        std::memcpy(masks, bytes.data() + sizeof(header), maskBytes);
        if (masks[0] != 0xff0000 || masks[1] != 0xff00 || masks[2] != 0xff ||
            (masks[3] && masks[3] != 0xff000000)) return {};
        alpha = masks[3] != 0;
        if (size == sizeof(header)) offset += maskBytes;
    }
    const size_t stride = ((size_t(w) * header.biBitCount + 31) / 32) * 4;
    const size_t length = stride * h;
    if (header.biClrUsed > (bytes.size() - offset) / sizeof(RGBQUAD)) return {};
    offset += size_t(header.biClrUsed) * sizeof(RGBQUAD);
    if (length > bytes.size() - offset || (header.biSizeImage &&
        (header.biSizeImage < length || header.biSizeImage > bytes.size() - offset))) return {};
    if (size == sizeof(BITMAPV5HEADER)) {
        BITMAPV5HEADER v5{};
        std::memcpy(&v5, bytes.data(), sizeof(v5));
        if (v5.bV5ProfileSize && (v5.bV5ProfileData < offset + length ||
            v5.bV5ProfileData > bytes.size() || v5.bV5ProfileSize > bytes.size() - v5.bV5ProfileData))
            return {};
    }
    Apartment apartment;
    auto factory = imagingFactory();
    ComPtr<IWICBitmap> bitmap;
    const auto& format = header.biBitCount == 24 ? GUID_WICPixelFormat24bppBGR :
                         alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat32bppBGR;
    if (!factory || FAILED(factory->CreateBitmapFromMemory(w, h, format, UINT(stride), UINT(length),
        const_cast<BYTE*>(bytes.data() + offset), &bitmap))) return {};
    return readBitmap(factory.Get(), bitmap.Get(), header.biHeight > 0);
}

CanvasImage chooseCanvasImage(HWND owner, bool& cancelled) {
    cancelled = false;
    Apartment apartment;
    ComPtr<IFileOpenDialog> dialog;
    ComPtr<IShellItem> item;
    const COMDLG_FILTERSPEC filter{L"PNG, JPEG, WebP, BMP", L"*.png;*.jpg;*.jpeg;*.webp;*.bmp"};
    const DWORD flags = FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST |
                        FOS_NOCHANGEDIR | FOS_DONTADDTORECENT;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) ||
        FAILED(dialog->SetOptions(flags)) || FAILED(dialog->SetFileTypes(1, &filter))) return {};
    const HRESULT shown = dialog->Show(owner);
    cancelled = shown == HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (FAILED(shown) || FAILED(dialog->GetResult(&item))) return {};
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> release(path, CoTaskMemFree);
    return loadCanvasImage(path);
}

namespace {
struct Clipboard {
    std::unique_lock<std::recursive_mutex> guard{foundation::process_clipboard_mutex(), std::try_to_lock};
    bool open;
    explicit Clipboard(HWND owner) : open(guard && OpenClipboard(owner)) {
        if (!open && guard) guard.unlock();
    }
    ~Clipboard() { if (open) CloseClipboard(); }
};

// Release the system clipboard before decoding any potentially large image.
std::vector<uint8_t> clipboardBytes(HWND owner, UINT format) {
    Clipboard clipboard(owner);
    if (!clipboard.open) return {};
    HGLOBAL data = GetClipboardData(format);
    if (!data) return {};
    const size_t length = GlobalSize(data);
    if (!length || length > maxBytes) return {};
    const auto* ptr = static_cast<const uint8_t*>(GlobalLock(data));
    if (!ptr) return {};
    std::unique_ptr<void, decltype(&GlobalUnlock)> unlock(data, GlobalUnlock);
    return {ptr, ptr + length};
}

std::wstring droppedPath(HWND owner) {
    Clipboard clipboard(owner);
    if (!clipboard.open) return {};
    auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    if (!drop) return {};
    const UINT length = DragQueryFileW(drop, 0, nullptr, 0);
    if (!length || length > 32767) return {};
    std::wstring path(size_t(length) + 1, L'\0');
    if (DragQueryFileW(drop, 0, path.data(), length + 1) != length) return {};
    path.resize(length);
    return path;
}
}

CanvasImage pasteCanvasImage(HWND owner) {
    const UINT png = RegisterClipboardFormatW(L"PNG");
    for (UINT format : {png, UINT(CF_DIBV5), UINT(CF_DIB)}) {
        if (!format || !IsClipboardFormatAvailable(format)) continue;
        const auto bytes = clipboardBytes(owner, format);
        auto image = format == png ? decodeCanvasPng(bytes) : decodeCanvasDib(bytes);
        if (image) return image;
    }
    return loadCanvasImage(droppedPath(owner));
}

namespace {
// Composite before interpolation so transparent pixels cannot bleed hidden RGB into the image.
uint32_t opaque(uint32_t pixel) {
    const unsigned a = pixel >> 24;
    if (a == 255) return pixel;
    constexpr uint32_t matte = 0xff0c0c0f;
    uint32_t result = 0xff000000;
    for (int shift : {0, 8, 16}) {
        const unsigned value = ((pixel >> shift) & 255) * a + ((matte >> shift) & 255) * (255 - a);
        result |= ((value + 127) / 255) << shift;
    }
    return result;
}

uint32_t interpolate(uint32_t left, uint32_t right, unsigned weight) {
    constexpr unsigned rb = 0xff00ff, g = 0xff00;
    const auto mix = [&](unsigned mask) {
        return (((left & mask) * (256 - weight) + (right & mask) * weight) >> 8) & mask;
    };
    return 0xff000000 | mix(rb) | mix(g);
}

struct Sample {
    int first, next;
    unsigned weight;
};

Bitmap cover(const CustomCanvasImage& image, int w, int h) {
    const double step = std::min(double(image.width) / w, double(image.height) / h);
    auto sample = [step](int pos, int output, int input) {
        const double src = std::clamp((pos + .5 - output * .5) * step + (input - 1) * .5,
                                      0., double(input - 1));
        const int index = int(src);
        return Sample{index, std::min(index + 1, input - 1), unsigned((src - index) * 256 + .5)};
    };
    std::vector<Sample> columns;
    columns.reserve(w);
    for (int x = 0; x < w; ++x) columns.push_back(sample(x, w, image.width));
    Bitmap pixels(size_t(w) * h);
    for (int y = 0; y < h; ++y) {
        const auto row = sample(y, h, image.height);
        const auto* top = image.pixels.data() + size_t(row.first) * image.width;
        const auto* bottom = image.pixels.data() + size_t(row.next) * image.width;
        auto* dest = pixels.data() + size_t(y) * w;
        for (const auto& col : columns) {
            const auto horizontal = [&](const uint32_t* line) {
                return interpolate(opaque(line[col.first]), opaque(line[col.next]), col.weight);
            };
            *dest++ = interpolate(horizontal(top), horizontal(bottom), row.weight);
        }
    }
    return pixels;
}

struct Sum {
    int r = 0, g = 0, b = 0;
    void slide(uint32_t add, uint32_t remove) {
        r += int((add >> 16) & 255) - int((remove >> 16) & 255);
        g += int((add >> 8) & 255) - int((remove >> 8) & 255);
        b += int(add & 255) - int(remove & 255);
    }
    uint32_t average(int count) const {
        auto channel = [count](int c) { return uint32_t((c + count / 2) / count); };
        return 0xff000000 | (channel(r) << 16) | (channel(g) << 8) | channel(b);
    }
};

// Clamp samples to the edges. Sliding columns in row order keeps both passes linear and contiguous.
void blurBackground(Bitmap& pixels, int w, int h, int radius) {
    const int count = 2 * radius + 1;
    Bitmap scratch(pixels.size());
    std::vector<Sum> columns(w);
    for (int pass = 0; pass < 3; ++pass) {
        for (int y = 0; y < h; ++y) {
            const auto* row = pixels.data() + size_t(y) * w;
            auto* dst = scratch.data() + size_t(y) * w;
            Sum sum;
            for (int i = -radius; i <= radius; ++i) sum.slide(row[std::clamp(i, 0, w - 1)], 0);
            for (int x = 0; x < w; ++x) {
                dst[x] = sum.average(count);
                sum.slide(row[std::min(w - 1, x + radius + 1)], row[std::max(0, x - radius)]);
            }
        }
        std::fill(columns.begin(), columns.end(), Sum{});
        for (int i = -radius; i <= radius; ++i) {
            const auto* row = scratch.data() + size_t(std::clamp(i, 0, h - 1)) * w;
            for (int x = 0; x < w; ++x) columns[x].slide(row[x], 0);
        }
        for (int y = 0; y < h; ++y) {
            const auto* add = scratch.data() + size_t(std::min(h - 1, y + radius + 1)) * w;
            const auto* remove = scratch.data() + size_t(std::max(0, y - radius)) * w;
            auto* dst = pixels.data() + size_t(y) * w;
            for (int x = 0; x < w; ++x) {
                dst[x] = columns[x].average(count);
                columns[x].slide(add[x], remove[x]);
            }
        }
    }
}

struct CacheKey {
    uint64_t id;
    int w, h, radius;
    bool operator==(const CacheKey&) const = default;
};

struct Cache {
    std::mutex mutex;
    std::list<std::pair<CacheKey, std::shared_ptr<const Bitmap>>> entries;
    size_t pixels = 0;

    std::shared_ptr<const Bitmap> lookup(CacheKey key, std::shared_ptr<const Bitmap> result = {}) {
        std::lock_guard lock(mutex);
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            if (it->first == key) {
                entries.splice(entries.begin(), entries, it);
                return entries.front().second;
            }
        }
        if (result) {
            entries.emplace_front(key, result);
            pixels += result->size();
            constexpr size_t budget = 128 * 1024 * 1024 / sizeof(uint32_t);
            while (entries.size() > 1 && (entries.size() > 4 || pixels > budget)) {
                pixels -= entries.back().second->size();
                entries.pop_back();
            }
        }
        return result;
    }
};
}

std::shared_ptr<const std::vector<uint32_t>> canvasBackground(
    const CanvasImage& image, int w, int h, float blur) {
    if (!image || image->width <= 0 || image->height <= 0 ||
        image->pixels.size() != size_t(image->width) * image->height ||
        w <= 0 || h <= 0 || w > 16382 || h > 16382) return {};
    // Quantize by the actual sampling radius so nearby slider positions can reuse a result.
    const int radius = blur > .005f ?
        std::max(1, int(std::lround(std::min(w, h) * .045 * std::min(1.f, blur)))) : 0;
    const CacheKey key{image->id, w, h, radius};
    static Cache cache;
    if (image->id) {
        if (auto hit = cache.lookup(key)) return hit;
    }
    // A slider sweep changes the radius, but the cover crop stays the same.
    const CacheKey base{image->id, w, h, 0};
    auto crop = image->id && radius ? cache.lookup(base) : nullptr;
    if (!crop) {
        crop = std::make_shared<Bitmap>(cover(*image, w, h));
        if (image->id) crop = cache.lookup(base, crop);
    }
    if (!radius) return crop;
    auto result = std::make_shared<Bitmap>(*crop);
    blurBackground(*result, w, h, radius);
    // Render outside the lock, then recheck in case the other worker finished first.
    return image->id ? cache.lookup(key, result) : result;
}
}
