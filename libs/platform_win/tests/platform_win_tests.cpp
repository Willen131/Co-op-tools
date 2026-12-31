// Purpose: Exercise IPC security, frame pacing, input and DComp
// Layer: L1 test
// Thread: Main and clock worker
// Ownership: Only a hidden test window, private pipe and synthetic events
// Entry: main
// Contract: No global hooks or device resets

#include <coop/platform_win.h>
#include "../src/paste_detail.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

using namespace coop::platform_win;
#define CHECK(test) do { if (!(test)) { std::fprintf(stderr,"line %d: %s (Win32 %lu)\n",__LINE__,#test,GetLastError()); return 1; } } while (false)

namespace {
struct MockInput {
    static inline UINT limit = 256, count{}, calls{};
    static inline bool block_cleanup{};
    static inline INPUT events[256]{};
    static UINT WINAPI send(UINT n, INPUT* data, int size) noexcept {
        ++calls;
        if (size != sizeof(INPUT) || n > 256) return 0;
        count = n;
        for (UINT i=0; i<n; ++i) events[i] = data[i];
        if (block_cleanup && calls == 2) return 0;
        return n < limit ? n : limit;
    }
};

int test_ledger() {
    HeldKeyLedger ledger;
    ledger.MarkDown(256);
    ledger.MarkUp(UINT_MAX);
    CHECK(!ledger.IsHeld(256));
    CHECK(ledger.ReleaseAllHeldKeys(MockInput::send) && !MockInput::calls);
    for (UINT vk=0; vk<256; ++vk) {
        CHECK(!ledger.IsHeld(vk));
        ledger.MarkDown(vk);
        ledger.MarkDown(vk);
        CHECK(ledger.IsHeld(vk));
    }
    CHECK(ledger.ReleaseAllHeldKeys(MockInput::send,123));
    CHECK(MockInput::count == 256 && MockInput::calls == 1);
    for (UINT vk=0; vk<256; ++vk) {
        CHECK(!ledger.IsHeld(vk));
        const auto& e = MockInput::events[vk];
        if (vk == VK_LBUTTON || vk == VK_RBUTTON || (vk >= VK_MBUTTON && vk <= VK_XBUTTON2)) {
            CHECK(e.type == INPUT_MOUSE && e.mi.dwExtraInfo == 123);
            if (vk == VK_XBUTTON2) CHECK(e.mi.dwFlags == MOUSEEVENTF_XUP && e.mi.mouseData == XBUTTON2);
        } else {
            CHECK(e.type == INPUT_KEYBOARD && e.ki.wVk == vk && e.ki.dwExtraInfo == 123);
            CHECK(e.ki.dwFlags & KEYEVENTF_KEYUP);
            if (vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_LWIN || (vk >= VK_LEFT && vk <= VK_DOWN))
                CHECK(e.ki.dwFlags & KEYEVENTF_EXTENDEDKEY);
        }
    }
    ledger.MarkDown(VK_CAPITAL);
    ledger.MarkUp(VK_CAPITAL);
    ledger.MarkDown(VK_LEFT);
    ledger.MarkDown(VK_RMENU);
    MockInput::limit = 0;
    CHECK(!ledger.ReleaseAllHeldKeys(nullptr));
    CHECK(ledger.IsHeld(VK_LEFT) && ledger.IsHeld(VK_RMENU));
    CHECK(!ledger.ReleaseAllHeldKeys(MockInput::send));
    CHECK(ledger.IsHeld(VK_LEFT) && ledger.IsHeld(VK_RMENU) && !ledger.IsHeld(VK_CAPITAL));
    MockInput::limit = 1;
    CHECK(!ledger.ReleaseAllHeldKeys(MockInput::send));
    CHECK(!ledger.IsHeld(VK_LEFT) && ledger.IsHeld(VK_RMENU));
    CHECK(ledger.ReleaseAllHeldKeys(MockInput::send) && !ledger.IsHeld(VK_RMENU));
    CHECK(ledger.ReleaseAllHeldKeys(MockInput::send) && MockInput::calls == 4);
    return 0;
}

int test_paste() {
    CHECK(ClassifyPasteShortcut(L"CASCADIA_HOSTING_WINDOW_CLASS") == PasteShortcut::CtrlShiftV);
    CHECK(ClassifyPasteShortcut(L"cascadia_hosting_window_class") == PasteShortcut::CtrlShiftV);
    CHECK(ClassifyPasteShortcut(L"ConsoleWindowClass") == PasteShortcut::ShiftInsert);
    CHECK(ClassifyPasteShortcut(L"MinTTY") == PasteShortcut::ShiftInsert);
    CHECK(ClassifyPasteShortcut(L"PuTTY") == PasteShortcut::ShiftInsert);
    CHECK(ClassifyPasteShortcut(L"Edit") == PasteShortcut::CtrlV);
    CHECK(ClassifyPasteShortcut(L"mintty-preview") == PasteShortcut::CtrlV);
    CHECK(ClassifyPasteShortcut({}) == PasteShortcut::CtrlV);
    HeldKeyLedger owned;
    CHECK(!RestoreFocusAndSettle({}) && !SendPasteShortcut({},owned));
    CHECK(!detail::SendChord(PasteShortcut::CtrlV,owned,0,nullptr));
    DWORD selStart{}, selEnd{};
    FocusSnapshot nullFocus{};
    wcscpy_s(nullFocus.focus_class, L"Edit");
    CHECK(!detail::ReadSelection(nullFocus, selStart, selEnd));
    MockInput::limit = 256;
    for (const auto shortcut : {PasteShortcut::CtrlV,PasteShortcut::CtrlShiftV,PasteShortcut::ShiftInsert}) {
        CHECK(detail::SendChord(shortcut,owned,42,MockInput::send));
        const auto n = MockInput::count;
        const bool insert = shortcut == PasteShortcut::ShiftInsert;
        CHECK(n == (shortcut == PasteShortcut::CtrlShiftV ? 6u : 4u));
        CHECK(MockInput::events[0].ki.wVk == (insert ? VK_LSHIFT : VK_LCONTROL));
        if (n == 6) CHECK(MockInput::events[1].ki.wVk == VK_LSHIFT);
        CHECK(MockInput::events[n/2-1].ki.wVk == (insert ? VK_INSERT : 'V'));
        for (UINT i=0; i<n/2; ++i) {
            const auto& down = MockInput::events[i].ki;
            const auto& up = MockInput::events[n-1-i].ki;
            CHECK(down.dwExtraInfo == 42 && up.dwExtraInfo == 42 && down.wVk == up.wVk);
            CHECK(down.wScan == up.wScan);
            CHECK(down.wScan == static_cast<WORD>(MapVirtualKeyW(down.wVk, MAPVK_VK_TO_VSC)));
            CHECK(down.dwFlags == (down.wVk == VK_INSERT ? KEYEVENTF_EXTENDEDKEY : 0u));
            CHECK(up.dwFlags == (down.dwFlags | KEYEVENTF_KEYUP));
        }
    }
    for (UINT prefix=0; prefix<6; ++prefix) {
        MockInput::calls = 0;
        MockInput::limit = prefix;
        MockInput::block_cleanup = true;
        CHECK(!detail::SendChord(PasteShortcut::CtrlShiftV,owned,0,MockInput::send));
        const UINT held = prefix <= 3 ? prefix : 6-prefix;
        CHECK(owned.IsHeld(VK_LCONTROL) == (held >= 1));
        CHECK(owned.IsHeld(VK_LSHIFT) == (held >= 2));
        CHECK(owned.IsHeld('V') == (held == 3));
        MockInput::block_cleanup = false;
        MockInput::limit = 256;
        CHECK(owned.ReleaseAllHeldKeys(MockInput::send));
    }
    return 0;
}
}

