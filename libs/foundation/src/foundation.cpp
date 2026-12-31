// Purpose: Normalize paths, sample process resources, capture local crash artifacts
// Layer: L0
// Thread: Single installer, exclusive DbgHelp calls
// Ownership: Process lifetime crash destination
// Entry: CrashCapture::install, probe, long_path
// Contract: No network symbol servers

#include <coop/foundation.h>
#include <dbghelp.h>
#include <psapi.h>
#include <cstdio>
#include <vector>

namespace coop::foundation {
Result<std::wstring> long_path(std::wstring_view path) {
    using R = Result<std::wstring>;
    if (path.empty() || path.find(L'\0') != path.npos || path.starts_with(LR"(\\.\)"))
        return R::fail(ERROR_INVALID_NAME);
    if (path.size() >= 32767) return R::fail(ERROR_FILENAME_EXCED_RANGE);
    if (path.starts_with(LR"(\\?\)")) {
        if (path.size() <= 4 || (path.starts_with(LR"(\\?\UNC\)") && path.size() <= 8) ||
            path.find(L'/') != path.npos) return R::fail(ERROR_INVALID_NAME);
        return R::ok(std::wstring(path));
    }
    const std::wstring input(path);
    const DWORD size = GetFullPathNameW(input.c_str(),0,nullptr,nullptr);
    if (!size) return R::fail(GetLastError());
    std::wstring full(size,L'\0');
    const DWORD n = GetFullPathNameW(input.c_str(),size,full.data(),nullptr);
    if (!n) return R::fail(GetLastError());
    if (n >= size) return R::fail(ERROR_INSUFFICIENT_BUFFER);
    full.resize(n);
    if (full.starts_with(LR"(\\.\)")) return R::fail(ERROR_INVALID_NAME);
    if (full.starts_with(LR"(\\?\)")) {
        if (full.size() <= 4 || (full.starts_with(LR"(\\?\UNC\)") && full.size() <= 8))
            return R::fail(ERROR_INVALID_NAME);
    } else if (full.starts_with(LR"(\\)")) full.replace(0,2,LR"(\\?\UNC\)");
    else full.insert(0,LR"(\\?\)");
    if (full.size() >= 32767) return R::fail(ERROR_FILENAME_EXCED_RANGE);
    return R::ok(std::move(full));
}

Result<Watermarks> probe() noexcept {
    HANDLE process = GetCurrentProcess();
    Watermarks out{};
    PROCESS_MEMORY_COUNTERS_EX mem{};
    if (!GetProcessHandleCount(process,&out.handles) ||
        !GetProcessMemoryInfo(process,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof(mem)))
        return Result<Watermarks>::fail(GetLastError());
    out.gdi = GetGuiResources(process,GR_GDIOBJECTS);
    out.user = GetGuiResources(process,GR_USEROBJECTS);
    out.working_set = mem.WorkingSetSize;
    out.peak_working_set = mem.PeakWorkingSetSize;
    out.private_bytes = mem.PrivateUsage;
    out.peak_commit = mem.PeakPagefileUsage;
    return Result<Watermarks>::ok(out);
}

namespace {
std::atomic_flag writing{};
std::atomic_bool installed{};
wchar_t prefix[32768]{};
wchar_t filename[32768]{};
std::atomic_uint serial{};
LPTOP_LEVEL_EXCEPTION_FILTER previous{};
LONG WINAPI unhandled(EXCEPTION_POINTERS* pointers) noexcept {
    CrashCapture::capture(pointers);
    return previous ? previous(pointers) : EXCEPTION_CONTINUE_SEARCH;
}
DWORD write_stack(HANDLE file, CONTEXT context) noexcept {
    const HANDLE process = GetCurrentProcess();
    const DWORD options = SymGetOptions();
    SymSetOptions(options | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS |
                  SYMOPT_NO_PROMPTS | SYMOPT_DISABLE_SYMSRV_AUTODETECT);
    const BOOL symbols = SymInitializeW(process,L".",TRUE);
    STACKFRAME64 frame{};
    frame.AddrPC = {context.Rip,0,AddrModeFlat};
    frame.AddrStack = {context.Rsp,0,AddrModeFlat};
    frame.AddrFrame = {context.Rbp,0,AddrModeFlat};
    DWORD status = ERROR_SUCCESS;
    DWORD64 last_pc{}, last_sp{};
    for (int i=0; i<64 && frame.AddrPC.Offset; ++i) {
        if (frame.AddrPC.Offset == last_pc && frame.AddrStack.Offset == last_sp) {
            if (i != 1) break;
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64,process,GetCurrentThread(),&frame,&context,
                             nullptr,SymFunctionTableAccess64,SymGetModuleBase64,nullptr)) break;
        }
        last_pc = frame.AddrPC.Offset;
        last_sp = frame.AddrStack.Offset;
        alignas(SYMBOL_INFO) unsigned char storage[sizeof(SYMBOL_INFO)+MAX_SYM_NAME]{};
        auto* info = reinterpret_cast<SYMBOL_INFO*>(storage);
        info->SizeOfStruct = sizeof(SYMBOL_INFO);
        info->MaxNameLen = MAX_SYM_NAME;
        DWORD64 offset{};
        const auto address = frame.AddrPC.Offset;
        const bool found = symbols && SymFromAddr(process,address,&offset,info);
        char line[MAX_SYM_NAME+128];
        const int count = sprintf_s(line,"%016llX %s+0x%llX\r\n",address,found ? info->Name : "?", offset);
        DWORD written{};
        if (count < 0 || !WriteFile(file,line,static_cast<DWORD>(count),&written,nullptr) ||
            written != static_cast<DWORD>(count)) {
            status = GetLastError();
            if (!status) status = ERROR_WRITE_FAULT;
            break;
        }
        if (!symbols || !StackWalk64(IMAGE_FILE_MACHINE_AMD64,process,GetCurrentThread(),&frame,&context,
            nullptr,SymFunctionTableAccess64,SymGetModuleBase64,nullptr)) break;
    }
    if (symbols) SymCleanup(process);
    SymSetOptions(options);
    return status;
}
}

