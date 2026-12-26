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
SRWLOCK guard = SRWLOCK_INIT;
BOOL WINAPI stop(DWORD) {
    AcquireSRWLockShared(&guard);
    BOOL signalled = shutdownEvent && SetEvent(shutdownEvent);
    ReleaseSRWLockShared(&guard);
    return signalled;
}
struct ControlRegistration {
    ~ControlRegistration() {
        SetConsoleCtrlHandler(stop,FALSE);
        AcquireSRWLockExclusive(&guard);
        shutdownEvent = nullptr;
        ReleaseSRWLockExclusive(&guard);
    }
};
}
int wmain(int argc, wchar_t** argv) {
    (void)SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    using namespace coop;
    if (argc != 2) return 2;
    const auto arg=std::wstring_view(argv[1]);
    if(arg!=L"--serve" && arg!=L"--mft") return 2;
    foundation::UniqueHandle event(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    shutdownEvent = event.get();
    if (!event || !SetConsoleCtrlHandler(stop,TRUE)) return 3;
    ControlRegistration registration;
    CommandBus bus;
    if (search_omni::Register(bus)!=Status::Ok ||
        (arg==L"--mft" && bus.Dispatch(Summon{ToolId::FileSearch,"index.mft"})!=Status::Ok) ||
        bus.Dispatch(Summon{ToolId::FileSearch,"serve"})!=Status::Ok) return 4;
    return WaitForSingleObject(event.get(),INFINITE)==WAIT_OBJECT_0 ? 0 : 5;
}
