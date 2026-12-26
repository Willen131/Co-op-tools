// Purpose: Dispatch explicitly selected stress workloads and emit evidence.
// Entry: coop_stress_runner --self-test or --run MODE.
// Scope: canonical portable build on an isolated desktop.
// Thread: controller thread owns each session.
// Ownership: session lifetime bounds all product processes and handles.
// Failure: reject missing evidence or an unsafe target.
// Standalone ST-01 driver. No implicit run or candidate override.
#include "workloads.hpp"
#include <sstream>

int offline() {
    Session idle;
    require(members(idle.job.get()).empty(),"job initially empty");
    idle.drain();
    require(idle.report.at("failures").empty() && idle.report.at("job_total_processes")==0 &&
            !idle.report.contains("host_exit") && !idle.report.contains("shell_exit"),"prelaunch cleanup");
    std::istringstream log(
        "t_us=1 tool=7 stage=hook_message elapsed_us=1 status=0\n"
        "t_us=2 tool=7 stage=dispatched elapsed_us=1 status=4\n"
        "t_us=3 tool=29 stage=dispatched elapsed_us=1 status=0\n"
        "t_us=4 tool=29 stage=message elapsed_us=1 status=0\n"
        "t_us=5 tool=29 stage=dispatch elapsed_us=0 status=0\n"
        "t_us=6 tool=29 stage=dispatched elapsed_us=1 status=6\n");
    const auto counts=readReceipts(log);
    require(counts[7].hotkey.busy==1 && !counts[7].dispatchFailed(),"busy dispatch");
    const auto& picker=counts[29];
    require(picker.messages==1 && !picker.rejected && picker.warmup.total==1 &&
            picker.hotkey.total==1 && picker.hotkey.nonzero==1 && picker.dispatchFailed() &&
            picker.hotkey.report().at("dispatched_status").at("6")==1,"picker dispatch failure");
    const auto p=fs::path(L"D:\\Test\\sample.txt");
    J reply={{"ok",true},{"results",J::array({J{{"kind","file"},{"name","sample.txt"},{"path","\\\\?\\D:\\Test\\sample.txt"}}})}};
    require(exactMatch(reply,p) && !exactMatch(reply,L"D:\\Test2\\sample.txt"),"result identity");
    reply["results"][0]["kind"]="folder";
    require(!exactMatch(reply,p),"folder rejected");
    require(!sampleName(L".env.txt") && !sampleName(L"credential.txt") && sampleName(p),"sample filter");
    const auto bytes=fixtureBitmap();
    require(bytes.starts_with("BM") && bytes.size()==54+48*48*4,"bitmap");
    require(utf8(host)=="F:\\Co-op tools\\bin\\release\\CoopTools.exe","candidate path");
    require(Frame{}.command==1 && Frame{}.tool==10,"pin frame");
    std::set<View> views;
    for(int i=0;i<crossCount;++i) {
        require(i==0 || crossView(i)!=crossView(i-1),"cross repetition");
        views.insert(crossView(i));
    }
    require(views.size()==tools.size() && tools.size()*periods.size()*burstSize==1050,"stress plan");
    Timer timer;
    timer.wait(Clock::now()+5ms);
    std::cout<<"offline checks passed\n";
    return 0;
}
int wmain(int argc,wchar_t** argv) try {
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX);
    if(argc==2 && W(argv[1])==L"--self-test") return offline();
    const std::set<W> modes={L"smoke",L"search",L"focus",L"fault",L"theme",L"matrix",L"cross"};
    if(argc!=3 || W(argv[1])!=L"--run" || !modes.contains(argv[2])) {
        std::cerr<<"--self-test or --run smoke|search|focus|fault|theme|matrix|cross\n";
        return 64;
    }
    const auto mode=utf8(argv[2]);
    Session s;
    auto execute=[&] {
        s.prepare(mode);
        if(mode!="search") createFile(data/L"fixture.bmp",fixtureBitmap());
        s.start();
        s.report["before"]=resources(s);
        if(mode=="search") search(s);
        else if(mode=="focus") focus(s);
        else if(mode=="fault") faults(s);
        else if(mode=="theme") theme(s);
        else if(mode=="matrix" || mode=="cross") stress(s,mode=="cross");
        else {
            require(openView(s,View::Home)!=nullptr,"home unavailable");
            dismiss(s,View::Home);
            require(openView(s,View::Search)!=nullptr,"search unavailable");
            dismiss(s,View::Search);
        }
        s.report["after"]=resources(s);
        if(s.report["after"]["tcp_listeners_and_udp"]!=0) s.failure("unexpected bound endpoints");
        s.report["workload_finished"]=true;
    };
    try {execute();}
    catch(const Failure& e) {s.failure(e.reason);}
    catch(...) {s.failure("workload exception, details redacted");}
    if(s.ready) {
        try {
            s.shutdown();
            s.report["shutdown_finished"]=true;
            if(s.report.value("workload_finished",false) && (mode=="matrix" || mode=="cross")) receipts(s);
        }
        catch(const Failure& e) {s.failure(e.reason);}
        catch(...) {s.failure("cleanup exception, details redacted");}
        s.report["complete"]=s.report.value("workload_finished",false) && s.report.value("shutdown_finished",false);
        s.report["section_ok"]=s.report.at("complete")==true && s.report.at("failures").empty();
        s.save();
    }
    std::cerr<<s.report.at("failures").dump()<<'\n';
    return s.ready && s.report.at("section_ok")==true ? 0:1;
} catch(const Failure& e) {
    std::cerr<<e.reason<<'\n';
    return 2;
} catch(...) {
    std::cerr<<"driver exception, details redacted\n";
    return 2;
}