struct ClockProbe {
    UniqueHandle entered{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    UniqueHandle resume{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    UniqueHandle done{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    std::atomic_uint calls{};
    VSyncClock* clock{};
    static void tick(void* data) noexcept {
        auto& p = *static_cast<ClockProbe*>(data);
        if (++p.calls==1) {
            SetEvent(p.entered.get());
            WaitForSingleObject(p.resume.get(),3000);
        }
        SetEvent(p.done.get());
    }
};

int test_clock() {
    ClockProbe p;
    UniqueHandle started(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    UniqueHandle finished(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    {
        VSyncClock clock(ClockProbe::tick,&p);
        for (int i=0; i<32; ++i) clock.cancel();
        CHECK(WaitForSingleObject(p.entered.get(),100)==WAIT_TIMEOUT && p.calls==0);
        clock.request();
        CHECK(WaitForSingleObject(p.entered.get(),3000)==WAIT_OBJECT_0);
        clock.request();
        std::jthread cancel([&] {
            SetEvent(started.get());
            clock.cancel();
            SetEvent(finished.get());
        });
        CHECK(WaitForSingleObject(started.get(),3000)==WAIT_OBJECT_0);
        const auto before_resume = WaitForSingleObject(finished.get(),60);
        SetEvent(p.resume.get());
        CHECK(before_resume==WAIT_TIMEOUT);
        CHECK(WaitForSingleObject(finished.get(),3000)==WAIT_OBJECT_0);
        CHECK(WaitForSingleObject(p.done.get(),0)==WAIT_OBJECT_0);
        CHECK(WaitForSingleObject(p.entered.get(),80)==WAIT_TIMEOUT && p.calls==1);
        clock.request();
        CHECK(WaitForSingleObject(p.done.get(),3000)==WAIT_OBJECT_0);
        CHECK(WaitForSingleObject(p.done.get(),60)==WAIT_TIMEOUT && p.calls==2);
    }
    ClockProbe closing;
    {
        auto clock = std::make_unique<VSyncClock>(ClockProbe::tick,&closing);
        clock->request();
        CHECK(WaitForSingleObject(closing.entered.get(),3000)==WAIT_OBJECT_0);
        clock->request();
        std::jthread destroy([&] {
            SetEvent(started.get());
            clock.reset();
            SetEvent(finished.get());
        });
        CHECK(WaitForSingleObject(started.get(),3000)==WAIT_OBJECT_0);
        const auto before_resume = WaitForSingleObject(finished.get(),60);
        SetEvent(closing.resume.get());
        CHECK(before_resume==WAIT_TIMEOUT);
        CHECK(WaitForSingleObject(finished.get(),3000)==WAIT_OBJECT_0 && closing.calls==1);
    }
    ClockProbe self;
    self.clock = new VSyncClock([](void* data) noexcept {
        auto& s = *static_cast<ClockProbe*>(data);
        s.clock->request();
        s.clock->cancel();
        delete s.clock;
        SetEvent(s.done.get());
    },&self);
    self.clock->request();
    CHECK(WaitForSingleObject(self.done.get(),3000)==WAIT_OBJECT_0);
    return 0;
}

int main() {
    CHECK(test_ledger()==0);
    CHECK(test_paste()==0);
    CHECK(TrimDxgiDevice(nullptr)==E_POINTER);
    const auto endpoint = L"test."+std::to_wstring(GetCurrentProcessId());
    CHECK(!create_user_pipe(L"..\\bad"));
    CHECK(!create_user_pipe(L"") && !create_user_pipe(L"a/b") && !create_user_pipe(L"a:b"));
    CHECK(!create_user_pipe(std::wstring(201, L'x')) && !open_user_pipe(std::wstring_view(L"a\0b", 3)));
    auto server = create_user_pipe(endpoint,false);
    CHECK(server && !create_user_pipe(endpoint,false));
    DWORD sd_bytes{};
    CHECK(!GetKernelObjectSecurity(server.value().get(),
        DACL_SECURITY_INFORMATION | OWNER_SECURITY_INFORMATION,nullptr,0,&sd_bytes) &&
        GetLastError()==ERROR_INSUFFICIENT_BUFFER && sd_bytes>0);
    std::vector<std::byte> sd_buf(sd_bytes);
    CHECK(GetKernelObjectSecurity(server.value().get(),
        DACL_SECURITY_INFORMATION | OWNER_SECURITY_INFORMATION,sd_buf.data(),sd_bytes,&sd_bytes));
    BOOL dacl_present{}, dacl_defaulted{};
    PACL acl{};
    CHECK(GetSecurityDescriptorDacl(sd_buf.data(),&dacl_present,&acl,&dacl_defaulted));
    CHECK(dacl_present && acl && acl->AceCount==1);
    void* ace{};
    CHECK(GetAce(acl,0,&ace));
    auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
    CHECK(allowed->Header.AceType==ACCESS_ALLOWED_ACE_TYPE);
    CHECK((allowed->Mask & (WRITE_DAC | WRITE_OWNER | DELETE)) == 0);
    CHECK((allowed->Mask & (FILE_GENERIC_READ | FILE_GENERIC_WRITE)) == (FILE_GENERIC_READ | FILE_GENERIC_WRITE));
    alignas(TOKEN_USER) BYTE token[sizeof(TOKEN_USER)+SECURITY_MAX_SID_SIZE]{};
    DWORD size{};
    CHECK(GetTokenInformation(GetCurrentProcessToken(),TokenUser,token,sizeof(token),&size));
    const PSID self = reinterpret_cast<TOKEN_USER*>(token)->User.Sid;
    CHECK(EqualSid(&allowed->SidStart,self));
    PSID owner{};
    BOOL owner_defaulted{};
    CHECK(GetSecurityDescriptorOwner(sd_buf.data(),&owner,&owner_defaulted) && owner && EqualSid(owner,self));
    auto client = open_user_pipe(endpoint,false);
    CHECK(client);
    CHECK(ConnectNamedPipe(server.value().get(),nullptr) || GetLastError()==ERROR_PIPE_CONNECTED);
    DWORD sent{}, received{};
    char bytes[4]{};
    CHECK(WriteFile(client.value().get(),"test",4,&sent,nullptr) && sent==4);
    CHECK(ReadFile(server.value().get(),bytes,4,&received,nullptr) && received==4);
    CHECK(std::string_view(bytes,4)=="test");
    {
        std::atomic_bool connected{false};
        std::jthread release([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            client.value().reset();
            DisconnectNamedPipe(server.value().get());
            connected.store(
                ConnectNamedPipe(server.value().get(),nullptr) || GetLastError()==ERROR_PIPE_CONNECTED,
                std::memory_order_release);
        });
        auto retried = open_user_pipe(endpoint,false);
        CHECK(retried);
        release.join();
        CHECK(connected.load(std::memory_order_acquire));
    }

    HookBus bus;
    InputEvent e{};
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    constexpr unsigned count = 1000000;
    for (unsigned i=0;i<count;++i) {
        CHECK(bus.publish({WM_MOUSEMOVE,i}));
        CHECK(bus.read(e) && e.time==i);
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
    std::printf("synthetic input enqueue + dequeue %.2f ns mean\n",static_cast<double>(ns)/count);
    CHECK(!bus.dropped() && ns/count < 150000);
    HeldKeyLedger mapped;
    constexpr unsigned samples = 1000;
    std::array<long long,samples> costs{};
    const auto epoch = Clock::now();
    for (unsigned i=0; i<samples; ++i) {
        std::this_thread::sleep_until(epoch + std::chrono::milliseconds(i));
        const auto begin = Clock::now();
        const bool down = i%2 == 0;
        const DWORD message = down ? WM_KEYDOWN : WM_KEYUP;
        if (down) mapped.MarkDown(VK_LEFT);
        else mapped.MarkUp(VK_LEFT);
        CHECK(bus.publish({message,i,LLKHF_EXTENDED,VK_LEFT}));
        costs[i] = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-begin).count();
        CHECK(bus.read(e) && e.time==i && e.vk==VK_LEFT && e.message==message);
    }
    CHECK(!mapped.IsHeld(VK_LEFT) && !bus.dropped());
    std::sort(costs.begin(),costs.end());
    std::printf("synthetic 1 kHz ledger + publish p50 %lld p99 %lld max %lld ns\n",
        costs[samples/2],costs[samples*99/100],costs.back());
    CHECK(costs[samples*99/100] < 150000);
    for (int i=0;i<4096;++i) CHECK(bus.publish(e));
    CHECK(!bus.publish(e) && bus.dropped()==1);

    UniqueHandle signal(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    {
        VSyncClock clock([](void* event) noexcept { SetEvent(event); },signal.get());
        CHECK(WaitForSingleObject(signal.get(),60)==WAIT_TIMEOUT);
        clock.request();
        CHECK(WaitForSingleObject(signal.get(),3000)==WAIT_OBJECT_0);
        CHECK(WaitForSingleObject(signal.get(),60)==WAIT_TIMEOUT);
        clock.cancel();
    }
    CHECK(test_clock()==0);
    CHECK(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)));
    {
        ComPtr<ID3D11Device> device;
        CHECK(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,
            D3D11_SDK_VERSION,device.GetAddressOf(),nullptr,nullptr)));
        CHECK(TrimDxgiDevice(device.Get()) == S_OK);
    }
    HWND window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP,L"STATIC",L"CoopTools.Test",
        WS_OVERLAPPEDWINDOW,0,0,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(window);
    {
        FocusSnapshot edit{};
        edit.focus = CreateWindowExW(0,L"EDIT",L"abcdef",WS_CHILD,0,0,60,20,
                                     window,nullptr,GetModuleHandleW(nullptr),nullptr);
        CHECK(edit.focus && GetClassNameW(edit.focus,edit.focus_class,256));
        edit.focus_thread = GetCurrentThreadId();
        SendMessageW(edit.focus,EM_SETSEL,1,4);
        DWORD startPos{}, endPos{};
        CHECK(detail::ReadSelection(edit,startPos,endPos) && startPos==1 && endPos==4);
        DestroyWindow(edit.focus);
    }
    {
        const auto mica = apply_mica(window,false);
        std::printf("mica HRESULT %08lX\n",static_cast<unsigned long>(mica));
        CompositionHost host(window);
        const auto paint = [](ID2D1DeviceContext5* dc,IDWriteFactory* text,std::uint64_t,void*) noexcept {
            if (!text) std::abort();
            dc->Clear(D2D1::ColorF(0.2f,0.3f,0.4f,0.8f));
        };
        CHECK(host.render(0,0,96,paint,nullptr)==S_FALSE);
        CHECK(FAILED(host.render(UINT_MAX,64,96,paint,nullptr)) && !host.generation());
        auto hr = host.render(64,64,96,paint,nullptr);
        std::printf("render HRESULT %08lX\n",static_cast<unsigned long>(hr));
        CHECK(SUCCEEDED(hr) && host.generation()==1);
        CHECK(SUCCEEDED(host.render(64,64,96,paint,nullptr)) && host.generation()==1);
        host.invalidate();
        CHECK(SUCCEEDED(host.render(64,64,96,paint,nullptr)) && host.generation()==2);
        CHECK(SUCCEEDED(host.render(80,80,120,paint,nullptr)) && host.generation()==3);
        float observed_dpi = 0.0f;
        const auto check_dpi = [](ID2D1DeviceContext5* dc,IDWriteFactory*,std::uint64_t,void* out) noexcept {
            float x{}, y{};
            dc->GetDpi(&x,&y);
            *static_cast<float*>(out) = (x == y) ? x : 0.0f;
            dc->Clear(D2D1::ColorF(0.2f,0.3f,0.4f,0.8f));
        };
        CHECK(SUCCEEDED(host.render(80,80,144,check_dpi,&observed_dpi)) && host.generation()==3 && observed_dpi==144.0f);
        host.trim();
        CHECK(SUCCEEDED(host.render(80,80,120,paint,nullptr)) && host.generation()==3);
        struct Reentry { CompositionHost& host; CompositionHost::Draw paint; HRESULT nested{}; int calls{}; };
        Reentry state{host,paint};
        const auto reenter = [](ID2D1DeviceContext5* dc,IDWriteFactory*,std::uint64_t,void* data) noexcept {
            auto& s = *static_cast<Reentry*>(data);
            if (++s.calls==1) {
                s.nested = s.host.render(64,64,96,s.paint,nullptr);
                s.host.invalidate();
            }
            dc->Clear();
        };
        CHECK(SUCCEEDED(host.render(80,80,120,reenter,&state)));
        CHECK(state.nested==D2DERR_WRONG_STATE && state.calls==2 && host.generation()==4);
        const auto fail_draw = [](ID2D1DeviceContext5* dc,IDWriteFactory*,std::uint64_t,void*) noexcept {
            dc->PopAxisAlignedClip();
        };
        CHECK(FAILED(host.render(80,80,120,fail_draw,nullptr)) && host.generation()==4);
        CHECK(SUCCEEDED(host.render(80,80,120,paint,nullptr)) && host.generation()==5);
        const auto invalidate = [](ID2D1DeviceContext5*,IDWriteFactory*,std::uint64_t,void* data) noexcept {
            static_cast<CompositionHost*>(data)->invalidate();
        };
        CHECK(host.render(80,80,120,invalidate,&host)==D2DERR_RECREATE_TARGET);
        CHECK(host.generation()==6);
        CHECK(SUCCEEDED(host.render(80,80,120,paint,nullptr)) && host.generation()==7);
    }
    DestroyWindow(window);
    CoUninitialize();
}
