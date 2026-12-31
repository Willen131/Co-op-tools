// Purpose: Resolve portable storage and start fixed companion applications
// Entry: locations, start, register_apps
// Layer: L5
// Thread: UI
// Ownership: Child handles are returned to the caller
// License: GPL-3.0
#include "host.h"
#include <shlobj.h>
#include <wrl/client.h>
#include <stdexcept>

namespace coop::host {
Paths locations() {
    std::wstring path(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!n || n >= path.size()) throw std::runtime_error("module path");
    path.resize(n);
    Paths paths{};
    paths.bin = fs::path(path).parent_path();
    auto flag = paths.bin / L"portable.flag";
    std::error_code flagError;
    paths.portable = fs::is_regular_file(flag, flagError);
    if (flagError) throw std::runtime_error("invalid portable.flag");
    if (paths.portable) paths.data = paths.bin / L"data";
    else {
        if (fs::exists(flag, flagError) || flagError) throw std::runtime_error("invalid portable.flag");
        PWSTR roaming{};
        if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DONT_VERIFY,
                                       nullptr, &roaming))) throw std::runtime_error("AppData");
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(roaming, CoTaskMemFree);
        paths.data = fs::path(roaming) / L"CoopTools";
    }
    fs::create_directories(paths.data);
    return paths;
}

bool install_crash_capture(const Paths& paths) noexcept try {
    if (!paths.portable || paths.data != paths.bin/L"data") return false;
    const auto drive = paths.bin.root_path();
    if (drive.native().size() != 3 || drive.native()[1] != L':' ||
        GetDriveTypeW(drive.c_str()) == DRIVE_REMOTE) return false;
    const auto local_directory = [](const fs::path& path) {
        const DWORD attrs = GetFileAttributesW(path.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
               !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
    };
    if (!local_directory(paths.data)) return false;
    const auto directory = paths.data/L"crash";
    fs::create_directory(directory);
    return local_directory(directory) && foundation::CrashCapture::install(directory.native());
} catch (...) { return false; }

namespace {
void append_arg(std::wstring& line, std::wstring_view arg) {
    if (!line.empty()) line += L' ';
    line += L'"';
    size_t slashes{};
    for (wchar_t ch : arg) {
        if (ch == L'\\') { ++slashes; continue; }
        line.append(ch == L'"' ? 2*slashes+1 : slashes, L'\\');
        slashes = 0;
        line += ch;
    }
    line.append(2*slashes, L'\\');
    line += L'"';
}
}

// Only a link created by this copy is eligible for removal. Do not resolve
// or execute an existing link, and never replace an unrelated namesake.
bool manageLink(const fs::path& bin, REFKNOWNFOLDERID folder, bool remove) {
    PWSTR raw{};
    const auto hr = SHGetKnownFolderPath(folder, KF_FLAG_DONT_VERIFY, nullptr, &raw);
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(raw, CoTaskMemFree);
    if (FAILED(hr)) return false;
    return syncLink(bin, raw, IsEqualGUID(folder, FOLDERID_Startup), remove);
}

bool syncLink(const fs::path& bin, const fs::path& dir, bool startup, bool remove) {
    using Microsoft::WRL::ComPtr;
    const auto path = dir / L"Co-op Tools.lnk";
    const auto target = bin / L"CoopTools.exe";
    constexpr wchar_t marker[] = L"Co-op Tools (portable v1)";
    const auto args = startup ? L"--tray" : L"";
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return false;
        if (remove) return true;
    } else if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&link))) || FAILED(link.As(&file))) return false;
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        std::wstring actual(32768, L'\0');
        wchar_t description[256]{}, arguments[256]{};
        if (FAILED(file->Load(path.c_str(), STGM_READ)) ||
            link->GetPath(actual.data(), static_cast<int>(actual.size()), nullptr, SLGP_RAWPATH) != S_OK ||
            FAILED(link->GetDescription(description, 256)) || FAILED(link->GetArguments(arguments, 256)) ||
            wcscmp(description, marker) || wcscmp(arguments, args) ||
            CompareStringOrdinal(actual.c_str(), -1, target.c_str(), -1, TRUE) != CSTR_EQUAL) return false;
        return !remove || DeleteFileW(path.c_str());
    }
    std::error_code targetError;
    if (!fs::is_regular_file(target, targetError) || FAILED(link->SetPath(target.c_str())) ||
        FAILED(link->SetWorkingDirectory(bin.c_str())) || FAILED(link->SetDescription(marker)) ||
        FAILED(link->SetArguments(args)) || FAILED(link->SetIconLocation(target.c_str(), 0))) return false;
    GUID guid{};
    wchar_t suffix[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, suffix, 40)) return false;
    const auto temp = dir / (std::wstring(suffix) + L".tmp");
    if (SUCCEEDED(file->Save(temp.c_str(), FALSE)) && MoveFileW(temp.c_str(), path.c_str())) return true;
    DeleteFileW(temp.c_str());
    return false;
}

