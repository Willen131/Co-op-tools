// Purpose: Portable regression tests with private image and hidden overlay
// Entry: main
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#include "../register.h"
#include "../src/Overlay.h"
#include "../src/BeautyStore.h"
#include "../src/Backend.h"
#include "../src/SnapWindows.h"
#include "../src/Export.h"
#include "HudCases.h"
#include "DesktopStress.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <wincodec.h>
using namespace coop;
using namespace coop::capture_snip;
namespace {
#define REQUIRE(expr)                                                                                             \
    do {                                                                                                          \
        if (!(expr)) {                                                                                            \
            std::fprintf(stderr, "failure at %d: %s\n", __LINE__, #expr);                                         \
            return 1;                                                                                             \
        }                                                                                                         \
    } while (false)
Image grid(int w, int h) {
    Image image(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            image.row(y)[x] = rgb(f((x * 7) % 256), f((y * 9) % 256), f((x ^ y) % 256));
    return image;
}
// Own the transferred handles just as a clipboard would, without calling User32.
struct MemoryClipboard {
    static constexpr UINT png = 0xc001;
    inline static UINT reject{};
    inline static bool busy{}, refuseClear{};
    inline static int clears{}, closes{};
    inline static HGLOBAL dib{}, encoded{}, v5{};
    inline static HBITMAP bitmap{};
    static UINT WINAPI format(LPCWSTR name) { return reject == 0 || wcscmp(name, L"PNG") ? 0 : png; }
    static BOOL WINAPI open(HWND) { return !busy; }
    static BOOL WINAPI empty() {
        ++clears;
        if (refuseClear) return FALSE;
        release();
        return TRUE;
    }
    static HANDLE WINAPI set(UINT id, HANDLE data) {
        if (id == reject || reject == UINT_MAX) return nullptr;
        if (id == CF_DIB) dib = data;
        else if (id == CF_DIBV5) v5 = data;
        else if (id == CF_BITMAP) bitmap = static_cast<HBITMAP>(data);
        else if (id == png) encoded = data;
        else return nullptr;
        return data;
    }
    static BOOL WINAPI close() { ++closes; return TRUE; }
    static void release() {
        if (dib) GlobalFree(dib);
        if (encoded) GlobalFree(encoded);
        if (v5) GlobalFree(v5);
        if (bitmap) DeleteObject(bitmap);
        bitmap = nullptr;
        v5 = dib = encoded = nullptr;
    }
    ~MemoryClipboard() { release(); }
};
int clipboard(HWND owner) {
    using Clip = MemoryClipboard;
    Clip storage;
    const ClipboardApi api{Clip::format, Clip::open, Clip::empty, Clip::set, Clip::close};
    const auto image = grid(3, 2);
    for (UINT reject : {UINT(1), Clip::png, 0u, UINT(CF_DIB), UINT(CF_BITMAP), UINT(CF_DIBV5), UINT_MAX}) {
        Clip::reject = reject;
        Clip::clears = Clip::closes = 0;
        ExportResult result{};
        bool failed = false;
        try {
            result = exportImage(owner, image, false, api);
        } catch (const std::runtime_error &) {
            failed = true;
        }
        REQUIRE(Clip::clears == 1 && Clip::closes == 1);
        REQUIRE(failed == (reject == UINT_MAX));
        if (failed) continue;
        const bool hasDib = reject != CF_DIB;
        const bool hasPng = reject != Clip::png && reject != 0;
        REQUIRE(bool(Clip::dib) == hasDib && bool(Clip::encoded) == hasPng);
        if (hasDib) {
            auto *header = static_cast<BITMAPINFOHEADER *>(GlobalLock(Clip::dib));
            REQUIRE(header && header->biWidth == 3 && header->biHeight == 2);
            const auto *data = reinterpret_cast<const Pixel *>(header + 1);
            REQUIRE(std::equal(data, data + 3, image.row(1)) && std::equal(data + 3, data + 6, image.row(0)));
            GlobalUnlock(Clip::dib);
        }
        REQUIRE(bool(Clip::v5) == (reject != CF_DIBV5));
        REQUIRE(bool(Clip::bitmap) == (reject != CF_BITMAP));
        if (Clip::v5) {
            auto *v = static_cast<BITMAPV5HEADER *>(GlobalLock(Clip::v5));
            REQUIRE(v && v->bV5Height == -2 && v->bV5Width == 3 && v->bV5AlphaMask == 0xff000000u);
            REQUIRE(!memcmp(v + 1, image.data.data(), 24));
            GlobalUnlock(Clip::v5);
        }
        if (Clip::bitmap) {
            BITMAP bm{};
            REQUIRE(GetObjectW(Clip::bitmap, sizeof(bm), &bm) && bm.bmWidth == 3 && bm.bmHeight == 2);
        }
        REQUIRE(result == (!hasPng ? ExportResult::DibOnly : ExportResult::Complete));
    }
    Clip::reject = 1;
    REQUIRE(exportImage(owner, image, false, api) == ExportResult::Complete);
    const auto previous = Clip::dib;
    for (bool busy : {true, false}) {
        Clip::busy = busy;
        Clip::refuseClear = !busy;
        Clip::clears = Clip::closes = 0;
        try {
            (void)exportImage(owner, image, false, api);
            return 1;
        } catch (const std::runtime_error &) {
            REQUIRE(Clip::dib == previous && GlobalSize(previous) >= sizeof(BITMAPINFOHEADER));
            REQUIRE(Clip::clears == int(!busy) && Clip::closes == int(!busy));
        }
    }
    std::puts("Isolated clipboard success, registration failure and partial/total publish failures passed");
    return 0;
}
int tools() {
    Image src = grid(160, 96);
    for (auto ext : {L"view.jpg", L"view.JPEG", L"view.bmp", L"view.png"}) {
        auto data = encodeFile(src, ext);
        ComPtr<IWICImagingFactory> factory;
        REQUIRE(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&factory))));
        ComPtr<IWICStream> stream;
        REQUIRE(SUCCEEDED(factory->CreateStream(&stream)));
        REQUIRE(SUCCEEDED(stream->InitializeFromMemory(data.data(), DWORD(data.size()))));
        ComPtr<IWICBitmapDecoder> decoder;
        REQUIRE(SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad,
                                                           &decoder)));
        GUID format{};
        REQUIRE(SUCCEEDED(decoder->GetContainerFormat(&format)));
        REQUIRE(format == (wcscmp(ext, L"view.bmp") == 0 ? GUID_ContainerFormatBmp :
                           wcscmp(ext, L"view.png") == 0 ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg));
        ComPtr<IWICBitmapFrameDecode> frame;
        UINT w{}, h{};
        REQUIRE(SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)));
        REQUIRE(w == 160 && h == 96);
    }
    Document doc;
    for (int i = 0; i < int(Tool::Eraser); ++i) {
        Tool tool = Tool(i);
        Mark m{tool, {{20, 20}, {54, 41}, {119, 70}}, L"Test"};
        REQUIRE(doc.apply(m));
        auto px = render(src, doc.current);
        REQUIRE(px.data != src.data);
        REQUIRE(doc.undo() && render(src, doc.current).data == src.data);
        REQUIRE(doc.redo() && render(src, doc.current).data == px.data);
        REQUIRE(doc.undo());
    }
    REQUIRE(doc.apply({Tool::Pen, {{10, 30}, {140, 30}}, L""}));
    REQUIRE(doc.future.empty());
    REQUIRE(doc.apply({Tool::Eraser, {{70, 28}, {70, 32}}, L""}));
    REQUIRE(doc.current.marks.size() == 2);
    REQUIRE(doc.undo() && doc.current.marks.size() == 1);
    REQUIRE(doc.redo() && doc.current.marks.size() == 2);
    REQUIRE(doc.apply({Tool::Rectangle, {{100, 40}, {130, 80}}, L""}));
    REQUIRE(doc.apply({Tool::Eraser, {{125, 65}}, L""}));
    REQUIRE(doc.current.marks.size() == 2);
    const auto cards = BeautyStore::builtins();
    REQUIRE(cards.size() == size_t(BeautyBackgroundType::COUNT));
    for (const auto &card : cards) {
        REQUIRE(doc.beauty(card.shell));
        REQUIRE(!doc.beauty(card.shell));
        Image preview = render(src, doc.current);
        REQUIRE(preview.w > src.w && preview.h > src.h);
        REQUIRE(doc.undo() && doc.redo());
        REQUIRE(render(src, doc.current).data == preview.data);
        auto bytes = encodePng(preview);
        ComPtr<IWICImagingFactory> fac;
        REQUIRE(SUCCEEDED(
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac))));
        ComPtr<IWICStream> stream;
        REQUIRE(SUCCEEDED(fac->CreateStream(&stream)));
        REQUIRE(SUCCEEDED(stream->InitializeFromMemory(bytes.data(), DWORD(bytes.size()))));
        ComPtr<IWICBitmapDecoder> dec;
        REQUIRE(
            SUCCEEDED(fac->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)));
        ComPtr<IWICBitmapFrameDecode> frame;
        REQUIRE(SUCCEEDED(dec->GetFrame(0, &frame)));
        ComPtr<IWICFormatConverter> converter;
        REQUIRE(SUCCEEDED(fac->CreateFormatConverter(&converter)));
        REQUIRE(SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                                nullptr, 0, WICBitmapPaletteTypeCustom)));
        Image copy(preview.w, preview.h);
        REQUIRE(SUCCEEDED(converter->CopyPixels(nullptr, copy.w * 4, UINT(copy.data.size() * 4),
                                                reinterpret_cast<BYTE *>(copy.data.data()))));
        REQUIRE(copy.data == preview.data);
    }
    for (int n = 0; n < 60; ++n)
        REQUIRE(doc.beauty(cards[size_t(n) % cards.size()].shell));
    REQUIRE(doc.past.size() == 50);
    std::puts("15 tools, erasure, undo/redo, ten shell PNG roundtrips passed");
    return 0;
}
int atomicSave() {
    namespace fs = std::filesystem;
    const auto root = fs::current_path() / (L"save-" + std::to_wstring(GetCurrentProcessId()) +
                                           L"-" + std::to_wstring(GetTickCount64()));
    REQUIRE(fs::create_directory(root));
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code ec;
            for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
                 it.increment(ec)) {
                SetFileAttributesW(it->path().c_str(), FILE_ATTRIBUTE_NORMAL);
            }
            SetFileAttributesW(dir.c_str(), FILE_ATTRIBUTE_NORMAL);
            fs::remove_all(dir, ec);
        }
    } cleanup{root};
    auto writeText = [](const fs::path &p, std::string_view text) {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(text.data(), std::streamsize(text.size()));
        return bool(out);
    };
    auto readBytes = [](const fs::path &p) {
        std::ifstream in(p, std::ios::binary | std::ios::ate);
        if (!in) return std::vector<BYTE>{};
        const auto sz = in.tellg();
        if (sz <= 0) return std::vector<BYTE>{};
        std::vector<BYTE> buf(static_cast<size_t>(sz));
        in.seekg(0);
        in.read(reinterpret_cast<char *>(buf.data()), std::streamsize(buf.size()));
        return in && in.gcount() == std::streamsize(buf.size()) ? buf : std::vector<BYTE>{};
    };
    auto bytesOf = [](std::string_view s) {
        std::vector<BYTE> out(s.size());
        for (size_t i = 0; i < s.size(); ++i) out[i] = static_cast<BYTE>(s[i]);
        return out;
    };
    auto hasTmp = [](const fs::path &dir) {
        for (const auto &entry : fs::directory_iterator(dir))
            if (!_wcsicmp(entry.path().extension().c_str(), L".tmp"))
                return true;
        return false;
    };
    const Image imgA = grid(64, 48);
    struct FormatCase { const wchar_t *name; GUID format; };
    const FormatCase cases[]{{L"shot.png", GUID_ContainerFormatPng},
                             {L"shot.jpg", GUID_ContainerFormatJpeg},
                             {L"shot.bmp", GUID_ContainerFormatBmp}};
    for (const auto &[name, expected] : cases) {
        const auto target = root / name;
        saveImageFile(imgA, target);
        REQUIRE(fs::is_regular_file(target));
        auto disk = readBytes(target);
        REQUIRE(!disk.empty() && disk == encodeFile(imgA, target));
        ComPtr<IWICImagingFactory> factory;
        REQUIRE(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&factory))));
        ComPtr<IWICStream> stream;
        REQUIRE(SUCCEEDED(factory->CreateStream(&stream)));
        REQUIRE(SUCCEEDED(stream->InitializeFromMemory(disk.data(), DWORD(disk.size()))));
        ComPtr<IWICBitmapDecoder> decoder;
        REQUIRE(SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad,
                                                           &decoder)));
        GUID actual{};
        REQUIRE(SUCCEEDED(decoder->GetContainerFormat(&actual)) && actual == expected);
        ComPtr<IWICBitmapFrameDecode> frame;
        UINT w{}, h{};
        REQUIRE(SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)));
        REQUIRE(w == 64 && h == 48 && !hasTmp(root));
    }
    Image imgB(96, 72);
    for (int y = 0; y < imgB.h; ++y)
        for (int x = 0; x < imgB.w; ++x)
            imgB.row(y)[x] = rgb(f((x * 13 + 31) % 256), f((y * 17 + 73) % 256), f(((x + y) * 5) % 256));
    const auto overwriteTarget = root / L"shot.png";
    const auto before = readBytes(overwriteTarget);
    const auto expectedAfter = encodeFile(imgB, overwriteTarget);
    REQUIRE(before != expectedAfter && before.size() != expectedAfter.size());
    saveImageFile(imgB, overwriteTarget);
    const auto after = readBytes(overwriteTarget);
    REQUIRE(after == expectedAfter && after != before && !hasTmp(root));
    bool emptyRejected = false;
    try { saveImageFile(imgA, {}); } catch (const std::invalid_argument &) { emptyRejected = true; }
    REQUIRE(emptyRejected && !hasTmp(root));
    const auto txtTarget = root / L"existing.txt";
    REQUIRE(writeText(txtTarget, "keep-txt-sentinel"));
    bool extRejected = false;
    try { saveImageFile(imgA, txtTarget); } catch (const std::invalid_argument &) { extRejected = true; }
    REQUIRE(extRejected && readBytes(txtTarget) == bytesOf("keep-txt-sentinel") && !hasTmp(root));
    const auto dirTarget = root / L"folder.png";
    REQUIRE(fs::create_directory(dirTarget) && writeText(dirTarget / L"keep.txt", "dir-marker"));
    bool dirRejected = false;
    try { saveImageFile(imgA, dirTarget); } catch (const std::runtime_error &) { dirRejected = true; }
    REQUIRE(dirRejected && fs::is_directory(dirTarget));
    REQUIRE(readBytes(dirTarget / L"keep.txt") == bytesOf("dir-marker") && !hasTmp(root));
    const auto roTarget = root / L"readonly.png";
    REQUIRE(writeText(roTarget, "readonly-sentinel"));
    REQUIRE(SetFileAttributesW(roTarget.c_str(), FILE_ATTRIBUTE_READONLY));
    bool roRejected = false;
    try { saveImageFile(imgA, roTarget); } catch (const std::runtime_error &) { roRejected = true; }
    REQUIRE(roRejected && readBytes(roTarget) == bytesOf("readonly-sentinel") && !hasTmp(root));
    REQUIRE(SetFileAttributesW(roTarget.c_str(), FILE_ATTRIBUTE_NORMAL));
    std::puts("Atomic saveImageFile create, overwrite, failure preservation and temp cleanup passed");
    return 0;
}
int beautyLibrary() {
    namespace fs = std::filesystem;
    const auto root = fs::current_path() / (L"styles-" + std::to_wstring(GetCurrentProcessId()) +
                                           L"-" + std::to_wstring(GetTickCount64()));
    REQUIRE(fs::create_directory(root));
    struct Cleanup {
        fs::path root;
        ~Cleanup() { std::error_code ec; fs::remove_all(root, ec); }
    } cleanup{root};
    BeautyStore store(root);
    const auto base = store.list();
    REQUIRE(base.size() == 10 && base.front().name == L"陶土暖纸");
    REQUIRE(base[1].name == L"极简纯白");
    REQUIRE(std::all_of(base[1].thumbnail.data.begin(), base[1].thumbnail.data.end(),
                        [](Pixel p) { return p == 0xffffffff; }));
    for (const auto &card : base)
        REQUIRE(!card.custom && card.thumbnail.w == 40 && card.thumbnail.h == 28);
    const auto folder = root / L"beauty_styles";
    const auto sample = store.importFile(folder / L"example.json");
    REQUIRE(sample.custom && sample.shell.palette && sample.shell.padding == 32);
    REQUIRE(store.remove(sample.id) && !store.remove(sample.id) && fs::exists(folder / L"example.json"));

    const auto input = root / L"自定义.JSON";
    std::ofstream(input, std::ios::binary)
        << R"({"name":"双彩","colors":["#FF8000","#0000ff"],"padding":20,"cornerRadius":8,)"
           R"("style":"window","macTheme":"dark","shadowOpacity":0.15})";
    const auto gradient = store.importFile(input);
    REQUIRE(gradient.name == L"双彩" && gradient.shell.palette && gradient.shell.palette->c2.r == 127);
    REQUIRE(gradient.shell.style == BeautyShellStyle::MacOsWindow && gradient.shell.macTheme == BeautyMacTheme::Dark);
    REQUIRE(gradient.shell.padding == 20 && gradient.shell.cornerRadius == 8 && gradient.shell.shadowOpacity == .15f);
    Document doc;
    REQUIRE(doc.beauty(gradient.shell));
    const auto shot = grid(80, 80);
    const auto window = render(shot, doc.current);
    REQUIRE(window.w == 120 && window.h == 120 + kBeautyMacTitleBarHeight);
    REQUIRE(doc.undo() && !doc.current.shell.enabled && doc.redo());

    for (const char *bad : {"{}", R"({"colors":["#fff","#zzzzzz"]})",
                            R"({"colors":["#888888","#111111"],"padding":500})",
                            R"({"colors":["#888888","#111111"],"shadowOpacity":-1})"}) {
        std::ofstream(input, std::ios::binary) << bad;
        bool rejected = false;
        try { store.importFile(input); } catch (...) { rejected = true; }
        REQUIRE(rejected);
    }
    REQUIRE(fs::remove(input));
    // A 7 × 5 lossless WebP swatch, RGB #245681. The application only links a decoder.
    const std::vector<BYTE> webp{
        0x52, 0x49, 0x46, 0x46, 0x1e, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56,
        0x50, 0x38, 0x4c, 0x11, 0x00, 0x00, 0x00, 0x2f, 0x06, 0x00, 0x01, 0x00, 0x07,
        0x50, 0xab, 0x92, 0x34, 0xb0, 0xff, 0x81, 0x88, 0xe8, 0x7f, 0x00, 0x00};
    for (const auto *file : {L"photo.jpg", L"photo.jpeg", L"photo.bmp", L"photo.webp"}) {
        const auto path = root / file;
        const bool compressed = path.extension() == L".webp";
        const auto bytes = compressed ? webp : encodeFile(shot, path);
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(bytes.data()),
                                                  std::streamsize(bytes.size()));
        const auto imported = store.importFile(path);
        REQUIRE(imported.shell.pixels && imported.shell.pixels->w == (compressed ? 7 : shot.w));
        REQUIRE(imported.shell.pixels->h == (compressed ? 5 : shot.h));
        if (compressed) REQUIRE(imported.thumbnail.row(0)[0] == 0xff245681);
        REQUIRE(store.remove(imported.id) && fs::exists(path));
    }
    const auto png = root / L"cover.png";
    Image wallpaper(120, 20);
    for (int y = 0; y < wallpaper.h; ++y)
        for (int x = 0; x < wallpaper.w; ++x)
            wallpaper.row(y)[x] = x >= 44 && x < 76 ? 0xff245681 : 0xfffa1200;
    const auto encoded = encodePng(wallpaper);
    std::ofstream(png, std::ios::binary).write(reinterpret_cast<const char *>(encoded.data()),
                                              std::streamsize(encoded.size()));
    const auto image = store.importFile(png);
    REQUIRE(image.custom && fs::remove(png));
    REQUIRE(std::all_of(image.thumbnail.data.begin(), image.thumbnail.data.end(),
                        [](Pixel p) { return p == 0xff245681; }));
    const auto later = BeautyStore(root).list();
    REQUIRE(later.size() == base.size() + 2 && later[base.size()].shell == gradient.shell);
    REQUIRE(later.back().id == image.id && later.back().thumbnail.data == image.thumbnail.data);
    REQUIRE(!later.back().shell.pixels && doc.beauty(later.back().shell));
    const auto cover = render(shot, doc.current);
    REQUIRE(cover.w > shot.w && channel(cover.row(1)[cover.w / 2], 0) > 64);
    REQUIRE(!store.remove(L"..\\example") && !store.remove(base[0].id));
    REQUIRE(store.remove(image.id) && !fs::exists(folder / (image.id + L".png")));
    REQUIRE(doc.undo() && render(shot, doc.current).data == window.data);
    REQUIRE(doc.redo() && render(shot, doc.current).data == cover.data);
    REQUIRE(doc.undo() && doc.beauty(base[0].shell) && !doc.redo());
    REQUIRE(store.remove(gradient.id) && store.list().size() == base.size());
    std::puts("Beauty library, strict JSON, centered cover, reload, removal and history passed");
    return 0;
}
int readback() {
    REQUIRE(acquireLimit(true)==12 && acquireLimit(false)==48);
    ComPtr<ID3D11Device> device;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                        &device, nullptr, nullptr)));
    auto pixels = grid(3, 2);
    D3D11_TEXTURE2D_DESC d{};
    d.Width = 3;
    d.Height = 2;
    d.ArraySize = d.MipLevels = d.SampleDesc.Count = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    D3D11_SUBRESOURCE_DATA init{pixels.data.data(), 12, 0};
    ComPtr<ID3D11Texture2D> tex;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&d, &init, &tex)));
    Image dst(5, 3);
    RECT virtualArea{-3, -1, 2, 2};
    REQUIRE(readTexture(tex.Get(), dst, local({-3, -1, 0, 1}, virtualArea), DXGI_MODE_ROTATION_IDENTITY, 0));
    REQUIRE(readTexture(tex.Get(), dst, local({0, -1, 2, 2}, virtualArea), DXGI_MODE_ROTATION_ROTATE90, 0));
    REQUIRE(dst.row(1)[2] == pixels.row(1)[2]);
    REQUIRE(dst.row(2)[3] == pixels.row(1)[2]);
    REQUIRE(dst.row(0)[4] == pixels.row(0)[0]);
    tex.Reset();
    std::fill(pixels.data.begin(), pixels.data.end(), 0xff000000u);
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&d, &init, &tex)));
    REQUIRE(readTexture(tex.Get(), dst, {0, 0, 3, 2}, DXGI_MODE_ROTATION_IDENTITY, 0));
    REQUIRE(dst.row(1)[2]==0xff000000u);
    uint16_t hdr[] = {0x4200, 0x4200, 0x4200, 0x3c00, 0, 0, 0, 0};
    uint8_t result[8]{};
    toneMapScRgbFp16RowToBgra8(hdr, result, 2, 240, false);
    REQUIRE(result[0] == 255 && result[4] == 0 && result[7] == 255);
    std::puts("D3D11 WARP, rotated seam, negative coordinates, HDR passed");
    return 0;
}
struct Receiver final : IToolModule {
    std::string region;
    std::filesystem::path path;
    std::vector<BYTE> data;
    bool reject{};
    Status OnSummon(const Summon &s) noexcept override {
        try {
            if (s.tool == ToolId::ScrollCapture) {
                region = s.payload;
                return reject ? Status::Busy : Status::Ok;
            }
            if (s.payload.find_first_of("\r\n") != std::string_view::npos) return Status::InvalidArgument;
            path = std::u8string_view(reinterpret_cast<const char8_t *>(s.payload.data()), s.payload.size());
            // As in the workbench, allow the creator to retain delete-on-close
            // ownership. MSVC's ifstream omits FILE_SHARE_DELETE.
            data.clear();
            const auto raw = CreateFileW(path.c_str(), GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (raw == INVALID_HANDLE_VALUE) return Status::Failed;
            std::unique_ptr<void, decltype(&CloseHandle)> file(raw, &CloseHandle);
            LARGE_INTEGER size{};
            if (!GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0 || size.QuadPart > MAXDWORD)
                return Status::Failed;
            data.resize(static_cast<size_t>(size.QuadPart));
            DWORD read{};
            if (!ReadFile(file.get(), data.data(), static_cast<DWORD>(data.size()), &read, nullptr) ||
                read != data.size()) {
                data.clear();
                return Status::Failed;
            }
            return reject ? Status::Failed : Status::Ok;
        } catch (...) { return Status::Failed; }
    }
    void OnDismiss() noexcept override {}
    void OnTrimMemory(TrimLevel) noexcept override {}
    void OnPowerStateChange(PowerState) noexcept override {}
};
int handoff() {
    namespace fs = std::filesystem;
    CommandBus bus;
    auto o = std::make_shared<Overlay>();
    REQUIRE(registerSession(bus, o) == Status::Ok);
    auto scroll = std::make_unique<Receiver>();
    auto &handler = *scroll;
    REQUIRE(bus.Register(ToolId::ScrollCapture, std::move(scroll)) == Status::Ok);
    o->replay = grid(640, 400);
    REQUIRE(bus.Dispatch(Summon{ToolId::Snip}) == Status::Ok);
    o->desktop = {-320, -200, 320, 200};
    const RECT initial{100, 80, 280, 260};
    o->selection = initial;
    o->key(VK_RETURN);
    for (auto p : handles(initial)) {
        o->mouse(WM_LBUTTONDOWN, p);
        o->mouse(WM_MOUSEMOVE, {p.x + 7, p.y + 7});
        REQUIRE(!EqualRect(&initial, &o->selection));
        o->key(VK_ESCAPE);
        REQUIRE(EqualRect(&initial, &o->selection) && !o->dragging);
    }
    o->mouse(WM_LBUTTONDOWN, {280, 260});
    o->mouse(WM_LBUTTONUP, {300, 280});
    REQUIRE(o->crop.w == 200 && o->crop.h == 200);
    o->mouse(WM_LBUTTONDOWN, {175, 145});
    o->mouse(WM_LBUTTONUP, {190, 155});
    REQUIRE(o->selection.left == 115 && o->selection.top == 90);
    REQUIRE(o->crop.data == o->screen.crop(o->selection).data);
    o->change(Tool::Number);
    o->mouse(WM_LBUTTONDOWN, {160, 120});
    o->mouse(WM_LBUTTONUP, {160, 120});
    REQUIRE(o->doc.current.marks.size() == 1);
    o->mouse(WM_LBUTTONDBLCLK, {160, 120});
    REQUIRE(o->doc.current.marks.empty() && o->crop.data == o->preview.data);
    o->change(Tool::Text);
    o->mouse(WM_LBUTTONDOWN, {145, 145});
    o->mouse(WM_LBUTTONUP, {145, 145});
    REQUIRE(o->editing);
    o->message(WM_CHAR, L'中', 0);
    o->message(WM_CHAR, L'文', 0);
    o->key(VK_RETURN);
    REQUIRE(!o->editing && o->doc.current.marks.back()->text == L"中文");
    o->mouse(WM_LBUTTONDOWN, {315, 190});
    o->mouse(WM_LBUTTONUP, {342, 190});
    REQUIRE(o->crop.w == 227 && o->doc.current.marks.back()->text == L"中文");
    o->mouse(WM_LBUTTONDOWN, {342, 190});
    o->mouse(WM_LBUTTONUP, {315, 190});
    REQUIRE(o->crop.w == 200);
    handler.reject = true;
    o->change(Tool::Scroll);
    REQUIRE(o->wnd && handler.region == "manual -205 -110 200 200");
    o->message(WM_RBUTTONDOWN, 0, 0);
    REQUIRE(o->wnd && !o->crop.w && IsRectEmpty(&o->selection));
    o->selection = initial;
    o->key(VK_RETURN);
    handler.reject = false;
    o->change(Tool::Scroll);
    REQUIRE(!o->wnd && handler.region == "manual -220 -120 180 180");
    REQUIRE(o->open({}, grid(320, 200)) == Status::Ok);
    o->message(WM_RBUTTONDOWN, 0, 0);
    REQUIRE(!o->wnd);
    for (auto id : {ToolId::Pin, ToolId::Ocr}) {
        auto receiver = std::make_unique<Receiver>();
        auto &r = *receiver;
        REQUIRE(bus.Register(id, std::move(receiver)) == Status::Ok);
        o->replay = grid(320, 200);
        REQUIRE(bus.Dispatch(Summon{ToolId::Snip, "warmup"}) == Status::Ok);
        REQUIRE(!o->wnd && !o->screen.w && !o->capture.take() && o->replay.w == 320);
        REQUIRE(bus.Dispatch(Summon{ToolId::Snip}) == Status::Ok);
        o->selection = {10, 20, 270, 150};
        o->key(VK_RETURN);
        auto bytes = encodePng(o->preview);
        const auto key = id == ToolId::Ocr ? 'O' : 'P';
        r.reject = true;
        o->key(key);
        REQUIRE(o->wnd && r.path.is_absolute() && r.path.parent_path() == fs::current_path() / "data");
        REQUIRE(!fs::exists(r.path));
        REQUIRE(r.data == bytes);
        r.reject = false;
        o->key(key);
        REQUIRE(!o->wnd);
        REQUIRE(r.data == bytes);
        REQUIRE(fs::exists(r.path) == (id == ToolId::Ocr));
        if (id == ToolId::Ocr) {
            REQUIRE(bus.Unregister(ToolId::Snip) == Status::Ok);
            REQUIRE(bus.Unregister(ToolId::Annotation) == Status::Ok);
            o.reset();
            REQUIRE(!fs::exists(r.path));
        }
    }
    std::puts("Device-only warmup, PNG path delivery, rejection, cleanup and retained OCR input passed");
    return 0;
}
int frozenSnapAndLens() {
    const HWND native = reinterpret_cast<HWND>(UINT_PTR{1});
    const HWND overlay = reinterpret_cast<HWND>(UINT_PTR{2});
    const HWND shell = reinterpret_cast<HWND>(UINT_PTR{3});
    const RECT desktop{0, 0, 300, 200};
    struct Query {
        bool shown = true, zero{}, hidden{};
        LONG_PTR ex = WS_EX_LAYERED;
        const RECT user{10, 10, 100, 100}; // unchanged User32 bounds
        RECT dwm{14, 14, 96, 96};
        mutable unsigned cloakChecks{}, frameChecks{};
        bool visible(HWND) const { return shown; }
        LONG_PTR style(HWND) const { return ex; }
        bool alphaZero(HWND) const { return zero; }
        bool cloaked(HWND) const { ++cloakChecks; return hidden; }
        bool frame(HWND, RECT &r) const { ++frameChecks; r = dwm; return true; }
    } q;
    auto snapshot = freezeSnapWindow(native, overlay, shell, desktop, q);
    REQUIRE(snapshot && EqualRect(&*snapshot, &q.dwm));
    REQUIRE(!EqualRect(&*snapshot, &q.user));
    const RECT before = *snapshot;
    REQUIRE(q.cloakChecks == 1 && q.frameChecks == 1);
    // Same USER rectangle, different DWM extended frame. Frozen result must
    // not use later DWM geometry or become newly eligible under changed alpha.
    q.dwm = {18, 18, 92, 92};
    auto later = freezeSnapWindow(native, overlay, shell, desktop, q);
    REQUIRE(later && !EqualRect(&*later, &before) && EqualRect(&*snapshot, &before));
    q.zero = true;
    REQUIRE(!freezeSnapWindow(native, overlay, shell, desktop, q));
    REQUIRE(q.cloakChecks == 2 && q.frameChecks == 2); // cheap layered rejection
    q.zero = false;
    q.hidden = true;
    REQUIRE(!freezeSnapWindow(native, overlay, shell, desktop, q));
    REQUIRE(q.cloakChecks == 3 && q.frameChecks == 2);
    REQUIRE(EqualRect(&*snapshot, &before));
    REQUIRE(!freezeSnapWindow(overlay, overlay, shell, desktop, q));
    REQUIRE(!freezeSnapWindow(shell, overlay, shell, desktop, q));
    REQUIRE(q.cloakChecks == 3 && q.frameChecks == 2);
    // Point probes share the full snapshot's DWM eligibility and half-open
    // geometry, including virtual-desktop offsets and the overlay exclusion.
    Query pointQuery;
    const POINT transparentBorder{12, 12}, exact{14, 14}, excludedRight{96, 50};
    REQUIRE(!freezeSnapWindow(native, overlay, shell, desktop, pointQuery, &transparentBorder));
    const auto hit = freezeSnapWindow(native, overlay, shell, desktop, pointQuery, &exact);
    REQUIRE(hit && EqualRect(&*hit, &pointQuery.dwm));
    REQUIRE(!freezeSnapWindow(native, overlay, shell, desktop, pointQuery, &excludedRight));
    REQUIRE(!freezeSnapWindow(overlay, overlay, shell, desktop, pointQuery, &exact));
    REQUIRE(!freezeSnapWindow(shell, overlay, shell, desktop, pointQuery, &exact));
    pointQuery.hidden = true;
    REQUIRE(!freezeSnapWindow(native, overlay, shell, desktop, pointQuery, &exact));
    pointQuery.hidden = false; pointQuery.zero = true;
    REQUIRE(!freezeSnapWindow(native, overlay, shell, desktop, pointQuery, &exact));
    pointQuery.zero = false; pointQuery.dwm = {-260, -130, -190, -70};
    const RECT secondary{-300, -200, 100, 100};
    const POINT secondaryHit{41, 71};
    const RECT localSecondary{40, 70, 110, 130};
    const auto offsetHit = freezeSnapWindow(native, overlay, shell, secondary, pointQuery, &secondaryHit);
    REQUIRE(offsetHit && EqualRect(&*offsetHit, &localSecondary));
    Overlay holder;
    REQUIRE(holder.open({}, grid(320, 240)) == Status::Ok);
    holder.earlyLens = 7;
    REQUIRE(SUCCEEDED(holder.hud.prepareLens()));
    auto font = holder.hud.lensText;
    auto hex = holder.hud.lensHex;
    REQUIRE(font && hex && holder.hud.write && !holder.hud.target && !holder.hud.factory);
    REQUIRE(SUCCEEDED(holder.hud.prepareLens()) && holder.hud.lensText.Get() == font.Get() &&
            holder.hud.lensHex.Get() == hex.Get());
    holder.close();
    REQUIRE(!holder.hud.write && !holder.hud.lensText && !holder.hud.lensHex);
    REQUIRE(holder.open({}, grid(320, 240)) == Status::Ok);
    holder.hud.pointer = {50, 50};
    REQUIRE(SUCCEEDED(holder.hud.paint(holder.wnd, holder.desktop, holder.screen, holder.screen.bounds(),
                                       nullptr, false, {}, true)));
    Hud existing;
    existing.target = holder.hud.target; // same resource path as a preattached DXGI target
    REQUIRE(existing.target && SUCCEEDED(existing.prepare(holder.wnd, 320, 240, {})) && !existing.factory);
    existing.target.Reset();
    return 0;
}
int overlay() {
    CommandBus bus;
    auto session = std::make_shared<Overlay>();
    auto &o = *session;
    REQUIRE(registerSession(bus, session) == Status::Ok);
    o.replay = grid(1200, 800);
    REQUIRE(bus.Dispatch(Summon{ToolId::Snip}) == Status::Ok);
    REQUIRE(o.wnd && bus.Dispatch(Summon{ToolId::Annotation}) == Status::Busy);
    REQUIRE(!IsWindowVisible(o.wnd));
    // The hidden parent keeps the test off screen. Its native children overlap.
    auto child = [](HWND parent, int x, int y, int w, int h) {
        return CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, x, y, w, h,
                               parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    };
    auto front = child(o.wnd, 20, 30, 240, 200);
    auto back = child(o.wnd, 10, 10, 360, 220);
    auto inner = child(front, 10, 20, 100, 80);
    REQUIRE(front && back && inner);
    REQUIRE(SetWindowPos(front, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
    o.windows = {o.screen.bounds()};
    o.roots = {o.wnd};
    POINT at{50, 70};
    REQUIRE(ClientToScreen(o.wnd, &at));
    auto wheel = [&](int delta) {
        SendMessageW(o.wnd, WM_MOUSEWHEEL, MAKEWPARAM(0, delta), MAKELPARAM(at.x, at.y));
        std::printf("Snap depth=%d width=%d\n", o.snapDepth, width(o.selection));
        return width(o.selection);
    };
    REQUIRE(wheel(-120) == 240 && wheel(-120) == 100);
    REQUIRE(wheel(120) == 240 && wheel(120) == o.screen.w);
    DestroyWindow(front);
    DestroyWindow(back);
    o.roots.clear();
    o.windows = {{20, 60, 420, 310}, {10, 50, 600, 400}};
    REQUIRE(o.snap({40, 80}).left == 20);
    o.mouse(WM_MOUSEMOVE, {40, 80});
    REQUIRE(SUCCEEDED(o.hud.paint(o.wnd, o.desktop, o.screen, o.selection, nullptr, false, {}, true)));
    REQUIRE(o.hud.background && o.hud.lensText && o.hud.lensHex && IsRectEmpty(&o.hud.tooltip));
    {
        auto desktopBitmap = o.hud.background;
        for (POINT edge : {POINT{0,0}, POINT{o.screen.w-1,o.screen.h-1}, POINT{40,80}}) {
            o.hud.pointer = edge;
            REQUIRE(SUCCEEDED(o.hud.paint(o.wnd, o.desktop, o.screen, o.selection, nullptr, false)));
            REQUIRE(o.hud.background.Get() == desktopBitmap.Get());
        }
    }
    REQUIRE(SUCCEEDED(o.hud.paint(o.wnd, o.desktop, o.screen, o.selection, nullptr, false)));
    o.key(VK_RETURN);
    REQUIRE(o.crop.w == 400 && o.crop.h == 250);
    o.hud.tab(true);
    REQUIRE(o.hud.focus == Tool::Copy);
    o.hud.tab(false);
    REQUIRE(o.hud.focus == Tool::Rectangle);
    o.key(VK_TAB);
    REQUIRE(o.hud.focus == Tool::Ellipse);
    REQUIRE(o.hud.state(Tool::Undo, false) == ui::GhostButtonState::Disabled);
    REQUIRE(o.hud.state(Tool::Redo, false) == ui::GhostButtonState::Disabled);
    o.key(VK_LEFT);
    o.key(VK_SPACE);
    REQUIRE(o.hud.group == Tool::Rectangle && o.hud.focus == Tool::Line);
    REQUIRE(SUCCEEDED(o.hud.paint(o.wnd, o.desktop, o.screen, o.selection, &o.preview, true)));
    o.key(VK_RETURN);
    REQUIRE(o.hud.selected == Tool::Line);
    REQUIRE(o.hud.state(Tool::Line, true) == ui::GhostButtonState::Selected);
    REQUIRE(o.hud.state(Tool::Beauty, true) == ui::GhostButtonState::Selected);
    REQUIRE(o.hud.state(Tool::Copy, true) == ui::GhostButtonState::Primary);
    o.key(VK_F1);
    REQUIRE(!o.crop.w && o.hud.focus == Tool::Count);
    for (POINT end : {POINT{40, 220}, POINT{200, 80}, POINT{39, 10}, POINT{25, 82},
                      POINT{40, 81}, POINT{38, 80}}) {
        o.mouse(WM_LBUTTONDOWN, {40, 80});
        o.mouse(WM_MOUSEMOVE, end);
        o.mouse(WM_LBUTTONUP, end);
        REQUIRE(o.crop.w == std::abs(end.x - 40) + 1 && o.crop.h == std::abs(end.y - 80) + 1);
        REQUIRE(o.crop.data == o.screen.crop(o.selection).data);
        o.key(VK_F1);
    }
    o.mouse(WM_LBUTTONDOWN, {40, 80});
    o.mouse(WM_LBUTTONUP, {40, 80});
    REQUIRE(o.crop.w == 400 && o.crop.h == 250);
    o.hud.monitors[0].dpiX = o.hud.monitors[0].dpiY = 144;
    auto draw = [&]() { return o.hud.paint(o.wnd, o.desktop, o.screen, o.selection, &o.preview, false); };
    o.mouse(WM_MOUSEMOVE, {0, 0});
    REQUIRE(SUCCEEDED(draw()));
    {
        const RECT selection = o.selection, panel = o.hud.panel;
        REQUIRE(!IsRectEmpty(&panel) && !PtInRect(&panel, o.hud.pointer));
        const auto stationary = [&] {
            return SUCCEEDED(draw()) && EqualRect(&o.selection, &selection) && EqualRect(&o.hud.panel, &panel);
        };
        const auto center = [&](Tool tool) {
            const RECT r = o.hud.buttons[size_t(tool)];
            return POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        };
        o.mouse(WM_MOUSEMOVE, {panel.left - 1, (panel.top + panel.bottom) / 2});
        REQUIRE(stationary());
        for (auto tool : primaryTools) {
            const POINT p = center(tool);
            o.mouse(WM_MOUSEMOVE, p);
            REQUIRE(o.hud.hover == tool && o.hud.pointer.x == p.x && o.hud.pointer.y == p.y);
            REQUIRE(stationary());
        }
        for (auto tool : {Tool::Rectangle, Tool::Pen, Tool::Beauty}) {
            const POINT p = center(tool);
            o.mouse(WM_MOUSEMOVE, p);
            for (bool open : {true, false}) {
                o.mouse(WM_LBUTTONDOWN, p);
                REQUIRE(o.hud.pressed == tool && stationary());
                o.mouse(WM_LBUTTONUP, p);
                REQUIRE(stationary() && o.hud.group == (open ? tool : Tool::Count));
                REQUIRE((IsRectEmpty(&o.hud.flyout) == FALSE) == open);
            }
        }
        // A cold layout with the pointer already inside must choose the same position.
        o.hud.reset();
        REQUIRE(!o.hud.lockedBar && stationary());
        o.mouse(WM_MOUSEMOVE, {0, 0});
        REQUIRE(stationary());
    }
    for (auto accent : {ui::ThemeAccent::Blue, ui::ThemeAccent::Clay}) {
        for (auto mode : {ui::ThemeMode::Dark, ui::ThemeMode::Light}) {
            ui::AppearanceState appearance{};
            appearance.accent = accent;
            appearance.mode = mode;
            (void)ui::PublishAppearance(appearance);
            MSG msg{};
            while (PeekMessageW(&msg, o.wnd, WM_APP, 0xbfff, PM_REMOVE))
                DispatchMessageW(&msg);
            REQUIRE(o.hud.mode == mode && o.hud.accent == accent && SUCCEEDED(draw()));
            const auto &mat = ui::GetAcrylicMaterial(accent, mode, false);
            REQUIRE(mat.tint.a < 1 && mat.selectedBarWidthDip == 12 && mat.selectedBarHeightDip == 2.5f);
        }
    }
    const auto text = std::find(primaryTools.begin(), primaryTools.end(), Tool::Text);
    REQUIRE(std::distance(text, primaryTools.end()) >= 4);
    REQUIRE(text[1] == Tool::Undo && text[2] == Tool::Redo && text[3] == Tool::Beauty);
    for (auto tool : primaryTools)
        for (auto sub : children(tool))
            REQUIRE(sub != Tool::Undo && sub != Tool::Redo);
    std::set<Tool> reached;
    const auto original = o.preview.data;
    const auto frozen = o.screen.data;
    for (auto tool : primaryTools) {
        o.hud.collapse();
        o.hud.focus = tool;
        REQUIRE(SUCCEEDED(draw()));
        REQUIRE(std::count_if(o.hud.buttons.begin(), o.hud.buttons.end(),
            [](RECT r) { return !IsRectEmpty(&r); }) == std::ssize(primaryTools));
        REQUIRE(!IsRectEmpty(&o.hud.tooltip) && IsRectEmpty(&o.hud.flyout));
        RECT overlap{};
        REQUIRE(!IntersectRect(&overlap, &o.hud.panel, &o.hud.tooltip));
        if (tool <= Tool::Eraser || tool == Tool::Beauty) {
            o.key(VK_RETURN);
            REQUIRE(SUCCEEDED(draw()) && !IsRectEmpty(&o.hud.flyout));
            REQUIRE(!IntersectRect(&overlap, &o.hud.panel, &o.hud.flyout));
        }
        for (size_t n = 0; n < o.hud.buttons.size(); ++n) {
            RECT r = o.hud.buttons[n];
            if (IsRectEmpty(&r)) continue;
            REQUIRE(r.left >= 0 && r.right <= o.screen.w && r.bottom <= o.screen.h && r.top >= 0);
            REQUIRE(o.hud.hit({r.left + 1, r.top + 1}) == Tool(n));
            for (size_t tries = 0; tries < o.hud.buttons.size() && o.hud.focus != Tool(n); ++tries)
                o.hud.tab(false);
            REQUIRE(o.hud.focus == Tool(n));
            reached.insert(Tool(n));
        }
        if (o.hud.group != Tool::Count) o.key(VK_ESCAPE);
    }
    REQUIRE(!reached.contains(Tool::More) && reached.size() + 1 == size_t(Tool::Count));
    REQUIRE(o.preview.data == original && o.screen.data == frozen);
    o.key('3');
    o.key(VK_ADD);
    REQUIRE(o.hud.color == 2 && o.hud.weight == 4);
    o.hud.focus = Tool::Count;
    REQUIRE(SUCCEEDED(draw()));
    std::puts("Flat toolbar, full flyout coverage, keyboard, external tooltip and clean export passed");
    REQUIRE(o.hud.finish(D2DERR_RECREATE_TARGET) == D2DERR_RECREATE_TARGET);
    REQUIRE(!o.hud.target && !o.hud.background && !o.hud.edited);
    REQUIRE(SUCCEEDED(draw()) && o.hud.target && o.hud.background && o.hud.edited);
    const auto removed = o.hud.finish(DXGI_ERROR_DEVICE_REMOVED);
    const bool reset = removed == D2DERR_RECREATE_TARGET && !o.hud.target && !o.hud.background && !o.hud.edited;
    REQUIRE(SUCCEEDED(draw()));
    o.hud.monitors = {{1, {0, 0, 600, 800}, {0, 0, 600, 800}, 96, 96, true},
                      {2, {600, 0, 1200, 800}, {600, 0, 1200, 800}, 144, 144, false}};
    o.hud.accent = ui::ThemeAccent::Blue;
    o.hud.mode = ui::ThemeMode::Dark;
    REQUIRE(SUCCEEDED(draw()));
    int baseWidth = width(o.hud.buttons[0]);
    REQUIRE(o.hud.panel.right <= 600);
    OffsetRect(&o.selection, 680, 0);
    REQUIRE(SUCCEEDED(draw()));
    REQUIRE(o.hud.panel.left >= 600 && o.hud.panel.right <= 1200);
    REQUIRE(width(o.hud.buttons[0]) > baseWidth);
    REQUIRE(checkHudCases(o.hud, o.screen) == 0);
    OffsetRect(&o.selection, -680, 0);
    REQUIRE(SUCCEEDED(draw()));
    o.change(Tool::Arrow);
    o.mouse(WM_LBUTTONDOWN, {60, 80});
    o.mouse(WM_LBUTTONUP, {190, 170});
    REQUIRE(o.preview.data != o.crop.data);
    REQUIRE(bus.Dispatch(Summon{ToolId::Annotation, "undo"}) == Status::Ok);
    REQUIRE(o.preview.data == o.crop.data);
    REQUIRE(bus.Dispatch(Summon{ToolId::Annotation, "redo"}) == Status::Ok);
    auto previous = o.preview.data;
    o.change(Tool::Pen);
    o.mouse(WM_LBUTTONDOWN, {80, 90});
    o.mouse(WM_MOUSEMOVE, {100, 110});
    o.key(VK_ESCAPE);
    REQUIRE(!o.dragging && !o.pending && previous == o.preview.data);
    o.change(Tool::Inpaint);
    o.mouse(WM_LBUTTONDOWN, {20, 60});
    o.mouse(WM_LBUTTONUP, {419, 309});
    REQUIRE(!o.pending && previous == o.preview.data);
    REQUIRE(bus.Dispatch(Summon{ToolId::Annotation, "beauty"}) == Status::Ok);
    REQUIRE(o.hud.group == Tool::Beauty && SUCCEEDED(draw()));
    REQUIRE(o.hud.cards.size() >= 10 && o.hud.cardRects.size() == o.hud.cards.size() + 1);
    REQUIRE(!IsRectEmpty(&o.hud.cardRects.back()));
    const auto click = [&](RECT rect) {
        const POINT p{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2};
        o.mouse(WM_LBUTTONDOWN, p);
        o.mouse(WM_LBUTTONUP, p);
    };
    RECT collision{};
    REQUIRE(!IntersectRect(&collision, &o.hud.panel, &o.hud.flyout));
    for (size_t i = 0; i < o.hud.options.size(); ++i) {
        const auto rect = o.hud.options[i];
        REQUIRE(!IsRectEmpty(&rect) && o.hud.beautyAt({rect.left + 1, rect.top + 1}) == int(i));
        REQUIRE(rect.left >= o.hud.flyout.left && rect.right <= o.hud.flyout.right);
    }
    for (size_t i = 0; i < o.hud.cardRects.size(); ++i) {
        const auto rect = o.hud.cardRects[i];
        if (i >= size_t(Hud::perPage) && i < o.hud.cards.size()) continue;
        REQUIRE(!IsRectEmpty(&rect) && o.hud.beautyAt({rect.left + 1, rect.top + 1}) == 11 + int(i));
        REQUIRE(rect.left >= o.hud.flyout.left && rect.right <= o.hud.flyout.right);
        REQUIRE(rect.top >= o.hud.flyout.top && rect.bottom <= o.hud.flyout.bottom);
        for (size_t j = 0; j < i; ++j)
            REQUIRE(!IntersectRect(&collision, &rect, &o.hud.cardRects[j]));
    }
    const auto plain = o.preview.data;
    const auto chosen = o.hud.cards.front().id;
    click(o.hud.cardRects.front());
    REQUIRE(o.doc.current.shell.id == chosen && o.preview.w > o.crop.w);
    const auto styled = o.preview.data;
    REQUIRE(SUCCEEDED(draw()));
    click(o.hud.buttons[size_t(Tool::Undo)]);
    REQUIRE(o.preview.data == plain && SUCCEEDED(draw()));
    REQUIRE(o.hud.state(Tool::Redo, false) != ui::GhostButtonState::Disabled);
    click(o.hud.buttons[size_t(Tool::Redo)]);
    REQUIRE(o.preview.data == styled && SUCCEEDED(draw()));
    REQUIRE(o.hud.state(Tool::Redo, false) == ui::GhostButtonState::Disabled);
    REQUIRE(bus.Dispatch(Dismiss{ToolId::Snip}) == Status::Ok);
    REQUIRE(!o.wnd);
    o.replay = grid(320, 200);
    REQUIRE(bus.Dispatch(Summon{ToolId::Annotation}) == Status::Ok);
    REQUIRE(o.wnd && bus.Dispatch(PowerStateChange{PowerState::Suspend}) == Status::Ok && !o.wnd);
    for (int i = 0; i < 32; ++i) {
        const auto payload = i % 2 ? "clay.system" : "blue.system";
        o.replay = grid(320, 200);
        REQUIRE(bus.Dispatch(Summon{ToolId::Snip, payload}) == Status::Ok);
        REQUIRE(o.wnd && !IsWindowVisible(o.wnd) && o.hud.mode == ui::ThemeMode::System);
        REQUIRE(bus.Dispatch(Summon{ToolId::Snip, payload}) == Status::Busy);
        SendMessageW(o.wnd, WM_KEYDOWN, VK_ESCAPE, 0);
        REQUIRE(!o.wnd && !o.screen.data.capacity() && !o.hud.target);
    }
    std::puts("32 hidden Snip summons, Busy on repeat, Esc cleanup passed");
    o.replay = grid(320, 200);
    REQUIRE(bus.Dispatch(Summon{ToolId::Snip}) == Status::Ok);
    o.hud.expand(Tool::Beauty, true);
    SendMessageW(o.wnd, WM_KILLFOCUS, 0, 0);
    const bool collapsed = o.hud.group == Tool::Count && o.hud.focus == Tool::Count && o.wnd;
    REQUIRE(DestroyWindow(o.wnd));
    APTTYPE apartment{};
    APTTYPEQUALIFIER qualifier{};
    const bool released = !o.wnd && !o.screen.data.capacity() &&
                          SUCCEEDED(CoGetApartmentType(&apartment, &qualifier));
    o.close(); // Isolate the next keyboard case from external window destruction.
    o.replay = grid(320, 200);
    REQUIRE(bus.Dispatch(Summon{ToolId::Snip}) == Status::Ok);
    o.hud.expand(Tool::Beauty, true);
    SendMessageW(o.wnd, WM_KEYDOWN, VK_ESCAPE, 0);
    REQUIRE(o.wnd && o.hud.group == Tool::Count);
    SendMessageW(o.wnd, WM_KEYDOWN, VK_ESCAPE, 1LL << 30);
    const bool held = o.wnd != nullptr;
    std::printf("device reset %d, focus collapse %d, external cleanup %d, held Esc preserved %d\n",
                reset, collapsed, released, held);
    REQUIRE(reset && collapsed && released && held);
    o.selection = {10, 10, 240, 150};
    o.key(VK_RETURN);
    REQUIRE(o.crop.w == 230);
    SendMessageW(o.wnd, WM_KEYDOWN, VK_F1, 1LL << 30);
    REQUIRE(o.crop.w == 230);
    SendMessageW(o.wnd, WM_KEYDOWN, VK_F1, 0);
    REQUIRE(o.wnd && !o.crop.w && !o.preview.data.capacity());
    SendMessageW(o.wnd, WM_KEYDOWN, VK_ESCAPE, 0);
    REQUIRE(!o.wnd);
    std::puts("Empty summons, hidden overlay, snapping, mixed 96/144 DPI, device recovery passed");
    return 0;
}
} // namespace
int main(int argc, char **argv) {
    REQUIRE(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) == S_OK);
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    REQUIRE(std::filesystem::is_regular_file("portable.flag"));
    if (argc == 2 && std::string_view(argv[1]) == "--stress-desktop") return stress::run();
    CommandBus bus;
    REQUIRE(Register(bus) == Status::Ok);
    REQUIRE(bus.Contains(ToolId::Snip) && bus.Contains(ToolId::Annotation));
    REQUIRE(bus.Dispatch(Summon{ToolId::Snip, "invalid"}) == Status::InvalidArgument);
    REQUIRE(bus.Dispatch(Summon{ToolId::Annotation, "undo"}) == Status::Busy);
    REQUIRE(bus.Unregister(ToolId::Snip) == Status::Ok);
    REQUIRE(Register(bus) == Status::AlreadyRegistered && !bus.Contains(ToolId::Snip));
    Overlay host;
    REQUIRE(host.open("", grid(320, 200)) == Status::Ok);
    REQUIRE(!host.graphics);
    host.ensureGraphics(); // tools() also renders standalone scenes.
    REQUIRE(!frozenSnapAndLens());
    REQUIRE(!tools());
    REQUIRE(!atomicSave());
    REQUIRE(!beautyLibrary());
    REQUIRE(!readback());
    REQUIRE(!handoff());
    Image edge(80, 40);
    for (int y = 0; y < edge.h; ++y)
        for (int x = 0; x < edge.w; ++x)
            edge.row(y)[x] = x < 40 ? 0xff000000 : 0xffffffff;
    const auto copy = edge.data;
    const auto patch = blurPatch(edge, edge.bounds(), nullptr, edge.bounds(), 1);
    REQUIRE(copy == edge.data && channel(patch.row(5)[19], 0) > 0 && channel(patch.row(5)[20], 0) < 255);
    int selectionResult = overlay();
    int clipboardResult = clipboard(host.wnd);
    REQUIRE(!selectionResult && !clipboardResult);
    std::puts("CommandBus registration and rollback passed");
    return 0;
}
