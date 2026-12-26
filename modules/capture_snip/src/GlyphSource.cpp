// Purpose: Asynchronous local recognition of the selected text line
// Entry: readOriginal
// Layer: L4 capture_snip
// Thread: UI and Windows OCR callback
// Ownership: session-local resources
// License: GPL-3.0
#include "GlyphSource.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>
#include <atomic>
#include <mutex>
#include <cstring>
#include <cwchar>
namespace coop::capture_snip {
using namespace winrt::Windows;
struct GlyphSource {
    std::mutex mutex;
    std::wstring text;
    std::atomic<HWND> target{nullptr};
    Foundation::IAsyncOperation<Media::Ocr::OcrResult> pending{nullptr};
    ~GlyphSource() noexcept {
        target.store(nullptr, std::memory_order_release);
        try {
            if (pending)
                pending.Cancel();
        } catch (...) {
        }
    }
};
std::wstring glyphText(const std::shared_ptr<GlyphSource> &source) {
    if (!source)
        return {};
    std::lock_guard lock(source->mutex);
    return source->text;
}
std::shared_ptr<GlyphSource> readOriginal(HWND window, const Image &image, RECT region) noexcept {
    try {
        using namespace Graphics::Imaging;
        using namespace Media::Ocr;
        const auto maxSize = static_cast<int>(OcrEngine::MaxImageDimension());
        if (width(region) < 6 || height(region) < 6 || width(region) > maxSize || height(region) > maxSize)
            return {};
        auto engine = OcrEngine::TryCreateFromUserProfileLanguages();
        if (!engine)
            return {};
        auto crop = image.crop(region);
        const auto size = static_cast<uint32_t>(crop.data.size() * sizeof(Pixel));
        Storage::Streams::Buffer buffer(size);
        buffer.Length(size);
        std::memcpy(buffer.data(), crop.data.data(), size);
        auto bitmap = SoftwareBitmap::CreateCopyFromBuffer(buffer, BitmapPixelFormat::Bgra8, crop.w, crop.h,
                                                           BitmapAlphaMode::Ignore);
        auto source = std::make_shared<GlyphSource>();
        source->target.store(window, std::memory_order_release);
        source->pending = engine.RecognizeAsync(bitmap);
        source->pending.Completed([weak = std::weak_ptr(source), bitmap,
                                   engine](const auto &operation, Foundation::AsyncStatus status) noexcept {
            try {
                auto live = weak.lock();
                if (!live || status != Foundation::AsyncStatus::Completed)
                    return;
                auto lines = operation.GetResults().Lines();
                if (lines.Size() != 1)
                    return;
                // Some language packs separate Latin letters with artificial spaces.
                // Keep a word break only where the image has a visible gap.
                std::wstring text;
                float previousRight{};
                for (auto word : lines.GetAt(0).Words()) {
                    const auto rect = word.BoundingRect();
                    if (!text.empty() && rect.X - previousRight > 0.25f * rect.Height)
                        text.push_back(L' ');
                    text.append(word.Text().c_str());
                    previousRight = rect.X + rect.Width;
                }
                if (text.empty() || text.size() > 256)
                    return;
                HWND dest{};
                {
                    std::lock_guard lock(live->mutex);
                    live->text.assign(text.data(), text.size());
                    dest = live->target.exchange(nullptr, std::memory_order_acq_rel);
                }
                DWORD pid{};
                wchar_t cls[32]{};
                if (dest && live.use_count() > 1 && IsWindow(dest) &&
                    GetWindowThreadProcessId(dest, &pid) && pid == GetCurrentProcessId() &&
                    GetClassNameW(dest, cls, int(std::size(cls))) && !std::wcscmp(cls, L"CoopTools.CaptureSnip"))
                    PostMessageW(dest, glyphReady, 0, 0);
            } catch (...) {
            }
        });
        return source;
    } catch (...) {
        // Style extraction still measures foreground pixels when no OCR language is installed.
        return {};
    }
}
} // namespace coop::capture_snip
