// Purpose: UTF-8/GBK/PDF fixture and local MCP file-hit verification.
// Entry: content, mcp.
// Scope: only generated documents and read-only release APIs.
// Thread: foreground controller and one release CLI child.
// Ownership: explicit standard handle inheritance list.
// Failure: exact results required, disabled external access fails.
#include "suite_b.h"
#include "clipboard_guard.h"
#include <iostream>
#include <cstdio>
#include <sstream>
namespace physical::first {
namespace {
std::string pdf(std::string anchor) {
    std::string body="BT /F1 18 Tf 50 100 Td ("+anchor+") Tj ET\n";
    std::string doc="%PDF-1.4\n",xref="xref\n0 6\n0000000000 65535 f \n";
    int number=0;
    auto object=[&](std::string data) {
        char row[32]{};
        sprintf_s(row,"%010u 00000 n \n",unsigned(doc.size()));
        xref+=row;
        doc+=std::to_string(++number)+" 0 obj\n"+data+"\nendobj\n";
    };
    object("<< /Type /Catalog /Pages 2 0 R >>");
    object("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    object("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 900 300] /Contents 4 0 R "
           "/Resources << /Font << /F1 5 0 R >> >> >> >>");
    object("<< /Length "+std::to_string(body.size())+" >>\nstream\n"+body+"endstream");
    object("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    return doc+xref+"trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n"+std::to_string(doc.size())+"\n%%EOF\n";
}
bool exact(const J& row,const fs::path& p) {
    auto path=row.value("path","");
    return path==name(p) || path=="\\\\?\\"+name(p);
}
std::string exchange_mcp(Context& c,std::string body) {
    auto config=c.work/L"mcp.json";
    J local={{"search",{{"externalApiEnabled",true},{"externalApiAllowedRoots",J::array({name(c.work)})}}}};
    wchar_t windows[32768]{};
    UINT count=GetWindowsDirectoryW(windows,32768);
    if(!count || count>=32768 || !write_new(config,local.dump())) return {};
    std::wstring env=L"COOP_CONFIG_PATH="+config.native()+L'\0';
    env+=L"SystemRoot=";
    env+=windows;
    env+=L'\0';
    auto tmp=c.work.parent_path()/L"tmp";
    env+=L"TEMP="+tmp.native()+L'\0';
    env+=L"TMP="+tmp.native()+L'\0';
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
    HANDLE input{},output{},a{},b{};
    if(!CreatePipe(&input,&a,&sa,8192)) return {};
    auto read=own(input),writer=own(a);
    if(!CreatePipe(&b,&output,&sa,8192)) return {};
    auto write=own(output),reader=own(b);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb=sizeof(si);
    si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput=input;
    si.StartupInfo.hStdOutput=si.StartupInfo.hStdError=output;
    SIZE_T size{};
    InitializeProcThreadAttributeList(nullptr,1,0,&size);
    std::vector<BYTE> storage(size);
    si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if(!InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&size)) return {};
    auto exe=c.release/L"coop-tools-cli.exe";
    std::wstring args=L"\""+exe.native()+L"\" mcp";
    PROCESS_INFORMATION pi{};
    HANDLE handles[]{input,output};
    bool ok=UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
             handles,sizeof(handles),nullptr,nullptr) && CreateProcessW(exe.c_str(),args.data(),nullptr,nullptr,TRUE,
             CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT|CREATE_UNICODE_ENVIRONMENT,
             env.data(),c.work.c_str(),&si.StartupInfo,&pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if(!ok) return {};
    auto child=own(pi.hProcess),thread=own(pi.hThread);
    read.reset();
    write.reset();
    DWORD n{};
    ok=body.size()<4096 && WriteFile(writer.get(),body.data(),DWORD(body.size()),&n,nullptr) && n==body.size();
    writer.reset();
    std::string result;
    auto start=Clock::now();
    while(ok && elapsed(start)<12000 && result.size()<=1048576) {
        DWORD bytes{};
        if(!PeekNamedPipe(reader.get(),nullptr,0,nullptr,&bytes,nullptr)) break;
        if(!bytes) { pump(3); continue; }
        char buffer[4096];
        if(!ReadFile(reader.get(),buffer,std::min<DWORD>(bytes,sizeof(buffer)),&n,nullptr) || !n) break;
        result.append(buffer,n);
    }
    DWORD code{};
    if(WaitForSingleObject(child.get(),500)!=WAIT_OBJECT_0) {
        TerminateProcess(child.get(),1);
        WaitForSingleObject(child.get(),1000);
        return {};
    }
    return ok && GetExitCodeProcess(child.get(),&code) && !code?result:std::string{};
}
}
namespace {
const std::string labels[]{"UTF-8","GBK","PDF"};
std::string anchor(const Fixtures& f,int i) {
    auto term="anchor"+f.token+std::to_string(i);
    std::erase(term,'-');
    return term;
}
Result probe_documents(Fixtures& f,Clock::time_point deadline) {
    auto root=f.c.work/("content-"+f.token);
    J evidence;
    int hits=0;
    for(int i=0;i<3;++i) {
        auto term=anchor(f,i);
        auto path=root/(labels[i]+(i==2?".pdf":".txt"));
        auto rows=search(f.c,{{"op","files"},{"root",name(root)},{"query","content:"+term},{"limit",5}},deadline);
        int line=-1;
        bool snippet=false;
        for(const auto& row:rows) if(exact(row,path)) {
            line=row.value("line",-1);
            std::string text=row.value("snippet","");
            snippet=text.find(term)!=text.npos && (i==2 || text.find("中文")!=text.npos);
        }
        hits+=rows.size()==1 && line==(i==2?1:2) && snippet;
        evidence[labels[i]]={{"line",line},{"snippet",snippet},{"count",rows.size()},{"reply",rows.is_array()}};
    }
    return {hits==3,evidence.dump()};
}
}
void prepare_documents(Fixtures& f) {
    auto root=f.c.work/("content-"+f.token);
    if(!fs::create_directory(root)) throw std::runtime_error("private search folder unavailable");
    for(int i=0;i<3;++i) {
        auto term=anchor(f,i);
        auto path=root/(labels[i]+(i==2?".pdf":".txt"));
        std::string bytes=i==0?"\xef\xbb\xbf测试\n中文 "+term:i==1?"\xb2\xe2\xca\xd4\n\xd6\xd0\xce\xc4 "+term:pdf(term);
        if(!write_new(path,bytes)) throw std::runtime_error("failed to create search document");
    }
}
void await_search(Fixtures& f,bool burst) {
    const auto start=Clock::now(),deadline=start+std::chrono::seconds(15);
    int attempt=0;
    do {
        if(!input_desktop() || !clipboard::unchanged()) throw std::runtime_error("search readiness interrupted");
        J evidence;
        auto hit=[&](const char* label,const fs::path& path,const char* op,int limit,bool single) {
            auto rows=search(f.c,{{"op",op},{"query",name(path.filename())},{"limit",limit}},deadline);
            const bool ok=rows.is_array() && (!single || rows.size()==1) &&
                std::any_of(rows.begin(),rows.end(),[&](const J& r){return exact(r,path) &&
                    r.value("name","")==name(path.filename()) && (r.value("kind","")=="file" || r.value("kind","")=="app");});
            evidence[label]={{"reply",rows.is_array()},{"count",rows.size()},{"exact",ok}};
            return ok;
        };
        bool ready=hit("source",f.source,"files",60,true);
        if(burst) ready&=hit("release",f.c.release/L"CoopTools.exe","files",200,false);
        else {
            ready&=hit("executable",f.executable,"files",60,true);
            ready&=hit("launcher",f.executable,"launcher",60,true);
        }
        const auto docs=probe_documents(f,deadline);
        evidence["content"]=J::parse(docs.detail);
        std::cerr<<"index probe "<<(burst?"C":"B")<<" attempt="<<++attempt<<" ms="<<elapsed(start)<<' '<<evidence.dump()<<std::endl;
        if(ready && docs.pass && Clock::now()<deadline) return;
        if(Clock::now()+std::chrono::milliseconds(100)>=deadline) break;
        pump(100);
    } while(Clock::now()<deadline);
    throw std::runtime_error(burst?"C fixture readiness timeout":"B fixture readiness timeout");
}
Result content(Fixtures& f) { return probe_documents(f,Clock::time_point::max()); }
Result mcp(Fixtures& f) {
    if(!fs::is_regular_file(f.source)) return {false,"MCP fixture absent"};
    J init={{"jsonrpc","2.0"},{"id",1},{"method","initialize"},{"params",{{"protocolVersion","2025-03-26"},
            {"capabilities",J::object()},{"clientInfo",{{"name","physical"},{"version","1"}}}}}};
    J args={{"query",name(f.source.filename())},{"root",name(f.c.work)},{"limit",2}};
    J call={{"jsonrpc","2.0"},{"id",2},{"method","tools/call"},
            {"params",{{"name","search_files"},{"arguments",args}}}};
    std::istringstream in(exchange_mcp(f.c,init.dump()+"\n"
        R"({"jsonrpc":"2.0","method":"notifications/initialized"})" "\n"+call.dump()+"\n"));
    std::string line;
    bool initialized=false,hit=false,disabled=false;
    while(std::getline(in,line)) {
        auto reply=J::parse(line,nullptr,false);
        if(!reply.is_object() || reply.value("jsonrpc","")!="2.0" || !reply["result"].is_object()) continue;
        auto& r=reply["result"];
        if(reply.value("id",0)==1) initialized=r.value("protocolVersion","")=="2025-03-26" && r.contains("serverInfo");
        if(!initialized || reply.value("id",0)!=2 || !r["structuredContent"].is_object()) continue;
        auto& data=r["structuredContent"];
        disabled=data.value("errorCode","")=="API_DISABLED";
        if(r.value("isError",false) || !data.value("ok",false)) continue;
        for(auto& row:data["results"]) if(exact(row,f.source)) hit=true;
    }
    return {initialized && hit,J{{"initialized",initialized},{"API_DISABLED",disabled},{"file_hit",hit}}.dump()};
}
}
