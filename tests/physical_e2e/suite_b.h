// Purpose: B01-B15 external verification helpers.
// Entry: physical::suite_b.
// Scope: release binaries and disposable verifier fixtures.
// Thread: foreground controller, bounded local IPC.
// Ownership: callers own windows and test files.
// Failure: incomplete evidence always fails the corresponding case.
#pragma once
#include "physical.h"
#include <objbase.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <memory>
#include <fstream>
#include <algorithm>
namespace physical::first {
namespace fs=std::filesystem;
using J=nlohmann::json;
using Clock=std::chrono::steady_clock;
using Handle=std::unique_ptr<void,decltype(&CloseHandle)>;
inline Handle own(HANDLE h) { return Handle(h==INVALID_HANDLE_VALUE?nullptr:h,CloseHandle); }
inline std::string name(const fs::path& file) { return utf8(file.native()); }
inline double elapsed(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
template<class F> bool until(int ms,F predicate) {
    auto start=Clock::now();
    do {
        if(predicate()) return true;
        pump(2);
    } while(elapsed(start)<ms);
    return predicate();
}
inline bool belongs(HWND h,DWORD pid) {
    DWORD actual{};
    return h && GetWindowThreadProcessId(h,&actual) && pid && actual==pid;
}
inline void close_window(HWND h,DWORD pid) {
    if(belongs(h,pid)) {
        PostMessageW(h,WM_CLOSE,0,0);
        until(750,[&]{return !IsWindowVisible(h);});
    }
}
inline std::string guid() {
    GUID id{};
    wchar_t text[48]{};
    if(FAILED(CoCreateGuid(&id)) || StringFromGUID2(id,text,48)!=39) throw std::runtime_error("GUID");
    return utf8(std::wstring_view(text+1,36));
}
inline bool write_new(const fs::path& path,std::string_view body) {
    auto file=own(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,0,nullptr));
    DWORD n{};
    return file && WriteFile(file.get(),body.data(),DWORD(body.size()),&n,nullptr) && n==body.size();
}
struct Result {
    bool pass{};
    std::string detail;
};
struct Fixtures {
    Context& c;
    std::string token=c.fixtureToken;
    fs::path source=c.work/("probe-"+token+".cpp");
    fs::path executable=c.work/("fxe2e-"+token+".exe");
};
void prepare_search(Fixtures&);
void await_search(Fixtures&,bool burst);
void prepare_documents(Fixtures&);
struct CaseGuard {
    Context& c;
    Result& result;
    bool ready() const;
    ~CaseGuard() noexcept;
};
Result file_search(Fixtures&);
Result content(Fixtures&);
Result launcher(Fixtures&);
Result dialog(Fixtures&);
Result quicklook(Fixtures&);
Result mcp(Fixtures&);
Result snip(Fixtures&);
Result annotation(Fixtures&);
Result scroll(Fixtures&);
Result pin(Fixtures&);
Result groups(Fixtures&);
Result ocr(Fixtures&);
Result translate(Fixtures&);
Result recorder(Fixtures&);
Result zoom(Fixtures&);
bool summon(Context&,WORD,std::string);
J search(Context&,const J&,Clock::time_point deadline=Clock::time_point::max());
struct Raster {
    UINT w{},h{};
    std::vector<DWORD> pixels;
    DWORD at(UINT x,UINT y) const { return pixels.at(size_t(y)*w+x)&0xffffff; }
};
Raster read_png(const fs::path&);
bool save_png(const fs::path&,const Raster&);
inline bool topmost(HWND h) {
    return h && IsWindowVisible(h) && (GetWindowLongPtrW(h,GWL_EXSTYLE)&WS_EX_TOPMOST);
}
inline bool uncovered(HWND h,const RECT& r) {
    if(!input_desktop() || !topmost(h) || IsIconic(h)) return false;
    for(HWND w=GetWindow(h,GW_HWNDPREV);w;w=GetWindow(w,GW_HWNDPREV)) {
        RECT q{},cut{};
        if(IsWindowVisible(w) && !IsIconic(w) && GetWindowRect(w,&q) && IntersectRect(&cut,&r,&q)) return false;
    }
    return true;
}
}
