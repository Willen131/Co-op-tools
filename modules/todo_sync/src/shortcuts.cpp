// Purpose: Create, fingerprint and remove portable Windows shell links
// Entry: coop::todo_sync::shortcuts::dispatch
// Layer: L4 todo_sync
// Thread: Caller apartment, serialized manifest writers
// Ownership: Scoped COM interfaces and handles, no shell execution
// License: GPL-3.0
#include "shortcuts.h"
#include "crypto.h"
#include <coop/foundation.h>
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <memory>

namespace coop::todo_sync::shortcuts {
namespace {
namespace fs = std::filesystem;
using json::Json;
using foundation::UniqueHandle;
using Microsoft::WRL::ComPtr;

constexpr auto name = L"Co-op Tools.lnk";
constexpr auto marker = L"Co-op Tools (portable v1)";
constexpr auto format = "cooptools-shortcuts-v1";

struct Apartment {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

fs::path known(REFKNOWNFOLDERID id) {
    PWSTR value{};
    const HRESULT hr = SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &value);
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(value, CoTaskMemFree);
    if (FAILED(hr) || !value) return {};
    return fs::path(value) / name;
}

bool absent(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const auto err = GetLastError();
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
}

UniqueHandle open_regular(const fs::path& path, bool deleting) {
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ | (deleting ? DELETE : 0),
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || !GetFileInformationByHandle(file.get(), &info) || info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
                                  FILE_ATTRIBUTE_OFFLINE))) return UniqueHandle{};
    return file;
}

bool dispose(HANDLE file) {
    FILE_DISPOSITION_INFO info{TRUE};
    return SetFileInformationByHandle(file, FileDispositionInfo, &info, sizeof(info)) != FALSE;
}

// Hash, parse and (when requested) delete the same open file. Never resolve a link.
std::string fingerprint(HANDLE file, const fs::path& target, std::string_view expected = {}) {
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 1024 * 1024) return {};
    const auto len = static_cast<DWORD>(size.QuadPart);
    std::string bytes(len, '\0');
    DWORD read{};
    if (!ReadFile(file, bytes.data(), len, &read, nullptr) || read != len) return {};
    const auto hash = crypto::sha256_hex(bytes);
    if (hash.size() != 64 || (!expected.empty() && hash != expected)) return {};
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(bytes.data()), len));
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistStream> persist;
    wchar_t actual[32768]{}, desc[256]{}, args[256]{};
    if (!stream || FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
        FAILED(link.As(&persist)) || FAILED(persist->Load(stream.Get())) ||
        link->GetPath(actual, 32768, nullptr, SLGP_RAWPATH) != S_OK ||
        CompareStringOrdinal(actual, -1, target.c_str(), -1, TRUE) != CSTR_EQUAL ||
        FAILED(link->GetDescription(desc, 256)) || wcscmp(desc, marker) ||
        FAILED(link->GetArguments(args, 256)) || args[0]) return {};
    return hash;
}

bool save_link(const fs::path& target, const fs::path& temp) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persist;
    return SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
           SUCCEEDED(link->SetPath(target.c_str())) &&
           SUCCEEDED(link->SetWorkingDirectory(target.parent_path().c_str())) &&
           SUCCEEDED(link->SetDescription(marker)) && SUCCEEDED(link->SetIconLocation(target.c_str(), 0)) &&
           SUCCEEDED(link.As(&persist)) && SUCCEEDED(persist->Save(temp.c_str(), FALSE));
}

bool publish(const fs::path& path, const fs::path& target, const fs::path& manifest,
             Json& doc, const char* key) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec || !paths::safe_local(path)) return false;
    GUID guid{};
    wchar_t suffix[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, suffix, 40)) return false;
    const auto temp = path.parent_path() / (std::wstring(suffix) + L".lnk");
    if (!absent(temp)) return false;
    struct Cleanup {
        const fs::path& path;
        bool moved{};
        ~Cleanup() { if (!moved) DeleteFileW(path.c_str()); }
    } cleanup{temp};
    if (!save_link(target, temp)) return false;
    auto file = open_regular(temp, false);
    const auto hash = fingerprint(file.get(), target);
    if (hash.size() != 64) return false;
    auto& entry = doc[key];
    entry["path"] = paths::wide_to_utf8(path.native());
    entry["sha256"] = hash;
    // Persist ownership before publishing so a crash cannot orphan the final link.
    if (!paths::atomic_write_utf8(manifest, doc.dump(2))) return false;
    file.reset();
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        doc.erase(key);
        (void)paths::atomic_write_utf8(manifest, doc.dump(2));
        return false;
    }
    cleanup.moved = true;
    SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW, path.c_str(), nullptr);
    return true;
}

bool clean_index(const fs::path& data, Json& reply) {
    // FixedIndex::save writes a CFI1 cache. Never walk data/ or remove user history.
    const auto cache = data / L"file_index.bin";
    reply["cacheRemoved"] = false;
    if (!paths::safe_local(cache)) return false;
    if (absent(cache)) return true;
    auto file = open_regular(cache, true);
    DWORD magic{}, read{};
    if (!file || !ReadFile(file.get(), &magic, sizeof(magic), &read, nullptr) ||
        read != sizeof(magic) || magic != 0x31494643 || !dispose(file.get())) return false;
    reply["cacheRemoved"] = true;
    return true;
}

struct Location {
    const char* key;
    const char* param;
    const KNOWNFOLDERID& folder;
    fs::path path{};
    bool exists{};
};
} // namespace

