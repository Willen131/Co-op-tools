// Purpose: Validate and persist screenshot backgrounds in a portable library
// Entry: BeautyStore::list, importFile, remove
// Layer: L4 capture_snip
// Thread: caller's COM apartment, serialized mutations
// Ownership: generated asset names only, never delete an import source
// License: GPL-3.0
#include "BeautyStore.h"
#include "Markup.h"
#include <wincodec.h>
#include <wrl/client.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#ifdef COOP_SNIP_WEBP
#include <webp/decode.h>
#endif
#include <cstring>
#include <cwctype>
#include <fstream>
#include <mutex>

namespace coop::capture_snip {
namespace {
namespace fs = std::filesystem;
using namespace winrt::Windows::Data::Json;
using Microsoft::WRL::ComPtr;
std::mutex library;
constexpr size_t maxJson = 64 * 1024;
constexpr size_t maxImage = 64 * 1024 * 1024;
constexpr size_t maxIndex = 1024 * 1024;
constexpr auto example = R"({
  "_说明": "复制本文件，改名并编辑后，点击美化面板的 + 导入。colors 使用 2 或 3 个 #RRGGBB 色值。",
  "_参数": "留白 padding 为 -1（智能）或 0–128 整数，圆角 cornerRadius 为 0–128，阴影 shadowOpacity 为 0–1。",
  "_窗口": "style 可选 canvas 或 window，窗口顶栏 macTheme 可选 auto、light 或 dark。",
  "name": "暖纸 · 示例",
  "colors": ["#FCFAF6", "#F6E8DD", "#E3C0AD"],
  "cornerRadius": 12,
  "padding": 32,
  "shadowOpacity": 0.32,
  "style": "canvas",
  "macTheme": "auto"
}
)";
void require(bool valid) {
    if (!valid) throw std::runtime_error("Invalid or unavailable screenshot style");
}
void checkPath(const fs::path &path) {
    const DWORD flags = GetFileAttributesW(path.c_str());
    require(flags != INVALID_FILE_ATTRIBUTES && !(flags & FILE_ATTRIBUTE_REPARSE_POINT));
}
std::string readFile(const fs::path &path, size_t limit) {
    checkPath(path);
    const auto size = fs::file_size(path);
    require(size && size <= limit);
    std::string bytes(size_t(size), '\0');
    std::ifstream file(path, std::ios::binary);
    require(bool(file.read(bytes.data(), std::streamsize(size))));
    return bytes;
}
void writeNew(const fs::path &path, std::string_view bytes) {
    const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(handle != INVALID_HANDLE_VALUE);
    DWORD wrote{};
    const bool ok = WriteFile(handle, bytes.data(), DWORD(bytes.size()), &wrote, nullptr)
        && wrote == bytes.size() && FlushFileBuffers(handle);
    CloseHandle(handle);
    if (!ok) DeleteFileW(path.c_str());
    require(ok);
}
std::wstring newId() {
    GUID id{};
    winrt::check_hresult(CoCreateGuid(&id));
    wchar_t text[39]{};
    require(StringFromGUID2(id, text, 39) == 39);
    return text;
}
std::wstring extension(const fs::path &path) {
    auto ext = path.extension().wstring();
    for (auto &c : ext) c = wchar_t(std::towlower(c));
    require(ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp" ||
            ext == L".webp" || ext == L".json");
    return ext;
}
void dimensions(UINT w, UINT h) {
    require(w && h && w <= 65536 && h <= 65536 && uint64_t(w) * h <= 32 * 1024 * 1024);
}
Image decode(std::string &bytes, const std::wstring &ext) {
    auto *raw = reinterpret_cast<BYTE *>(bytes.data());
    Image out;
#ifdef COOP_SNIP_WEBP
    if (ext == L".webp") {
        int w{}, h{};
        require(WebPGetInfo(raw, bytes.size(), &w, &h) != 0);
        dimensions(UINT(w), UINT(h));
        out = Image(w, h);
        require(WebPDecodeBGRAInto(raw, bytes.size(), reinterpret_cast<BYTE *>(out.data.data()),
                                   out.data.size() * 4, w * 4) != nullptr);
    } else
#endif
    {
        ComPtr<IWICImagingFactory> factory;
        winrt::check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                              IID_PPV_ARGS(&factory)));
        ComPtr<IWICStream> stream;
        winrt::check_hresult(factory->CreateStream(&stream));
        winrt::check_hresult(stream->InitializeFromMemory(raw, DWORD(bytes.size())));
        ComPtr<IWICBitmapDecoder> decoder;
        winrt::check_hresult(factory->CreateDecoderFromStream(stream.Get(), nullptr,
                                                              WICDecodeMetadataCacheOnDemand, &decoder));
        GUID format{};
        winrt::check_hresult(decoder->GetContainerFormat(&format));
        require((ext == L".png" && format == GUID_ContainerFormatPng) ||
                ((ext == L".jpg" || ext == L".jpeg") && format == GUID_ContainerFormatJpeg) ||
                (ext == L".bmp" && format == GUID_ContainerFormatBmp) ||
                (ext == L".webp" && format == GUID_ContainerFormatWebp));
        ComPtr<IWICBitmapFrameDecode> frame;
        winrt::check_hresult(decoder->GetFrame(0, &frame));
        UINT w{}, h{};
        winrt::check_hresult(frame->GetSize(&w, &h));
        dimensions(w, h);
        ComPtr<IWICFormatConverter> converter;
        winrt::check_hresult(factory->CreateFormatConverter(&converter));
        winrt::check_hresult(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
        out = Image(int(w), int(h));
        winrt::check_hresult(converter->CopyPixels(nullptr, 4 * w, UINT(out.data.size() * 4),
                                                  reinterpret_cast<BYTE *>(out.data.data())));
    }
    // Transparent logos sit on paper. Interpolate opaque samples to avoid dark edge halos.
    for (Pixel &px : out.data)
        if ((px >> 24) != 255) px = blend(0xffffffff, px | 0xff000000, channel(px, 24) / 255.f);
    return out;
}
BeautyRgbColor parseColor(std::wstring_view value) {
    require(value.size() == 7 && value[0] == L'#');
    auto digit = [](wchar_t c) {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c >= L'A' && c <= L'F') return c - L'A' + 10;
        require(c >= L'a' && c <= L'f');
        return c - L'a' + 10;
    };
    auto byte = [&](size_t i) { return uint8_t(16 * digit(value[i]) + digit(value[i + 1])); };
    return {byte(1), byte(3), byte(5)};
}
void parseStyle(BeautyCard &card, std::string_view bytes) {
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
    require(bytes.find('\0') == bytes.npos);
    const auto obj = JsonObject::Parse(winrt::to_hstring(bytes));
    if (obj.HasKey(L"name")) card.name = std::wstring(obj.GetNamedString(L"name"));
    require(!card.name.empty() && card.name.size() <= 128 &&
            card.name.find_first_of(L"\r\n\t\0", 0, 4) == std::wstring::npos);
    const auto colors = obj.GetNamedArray(L"colors");
    require(colors.Size() == 2 || colors.Size() == 3);
    const auto first = parseColor(colors.GetStringAt(0));
    const auto last = parseColor(colors.GetStringAt(colors.Size() - 1));
    const BeautyRgbColor midpoint{uint8_t((first.r + last.r) / 2), uint8_t((first.g + last.g) / 2),
                                  uint8_t((first.b + last.b) / 2)};
    auto &shell = card.shell;
    shell.palette = BeautyPaletteSpec{first, colors.Size() == 3 ? parseColor(colors.GetStringAt(1)) : midpoint,
                                      last, 0.f};
    auto number = [&](const wchar_t *key, double fallback, double low, double high) {
        const double n = obj.HasKey(key) ? obj.GetNamedNumber(key) : fallback;
        require(std::isfinite(n) && n >= low && n <= high);
        return n;
    };
    const double padding = number(L"padding", kBeautyPaddingAuto, -1, 128);
    require(std::floor(padding) == padding);
    shell.padding = int(padding);
    shell.cornerRadius = float(number(L"cornerRadius", 12, 0, 128));
    shell.shadowOpacity = float(number(L"shadowOpacity", .35, 0, 1));
    if (obj.HasKey(L"style")) {
        const auto style = obj.GetNamedString(L"style");
        require(style == L"window" || style == L"canvas" || style == L"macos_window");
        shell.style = parseBeautyShellStyle(winrt::to_string(style));
    }
    if (obj.HasKey(L"macTheme")) {
        const auto mode = obj.GetNamedString(L"macTheme");
        require(mode == L"auto" || mode == L"light" || mode == L"dark");
        shell.macTheme = parseBeautyMacTheme(winrt::to_string(mode));
    }
}

