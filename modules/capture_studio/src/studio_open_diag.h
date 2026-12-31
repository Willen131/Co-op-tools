// Purpose: bounded WU02 recorder open failure evidence and native process/desktop helpers
// Entry: OpenTrace, recorderFixtureRoot, exeRoot, inputDesktopAvailable
// Layer: L4 capture_studio (module-private)
// Thread: Host UI; failure-only fixture file creation
// Ownership: retained validated directory/marker handles; exclusive local diagnostic file
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>
#include <windows.h>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace coop::capture_studio {
inline std::filesystem::path exeRoot() {
    wchar_t path[32768]{};
    DWORD size = GetModuleFileNameW(nullptr, path, 32768);
    if (!size || size >= 32768) throw std::runtime_error("module path");
    return std::filesystem::path(path).parent_path();
}
// Failure-only evidence for WU02's fresh, private portable stage, never an
// installed or ordinary portable application. Codes only, no exception text.
enum class OpenStage : unsigned { registerClass=1, monitor, directWrite, window, appearance, clock, layout, show, border };
inline bool recorderFixtureRoot(const std::filesystem::path& root) {
    if (root.filename()!=L"portable") return false;
    const auto theme=root.parent_path().filename();
    if (theme!=L"clay-light" && theme!=L"clay-dark" && theme!=L"blue-light" && theme!=L"blue-dark") return false;
    const auto run=root.parent_path().parent_path();
    const auto guid=run.filename().native();
    if (guid.size()!=36 || run.parent_path().filename()!=L"wu02" ||
        run.parent_path().parent_path().filename()!=L".build") return false;
    for (size_t i=0;i<guid.size();++i) {
        const bool dash=i==8 || i==13 || i==18 || i==23;
        if (dash ? guid[i]!=L'-' : std::wstring_view(L"0123456789abcdefABCDEF").find(guid[i])==std::wstring_view::npos)
            return false;
    }
    return root.is_absolute() && root.root_name().native().size()==2;
}
using FixtureHandle=std::unique_ptr<void,decltype(&CloseHandle)>;
inline bool fixtureOne(const std::filesystem::path& path,std::vector<FixtureHandle>& held) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (file==INVALID_HANDLE_VALUE) return false;
    FixtureHandle lock(file,CloseHandle);
    BY_HANDLE_FILE_INFORMATION info{};
    char value[2]{}; DWORD length{};
    const bool valid=GetFileInformationByHandle(file,&info) && info.nNumberOfLinks==1 &&
        !(info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)) &&
        ReadFile(file,value,sizeof(value),&length,nullptr) && length==1 && value[0]=='1';
    if (valid) held.push_back(std::move(lock));
    return valid;
}
inline void recorderOpenFailure(OpenStage stage,unsigned kind,DWORD code) noexcept try {
    wchar_t enabled[2]{};
    if (GetEnvironmentVariableW(L"COOP_HOTKEY_DIAG",enabled,2)!=1 || enabled[0]!=L'1') return;
    const auto root=exeRoot();
    if (!recorderFixtureRoot(root) || GetDriveTypeW(root.root_path().c_str())!=DRIVE_FIXED) return;
    // Hold parents without FILE_SHARE_DELETE so the checked path cannot be
    // redirected between the flag check and exclusive creation.
    std::vector<std::filesystem::path> parents;
    for (auto dir=root/L"data"; dir!=dir.root_path(); dir=dir.parent_path()) parents.push_back(dir);
    std::vector<FixtureHandle> held;
    for (auto it=parents.rbegin();it!=parents.rend();++it) {
        HANDLE h=CreateFileW(it->c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
            nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if (h==INVALID_HANDLE_VALUE) return;
        FixtureHandle lock(h,CloseHandle);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(h,&info) ||
            (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))!=FILE_ATTRIBUTE_DIRECTORY) return;
        held.push_back(std::move(lock));
    }
    if (!fixtureOne(root/L"portable.flag",held) || !fixtureOne(root/L"data"/L"pure_offline.flag",held) ||
        !fixtureOne(root/L"data"/L"search-fixture.flag",held)) return;
    HANDLE h=CreateFileW((root/L"data"/L"studio-open-failure.txt").c_str(),GENERIC_WRITE,0,nullptr,
        CREATE_NEW,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (h==INVALID_HANDLE_VALUE) return;
    FixtureHandle file(h,CloseHandle);
    char row[96]{};
    const int length=sprintf_s(row,"stage=%u kind=%u code=%lu status=6\n",static_cast<unsigned>(stage),kind,code);
    DWORD written{};
    if (length>0) (void)WriteFile(h,row,static_cast<DWORD>(length),&written,nullptr);
} catch (...) { /* Diagnostics must not change command behavior. */ }

struct OpenTrace {
    OpenStage stage=OpenStage::registerClass;
    unsigned kind=0; // exception without a verified numeric error
    DWORD code=0;
    int depth=std::uncaught_exceptions();
    Status fail(DWORD error) const noexcept {
        recorderOpenFailure(stage,1,error); // immediate Win32 last-error
        return Status::Failed;
    }
    ~OpenTrace() { if (std::uncaught_exceptions()>depth) recorderOpenFailure(stage,kind,code); }
};

inline bool inputDesktopAvailable() noexcept {
    BOOL input = TRUE;
    DWORD used{};
    return !(GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),
        UOI_IO, &input, sizeof(input), &used) && !input);
}

} // namespace coop::capture_studio
