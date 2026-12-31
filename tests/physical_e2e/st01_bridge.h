// Purpose: define ST01 fixed-recipe controller state and wire identity.
// Entry: st01::run, selfTest and frameSelfTest.
// Scope: private authenticated session; no arbitrary key, target or path.
// Thread: serialized controller ordinals and native single-owner transaction.
// Ownership: bounded wire records and per-process state.
// Failure: unknown, replayed, malformed or incomplete transactions are refused.
#pragma once
#include "wu02_bridge.h"
#include "../../include/coop/St01PhysicalScope.h"
namespace physical::st01 {
constexpr DWORD magic=0x31305453; // ST01
constexpr DWORD sendClockFormat=0x43313901u;
constexpr ULONGLONG encodeSendClockOrdinal(DWORD ordinal) noexcept {
    return (ULONGLONG(sendClockFormat)<<32)|ordinal;
}
using Header=wu02::Header;
using Ready=wu02::ReadyReply;
using Sent=wu02::SendReply;
struct Identity {
    DWORD status{1},bridge{},host{},shell{},bridgeTid{},homeTid{};
    ULONGLONG home{},bridgeBorn{},hostBorn{},shellBorn{};
};
static_assert(sizeof(Identity)==56 && offsetof(Identity,home)==24);
struct State {
    DWORD seq{},ordinal{},pending{}; bool greeted{},closed{};
    bool accept(const Header& h,DWORD a,DWORD b) {
        if(closed || h.magic!=magic || h.version!=1 || !h.seq || h.seq!=seq+1 || seq==MAXDWORD) return false;
        switch(h.op) {
        case 1:
            if(greeted || h.bytes || a || b) return false;
            greeted=true;break;
        case 3:
            if(!greeted || pending || h.bytes!=8 || !a ||
               coop::physical_input::st01::expectedAction(ordinal+1)!=a) return false;
            ++ordinal;pending=h.seq;break;
        case 4:
            if(!pending || h.bytes!=4 || a!=pending || b) return false;
            pending=0;break;
        case 6:
            if(!greeted || pending || ordinal!=1022 || h.bytes || a || b) return false;
            closed=true;break;
        default: return false;
        }
        seq=h.seq;return true;
    }
};
inline bool selfTest() {
    State s;
    auto f=[&](WORD op,DWORD n=0,DWORD a=0,DWORD b=0){
        return s.accept({magic,1,op,s.seq+1,n},a,b);
    };
    if(f(3,8,6,0) || !f(1) || f(1) || f(2) || f(5,4,1) || f(6) || f(3,8,1) ||
       f(3,8,0) || f(3,8,9) || f(3,4,6) || f(3,12,6) || s.accept({magic,1,3,1,8},6,0)) return false;
    for(DWORD n=1;n<=1022;++n) {
        DWORD a=coop::physical_input::st01::expectedAction(n);
        if(!f(3,8,a,77) || f(3,8,a,77) || f(4,4,s.pending+1) || f(4,8,s.pending) ||
           !f(4,4,s.pending) || f(4,4,s.seq-1)) return false;
    }
    return encodeSendClockOrdinal(1)==0x4331390100000001ULL &&
        encodeSendClockOrdinal(1022)==0x43313901000003feULL &&
        !f(3,8,1,77) && f(6) && !f(1);
}
bool frameSelfTest();
int run(int argc,wchar_t** argv);
}