struct Entry {
    std::wstring id, ext, name;
};
std::vector<Entry> readIndex(const fs::path &root) {
    std::vector<Entry> entries;
    const auto index = root / L"index.json";
    if (!fs::exists(index)) return entries;
    const auto array = JsonArray::Parse(winrt::to_hstring(readFile(index, maxIndex)));
    for (uint32_t i = 0; i < array.Size(); ++i) {
        const auto obj = array.GetObjectAt(i);
        Entry e{std::wstring(obj.GetNamedString(L"id")), std::wstring(obj.GetNamedString(L"ext")),
                std::wstring(obj.GetNamedString(L"name"))};
        GUID guid{};
        require(e.id.size() == 38 && e.id.front() == L'{' && e.id.back() == L'}' &&
                SUCCEEDED(IIDFromString(e.id.c_str(), &guid)) &&
                e.ext == extension(L"asset" + e.ext));
        entries.push_back(std::move(e));
    }
    return entries;
}
void publish(const fs::path &root, const std::vector<Entry> &entries) {
    JsonArray array;
    for (const auto &e : entries) {
        JsonObject obj;
        obj.SetNamedValue(L"id", JsonValue::CreateStringValue(e.id));
        obj.SetNamedValue(L"ext", JsonValue::CreateStringValue(e.ext));
        obj.SetNamedValue(L"name", JsonValue::CreateStringValue(e.name));
        array.Append(obj);
    }
    const auto bytes = winrt::to_string(array.Stringify());
    require(bytes.size() <= maxIndex);
    const auto temp = root / (newId() + L".tmp");
    writeNew(temp, bytes);
    if (!MoveFileExW(temp.c_str(), (root / L"index.json").c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        require(false);
    }
}
BeautyCard makeCard(const Entry &entry) {
    BeautyCard card;
    card.id = card.shell.id = entry.id;
    card.name = entry.name;
    card.shell.enabled = card.custom = true;
    card.shell.padding = kBeautyPaddingAuto;
    card.shell.cornerRadius = 12.f;
    return card;
}
void attachImage(BeautyCard &card, const fs::path &file) {
    card.shell.picture = std::make_shared<BeautyPicture>(BeautyPicture{file.wstring(), {}});
}
} // namespace

