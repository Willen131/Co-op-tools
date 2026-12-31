// Purpose: explicit-consent release acceptance on a dedicated input desktop.
// Entry: --self-test or --run --dedicated-empty-test-session.
// Scope: no implicit desktop actions during builds or offline tests.
// Thread: single STA-compatible controller.
// Ownership: restore empty clipboard at normal, exceptional and CRT exits.
// Failure: unmet prerequisites or incomplete evidence return nonzero.
#include "release_session.h"
#include "../../include/coop/PhysicalInput.h"
#include "clipboard_guard.h"
#include "wu02_bridge.h"
#include "st01_bridge.h"
#include <array>
#include <cstring>
#include <iostream>
#include <objbase.h>
#include <psapi.h>

namespace physical {
bool publish(const Context&,bool);
void wait_for_index(Context&);
namespace {
// RED fixture for the exact authenticated Alt+Space mask transaction. The
// dependent seam check makes the missing behavior fail --self-test at runtime,
// while leaving the independent, existing Receiver/physical-input tests intact.
// No window, hook, actual SendInput, external pipe or desktop access here.
template<class R>
bool authenticated_alt_space_mask_test() {
    using namespace coop::physical_input;
    if constexpr (requires(R& r, const DWORD* codes, const ULONG_PTR* tags,
                           HWND target, ULONGLONG now, ULONG_PTR& down, ULONG_PTR& up,
                           ULONGLONG& generation, BYTE* bytes) {
        installAltSpaceTicket(r,codes,DWORD{},tags,DWORD{},target,now);
        takeAltSpaceMask(r,ULONG_PTR{},target,now,down,up,generation);
        finishAltSpaceMask(r,generation,ULONG_PTR{},target,now,DWORD{},DWORD{},now,now);
        readAltSpaceReceipt(r,generation,target,now,bytes,DWORD{});
        clearTicket(r);
    }) {
        constexpr DWORD upBit=0x10000u;
        constexpr std::array<DWORD,4> codes{VK_MENU,VK_SPACE,VK_SPACE|upBit,VK_MENU|upBit};
        constexpr std::array<ULONG_PTR,6> tags{
            0x8123456789abcdefull,0x923456789abcdef1ull,0xa3456789abcdef12ull,
            0xb456789abcdef123ull,0xc56789abcdef1234ull,0xd6789abcdef12345ull};
        const auto target=reinterpret_cast<HWND>(ULONG_PTR{1});
        const auto other=reinterpret_cast<HWND>(ULONG_PTR{2});
        constexpr ULONGLONG now=100, expiry=600;
        constexpr BYTE hotkeyBit=BYTE(1u<<unsigned(Consumer::Hotkeys));
        constexpr BYTE issued=1, complete=2, failed=3;
        auto expect=[](bool ok,const char* why) {
            if (!ok) std::cerr<<"authenticated AltSpace mask receipt: "<<why<<'\n';
            return ok;
        };
        R r;
        auto install=[&](const auto& keys,const auto& nonces,DWORD count=4,DWORD values=6,HWND w=nullptr) {
            return installAltSpaceTicket(r,keys.data(),count,nonces.data(),values,w?w:target,now);
        };

        // Only the fixed chord and six distinct nonzero, non-SELF_TAG values.
        // A rejected install must not leave an active ticket.
        auto wrongCodes=codes;
        wrongCodes[1]='A';
        if (!expect(!install(wrongCodes,tags) && !install(codes,tags,3) &&
                    !install(codes,tags,4,5) && !r.count && !r.target,"reject non-exact chord/count")) return false;
        wrongCodes=codes;
        wrongCodes[2]=VK_MENU|upBit;
        if (!expect(!install(wrongCodes,tags) && !r.count,"reject wrong key-up order")) return false;
        for (ULONG_PTR bad : {ULONG_PTR(0),SELF_TAG,tags[1],tags[5]}) {
            auto invalid=tags;
            invalid[4]=bad;
            if (!expect(!install(codes,invalid) && !r.count && !r.target,
                        "reject zero/reserved/colliding mask tag")) return false;
        }
        auto duplicate=tags;
        duplicate[3]=duplicate[0];
        if (!expect(!install(codes,duplicate) && !r.count,"reject duplicate input nonce")) return false;
        if (!expect(!installAltSpaceTicket(r,codes.data(),4,tags.data(),6,nullptr,now),
                    "reject missing target")) return false;
        if (!expect(install(codes,tags) && r.count==4 && r.target==target && r.expires==expiry,
                    "install exact chord")) return false;
        auto replacement=tags;
        for (auto& value:replacement) value^=0x10000;
        if (!expect(!install(codes,replacement) && r.nonce[1]==tags[1],
                    "cannot replace an active transaction")) return false;

        // Mask tags are evidence only; no consumer may import them as input.
        auto unroutable=[&](const auto& nonces) {
            for (unsigned i=0;i<unsigned(Consumer::Count);++i)
                for (ULONG_PTR tag:{nonces[4],nonces[5]}) {
                    const auto hook=static_cast<Consumer>(i);
                    if (claim(r,hook,tag,VK_SPACE,target,now+1) ||
                        claim(r,hook,tag,0xe8,target,now+1) ||
                        claim(r,hook,tag,0xe8|upBit,target,now+1) ||
                        claimMouse(r,hook,DWORD(tag>>32),WM_MOUSEMOVE,target,now+1) ||
                        claimMouse(r,hook,DWORD(tag),WM_RBUTTONDOWN,target,now+1)) return false;
                }
            return true;
        };
        if (!expect(unroutable(tags),"dedicated mask tags grant no route")) return false;
        ULONG_PTR down{},up{};
        ULONGLONG generation{};
        auto take=[&](ULONG_PTR nonce,HWND window,ULONGLONG time) {
            return takeAltSpaceMask(r,nonce,window,time,down,up,generation);
        };
        if (!expect(!take(tags[1],target,now+1) &&
                    !claim(r,Consumer::Hotkeys,tags[1],VK_SPACE,target,now+1),
                    "require preceding authenticated Menu down")) return false;
        if (!expect(claim(r,Consumer::Hotkeys,tags[0],VK_MENU,target,now+1) &&
                    !claim(r,Consumer::Hotkeys,tags[0],VK_MENU,target,now+1) &&
                    !take(tags[1],target,now+1),"Space must itself be consumed once")) return false;
        if (!expect(!claim(r,Consumer::Hotkeys,tags[1],VK_SPACE,other,now+1) &&
                    claim(r,Consumer::Hotkeys,tags[1],VK_SPACE,target,now+1) &&
                    !claim(r,Consumer::Hotkeys,tags[1],VK_SPACE,target,now+1),
                    "reject wrong target and repeated Space")) return false;
        if (!expect(!take(tags[0],target,now+1) && !take(tags[1],other,now+1) &&
                    !take(tags[1],target,expiry) && take(tags[1],target,now+1) &&
                    down==tags[4] && up==tags[5] && generation!=0,
                    "issue only the Space-bound pair for the active transaction")) return false;
        const auto first=generation;
        if (!expect(!take(tags[1],target,now+1) && unroutable(tags),"pair is one-use and never routable")) return false;

        // Fixed op2 receipt: seen[4], state, inserted, recovery, reserved,
        // little-endian u64 begin/end QPC. Readout does not change routing.
        std::array<BYTE,24> receipt{};
        auto read=[&](ULONGLONG gen,HWND window,ULONGLONG time) {
            return readAltSpaceReceipt(r,gen,window,time,receipt.data(),DWORD(receipt.size()));
        };
        if (!expect(!read(first+1,target,now+1) && !read(first,other,now+1) &&
                    !read(first,target,expiry) &&
                    !readAltSpaceReceipt(r,first,target,now+1,receipt.data(),23) &&
                    read(first,target,now+1) && receipt[0]==hotkeyBit && receipt[1]==hotkeyBit &&
                    receipt[4]==issued && !receipt[5] && !receipt[6] && !receipt[7],
                    "read only the current target/generation before expiry")) return false;
        if (!expect(!finishAltSpaceMask(r,first+1,tags[1],target,now+2,2,0,10000,11000) &&
                    !finishAltSpaceMask(r,first,tags[0],target,now+2,2,0,10000,11000) &&
                    !finishAltSpaceMask(r,first,tags[1],other,now+2,2,0,10000,11000) &&
                    !finishAltSpaceMask(r,first,tags[1],target,expiry,2,0,10000,11000),
                    "reject unrelated or expired completion")) return false;
        if (!expect(finishAltSpaceMask(r,first,tags[1],target,now+2,2,0,10000,11000) &&
                    !finishAltSpaceMask(r,first,tags[1],target,now+2,2,0,10000,11000) &&
                    claim(r,Consumer::Hotkeys,tags[2],VK_SPACE|upBit,target,now+2) &&
                    claim(r,Consumer::Hotkeys,tags[3],VK_MENU|upBit,target,now+2) &&
                    read(first,target,now+2),"record real insertion once")) return false;
        ULONGLONG begin{},end{};
        std::memcpy(&begin,receipt.data()+8,sizeof(begin));
        std::memcpy(&end,receipt.data()+16,sizeof(end));
        if (!expect(receipt[0]==hotkeyBit && receipt[1]==hotkeyBit &&
                    receipt[2]==hotkeyBit && receipt[3]==hotkeyBit &&
                    receipt[4]==complete && receipt[5]==2 && !receipt[6] && !receipt[7] &&
                    begin==10000 && end==11000,"complete receipt contains actual counts and clock")) return false;

        clearTicket(r);
        if (!expect(!r.count && !r.target && !r.expires && !read(first,target,now+3) &&
                    !claim(r,Consumer::Hotkeys,tags[1],VK_SPACE,target,now+3) &&
                    !take(tags[1],target,now+3),"clear/disarm invalidates all old grants")) return false;

        // SendInput(2) returning 1, followed by successful key-up cleanup, is
        // still FAILED: observing the pair alone cannot upgrade the receipt.
        if (!expect(install(codes,replacement) &&
                    claim(r,Consumer::Hotkeys,replacement[0],VK_MENU,target,now+3) &&
                    claim(r,Consumer::Hotkeys,replacement[1],VK_SPACE,target,now+3) &&
                    take(replacement[1],target,now+3) && generation!=first &&
                    !read(first,target,now+3) &&
                    finishAltSpaceMask(r,generation,replacement[1],target,now+4,1,1,12000,13000) &&
                    !finishAltSpaceMask(r,generation,replacement[1],target,now+4,2,0,12000,13000) &&
                    read(generation,target,now+4) && receipt[4]==failed &&
                    receipt[5]==1 && receipt[6]==1 && unroutable(replacement),
                    "partial send/recovery never passes or grants a route")) return false;
        clearTicket(r);
        // Releases end the original chord even if its 500ms authorization
        // window has not elapsed. A deferred mask cannot be issued afterwards.
        auto released=tags;
        for (auto& value:released) value^=0x20000;
        if (!expect(install(codes,released) &&
                    claim(r,Consumer::Hotkeys,released[0],VK_MENU,target,now+5) &&
                    claim(r,Consumer::Hotkeys,released[1],VK_SPACE,target,now+5) &&
                    claim(r,Consumer::Hotkeys,released[2],VK_SPACE|upBit,target,now+5) &&
                    claim(r,Consumer::Hotkeys,released[3],VK_MENU|upBit,target,now+5) &&
                    !take(released[1],target,now+5),
                    "released chord cannot issue a delayed mask")) return false;
        clearTicket(r);
        auto releasedSpace=tags;
        for (auto& value:releasedSpace) value^=0x30000;
        if (!expect(install(codes,releasedSpace) &&
                    claim(r,Consumer::Hotkeys,releasedSpace[0],VK_MENU,target,now+6) &&
                    claim(r,Consumer::Hotkeys,releasedSpace[1],VK_SPACE,target,now+6) &&
                    claim(r,Consumer::Hotkeys,releasedSpace[2],VK_SPACE|upBit,target,now+6) &&
                    !take(releasedSpace[1],target,now+6),
                    "Space release alone prevents deferred mask issue")) return false;
        clearTicket(r);

        return true;
    } else {
        std::cerr<<"Missing authenticated AltSpace mask receipt Receiver seam\n";
        return false;
    }
}


bool launcher_target() {
    wchar_t path[32768]{};
    if (!GetModuleFileNameW(nullptr,path,32768)) return false;
    auto s=fs::path(path).filename().wstring();
    if (!s.starts_with(L"fxe2e-") || !s.ends_with(L".exe") || s.size()!=46) return false;
    GUID id{};
    return SUCCEEDED(CLSIDFromString((L"{"+s.substr(6,36)+L"}").c_str(),&id));
}

void dumps(Context& c) {
    unsigned count{};
    for (auto& e:fs::recursive_directory_iterator(c.work)) {
        auto attrs=GetFileAttributesW(e.path().c_str());
        require(attrs!=INVALID_FILE_ATTRIBUTES && !(attrs&FILE_ATTRIBUTE_REPARSE_POINT),"redirected artifact");
        if (!_wcsicmp(e.path().extension().c_str(),L".dmp")) ++count;
    }
    c.record("dumps",!count,"run_minidumps="+std::to_string(count));
}

int run(bool pagesOnly,bool casesOnly,bool diagnostic) {
    PERFORMANCE_INFORMATION perf{};
    if (!GetPerformanceInfo(&perf,sizeof(perf)) || !perf.PageSize || perf.CommitLimit<perf.CommitTotal ||
        (perf.CommitLimit-perf.CommitTotal)*perf.PageSize < (6ull<<30)) {
        std::cerr<<"Refused: cannot confirm 6 GiB of available system commit. Free memory before retrying.\n";
        return 2;
    }
    if (!clipboard::snapshot()) {
        std::cerr<<"Refused. A dedicated input desktop with an empty clipboard is required.\n";
        return 2;
    }
    Context c;
    Session session(c);
    POINT initial{};
    bool restore_cursor=false;
    try {
        require(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
            input_desktop() && GetCursorPos(&initial),"DPI or input desktop unavailable");
        session.prepare();
        session.start();
        create_target(c);
        clipboard::reader=c.target;
        restore_cursor=true;
        // The fixed drive scan owns transient workers, files and mappings.
        // Finish its initial checkpoint before the first resource measurement.
        wait_for_index(c);
        if(pagesOnly) suite_pages(c);
        else if(casesOnly) {
            pump(2000);
            suite_b(c);
            c.record("diagnostic",false,"B-only diagnostic; full acceptance requires A, B and C");
        }
        else {
            suite_a(c);
            suite_b(c);
            if(diagnostic) c.record("diagnostic",false,"Short page diagnostic; full acceptance requires 100 rounds");
            suite_c(c,diagnostic);
        }
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        c.record("aborted",false,e.what());
    } catch (...) { c.record("aborted",false,"unknown fixture failure"); }
    clipboard::reader=nullptr;
    if (c.target) DestroyWindow(c.target);
    if (restore_cursor && (!input_desktop() || !SetCursorPos(initial.x,initial.y)))
        c.record("pointer",false,"cursor restoration failed");
    try { session.stop(); }
    catch (const std::exception& e) { c.record("cleanup",false,e.what()); }
    if (restore_cursor) {
        int down{};
        for (int vk=0;vk<256;++vk) down+=!!(GetAsyncKeyState(vk)&0x8000);
        c.record("key_release",input_desktop() && down==0,"down_of_256="+std::to_string(down));
    }
    const bool restored=clipboard::restore();
    c.record("clipboard",restored,restored?"verified empty":"restore failed or foreign clipboard update");
    if (c.work.empty()) return 2;
    dumps(c);
    return publish(c,pagesOnly)?0:1;
}
int guarded_run(bool pagesOnly,bool casesOnly=false,bool diagnostic=false) {
    int result=2;
    __try { result=run(pagesOnly,casesOnly,diagnostic); }
    __finally { if (!clipboard::restore()) result=2; }
    return result;
}
}
}

