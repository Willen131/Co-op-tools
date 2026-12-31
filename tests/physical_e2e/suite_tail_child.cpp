// Purpose: launch a release companion or isolated verifier helper.
// Entry: Child::start and physical::suite_tail_child.
// Scope: loopback ephemeral port or one new workspace file.
// Thread: child has no UI and exits if its parent pipe closes.
// Ownership: explicit inherited handles only, parent keeps the process handle.
// Failure: invalid arguments, redirected paths or broken pipes abort.
#include <winsock2.h>
#include "suite_tail.h"
#include "release_session.h"
namespace physical::tail {
bool Child::start(Context& c,const fs::path& exe,std::wstring args,const fs::path& directory,HANDLE in,HANDLE out) {
    if(process || !c.job || !exe.is_absolute() || !directory.is_absolute() || (!!in!=!!out)) return false;
    auto line=L"\""+exe.native()+L"\" "+args;
    STARTUPINFOEXW si{};
    si.StartupInfo.cb=sizeof(si);
    DWORD count=in?2:1;
    SIZE_T size{};
    InitializeProcThreadAttributeList(nullptr,count,0,&size);
    std::vector<BYTE> storage(size);
    HANDLE handles[]{in,out};
    si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if(!InitializeProcThreadAttributeList(si.lpAttributeList,count,0,&size)) return false;
    std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST,decltype(&DeleteProcThreadAttributeList)>
        list(si.lpAttributeList,DeleteProcThreadAttributeList);
    if(!UpdateProcThreadAttribute(list.get(),0,PROC_THREAD_ATTRIBUTE_JOB_LIST,
            &c.job,sizeof(c.job),nullptr,nullptr)) return false;
    if(in) {
        si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput=in;
        si.StartupInfo.hStdOutput=si.StartupInfo.hStdError=out;
        if(!UpdateProcThreadAttribute(list.get(),0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles,sizeof(handles),nullptr,nullptr)) return false;
    }
    PROCESS_INFORMATION pi{};
    auto flags=CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT;
    BOOL ok=CreateProcessW(exe.c_str(),line.data(),nullptr,nullptr,!!in,flags,nullptr,
        directory.c_str(),&si.StartupInfo,&pi);
    if(!ok) return false;
    process.reset(pi.hProcess);
    pid=pi.dwProcessId;
    CloseHandle(pi.hThread);
    return true;
}
}
namespace physical {
int suite_tail_child(int argc,wchar_t** argv) {
    if(argc!=3) return 2;
    auto work=fs::current_path();
    auto in=GetStdHandle(STD_INPUT_HANDLE),out=GetStdHandle(STD_OUTPUT_HANDLE);
    ULONG a{},b{};
    if(work.parent_path()!=root/L".build" || !work.filename().native().starts_with(L"physical-{") ||
       GetFileType(in)!=FILE_TYPE_PIPE || GetFileType(out)!=FILE_TYPE_PIPE ||
       !GetNamedPipeServerProcessId(in,&a) || !GetNamedPipeServerProcessId(out,&b) || a!=b ||
       !a || a==GetCurrentProcessId()) return 2;
    check_tree(work);
    unsigned short result{};
    auto locked=first::own(nullptr);
    SOCKET socketHandle=INVALID_SOCKET;
    if(!wcscmp(argv[2],L"lock")) {
        locked=first::own(CreateFileW(L"exclusive.tmp",GENERIC_READ|GENERIC_WRITE,0,nullptr,
                                     CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
        if(!locked) return 3;
        result=1;
    } else if(!wcscmp(argv[2],L"port")) {
        WSADATA data{};
        if(WSAStartup(MAKEWORD(2,2),&data)) return 3;
        socketHandle=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        sockaddr_in endpoint{};
        endpoint.sin_family=AF_INET;
        endpoint.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        int len=sizeof(endpoint);
        BOOL exclusive=TRUE;
        if(socketHandle==INVALID_SOCKET || setsockopt(socketHandle,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,
           reinterpret_cast<const char*>(&exclusive),sizeof(exclusive)) ||
           bind(socketHandle,reinterpret_cast<sockaddr*>(&endpoint),len) || listen(socketHandle,1) ||
           getsockname(socketHandle,reinterpret_cast<sockaddr*>(&endpoint),&len)) return 3;
        result=ntohs(endpoint.sin_port);
    } else return 2;
    DWORD n{};
    if(result && WriteFile(out,&result,sizeof(result),&n,nullptr) && n==sizeof(result)) {
        auto until=GetTickCount64()+45000;
        while(GetTickCount64()<until && PeekNamedPipe(in,nullptr,0,nullptr,&n,nullptr) && !n) Sleep(50);
    }
    if(socketHandle!=INVALID_SOCKET) { closesocket(socketHandle); WSACleanup(); }
    return 4;
}
}
