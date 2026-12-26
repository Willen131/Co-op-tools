// Purpose: production denylist and CompositionHost device recovery
// Entry: st01 guard | device | focus <owned-home-HWND> <GPUI-PID>
// Scope: integrated static libraries, portable working directory
// Thread: calling STA
// Ownership: hidden render window, synthetic names only
// Failure: any unexpected result exits nonzero
#include <coop/platform_win.h>
#include <filesystem>
#include <cstdio>
#include <string_view>
#include <array>
#include <uiautomation.h>
#include <wrl/client.h>
#include <charconv>
#include <psapi.h>

namespace coop::dev_inspector {
bool protectedName(DWORD, std::wstring_view);
}
using coop::platform_win::CompositionHost;
#define VERIFY(x) do { if (!(x)) { std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #x); return 1; } } while (false)

int guard() {
    PSAPI_WORKING_SET_BLOCK basic{};
    PSAPI_WORKING_SET_EX_BLOCK extended{};
    basic.Shared=1;
    extended.Shared=1;
    SYSTEM_INFO sys{};
    GetSystemInfo(&sys);
    VERIFY(basic.Flags==0x100 && extended.Flags==0x8000 && sys.dwPageSize==4096);
    using coop::dev_inspector::protectedName;
    constexpr DWORD fake = 0xfffffff1;
    for (DWORD pid = 0; pid <= 4; ++pid) VERIFY(protectedName(pid, L"st01.exe"));
    VERIFY(protectedName(GetCurrentProcessId(), L"st01.exe"));
    constexpr std::array names{L"csrss", L"smss", L"wininit", L"winlogon", L"services",
                               L"lsass", L"svchost", L"dwm", L"explorer"};
    for (auto name : names) {
        VERIFY(protectedName(fake, name));
        VERIFY(protectedName(fake, std::wstring(L"C:\\synthetic\\") + name + L".EXE"));
    }
    VERIFY(!protectedName(fake, L"st01.exe"));
    std::printf(R"({"pid_0_4":true,"self":true,"protected_names":9,"negative_control":true,"shared":%llu,"shared_ex":%llu})",
                basic.Flags,extended.Flags);
    return 0;
}

int device(HWND hwnd) {
    CompositionHost host(hwnd);
    struct State { CompositionHost& host; unsigned draws{}; bool fault{}; } state{host};
    auto paint = [](ID2D1DeviceContext5* dc, IDWriteFactory*, std::uint64_t, void* data) noexcept {
        auto& s = *static_cast<State*>(data);
        ++s.draws;
        dc->Clear(D2D1::ColorF(0.125f,0.5f,0.75f,1.0f));
        if (s.fault) s.host.invalidate();
    };
    auto frame = [&] { return host.render(96,96,96,paint,&state); };
    VERIFY(frame() == S_OK && state.draws == 1 && host.generation() == 1);
    state.fault = true;
    HRESULT hr = frame();
    VERIFY(hr == D2DERR_RECREATE_TARGET && state.draws == 3 && host.generation() == 2);
    state.fault = false;
    VERIFY(frame() == S_OK && state.draws == 4 && host.generation() == 3);
    VERIFY(frame() == S_OK && state.draws == 5 && host.generation() == 3);
    std::printf(R"({"hr":"%08lX","draws":%u,"generation":%llu})",
        static_cast<unsigned long>(hr), state.draws, static_cast<unsigned long long>(host.generation()));
    return 0;
}

// Only establish the starting foreground. Never call during a timed tray restore.
int focus(std::string_view window, std::string_view process) {
    namespace fs = std::filesystem;
    using Microsoft::WRL::ComPtr;
    uintptr_t value{};
    DWORD pid{},actual{};
    auto a=std::from_chars(window.data(),window.data()+window.size(),value);
    auto b=std::from_chars(process.data(),process.data()+process.size(),pid);
    VERIFY(a.ec==std::errc{} && a.ptr==window.data()+window.size() && value);
    VERIFY(b.ec==std::errc{} && b.ptr==process.data()+process.size() && pid);
    auto hwnd=reinterpret_cast<HWND>(value);
    VERIFY(GetWindowThreadProcessId(hwnd,&actual) && actual==pid && IsWindowVisible(hwnd) && !IsIconic(hwnd));
    wchar_t title[64]{}, image[32768]{}, self[32768]{};
    VERIFY(GetWindowTextW(hwnd,title,64) && std::wstring_view(title)==L"Co-op Tools");
    auto handle=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid);
    VERIFY(handle);
    DWORD n=32768;
    BOOL queried=QueryFullProcessImageNameW(handle,0,image,&n);
    CloseHandle(handle);
    VERIFY(queried && GetModuleFileNameW(nullptr,self,32768));
    VERIFY(fs::path(self).parent_path()==fs::current_path() &&
           fs::path(image)==fs::current_path()/L"CoopTools_GpuiShell.exe");
    ComPtr<IUIAutomation> automation;
    VERIFY(SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation,nullptr,CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&automation))));
    ComPtr<IUIAutomationElement> element;
    VERIFY(SUCCEEDED(automation->ElementFromHandle(hwnd,&element)) && element);
    int owner{};
    VERIFY(SUCCEEDED(element->get_CurrentProcessId(&owner)) && static_cast<DWORD>(owner)==pid);
    VERIFY(GetWindowThreadProcessId(hwnd,&actual) && actual==pid);
    VERIFY(SUCCEEDED(element->SetFocus()));
    return 0;
}

int main(int argc, char** argv) {
    VERIFY(std::filesystem::is_regular_file("portable.flag"));
    if (argc==4 && std::string_view(argv[1])=="focus") {
        VERIFY(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)));
        int result=focus(argv[2],argv[3]);
        CoUninitialize();
        return result;
    }
    VERIFY(argc==2);
    if (std::string_view(argv[1]) == "guard") return guard();
    VERIFY(std::string_view(argv[1]) == "device");
    VERIFY(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    HWND w = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP,L"STATIC",L"ST01",WS_OVERLAPPEDWINDOW,
                             0,0,96,96,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    VERIFY(w);
    int result = device(w);
    DestroyWindow(w);
    CoUninitialize();
    return result;
}
