// Purpose: WU02 inherited-pipe wire and fixed keyboard recipe contract.
// Entry: runWu02Bridge and PreparedInput (explicit private test session only).
// Scope: five keyboard recipes, no arbitrary target, path, input or shell API.
// Thread: native owner STA; the control worker never touches input/windows.
// Ownership: ephemeral ticket tags and bounded fixed wire buffers.
// Failure: reject malformed, expired, replayed or unverified requests.
#pragma once
#include <windows.h>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <string_view>
#include <cstddef>
#include <functional>

namespace physical { struct Context; }
namespace physical::wu02 {
constexpr DWORD wireMagic=0x32305557; // WU02 on the little-endian wire
constexpr WORD wireVersion=1;
constexpr DWORD maxRaw=8;
enum class MemberRole { Unknown, Host, Shell, Guard, Auxiliary };
// Identity comes from one retained process object, never a snapshot name.
constexpr bool admitMember(MemberRole role,DWORD pid,ULONGLONG birth,bool productJob,bool outerJob,
                           DWORD hostPid,ULONGLONG hostBirth,DWORD shellPid,ULONGLONG shellBirth,
                           ULONGLONG bridgeBirth,DWORD wait,std::optional<DWORD> exitCode) noexcept {
    if(!pid || !birth || !bridgeBirth || birth<bridgeBirth || !productJob || !outerJob ||
       role==MemberRole::Unknown) return false;
    if(role==MemberRole::Host && (pid!=hostPid || birth!=hostBirth)) return false;
    if(role==MemberRole::Shell && (pid!=shellPid || birth!=shellBirth)) return false;
    if((pid==hostPid && role!=MemberRole::Host) || (pid==shellPid && role!=MemberRole::Shell)) return false;
    return wait==WAIT_TIMEOUT || (role==MemberRole::Guard && wait==WAIT_OBJECT_0 && exitCode==DWORD{0});
}
struct MemberIdentity {
    MemberRole role{};
    DWORD pid{};
    ULONGLONG birth{};
    constexpr bool operator==(const MemberIdentity&) const noexcept = default;
};
// Bind the first independently verified startup shell, not whichever shell
// happens to survive until Session::start returns.
struct StartupIdentities {
    MemberIdentity firstShell{};
    constexpr bool observe(MemberIdentity member,bool inner,bool outer,DWORD hostPid,ULONGLONG hostBirth,
                           ULONGLONG bridgeBirth,DWORD wait) noexcept {
        if(member.role!=MemberRole::Host && member.role!=MemberRole::Shell && member.role!=MemberRole::Auxiliary)
            return false;
        const auto expected=(!firstShell.pid && member.role==MemberRole::Shell)?member:firstShell;
        if(!admitMember(member.role,member.pid,member.birth,inner,outer,hostPid,hostBirth,
                        expected.pid,expected.birth,bridgeBirth,wait,std::nullopt)) return false;
        if(member.role==MemberRole::Shell) firstShell=member;
        return true;
    }
};
constexpr bool admitRetainedStartup(MemberIdentity prior,MemberIdentity current,bool present,
                                    bool inner,bool outer,DWORD hostPid,ULONGLONG hostBirth,
                                    DWORD shellPid,ULONGLONG shellBirth,ULONGLONG bridgeBirth,DWORD wait) noexcept {
    return present && prior==current && prior.role!=MemberRole::Guard &&
        admitMember(current.role,current.pid,current.birth,inner,outer,hostPid,hostBirth,
                    shellPid,shellBirth,bridgeBirth,wait,std::nullopt);
}
enum class Op : WORD { Hello=1, Focus=2, Prepare=3, Send=4, Cancel=5, Stop=6, Handoff=7 };
struct Header { DWORD magic; WORD version,op; DWORD seq,bytes; };
static_assert(sizeof(Header)==16 && sizeof(ULONG_PTR)==8);
struct Request { Header header{}; DWORD a{},b{}; };
struct Recipe { DWORD count; bool special; std::array<DWORD,maxRaw> codes; };
inline std::optional<Recipe> recipe(DWORD action) noexcept {
    constexpr DWORD up=0x10000u;
    switch(action) {
    case 1: return Recipe{4,true,{VK_MENU,VK_SPACE,VK_SPACE|up,VK_MENU|up}};
    case 2: return Recipe{2,false,{VK_F1,VK_F1|up}};
    case 3: return Recipe{2,false,{VK_F3,VK_F3|up}};
    case 4: return Recipe{8,false,{VK_CONTROL,VK_MENU,VK_SHIFT,'C','C'|up,VK_SHIFT|up,VK_MENU|up,VK_CONTROL|up}};
    case 5: return Recipe{4,false,{VK_MENU,'V','V'|up,VK_MENU|up}};
    default: return std::nullopt;
    }
}
inline bool guidText(std::wstring_view v,bool upper) noexcept {
    if(v.size()!=36) return false;
    for(size_t i=0;i<v.size();++i) {
        if(i==8 || i==13 || i==18 || i==23) {if(v[i]!=L'-') return false;}
        else if(!((v[i]>=L'0' && v[i]<=L'9') || (upper?v[i]>=L'A' && v[i]<=L'F':v[i]>=L'a' && v[i]<=L'f')))
            return false;
    }
    return true;
}
inline bool validRunId(std::wstring_view v) noexcept {return guidText(v,false);}
inline bool validTheme(std::wstring_view v) noexcept {
    return v==L"clay-light" || v==L"clay-dark" || v==L"blue-light" || v==L"blue-dark";
}
inline bool validDesktopName(std::wstring_view v) noexcept {
    return v.size()==47 && v.starts_with(L"CoopSoak-{") && v.back()==L'}' && guidText(v.substr(10,36),true);
}
enum class Phase { New, Ready, Prepared, Closed };
struct ProtocolState { Phase phase{Phase::New}; DWORD last{},prepared{}; };
inline bool accept(ProtocolState& s,const Header& h,DWORD a,DWORD b) noexcept {
    if(h.magic!=wireMagic || h.version!=wireVersion || !h.seq || s.last==MAXDWORD || h.seq!=s.last+1)
        return false;
    auto phase=s.phase;
    DWORD prepared=s.prepared;
    switch(static_cast<Op>(h.op)) {
    case Op::Hello:
        if(h.bytes || a || b || phase!=Phase::New) return false;
        phase=Phase::Ready;
        break;
    case Op::Focus:
        if(h.bytes || a || b || phase!=Phase::Ready) return false;
        break;
    case Op::Prepare:
        if(h.bytes!=8 || phase!=Phase::Ready || !recipe(a)) return false;
        phase=Phase::Prepared;prepared=h.seq;
        break;
    case Op::Send: case Op::Cancel:
        if(h.bytes!=4 || b || phase!=Phase::Prepared || a!=prepared) return false;
        phase=Phase::Ready;prepared=0;
        break;
    case Op::Handoff:
        if(h.bytes!=4 || b || (a!=1 && a!=2) || phase!=Phase::Ready) return false;
        break;
    case Op::Stop:
        if(h.bytes || a || b || phase!=Phase::Ready) return false;
        phase=Phase::Closed;
        break;
    default: return false;
    }
    s={phase,h.seq,prepared};
    return true;
}
inline ULONGLONG expiryBound(ULONGLONG start) noexcept {
    return start>~ULONGLONG(0)-500 ? 0 : start+500;
}
inline bool validSendWindow(ULONGLONG start,ULONGLONG begin,ULONGLONG end,ULONGLONG expiry) noexcept {
    return expiry && expiry==expiryBound(start) && begin>=start && end>=begin && end<expiry;
}
struct ReceiptProof {
    DWORD inserted{},rawCount{},productReceiptLen{},maskCount{};
    ULONGLONG sendBeginQpc{},sendEndQpc{},receiptQpc{};
    std::array<BYTE,maxRaw> raw{};
    std::array<BYTE,24> alt{};
};
inline bool validTransportReceipt(const Recipe& plan,const ReceiptProof& p) noexcept {
    if(!plan.count || plan.count>maxRaw || p.rawCount!=plan.count || p.inserted!=plan.count ||
       !p.sendBeginQpc || p.sendEndQpc<p.sendBeginQpc || p.receiptQpc<p.sendEndQpc) return false;
    for(DWORD i=0;i<maxRaw;++i) if(i<plan.count ? (p.raw[i]&~0x1fu)!=0 : p.raw[i]!=0) return false;
    if(!plan.special) {
        if(p.maskCount || p.productReceiptLen!=plan.count) return false;
        for(BYTE x:p.alt) if(x) return false;
        return true;
    }
    if(plan.count!=4 || p.productReceiptLen!=p.alt.size() || p.maskCount!=2 ||
       p.alt[4]!=2 || p.alt[5]!=2 || p.alt[6] || p.alt[7]) return false;
    for(DWORD i=0;i<4;++i) if(p.raw[i]!=p.alt[i] || !(p.raw[i]&1)) return false;
    ULONGLONG begin{},end{};
    std::memcpy(&begin,p.alt.data()+8,8);std::memcpy(&end,p.alt.data()+16,8);
    return begin>=p.sendBeginQpc && end>=begin && p.receiptQpc>=end;
}
struct HelloReply {
    DWORD status{1},bridgePid{},hostPid{},shellPid{};
    ULONGLONG anchor{},bridgeBorn{},hostBorn{},shellBorn{};
    LONG left{},top{},right{},bottom{};
};
struct ReadyReply {
    DWORD status{1},action{},bridgePid{},hostPid{},shellPid{},rawCount{},maskCount{},previousTick{};
    ULONGLONG anchor{},prepareSeq{},ticketGeneration{},expiresTick{},rawStampTick{};
    std::array<DWORD,maxRaw> codes{};
    std::array<ULONG_PTR,maxRaw> tags{};
    std::array<ULONG_PTR,2> maskTags{};
};
struct SendReply {
    DWORD status{1},action{},inserted{},rawCount{},productReceiptLen{},maskCount{},beforeTick{},afterTick{};
    ULONGLONG prepareSeq{},sendBeginQpc{},sendEndQpc{},sendBeginTick{},sendEndTick{},receiptQpc{};
    std::array<BYTE,maxRaw> rawReceipt{};
    std::array<BYTE,24> altReceipt{};
};
// An earlier exact-PID grant attempt belongs to the same original search
// SEND. It is distinct from post-receipt grant and never proves that the
// foreground permission survived physical input.
struct PregrantReply {
    DWORD status{},winerror{},targetPid{},prepareSequence{};
    ULONGLONG targetBirth{},ownerAnchor{},qpc{};
};
constexpr bool pregrantBeforeExpiry(ULONGLONG expiry,ULONGLONG now) noexcept {
    return expiry && now<expiry;
}
constexpr bool validSearchPregrant(const PregrantReply& p,DWORD pid,ULONGLONG birth,ULONGLONG anchor,
                                  ULONGLONG sequence,ULONGLONG sendBeginQpc) noexcept {
    return pid && pid!=ASFW_ANY && birth && anchor && sequence && sequence<=MAXDWORD && p.status==0 && !p.winerror &&
        p.targetPid==pid && p.targetBirth==birth && p.ownerAnchor==anchor && p.prepareSequence==sequence &&
        p.qpc && p.qpc<=sendBeginQpc;
}
struct HandoffReply {
    DWORD mode{},status{2},targetPid{},winerror{};
    ULONGLONG targetBirth{},ownerAnchor{},foregroundHwnd{},grantQpc{},receiptQpc{};
    PregrantReply pregrant{}; // zero only for OCR
};
static_assert(sizeof(PregrantReply)==40 && offsetof(HandoffReply,pregrant)==56 && sizeof(HandoffReply)==96);
static_assert(sizeof(HelloReply)==64 && sizeof(ReadyReply)==184 && sizeof(SendReply)==112);
static_assert(offsetof(ReadyReply,tags)==104 && offsetof(SendReply,rawReceipt)==80);

// Holds the existing PID-bound Kernel pipe across PREPARE/READY/SEND. No generic
// INPUT, coordinates or remote HWND enter the bridge. Destroy to disarm.
class PreparedInput {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    PreparedInput();
    ~PreparedInput();
    PreparedInput(const PreparedInput&)=delete;
    PreparedInput& operator=(const PreparedInput&)=delete;
    bool prepare(Context&,DWORD action,DWORD prepareSeq,DWORD previousTick,HANDLE controller,ReadyReply&);
    bool send(Context&,DWORD prepareSeq,HANDLE controller,SendReply&,
              const std::function<void(DWORD,ULONGLONG)>& searchPregrant={});
    void cancel() noexcept;
    ULONGLONG expires() const noexcept;
};
int runWu02Bridge(int argc,wchar_t** argv);
}
