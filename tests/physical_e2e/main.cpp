// Purpose: explicit-consent release acceptance on a dedicated input desktop.
// Entry: --self-test or --run --dedicated-empty-test-session.
// Scope: no implicit desktop actions during builds or offline tests.
// Thread: single STA-compatible controller.
// Ownership: restore empty clipboard at normal, exceptional and CRT exits.
// Failure: unmet prerequisites or incomplete evidence return nonzero.
#include "release_session.h"
#include "../../include/coop/PhysicalInput.h"
#include "clipboard_guard.h"
#include <iostream>
#include <objbase.h>
#include <psapi.h>

namespace physical {
bool publish(const Context&,bool);
void wait_for_index(Context&);
namespace {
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