Result<bool> CrashCapture::install(std::wstring_view directory) {
    using R = Result<bool>;
    auto path = long_path(directory);
    if (!path) return R::fail(path.error());
    std::wstring dir = std::move(path).value();
    while (dir.size() > 7 && dir.back() == L'\\') dir.pop_back();
    if (dir.size()+96 >= std::size(prefix) || dir.size()<7 || dir[5]!=L':' || dir[6]!=L'\\')
        return R::fail(ERROR_BAD_PATHNAME);
    const wchar_t drive[]{dir[4],L':',L'\\',0};
    if (GetDriveTypeW(drive)==DRIVE_REMOTE) return R::fail(ERROR_BAD_NETPATH);
    const DWORD attrs = GetFileAttributesW(dir.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return R::fail(GetLastError());
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) return R::fail(ERROR_DIRECTORY);
    if (writing.test_and_set()) return R::fail(ERROR_BUSY);
    if (installed.load()) {
        writing.clear();
        return R::fail(ERROR_ALREADY_EXISTS);
    }
    wcscpy_s(prefix,dir.c_str());
    previous = SetUnhandledExceptionFilter(unhandled);
    installed.store(true);
    writing.clear();
    return R::ok(true);
}

// Keep the CONTEXT and DbgHelp frames off the faulting thread's fast path.
static __declspec(noinline) DWORD capture_dump(EXCEPTION_POINTERS* exception) noexcept {
    if (writing.test_and_set()) return ERROR_BUSY;
    struct Unlock { ~Unlock() { writing.clear(); } } unlock;
    CONTEXT context{};
    if (exception) context = *exception->ContextRecord;
    else RtlCaptureContext(&context);
    const DWORD pid = GetCurrentProcessId();
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    const size_t prefixLen = wcslen(prefix);
    const wchar_t* sep = (prefixLen && prefix[prefixLen - 1] == L'\\') ? L"" : L"\\";
    const int nameLen = swprintf_s(filename,L"%s%sCoopTools.%lu.%lu.%08lX%08lX.%u.dmp",
                                   prefix,sep,pid,GetCurrentThreadId(),
                                   ft.dwHighDateTime,ft.dwLowDateTime,serial.fetch_add(1));
    if (nameLen < 4) return ERROR_BUFFER_OVERFLOW;
    const auto open = [] {
        return UniqueHandle(CreateFileW(filename,GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    };
    auto dump = open();
    if (!dump) return GetLastError();
    MINIDUMP_EXCEPTION_INFORMATION state{GetCurrentThreadId(),exception,FALSE};
    if (!MiniDumpWriteDump(GetCurrentProcess(),pid,dump.get(),MiniDumpNormal,
                           exception ? &state : nullptr,nullptr,nullptr)) return GetLastError();
    dump.reset();
    wcscpy_s(filename+nameLen-3,4,L"txt");
    auto stack = open();
    if (!stack) return GetLastError();
    return write_stack(stack.get(),context);
}

DWORD CrashCapture::capture(EXCEPTION_POINTERS* exception) noexcept {
    if (!installed.load()) return ERROR_NOT_READY;
    if (exception) {
        if (!exception->ExceptionRecord) return ERROR_INVALID_PARAMETER;
        constexpr DWORD heap_corruption = 0xC0000374; // STATUS_HEAP_CORRUPTION
        const DWORD code = exception->ExceptionRecord->ExceptionCode;
        if (code==EXCEPTION_STACK_OVERFLOW || code==heap_corruption) return code;
        if (!exception->ContextRecord) return ERROR_INVALID_PARAMETER;
    }
    return capture_dump(exception);
}
}
