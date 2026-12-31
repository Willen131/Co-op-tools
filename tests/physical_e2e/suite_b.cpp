// Purpose: dispatch B01-B15 and validate release pipe traffic.
// Entry: suite_b.
// Scope: PID-bound public Kernel.v1 and Search.v1 only.
// Thread: foreground controller.
// Ownership: one short-lived pipe per request.
// Failure: transport failure or missing case evidence is fatal to that case.
#include "suite_b.h"
#include "release_session.h"
#include "wu02_bridge.h"
#include <algorithm>
#include "../../include/coop/PhysicalInput.h"
#include "clipboard_guard.h"
#include <objbase.h>
#include <iostream>
namespace physical::first {
namespace {
struct Pipe {
    Handle h=own(nullptr);
    Handle event=own(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    Clock::time_point deadline;
    Pipe(Context& c,const wchar_t* endpoint,Clock::time_point end=Clock::time_point::max()):deadline(end) {
        until(1500,[&]{
            if(Clock::now()>=deadline) return true;
            h=own(CreateFileW(endpoint,GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr));
            return h!=nullptr;
        });
        ULONG pid{};
        if(!event || !h || !GetNamedPipeServerProcessId(h.get(),&pid) || pid!=c.host_pid) h.reset();
    }
    bool io(void* buffer,DWORD left,bool send) {
        if(!h) return false;
        auto p=static_cast<char*>(buffer);
        auto start=Clock::now();
        while(left) {
            if(Clock::now()>=deadline) return false;
            OVERLAPPED op{};
            op.hEvent=event.get();
            if(!ResetEvent(op.hEvent)) return false;
            DWORD n{};
            BOOL done=send?WriteFile(h.get(),p,left,&n,&op):ReadFile(h.get(),p,left,&n,&op);
            if(!done) {
                if(GetLastError()!=ERROR_IO_PENDING) return false;
                struct Pending {
                    HANDLE handle;
                    OVERLAPPED* op;
                    ~Pending() {
                        if(!op) return;
                        DWORD ignored{};
                        CancelIoEx(handle,op);
                        GetOverlappedResult(handle,op,&ignored,TRUE);
                    }
                } pending{h.get(),&op};
                // Wake on either pipe completion or GUI work (including the
                // synchronous password check sent to the verifier Edit).
                for(;;) {
                    auto remaining=10000-int(elapsed(start));
                    if(deadline!=Clock::time_point::max()) remaining=std::min(remaining,
                        int(std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count()));
                    if(remaining<=0) return false;
                    auto ready=MsgWaitForMultipleObjectsEx(1,&op.hEvent,DWORD(remaining),QS_ALLINPUT,MWMO_INPUTAVAILABLE);
                    if(ready==WAIT_OBJECT_0) break;
                    if(ready!=WAIT_OBJECT_0+1) return false;
                    pump(0);
                }
                if(!GetOverlappedResult(h.get(),&op,&n,FALSE)) return false;
                pending.op=nullptr;
            }
            if(!n || n>left || elapsed(start)>12000) return false;
            p+=n;
            left-=n;
        }
        return true;
    }
};
struct Frame {
    DWORD magic=0x504f4f43;
    WORD version=1,command=1,tool{},status{};
    DWORD seq{},length{};
};
static_assert(sizeof(Frame)==20);
}
bool summon(Context& c,WORD tool,std::string body) {
    Pipe p(c,LR"(\\.\pipe\CoopTools.Kernel.v1)");
    static DWORD sequence{};
    Frame req{},reply{};
    req.tool=tool;
    req.seq=++sequence;
    req.length=DWORD(body.size());
    return p.io(&req,sizeof(req),true) && p.io(body.data(),req.length,true) &&
        p.io(&reply,sizeof(reply),false) && reply.magic==req.magic && reply.version==1 &&
        reply.command==32768 && reply.seq==req.seq && reply.status==0;
}
J search(Context& c,const J& request,Clock::time_point deadline) {
    Pipe p(c,LR"(\\.\pipe\CoopTools.Search.v1)",deadline);
    auto body=request.dump();
    DWORD n=DWORD(body.size());
    if(!p.io(&n,4,true) || !p.io(body.data(),n,true) || !p.io(&n,4,false) || !n || n>1048576) return {};
    body.resize(n);
    char read=1;
    if(!p.io(body.data(),n,false) || !p.io(&read,1,true)) return {};
    auto reply=J::parse(body,nullptr,false);
    if(!reply.is_object() || !reply.value("ok",false) || !reply["results"].is_array()) return {};
    if(request.value("op","")=="status") return reply;
    return std::move(reply["results"]);
}
}
namespace physical {
extern Context* activeSession;
DWORD eventCode(const INPUT&);
UINT sendFixtureInput(UINT count,INPUT* packet,int size) {
    using namespace coop::physical_input;
    if(!activeSession || !packet || !count || count>maxBatch || size!=sizeof(INPUT) ||
       !privateDesktop(GetCurrentThreadId())) return 0;
    DWORD foreground{};
    auto target=GetForegroundWindow();
    if(!GetWindowThreadProcessId(target,&foreground)) return 0;
    if(foreground!=GetCurrentProcessId() && foreground!=activeSession->host_pid &&
       foreground!=activeSession->shell_pid) return 0;
    // Ordinary foreground controls and registered Alt+V need no hook exception.
    if(foreground==activeSession->shell_pid || foreground==activeSession->host_pid ||
       (packet[0].type==INPUT_MOUSE && packet[0].mi.dwFlags==MOUSEEVENTF_LEFTDOWN &&
        count==2 && packet[1].type==INPUT_MOUSE && packet[1].mi.dwFlags==MOUSEEVENTF_LEFTUP) ||
       (count==4 && eventCode(packet[0])==VK_MENU && eventCode(packet[1])=='V' &&
        eventCode(packet[2])==keyboardCode('V',true) && eventCode(packet[3])==keyboardCode(VK_MENU,true))) {
        for(UINT i=0;i<count;++i) {
            if(packet[i].type==INPUT_KEYBOARD) { if(packet[i].ki.dwExtraInfo) return 0; }
            else if(packet[i].type!=INPUT_MOUSE || packet[i].mi.dwExtraInfo) return 0;
        }
        return GetForegroundWindow()==target && input_desktop()?SendInput(count,packet,size):0;
    }
    first::Pipe pipe(*activeSession,LR"(\\.\pipe\CoopTools.Kernel.v1)");
    Header request{},reply{};
    DWORD codes[maxBatch]{};
    ULONG_PTR tags[maxBatch]{};
    struct Erase { ULONG_PTR* p; ~Erase(){SecureZeroMemory(p,sizeof(tags));} } erase{tags};
    for(UINT i=0;i<count;++i) {
        codes[i]=eventCode(packet[i]);
        if(!validCode(codes[i]) || (packet[i].type==INPUT_MOUSE ?
            (packet[i].mi.time || packet[i].mi.dwExtraInfo) :
            (packet[i].ki.dwExtraInfo || (packet[i].ki.dwFlags&KEYEVENTF_UNICODE)))) return 0;
    }
    request.length=count*sizeof(DWORD);
    request.sequence=GetTickCount();
    if(!pipe.io(&request,sizeof(request),true) || !pipe.io(codes,request.length,true) ||
       !pipe.io(&reply,sizeof(reply),false) || reply.magic!=request.magic || reply.version!=1 ||
       reply.command!=32768 || reply.sequence!=request.sequence || reply.status ||
       reply.length!=count*sizeof(ULONG_PTR) || !pipe.io(tags,reply.length,false) ||
       !privateDesktop(GetCurrentThreadId()) || GetForegroundWindow()!=target) return 0;
    INPUT batch[2*maxBatch]{};
    UINT ends[maxBatch]{},total=0;
    INPUT prefix{};
    for(UINT i=0;i<count;++i) {
        if(packet[i].type==INPUT_KEYBOARD) {
            batch[total]=packet[i];
            batch[total++].ki.dwExtraInfo=tags[i];
        }
        else {
            // Windows drops (0,0) relative moves even with NOCOALESCE. Use
            // the previous absolute position, including moves in this batch.
            if(!prefix.mi.dwFlags) {
                POINT p{};
                if(!GetCursorPos(&p)) {SecureZeroMemory(batch,sizeof(batch));return 0;}
                prefix.mi.dwFlags=MOUSEEVENTF_MOVE|MOUSEEVENTF_ABSOLUTE|MOUSEEVENTF_VIRTUALDESK|MOUSEEVENTF_MOVE_NOCOALESCE;
                prefix.mi.dx=MulDiv(p.x-GetSystemMetrics(SM_XVIRTUALSCREEN),65535,GetSystemMetrics(SM_CXVIRTUALSCREEN)-1);
                prefix.mi.dy=MulDiv(p.y-GetSystemMetrics(SM_YVIRTUALSCREEN),65535,GetSystemMetrics(SM_CYVIRTUALSCREEN)-1);
            }
            batch[total]=prefix;
            batch[total++].mi.dwExtraInfo=DWORD(tags[i]>>32);
            batch[total]=packet[i];
            batch[total++].mi.dwExtraInfo=DWORD(tags[i]);
            if(packet[i].mi.dwFlags&MOUSEEVENTF_MOVE) prefix=packet[i];
        }
        ends[i]=total;
    }
    const UINT inserted=SendInput(total,batch,size);
    SecureZeroMemory(batch,sizeof(batch));
    UINT sent=0;
    while(sent<count && ends[sent]<=inserted) ++sent;
    SecureZeroMemory(tags,sizeof(tags));
    BYTE receipt[maxBatch]{};
    const auto start=first::Clock::now();
    bool complete=false;
    do {
        BYTE check=2;
        if(!pipe.io(&check,1,true) || !pipe.io(receipt,count,false)) break;
        complete=inserted==total;
        for(UINT i=0;i<sent;++i) {
            unsigned required=packet[i].type==INPUT_MOUSE ? 1u<<unsigned(Consumer::Gesture) : 0u;
            if(codes[i]==VK_SPACE || codes[i]==VK_F1) required=1u<<unsigned(Consumer::Hotkeys);
            if(codes[i]=='K' || codes[i]=='Z') required=1u<<unsigned(Consumer::Presentation);
            if(!receipt[i] || (receipt[i]&required)!=required) complete=false;
        }
        if(complete || GetForegroundWindow()!=target) break;
        pump(1);
    } while(first::elapsed(start)<80);
    BYTE done=1;
    const bool ended=pipe.io(&done,1,true);
    // Preserve the actual count for key release and audio rollback on failure.
    if(!ended || !complete) {
        activeSession->inputFailed=true;
        std::cerr<<"input receipt sent="<<sent<<" ended="<<ended<<" code="<<codes[0]<<" seen=";
        for(UINT i=0;i<count;++i) std::cerr<<int(receipt[i])<<',';
        std::cerr<<std::endl;
    }
    return sent;
}
void suite_b_tail(Context&);
void wait_for_index(Context& c) {
    using namespace first;
    auto start=Clock::now();
    require(until(120000,[&]{
        if(!input_desktop() || !clipboard::unchanged()) throw std::runtime_error("index warmup interrupted");
        const auto status=search(c,{{"op","status"}});
        return status.is_object() && status.value("userFullReady",false) && status.value("userVolumes",0)>0;
    }),"fixed drive index not ready");
    std::cerr<<"fixed drive index ready ms="<<elapsed(start)<<std::endl;
}
void suite_b(Context& c) {
    using namespace first;
    c.fixtureToken=guid();
    Fixtures fixtures{c};
    prepare_search(fixtures);
    await_search(fixtures,false);
    HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    Result (*cases[])(Fixtures&)={file_search,content,launcher,dialog,quicklook,mcp,snip,annotation,
                                  scroll,pin,groups,ocr,translate,recorder,zoom};
    int i=0;
    for(auto run:cases) {
        Result result{false,"desktop, clipboard or target unavailable"};
        try {
            CaseGuard reset{c,result};
            if(!input_desktop()) result.detail="inactive desktop";
            else if(!clipboard::unchanged()) result.detail="clipboard ownership or sequence changed";
            else if(!belongs(c.target,GetCurrentProcessId())) result.detail="checkerboard owner changed";
            else result=run(fixtures);
        } catch(...) { result={false,"fixture, system or protocol exception"}; }
        ++i;
        c.record((i<10?"B0":"B")+std::to_string(i),result.pass,result.detail);
    }
    if(SUCCEEDED(hr)) CoUninitialize();
    suite_b_tail(c);
}
}


namespace physical::wu02 {
namespace {
ULONGLONG counter() noexcept {
    LARGE_INTEGER q{};
    return QueryPerformanceCounter(&q) && q.QuadPart>0 ? static_cast<ULONGLONG>(q.QuadPart) : 0;
}
bool lastTick(DWORD& tick) noexcept {
    LASTINPUTINFO info{sizeof(info)};
    if(!GetLastInputInfo(&info)) return false;
    tick=info.dwTime;return true;
}
bool ownerAnchor(const Context& c,bool released=true) noexcept {
    if(!coop::physical_input::privateDesktop(GetCurrentThreadId()) || !c.target ||
       GetForegroundWindow()!=c.target || !IsWindowVisible(c.target) || IsIconic(c.target)) return false;
    DWORD pid{};
    const DWORD tid=GetWindowThreadProcessId(c.target,&pid);
    GUITHREADINFO gui{sizeof(gui)};
    if(tid!=GetCurrentThreadId() || pid!=GetCurrentProcessId() || !GetGUIThreadInfo(tid,&gui) || gui.hwndFocus!=c.target)
        return false;
    if(released) for(int key=1;key<256;++key) if(GetAsyncKeyState(key)&0x8000) return false;
    return true;
}
}
struct PreparedInput::Impl {
    Recipe plan{};
    DWORD action{},seq{},previous{};
    HWND target{};
    DWORD hostPid{};
    ULONGLONG armBegin{},expiry{},stamp{};
    std::array<ULONG_PTR,maxRaw+2> tags{};
    std::unique_ptr<first::Pipe> pipe;
    ~Impl(){SecureZeroMemory(tags.data(),sizeof(tags));}
};
PreparedInput::PreparedInput()=default;
PreparedInput::~PreparedInput()=default;
void PreparedInput::cancel() noexcept {impl.reset();}
ULONGLONG PreparedInput::expires() const noexcept {return impl?impl->expiry:0;}

bool PreparedInput::prepare(Context& c,DWORD action,DWORD seq,DWORD previousTick,HANDLE controller,ReadyReply& reply) {
    using namespace coop::physical_input;
    if(impl || !seq || !c.host_pid || !controller || WaitForSingleObject(controller,0)!=WAIT_TIMEOUT || !ownerAnchor(c)) return false;
    DWORD clock{};
    const auto selected=recipe(action);
    if(!selected || !lastTick(clock) || clock!=previousTick) return false;
    auto t=std::make_unique<Impl>();
    t->plan=*selected;t->action=action;t->seq=seq;t->previous=clock;t->target=c.target;t->hostPid=c.host_pid;
    t->armBegin=GetTickCount64();t->expiry=expiryBound(t->armBegin);
    if(!t->expiry) return false;
    const auto limit=first::Clock::now()+std::chrono::milliseconds(500);
    t->pipe=std::make_unique<first::Pipe>(c,LR"(\\.\pipe\CoopTools.Kernel.v1)",limit);
    const DWORD tagCount=t->plan.count+(t->plan.special?2u:0u);
    coop::physical_input::Header req{},ack{};
    req.command=t->plan.special?WORD(0x702):verifier_nonce;
    req.sequence=seq;req.length=t->plan.count*DWORD(sizeof(DWORD));
    if(!t->pipe->io(&req,sizeof(req),true) || !t->pipe->io(t->plan.codes.data(),req.length,true) ||
       !t->pipe->io(&ack,sizeof(ack),false) || ack.magic!=req.magic || ack.version!=req.version ||
       ack.command!=32768 || ack.tool || ack.status || ack.sequence!=seq || ack.length!=tagCount*sizeof(ULONG_PTR) ||
       !t->pipe->io(t->tags.data(),ack.length,false)) return false;
    for(DWORD i=0;i<tagCount;++i) {
        if(!t->tags[i] || t->tags[i]==SELF_TAG) return false;
        for(DWORD j=0;j<i;++j) if(t->tags[i]==t->tags[j]) return false;
    }
    t->stamp=GetTickCount64();
    while((!DWORD(t->stamp) || DWORD(t->stamp)==previousTick) && t->stamp<t->expiry) {pump(1);t->stamp=GetTickCount64();}
    if(!DWORD(t->stamp) || DWORD(t->stamp)==previousTick || WaitForSingleObject(controller,0)!=WAIT_TIMEOUT || !validSendWindow(t->armBegin,t->stamp,t->stamp,t->expiry) ||
       !ownerAnchor(c) || !lastTick(clock) || clock!=previousTick) return false;
    reply.action=action;reply.bridgePid=GetCurrentProcessId();reply.hostPid=c.host_pid;reply.shellPid=c.shell_pid;
    reply.rawCount=t->plan.count;reply.maskCount=t->plan.special?2u:0u;reply.previousTick=clock;
    reply.anchor=reinterpret_cast<ULONG_PTR>(t->target);reply.prepareSeq=seq;
    // Dedicated WU02 send-clock format discriminator, not a product generation.
    reply.ticketGeneration=0x43313901u;reply.expiresTick=t->expiry;reply.rawStampTick=t->stamp;
    reply.codes=t->plan.codes;
    std::copy_n(t->tags.data(),t->plan.count,reply.tags.data());
    if(t->plan.special) std::copy_n(t->tags.data()+t->plan.count,2,reply.maskTags.data());
    impl=std::move(t);reply.status=0;return true;
}

bool PreparedInput::send(Context& c,DWORD seq,HANDLE controller,SendReply& reply,
                         const std::function<void(DWORD,ULONGLONG)>& searchPregrant) {
    auto ticket=std::move(impl);
    if(!ticket) return false;
    auto& t=*ticket;
    reply.prepareSeq=t.seq;reply.action=t.action;reply.rawCount=t.plan.count;reply.maskCount=t.plan.special?2u:0u;
    if(seq!=t.seq || c.target!=t.target || c.host_pid!=t.hostPid || !controller || WaitForSingleObject(controller,0)!=WAIT_TIMEOUT || !ownerAnchor(c) ||
       !lastTick(reply.beforeTick) || reply.beforeTick!=t.previous) return false;
    INPUT batch[maxRaw]{};
    struct Erase {INPUT* p;~Erase(){SecureZeroMemory(p,sizeof(INPUT)*maxRaw);}} erase{batch};
    for(DWORD i=0;i<t.plan.count;++i) {
        const auto code=t.plan.codes[i];
        batch[i].type=INPUT_KEYBOARD;
        batch[i].ki.wVk=WORD(code&255u);
        batch[i].ki.dwFlags=(code&0x10000u)?KEYEVENTF_KEYUP:0;
        batch[i].ki.dwExtraInfo=t.tags[i];
    }
    const auto check=GetTickCount64();
    if(!validSendWindow(t.armBegin,check,check,t.expiry) || !ownerAnchor(c) ||
       !lastTick(reply.beforeTick) || reply.beforeTick!=t.previous) return false;
    if(t.action==1 && searchPregrant) {
        // The exact original ticket and all of its nonce, clock and anchor
        // preconditions have passed. Authorize before any raw edge, then
        // independently recheck expiry, focus and input clock. No early
        // permission claim can relax the physical SEND proof below.
        searchPregrant(t.seq,t.expiry);
        const auto afterGrant=GetTickCount64();
        if(!validSendWindow(t.armBegin,afterGrant,afterGrant,t.expiry) || !ownerAnchor(c) ||
           !lastTick(reply.beforeTick) || reply.beforeTick!=t.previous) return false;
    }
    reply.sendBeginTick=GetTickCount64();reply.sendBeginQpc=counter();
    if(!reply.sendBeginQpc || WaitForSingleObject(controller,0)!=WAIT_TIMEOUT || !validSendWindow(t.armBegin,reply.sendBeginTick,reply.sendBeginTick,t.expiry)) return false;
    // Give the batch its actual SEND tick, not its earlier PREPARE tick.
    // The terminal key-up retains time=0 for the OS to stamp at injection;
    // its authenticated event time, not callback time alone, proves a carry.
    const DWORD stamp=DWORD(reply.sendBeginTick);
    if(!stamp || stamp==t.previous) return false;
    for(DWORD i=0;i+1<t.plan.count;++i) batch[i].ki.time=stamp;
    reply.inserted=SendInput(t.plan.count,batch,sizeof(INPUT));
    reply.sendEndQpc=counter();reply.sendEndTick=GetTickCount64();
    // A partial batch can never pass. Release only keys actually submitted,
    // only while the original private owner anchor still owns the input focus.
    if(reply.inserted<t.plan.count && reply.inserted && ownerAnchor(c,false)) {
        bool down[256]{};
        for(DWORD i=0;i<reply.inserted;++i) down[t.plan.codes[i]&255u]=(t.plan.codes[i]&0x10000u)==0;
        for(DWORD i=0;i<t.plan.count;++i) if((t.plan.codes[i]&0x10000u) && down[t.plan.codes[i]&255u]) {
            if(!ownerAnchor(c,false)) break;
            (void)SendInput(1,batch+i,sizeof(INPUT));
        }
    }
    const DWORD receiptSize=t.plan.special?24u:t.plan.count;
    const auto pollEnd=first::Clock::now()+std::chrono::milliseconds(80);
    do {
        if(!coop::physical_input::privateDesktop(GetCurrentThreadId()) || GetTickCount64()>=t.expiry) break;
        BYTE op=2;
        std::array<BYTE,24> snapshot{};
        if(!t.pipe->io(&op,1,true) || !t.pipe->io(snapshot.data(),receiptSize,false)) break;
        reply.productReceiptLen=receiptSize;reply.receiptQpc=counter();
        if(t.plan.special) reply.altReceipt=snapshot;
        std::copy_n(snapshot.data(),t.plan.count,reply.rawReceipt.data());
        bool observed=true;
        if(t.plan.special) {
            observed=reply.altReceipt[4]==2;
            for(DWORD i=0;i<t.plan.count;++i) observed=observed && (reply.rawReceipt[i]&1);
            if(reply.altReceipt[4]==3) break;
        } else {
            // A registered hotkey may not need a hook exception; the observer
            // separately requires its real product WM_HOTKEY route and scene.
            for(DWORD i=0;i<t.plan.count;++i) observed=observed && reply.rawReceipt[i]!=0;
            if(GetForegroundWindow()!=t.target) break;
        }
        if(observed || reply.inserted!=t.plan.count) break;
        pump(1);
    } while(first::Clock::now()<pollEnd);
    BYTE done=1;
    const bool ended=t.pipe->io(&done,1,true);
    const bool clockKnown=lastTick(reply.afterTick);
    ReceiptProof proof{reply.inserted,reply.rawCount,reply.productReceiptLen,reply.maskCount,
        reply.sendBeginQpc,reply.sendEndQpc,reply.receiptQpc,reply.rawReceipt,reply.altReceipt};
    const bool ok=ended && clockKnown && WaitForSingleObject(controller,0)==WAIT_TIMEOUT && coop::physical_input::privateDesktop(GetCurrentThreadId()) && GetTickCount64()<t.expiry &&
        validSendWindow(t.armBegin,reply.sendBeginTick,reply.sendEndTick,t.expiry) && validTransportReceipt(t.plan,proof);
    if(ok) reply.status=0;
    else c.inputFailed=true;
    return ok;
}
}
