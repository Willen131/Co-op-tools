// Purpose: exercise the WU02 native bridge wire contract without a desktop.
// Entry: wu02_bridge_offline_tests.exe.
// Scope: pure recipes, wire sequencing, expiry and receipt validation.
// Thread: one offline test process, no Win32 input or window calls.
// Ownership: synthetic local values only.
// Failure: any invalid grant, frame or receipt is a hard failure.
#include <windows.h>
#include <cstdio>
#if __has_include("wu02_bridge.h")
#include "wu02_bridge.h"
#include <array>
#include <cstring>
using namespace physical::wu02;
namespace {
#define CHECK(c) do { if(!(c)){std::fprintf(stderr,"WU02 bridge failed line %d: %s\n",__LINE__,#c);return 1;} } while(false)
Header request(Op op,DWORD seq,DWORD bytes) {return {wireMagic,wireVersion,WORD(op),seq,bytes};}
}
#endif
int wmain() {
#if __has_include("wu02_bridge.h")
    // The baseline denied every signaled member. A missing identity is never a
    // normal retirement, even if a snapshot once mentioned the same PID.
    auto member=[](MemberRole role, DWORD pid, ULONGLONG birth, bool productJob, bool outerJob,
                   DWORD wait, std::optional<DWORD> code) {
        return admitMember(role,pid,birth,productJob,outerJob,10,11,20,21,5,wait,code);
    };
    CHECK(member(MemberRole::Guard,30,15,true,true,WAIT_TIMEOUT,std::nullopt));
    CHECK(member(MemberRole::Guard,30,15,true,true,WAIT_OBJECT_0,0));
    CHECK(!member(MemberRole::Guard,30,15,true,true,WAIT_OBJECT_0,1));
    CHECK(!member(MemberRole::Guard,30,15,true,true,WAIT_OBJECT_0,std::nullopt));
    CHECK(!member(MemberRole::Guard,30,15,true,true,WAIT_FAILED,0));
    CHECK(!member(MemberRole::Guard,30,4,true,true,WAIT_OBJECT_0,0));
    CHECK(!member(MemberRole::Guard,30,15,false,true,WAIT_OBJECT_0,0));
    CHECK(!member(MemberRole::Guard,30,15,true,false,WAIT_OBJECT_0,0));
    CHECK(!member(MemberRole::Unknown,30,15,true,true,WAIT_OBJECT_0,0));
    CHECK(!member(MemberRole::Unknown,30,15,true,true,WAIT_TIMEOUT,std::nullopt));
    CHECK(!member(MemberRole::Guard,10,11,true,true,WAIT_OBJECT_0,0));
    CHECK(!member(MemberRole::Guard,20,21,true,true,WAIT_OBJECT_0,0));
    CHECK(member(MemberRole::Host,10,11,true,true,WAIT_TIMEOUT,std::nullopt));
    CHECK(member(MemberRole::Shell,20,21,true,true,WAIT_TIMEOUT,std::nullopt));
    CHECK(!member(MemberRole::Host,10,12,true,true,WAIT_TIMEOUT,std::nullopt));
    CHECK(!member(MemberRole::Shell,21,21,true,true,WAIT_TIMEOUT,std::nullopt));
    CHECK(!member(MemberRole::Host,10,11,true,true,WAIT_OBJECT_0,0));
    CHECK(!member(MemberRole::Shell,20,21,true,true,WAIT_OBJECT_0,0));
    CHECK(!member(MemberRole::Auxiliary,30,15,true,true,WAIT_OBJECT_0,0));
    // Already observed products cannot disappear before the first complete
    // HELLO census. In particular, a second shell cannot replace the first.
    StartupIdentities startup;
    const MemberIdentity host{MemberRole::Host,10,11}, shell{MemberRole::Shell,20,21},
                         aux{MemberRole::Auxiliary,30,15}, duplicateHost{MemberRole::Host,31,16},
                         duplicateShell{MemberRole::Shell,32,17};
    auto observe=[&](MemberIdentity m,DWORD wait=WAIT_TIMEOUT) {
        return startup.observe(m,true,true,10,11,5,wait);
    };
    CHECK(observe(host));
    CHECK(!observe(duplicateHost));
    CHECK(!observe(shell,WAIT_OBJECT_0) && !startup.firstShell.pid);
    CHECK(observe(shell) && observe(shell) && startup.firstShell==shell);
    CHECK(!observe(duplicateShell));
    CHECK(!observe({MemberRole::Shell,20,22}));
    CHECK(observe(aux));
    auto retained=[&](MemberIdentity prior,MemberIdentity current,bool present,DWORD wait=WAIT_TIMEOUT,
                      bool inner=true,bool outer=true) {
        return admitRetainedStartup(prior,current,present,inner,outer,10,11,20,21,5,wait);
    };
    CHECK(retained(aux,aux,true));
    CHECK(!retained(aux,aux,false)); // vanished from the complete job list, even if handle is live
    CHECK(!retained(aux,aux,true,WAIT_OBJECT_0)); // no clean-retirement exception for non-Guard
    CHECK(!retained(aux,aux,true,WAIT_TIMEOUT,false,true));
    CHECK(!retained(aux,aux,true,WAIT_TIMEOUT,true,false));
    CHECK(!retained(aux,{MemberRole::Auxiliary,30,16},true));
    CHECK(!retained(shell,duplicateShell,true));
    CHECK(retained(shell,shell,true) && !retained(shell,shell,false));
    constexpr DWORD up=0x10000u;
    const auto alt=recipe(1),f1=recipe(2),f3=recipe(3),picker=recipe(4),clip=recipe(5);
    CHECK(alt && alt->special && alt->count==4 && (alt->codes==std::array<DWORD,8>{VK_MENU,VK_SPACE,VK_SPACE|up,VK_MENU|up}));
    CHECK(f1 && !f1->special && f1->count==2 && (f1->codes==std::array<DWORD,8>{VK_F1,VK_F1|up}));
    CHECK(f3 && !f3->special && f3->count==2 && (f3->codes==std::array<DWORD,8>{VK_F3,VK_F3|up}));
    CHECK(picker && !picker->special && picker->count==8 && (picker->codes==std::array<DWORD,8>{VK_CONTROL,VK_MENU,VK_SHIFT,'C','C'|up,VK_SHIFT|up,VK_MENU|up,VK_CONTROL|up}));
    CHECK(clip && !clip->special && clip->count==4 && (clip->codes==std::array<DWORD,8>{VK_MENU,'V','V'|up,VK_MENU|up}));
    CHECK(!recipe(0) && !recipe(6) && !recipe(0xffffffffu));
    CHECK(validRunId(L"89abcdef-0123-4567-8abc-0123456789ab") && !validRunId(L"89ABCDEF-0123-4567-8abc-0123456789ab") && !validRunId(L"..\\portable"));
    CHECK(validTheme(L"clay-light") && validTheme(L"blue-dark") && !validTheme(L"..\\blue-dark") && !validTheme(L"CLAY-LIGHT"));
    CHECK(validDesktopName(L"CoopSoak-{89ABCDEF-0123-4567-8ABC-0123456789AB}") && !validDesktopName(L"Default") && !validDesktopName(L"CoopSoak-evil"));
    ProtocolState state;
    CHECK(!accept(state,request(Op::Prepare,1,8),1,99));
    auto bad=request(Op::Hello,1,0); bad.magic^=1;
    CHECK(!accept(state,bad,0,0));
    bad=request(Op::Hello,1,0); bad.version=2;
    CHECK(!accept(state,bad,0,0));
    CHECK(!accept(state,request(Op::Hello,1,1),0,0));
    CHECK(accept(state,request(Op::Hello,1,0),0,0));
    CHECK(!accept(state,request(Op::Hello,2,0),0,0));
    CHECK(!accept(state,request(Op::Focus,3,0),0,0));
    CHECK(!accept(state,request(Op::Focus,2,8),0,0));
    CHECK(accept(state,request(Op::Focus,2,0),0,0));
    CHECK(!accept(state,request(Op::Prepare,3,8),6,99));
    CHECK(accept(state,request(Op::Prepare,3,8),1,99));
    CHECK(!accept(state,request(Op::Focus,4,0),0,0) && !accept(state,request(Op::Prepare,4,8),2,99));
    CHECK(!accept(state,request(Op::Send,4,4),2,0));
    CHECK(accept(state,request(Op::Send,4,4),3,0));
    CHECK(!accept(state,request(Op::Send,5,4),3,0));
    CHECK(accept(state,request(Op::Prepare,5,8),2,100));
    CHECK(!accept(state,request(Op::Cancel,6,4),3,0));
    CHECK(accept(state,request(Op::Cancel,6,4),5,0));
    CHECK(accept(state,request(Op::Stop,7,0),0,0));
    CHECK(!accept(state,request(Op::Focus,8,0),0,0));
    // Search pregrant must belong to the one original physical ticket.
    const PregrantReply pregrant{0,0,20,3,21,123,90};
    CHECK(validSearchPregrant(pregrant,20,21,123,3,91));
    CHECK(validSearchPregrant(pregrant,20,21,123,3,90));
    CHECK(!validSearchPregrant(pregrant,20,21,123,3,89));
    CHECK(!validSearchPregrant(pregrant,30,21,123,3,91));
    CHECK(!validSearchPregrant(pregrant,20,22,123,3,91));
    CHECK(!validSearchPregrant(pregrant,20,21,124,3,91));
    CHECK(!validSearchPregrant(pregrant,20,21,123,4,91));
    CHECK(!validSearchPregrant(pregrant,20,21,123,(ULONGLONG(1)<<32)+3,91));
    CHECK(pregrantBeforeExpiry(500,499));
    CHECK(!pregrantBeforeExpiry(500,500));
    CHECK(!pregrantBeforeExpiry(500,501));
    CHECK(!pregrantBeforeExpiry(0,1));
    auto denied=pregrant;denied.status=2;denied.winerror=5;
    CHECK(!validSearchPregrant(denied,20,21,123,3,91));
    auto invalidGrant=pregrant;invalidGrant.qpc=0;
    CHECK(!validSearchPregrant(invalidGrant,20,21,123,3,91));
    invalidGrant=pregrant;invalidGrant.winerror=5;
    CHECK(!validSearchPregrant(invalidGrant,20,21,123,3,91));
    invalidGrant=pregrant;invalidGrant.targetPid=ASFW_ANY;
    CHECK(!validSearchPregrant(invalidGrant,ASFW_ANY,21,123,3,91));
    ProtocolState grant;
    CHECK(!accept(grant,request(Op::Handoff,1,4),1,0));
    CHECK(accept(grant,request(Op::Hello,1,0),0,0));
    CHECK(!accept(grant,request(Op::Handoff,2,4),3,0));
    CHECK(!accept(grant,request(Op::Handoff,2,8),2,0));
    CHECK(!accept(grant,request(Op::Handoff,2,4),2,100));
    CHECK(accept(grant,request(Op::Handoff,2,4),2,0));
    CHECK(accept(grant,request(Op::Prepare,3,8),1,99));
    CHECK(!accept(grant,request(Op::Handoff,4,4),1,0));
    CHECK(accept(grant,request(Op::Cancel,4,4),3,0));
    CHECK(expiryBound(100)==600 && !expiryBound(~ULONGLONG(0)-499));
    CHECK(validSendWindow(100,110,115,600) && !validSendWindow(100,600,600,600) && !validSendWindow(100,115,110,600));
    ReceiptProof good{};
    good.inserted=4;good.rawCount=4;good.productReceiptLen=24;good.maskCount=2;
    good.sendBeginQpc=1000;good.sendEndQpc=1100;good.receiptQpc=1500;
    for(unsigned i=0;i<4;++i) good.raw[i]=good.alt[i]=1;
    good.alt[4]=2;good.alt[5]=2;
    ULONGLONG maskBegin=1030,maskEnd=1300;
    std::memcpy(good.alt.data()+8,&maskBegin,8);std::memcpy(good.alt.data()+16,&maskEnd,8);
    CHECK(validTransportReceipt(*alt,good));
    auto proof=good;proof.alt[6]=1;CHECK(!validTransportReceipt(*alt,proof));
    proof=good;proof.alt[4]=3;CHECK(!validTransportReceipt(*alt,proof));
    proof=good;proof.raw[3]=proof.alt[3]=0;CHECK(!validTransportReceipt(*alt,proof));
    proof=good;proof.alt[0]=2;CHECK(!validTransportReceipt(*alt,proof));
    proof=good;proof.productReceiptLen=4;CHECK(!validTransportReceipt(*alt,proof));
    proof=good;proof.inserted=3;CHECK(!validTransportReceipt(*alt,proof));
    proof=good;proof.receiptQpc=1200;CHECK(!validTransportReceipt(*alt,proof));
    proof=good;proof.alt[7]=1;CHECK(!validTransportReceipt(*alt,proof));
    ReceiptProof registered{};
    registered.inserted=2;registered.rawCount=2;registered.productReceiptLen=2;
    registered.sendBeginQpc=1000;registered.sendEndQpc=1100;registered.receiptQpc=1200;
    // Legacy registered route still requires an independently observed real WM_HOTKEY/scene;
    // transport receipt may contain zero bits when it did not need a hook exception.
    CHECK(validTransportReceipt(*f1,registered));
    registered.productReceiptLen=0;CHECK(!validTransportReceipt(*f1,registered));
    registered.productReceiptLen=2;registered.raw[0]=0x80;CHECK(!validTransportReceipt(*f1,registered));
    std::puts("WU02 native bridge offline contract passed; no input or windows");
    return 0;
#else
    std::fputs("WU02 native bridge recipe/wire/receipt seam missing\n",stderr);
    return 1;
#endif
}
