// Purpose: positive control for the C33 private diagnostic, never a product or a release oracle.
// Entry: pinned executable, fixed one-byte start handoff from the verified private controller.
// Scope: a single ordinary Unicode Win32 EDIT. Only real IMM notifications may advance phase.
// Ownership: no key simulation, text copying, clipboard API, layout change or system settings.
// Thread: single UI thread; subclass forwards every native message to the standard control.
// Failure: absence of a real open 0804 context or a complete result can never pass.
#include <windows.h>
#include <commctrl.h>
#include <imm.h>
#include <ole2.h>
#include <array>
#include <cstdio>
#include <cwchar>
#include <string_view>
namespace {
constexpr wchar_t key[]=L"CoopTools.WU02.C33.EditState";
HWND window{};unsigned phase{};LONGLONG clockAt[3]{};
bool eligible(HWND h) {
    return h==window && IsWindowVisible(h) && GetForegroundWindow()==h && GetFocus()==h &&
        GetActiveWindow()==h && !IsIconic(h) && LOWORD(reinterpret_cast<ULONG_PTR>(GetKeyboardLayout(0)))==0x0804;
}
bool privateDesktop() {
    wchar_t desk[64]{},station[64]{};DWORD used{};BOOL active{},member{};
    const auto d=GetThreadDesktop(GetCurrentThreadId());
    if(!d || !IsProcessInJob(GetCurrentProcess(),nullptr,&member) || !member ||
       !GetUserObjectInformationW(GetProcessWindowStation(),UOI_NAME,station,sizeof(station),&used) ||
       _wcsicmp(station,L"WinSta0") || !GetUserObjectInformationW(d,UOI_NAME,desk,sizeof(desk),&used) ||
       !GetUserObjectInformationW(d,UOI_IO,&active,sizeof(active),&used) || !active)return false;
    std::wstring_view n(desk);
    if(n.size()!=47 || !n.starts_with(L"CoopSoak-{") || n.back()!=L'}')return false;
    for(size_t i=0;i<36;++i){const auto c=n[i+10];const bool dash=i==8||i==13||i==18||i==23;
        if(dash ? c!=L'-' : !((c>=L'0'&&c<=L'9')||(c>=L'a'&&c<=L'f')||(c>=L'A'&&c<=L'F')))return false;}
    return true;
}
struct OleScope {~OleScope(){OleUninitialize();}};
bool han(const wchar_t* text,size_t n) {
    for(size_t i=0;i<n;++i)if((text[i]>=0x3400 && text[i]<=0x4dbf) || (text[i]>=0x4e00 && text[i]<=0x9fff)
       || (text[i]>=0xf900 && text[i]<=0xfaff))return true;
    return false;
}
bool ownHanResult(HWND h,HIMC ctx,LONG len) {
    // Only our freshly created, foreground, private standard EDIT after its fixed composing ticket.
    if(phase!=2 || !eligible(h) || !privateDesktop() || len<=0 || len>32 || len%2!=0)return false;
    std::array<wchar_t,16> words{};
    const auto count=ImmGetCompositionStringW(ctx,GCS_RESULTSTR,words.data(),static_cast<DWORD>(len));
    const bool ok=count==len && han(words.data(),static_cast<size_t>(len)/sizeof(wchar_t));
    SecureZeroMemory(words.data(),sizeof(words));return ok;
}
void advance(HWND h,unsigned next) {
    LARGE_INTEGER t{};
    if(phase+1==next && next<=3 && eligible(h) && privateDesktop() && QueryPerformanceCounter(&t) &&
       t.QuadPart>0 && SetPropW(h,key,reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(next)))) {
        phase=next; clockAt[next-1]=t.QuadPart;
    }
}
LRESULT CALLBACK observe(HWND h,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR) {
    if(msg==WM_IME_COMPOSITION && eligible(h) && (phase==1 || phase==2)){
        const DWORD flag=phase==1?GCS_COMPSTR:GCS_RESULTSTR;
        if((static_cast<DWORD>(lp)&flag)!=0) {
            const auto ctx=ImmGetContext(h);
            if(ctx) {
                const auto len=ImmGetCompositionStringW(ctx,flag,nullptr,0);
                const bool open=ImmGetOpenStatus(ctx)!=FALSE;
                const bool real=open && len>0 && len%2==0 && (phase==1 || ownHanResult(h,ctx,len));
                if(ImmReleaseContext(h,ctx) && real)advance(h,phase+1);
            }
        }
    }
    if(msg==WM_CLOSE && phase==3 && eligible(h) && privateDesktop()){
        // Let ordinary EDIT finish its own default processing before this separate drain check.
        std::array<wchar_t,17> words{};const int n=GetWindowTextLengthW(h);
        if(n<=0 || n>16 || GetWindowTextW(h,words.data(),17)!=n || !han(words.data(),static_cast<size_t>(n)))phase=0;
        SecureZeroMemory(words.data(),sizeof(words));
    }else if(msg==WM_CLOSE){phase=0;}
    if(msg==WM_NCDESTROY){RemovePropW(h,key);RemoveWindowSubclass(h,observe,id);PostQuitMessage(0);}
    return DefSubclassProc(h,msg,wp,lp);
}
bool writeAll(HANDLE out,const char* data,size_t len) noexcept {
    if(!out || out==INVALID_HANDLE_VALUE)return false;
    size_t offset=0;
    while(offset<len) {
        DWORD wrote{};
        const auto chunk=static_cast<DWORD>(len-offset);
        if(!WriteFile(out,data+offset,chunk,&wrote,nullptr) || wrote==0)return false;
        offset+=wrote;
    }
    return true;
}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR cmdLine,int) {
    char start{};DWORD got{};
    const HANDLE in=GetStdHandle(STD_INPUT_HANDLE);
    if((cmdLine && *cmdLine!=L'\0') || !in || in==INVALID_HANDLE_VALUE || !privateDesktop()
       || !ReadFile(in,&start,1,&got,nullptr) || got!=1 || start!='G')return 10;
    // A system EDIT with no custom input processing. No TSF repair, open-mode or TIP override.
    const HRESULT ole=OleInitialize(nullptr);
    if(FAILED(ole))return 11;
    [[maybe_unused]] const OleScope oleScope{};
    window=CreateWindowExW(0,L"EDIT",L"",WS_OVERLAPPEDWINDOW|ES_AUTOHSCROLL,32,32,460,120,
                           nullptr,nullptr,instance,nullptr);
    if(!window || !SetWindowSubclass(window,observe,1,0))return 12;
    ShowWindow(window,SW_SHOW);
    if(!SetForegroundWindow(window))return 13;
    SetFocus(window);const auto ctx=ImmGetContext(window);
    if(!ctx)return 14;
    DWORD conversion{},sentence{};
    const bool ready=eligible(window) && ImmGetOpenStatus(ctx) &&
        ImmGetConversionStatus(ctx,&conversion,&sentence) && (conversion&IME_CMODE_NATIVE)!=0;
    if(!ImmReleaseContext(window,ctx) || !ready)return 15;
    advance(window,1);
    MSG m{};int value{};
    while((value=GetMessageW(&m,nullptr,0,0))>0){TranslateMessage(&m);DispatchMessageW(&m);}

    if(value<0 || phase!=3)return 16;
    char line[96]{};
    const int len=std::snprintf(line,sizeof(line),"C33-EDIT 1 %lld %lld %lld\n",
                                clockAt[0],clockAt[1],clockAt[2]);
    if(len<=0 || static_cast<size_t>(len)>=sizeof(line)
       || !writeAll(GetStdHandle(STD_OUTPUT_HANDLE),line,static_cast<size_t>(len)))return 17;
    return 0;
}
