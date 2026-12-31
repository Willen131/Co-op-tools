// Purpose: prove file unlock and port release using one verifier child per case.
// Entry: locksmith and port.
// Scope: only the current child's PID, no wildcard or port-based termination.
// Thread: foreground controller, confirmation scoped to its own PID lookup.
// Ownership: retain the process handle and pipe until evidence is collected.
// Failure: absent matching PID row prevents any termination command.
#include <winsock2.h>
#include <iphlpapi.h>
#include "suite_tail.h"
#include <thread>

namespace physical::tail {
namespace {
struct Probe {
    Child child;
    Handle keep=own(nullptr);
    FILETIME born{};
    bool verified(HANDLE job) const {
        if(!child.pid || child.pid!=GetProcessId(child.process.get()) ||
           WaitForSingleObject(child.process.get(),0)!=WAIT_TIMEOUT) return false;
        FILETIME created{},ended{},kernel{},user{};
        wchar_t actual[32768]{},expected[32768]{};
        DWORD size=32768;
        BOOL member{};
        return GetProcessTimes(child.process.get(),&created,&ended,&kernel,&user) &&
            CompareFileTime(&created,&born)==0 && IsProcessInJob(child.process.get(),job,&member) && member &&
            QueryFullProcessImageNameW(child.process.get(),0,actual,&size) &&
            GetModuleFileNameW(nullptr,expected,32768)==size && !_wcsicmp(actual,expected);
    }
    unsigned short start(Context& c,const wchar_t* kind) {
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        HANDLE r{},w{};
        if(!CreatePipe(&r,&w,&sa,0)) return 0;
        auto in=own(r); keep.reset(w);
        if(!CreatePipe(&r,&w,&sa,0)) return 0;
        auto read=own(r),out=own(w);
        wchar_t exe[32768]{};
        auto len=GetModuleFileNameW(nullptr,exe,32768);
        if(!len || len>=32768 || !child.start(c,exe,std::wstring(L"--b-tail-child ")+kind,
                c.work,in.get(),out.get())) return 0;
        FILETIME ended{},kernel{},user{};
        if(!GetProcessTimes(child.process.get(),&born,&ended,&kernel,&user) || !verified(c.job)) return 0;
        DWORD n{};
        unsigned short value{};
        if(!until(3500,[&]{return child.exited() || (PeekNamedPipe(read.get(),nullptr,0,nullptr,&n,nullptr)
            && n>=sizeof(value));}) || child.exited()) return 0;
        return ReadFile(read.get(),&value,sizeof(value),&n,nullptr) && n==sizeof(value)?value:0;
    }
};
bool ownerRow(HWND h,DWORD host,DWORD pid,unsigned short port=0) {
    if(!belongs(h,host)) return false;
    // Both D2D panels publish a summary only for one resolved row. A
    // title, a stale row or a partial port number must never authorize a kill.
    HWND summary=port?h:GetDlgItem(h,103);
    if(!belongs(summary,host) || (!port && GetParent(summary)!=h)) return false;
    DWORD_PTR n{};
    wchar_t line[4097]{};
    if(!SendMessageTimeoutW(summary,WM_GETTEXT,std::size(line),reinterpret_cast<LPARAM>(line),
            SMTO_ABORTIFHUNG|SMTO_BLOCK,200,&n) || !n || n>=std::size(line)-1) return false;
    const std::wstring_view row(line,n);
    if(row.find(std::format(L" PID {} ",pid))==row.npos) return false;
    if(!port) return true;
    const auto token=std::format(L" :{}",port);
    const auto start=row.find(token);
    if(start==row.npos) return false;
    const auto end=start+token.size();
    return end==row.size() || row[end]==L' ';
}
bool listener(unsigned short value,DWORD expectedPid) {
    DWORD bytes{};
    auto query=[&](void* table) {
        return GetExtendedTcpTable(table,&bytes,FALSE,AF_INET,TCP_TABLE_OWNER_PID_LISTENER,0);
    };
    if(query(nullptr)!=ERROR_INSUFFICIENT_BUFFER || !bytes || bytes>16*1024*1024) return false;
    std::vector<BYTE> data(bytes);
    if(query(data.data())!=NO_ERROR) return false;
    auto rows=reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(data.data());
    unsigned matches{};
    for(DWORD i=0;i<rows->dwNumEntries;++i) {
        const auto& row=rows->table[i];
        if(ntohs(static_cast<u_short>(row.dwLocalPort))!=value) continue;
        if(!expectedPid || row.dwOwningPid!=expectedPid || row.dwLocalAddr!=htonl(INADDR_LOOPBACK))
            return false;
        ++matches;
    }
    return matches==(expectedPid?1u:0u);
}
bool confirmed(Context& c,const Probe& p,HWND panel,unsigned short port) {
    const auto cls=L"CoopTools_AcrylicConfirmDialog_v1";
    const auto pid=p.child.pid;
    if(!belongs(panel,c.host_pid) || !foreground(panel) || visible(c.host_pid,cls) ||
        !p.verified(c.job) || !ownerRow(panel,c.host_pid,pid,port)) return false;
    bool accepted=false;
    std::jthread accept([&](std::stop_token stop){
        try {
            for(int i=0;i<500 && !stop.stop_requested() && !p.child.exited();++i) {
                auto h=visible(c.host_pid,cls);
                if(h && GetWindow(h,GW_OWNER)==panel && foreground(h) && !IsWindowEnabled(panel)) {
                    wchar_t title[128]{};
                    if(!port && (!GetWindowTextW(h,title,128) || wcscmp(title,L"确认强制解锁文件"))) return;
                    if(!ownerRow(panel,c.host_pid,pid,port) || (port && !listener(port,pid))) return;
                    for(auto vk:{VK_TAB,VK_RETURN}) {
                        if(!p.verified(c.job) || !belongs(h,c.host_pid) || GetWindow(h,GW_OWNER)!=panel ||
                           !foreground(h) || !PostMessageW(h,WM_KEYDOWN,vk,1)) return;
                    }
                    accepted=true;
                    return;
                }
                Sleep(10);
            }
        } catch(...) { return; }
    });
    bool sent=summon(c,port?30:27,(port?"kill pid:":"unlock_force ")+std::to_string(pid));
    accept.request_stop();
    accept.join();
    return accepted && sent;
}
}
Result locksmith(Context& c) {
    Probe p;
    if(p.start(c,L"lock")!=1) return {false,"exclusive child unavailable"};
    auto file=c.work/L"exclusive.tmp";
    auto open=[&]{return CreateFileW(file.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr);};
    auto raw=open();
    bool denied=raw==INVALID_HANDLE_VALUE && GetLastError()==ERROR_SHARING_VIOLATION;
    if(raw!=INVALID_HANDLE_VALUE) CloseHandle(raw);
    DWORD pid=p.child.pid; HWND panel{};
    bool row=denied && summon(c,27,"scan "+name(file)) && until(6000,[&]{
        panel=visible(c.host_pid,L"CoopTools.FileLocksmith");
        return ownerRow(panel,c.host_pid,pid);
    });
    DWORD code{};
    bool gone=row && activate(panel) && confirmed(c,p,panel,0) &&
        until(6500,[&]{return p.child.exited();}) && GetExitCodeProcess(p.child.process.get(),&code) &&
        code==ERROR_PROCESS_ABORTED;
    auto writer=own(gone?open():nullptr);
    close_window(panel,c.host_pid);
    return {bool(writer),std::format("sharing violation={} pid={} scanned={} writable={}",denied,pid,row,bool(writer))};
}
Result port(Context& c) {
    Probe p;
    auto value=p.start(c,L"port");
    if(value<1024 || !listener(value,p.child.pid)) return {false,"no exclusive loopback listener"};
    DWORD pid=p.child.pid; HWND panel{};
    bool row=summon(c,30,":port "+std::to_string(value)) && until(4000,[&]{
        panel=visible(c.host_pid,L"CoopTools.DevInspector.v1");
        return ownerRow(panel,c.host_pid,pid,value);
    });
    bool focused=row && activate(panel);
    bool confirmedOwner=focused && confirmed(c,p,panel,value);
    bool closed=confirmedOwner && until(2500,[&]{return p.child.exited();});
    DWORD code{};
    bool killed=closed && GetExitCodeProcess(p.child.process.get(),&code) && code==1;
    bool freePort=killed && until(1500,[&]{return listener(value,0);});
    close_window(panel,c.host_pid);
    return {freePort,std::format("127.0.0.1:{} pid={} scanned={} focused={} confirmed={} killed={} released={}",
        value,pid,row,focused,confirmedOwner,killed,freePort)};
}
}