std::shared_ptr<const Image> loadBeautyPicture(const BeautyPicture &picture) {
    if (auto cached = picture.cached.lock()) return cached;
    auto bytes = readFile(picture.path, maxImage);
    auto pixels = std::make_shared<Image>(decode(bytes, extension(picture.path)));
    picture.cached = pixels;
    return pixels;
}

BeautyStore::BeautyStore(const fs::path &dataDir) : root_(dataDir / L"beauty_styles") {
    require(!dataDir.empty());
}
std::vector<BeautyCard> BeautyStore::builtins() {
    using Type = BeautyBackgroundType;
    static constexpr std::pair<Type, const wchar_t *> presets[] = {
        {Type::ClayPaper, L"陶土暖纸"}, {Type::PureWhite, L"极简纯白"},
        {Type::PaperChalk, L"暖杏羊绒"}, {Type::SilkMist, L"晴空薄雾"},
        {Type::AiryGlacier, L"晴空薄荷"}, {Type::StudioSlate, L"暮夜靛蓝"},
        {Type::MidnightGraphite, L"深海曜石"}, {Type::DuskMountains, L"暮色苍山"},
        {Type::MistyLakeDawn, L"拂晓湖山"}, {Type::PureMinimal, L"极简浅灰"}
    };
    static_assert(std::size(presets) == size_t(Type::COUNT));
    std::vector<BeautyCard> cards;
    for (const auto &[type, name] : presets) {
        auto card = makeCard({L"builtin-" + std::to_wstring(int(type)), {}, name});
        card.custom = false;
        card.shell.bgType = type;
        card.thumbnail = beautyThumbnail(card.shell);
        cards.push_back(std::move(card));
    }
    return cards;
}

