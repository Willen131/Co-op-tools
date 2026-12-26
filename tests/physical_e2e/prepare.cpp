// Purpose: establish an exclusive fixture before launching a release tool.
// Entry: Session::prepare.
// Scope: workspace-only output and new portable data.
// Thread: foreground controller.
// Ownership: never open a pre-existing data directory for modification.
// Failure: refuse running products, aliases and occupied endpoints.
#include "release_session.h"
#include <tlhelp32.h>
#include <objbase.h>
#include <dwmapi.h>
#include <iostream>

namespace physical {
namespace {
bool dedicated() {
    wchar_t station[96]{};
    DWORD size{};
    if (!input_desktop() || !GetUserObjectInformationW(GetProcessWindowStation(),UOI_NAME,station,
            sizeof(station),&size) || _wcsicmp(station,L"WinSta0")) return false;
    DWORD shell{};
    if (HWND desktopShell=GetShellWindow()) {
        if (!GetWindowThreadProcessId(desktopShell,&shell)) return false;
    } else {
        // The isolated runner provides a hidden sentinel and no shell. With
        // shell == 0 the enumerator below rejects every visible application.
        wchar_t desktopName[96]{};
        if (!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,desktopName,
                sizeof(desktopName),&size) || !std::wstring_view(desktopName).starts_with(L"CoopSoak-{"))
            return false;
    }
    return EnumWindows([](HWND window,LPARAM data)->BOOL {
        if (!IsWindowVisible(window)) return TRUE;
        DWORD cloaked{};
        if (SUCCEEDED(DwmGetWindowAttribute(window,DWMWA_CLOAKED,&cloaked,sizeof(cloaked))) && cloaked)
            return TRUE;
        DWORD pid{};
        if (!GetWindowThreadProcessId(window,&pid) || pid!=DWORD(data)) return FALSE;
        wchar_t name[96]{};
        if (!GetClassNameW(window,name,96)) return FALSE;
        std::wstring_view type(name);
        return type==L"WorkerW" || type==L"Progman" || type==L"Shell_TrayWnd" ||
               type==L"Shell_SecondaryTrayWnd";
    },shell)!=FALSE;
}
}
void Session::prepare() {
    auto build=root/L".build";
    check_tree(build/L"tmp");
    // Use the staged portable copy only in the supervised desktop. Its six
    // binaries still have to match the original release receipt and times.
    wchar_t desktopName[96]{};
    DWORD nameBytes{};
    require(GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,desktopName,
            sizeof(desktopName),&nameBytes)!=FALSE,"desktop name unavailable");
    require(std::wstring_view(desktopName).starts_with(L"CoopSoak-{"),"private test desktop required");
    ctx.release=build/L"physical-candidate";
    ctx.release.make_preferred();
    GUID id{};
    wchar_t run[42]{};
    require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id,run,42)==39,"run identity");
    auto work=build/(std::wstring(L"physical-")+run);
    require(fs::create_directory(work),"run directory collision");
    ctx.work=work;
    std::wcout<<ctx.work.native()<<std::endl;
    verify_release();
    require(dedicated(),"dedicated WinSta0 input desktop required, visible foreign windows refused");
    auto snap=take(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
    PROCESSENTRY32W entry{};
    entry.dwSize=sizeof(entry);
    require(Process32FirstW(snap.get(),&entry)!=0,"process enumeration");
    do {
        for (auto name:{L"CoopTools.exe",L"CoopTools_GpuiShell.exe",L"CoopTools_PhotoViewer.exe",
                       L"CoopTools_SearchService.exe",L"CoopTools_KeyGuard.exe",L"coop-tools-cli.exe"})
            require(_wcsicmp(name,entry.szExeFile)!=0,"existing product process");
    } while (Process32NextW(snap.get(),&entry));
    require(GetLastError()==ERROR_NO_MORE_FILES,"incomplete process enumeration");
    for (auto pipe:{LR"(\\.\pipe\CoopTools.Kernel.v1)",LR"(\\.\pipe\CoopTools.Search.v1)"})
        require(!WaitNamedPipeW(pipe,1) && GetLastError()==ERROR_FILE_NOT_FOUND,"existing pipe");
    Handle wake(OpenEventW(SYNCHRONIZE,FALSE,L"Local\\CoopTools.Host.v1"),CloseHandle);
    require(!wake && GetLastError()==ERROR_FILE_NOT_FOUND,"existing host event");
    for (int i=1;i<256;++i) require(!(GetAsyncKeyState(i)&0x8000),"input already held");
    auto profile=ctx.work/L"profile";
    for (auto key:{L"APPDATA",L"LOCALAPPDATA",L"PROGRAMDATA",L"PUBLIC",L"USERPROFILE",L"HOME"}) {
        auto path=profile/key;
        fs::create_directories(path);
        require(SetEnvironmentVariableW(key,path.c_str())!=0,"fixture environment");
    }
    require(SetEnvironmentVariableW(L"TEMP",(build/L"tmp").c_str()) &&
            SetEnvironmentVariableW(L"TMP",(build/L"tmp").c_str()) &&
            SetEnvironmentVariableW(L"CARGO_TARGET_DIR",(root/L".cargo_target").c_str()),"temp environment");
    // Only the verifier and its children see the temporary launcher directory.
    wchar_t system[32768]{},windows[32768]{};
    auto ns=GetSystemDirectoryW(system,32768),nw=GetWindowsDirectoryW(windows,32768);
    require(ns && ns<32768 && nw && nw<32768,"system directories");
    auto search=std::wstring(system)+L";"+windows+L";"+ctx.work.native();
    require(SetEnvironmentVariableW(L"PATH",search.c_str())!=0,"launcher fixture path");
    auto data=ctx.release/L"data";
    require(CreateDirectoryW(data.c_str(),nullptr)!=0,"refuse existing portable data");
    data_dir=take(CreateFileW(data.c_str(),FILE_READ_ATTRIBUTES|DELETE,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    check_tree(data);
    created=true;
    require(SetEnvironmentVariableW(L"COOP_DATA_ROOT",data.c_str()) &&
            SetEnvironmentVariableW(L"COOP_CONFIG_PATH",(data/L"config.json").c_str()) &&
            SetEnvironmentVariableW(L"COOP_TODO_DIR",(data/L"todo").c_str()),"isolated test configuration");
    auto flag=data/L"pure_offline.flag";
    auto file=take(CreateFileW(flag.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,0,nullptr));
    DWORD n{};
    require(WriteFile(file.get(),"1",1,&n,nullptr) && n==1,"offline flag");
    file.reset();
    pin(flag);
    // Use the normal per-application pinned workspace in the fresh profile.
    auto folder=ctx.work/L"jump";
    require(fs::create_directory(folder),"create preset directory");
    auto preset=data/L"file_dialog_memory.tsv";
    auto record="APP\tcoop_physical_verifier.exe\t\t"+utf8(folder.native())+"\t1\t0\n";
    file=take(CreateFileW(preset.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,0,nullptr));
    require(WriteFile(file.get(),record.data(),DWORD(record.size()),&n,nullptr) && n==record.size(),"preset workspace");
    file.reset();
    pin(preset);
}
}
