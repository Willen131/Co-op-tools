// Purpose: check the ST01 authenticated scope, fixed recipes and receipt rejection.
// Entry: main (st01_scope_offline_tests).
// Scope: offline, no process attachment, windows, input, desktop or clipboard.
// Thread: calling test thread.
// Ownership: synthetic process facts, fake HWND identities and local Receiver.
// Failure: every unexpected acceptance exits nonzero.
#include <cstdio>
#if __has_include("../../include/coop/St01PhysicalScope.h")
#include "../../include/coop/PhysicalInput.h"
int main() {
    using namespace coop::physical_input::st01;
    auto expect=[](bool v,const char* why){if(!v) std::fprintf(stderr,"%s\n",why);return v;};
    bool ok=true;
    constexpr auto desk=L"CoopSoak-{01234567-89AB-CDEF-0123-456789ABCDEF}";
    const std::wstring host=std::wstring(L"F:\\Co-op tools\\.build\\u4soak\\")+desk+L"\\CoopTools.exe";
    const std::wstring owner=L"F:\\Co-op tools\\.build\\u4soak\\physical\\coop_physical_verifier.exe";
    ok&=expect(validPaths(host,owner,desk),"valid scope");
    auto mirrorHost=host,mirrorVerifier=owner;
    mirrorHost.replace(0,14,L"F:\\suite");mirrorVerifier.replace(0,14,L"F:\\suite");
    ok&=expect(!validPaths(mirrorHost,mirrorVerifier,desk),"reject complete mirror, not only a mismatched verifier");
    ok&=expect(!validPaths(L"\\\\?\\"+host,L"\\\\?\\"+owner,desk) &&
               !validPaths(std::wstring(L"F:\\Co-op tools\\.")+host.substr(14),owner,desk) &&
               !validPaths(L"C:\\Program Files\\Co-op Tools\\CoopTools.exe",owner,desk),"ordinary install or aliased path");
    for(auto wrong:{L"Default",L"CoopSoak-{01234567-89ab-CDEF-0123-456789ABCDEF}",L"CoopSoak-{x}"})
        ok&=expect(!validPaths(host,owner,wrong),"desktop");
    ok&=expect(!validPaths(host,owner+L".bak",desk) && !validPaths(host+L".bak",owner,desk) &&
               !validPaths(host,L"F:\\other\\.build\\u4soak\\physical\\coop_physical_verifier.exe",desk),"image identity");
    const auto final=std::wstring(LR"(\\?\)")+host;
    ok&=expect(canonicalNode(host,final,FILE_ATTRIBUTE_NORMAL,1,false) &&
        !canonicalNode(host,final,FILE_ATTRIBUTE_NORMAL,2,false) &&
        !canonicalNode(host,final,FILE_ATTRIBUTE_NORMAL|FILE_ATTRIBUTE_REPARSE_POINT,1,false) &&
        !canonicalNode(host,final,FILE_ATTRIBUTE_DIRECTORY,1,false) &&
        !canonicalNode(host,std::wstring(LR"(\\?\)")+mirrorHost,FILE_ATTRIBUTE_NORMAL,1,false) &&
        !canonicalNode(host,host,FILE_ATTRIBUTE_NORMAL,1,false),"reject hardlinks/reparse/redirected final identity");
    const auto leader=reinterpret_cast<HANDLE>(ULONG_PTR{101}),wake=reinterpret_cast<HANDLE>(ULONG_PTR{102}),
               settings=reinterpret_cast<HANDLE>(ULONG_PTR{103});
    for(auto h:{leader,static_cast<HANDLE>(nullptr)}) for(auto cfg:{settings,static_cast<HANDLE>(nullptr)}) {
        const auto wait=waitSet(h,wake,cfg);
        ok&=expect(wait.hasOwner==(h!=nullptr) && wait.hasSettings==(cfg!=nullptr) &&
            wait.count==1+DWORD(h!=nullptr)+DWORD(cfg!=nullptr) && (!h || wait.signals[0]==leader) &&
            wait.signals[wait.wakeIndex]==wake && (!cfg || wait.signals[wait.settingsIndex]==settings),
            "event-driven verifier death, normal wake and optional settings");
    }
    const DWORD ids[]={2,5,3,4,7,1}; DWORD ord=1;
    ok&=expect(expectedAction(ord++)==6 && expectedAction(ord++)==1,"auxiliary");
    for(DWORD i=0;i<1000;++i) {
        ok&=expect(expectedAction(ord++)==ids[i%6],"storm recipe");
        if((i+1)%50==0) ok&=expect(expectedAction(ord++)==8,"burst");
    }
    ok&=expect(ord==1023 && !expectedAction(0) && !expectedAction(ord) && !expectedAction(MAXDWORD),"bounded schedule");
    ok&=expect(!recipe(0).count && !recipe(9).count && recipe(1).count==4 &&
               recipe(4).count==8 && recipe(8).count==6 &&
               recipe(8).codes[1]==(VK_F3|0x10000u) && recipe(8).codes[2]==VK_MENU,"recipe");
    const LaunchFacts base{3,4,3,3,1,1,100,105,true,false,true,true,true,true,true,true,true};
    ok&=expect(validLaunch(base),"genuine launch");
    auto bad=base;
    bad.parent=55;ok&=expect(!validLaunch(bad),"foreign parent");bad=base;
    bad.tidOwner=4;ok&=expect(!validLaunch(bad),"wrong verifier thread");bad=base;
    bad.ownerBorn=108;ok&=expect(!validLaunch(bad),"bad birth");bad=base;
    bad.hostSession=2;ok&=expect(!validLaunch(bad),"session");bad=base;
    for(bool LaunchFacts::*field:{&LaunchFacts::ownerOuter,&LaunchFacts::hostInner,&LaunchFacts::hostOuter,
        &LaunchFacts::innerKills,&LaunchFacts::outerKills,&LaunchFacts::ownerLive,&LaunchFacts::privatePeer,&LaunchFacts::paths}) {
        bad=base;bad.*field=false;ok&=expect(!validLaunch(bad),"missing identity or job predicate");
    }
    bad=base;bad.ownerInner=true;ok&=expect(!validLaunch(bad),"same inner and outer Job");
    ok&=expect(validRequest(0,1,6,4) && !validRequest(1,1,6,4) && !validRequest(1,3,2,4) &&
               !validRequest(0,1,7,4) && !validRequest(0,1,6,8) && !validRequest(1022,1023,1,4),"replay/gap/action/payload");
    const ShellFacts shell{4,8,4,105,109,true,true,true,true};
    ok&=expect(validShell(shell),"retained shell");
    auto sh=shell;sh.parent=22;ok&=expect(!validShell(sh),"unrelated shell");sh=shell;
    sh.childBorn=104;ok&=expect(!validShell(sh),"stale shell");sh=shell;
    for(bool ShellFacts::*field:{&ShellFacts::live,&ShellFacts::inner,&ShellFacts::outer,&ShellFacts::image}) {
        sh=shell;sh.*field=false;ok&=expect(!validShell(sh),"foreign or unretained shell");
    }
    const auto home=reinterpret_cast<HWND>(ULONG_PTR{11}),other=reinterpret_cast<HWND>(ULONG_PTR{12});
    ok&=expect(validHome(home,home,home,home,nullptr,nullptr,nullptr,0,true,false,true) &&
        !validHome(home,other,home,home,nullptr,nullptr,nullptr,0,true,false,true) &&
        !validHome(home,home,other,home,nullptr,nullptr,nullptr,0,true,false,true) &&
        !validHome(home,home,home,other,nullptr,nullptr,nullptr,0,true,false,true) &&
        !validHome(home,home,home,home,nullptr,home,nullptr,12,true,false,true) &&
        !validHome(home,home,home,home,nullptr,nullptr,nullptr,0,true,false,false),"Home foreground/menu/capture/identity");
    using namespace coop::physical_input;
    const ULONG_PTR history[]{81,82};
    ULONG_PTR tags[]{11,12,13,14,15,16};
    ok&=expect(freshTags(history,2,tags,6,SELF_TAG),"new distinct raw/mask values");
    for(auto value:{ULONG_PTR(0),SELF_TAG,ULONG_PTR(11),ULONG_PTR(81)}) {
        tags[5]=value;ok&=expect(!freshTags(history,2,tags,6,SELF_TAG),"zero/reserved/within/cross-ticket collision");
    }
    tags[5]=16;
    Receiver state{};
    const auto plan=recipe(1);
    const ULONGLONG now=200,expiry=700;
    ok&=expect(installAltSpaceTicket(state,plan.codes.data(),4,tags,6,home,now),"real shared mask state");
    ULONG_PTR down{},up{};ULONGLONG gen{};BYTE receipt[24]{};
    ok&=expect(!claim(state,Consumer::Hotkeys,tags[0],VK_MENU,other,201) &&
        !claim(state,Consumer::Hotkeys,tags[0],VK_MENU,home,expiry) &&
        !claim(state,Consumer::Hotkeys,81,VK_MENU,home,201) &&
        !takeAltSpaceMask(state,tags[1],home,201,down,up,gen),"wrong Home/expired/old nonce/premature mask");
    ok&=expect(claim(state,Consumer::Hotkeys,tags[0],VK_MENU,home,201) &&
        !claim(state,Consumer::Hotkeys,tags[0],VK_MENU,home,202) &&
        claim(state,Consumer::Hotkeys,tags[1],VK_SPACE,home,202) &&
        takeAltSpaceMask(state,tags[1],home,202,down,up,gen) && down==tags[4] && up==tags[5] &&
        !takeAltSpaceMask(state,tags[1],home,203,down,up,gen),"two authenticated edges, unique mask grant");
    ok&=expect(!finishAltSpaceMask(state,gen,tags[1],other,203,2,0,100,110) &&
        finishAltSpaceMask(state,gen,tags[1],home,203,1,1,100,110) &&
        readAltSpaceReceipt(state,gen,home,204,receipt,24) && receipt[4]==3 && receipt[5]==1 && receipt[6]==1 &&
        !readAltSpaceReceipt(state,gen,home,expiry,receipt,24),"partial mask or recovery is a failure");
    clearTicket(state);
    ok&=expect(!readAltSpaceReceipt(state,gen,home,204,receipt,24),"revoked receipt");
    return ok?0:1;
}
#else
int main(){std::fputs("missing ST01 authenticated product scope\n",stderr);return 1;}
#endif