std::vector<BeautyCard> BeautyStore::list() const {
    auto cards = builtins();
    std::lock_guard lock(library);
    try {
        fs::create_directories(root_);
        checkPath(root_);
        if (!fs::exists(root_ / L"example.json")) {
            try { writeNew(root_ / L"example.json", example); }
            catch (...) { /* A read-only catalog still has usable custom cards. */ }
        }
        for (const auto &entry : readIndex(root_)) {
            try {
                const auto file = root_ / (entry.id + entry.ext);
                checkPath(file);
                auto card = makeCard(entry);
                if (entry.ext == L".json") {
                    parseStyle(card, readFile(file, maxJson));
                    card.thumbnail = beautyThumbnail(card.shell);
                } else {
                    attachImage(card, file);
                    card.thumbnail = Image(40, 28);
                    const auto bytes = readFile(root_ / (entry.id + L".thumb"), 40 * 28 * 4);
                    require(bytes.size() == 40 * 28 * 4);
                    std::memcpy(card.thumbnail.data.data(), bytes.data(), bytes.size());
                }
                cards.push_back(std::move(card));
            } catch (...) { /* A missing asset cannot disable the rest of the tray. */ }
        }
    } catch (...) { /* Keep built-ins usable on read-only media or with a damaged index. */ }
    return cards;
}

BeautyCard BeautyStore::importFile(const fs::path &path) {
    Entry entry{newId(), extension(path), path.stem().wstring()};
    auto card = makeCard(entry);
    const bool json = entry.ext == L".json";
    auto bytes = readFile(path, json ? maxJson : maxImage);
    const auto asset = root_ / (entry.id + entry.ext);
    const auto thumb = root_ / (entry.id + L".thumb");
    if (json) {
        parseStyle(card, bytes);
        entry.name = card.name;
    } else {
        attachImage(card, asset);
        card.shell.pixels = std::make_shared<Image>(decode(bytes, entry.ext));
        card.shell.picture->cached = card.shell.pixels;
    }
    card.thumbnail = beautyThumbnail(card.shell);
    std::lock_guard lock(library);
    fs::create_directories(root_);
    checkPath(root_);
    auto entries = readIndex(root_);
    entries.push_back(entry);
    writeNew(asset, bytes);
    try {
        if (!json)
            writeNew(thumb, {reinterpret_cast<const char *>(card.thumbnail.data.data()), 40 * 28 * 4});
        publish(root_, entries);
    } catch (...) {
        DeleteFileW(asset.c_str());
        if (!json) DeleteFileW(thumb.c_str());
        throw;
    }
    return card;
}
bool BeautyStore::remove(const std::wstring &id) {
    std::lock_guard lock(library);
    checkPath(root_);
    auto entries = readIndex(root_);
    auto it = std::find_if(entries.begin(), entries.end(), [&](const Entry &entry) { return entry.id == id; });
    if (it == entries.end()) return false;
    const auto path = root_ / (id + it->ext);
    entries.erase(it);
    publish(root_, entries);
    DeleteFileW(path.c_str());
    DeleteFileW((root_ / (id + L".thumb")).c_str());
    return true;
}
} // namespace coop::capture_snip
