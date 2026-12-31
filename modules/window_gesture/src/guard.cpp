// Purpose: Start the co-located key guard with an overlapped private pipe
// Entry: src/guard.cpp
// Layer: L4 window_gesture
// Thread: UI-Thread and hook pump
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#include "guard.h"
#include <coop/foundation.h>
#include <atomic>
#include <cwchar>
#include <utility>
#ifdef COOP_TEST_OBSERVE_KEYGUARD
void coopTestObserveKeyGuardLaunch(HANDLE,DWORD) noexcept;
#endif
namespace coop::window_gesture {
namespace {
constexpr DWORD kGuardWriteTimeoutMs=50;

bool createOverlappedGuardPipe(foundation::UniqueHandle& outRead,
                               foundation::UniqueHandle& outWrite) noexcept {
    HANDLE rawToken{};
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&rawToken)) return false;
    foundation::UniqueHandle token(rawToken);
    alignas(TOKEN_USER) BYTE userBuf[sizeof(TOKEN_USER)+SECURITY_MAX_SID_SIZE]{};
    DWORD needed{};
    if(!GetTokenInformation(token.get(),TokenUser,userBuf,sizeof(userBuf),&needed)) return false;
    PSID sid=reinterpret_cast<const TOKEN_USER*>(userBuf)->User.Sid;
    alignas(ACL) BYTE aclBuf[256]{};
    auto* acl=reinterpret_cast<PACL>(aclBuf);
    SECURITY_DESCRIPTOR sd{};
    if(!InitializeAcl(acl,sizeof(aclBuf),ACL_REVISION) ||
       !AddAccessAllowedAce(acl,ACL_REVISION,FILE_GENERIC_READ|FILE_GENERIC_WRITE,sid) ||
       !InitializeSecurityDescriptor(&sd,SECURITY_DESCRIPTOR_REVISION) ||
       !SetSecurityDescriptorDacl(&sd,TRUE,acl,FALSE) ||
       !SetSecurityDescriptorControl(&sd,SE_DACL_PROTECTED,SE_DACL_PROTECTED)) return false;
    SECURITY_ATTRIBUTES serverSa{sizeof(serverSa),&sd,FALSE};
    SECURITY_ATTRIBUTES clientSa{sizeof(clientSa),&sd,TRUE};
    static std::atomic<unsigned long long> seq{0};
    wchar_t pipeName[128]{};
    swprintf_s(pipeName,L"\\\\.\\pipe\\CoopTools.KeyGuard.%lu.%llu.%llu",
               GetCurrentProcessId(),GetTickCount64(),seq.fetch_add(1,std::memory_order_relaxed)+1);
    foundation::UniqueHandle writeEnd(CreateNamedPipeW(
        pipeName,
        PIPE_ACCESS_OUTBOUND|FILE_FLAG_FIRST_PIPE_INSTANCE|FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,
        1,4096,4096,0,&serverSa));
    if(!writeEnd) return false;
    foundation::UniqueHandle readEnd(CreateFileW(
        pipeName,GENERIC_READ,0,&clientSa,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!readEnd) return false;
    OVERLAPPED ov{};
    if(!ConnectNamedPipe(writeEnd.get(),&ov) && GetLastError()!=ERROR_PIPE_CONNECTED) {
        if(GetLastError()==ERROR_IO_PENDING) {
            (void)CancelIoEx(writeEnd.get(),&ov);
            DWORD ignored{};
            (void)GetOverlappedResult(writeEnd.get(),&ov,&ignored,TRUE);
        }
        return false;
    }
    outRead=std::move(readEnd);
    outWrite=std::move(writeEnd);
    return true;
}

bool writeMaskBounded(HANDLE pipe,HANDLE ev,const KeyMask& data,DWORD timeoutMs) noexcept {
    if(!pipe || !ev) return false;
    (void)ResetEvent(ev);
    OVERLAPPED ov{};
    ov.hEvent=ev;
    DWORD n{};
    if(!WriteFile(pipe,&data,sizeof(data),&n,&ov)) {
        if(GetLastError()!=ERROR_IO_PENDING) return false;
        if(WaitForSingleObject(ev,timeoutMs)!=WAIT_OBJECT_0 ||
           !GetOverlappedResult(pipe,&ov,&n,FALSE)) {
            (void)CancelIoEx(pipe,&ov);
            DWORD cancelled{};
            (void)GetOverlappedResult(pipe,&ov,&cancelled,TRUE);
            return false;
        }
    }
    return n==sizeof(data);
}
const wchar_t* defaultGuardPath() noexcept {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static wchar_t path[32768]{};
    static bool ready = false;
    (void)InitOnceExecuteOnce(&once, [](PINIT_ONCE, PVOID, PVOID*) noexcept -> BOOL {
        const DWORD len = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
        if (!len || len >= std::size(path)) return TRUE;
        wchar_t* base = wcsrchr(path, L'\\');
        if (!base || (base - path) > 32730) return TRUE;
        if (wcscpy_s(base + 1, std::size(path) - static_cast<size_t>(base + 1 - path),
                     L"CoopTools_KeyGuard.exe") == 0) {
            ready = true;
        }
        return TRUE;
    }, nullptr, nullptr);
    return ready ? path : nullptr;
}
} // namespace

