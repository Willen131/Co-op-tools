// Purpose: Authenticate the host PID and exchange bounded pipe frames.
// Entry: coop_stress_runner --self-test or --run MODE.
// Scope: canonical portable build on an isolated desktop.
// Thread: controller thread owns each session.
// Ownership: session lifetime bounds all product processes and handles.
// Failure: reject missing evidence or an unsafe target.
// Bounded local IPC. Never send a byte until the server matches the live host.
#pragma once
#include "session.hpp"
#include <deque>

struct Pipe {
    Handle pipe{nullptr,CloseHandle};
    Handle event=take(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    Pipe(const Session& s,const wchar_t* endpoint) {
        require(until(5000,[&] {
            s.alive();
            auto h=CreateFileW(endpoint,GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr);
            if(h==INVALID_HANDLE_VALUE) {
                auto err=GetLastError();
                require(err==ERROR_FILE_NOT_FOUND || err==ERROR_PIPE_BUSY,"pipe connection failed");
                return false;
            }
            pipe.reset(h);
            ULONG server{};
            require(GetNamedPipeServerProcessId(h,&server) && server==s.pid,"foreign pipe server");
            identity(s.process.get(),s.job.get(),host);
            return true;
        }),"pipe unavailable");
    }
    void transfer(void* ptr,DWORD remaining,bool write) {
        auto p=static_cast<char*>(ptr);
        const auto start=GetTickCount64();
        while(remaining) {
            OVERLAPPED ov{};
            ov.hEvent=event.get();
            require(ResetEvent(ov.hEvent)!=0,"pipe event");
            DWORD count{};
            BOOL ok=write ? WriteFile(pipe.get(),p,remaining,&count,&ov) : ReadFile(pipe.get(),p,remaining,&count,&ov);
            if(!ok) {
                require(GetLastError()==ERROR_IO_PENDING,"pipe transfer");
                auto age=GetTickCount64()-start;
                if(age>=10000 || WaitForSingleObject(ov.hEvent,static_cast<DWORD>(10000-age))!=WAIT_OBJECT_0) {
                    CancelIoEx(pipe.get(),&ov);
                    GetOverlappedResult(pipe.get(),&ov,&count,TRUE);
                    throw Failure{"pipe timeout"};
                }
                require(GetOverlappedResult(pipe.get(),&ov,&count,FALSE)!=0,"pipe completion");
            }
            require(count && count<=remaining,"short frame");
            remaining-=count;
            p+=count;
        }
    }
};
J exchangeSearch(const Session& s,const J& request) {
    Pipe pipe(s,searchPipe);
    auto body=request.dump();
    require(!body.empty() && body.size()<=65536,"bad search request");
    DWORD n=static_cast<DWORD>(body.size());
    pipe.transfer(&n,4,true);
    pipe.transfer(body.data(),n,true);
    pipe.transfer(&n,4,false);
    require(n && n<=1048576,"bad search response length");
    std::string json(n,0);
    pipe.transfer(json.data(),n,false);
    char ack=1;
    pipe.transfer(&ack,1,true);
    auto result=J::parse(json,nullptr,false);
    require(result.is_object(),"bad search response");
    return result;
}
struct Frame {
    char magic[4]={'C','O','O','P'};
    uint16_t version=1, command=1, tool=10, status=0;
    uint32_t seq=1,size=0;
};
static_assert(sizeof(Frame)==20 && offsetof(Frame,seq)==12);
std::string fixtureBitmap() {
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    info.biSize=sizeof(info);
    info.biWidth=info.biHeight=48;
    info.biPlanes=1;
    info.biBitCount=32;
    info.biSizeImage=48*48*4;
    file.bfType=0x4d42;
    file.bfOffBits=sizeof(file)+sizeof(info);
    file.bfSize=file.bfOffBits+info.biSizeImage;
    std::string bytes(reinterpret_cast<char*>(&file),sizeof(file));
    bytes.append(reinterpret_cast<char*>(&info),sizeof(info));
    for(int i=0;i<48*48;++i) bytes.append(i%2?"\x80\x30\x55\xff":"\x90\xdd\x77\xff",4);
    return bytes;
}
void summonPin(const Session& s) {
    static uint32_t seq{};
    Pipe pipe(s,kernelPipe);
    auto body="file "+utf8(data/L"fixture.bmp");
    Frame request;
    request.seq=++seq;
    request.size=static_cast<uint32_t>(body.size());
    pipe.transfer(&request,sizeof(request),true);
    pipe.transfer(body.data(),request.size,true);
    Frame expected,received;
    expected.seq=request.seq;
    expected.command=32768;
    expected.tool=0;
    pipe.transfer(&received,sizeof(received),false);
    require(!memcmp(&received,&expected,sizeof(expected)),"pin not acknowledged");
}
bool allowedName(const fs::path& p) {
    auto name=p.filename().native();
    if(name.size()<5 || name.size()>120 || name[0]==L'.' || name[0]==L'$' ||
       name.find_first_of(L":~*?<>|\"\\/\r\n")!=W::npos) return false;
    CharLowerBuffW(name.data(),static_cast<DWORD>(name.size()));
    for(auto word:{L"pass",L"key",L"token",L"cookie",L"vault",L"secret",L"login",L"credential",L"private",
                   L"appdata",L"system volume information",L"programdata",L"windows",L"config",L"隐私",L"密码"})
        if(name.find(word)!=W::npos) return false;
    return true;
}
bool sampleName(const fs::path& p) {
    if(!allowedName(p)) return false;
    for(auto ext:{L".png",L".jpg",L".bmp",L".ico",L".md",L".svg",L".txt",L".pdf",L".cpp",L".rs",
                  L".html",L".css",L".mp3",L".mp4",L".webp",L".zip",L".exe",L".dll"})
        if(!_wcsicmp(p.extension().c_str(),ext)) return true;
    return false;
}
// Breadth-first, metadata only, never follow links or recall cloud placeholders.
fs::path sample(wchar_t drive) {
    W volume=W(1,drive)+L":\\";
    if(GetDriveTypeW(volume.c_str())!=DRIVE_FIXED) return {};
    std::deque<std::pair<fs::path,unsigned>> dirs;
    if(drive==L'C') {
        auto home=fs::path(envValue(L"USERPROFILE"));
        if(home.parent_path()!=fs::path(L"C:\\Users")) return {};
        checkTree(home);
        for(auto part:{L"Downloads",L"Desktop",L"Pictures",L"Documents",L"Videos",L"Music",L""})
            dirs.emplace_back(part[0]?home/part:home,0);
    } else dirs.emplace_back(volume,0);
    unsigned budget=20000;
    const auto deadline=Clock::now()+5s;
    while(!dirs.empty() && budget && Clock::now()<deadline) {
        auto [dir,depth]=dirs.front();
        dirs.pop_front();
        if(!plain(dir,true)) continue;
        WIN32_FIND_DATAW entry{};
        auto h=FindFirstFileExW((dir/L"*").c_str(),FindExInfoBasic,&entry,FindExSearchNameMatch,nullptr,0);
        if(h==INVALID_HANDLE_VALUE) continue;
        std::unique_ptr<void,decltype(&FindClose)> guard(h,FindClose);
        do {
            if(!budget || Clock::now()>=deadline) break;
            --budget;
            if(entry.dwFileAttributes&(FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM|FILE_ATTRIBUTE_REPARSE_POINT|
                FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_ENCRYPTED|FILE_ATTRIBUTE_RECALL_ON_OPEN|FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS))
                continue;
            auto p=dir/entry.cFileName;
            if(!allowedName(p) || p.native().size()>235) continue;
            if(entry.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) {
                if(depth<5 && dirs.size()<2048 && p!=out && p!=data) dirs.emplace_back(p,depth+1);
            } else if((entry.nFileSizeHigh || entry.nFileSizeLow) && sampleName(p)) return p;
        } while(FindNextFileW(h,&entry));
    }
    return {};
}
bool exactMatch(const J& response,const fs::path& p) {
    if(!response.is_object() || response.value("ok",false)!=true ||
       !response.contains("results") || !response.at("results").is_array()) return false;
    const auto plainName=utf8(p);
    const auto extended="\\\\?\\"+plainName;
    for(auto& row:response.at("results")) {
        if(!row.is_object() || row.value("name","")!=utf8(p.filename())) continue;
        auto path=row.value("path","");
        if((path==plainName || path==extended) && (row.value("kind","")=="file" || row.value("kind","")=="app"))
            return true;
    }
    return false;
}
FILE_ID_INFO diskIdentity(const fs::path& p) {
    checkTree(p.parent_path());
    require(plain(p,false),"sample unavailable");
    auto handle=take(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                 nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    FILE_ID_INFO id{};
    require(GetFileInformationByHandleEx(handle.get(),FileIdInfo,&id,sizeof(id))!=0,"file ID unavailable");
    return id;
}
void search(Session& s) {
    auto& r=s.report["search"];
    r["external_protocol"]="Search.v1 files";
    r["default_all_matched"]=false;
    unsigned matched=0;
    std::array<fs::path,4> targets;
    for(unsigned i=0;i<4;++i) {
        auto& row=r[std::string(1,"CDEF"[i])];
        row={{"selected",false},{"default_hit",false},{"scoped_hit",false},{"same_on_disk",false}};
        try {
            targets[i]=sample(L"CDEF"[i]);
            row["selected"]=!targets[i].empty();
        } catch(...) {row["selection_error"]=true;}
    }
    // Give an in-progress production index a chance to finish. Never send the root
    // on the default query. A separate scoped match only helps diagnose a miss.
    for(int attempt=0;attempt<5 && matched<4;++attempt) {
        if(attempt) Sleep(3000);
        for(unsigned i=0;i<4;++i) {
            auto& row=r[std::string(1,"CDEF"[i])];
            const auto& p=targets[i];
            if(p.empty() || row.at("default_hit")==true) continue;
            try {
                const auto before=diskIdentity(p);
                J request={{"op","files"},{"query",utf8(p.filename())},{"limit",200}};
                row["attempts"]=attempt+1;
                auto start=Clock::now();
                const auto result=exchangeSearch(s,request);
                row["elapsed_ms"]=elapsed(start);
                const bool hit=exactMatch(result,p);
                if(!hit && !attempt) {
                    request["root"]=utf8(p.parent_path());
                    row["scoped_hit"]=exactMatch(exchangeSearch(s,request),p);
                }
                auto after=diskIdentity(p);
                const bool same=before.VolumeSerialNumber==after.VolumeSerialNumber &&
                    !memcmp(&before.FileId,&after.FileId,sizeof(after.FileId));
                row["same_on_disk"]=same;
                if(hit && same) { row["default_hit"]=true; ++matched; }
            } catch(const Failure& e) {row["error"]=e.reason;}
              catch(...) {row["error"]="request failed";}
        }
        s.save();
    }
    r["default_all_matched"]=matched==4;
    if(matched!=4) s.failure("incomplete unscoped four-drive search");
}
void faults(Session& s) {
    for(int i=0;i<4;++i) {
        const bool kernel=i%2!=0;
        {
            Pipe pipe(s,kernel?kernelPipe:searchPipe);
            DWORD bad=0xffffffffu;
            if(kernel && i>1) {
                Frame frame;
                frame.size=bad;
                pipe.transfer(&frame,sizeof(frame),true);
            } else pipe.transfer(&bad,i<2?1u:4u,true);
        }
        if(kernel) {
            // A real, synthetic file request checks dispatch after disconnect.
            summonPin(s);
            Target pin{s.pid,L"CoopTools.Pin",nullptr};
            require(until(3000,[&]{return pin.find(s.desk)!=nullptr;}),"pin after malformed frame");
            s.post(pin.found,WM_CLOSE);
            require(until(2000,[&]{return !pin.find(s.desk);}),"pin close");
        } else {
            auto response=exchangeSearch(s,J{{"op","files"},{"query","stprobeA.txt"}});
            require(exactMatch(response,data/L"search-fixtures"/L"stprobeA.txt"),"search recovery");
        }
        s.send(s.control,WM_NULL);
        s.report["recovered"].push_back(std::array{"search_partial","kernel_partial","search_oversize","kernel_oversize"}[i]);
    }
}
