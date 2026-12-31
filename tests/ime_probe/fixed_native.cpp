// Purpose: emit exactly two opt-in, authenticated Chinese IME diagnostic steps.
// Entry: Wu02ImeFixedSend from the private controller; never linked to any product.
// Scope: exact staged, live Chinese search HWND in the same private input desktop and Job.
// Ownership: no arbitrary payload, key, text, coordinates, remote code or clipboard access.
// Thread: controller only, once per step; native/QPC receipt and independent LL observer.
// Failure: no retries, no generic fallback, no input if any guard fails.
#include <windows.h>
#include <array>
#include <cstdint>
#include <cwchar>
#include <string_view>
#include <limits>

namespace {
#ifdef COOP_C33_EDIT_ONLY
// This separate binary has no GPUI path and cannot accept a caller-selected class.
constexpr wchar_t phaseKey[]=L"CoopTools.WU02.C33.EditState";
constexpr wchar_t targetSuffix[]=L"\\.build\\wu02\\ime-native\\wu02_ime_edit.exe";
bool targetClass(const wchar_t* cls) noexcept {return _wcsicmp(cls,L"EDIT")==0;}
#else
constexpr wchar_t phaseKey[]=L"CoopTools.WU02.C19.ImeState";
constexpr wchar_t targetSuffix[]=L"\\clay-light\\portable\\CoopTools_GpuiShell.exe";
bool targetClass(const wchar_t* cls) noexcept {return std::wcscmp(cls,L"Zed::Window")==0;}
#endif
struct FixedKey { WORD vk,scan; };
// Non-extended set-1 scans for this sole fixed recipe; authenticate the active mapping below.
constexpr std::array<FixedKey,3> fixedKeys{{{'N',0x31},{'I',0x17},{VK_SPACE,0x39}}};
LONG sequence{};
struct Result { DWORD inserted{},reserved{}; ULONGLONG beginQpc{},endQpc{},beginTick{},endTick{}; };
static_assert(sizeof(Result)==40 && sizeof(INPUT)==40);
ULONGLONG qpc() noexcept {
    LARGE_INTEGER x{};
    return QueryPerformanceCounter(&x) && x.QuadPart>0 ? static_cast<ULONGLONG>(x.QuadPart) : 0;
}
bool privateScope(DWORD tid) noexcept {
    std::array<wchar_t,64> a{},b{},station{};DWORD used{};BOOL active{};
    const auto self=GetThreadDesktop(GetCurrentThreadId()),other=GetThreadDesktop(tid);
    if(!self || !other || !GetUserObjectInformationW(GetProcessWindowStation(),UOI_NAME,station.data(),sizeof(station),&used) ||
       _wcsicmp(station.data(),L"WinSta0") || !GetUserObjectInformationW(self,UOI_NAME,a.data(),sizeof(a),&used) ||
       !GetUserObjectInformationW(other,UOI_NAME,b.data(),sizeof(b),&used) || std::wcscmp(a.data(),b.data()) ||
       !GetUserObjectInformationW(self,UOI_IO,&active,sizeof(active),&used) || !active) return false;
    std::wstring_view n{a.data()};
    if(n.size()!=47 || !n.starts_with(L"CoopSoak-{") || n.back()!=L'}') return false;
    for(size_t i=0;i<36;++i) {
        const auto v=n[10+i];
        if(i==8 || i==13 || i==18 || i==23) {if(v!=L'-') return false;}
        else if(!((v>=L'0' && v<=L'9') || (v>=L'A' && v<=L'F') || (v>=L'a' && v<=L'f'))) return false;
    }
    return true;
}
bool target(HANDLE process,HANDLE job,HWND h,DWORD pid,DWORD tid,ULONGLONG birth,DWORD stage,const wchar_t* expected) noexcept {
    BOOL member{};DWORD targetPid{},length=32768; FILETIME born{},end{},kernel{},user{};
    std::array<wchar_t,32768> path{};wchar_t cls[64]{};
    GUITHREADINFO gui{sizeof(gui)};
    if(!pid || !tid || !birth || !h || !expected || !privateScope(tid) ||
       GetProcessId(process)!=pid || WaitForSingleObject(process,0)!=WAIT_TIMEOUT ||
       !IsProcessInJob(process,job,&member) || !member ||
       !IsProcessInJob(GetCurrentProcess(),job,&member) || !member ||
       !GetProcessTimes(process,&born,&end,&kernel,&user) ||
       ((ULONGLONG(born.dwHighDateTime)<<32)|born.dwLowDateTime)!=birth ||
       !QueryFullProcessImageNameW(process,0,path.data(),&length) || _wcsicmp(expected,path.data()) ||
       !std::wstring_view(path.data(),length).ends_with(targetSuffix) ||
       GetWindowThreadProcessId(h,&targetPid)!=tid || targetPid!=pid || !IsWindowVisible(h) || IsIconic(h) ||
       GetClassNameW(h,cls,64)<=0 || !targetClass(cls) ||
       GetForegroundWindow()!=h || !GetGUIThreadInfo(tid,&gui) || gui.hwndActive!=h || gui.hwndFocus!=h ||
       reinterpret_cast<ULONG_PTR>(GetPropW(h,phaseKey))!=stage) return false;
    const HKL layout=GetKeyboardLayout(tid);
    if(!layout || LOWORD(reinterpret_cast<ULONG_PTR>(layout))!=0x0804) return false;
    for(const auto& key:fixedKeys)
        if(MapVirtualKeyExW(key.scan,MAPVK_VSC_TO_VK_EX,layout)!=key.vk) return false;
    for(int k=1;k<256;++k) if(GetAsyncKeyState(k)&0x8000) return false;
    return true;
}
}
extern "C" __declspec(dllexport) BOOL WINAPI Wu02ImeFixedSend(DWORD stage,HANDLE process,HANDLE job,HWND hwnd,
       DWORD pid,DWORD tid,ULONGLONG birth,const wchar_t* expected,DWORD previous,ULONGLONG armed,
       const ULONGLONG* tags,DWORD count,Result* out) noexcept {
    constexpr DWORD n1=4,n2=2; const auto wanted=stage==1?n1:stage==2?n2:0u;
    if(!tags || !out || !wanted || count!=wanted || !armed || armed>std::numeric_limits<ULONGLONG>::max()-300 ||
       InterlockedCompareExchange(&sequence,static_cast<LONG>(stage),static_cast<LONG>(stage)-1)!=static_cast<LONG>(stage)-1) return FALSE;
    *out={}; INPUT batch[n1]{};
    for(DWORD i=0;i<count;++i) {
        if(tags[i]<=MAXDWORD || !static_cast<DWORD>(tags[i])) return FALSE;
        for(DWORD j=0;j<i;++j) if(static_cast<DWORD>(tags[j])==static_cast<DWORD>(tags[i])) return FALSE;
        batch[i].type=INPUT_KEYBOARD;
        const auto& key=fixedKeys[stage==2?2:i/2];
        batch[i].ki.wVk=0;
        batch[i].ki.wScan=key.scan;
        batch[i].ki.dwFlags=KEYEVENTF_SCANCODE | (i%2?KEYEVENTF_KEYUP:0);
        batch[i].ki.dwExtraInfo=tags[i];
    }
    LASTINPUTINFO info{sizeof(info)};
    if(!target(process,job,hwnd,pid,tid,birth,stage,expected) || !GetLastInputInfo(&info) || info.dwTime!=previous) return FALSE;
    out->beginTick=GetTickCount64();out->beginQpc=qpc();
    if(!out->beginQpc || out->beginTick<armed || out->beginTick>=armed+300 || GetForegroundWindow()!=hwnd) return FALSE;
    out->inserted=SendInput(count,batch,sizeof(INPUT));out->endQpc=qpc();out->endTick=GetTickCount64();
    return out->inserted==count && out->endQpc>=out->beginQpc && out->beginTick<=out->endTick && out->endTick<armed+300;
}
