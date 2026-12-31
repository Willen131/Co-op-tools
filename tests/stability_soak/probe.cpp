// Purpose: production denylist and CompositionHost device recovery
// Entry: st01 guard | device
// Scope: integrated static libraries, portable working directory
// Thread: calling STA
// Ownership: hidden render window, synthetic names only
// Failure: any unexpected result exits nonzero
#include <coop/platform_win.h>
#include <filesystem>
#include <cstdio>
#include <string_view>
#include <array>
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

int main(int argc, char** argv) {
    VERIFY(std::filesystem::is_regular_file("portable.flag"));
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