ExitGuard::~ExitGuard() {
    if(writer) CloseHandle(writer);
    if(process) CloseHandle(process);
    if(writeEvent) CloseHandle(writeEvent);
}
bool ExitGuard::launch(const wchar_t* path) noexcept {
    if(!writeEvent) {
        writeEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if(!writeEvent) return false;
    }
    foundation::UniqueHandle input,output;
    if(!createOverlappedGuardPipe(input,output)) return false;
    HANDLE readEnd=input.get();
    STARTUPINFOEXW si{};
    si.StartupInfo.cb=sizeof(si);
    SIZE_T size{};
    InitializeProcThreadAttributeList(nullptr,1,0,&size);
    alignas(void*) BYTE storage[1024]{};
    if(size>sizeof(storage)) return false;
    si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage);
    if(!InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&size)) return false;
    wchar_t cmd[128]{};
    swprintf_s(cmd,L"CoopTools_KeyGuard.exe --watch %llu",reinterpret_cast<ULONG_PTR>(readEnd));
    PROCESS_INFORMATION pi{};
    bool started=UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        &readEnd,sizeof(readEnd),nullptr,nullptr) && CreateProcessW(path,cmd,nullptr,nullptr,TRUE,
        CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT,nullptr,nullptr,&si.StartupInfo,&pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if(!started) return false;
#ifdef COOP_TEST_OBSERVE_KEYGUARD
    ::coopTestObserveKeyGuardLaunch(pi.hProcess,pi.dwProcessId);
#endif
    CloseHandle(pi.hThread);
    process=pi.hProcess;
    writer=output.release();
    return true;
}
bool ExitGuard::prepareLocked() noexcept {
    if(writer && WaitForSingleObject(process,0)!=WAIT_TIMEOUT) {
        CloseHandle(writer);
        CloseHandle(process);
        writer=process=nullptr;
        mask={};
    }
    if(!writer) {
        const wchar_t* name=defaultGuardPath();
        if(!name || !launch(name)) return false;
    }
    return true;
}
bool ExitGuard::prepare() noexcept {
    AcquireSRWLockExclusive(&lock);
    struct Unlock {
        SRWLOCK* p;
        ~Unlock(){ReleaseSRWLockExclusive(p);}
    } unlock{&lock};
    return prepareLocked();
}
bool ExitGuard::publish(KeyMask keys,Source source) noexcept {
    AcquireSRWLockExclusive(&lock);
    struct Unlock {
        SRWLOCK* p;
        ~Unlock(){ReleaseSRWLockExclusive(p);}
    } unlock{&lock};
    sources[static_cast<unsigned>(source)]=keys;
    KeyMask next;
    for(const auto& part:sources)
        for(size_t i=0;i<next.bytes.size();++i) next.bytes[i]|=part.bytes[i];
    if(!writer && next==KeyMask{}) return true;
    if(!prepareLocked()) return false;
    if(mask==next) return true;
    if(!writeMaskBounded(writer,writeEvent,next,kGuardWriteTimeoutMs)) {
        CloseHandle(writer);
        CloseHandle(process);
        writer=process=nullptr;
        mask={};
        return false;
    }
    mask=next;
    return true;
}
bool ExitGuard::retireIfIdle(DWORD waitMs) noexcept {
    HANDLE w{};
    HANDLE p{};
    {
        AcquireSRWLockExclusive(&lock);
        struct Unlock {
            SRWLOCK* l;
            ~Unlock(){ReleaseSRWLockExclusive(l);}
        } unlock{&lock};
        KeyMask combined;
        for(const auto& part:sources)
            for(size_t i=0;i<combined.bytes.size();++i) combined.bytes[i]|=part.bytes[i];
        if(combined!=KeyMask{}) return false;
        if(!writer && !process) return true;
        if(writer && mask!=KeyMask{}) {
            if(!writeMaskBounded(writer,writeEvent,KeyMask{},kGuardWriteTimeoutMs)) return false;
            mask={};
        }
        w=std::exchange(writer,nullptr);
        p=std::exchange(process,nullptr);
    }
    if(w) CloseHandle(w);
    if(p) {
        (void)WaitForSingleObject(p,waitMs);
        CloseHandle(p);
    }
    return true;
}
}