namespace {
class Adapter final : public IToolModule {
    fs::path bin_;
    HWND window_;
public:
    explicit Adapter(const fs::path& bin, HWND window = nullptr) : bin_(bin), window_(window) {}
    void OnDismiss() noexcept override {}
    void OnTrimMemory(TrimLevel) noexcept override {}
    void OnPowerStateChange(PowerState) noexcept override {}
    Status OnSummon(const Summon& cmd) noexcept override try {
        const auto text = cmd.payload;
        if (cmd.tool == ToolId::CliMcp) {
            if (text == "settings reload")
                return window_ && SendMessageW(window_, settings_reload, 0, 0) ? Status::Ok : Status::Failed;
            if (text == "shortcut desktop" || text == "shortcut start-menu") {
                const auto& folder = text == "shortcut desktop" ? FOLDERID_Desktop : FOLDERID_Programs;
                return manageLink(bin_, folder, false) ? Status::Ok : Status::Failed;
            }
            if (text == "startup on" || text == "startup off")
                return manageLink(bin_, FOLDERID_Startup, text == "startup off") ? Status::Ok : Status::Failed;
            if (text == "cleanup") {
                bool ok = manageLink(bin_, FOLDERID_Startup, true);
                ok &= manageLink(bin_, FOLDERID_Desktop, true);
                ok &= manageLink(bin_, FOLDERID_Programs, true);
                return ok ? Status::Ok : Status::Failed;
            }
            if (!text.empty() && text != "--help") return Status::Unsupported;
            return start(bin_/L"coop-tools-cli.exe", {L"--help"}, nullptr, CREATE_NEW_CONSOLE)
                   ? Status::Ok : Status::Failed;
        }
        if (text.empty() || text.size() > 131072 || text.find('\0') != text.npos)
            return Status::InvalidArgument;
        std::wstring path(32768, L'\0');
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                    static_cast<int>(text.size()), path.data(), 32768);
        if (n <= 0 || n >= 32768) return Status::InvalidArgument;
        path.resize(static_cast<size_t>(n));
        if (!fs::path(path).is_absolute() ||
            path.find_first_of(L"\r\n\"", 0, 3) != path.npos ||
            path.starts_with(LR"(\\.\)")) return Status::InvalidArgument;
        // File access and decode belong to the viewer, never probe UNC paths on UI.
        return start(bin_/L"CoopTools_PhotoViewer.exe", {path}) ? Status::Ok : Status::Failed;
    } catch (...) { return Status::Failed; }
};
}

UniqueHandle start(const fs::path& exe, const std::vector<std::wstring>& args,
                   HANDLE job, DWORD flags) {
    std::error_code exeError;
    if (!exe.is_absolute() || exe.native().size() >= 32767 ||
        !fs::is_regular_file(exe, exeError) || exeError) return UniqueHandle{};
    std::wstring cmd;
    append_arg(cmd, exe.native());
    for (const auto& arg : args) {
        if (arg.find(L'\0') != arg.npos) return UniqueHandle{};
        append_arg(cmd, arg);
    }
    if (cmd.size() >= 32767) return UniqueHandle{};
    STARTUPINFOEXW info{};
    info.StartupInfo.cb = job ? sizeof(info) : sizeof(STARTUPINFOW);
    std::vector<std::byte> storage;
    std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
        attributes(nullptr, DeleteProcThreadAttributeList);
    if (job) {
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) return UniqueHandle{};
        storage.resize(bytes);
        auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) return UniqueHandle{};
        attributes.reset(list);
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                       &job, sizeof(job), nullptr, nullptr)) return UniqueHandle{};
        info.lpAttributeList = list;
        flags |= EXTENDED_STARTUPINFO_PRESENT;
    }
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags, nullptr,
                        exe.parent_path().c_str(), &info.StartupInfo, &pi)) return UniqueHandle{};
    CloseHandle(pi.hThread);
    return UniqueHandle(pi.hProcess);
}
Status register_apps(CommandBus& bus, const fs::path& bin, HWND window) {
    auto first = bus.Register(ToolId::CliMcp, std::make_unique<Adapter>(bin, window));
    if (first != Status::Ok) return first;
    auto second = bus.Register(ToolId::PhotoViewer, std::make_unique<Adapter>(bin));
    if (second != Status::Ok) (void)bus.Unregister(ToolId::CliMcp);
    return second;
}
}
