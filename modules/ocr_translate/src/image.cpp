// Purpose: WIC image I/O and installed Windows OCR languages
// Entry: loadImage, saveImage, nativeOcr
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: request-scoped values and RAII resources
// License: GPL-3.0
#include "table.h"
#include <array>
#include <cmath>
#include <windows.h>
#include <wincodec.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Security.Cryptography.h>
#include <winrt/Windows.Storage.Streams.h>

namespace coop::ocr_translate {
using namespace winrt;
using namespace Windows::Graphics::Imaging;
using namespace Windows::Media::Ocr;

static com_ptr<IWICImagingFactory> factory() {
    return create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
}

Image loadImage(const fs::path &path) {
    auto wic = factory();
    winrt::handle input;
    com_ptr<IWICBitmapDecoder> decoder;
    auto hr = wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                             WICDecodeMetadataCacheOnDemand, decoder.put());
    if (hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION)) {
        // The screenshot producer holds its CREATE_NEW handle until the view
        // releases its lease. WIC's filename helper does not share delete/write.
        input.attach(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE |
                                 FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
        if (!input) throw_last_error();
        hr = wic->CreateDecoderFromFileHandle(reinterpret_cast<ULONG_PTR>(input.get()), nullptr,
                                               WICDecodeMetadataCacheOnDemand, decoder.put());
    }
    check_hresult(hr);
    com_ptr<IWICBitmapFrameDecode> frame;
    check_hresult(decoder->GetFrame(0, frame.put()));
    UINT w = 0, h = 0;
    check_hresult(frame->GetSize(&w, &h));
    if (!w || !h || w > 32768 || h > 32768 || w * h > 32000000)
        throw std::runtime_error("image_size");
    com_ptr<IWICFormatConverter> converter;
    check_hresult(wic->CreateFormatConverter(converter.put()));
    check_hresult(converter->Initialize(frame.get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                        nullptr, 0, WICBitmapPaletteTypeCustom));
    Image image{static_cast<int>(w), static_cast<int>(h), std::vector<uint8_t>(4 * w * h)};
    check_hresult(converter->CopyPixels(nullptr, w * 4, 4 * w * h, image.bgra.data()));
    return image;
}

static void writePng(IStream *stream, const Image &image) {
    auto wic = factory();
    com_ptr<IWICBitmapEncoder> encoder;
    check_hresult(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    check_hresult(encoder->Initialize(stream, WICBitmapEncoderNoCache));
    com_ptr<IWICBitmapFrameEncode> frame;
    check_hresult(encoder->CreateNewFrame(frame.put(), nullptr));
    check_hresult(frame->Initialize(nullptr));
    check_hresult(frame->SetSize(image.width, image.height));
    auto format = GUID_WICPixelFormat32bppBGRA;
    check_hresult(frame->SetPixelFormat(&format));
    if (format != GUID_WICPixelFormat32bppBGRA)
        throw std::runtime_error("png_format");
    check_hresult(frame->WritePixels(image.height, 4 * image.width, static_cast<UINT>(image.bgra.size()),
                                     const_cast<BYTE *>(image.bgra.data())));
    check_hresult(frame->Commit());
    check_hresult(encoder->Commit());
}

void saveImage(const fs::path &path, const Image &image) {
    com_ptr<IWICStream> stream;
    check_hresult(factory()->CreateStream(stream.put()));
    check_hresult(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
    writePng(stream.get(), image);
}

std::vector<uint8_t> encodePng(const Image &image) {
    com_ptr<IStream> stream;
    check_hresult(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    writePng(stream.get(), image);
    STATSTG info{};
    check_hresult(stream->Stat(&info, STATFLAG_NONAME));
    check_hresult(stream->Seek({}, STREAM_SEEK_SET, nullptr));
    std::vector<uint8_t> bytes(info.cbSize.LowPart);
    ULONG n{};
    check_hresult(stream->Read(bytes.data(), info.cbSize.LowPart, &n));
    if (!n || n != bytes.size())
        throw std::runtime_error("png_stream");
    return bytes;
}

bool nonBlackFrame(const Image &image) {
    if (image.width <= 0 || image.height <= 0)
        return false;
    unsigned sample = 0;
    for (int y = 1; y < 16; y += 2)
        for (int x = 1; x < 16; x += 2) {
            auto p = image.pixel(image.width * x / 16, image.height * y / 16);
            sample |= p[0] | p[1] | p[2];
        }
    return sample != 0;
}

Image captureRegion(Rect r) {
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN), top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (r.width <= 0 || r.height <= 0 || r.width > 32768 || r.height > 32768 ||
        r.width * r.height > 32000000 || r.x < left || r.y < top ||
        int64_t(r.x) + r.width > left + GetSystemMetrics(SM_CXVIRTUALSCREEN) ||
        int64_t(r.y) + r.height > top + GetSystemMetrics(SM_CYVIRTUALSCREEN))
        throw std::invalid_argument("region_bounds");
    Image image{r.width, r.height, std::vector<uint8_t>(4 * r.width * r.height)};
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), r.width, -r.height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    HDC screen = GetDC(nullptr);
    HDC dc = screen ? CreateCompatibleDC(screen) : nullptr;
    void *pixels{};
    HBITMAP dib = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0) : nullptr;
    auto old = dib ? SelectObject(dc, dib) : nullptr;
    bool valid = false;
    if (old && old != HGDI_ERROR) {
        for (DWORD op : {DWORD(SRCCOPY | CAPTUREBLT), DWORD(SRCCOPY)}) {
            if (!BitBlt(dc, 0, 0, r.width, r.height, screen, r.x, r.y, op) || !GdiFlush())
                continue;
            std::memcpy(image.bgra.data(), pixels, image.bgra.size());
            if ((valid = nonBlackFrame(image)))
                break;
        }
        SelectObject(dc, old);
    }
    if (dib) DeleteObject(dib);
    if (dc) DeleteDC(dc);
    if (screen) ReleaseDC(nullptr, screen);
    if (!valid)
        throw std::runtime_error("capture_black_or_unavailable");
    for (size_t i = 3; i < image.bgra.size(); i += 4)
        image.bgra[i] = 255;
    return image;
}

