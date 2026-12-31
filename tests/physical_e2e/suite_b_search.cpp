// Purpose: first-hit, launcher and preview evidence.
// Entry: file_search, quicklook, launcher.
// Scope: public search results and real GPUI windows.
// Thread: foreground controller.
// Ownership: no content from existing files is retained.
// Failure: absent volume, ambiguous selection or slow hide fails.
#include "suite_b.h"
#include "clipboard_guard.h"
#include <tlhelp32.h>
#include <deque>
namespace physical::first {
namespace {
fs::path sample(wchar_t drive) {
    fs::path root=std::wstring(1,drive)+L":\\";
    if(GetDriveTypeW(root.c_str())!=DRIVE_FIXED) return {};
    std::deque<fs::path> queue{root};
    unsigned budget=16000;
    while(!queue.empty() && budget) {
        fs::path dir=queue.front();
        queue.pop_front();
        WIN32_FIND_DATAW f{};
        auto h=FindFirstFileExW((dir/L"*").c_str(),FindExInfoBasic,&f,FindExSearchNameMatch,nullptr,0);
        if(h==INVALID_HANDLE_VALUE) continue;
        std::unique_ptr<void,decltype(&FindClose)> guard(h,FindClose);
        do {
            if(!budget) break;
            --budget;
            if(f.dwFileAttributes&(FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_SYSTEM|FILE_ATTRIBUTE_HIDDEN|
                FILE_ATTRIBUTE_ENCRYPTED|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_RECALL_ON_OPEN|
                FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) continue;
            std::wstring s=f.cFileName;
            CharLowerBuffW(s.data(),DWORD(s.size()));
            if(s.empty() || s.front()==L'.' ||
               s.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789._- ()")!=s.npos)
                continue;
            if(s==L"users" || s==L"windows" || s==L"appdata" || s==L"credentials" || s==L"private") continue;
            fs::path p=dir/f.cFileName;
            if(f.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) {
                if(queue.size()<1024 && p.native().size()<180) queue.push_back(p);
            } else if(s.size()>7 && s.size()<100 && f.nFileSizeLow && s.find_first_of(L" ()")==s.npos &&
                (s.ends_with(L".exe") || s.ends_with(L".dll") || s.ends_with(L".lib") ||
                 s.ends_with(L".cpp") || s.ends_with(L".ico"))) return p;
        } while(FindNextFileW(h,&f));
    }
    return {};
}
bool match(const J& rows,const fs::path& p) {
    const auto path=name(p);
    for(const auto& row:rows) {
        auto got=row.value("path","");
        if((got==path || got=="\\\\?\\"+path) && row.value("name","")==name(p.filename()) &&
            (row.value("kind","")=="file" || row.value("kind","")=="app")) return true;
    }
    return false;
}
HWND shell(Context& c,bool preview=false) {
    for(HWND h=nullptr;(h=FindWindowExW(nullptr,h,L"Zed::Window",nullptr));) {
        if(!belongs(h,c.shell_pid) || !IsWindowVisible(h)) continue;
        wchar_t title[256]{};
        GetWindowTextW(h,title,256);
        if(IsIconic(h)) continue;
        std::wstring_view label(title);
        if(!label.starts_with(L"Co-op Tools · ")) continue;
        label.remove_prefix(std::wstring_view(L"Co-op Tools · ").size());
        if(preview ? (label==L"空格预览" || label==L"空格极速预览" || label==L"QuickLook" ||
                      label==L"Space Preview" || label==L"Quick Look")
                   : (label==L"全盘秒搜" || label==L"全局秒搜" || label==L"Quick Search" || label==L"Search")) return h;
    }
    return nullptr;
}
struct Query {
    Context& c;
    HWND h{};
    const char* stage="prepare";
    ~Query() {
        close_window(h,c.shell_pid);
        if(auto remaining=shell(c)) close_window(remaining,c.shell_pid);
    }
    bool open(const std::wstring& text) {
        if(!input_desktop()) return false;
        if(auto old=shell(c,true)) close_window(old,c.shell_pid);
        if(auto old=shell(c)) close_window(old,c.shell_pid);
        if(shell(c) || shell(c,true)) return false;
        // Earlier subtests can leave the foreground empty. Restore a real
        // verifier-owned target before Alt+Space and grant focus to this shell only.
        stage="owner focus";
        SetForegroundWindow(c.target);
        if(!until(800,[&]{return GetForegroundWindow()==c.target;})) return false;
        stage="Alt+Space";
        if(!chord({VK_MENU,VK_SPACE})) return false;
        // ASFW grants expire on the next input. Yield from the original
        // foreground process once all four hotkey edges have been submitted.
        if(GetForegroundWindow()==c.target && !AllowSetForegroundWindow(c.shell_pid)) {
            stage="foreground grant denied";
            return false;
        }
        stage="search focus";
        if(!until(3000,[&]{
            GUITHREADINFO info{sizeof(info)};
            return (h=shell(c)) && GetForegroundWindow()==h &&
                GetGUIThreadInfo(GetWindowThreadProcessId(h,nullptr),&info) && info.hwndFocus==h;
        })) return false;
        stage="select all";
        if(GetForegroundWindow()!=h || !chord({VK_CONTROL,'A'})) return false;
        stage="type";
        for(auto letter:text) {
            if(GetForegroundWindow()!=h || !input_desktop()) return false;
            INPUT pair[2]{};
            pair[0].type=INPUT_KEYBOARD;
            pair[0].ki.wScan=letter;
            pair[0].ki.dwFlags=KEYEVENTF_UNICODE;
            pair[1]=pair[0];
            pair[1].ki.dwFlags|=KEYEVENTF_KEYUP;
            if(sendFixtureInput(2,pair,sizeof(INPUT))!=2) return false;
            pump(12);
        }
        // Wait for asynchronous result expansion, not just the compact input.
        stage="expand";
        if(!until(3000,[&]{return active();})) return false;
        pump(1100);
        stage="results";
        return active();
    }
    bool active() const {
        RECT r{};
        return h && GetForegroundWindow()==h && shell(c)==h && GetWindowRect(h,&r) &&
            r.bottom-r.top>MulDiv(95,GetDpiForWindow(h),96);
    }
    double hide() {
        RECT r{};
        if(!active() || !GetWindowRect(h,&r)) return -1;
        auto measure=[&](int x,int y){
            auto t=Clock::now();
            if(click(x,y) && until(500,[&]{return !IsWindowVisible(h);})) return elapsed(t);
            return -1.0;
        };
        for(int x=c.rect.left+10;x<c.rect.right;x+=40) for(int y=c.rect.top+10;y<c.rect.bottom;y+=40) {
            if(PtInRect(&r,{x,y}) || WindowFromPoint({x,y})!=c.target) continue;
            return measure(x,y);
        }
        // On small displays the search panel can cover the entire checkerboard.
        if(PtInRect(&r,{20,20})) return -1;
        HWND blank=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,L"STATIC",L"",WS_POPUP|SS_NOTIFY,
            4,4,32,32,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!blank) return -1;
        std::unique_ptr<HWND__,decltype(&DestroyWindow)> guard(blank,DestroyWindow);
        ShowWindow(blank,SW_SHOWNOACTIVATE);
        pump(80);
        return active() && WindowFromPoint({20,20})==blank?measure(20,20):-1;
    }
};
bool unique(Context& c,const fs::path& p,const char* op) {
    auto rows=search(c,{{"op",op},{"query",name(p.filename())},{"limit",60}});
    return rows.size()==1 && match(rows,p);
}
std::string source_code() {
    std::string code;
    for(int i=0;i<64;++i) code+="constexpr int marker"+std::to_string(i)+" = 0x2385C1;\r\n";
    return code;
}
bool copied_source(const Fixtures& f,HWND preview) {
    if(GetForegroundWindow()!=preview || !clipboard::unchanged() || !chord({VK_CONTROL,'C'}) ||
       !until(1700,[]{return GetClipboardSequenceNumber()!=clipboard::sequence;}) || !clipboard::lock()) return false;
    struct Release {~Release(){CloseClipboard();}} release;
    HWND owner=GetClipboardOwner();
    if(!clipboard::armed || (owner && !belongs(owner,f.c.shell_pid)) ||
       GetClipboardSequenceNumber()==clipboard::sequence) return false;
    if(!owner) {
        SetLastError(ERROR_SUCCESS);
        for(UINT fmt=EnumClipboardFormats(0);fmt;fmt=EnumClipboardFormats(fmt))
            if(fmt!=CF_UNICODETEXT && fmt!=CF_TEXT && fmt!=CF_OEMTEXT && fmt!=CF_LOCALE) return false;
        if(GetLastError()!=ERROR_SUCCESS) return false;
    }
    auto text=GetClipboardData(CF_UNICODETEXT);
    if(!text || GlobalSize(text)>65536) return false;
    auto p=static_cast<const wchar_t*>(GlobalLock(text));
    if(!p) return false;
    auto size=GlobalSize(text)/sizeof(wchar_t);
    auto length=wcsnlen_s(p,size);
    bool exact=length<size && utf8(std::wstring_view(p,length))==source_code();
    GlobalUnlock(text);
    if(!exact) return false;
    if(owner) return adopt_clipboard(owner);
    if(GetClipboardOwner()) return false;
    clipboard::owner=nullptr;
    clipboard::sequence=GetClipboardSequenceNumber();
    return clipboard::sequence!=0;
}
}
void prepare_search(Fixtures& f) {
    wchar_t exe[32768]{};
    DWORD n=GetModuleFileNameW(nullptr,exe,32768);
    if(!n || n>=32768 || !CopyFileW(exe,f.executable.c_str(),TRUE) || !write_new(f.source,source_code()))
        throw std::runtime_error("search fixture creation failed");
    prepare_documents(f);
}
Result file_search(Fixtures& f) {
    const bool indexed=unique(f.c,f.source,"files");
    J detail={{"fixture_indexed",indexed}};
    int hits=0;
    for(auto drive:std::wstring(L"CDEF*")) {
        auto p=drive==L'*'?f.source:sample(drive);
        auto t=Clock::now();
        bool hit=false;
        if(!p.empty()) {
            auto file=own(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
                                      nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            t=Clock::now();
            auto rows=search(f.c,{{"op","files"},{"query",name(p.filename())},{"limit",200}});
            hit=file && match(rows,p) && fs::is_regular_file(p);
        }
        detail[std::string(1,char(drive))]={{"found",hit},{"sample",!p.empty()},{"ms",elapsed(t)}};
        hits+=hit;
    }
    Query query{f.c};
    double ms=query.open(f.source.filename().wstring())?query.hide():-1;
    detail["hide_ms"]=ms;
    detail["stage"]=query.stage;
    detail["hits"]=hits;
    return {indexed && hits==5 && ms>=0 && ms<50,detail.dump()};
}
Result launcher(Fixtures& f) {
    const auto& target=f.executable;
    auto locked=own(CreateFileW(target.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr));
    if(!locked || !until(4500,[&]{return unique(f.c,target,"launcher");}))
        return {false,"launcher lacks unique fixture result"};
    Query query{f.c};
    auto files=search(f.c,{{"op","files"},{"query",name(target.filename())},{"limit",60}});
    if(!files.is_array() || (!files.empty() && (files.size()!=1 || !match(files,target))) ||
        !query.open(target.filename().wstring()) || !unique(f.c,target,"launcher") ||
        !query.active() || !key(VK_RETURN))
        return {false,J{{"stage",query.stage},{"file_count",files.size()},{"active",query.active()}}.dump()};
    auto child=own(nullptr);
    DWORD pid{};
    until(3500,[&]{
        auto snap=own(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
        PROCESSENTRY32W entry{};
        entry.dwSize=sizeof(entry);
        if(!snap || !Process32FirstW(snap.get(),&entry)) return false;
        do {
            if(_wcsicmp(entry.szExeFile,target.filename().c_str())) continue;
            auto h=own(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,entry.th32ProcessID));
            wchar_t path[32768]{};
            DWORD length=32768;
            if(h && QueryFullProcessImageNameW(h.get(),0,path,&length) && !_wcsicmp(path,target.c_str()) &&
               WaitForSingleObject(h.get(),0)==WAIT_TIMEOUT) {
                pid=entry.th32ProcessID;
                child=std::move(h);
                return true;
            }
        } while(Process32NextW(snap.get(),&entry));
        return false;
    });
    DWORD code=1;
    bool exited=child && until(6500,[&]{return WaitForSingleObject(child.get(),0)==WAIT_OBJECT_0;})
                      && GetExitCodeProcess(child.get(),&code) && !code;
    return {exited,J{{"pid",pid},{"clean_exit",exited}}.dump()};
}
Result quicklook(Fixtures& f) {
    Query query{f.c};
    if(!fs::is_regular_file(f.source) || !unique(f.c,f.source,"files") ||
       !query.open(f.source.filename().wstring()) || !key(VK_DOWN)) return {false,std::string("selection: ")+query.stage};
    pump(100);
    HWND preview{};
    if(!query.active() || !key(VK_SPACE) || !until(2500,[&]{return (preview=shell(f.c,true))!=nullptr;}))
        return {false,"Space did not open preview"};
    pump(400);
    RECT r{};
    int light=0,contrast=0;
    HDC dc=GetDC(nullptr);
    HDC copy=dc?CreateCompatibleDC(dc):nullptr;
    HBITMAP frame{};
    HGDIOBJ old{};
    if(copy && GetForegroundWindow()==preview && GetWindowRect(preview,&r)) {
        frame=CreateCompatibleBitmap(dc,r.right-r.left,r.bottom-r.top);
        if(frame) old=SelectObject(copy,frame);
    }
    // Read a single composited frame, retaining the same hit tests and grid.
    if(old && BitBlt(copy,0,0,r.right-r.left,r.bottom-r.top,dc,r.left,r.top,SRCCOPY) && GdiFlush()) {
        COLORREF first=CLR_INVALID;
        for(int y=r.top+85;y<r.bottom-40;y+=5) for(int x=r.left+25;x<r.right-25;x+=5) {
            if(WindowFromPoint({x,y})!=preview) continue;
            auto color=GetPixel(copy,x-r.left,y-r.top);
            if(color==CLR_INVALID) continue;
            if(first==CLR_INVALID) first=color;
            if(color) ++light;
            if(std::abs(int(GetGValue(first))-int(GetGValue(color)))>45) ++contrast;
        }
    }
    if(old) SelectObject(copy,old);
    if(frame) DeleteObject(frame);
    if(copy) DeleteDC(copy);
    if(dc) ReleaseDC(nullptr,dc);
    bool source=copied_source(f,preview);
    auto t=Clock::now();
    HWND fg=GetForegroundWindow();
    bool hidden=(fg==query.h || fg==preview) && IsWindowVisible(preview) && key(VK_SPACE) &&
        until(750,[&]{return !IsWindowVisible(preview);});
    double ms=elapsed(t);
    close_window(preview,f.c.shell_pid);
    return {source && light>100 && contrast>20 && hidden && ms<50,
            J{{"source",source},{"nonblack",light},{"contrast",contrast},{"hidden",hidden},{"ms",ms}}.dump()};
}
}
