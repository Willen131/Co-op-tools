// Purpose: drive one hundred F1 captures and measure host and shell resources.
// Entry: physical::suite_a.
// Scope: active checkerboard, actual overlay and open Win32 clipboard.
// Thread: foreground controller with bounded message pumping.
// Ownership: a successful transfer is tracked until final restoration.
// Failure: abort on unsafe focus, unexpected clipboard writes or missed evidence.
#include "checkerboard.h"
#include "clipboard_guard.h"
#include "handle_port_audit.h"
#include "release_session.h"
#include <nlohmann/json.hpp>
#include <iostream>

namespace physical {
namespace {
using namespace checker;
using Json=nlohmann::json;
constexpr auto overlay=L"CoopTools.CaptureSnip";
Json stats(Pixels p) {
    return {{"sampled",p.checked},{"wrong",p.wrong},{"black",p.black},{"centers_COLORREF",p.centers}};
}

void select(HWND w,RECT box) {
    POINT a{box.left+margin,box.top+margin}, b{box.right-margin-1,box.bottom-margin-1};
    require(GetForegroundWindow()==w && input_desktop() && !GetSystemMetrics(SM_SWAPBUTTON) &&
        !(GetAsyncKeyState(VK_LBUTTON)&0x8000) && WindowFromPoint(a)==w && WindowFromPoint(b)==w &&
        SetCursorPos(a.x,a.y),"selection focus");
    pump(25);
    INPUT action{};
    action.mi.dwFlags=MOUSEEVENTF_LEFTDOWN;
    require(GetForegroundWindow()==w && SendInput(1,&action,sizeof(action))==1,"selection start");
    action.mi.dwFlags=MOUSEEVENTF_LEFTUP;
    Sleep(25);
    bool moved=SetCursorPos(b.x,b.y)!=FALSE;
    Sleep(30);
    require(SendInput(1,&action,sizeof(action))==1 && moved,"selection end");
    pump(80);
}

bool formats() {
    auto png=RegisterClipboardFormatW(L"PNG");
    bool dib{};
    UINT current{};
    for (;;) {
        SetLastError(ERROR_SUCCESS);
        current=EnumClipboardFormats(current);
        if (!current) return GetLastError()==ERROR_SUCCESS && dib;
        if (current==CF_DIB) dib=true;
        else if (current!=CF_DIBV5 && current!=CF_BITMAP && current!=png) return false;
    }
}

void check_clipboard_close() {
    if (!CloseClipboard()) {
        const DWORD error=GetLastError();
        throw std::runtime_error("capture clipboard close failed, Win32="+std::to_string(error));
    }
}

Pixels copy(HWND w,Json& row) {
    require(clipboard::lock(),"capture clipboard busy before copy");
    const bool same=clipboard::sequence==GetClipboardSequenceNumber();
    const bool matches=clipboard::matches();
    check_clipboard_close();
    require(same,"capture clipboard sequence changed before copy");
    require(matches,"capture clipboard owner or guard changed before copy");
    require(input_desktop(),"capture desktop changed before copy");
    require(GetForegroundWindow()==w,"capture overlay lost foreground before copy");
    require(chord({VK_CONTROL,'C'}),"capture Ctrl+C dispatch failed");
    auto deadline=GetTickCount64()+5000;
    do {
        pump(5);
        // The owner can go away between WM_SHOWWINDOW and WM_NCDESTROY.
        // Wait for teardown before checking ownership and the full checkerboard.
        if (GetClipboardSequenceNumber()==clipboard::sequence || IsWindow(w)) continue;
        if (!OpenClipboard(clipboard::reader)) continue;
        auto owner=GetClipboardOwner();
        auto p=formats() && (!owner || owner==w) ? read_bitmap() : Pixels{};
        bool adopted=(p.ok() || owner==w) && adopt_clipboard(w);
        check_clipboard_close();
        row["dib"]=stats(p);
        require(adopted,"unverified clipboard source or bitmap mismatch");
        return p;
    } while (GetTickCount64()<deadline);
    throw std::runtime_error("overlay close or clipboard timeout");
}

bool capture(Context& c,Json& row) {
    require(input_desktop(),"capture desktop changed");
    // A listener can synchronously query this GUI thread while holding the
    // clipboard. Dispatch messages during contention, never retry a mismatch.
    const auto until=GetTickCount64()+1000;
    while(!OpenClipboard(c.target)) {
        require(GetTickCount64()<until,"capture clipboard busy");
        pump(5);
    }
    const bool same=clipboard::sequence==GetClipboardSequenceNumber();
    const bool matches=clipboard::matches();
    check_clipboard_close();
    require(same,"capture clipboard sequence changed");
    require(matches,"capture clipboard owner changed");
    require(!visible(c.host_pid,overlay),"previous capture overlay visible");
    SetForegroundWindow(c.target);
    pump(65);
    auto base=screen(c.rect,c.target);
    row["baseline"]=stats(base);
    require(base.ok() && GetForegroundWindow()==c.target && key(VK_F1),"checkerboard/F1");
    HWND w{};
    auto deadline=GetTickCount64()+4000;
    do {
        pump(5);
        w=visible(c.host_pid,overlay);
        if (w && GetForegroundWindow()==w) break;
    } while (GetTickCount64()<deadline);
    require(w!=nullptr,"capture overlay not visible");
    require(GetForegroundWindow()==w,"capture overlay not foreground");
    select(w,c.rect);
    auto actual=screen(c.rect,w);
    row["overlay"]=stats(actual);
    auto dib=copy(w,row);
    pump(150);
    return actual.ok() && dib.ok() && !visible(c.host_pid,overlay);
}
}

void suite_a(Context& c) {
    // DXGI workers are created on the first successive captures. COM/RPC
    // startup ports and idle workers retired up to 68 captures into the cold
    // run. Exercise a fixed warmup, checking every pixel and receipt, before
    // the 100 measured trials. Never select a baseline by its handle count.
    // r15b still initialized an IO completion port and USER object at
    // capture 264. Exercise three full cycles before measurement.
    // NVIDIA and COM/TSF lazy workers initialize ~300-308 s after the first
    // capture (not process start, which precedes wait_for_index by ~70 s).
    // Keep the capture pipeline continuously warm across both 300 captures and
    // 312 s from suite_a entry without an idle trim gap, then run 20 convergence
    // captures straight into A.1.
    auto shell=take(OpenProcess(SYNCHRONIZE,FALSE,c.shell_pid));
    const auto suiteStart=GetTickCount64();
    const auto ready=(suiteStart>c.shellObservedAt?suiteStart:c.shellObservedAt)+312000;
    constexpr int minWarmups=300, postReadyWarmups=20;
    int warmCount=0, postCount=0;
    bool reachedReady=false;
    ULONGLONG extensionStart=0;
    for(;;) {
        require(WaitForSingleObject(shell.get(),0)==WAIT_TIMEOUT && input_desktop() &&
            !c.inputFailed.load() && clipboard::unchanged(),"Shell warmup interrupted");
        const auto now=GetTickCount64();
        if(warmCount>=minWarmups) {
            if(!extensionStart) extensionStart=now;
            if(now>=ready) {
                reachedReady=true;
                if(postCount>=postReadyWarmups) break;
            }
        }
        Json warm;
        ++warmCount;
        if(reachedReady) ++postCount;
        try {
            require(capture(c,warm) && !c.inputFailed.load(),"F1 warmup pixel or input failure");
        } catch (...) {
            std::cerr<<"F1 warmup failed attempt="<<warmCount<<" samples="<<warm.dump()<<std::endl;
            throw;
        }
        if(warmCount%20==0) std::cerr<<"F1 warmup "<<warmCount<<" counts="<<Json(handle_sample(c.host_pid,c.shell_pid))<<std::endl;
    }
    std::cerr<<"Shell observed ms="<<GetTickCount64()-c.shellObservedAt
             <<" warmup_captures="<<warmCount<<" post_305_captures="<<postCount
             <<" warmup extension ms="<<(extensionStart?GetTickCount64()-extensionStart:0ull)<<std::endl;
    shell.reset();
    Sample baseline{}, sample{}, peak{}, previous{};
    Resources start{},end{};
    std::vector<HandleTypes> tail;
    std::array<bool,8> monotone{};
    monotone.fill(true);
    unsigned exact{};
    for (int i=1;i<=100;++i) {
        Json row={{"attempt",i}};
        try {
            bool ok=capture(c,row);
            HandleTypes types;
            Sections sections;
            sample=handle_sample(c.host_pid,c.shell_pid,&types,&sections);
            if(i==20) start={sample,types,sections};
            if(i==100) end={sample,types,sections};
            if(i>50) tail.push_back(types);
            row["sections"]=sections;
            row["host_types"]=types[0];
            row["shell_types"]=types[1];
            row["host_then_shell_kernel_gdi_user_alpc"]=sample;
            if(i%10==0) std::cerr<<"capture "<<i<<" counts="<<Json(sample).dump()<<std::endl;
            if (i==20) peak=baseline=sample;
            if (i>20) for (size_t n=0;n<sample.size();++n) {
                monotone[n]&=sample[n]>=previous[n];
                peak[n]=std::max(peak[n],sample[n]);
            }
            previous=sample;
            c.record("A."+std::to_string(i),ok,row.dump());
            exact+=ok;
        } catch (const std::exception& e) {
            row["error"]=e.what();
            c.record("A."+std::to_string(i),false,row.dump());
            throw;
        }
    }
    std::array<long long,8> net{};
    for (int i=0;i<8;++i) net[i]=static_cast<long long>(sample[i])-baseline[i];
    c.record("A",exact==100 && start.covers(end,tail),Json{{"exact",exact},{"delta_100_minus_20",net},
        {"peak_20_to_100",peak},{"nondecreasing_20_to_100",monotone}}.dump());
}
}
