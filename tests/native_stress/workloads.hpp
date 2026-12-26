// Purpose: Drive burst, cross-tool, search and theme workloads.
// Entry: coop_stress_runner --self-test or --run MODE.
// Scope: canonical portable build on an isolated desktop.
// Thread: controller thread owns each session.
// Ownership: session lifetime bounds all product processes and handles.
// Failure: reject missing evidence or an unsafe target.
#pragma once
#include "surfaces.hpp"
#include <map>

// TCP listeners and bound UDP endpoints only. Filter by live Job PID before
// recording counts. Never export addresses or other processes' endpoint data.
unsigned endpointCount(const Session& s) {
    unsigned count=0;
    for(auto af:{AF_INET,AF_INET6}) for(bool tcp:{true,false}) {
        ULONG bytes=0;
        std::vector<unsigned char> buffer;
        DWORD status=ERROR_INSUFFICIENT_BUFFER;
        for(int i=0;i<6 && status==ERROR_INSUFFICIENT_BUFFER;++i) {
            buffer.resize(bytes);
            void* p=buffer.empty()?nullptr:buffer.data();
            status=tcp?GetExtendedTcpTable(p,&bytes,FALSE,af,TCP_TABLE_OWNER_PID_LISTENER,0):
                       GetExtendedUdpTable(p,&bytes,FALSE,af,UDP_TABLE_OWNER_PID,0);
        }
        require(status==NO_ERROR && buffer.size()>=sizeof(DWORD),"endpoint inventory unavailable");
        auto visit=[&]<class Table>() {
            const auto table=reinterpret_cast<const Table*>(buffer.data());
            require(table->dwNumEntries<=(buffer.size()-offsetof(Table,table))/sizeof(table->table[0]),"endpoint table truncated");
            for(DWORD i=0;i<table->dwNumEntries;++i) {
                DWORD owner=table->table[i].dwOwningPid;
                if(owner && (owner==s.pid || owner==s.uid)) ++count;
            }
        };
        if(tcp && af==AF_INET) visit.operator()<MIB_TCPTABLE_OWNER_PID>();
        else if(tcp) visit.operator()<MIB_TCP6TABLE_OWNER_PID>();
        else if(af==AF_INET) visit.operator()<MIB_UDPTABLE_OWNER_PID>();
        else visit.operator()<MIB_UDP6TABLE_OWNER_PID>();
    }
    s.alive();
    return count;
}
J resources(const Session& s) {
    J r;
    for(auto h:{s.process.get(),s.ui.get()}) {
        DWORD n{};
        require(GetProcessHandleCount(h,&n)!=0,"handle count");
        auto& row=r[h==s.process.get()?"host":"shell"];
        row={{"handles",n},{"gdi",GetGuiResources(h,GR_GDIOBJECTS)},{"user",GetGuiResources(h,GR_USEROBJECTS)}};
    }
    r["tcp_listeners_and_udp"]=endpointCount(s);
    return r;
}
void theme(Session& s) {
    require(openView(s,View::Home)!=nullptr,"theme home unavailable");
    Sleep(1100);
    auto& report=s.report["theme"];
    report["rendered_switches"]="unmeasured";
    report["baseline"]=resources(s);
    for(int i=0;i<100;++i) {
        auto temp=data/L"stress-theme.tmp";
        createFile(temp,i%2?"clay light zh":"blue dark zh");
        require(MoveFileExW(temp.c_str(),(data/L"appearance.txt").c_str(),MOVEFILE_REPLACE_EXISTING)!=0,"theme replacement");
        Sleep(75);
        s.send(s.control,WM_NULL);
        report["writes"]=i+1;
        if(i%10==9) {
            report["samples"].push_back(resources(s));
            s.save();
        }
    }
    Sleep(1000);
    report["after"]=resources(s);
    bool grew=false;
    for(auto key:{"host","shell"}) for(auto counter:{"handles","gdi","user"}) {
        const int delta=report["after"][key][counter].get<int>()-report["baseline"][key][counter].get<int>();
        report["delta"][key][counter]=delta;
        if(delta>0) grew=true;
    }
    report["positive_growth"]=grew;
    if(grew) s.failure("positive resource delta after theme workload");
    dismiss(s,View::Home);
}