int dispatch(const Json& req, const paths::StoragePaths& sp, Json& reply) {
    const auto op = req.get_string("op");
    const bool create = op == "shortcuts_create";
    const bool status = op == "shortcuts_status";
    const auto fail = [&](const char* error, int code = 5) {
        reply["ok"] = false;
        reply["errorCode"] = error;
        return code;
    };
    const auto& data = sp.data_dir;
    const auto manifest = data / L"shortcuts.json";
    const auto target = sp.exe_dir / L"CoopTools.exe";
    std::error_code ec;
    const auto flag = sp.exe_dir / L"portable.flag";
    if (!supports(op) || !sp.portable || !paths::safe_local(flag) || !fs::is_regular_file(flag, ec) ||
        !absent(sp.exe_dir / L"unins000.exe") || !paths::safe_descendant(sp.exe_dir, data) ||
        !paths::safe_local(manifest) || !paths::safe_local(target)) return fail("UNSAFE_PORTABLE_PATH", 2);
    if (create && !fs::is_regular_file(target, ec)) return fail("TARGET_MISSING", 2);
    const bool custom = req.contains("desktop_dir") || req.contains("programs_dir");
    if (custom && (req.get_string("desktop_dir").empty() || req.get_string("programs_dir").empty()))
        return fail("INVALID_SHORTCUT_DIRS", 2);
    Apartment apartment;
    if (FAILED(apartment.hr) && apartment.hr != RPC_E_CHANGED_MODE) return fail("COM_UNAVAILABLE");
    UniqueHandle lock;
    if (!status && (create || !absent(data))) {
        if (create) fs::create_directories(data, ec);
        if (ec || !paths::safe_local(data)) return fail("DATA_UNAVAILABLE");
        lock.reset(CreateFileW((data / L"shortcuts.lock").c_str(), DELETE, 0, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
        if (!lock) return fail("SHORTCUTS_BUSY");
    }
    Json doc = Json::object();
    const bool recorded = !absent(manifest);
    if (recorded) {
        std::string bytes, error;
        if (!paths::read_file_bounded_utf8(manifest, 256 * 1024, bytes, error) ||
            !json::parse_json(bytes, doc, error) || doc.get_string("format") != format ||
            !doc.at_or_null("custom").is_bool()) return fail("INVALID_MANIFEST", 2);
        if ((create || custom) && doc.get_bool("custom") != custom) return fail("LOCATION_CONFLICT", 2);
    } else {
        doc["format"] = format;
        doc["custom"] = custom;
    }
    Location locations[] = {{"desktop", "desktop_dir", FOLDERID_Desktop},
                            {"programs", "programs_dir", FOLDERID_Programs}};
    for (auto& loc : locations) {
        const auto& entry = doc.at_or_null(loc.key);
        const auto saved = fs::path(paths::utf8_to_wide(entry.get_string("path")));
        if (!create && !doc.contains(loc.key)) continue;
        if (doc.get_bool("custom")) {
            loc.path = custom ? fs::path(paths::utf8_to_wide(req.get_string(loc.param))) / name : saved;
            if (!paths::safe_descendant(data, loc.path)) return fail("UNSAFE_SHORTCUT_DIR", 2);
        } else loc.path = known(loc.folder);
        if (loc.path.filename() != name || !paths::safe_local(loc.path) ||
            (doc.contains(loc.key) && (saved != loc.path || entry.get_string("sha256").size() != 64)))
            return fail("INVALID_SHORTCUT_PATH", 2);
        loc.exists = !absent(loc.path);
        if (create && loc.exists && !doc.contains(loc.key)) return fail("SHORTCUT_CONFLICT");
    }
    if (create && _wcsicmp(locations[0].path.c_str(), locations[1].path.c_str()) == 0)
        return fail("DUPLICATE_SHORTCUT_DIR", 2);

    bool conflict = false;
    int count = 0;
    for (const auto& loc : locations) {
        if (loc.path.empty()) continue;
        if (!loc.exists) {
            if (create) {
                if (!publish(loc.path, target, manifest, doc, loc.key)) return fail("SHORTCUT_CREATE_FAILED");
                ++count;
            } else if (!status) doc.erase(loc.key);
            else reply[loc.key] = "missing";
            continue;
        }
        const bool removing = !status && !create;
        auto file = open_regular(loc.path, removing);
        const auto hash = doc.at_or_null(loc.key).get_string("sha256");
        if (!file || hash.size() != 64 || fingerprint(file.get(), target, hash).empty()) {
            reply[loc.key] = "modified_or_busy";
            conflict = true;
            continue;
        }
        if (removing) {
            if (!dispose(file.get())) return fail("SHORTCUT_REMOVE_FAILED");
            file.reset();
            SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, loc.path.c_str(), nullptr);
            doc.erase(loc.key);
        } else reply[loc.key] = "verified";
        ++count;
    }
    reply["count"] = count;
    if (recorded && !status && !create) {
        if (!doc.contains("desktop") && !doc.contains("programs")) {
            if (!DeleteFileW(manifest.c_str())) return fail("MANIFEST_REMOVE_FAILED");
        } else if (!paths::atomic_write_utf8(manifest, doc.dump(2))) return fail("MANIFEST_WRITE_FAILED");
    }
    if (op == "portable_clean" && !clean_index(data, reply)) return fail("CACHE_PROTECTED");
    if (!status && conflict) return fail("SHORTCUT_CONFLICT");
    reply["ok"] = true;
    return 0;
}
} // namespace coop::todo_sync::shortcuts
