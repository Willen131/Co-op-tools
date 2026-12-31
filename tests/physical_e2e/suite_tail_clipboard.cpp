// Purpose: exercise history paste, expansion, color copy and clean paste.
// Entry: history, expand, picker and clean.
// Scope: only the armed, initially empty dedicated-session clipboard.
// Thread: verifier GUI thread, each clipboard access under its own lock.
// Ownership: adopt known fixture writes while still holding the clipboard.
// Failure: unknown owner or payload halts further clipboard-dependent work.
#include "suite_tail.h"

namespace physical::tail {
namespace {
struct Close { ~Close(){CloseClipboard();} };
bool put(UINT format,const void* data,size_t bytes) {
    HGLOBAL mem=GlobalAlloc(GMEM_MOVEABLE,bytes);
    if(!mem) return false;
    if(auto p=GlobalLock(mem)) {
        memcpy(p,data,bytes);
        GlobalUnlock(mem);
        if(SetClipboardData(format,mem)) return true;
    }
    GlobalFree(mem);
    return false;
}
bool publish(Context& c,const std::wstring& s,const std::string& rtf={}) {
    if(!until(500,[&]{return OpenClipboard(c.target)!=FALSE;})) return false;
    if(!clipboard::matches() || !EmptyClipboard()) {
        CloseClipboard();
        return false;
    }
    bool wrote=put(CF_UNICODETEXT,s.c_str(),(s.size()+1)*sizeof(wchar_t));
    if(!rtf.empty()) {
        auto format=RegisterClipboardFormatW(L"Rich Text Format");
        wrote=wrote && format && put(format,rtf.c_str(),rtf.size()+1);
    }
    return finish_fixture(c.target,CF_UNICODETEXT,GetClipboardData(CF_UNICODETEXT)) && wrote;
}
bool received(Context& c,std::wstring_view expected,bool corroborated=false) {
    if(!clipboard::lock()) return false;
    Close close;
    auto owner=GetClipboardOwner();
    if(!clipboard::armed || (owner?!belongs(owner,c.host_pid):!corroborated) ||
       GetClipboardSequenceNumber()==clipboard::sequence) return false;
    if(!owner) {
        SetLastError(ERROR_SUCCESS);
        for(UINT f=EnumClipboardFormats(0);f;f=EnumClipboardFormats(f))
            if(f!=CF_UNICODETEXT && f!=CF_TEXT && f!=CF_OEMTEXT && f!=CF_LOCALE) return false;
        if(GetLastError()!=ERROR_SUCCESS) return false;
    }
    auto handle=GetClipboardData(CF_UNICODETEXT);
    auto bytes=GlobalSize(handle);
    if(!handle || bytes<(expected.size()+1)*sizeof(wchar_t)) return false;
    auto str=static_cast<const wchar_t*>(GlobalLock(handle));
    if(!str) return false;
    bool match=!str[expected.size()] && std::wstring_view(str,expected.size())==expected;
    GlobalUnlock(handle);
    if(!match || GetClipboardOwner()!=owner) return false;
    if(owner) return adopt_clipboard(owner);
    // Clean Paste destroys its temporary message-only owner after sending Ctrl+V.
    clipboard::owner=nullptr;
    clipboard::sequence=GetClipboardSequenceNumber();
    return clipboard::sequence!=0;
}
}
Result history(Context& c) {
    Window w(c);
    Off cleanup{c,20,"stop"};
    const auto firstItem=std::wstring(L"First-")+std::to_wstring(GetTickCount64());
    if(!w.focus(w.edit) || !summon(c,20,"start") || !publish(c,firstItem)) return {false,"history setup"};
    pump(400);
    if(!publish(c,L"Second-"+firstItem)) return {false,"second history write failed"};
    pump(400);
    HWND drawer{};
    if(w.focused(w.edit)) AllowSetForegroundWindow(c.shell_pid);
    bool shown=w.focused(w.edit) && chord({VK_MENU,'V'}) && until(3500,[&]{
        for(auto title:{L"Co-op Tools · 剪贴板时间轴",L"Co-op Tools · 剪贴板",
                        L"Co-op Tools · Clipboard",L"Co-op Tools · Clipboard History"}) {
            auto candidate=FindWindowW(L"Zed::Window",title);
            if(belongs(candidate,c.shell_pid) && IsWindowVisible(candidate)) {
                drawer=candidate;
                return true;
            }
        }
        return false;
    });
    bool focused=shown && until(1000,[&]{return foreground(drawer);});
    if(focused) pump(350);
    bool selected=focused && foreground(drawer) && key(VK_DOWN);
    if(selected) pump(75);
    bool submitted=selected && foreground(drawer) && key(VK_RETURN);
    bool pasted=submitted && until(1500,[&]{
        return !IsWindowVisible(drawer) && w.focused(w.edit) && w.text(firstItem.c_str());
    });
    if(shown && IsWindowVisible(drawer)) close_window(drawer,c.shell_pid);
    bool owned=received(c,firstItem);
    if(!owned) (void)received(c,L"Second-"+firstItem);
    return {pasted && owned,std::format("drawer={} focus={} submitted={} prior entry in Edit={} host copy={}",
                                        shown,focused,submitted,pasted,owned)};
}
Result expand(Context& c) {
    Window w(c);
    Off cleanup{c,21,"stop"};
    if(!w.focus(w.edit) || !summon(c,21,"start")) return {false,"expander setup"};
    // The observer verifies focus asynchronously with UI Automation.
    pump(250);
    for(wchar_t ch:std::wstring_view(L";date")) {
        SHORT k=VkKeyScanW(ch);
        if(k<0 || HIBYTE(k) || !w.focused(w.edit) || !key(LOBYTE(k))) return {false,"trigger keyboard layout"};
        pump(50);
    }
    SYSTEMTIME now{};
    GetLocalTime(&now);
    auto date=std::format(L"{:04}-{:02}-{:02}",now.wYear,now.wMonth,now.wDay);
    bool ok=until(1000,[&]{return w.text(date.c_str());});
    return {ok,std::format("expanded={} trigger retained={} length={} focus={}",ok,w.text(L";date"),
                           GetWindowTextLengthW(w.edit),w.focused(w.edit))};
}
Result clean(Context& c) {
    Window w(c);
    std::wstring expected=L"https://example.com/p?id=7";
    auto raw=expected+L"&utm_source=x&fbclid=y";
    bool published=w.focus(w.edit) && publish(c,raw,"{\\rtf1\\ansi\\b "+utf8(raw)+"}");
    bool sent=published && w.focus(w.edit) && clipboard::unchanged() && chord({VK_CONTROL,VK_SHIFT,'V'});
    bool pasted=sent && until(1500,[&]{return w.text(expected.c_str());});
    bool host=sent && received(c,expected,pasted);
    return {pasted && host,std::format("clean paste exact={} clipboard matches={} published={} sent={} focus={}",
        pasted,host,published,sent,w.focused(w.edit))};
}
Result picker(Context& c) {
    const auto toast=L"CoopTools_AcrylicToastHud_v1";
    if(!activate(c.target) || !until(4000,[&]{return !visible(c.host_pid,toast);}))
        return {false,"preexisting HUD or checker unavailable"};
    int x=c.rect.left+target_w*3/4,y=c.rect.top+target_h*3/4;
    Screen screen;
    if(!SetCursorPos(x,y) || !until(1200,[&]{
        return foreground(c.target) && SUCCEEDED(DwmFlush()) && screen.at(c.target,x,y)==colors[3];
    }) || !clipboard::unchanged())
        return {false,"blue checker unavailable"};
    bool sent=summon(c,29,"pick_now");
    bool hud=until(900,[&]{return topmost(visible(c.host_pid,toast));});
    bool copied=received(c,L"#2385C1") || received(c,L"#2385c1") ||
        received(c,L"rgb(35, 133, 193)") || received(c,L"35, 133, 193");
    return {sent && copied && hud,std::format("#2385C1={} AcrylicToastHud={}",copied,hud)};
}
}
