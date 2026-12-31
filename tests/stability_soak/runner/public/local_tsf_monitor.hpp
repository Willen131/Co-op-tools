// Purpose: scope a local text-services monitor to a live Co-op test desktop
// Entry: WU02/ST01 guard thread after its private input desktop is verified
// Scope: System32 monitor exports; no global language bar or input-setting changes
// Thread: STA on the guard desktop, pumping only its own queued messages
// Ownership: same-thread monitor, COM reference and module; never supervisor-owned
// Failure: reject incomplete setup, record HRESULTs, pair uninit before desktop restoration
#pragma once
#include <windows.h>
#include <objbase.h>
#include <MsCtfMonitorApi.h>
#include <bit>
#include <cstdio>
#include <cwchar>
#include <string_view>

namespace station {
constexpr bool privateDesktopName(std::wstring_view name) noexcept {
    constexpr std::wstring_view prefix=L"CoopSoak-{";
    if (name.size()!=prefix.size()+37 || !name.starts_with(prefix) || name.back()!=L'}')
        return false;
    for (size_t i=0;i<36;++i) {
        const wchar_t c=name[prefix.size()+i];
        if (i==8 || i==13 || i==18 || i==23) { if (c!=L'-') return false; }
        else if (!(c>=L'0' && c<=L'9') && !(c>=L'A' && c<=L'F') && !(c>=L'a' && c<=L'f'))
            return false;
    }
    return true;
}
static_assert(privateDesktopName(L"CoopSoak-{00112233-4455-6677-8899-AABBCCDDEEFF}"));
static_assert(!privateDesktopName(L"Default") && !privateDesktopName(L"CoopSoak-Default"));
static_assert(!privateDesktopName(L"CoopSoak-{00112233-4455-6677-8899-AABBCCDDEEFG}"));
static_assert(ILMCM_CHECKLAYOUTANDTIPENABLED==0x00001); // SDK MsCtfMonitorApi.h, not TF_* flags.
static_assert(ILMCM_LANGUAGEBAROFF==0x00002);

class LocalTsfMonitor {
    using Init=decltype(&::InitLocalMsCtfMonitor);
    using Uninit=decltype(&::UninitLocalMsCtfMonitor);
    // Force the desktop-local availability check, without starting its language bar.
    // Even S_OK is not proof of an active TIP or IME composition.
    static constexpr DWORD initFlags=ILMCM_CHECKLAYOUTANDTIPENABLED|ILMCM_LANGUAGEBAROFF;
    static_assert(initFlags==0x00003);
    HMODULE dll_{};
    Uninit uninit_{};
    DWORD owner_{};
    bool com_{},active_{},quit_{};
    LARGE_INTEGER hz_{};