static Image paddedTile(const Image &image, Rect r, int border) {
    std::array<std::array<uint8_t, 64>, 3> samples{};
    for (int i = 0; i < 16; ++i) {
        const int x = r.x + i * (r.width - 1) / 15;
        const int y = r.y + i * (r.height - 1) / 15;
        const uint8_t *sides[] = {image.pixel(x, r.y), image.pixel(x, r.y + r.height - 1),
                                  image.pixel(r.x, y), image.pixel(r.x + r.width - 1, y)};
        for (int c = 0; c < 3; ++c)
            for (int side = 0; side < 4; ++side)
                samples[c][4 * i + side] = sides[side][c];
    }
    std::array<uint8_t, 4> paper{0, 0, 0, 255};
    for (int c = 0; c < 3; ++c) {
        auto &values = samples[c];
        std::nth_element(values.begin(), values.begin() + 32, values.end());
        paper[c] = values[32];
    }
    Image tile{r.width + 2 * border, r.height + 2 * border, {}};
    tile.bgra.resize(size_t(tile.width) * tile.height * 4);
    for (int y = 0; y < tile.height; ++y) {
        const bool content = y >= border && y < border + r.height;
        if (content)
            std::copy_n(image.pixel(r.x, r.y + y - border), 4 * r.width, tile.pixel(border, y));
        const int edge = content ? border : tile.width;
        for (int x = 0; x < edge; ++x) {
            std::copy_n(paper.data(), 4, tile.pixel(x, y));
            if (content) std::copy_n(paper.data(), 4, tile.pixel(tile.width - 1 - x, y));
        }
    }
    return tile;
}

