// Purpose: On-demand per-user process, no SCM or installation
// Entry: wmain
// Layer: L5 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#include <register.h>
#include <coop/foundation.h>
namespace {
HANDLE shutdownEvent{};
HANDLE teardownDoneEvent{};
SRWLOCK guard = SRWLOCK_INIT;
BOOL WINAPI stop(DWORD ctrlType) {
    HANDLE waitDone{};
    AcquireSRWLockShared(&guard);
    BOOL signalled = shutdownEvent && SetEvent(shutdownEvent);
    if (signalled && (ctrlType == CTRL_CLOSE_EVENT || ctrlType == CTRL_LOGOFF_EVENT ||
                      ctrlType == CTRL_SHUTDOWN_EVENT)) {
        waitDone = teardownDoneEvent;
    }
    ReleaseSRWLockShared(&guard);
    if (waitDone) (void)WaitForSingleObject(waitDone, 2000);
    return signalled;
}
struct ControlRegistration {
    HANDLE done{};
    ~ControlRegistration() {
        if (done) SetEvent(done);
        SetConsoleCtrlHandler(stop,FALSE);
        AcquireSRWLockExclusive(&guard);
        shutdownEvent = nullptr;
        teardownDoneEvent = nullptr;
        ReleaseSRWLockExclusive(&guard);
    }
};
}
int wmain(int argc, wchar_t** argv) {
    (void)SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    using namespace coop;
    if (argc != 2) return 2;
    const auto arg=std::wstring_view(argv[1]);
    if(arg==L"--ifilter-worker") return search_omni::runIFilterWorkerMain(false);
    if(arg!=L"--serve" && arg!=L"--mft") return 2;
    foundation::UniqueHandle event(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    foundation::UniqueHandle done(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    if (!event || !done) return 3;
    AcquireSRWLockExclusive(&guard);
    shutdownEvent = event.get();
    teardownDoneEvent = done.get();
    ReleaseSRWLockExclusive(&guard);
    if (!SetConsoleCtrlHandler(stop,TRUE)) {
        AcquireSRWLockExclusive(&guard);
        shutdownEvent = nullptr;
        teardownDoneEvent = nullptr;
        ReleaseSRWLockExclusive(&guard);
        return 3;
    }
    ControlRegistration registration{done.get()};
    int code = 0;
    {
        CommandBus bus;
        if (search_omni::Register(bus)!=Status::Ok ||
            (arg==L"--mft" && bus.Dispatch(Summon{ToolId::FileSearch,"index.mft"})!=Status::Ok) ||
            bus.Dispatch(Summon{ToolId::FileSearch,"serve"})!=Status::Ok) code = 4;
        else code = WaitForSingleObject(event.get(),INFINITE)==WAIT_OBJECT_0 ? 0 : 5;
    }
    return code;
}
