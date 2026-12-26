// Purpose: Verify screenshot file ownership using only synthetic PNGs.
// Entry: main
// Layer: L4 capture_snip tests
// Thread: MTA test thread and transfer waiters
// Ownership: Test-created images inside a portable sandbox
// License: GPL-3.0
#include "../src/Overlay.h"
#include <cstdio>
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
struct Receiver final : IToolModule {
    fs::path delivered;
    bool accept{};
    Status OnSummon(const Summon &message) noexcept override {
        try {
            const auto &s = message.payload;
            delivered = fs::path(std::u8string(reinterpret_cast<const char8_t *>(s.data()), s.size()));
            if (accept && delivered.is_absolute() && fs::is_regular_file(delivered)) return Status::Ok;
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
        for (int i = 0; i < 12; ++i) {
            overlay.preview = sample;
            overlay.transfer(Tool::Ocr);
            CHECK(sink->delivered != last && fs::exists(sink->delivered));
            CHECK(overlay.ocrFiles.size() == (i == 0 ? 1u : 2u));
            if (i) CHECK(drained(*overlay.ocrFiles.front()));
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