int wmain(int argc,wchar_t** argv) try {
    using namespace physical;
    if(argc>1 && !wcscmp(argv[1],L"--st01-bridge")) return physical::st01::run(argc,argv);
    if(argc==2 && !wcscmp(argv[1],L"--self-test-st01-bridge")) {
        if(!physical::st01::selfTest()) {std::cerr<<"ST01 offline state contract failed\n";return 1;}
        return physical::st01::frameSelfTest()?0:1;
    }
    if(argc>1 && !wcscmp(argv[1],L"--wu02-bridge")) return physical::wu02::runWu02Bridge(argc,argv);
    if (argc>1 && !wcscmp(argv[1],L"--b-tail-child")) return suite_tail_child(argc,argv);
    if ((argc==2 && !wcscmp(argv[1],L"--b-launch-target")) || (argc==1 && launcher_target())) {
        Sleep(5000);
        return 0;
    }
    if (argc==2 && !wcscmp(argv[1],L"--self-test")) {
        if (!capture_self_test()) return 1;
        // No inherited verifier and no live transaction: deny every tag.
        using namespace coop::physical_input;
        Receiver fixture;
        fixture.target=reinterpret_cast<HWND>(1);
        fixture.count=1;
        fixture.expires=501;
        fixture.codes[0]=WM_RBUTTONDOWN;
        fixture.nonce[0]=0x8123456789abcdefull;
        auto test=[&](ULONG_PTR tag,DWORD msg,HWND target,ULONGLONG now) {
            return claim(fixture,Consumer::Gesture,tag,msg,target,now);
        };
        const auto full=mouseTag(0x89abcdef,0x81234567);
        if(full!=fixture.nonce[0] || test(DWORD(full),WM_RBUTTONDOWN,fixture.target,1) ||
           test(full^1,WM_RBUTTONDOWN,fixture.target,1) || test(full,WM_RBUTTONUP,fixture.target,1) ||
           test(full,WM_RBUTTONDOWN,reinterpret_cast<HWND>(2),1) || test(full,WM_RBUTTONDOWN,fixture.target,501) ||
           test(SELF_TAG,WM_RBUTTONDOWN,fixture.target,1) || !test(full,WM_RBUTTONDOWN,fixture.target,500) ||
           test(full,WM_RBUTTONDOWN,fixture.target,500) || mouseTag(selfMouseTag,1) ||
           validCode(VK_PACKET) || validCode(0x10000u) || validCode(0x10001ffu)) return 1;
        fixture.seen[0]=0;
        auto mousePart=[&](DWORD extra,DWORD msg) {
            return claimMouse(fixture,Consumer::Gesture,extra,msg,fixture.target,500);
        };
        if(mousePart(DWORD(full),WM_RBUTTONDOWN) || mousePart(DWORD(full>>32),WM_MOUSEMOVE) ||
           mousePart(DWORD(full),WM_RBUTTONUP) || mousePart(DWORD(full),WM_RBUTTONDOWN) ||
           mousePart(DWORD(full>>32),WM_MOUSEMOVE) || !mousePart(DWORD(full),WM_RBUTTONDOWN) ||
           mousePart(DWORD(full>>32),WM_MOUSEMOVE) || mousePart(DWORD(full),WM_RBUTTONDOWN)) return 1;
        KBDLLHOOKSTRUCT keyEvent{};
        MSLLHOOKSTRUCT pointer{};
        if (!keyboard(Consumer::Expansion,keyEvent) || !mouse(Consumer::Gesture,pointer,WM_MOUSEMOVE))
            return 1;
        keyEvent.flags=LLKHF_INJECTED;
        pointer.flags=LLMHF_INJECTED;
        for (ULONG_PTR tag : {ULONG_PTR(0), ULONG_PTR(1), SELF_TAG, ~ULONG_PTR(0)}) {
            keyEvent.dwExtraInfo=pointer.dwExtraInfo=tag;
            if (keyboard(Consumer::Hotkeys,keyEvent) || keyboard(Consumer::Expansion,keyEvent) ||
                keyboard(Consumer::Queue,keyEvent) || keyboard(Consumer::Gesture,keyEvent) ||
                keyboard(Consumer::Presentation,keyEvent) || mouse(Consumer::Gesture,pointer,WM_MOUSEMOVE) ||
                mouse(Consumer::Presentation,pointer,WM_MOUSEWHEEL)) return 1;
        }
        if (!authenticated_alt_space_mask_test<Receiver>()) return 1;
        std::cout<<"Offline checks passed. No release programs or desktop tests were run.\n";
        return 0;
    }
    if (argc==3 && !wcscmp(argv[2],L"--dedicated-empty-test-session")) {
        if(!wcscmp(argv[1],L"--run")) return guarded_run(false);
        if(!wcscmp(argv[1],L"--run-pages")) return guarded_run(true);
        if(!wcscmp(argv[1],L"--diagnose-b")) return guarded_run(false,true);
        if(!wcscmp(argv[1],L"--diagnose-pages")) return guarded_run(false,false,true);
    }
    std::cerr<<"Use --self-test for offline verification. Live --run and --run-pages require --dedicated-empty-test-session.\n";
    return 2;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 2;
}
