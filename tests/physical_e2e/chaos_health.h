// Purpose: verify live job members, responsiveness and endpoint counts.
// Entry: chaos::health.
// Scope: host and companions in this run's assigned job only.
// Thread: one monitor per controller or observer thread.
// Ownership: query-only handles, no endpoint addresses retained.
// Failure: missing tables, changed roster or timeout are fatal.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "release_session.h"
#include "handle_port_audit.h"
#include <set>
#include <map>
#include <algorithm>

namespace physical::chaos {
inline constexpr unsigned warmMinutes=0;
using Roster=std::set<DWORD>;

template<class Table>
unsigned count_rows(const std::vector<BYTE>& bytes,const Roster& ids) {
    require(bytes.size()>=offsetof(Table,table),"endpoint header");
    auto table=reinterpret_cast<const Table*>(bytes.data());
    require(table->dwNumEntries<=(bytes.size()-offsetof(Table,table))/sizeof(table->table[0]),
        "truncated endpoint table");
    unsigned count{};
    for (DWORD i=0;i<table->dwNumEntries;++i) count+=ids.contains(table->table[i].dwOwningPid);
    return count;
}
inline unsigned endpoints(const Roster& ids) {
    unsigned count{};
    for (auto af:{AF_INET,AF_INET6}) for (bool tcp:{false,true}) {
        DWORD result=ERROR_INSUFFICIENT_BUFFER;
        std::vector<BYTE> bytes;
        DWORD n{};
        for (int retry=0;retry<6 && result==ERROR_INSUFFICIENT_BUFFER;++retry) {
            bytes.resize(n);
            result=tcp ? GetExtendedTcpTable(bytes.data(),&n,FALSE,af,TCP_TABLE_OWNER_PID_LISTENER,0) :
                         GetExtendedUdpTable(bytes.data(),&n,FALSE,af,UDP_TABLE_OWNER_PID,0);
        }
        require(result==NO_ERROR,"TCP/UDP tables unavailable");
        if (tcp) count+=af==AF_INET ? count_rows<MIB_TCPTABLE_OWNER_PID>(bytes,ids)
                                    : count_rows<MIB_TCP6TABLE_OWNER_PID>(bytes,ids);
        else count+=af==AF_INET ? count_rows<MIB_UDPTABLE_OWNER_PID>(bytes,ids)
                                : count_rows<MIB_UDP6TABLE_OWNER_PID>(bytes,ids);
    }
    return count;
}
struct Monitor {
    Roster ids;
    DWORD total{};
    std::map<DWORD,DWORD> counts;
    unsigned checks{}, listeners{};
    void health(Context& ctx) {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        alignas(8) BYTE buffer[2048]{};
        auto list=reinterpret_cast<const JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buffer);
        require(QueryInformationJobObject(ctx.job,JobObjectBasicAccountingInformation,&info,sizeof(info),nullptr)
            && QueryInformationJobObject(ctx.job,JobObjectBasicProcessIdList,buffer,sizeof(buffer),nullptr)
            && list->NumberOfProcessIdsInList==info.ActiveProcesses && list->NumberOfAssignedProcesses==
                list->NumberOfProcessIdsInList && list->NumberOfProcessIdsInList<=
                (sizeof(buffer)-offsetof(JOBOBJECT_BASIC_PROCESS_ID_LIST,ProcessIdList))/sizeof(ULONG_PTR),"job accounting");
        Roster current;
        for (DWORD i=0;i<list->NumberOfProcessIdsInList;++i) {
            auto id=DWORD(list->ProcessIdList[i]);
            current.insert(id);
            auto proc=take(OpenProcess(PROCESS_QUERY_INFORMATION|SYNCHRONIZE,FALSE,id));
            DWORD n{};
            require(WaitForSingleObject(proc.get(),0)==WAIT_TIMEOUT && GetProcessHandleCount(proc.get(),&n),
                    "job process lost");
            counts[id]=n;
        }
        if (ids.empty()) { ids=current; total=info.TotalProcesses; }
        require(current==ids && total==info.TotalProcesses && current.contains(ctx.host_pid)
            && current.contains(ctx.shell_pid),"job member exited or restarted");
        struct Probe { const Roster& ids; DWORD host,shell; bool seenHost{},seenShell{}; };
        Probe probe{ids,ctx.host_pid,ctx.shell_pid};
        require(EnumWindows([](HWND w,LPARAM data)->BOOL {
            auto& p=*reinterpret_cast<Probe*>(data);
            DWORD id{};
            if (!GetWindowThreadProcessId(w,&id) || !p.ids.contains(id)) return TRUE;
            wchar_t cls[96]{};
            GetClassNameW(w,cls,96);
            bool control=id==p.host && !wcscmp(cls,L"CoopTools.Host.v1");
            bool ui=id==p.shell && !wcscmp(cls,L"Zed::Window");
            if (control || ui || IsWindowVisible(w)) {
                DWORD_PTR ignored{};
                if (!SendMessageTimeoutW(w,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,1000,&ignored))
                    return FALSE;
            }
            p.seenHost|=control;
            p.seenShell|=ui;
            return TRUE;
        },reinterpret_cast<LPARAM>(&probe)) && probe.seenHost && probe.seenShell,"window hung or missing");
        listeners+=endpoints(ids);
        ++checks;
    }
};
}