constexpr std::array periods{5,15,30};
constexpr int burstSize=50, crossCount=2000;
constexpr View crossView(int i) {
    // Coprime stride intentionally changes neighbors at every full group.
    return tools[static_cast<size_t>((i*3+i/7)%7)];
}
struct Timer {
    Handle timer=take(CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS));
    void wait(Clock::time_point due) {
        auto ticks=std::chrono::duration_cast<std::chrono::nanoseconds>(due-Clock::now()).count()/100;
        if(ticks<=0) return;
        LARGE_INTEGER time{};
        time.QuadPart=-ticks;
        require(SetWaitableTimer(timer.get(),&time,0,nullptr,nullptr,FALSE) &&
                WaitForSingleObject(timer.get(),1000)==WAIT_OBJECT_0,"interval timer");
    }
};
void stress(Session& s,bool cross) {
    Timer timer;
    auto& summary=s.report["stress"];
    // Independent controller probe only. Never sample pixels or report coordinates.
    checkDesktop(s.desk,s.desktop);
    {
        POINT ignored{};
        SetLastError(ERROR_SUCCESS);
        const bool ok=GetCursorPos(&ignored)!=FALSE;
        const DWORD error=ok?ERROR_SUCCESS:GetLastError();
        summary["runner_get_cursor_pos"]={{"ok",ok},{"error",error}};
    }
    summary["method"]="targeted host notifications, synthetic Kernel.v1 pin, WM_CLOSE";
    summary["visible_count_unit"]="distinct observed openings, coalescing allowed";
    summary["hardware_chords"]="unmeasured";
    std::array<unsigned,tools.size()> requested{},observed{};
    std::array<HWND,tools.size()> pending{};
    auto probe=[&](View v) {
        const auto index=static_cast<size_t>(v);
        auto t=target(s,v);
        auto h=t.find(s.desk);
        if(!h) {pending[index]=nullptr; return;}
        if(h!=pending[index]) {
            ++observed[index];
            s.post(h,WM_CLOSE);
            pending[index]=h;
        }
    };
    auto drain=[&] {
        for(auto v:tools) dismiss(s,v);
        pending.fill(nullptr);
        s.send(s.control,WM_NULL);
    };
    auto group=[&](View primary,int period,int count) {
        auto& row=summary["groups"].emplace_back();
        row={{"view",cross?"cross":label(primary)},{"target_ms",period},{"target_count",count}};
        auto start=Clock::now(),last=start;
        unsigned late=0;
        for(int i=0;i<count;++i) {
            auto v=cross?crossView(i):primary;
            const auto index=static_cast<size_t>(v);
            if(i) timer.wait(last+std::chrono::milliseconds(period));
            auto now=Clock::now();
            if(i) {
                const double interval=std::chrono::duration<double,std::milli>(now-last).count();
                row["interval_ms"].push_back(interval);
                if(interval>period+2) ++late;
            }
            last=now;
            requestView(s,v);
            ++requested[index];
            row["sent"]=i+1;
            if(v==View::Pin) {
                auto h=waitShown(s,v,1000);
                require(h!=nullptr,"pin not shown");
                ++observed[index];
                s.post(h,WM_CLOSE);
                auto t=target(s,v);
                require(until(1000,[&] {return !t.find(s.desk);}),"pin not dismissed");
            } else probe(v);
            if(cross && i) {
                const auto previous=crossView(i-1);
                if(previous!=View::Pin) probe(previous);
            }
            if(cross && i%250==249) {
                s.send(s.control,WM_NULL);
                summary["checkpoints"].push_back(resources(s));
                s.save();
            }
        }
        row["send_elapsed_ms"]=elapsed(start);
        row["intervals_over_target_plus_2ms"]=late;
        Sleep(250);
        for(auto v:tools) probe(v);
        Sleep(100);
        drain();
        s.save();
    };
    if(cross) group(View::Home,15,crossCount);
    else for(auto v:tools) for(auto period:periods) group(v,period,burstSize);
    for(auto v:tools) {
        const auto index=static_cast<size_t>(v);
        summary["views"][label(v)]={{"sent",requested[index]},{"openings_observed",observed[index]}};
        if(!observed[index]) s.failure(label(v));
    }
}
struct DispatchCounts {
    unsigned total{},nonzero{},busy{};
    std::map<std::string,unsigned> statuses;
    void add(unsigned status) {
        ++total;
        ++statuses[std::to_string(status)];
        if(status) ++nonzero;
        if(status==4) ++busy; // coop::Status::Busy, counted separately during bursts.
    }
    J report() const {
        return {{"dispatched",total},{"dispatched_nonzero",nonzero},
                {"dispatched_busy",busy},{"dispatched_status",statuses}};
    }
};
struct ToolReceipts {
    unsigned messages{},signals{},rejected{};
    DispatchCounts warmup,hotkey;
    bool dispatchFailed() const { return hotkey.nonzero!=hotkey.busy; }
};
std::array<ToolReceipts,33> readReceipts(std::istream& file) {
    std::array<ToolReceipts,33> counts{};
    for(std::string line;std::getline(file,line);) {
        unsigned id{},status{};
        char stage[40]{};
        require(sscanf_s(line.c_str(),"t_us=%*llu tool=%u stage=%39s elapsed_us=%*llu status=%u",
                         &id,stage,static_cast<unsigned>(sizeof(stage)),&status)==3 && id<counts.size(),
                "malformed hotkey diagnostic");
        auto& tool=counts[id];
        auto key=std::string_view(stage);
        if(key=="message" || key=="hook_message") ++tool.messages;
        if(key=="signaled" && !status) ++tool.signals;
        if(key=="reject") ++tool.rejected;
        // Host preparation also logs dispatched. Split at each tool's first message.
        if(key=="dispatched") (tool.messages?tool.hotkey:tool.warmup).add(status);
    }
    require(file.eof() && !file.bad(),"hotkey diagnostic read failed");
    return counts;
}
void receipts(Session& s) {
    auto& summary=s.report["stress"];
    std::ifstream file(s.run/L"data"/L"hotkey-diag.log");
    require(file.good(),"missing hotkey diagnostics");
    const auto counts=readReceipts(file);
    for(auto v:tools) {
        if(v==View::Pin) continue; // Each pin requires a matching ACK in summonPin.
        auto id=std::array{0,1,20,12,7,29}[static_cast<size_t>(v)];
        auto& row=summary["views"][label(v)];
        const auto& tool=counts[id];
        unsigned actual=v==View::Home?tool.signals:tool.messages;
        row["host_received"]=actual;
        row["rejected"]=tool.rejected;
        row["warmup"]=tool.warmup.report();
        row["hotkey"]=tool.hotkey.report();
        if(actual!=row.at("sent") || tool.rejected) s.failure("host receipt mismatch");
        if(tool.dispatchFailed()) s.failure("hotkey dispatch failed");
        // Home and Search use show() directly. Other accepted messages invoke Dispatch.
        if(v!=View::Home && v!=View::Search && tool.hotkey.total+tool.rejected!=actual)
            s.failure("hotkey dispatch count mismatch");
    }
}
