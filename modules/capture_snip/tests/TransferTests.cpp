// Purpose: Verify screenshot file ownership using only synthetic PNGs.
// Entry: main
// Layer: L4 capture_snip tests
// Thread: MTA test thread and transfer waiters
// Ownership: Test-created images inside a portable sandbox
// License: GPL-3.0
#include "../src/Overlay.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <fstream>
#include <wincodec.h>
#include <wrl/client.h>

namespace {
namespace fs = std::filesystem;
using namespace coop;
using namespace coop::capture_snip;
using Microsoft::WRL::ComPtr;
#define CHECK(expr) do { if (!(expr)) { std::printf("line %d: %s\n", __LINE__, #expr); return 1; } } while (false)
fs::path pathOf(const TransferPng &png) {
    auto s = png.payload();
    return fs::path(std::u8string(reinterpret_cast<const char8_t *>(s.data()), s.size()));
}
bool drained(const TransferPng &png) {
    const auto end = GetTickCount64() + 2000;
    while (!png.released() && GetTickCount64() < end) Sleep(1);
    return png.released() && !fs::exists(pathOf(png));
}
HANDLE reader(const fs::path &path) {
    return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, 0, nullptr);
}
// A shared reader lock models an active OCR consumer; closing the handle also
// releases its byte-range lock. Always close on early test returns.
struct ReaderHandle {
    HANDLE handle{INVALID_HANDLE_VALUE};
    ReaderHandle() = default;
    ReaderHandle(const ReaderHandle &) = delete;
    ReaderHandle &operator=(const ReaderHandle &) = delete;
    ~ReaderHandle() { close(); }
    void close() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(handle, INVALID_HANDLE_VALUE));
    }
};
bool sameFile(const BY_HANDLE_FILE_INFORMATION &a, const BY_HANDLE_FILE_INFORMATION &b) {
    return a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
           a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow;
}
bool identifyPng(const fs::path &path, BY_HANDLE_FILE_INFORMATION &id) {
    ReaderHandle file;
    file.handle = reader(path);
    BYTE bytes[8]{};
    DWORD count{};
    return file.handle != INVALID_HANDLE_VALUE && GetFileInformationByHandle(file.handle, &id) &&
           ReadFile(file.handle, bytes, sizeof(bytes), &count, nullptr) && count == sizeof(bytes) &&
           std::memcmp(bytes, "\x89PNG\r\n\x1a\n", sizeof(bytes)) == 0;
}
struct Receiver final : IToolModule {
    fs::path delivered;
    BY_HANDLE_FILE_INFORMATION identity{};
    bool accept{};
    Status OnSummon(const Summon &message) noexcept override {
        try {
            const auto &s = message.payload;
            delivered = fs::path(std::u8string(reinterpret_cast<const char8_t *>(s.data()), s.size()));
            if (accept && delivered.is_absolute() && identifyPng(delivered, identity)) return Status::Ok;
        } catch (...) {}
        return Status::Failed;
    }
    void OnDismiss() noexcept override {}
    void OnTrimMemory(TrimLevel) noexcept override {}
    void OnPowerStateChange(PowerState) noexcept override {}
};
int handoff(const Image &sample) {
    CommandBus bus;
    auto receiver = std::make_unique<Receiver>();
    auto *sink = receiver.get();
    CHECK(bus.Register(ToolId::Ocr, std::move(receiver)) == Status::Ok);
    fs::path last;
    {
        Overlay overlay;
        overlay.sandboxed = true;
        overlay.bus = &bus;
        overlay.preview = sample;
        overlay.transfer(Tool::Ocr);
        CHECK(!sink->delivered.empty() && !fs::exists(sink->delivered) && overlay.ocrFiles.empty());
        sink->accept = true;
        std::vector<fs::path> seen;
        BY_HANDLE_FILE_INFORMATION previousId{};
        for (int i = 0; i < 12; ++i) {
            // Alternate the two legal schedules: prior receiver still reading
            // at handoff, or free to retire before close() reaps its entry.
            ReaderHandle previous;
            if (i % 2) {
                previous.handle = reader(last);
                OVERLAPPED range{};
                CHECK(previous.handle != INVALID_HANDLE_VALUE &&
                      LockFileEx(previous.handle, LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &range));
            }
            overlay.preview = sample;
            overlay.transfer(Tool::Ocr);
            CHECK(sink->delivered.is_absolute() &&
                  std::find(seen.begin(), seen.end(), sink->delivered) == seen.end());
            BY_HANDLE_FILE_INFORMATION observed{};
            CHECK(identifyPng(sink->delivered, observed) && sameFile(sink->identity, observed));
            if (i) CHECK(!sameFile(previousId, observed));
            if (previous.handle != INVALID_HANDLE_VALUE) {
                BY_HANDLE_FILE_INFORMATION stillHeld{};
                CHECK(GetFileInformationByHandle(previous.handle, &stillHeld) && sameFile(previousId, stillHeld));
                CHECK(overlay.ocrFiles.size() == 2 && pathOf(*overlay.ocrFiles.front()) == last &&
                      !overlay.ocrFiles.front()->released());
                previous.close();
            }
            // Do not hold a pointer across reap: only the UI thread erases
            // entries. The worker may already have completed before close().
            for (const auto &file : overlay.ocrFiles) {
                if (i && pathOf(*file) == last) CHECK(drained(*file));
                else CHECK(pathOf(*file) == sink->delivered);
            }
            if (i) CHECK(!fs::exists(last));
            overlay.reapOcrFiles();
            CHECK(overlay.ocrFiles.size() == 1);
            const auto &current = *overlay.ocrFiles.front();
            CHECK(!current.released() && pathOf(current) == sink->delivered);
            previousId = observed;
            seen.push_back(sink->delivered);
            last = sink->delivered;
        }
    }
    CHECK(!fs::exists(last));
    return 0;
}
int run() {
    CHECK(fs::is_regular_file("portable.flag"));
    Image sample(17, 11);
    std::fill(sample.data.begin(), sample.data.end(), 0xff3180ef);
    CHECK(!handoff(sample));
    fs::path path;
    {
        TransferPng pin(sample, true);
        path = pathOf(pin);
        ComPtr<IWICImagingFactory> wic;
        CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                         IID_PPV_ARGS(&wic))));
        ComPtr<IWICBitmapDecoder> decoder;
        CHECK(SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                       WICDecodeMetadataCacheOnDemand, &decoder)));
    }
    CHECK(!fs::exists(path));
    {
        TransferPng pin(sample, true);
        path = pathOf(pin);
        fs::rename(path, path.wstring() + L".moved");
        std::ofstream(path) << "user-owned";
    }
    CHECK(fs::file_size(path) == 10);
    {
        TransferPng orphan(sample, true, true, 40);
        CHECK(drained(orphan));
    }
    {
        TransferPng active(sample, true, true, 150);
        path = pathOf(active);
        HANDLE view = reader(path);
        CHECK(view != INVALID_HANDLE_VALUE);
        OVERLAPPED range{};
        CHECK(LockFileEx(view, LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &range));
        CHECK(CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, 0, nullptr) == INVALID_HANDLE_VALUE);
        CHECK(!MoveFileW(path.c_str(), (path.wstring() + L".moved").c_str()));
        CHECK(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, 0, nullptr) == INVALID_HANDLE_VALUE);
        Sleep(250);
        CHECK(!active.released());
        active.supersede();
        for (int i = 0; i < 3; ++i) {
            HANDLE preview = reader(path);
            BYTE bytes[8]{};
            DWORD n{};
            CHECK(preview != INVALID_HANDLE_VALUE && ReadFile(preview, bytes, 8, &n, nullptr));
            CHECK(n == 8 && !std::memcmp(bytes, "\x89PNG\r\n\x1a\n", 8));
            CloseHandle(preview);
        }
        CloseHandle(view);
        CHECK(drained(active));
    }
    for (int i = 0; i < 16; ++i) {
        TransferPng next(sample, true, true);
        next.supersede();
        CHECK(drained(next));
    }
    HANDLE view{};
    {
        TransferPng unload(sample, true, true);
        path = pathOf(unload);
        view = reader(path);
        OVERLAPPED range{};
        CHECK(LockFileEx(view, LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &range));
        unload.supersede();
        Sleep(40);
    }
    CloseHandle(view);
    CHECK(!fs::exists(path));
    return 0;
}
}
int main() {
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    const int code = run();
    CoUninitialize();
    return code;
}