    static LONGLONG qpc() noexcept {
        LARGE_INTEGER n{};
        QueryPerformanceCounter(&n);
        return n.QuadPart;
    }
    static HRESULT lastError() noexcept {
        const DWORD code=GetLastError();
        return code ? HRESULT_FROM_WIN32(code) : E_UNEXPECTED;
    }
    LONGLONG begin(const char* stage) const noexcept {
        const auto tick=qpc();
        std::fprintf(stderr,"tsf_monitor stage=%s event=begin qpc=%lld freq=%lld flags=0x%lx\n",
                     stage,tick,hz_.QuadPart,static_cast<unsigned long>(initFlags));
        std::fflush(stderr);
        return qpc();
    }
    void end(const char* stage,LONGLONG start,HRESULT hr) const noexcept {
        const auto tick=qpc();
        std::fprintf(stderr,"tsf_monitor stage=%s event=end begin_qpc=%lld end_qpc=%lld "
                     "hr=0x%08lx module_present=%d init_active=%d\n",
                     stage,start,tick,static_cast<unsigned long>(hr),dll_!=nullptr,active_);
        std::fflush(stderr);
    }
    // UOI_IO is checked on the borrowed handle of the actual calling thread's desktop.
    // The caller independently verifies the expected name, current input and cancellation.
    template<class Private>
    bool verifyScope(const char* checkpoint,Private& isPrivate) noexcept {
        const DWORD tid=GetCurrentThreadId();
        const HDESK desktop=GetThreadDesktop(tid);
        BOOL receivesInput=FALSE;
        const bool ioQuery=desktop && GetUserObjectInformationW(
            desktop,UOI_IO,&receivesInput,sizeof receivesInput,nullptr);
        wchar_t stationName[32]{};
        const HWINSTA station=GetProcessWindowStation();
        const bool winSta0=station && GetUserObjectInformationW(station,UOI_NAME,
            stationName,sizeof stationName,nullptr) && !_wcsicmp(stationName,L"WinSta0");
        const bool privateGuard=isPrivate();
        const bool ownThread=tid==owner_;
        const bool ok=ownThread && winSta0 && ioQuery && receivesInput && privateGuard;
        std::fprintf(stderr,"tsf_monitor stage=scope checkpoint=%s qpc=%lld tid=%lu "
                     "own_thread=%d winsta0=%d io_query_ok=%d receives_input=%d private_guard_ok=%d ok=%d\n",
                     checkpoint,qpc(),tid,ownThread,winSta0,ioQuery,receivesInput!=FALSE,privateGuard,ok);
        std::fflush(stderr);
        return ok;
    }
public:
    LocalTsfMonitor()=default;
    LocalTsfMonitor(const LocalTsfMonitor&)=delete;
    LocalTsfMonitor& operator=(const LocalTsfMonitor&)=delete;
    ~LocalTsfMonitor() { close(); }
    bool active() const noexcept { return active_; }
    // Private rechecks the actual thread desktop, current input, station and pending cancellation.
    template<class Private>
    bool open(const wchar_t* name,Private isPrivate) noexcept {
        if (owner_ || !name || !privateDesktopName(name)) return false;
        owner_=GetCurrentThreadId();
        if (!QueryPerformanceFrequency(&hz_) || !hz_.QuadPart ||
            !verifyScope("before_load",isPrivate)) return false;
        auto start=begin("load_system32_MsCtfMonitor");
        wchar_t path[MAX_PATH+32]{};
        const UINT count=GetSystemDirectoryW(path,MAX_PATH);
        HRESULT hr=S_OK;
        if (!count) hr=lastError();
        else if (count>=MAX_PATH || wcscat_s(path,L"\\MsCtfMonitor.dll")!=0)
            hr=HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        else {
            // The SDK import library names this DLL. Msctf.dll does not export these entries.
            dll_=LoadLibraryExW(path,nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!dll_) hr=lastError();
            else {
                wchar_t actual[MAX_PATH+32]{};
                const auto n=GetModuleFileNameW(dll_,actual,MAX_PATH+32);
                if (!n) hr=lastError();
                else if (n>=MAX_PATH+32 || _wcsicmp(path,actual)!=0) hr=E_ACCESSDENIED;
            }
        }
        end("load_system32_MsCtfMonitor",start,hr);
        if (FAILED(hr)) return false;

        start=begin("resolve_init");
        const auto init=std::bit_cast<Init>(GetProcAddress(dll_,"InitLocalMsCtfMonitor"));
        hr=init ? S_OK : lastError();
        end("resolve_init",start,hr);
        start=begin("resolve_uninit");
        uninit_=std::bit_cast<Uninit>(GetProcAddress(dll_,"UninitLocalMsCtfMonitor"));
        hr=uninit_ ? S_OK : lastError();
        end("resolve_uninit",start,hr);
        if (!init || !uninit_ || !verifyScope("before_com",isPrivate)) return false;

        start=begin("coinit_sta");
        hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
        com_=SUCCEEDED(hr); // S_FALSE also takes a reference.
        end("coinit_sta",start,hr);
        if (!com_ || !verifyScope("before_init",isPrivate)) return false;

        start=begin("init");
        hr=init(initFlags);
        active_=SUCCEEDED(hr); // Balance even an unexpected success status; gate requires S_OK.
        end("init",start,hr);
        return hr==S_OK;
    }

    // Only this guard thread receives messages. Limit each pump turn so stop handles, the
    // input desktop, receipts and the absolute workload deadline are rechecked under traffic.
    DWORD wait(DWORD count,const HANDLE* handles,DWORD ms) noexcept {
        if (!active_) return WaitForMultipleObjects(count,handles,FALSE,ms);
        const DWORD w=MsgWaitForMultipleObjectsEx(count,handles,ms,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        if (w!=WAIT_OBJECT_0+count) return w;
        MSG msg{};
        for (unsigned i=0;i<32 && PeekMessageW(&msg,nullptr,0,0,PM_REMOVE);++i) {
            if (msg.message==WM_QUIT) { quit_=true; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (quit_) { SetLastError(ERROR_CANCELLED); return WAIT_FAILED; }
        return WAIT_TIMEOUT; // Caller checks safety/deadline and re-arms the wait.
    }
    // Controller calls this explicitly after Job drain, before restore. Never init on cleanup.
    bool close() noexcept {
        if (!owner_) return true;
        if (owner_!=GetCurrentThreadId()) return false;
        bool ok=true;
        if (active_) {
            const auto start=begin("uninit");
            const HRESULT hr=uninit_();
            active_=false;
            end("uninit",start,hr);
            ok=hr==S_OK;
        }
        if (com_) { CoUninitialize(); com_=false; }
        // On failed uninit retain the DLL for the short remaining controller lifetime: any
        // Windows-owned callbacks still outstanding must not jump into unloaded code.
        if (dll_ && ok && !FreeLibrary(dll_)) ok=false;
        dll_=nullptr;
        owner_=0;
        return ok;
    }
};
} // namespace station
