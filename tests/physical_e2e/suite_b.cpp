// Purpose: dispatch B01-B15 and validate release pipe traffic.
// Entry: suite_b.
// Scope: PID-bound public Kernel.v1 and Search.v1 only.
// Thread: foreground controller.
// Ownership: one short-lived pipe per request.
// Failure: transport failure or missing case evidence is fatal to that case.
#include "suite_b.h"
#include "release_session.h"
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
