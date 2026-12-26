// Purpose: exercise the native Save As dialog with DialogJump.
// Entry: dialog.
// Scope: save solely under the new test subdirectory.
// Thread: timer callbacks run inside the common dialog modal loop.
// Ownership: no existing Explorer window is navigated or closed.
// Failure: require the dialog's returned path and actual persisted bytes.
#include "suite_b.h"
#include <exdisp.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <atomic>
#include <utility>
namespace physical::first {
namespace {
using Microsoft::WRL::ComPtr;

// Expose only the actual Explorer view's current folder to IShellWindows.
// The host discovers it through its normal STA tracker and Z-order walk.
class FolderWindow : public IWebBrowserApp {
    std::atomic<ULONG> refs{1};
    virtual ~FolderWindow()=default;
public:
    HWND frame{};
    unsigned hwndCalls{},urlCalls{};
    ComPtr<IExplorerBrowser> browser;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
        if(!out) return E_POINTER;
        *out=nullptr;
        if(id!=IID_IUnknown && id!=IID_IDispatch && id!=IID_IWebBrowser && id!=IID_IWebBrowserApp)
            return E_NOINTERFACE;
        *out=static_cast<IWebBrowserApp*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override {
        auto n=--refs;
        if(!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE get_HWND(SHANDLE_PTR* value) override {
        ++hwndCalls;
        if(!value) return E_POINTER;
        *value=reinterpret_cast<SHANDLE_PTR>(frame);
        return frame?S_OK:E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE get_LocationURL(BSTR* value) override {
        ++urlCalls;
        if(!value) return E_POINTER;
        *value=nullptr;
        ComPtr<IFolderView> view;
        ComPtr<IPersistFolder2> folder;
        PIDLIST_ABSOLUTE pidl{};
        if(!browser || FAILED(browser->GetCurrentView(IID_PPV_ARGS(&view))) ||
           FAILED(view->GetFolder(IID_PPV_ARGS(&folder))) || FAILED(folder->GetCurFolder(&pidl))) return E_FAIL;
        PWSTR path{};
        auto hr=SHGetNameFromIDList(pidl,SIGDN_FILESYSPATH,&path);
        CoTaskMemFree(pidl);
        if(FAILED(hr)) return hr;
        *value=SysAllocString(path);
        CoTaskMemFree(path);
        return *value?S_OK:E_OUTOFMEMORY;
    }
    // No script dispatch, navigation or mutation on this fixture.
#define UNUSED_MEMBER(method,...) HRESULT STDMETHODCALLTYPE method(__VA_ARGS__) override {return E_NOTIMPL;}
    UNUSED_MEMBER(GetTypeInfoCount,UINT*)
    UNUSED_MEMBER(GetTypeInfo,UINT,LCID,ITypeInfo**)
    UNUSED_MEMBER(GetIDsOfNames,REFIID,LPOLESTR*,UINT,LCID,DISPID*)
    UNUSED_MEMBER(Invoke,DISPID,REFIID,LCID,WORD,DISPPARAMS*,VARIANT*,EXCEPINFO*,UINT*)
    UNUSED_MEMBER(Navigate,BSTR,VARIANT*,VARIANT*,VARIANT*,VARIANT*)
    UNUSED_MEMBER(Refresh2,VARIANT*)
    UNUSED_MEMBER(ClientToWindow,int*,int*)
    UNUSED_MEMBER(PutProperty,BSTR,VARIANT)
    UNUSED_MEMBER(GetProperty,BSTR,VARIANT*)
    UNUSED_MEMBER(GoBack)
    UNUSED_MEMBER(GoForward)
    UNUSED_MEMBER(GoHome)
    UNUSED_MEMBER(GoSearch)
    UNUSED_MEMBER(Refresh)
    UNUSED_MEMBER(Stop)
    UNUSED_MEMBER(Quit)
    UNUSED_MEMBER(get_Application,IDispatch**)
    UNUSED_MEMBER(get_Parent,IDispatch**)
    UNUSED_MEMBER(get_Container,IDispatch**)
    UNUSED_MEMBER(get_Document,IDispatch**)
    UNUSED_MEMBER(get_TopLevelContainer,VARIANT_BOOL*)
    UNUSED_MEMBER(get_Busy,VARIANT_BOOL*)
    UNUSED_MEMBER(get_Type,BSTR*)
    UNUSED_MEMBER(get_LocationName,BSTR*)
    UNUSED_MEMBER(get_Name,BSTR*)
    UNUSED_MEMBER(get_FullName,BSTR*)
    UNUSED_MEMBER(get_Path,BSTR*)
    UNUSED_MEMBER(get_Left,long*)
    UNUSED_MEMBER(put_Left,long)
    UNUSED_MEMBER(get_Top,long*)
    UNUSED_MEMBER(put_Top,long)
    UNUSED_MEMBER(get_Width,long*)
    UNUSED_MEMBER(put_Width,long)
    UNUSED_MEMBER(get_Height,long*)
    UNUSED_MEMBER(put_Height,long)
    UNUSED_MEMBER(get_Visible,VARIANT_BOOL*)
    UNUSED_MEMBER(put_Visible,VARIANT_BOOL)
    UNUSED_MEMBER(get_StatusBar,VARIANT_BOOL*)
    UNUSED_MEMBER(put_StatusBar,VARIANT_BOOL)
    UNUSED_MEMBER(get_MenuBar,VARIANT_BOOL*)
    UNUSED_MEMBER(put_MenuBar,VARIANT_BOOL)
    UNUSED_MEMBER(get_FullScreen,VARIANT_BOOL*)
    UNUSED_MEMBER(put_FullScreen,VARIANT_BOOL)
    UNUSED_MEMBER(get_StatusText,BSTR*)
    UNUSED_MEMBER(put_StatusText,BSTR)
    UNUSED_MEMBER(get_ToolBar,int*)
    UNUSED_MEMBER(put_ToolBar,int)
#undef UNUSED_MEMBER
};
struct Explorer {
    ComPtr<FolderWindow> view;
    ComPtr<IShellWindows> list;
    long cookie{};
    bool registered{};
    bool open(const fs::path& folder) {
        view.Attach(new FolderWindow);
        view->frame=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"Physical folder",
            WS_POPUP|WS_VISIBLE|WS_CLIPCHILDREN,8,8,400,260,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        RECT box{};
        ComPtr<IShellItem> item;
        if(!view->frame || !GetClientRect(view->frame,&box) ||
           FAILED(SHCreateItemFromParsingName(folder.c_str(),nullptr,IID_PPV_ARGS(&item))) ||
           FAILED(CoCreateInstance(CLSID_ExplorerBrowser,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&view->browser))) ||
           FAILED(view->browser->SetOptions(EBO_NOPERSISTVIEWSTATE|EBO_NOTRAVELLOG)) ||
           FAILED(view->browser->Initialize(view->frame,&box,nullptr)) ||
           FAILED(view->browser->BrowseToObject(item.Get(),SBSP_ABSOLUTE))) return false;
        if(!until(3000,[&]{
            BSTR path{};
            bool ready=SUCCEEDED(view->get_LocationURL(&path)) && path && !_wcsicmp(path,folder.c_str());
            SysFreeString(path);
            return ready;
        })) return false;
        if(FAILED(CoCreateInstance(CLSID_ShellWindows,nullptr,CLSCTX_LOCAL_SERVER,IID_PPV_ARGS(&list)))) return false;
        view->urlCalls=0;
        registered=SUCCEEDED(list->Register(view.Get(),HandleToLong(view->frame),SWC_EXPLORER,&cookie));
        return registered;
    }
    ~Explorer() {
        if(registered) list->Revoke(cookie);
        if(view && view->browser) {view->browser->Destroy();view->browser.Reset();}
        if(view && view->frame) DestroyWindow(std::exchange(view->frame,nullptr));
    }
};
bool matches(IShellItem* item,const fs::path& expected) {
    PWSTR path{};
    if(!item || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH,&path))) return false;
    bool ok=!_wcsicmp(expected.c_str(),path);
    CoTaskMemFree(path);
    return ok;
}
struct Jump {
    Context& c;
    fs::path folder;
    ComPtr<IFileSaveDialog> save;
    HWND dialog{};
    DWORD ticks{};
    DWORD blocked{},wrongFolder{},unavailable{},attempts{};
    bool sent{},accepted{},in_callback{},hotkey_path{},ribbon{},failed{};
};
thread_local Jump* active_jump{};
void CALLBACK advance(HWND,UINT,UINT_PTR,DWORD) noexcept {
    if(!active_jump || active_jump->in_callback) return;
    auto& s=*active_jump;
    s.in_callback=true;
    struct Release {Jump& s; ~Release(){s.in_callback=false;}} release{s};
    try {
        ++s.ticks;
        if(!s.dialog) {
            ComPtr<IOleWindow> ole;
            HWND h{};
            if(SUCCEEDED(s.save.As(&ole)) && SUCCEEDED(ole->GetWindow(&h)) &&
               belongs(h,GetCurrentProcessId()) && GetWindowThreadProcessId(h,nullptr)==GetCurrentThreadId())
                s.dialog=h;
        }
        auto h=s.dialog;
        if(s.ticks>100 || !input_desktop()) {
            s.failed=true;
            if(h) {
                auto nested=GetLastActivePopup(h);
                if(nested!=h && belongs(nested,GetCurrentProcessId()) && GetWindow(nested,GW_OWNER)==h)
                    PostMessageW(nested,WM_CLOSE,0,0);
            }
            if(h && belongs(h,GetCurrentProcessId())) PostMessageW(h,WM_COMMAND,IDCANCEL,0);
            else s.save->Close(HRESULT_FROM_WIN32(ERROR_CANCELLED));
            return;
        }
        if(!h || !IsWindowVisible(h) || s.accepted) return;
        if(GetForegroundWindow()!=h) {
            ++s.blocked;
            if(IsWindowEnabled(h)) SetForegroundWindow(h);
            return;
        }
        if(s.ticks<4) return;
        ComPtr<IShellItem> current;
        if(FAILED(s.save->GetFolder(&current))) { ++s.unavailable; return; }
        if(!s.sent) {
            // Starting at the destination would not prove that Ctrl+G worked.
            if(!matches(current.Get(),s.c.work)) { ++s.wrongFolder; return; }
            ++s.attempts;
            s.sent=chord({VK_CONTROL,'G'});
        } else if(matches(current.Get(),s.folder)) {
            s.hotkey_path=true;
            // Verify the real ribbon against the navigated dialog and its MRU.
            s.ribbon=summon(s.c,4,"ribbon") && until(1200,[&]{
                return visible(s.c.host_pid,L"CoopTools.DialogRibbon")!=nullptr;
            });
            if(GetForegroundWindow()==h) s.accepted=PostMessageW(h,WM_COMMAND,IDOK,0)!=FALSE;
        }
    } catch(...) {s.failed=true;s.ticks=101;}
}
}
Result dialog(Fixtures& f) {
    Jump state{f.c,f.c.work/L"jump"};
    if(!fs::is_directory(state.folder) || !fs::is_empty(state.folder) || visible(GetCurrentProcessId(),L"#32770"))
        return {false,"dialog precondition"};
    Explorer explorer;
    if(!explorer.open(state.folder)) return {false,"isolated Explorer view/registration unavailable"};
    ComPtr<IShellItem> initial;
    GUID session{};
    if(FAILED(CoCreateInstance(CLSID_FileSaveDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&state.save))) ||
       FAILED(CoCreateGuid(&session)) || FAILED(state.save->SetClientGuid(session)) ||
       FAILED(SHCreateItemFromParsingName(f.c.work.c_str(),nullptr,IID_PPV_ARGS(&initial))) ||
       FAILED(state.save->SetOptions(FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST|FOS_NOCHANGEDIR|FOS_DONTADDTORECENT|FOS_HIDEMRUPLACES|FOS_HIDEPINNEDPLACES)) ||
       FAILED(state.save->SetDefaultFolder(initial.Get())) ||
       FAILED(state.save->SetFolder(initial.Get())) || FAILED(state.save->SetFileName(L"keep_me.txt")))
        return {false,"cannot configure Save As"};
    SetForegroundWindow(f.c.target);
    if(!until(750,[&]{return GetForegroundWindow()==f.c.target;})) return {false,"Save As owner focus"};
    auto timer=SetTimer(nullptr,0,100,advance);
    if(!timer) return {false,"no dialog timer"};
    active_jump=&state;
    HRESULT hr=state.save->Show(f.c.target);
    KillTimer(nullptr,timer);
    active_jump=nullptr;
    const auto expected=state.folder/L"keep_me.txt";
    ComPtr<IShellItem> result;
    bool saved=SUCCEEDED(hr) && !state.failed && state.sent && state.accepted &&
        SUCCEEDED(state.save->GetResult(&result)) && matches(result.Get(),expected) &&
        write_new(expected,f.token) && fs::file_size(expected)==f.token.size();
    if(saved) {
        std::ifstream in(expected,std::ios::binary);
        std::string bytes(f.token.size(),'\0');
        saved=in.read(bytes.data(),std::streamsize(bytes.size())) && bytes==f.token && in.peek()==EOF;
    }
    const bool dismissed=until(750,[&]{return !visible(f.c.host_pid,L"CoopTools.DialogRibbon");});
    return {saved && state.hotkey_path && state.ribbon && dismissed,J{{"ctrl_g",state.sent},{"ribbon_closed",dismissed},
        {"hotkey_reached_folder",state.hotkey_path},{"dialog_seen",state.dialog!=nullptr},
        {"explorer_hwnd",explorer.view->hwndCalls},{"explorer_url",explorer.view->urlCalls},
        {"blocked",state.blocked},{"wrong_folder",state.wrongFolder},{"unavailable",state.unavailable},{"attempts",state.attempts},
        {"ribbon",state.ribbon},{"result",hr},{"ticks",state.ticks},{"keep_me_saved",saved}}.dump()};
}
}
