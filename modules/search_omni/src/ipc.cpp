// Purpose: Bounded overlapped local exchanges
// Entry: Broker::start
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#include "search.h"
#include "user_index.h"
#include <coop/platform_win.h>
#include <winrt/base.h>
namespace coop::search_omni {
namespace {
bool io(HANDLE pipe,HANDLE stop,void* buf,DWORD bytes,bool write=false) {
    UniqueHandle event(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    if(!event) return false;
    auto start=GetTickCount64();
    auto ptr=static_cast<char*>(buf);
    do {
        if(stop && WaitForSingleObject(stop,0)!=WAIT_TIMEOUT) return false;
        OVERLAPPED ov{};
        ov.hEvent=event.get();
        ResetEvent(ov.hEvent);
        DWORD done{};
        BOOL ok=!buf?ConnectNamedPipe(pipe,&ov):write?WriteFile(pipe,ptr,bytes,&done,&ov):ReadFile(pipe,ptr,bytes,&done,&ov);
        if(!ok) {
            auto error=GetLastError();
            if(!buf && error==ERROR_PIPE_CONNECTED) return true;
            if(error!=ERROR_IO_PENDING) return false;
            HANDLE events[]{event.get(),stop};
            auto elapsed=GetTickCount64()-start;
            DWORD ms=!buf?INFINITE:elapsed>=3000?0:static_cast<DWORD>(3000-elapsed);
            if(WaitForMultipleObjects(stop?2:1,events,FALSE,ms)!=WAIT_OBJECT_0) {
                CancelIoEx(pipe,&ov);
                GetOverlappedResult(pipe,&ov,&done,TRUE);
                return false;
            }
            if(!GetOverlappedResult(pipe,&ov,&done,FALSE)) return false;
        }
        if(!buf) return true;
        if(!done || done>bytes) return false;
        ptr+=done;
        bytes-=done;
    } while(bytes);
    return true;
}
// One frame per connection. A second byte or EOF while searching cancels only this connection.
class DisconnectWatch {
    HANDLE pipe;
    UniqueHandle event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    OVERLAPPED ov{};
    char byte{};
    PTP_WAIT wait{};
    bool pending{};
    static void CALLBACK closed(PTP_CALLBACK_INSTANCE,void* ctx,PTP_WAIT,TP_WAIT_RESULT) noexcept {
        static_cast<SearchCancellation*>(ctx)->next();
    }
public:
    DisconnectWatch(HANDLE handle,SearchCancellation& cancel):pipe(handle) {
        if(!event) return;
        ov.hEvent=event.get();
        wait=CreateThreadpoolWait(closed,&cancel,nullptr);
        if(!wait) return;
        if(!ReadFile(pipe,&byte,1,nullptr,&ov) && GetLastError()==ERROR_IO_PENDING) {
            pending=true;
            SetThreadpoolWait(wait,event.get(),nullptr);
        } else cancel.next();
    }
    ~DisconnectWatch() {
        if(wait) {
            SetThreadpoolWait(wait,nullptr,nullptr);
            WaitForThreadpoolWaitCallbacks(wait,TRUE);
            CloseThreadpoolWait(wait);
        }
        if(pending) {
            CancelIoEx(pipe,&ov);
            DWORD n{};
            GetOverlappedResult(pipe,&ov,&n,TRUE);
        }
    }
};
// Raw volume handles stay on the indexing threads. Never elevate an IPC client's file reads.
}
bool UserContext::enter() {
        HANDLE raw{};
        if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&raw)) return false;
        UniqueHandle process(raw);
        TOKEN_ELEVATION info{};
        DWORD n{};
        if(!GetTokenInformation(raw,TokenElevation,&info,sizeof(info),&n)) return false;
        if(!info.TokenIsElevated) return true;
        TOKEN_LINKED_TOKEN linked{};
        if(!GetTokenInformation(raw,TokenLinkedToken,&linked,sizeof(linked),&n)) return false;
        UniqueHandle medium(linked.LinkedToken);
        if(!GetTokenInformation(medium.get(),TokenElevation,&info,sizeof(info),&n) || info.TokenIsElevated) return false;
        active=ImpersonateLoggedOnUser(medium.get())!=FALSE;
        return active;
}
namespace {
bool send(HANDLE pipe,HANDLE stop,std::string& bytes) {
    DWORD size=static_cast<DWORD>(bytes.size());
    return io(pipe,stop,&size,4,true) && io(pipe,stop,bytes.data(),size,true);
}
}
void publish(HANDLE stop,const Str& reply,std::string bytes) {
    if(reply.empty() || WaitForSingleObject(stop,0)!=WAIT_TIMEOUT) return;
    auto pipe=platform_win::open_user_pipe(L"Search.Reply."+reply);
    if(pipe) send(pipe.value().get(),stop,bytes);
}
bool Broker::start(std::shared_ptr<Engine> engine,View endpoint) {
    if(worker.joinable()) return true;
    stop.reset(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    auto created=platform_win::create_user_pipe(endpoint);
    if(!created || !stop) return false;
    pipe=std::move(created).value();
    users=engine->users;
    worker=std::jthread([this,engine]{
        struct Runtime {
            HRESULT result=RoInitialize(RO_INIT_MULTITHREADED);
            ~Runtime(){if(SUCCEEDED(result)){winrt::clear_factory_cache();RoUninitialize();}}
        } runtime;
        while(WaitForSingleObject(stop.get(),0)==WAIT_TIMEOUT && io(pipe.get(),stop.get(),nullptr,0)) {
            try {
                DWORD n{};
                if(io(pipe.get(),stop.get(),&n,4) && n && n<=65536) {
                    std::string bytes(n,0);
                    if(io(pipe.get(),stop.get(),bytes.data(),n)) {
                        auto token=cancel.next();
                        if(WaitForSingleObject(stop.get(),0)!=WAIT_TIMEOUT) break;
                        try {
                            DisconnectWatch disconnect(pipe.get(),cancel);
                            auto request=parse(bytes,ToolId::Invalid);
                            UserContext context;
                            if(request.op==L"status" || context.enter()) bytes=engine->run(request,token);
                            else bytes=R"({"ok":false,"error":"access_denied"})";
                        }
                        catch(...) {bytes=R"({"ok":false,"error":"invalid_request"})";}
                        if(send(pipe.get(),stop.get(),bytes)) {
                            char ack;
                            io(pipe.get(),stop.get(),&ack,1);
                        }
                    }
                }
            } catch(...) {}
            DisconnectNamedPipe(pipe.get());
        }
    });
    return true;
}
Broker::~Broker() {
    if(stop) SetEvent(stop.get());
    cancel.next();
    if(worker.joinable()) worker.join();
    if(auto u=users.lock()) u->stopPreindex();
}
}