Page nativeOcr(const Image &image, const Options &opts) {
    OcrEngine engine{nullptr};
    if (opts.language == "auto") {
        engine = OcrEngine::TryCreateFromUserProfileLanguages();
        if (!engine && OcrEngine::AvailableRecognizerLanguages().Size())
            engine = OcrEngine::TryCreateFromLanguage(OcrEngine::AvailableRecognizerLanguages().GetAt(0));
    } else {
        auto language = to_hstring(opts.language);
        if (!Windows::Globalization::Language::IsWellFormed(language))
            throw MissingLanguage{};
        engine = OcrEngine::TryCreateFromLanguage(Windows::Globalization::Language(language));
    }
    if (!engine)
        throw MissingLanguage{};
    Page page{{}, "windows", {}};
    const int maximum = static_cast<int>(OcrEngine::MaxImageDimension());
    const int border = std::min(maximum / 8, std::clamp(std::min(image.width, image.height) / 32, 8, 32));
    const int limit = maximum - border * 2;
    if (limit < 1)
        throw std::runtime_error("windows_dimension");
    for (int y = 0; y < image.height; y += limit)
        for (int x = 0; x < image.width; x += limit) {
            check(opts.stop);
            int width = std::min(limit, image.width - x), height = std::min(limit, image.height - y);
            auto tile = paddedTile(image, {x, y, width, height}, border);
            auto buffer = Windows::Security::Cryptography::CryptographicBuffer::CreateFromByteArray(tile.bgra);
            auto bitmap = SoftwareBitmap::CreateCopyFromBuffer(buffer, BitmapPixelFormat::Bgra8,
                                                               tile.width, tile.height, BitmapAlphaMode::Ignore);
            auto result = engine.RecognizeAsync(bitmap).get();
            check(opts.stop);
            for (auto line : result.Lines()) {
                const auto original = to_string(line.Text());
                size_t cursor = 0;
                const size_t first = page.blocks.size();
                for (auto word : line.Words()) {
                    const auto text = to_string(word.Text());
                    const auto pos = original.find(text, cursor);
                    // Retain native separators, including no space in CJK.
                    const auto separator = pos == std::string::npos ? " " : original.substr(cursor, pos - cursor);
                    cursor = pos == std::string::npos ? pos : pos + text.size();
                    auto b = word.BoundingRect();
                    b.X -= static_cast<float>(border);
                    b.Y -= static_cast<float>(border);
                    if (b.X + b.Width <= 0 || b.Y + b.Height <= 0 ||
                        b.X >= static_cast<float>(width) || b.Y >= static_cast<float>(height)) continue;
                    int l = std::clamp(static_cast<int>(b.X), 0, width - 1),
                        t = std::clamp(static_cast<int>(b.Y), 0, height - 1);
                    int r = std::clamp(static_cast<int>(std::ceil(b.X + b.Width)), l + 1, width);
                    int bottom = std::clamp(static_cast<int>(std::ceil(b.Y + b.Height)), t + 1, height);
                    int pad = std::max(2, (bottom - t) / 7);
                    l = std::max(0, l - pad);
                    t = std::max(0, t - pad);
                    r = std::min(width, r + pad);
                    bottom = std::min(height, bottom + pad);
                    // Keep phrase context for translation while retaining large column gaps.
                    if (page.blocks.size() > first) {
                        auto &previous = page.blocks.back();
                        auto &a = previous.box;
                        int gap = std::max(x + l - a.x - a.width, a.x - x - r);
                        const int overlap = std::min(a.y + a.height, y + bottom) - std::max(a.y, y + t);
                        const int h = std::min(a.height, bottom - t);
                        if (overlap * 2 >= h && gap < h * 3 / 4) {
                            int right = std::max(a.x + a.width, x + r),
                                base = std::max(a.y + a.height, y + bottom);
                            a.x = std::min(a.x, x + l);
                            a.y = std::min(a.y, y + t);
                            a.width = right - a.x;
                            a.height = base - a.y;
                            previous.text += separator + text;
                            continue;
                        }
                    }
                    page.blocks.push_back({text, {x + l, y + t, r - l, bottom - t}});
                }
                if (page.blocks.size() == first + 1)
                    page.blocks.back().text = original;
                if (page.blocks.size() > 4096)
                    throw std::runtime_error("too_many_regions");
            }
        }
    using Direction = Windows::Globalization::LanguageLayoutDirection;
    const auto direction = engine.RecognizerLanguage().LayoutDirection();
    // Preserve vertical reading order. Horizontal engines can return columns
    // or individual tiles, so order across the whole page.
    if (direction == Direction::Ltr || direction == Direction::Rtl)
        orderBlocks(page.blocks, direction == Direction::Rtl);
    return page;
}
} // namespace coop::ocr_translate
