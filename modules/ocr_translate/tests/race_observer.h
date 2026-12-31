// Purpose: File-only probe child debugger, scoped to that child and to AV/illegal-instruction metadata.
// Entry: observeProbe
// Layer: L4 ocr_translate tests
// Thread: Parent observer; no attachment to existing processes.
// Ownership: No dumps, symbol servers, system settings, or memory contents retained.
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include <cstdint>

inline void reportProbeException(HANDLE child, DWORD tid, const EXCEPTION_DEBUG_INFO &ex,
                                 const std::wstring &localSymbols) {
    const auto &r = ex.ExceptionRecord;
    HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    const bool hasContext = thread && GetThreadContext(thread, &ctx);
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS |
                  SYMOPT_NO_PROMPTS | SYMOPT_IGNORE_NT_SYMPATH | SYMOPT_DISABLE_SYMSRV_AUTODETECT);
    const bool symbols = SymInitializeW(child, localSymbols.c_str(), TRUE) != FALSE;
    auto frameInfo = [&](DWORD64 pc, unsigned index) {
        MEMORY_BASIC_INFORMATION info{};
        wchar_t name[32768]{};
        std::wstring module = L"unknown";
        DWORD64 rva = 0;
        if (VirtualQueryEx(child, reinterpret_cast<void*>(pc), &info, sizeof(info)) && info.AllocationBase) {
            auto base = static_cast<HMODULE>(info.AllocationBase);
            if (GetModuleFileNameExW(child, base, name, DWORD(std::size(name))))
                module = std::filesystem::path(name).filename().wstring();
            rva = pc - reinterpret_cast<DWORD64>(base);
        }
        alignas(SYMBOL_INFO) BYTE buf[sizeof(SYMBOL_INFO)+MAX_SYM_NAME]{};
        auto *sym = reinterpret_cast<SYMBOL_INFO*>(buf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = MAX_SYM_NAME;
        DWORD64 disp = 0;
        const auto found = symbols && SymFromAddr(child, pc, &disp, sym);
        std::printf("frame=%u pc=0x%llx module=%ls rva=0x%llx symbol=%s disp=0x%llx\n",
            index, pc, module.c_str(), rva, found ? sym->Name : "-", disp);
    };
    std::printf("exception=0x%08lx chance=%lu tid=%lu\n", r.ExceptionCode, ex.dwFirstChance ? 1ul : 2ul, tid);
    frameInfo(reinterpret_cast<DWORD64>(r.ExceptionAddress), 0);
    if (symbols && hasContext) {
        STACKFRAME64 frame{};
        frame.AddrPC = {ctx.Rip, 0, AddrModeFlat};
        frame.AddrFrame = {ctx.Rbp, 0, AddrModeFlat};
        frame.AddrStack = {ctx.Rsp, 0, AddrModeFlat};
        DWORD64 last = ctx.Rip;
        for (unsigned i = 1; i <= 16; ++i) {
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, child, thread, &frame, &ctx, nullptr,
                SymFunctionTableAccess64, SymGetModuleBase64, nullptr) || !frame.AddrPC.Offset) break;
            if (last == frame.AddrPC.Offset) { if (i == 1) continue; break; }
            frameInfo(frame.AddrPC.Offset, i);
            last = frame.AddrPC.Offset;
        }
    }
    if (symbols) SymCleanup(child);
    if (thread) CloseHandle(thread);
    std::fflush(stdout);
}
inline int observeProbe(int argc, wchar_t **argv) {
    const auto exe = std::filesystem::absolute(argv[0]);
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    for (int i = 2; i < argc; ++i) {
        if (std::wstring_view(argv[i]).find(L'"') != std::wstring_view::npos) return 2;
        cmd += L" \"" + std::wstring(argv[i]) + L"\"";
    }
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
        DEBUG_ONLY_THIS_PROCESS | CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return 40;
    // The default debugger kill-on-exit keeps timed-out diagnostic children from escaping.
    DWORD exitCode = 41;
    bool ended = false, initialBreakpoint = false;
    unsigned firstAvs = 0;
    while (!ended) {
        DEBUG_EVENT e{};
        if (!WaitForDebugEvent(&e, INFINITE)) break;
        DWORD disposition = DBG_CONTINUE;
        switch (e.dwDebugEventCode) {
        case CREATE_PROCESS_DEBUG_EVENT:
            if (e.u.CreateProcessInfo.hFile) CloseHandle(e.u.CreateProcessInfo.hFile);
            break;
        case LOAD_DLL_DEBUG_EVENT:
            if (e.u.LoadDll.hFile) CloseHandle(e.u.LoadDll.hFile);
            break;
        case EXCEPTION_DEBUG_EVENT: {
            const auto &ex = e.u.Exception;
            const auto code = ex.ExceptionRecord.ExceptionCode;
            disposition = DBG_EXCEPTION_NOT_HANDLED;
            if (!initialBreakpoint && code == EXCEPTION_BREAKPOINT) {
                initialBreakpoint = true;
                disposition = DBG_CONTINUE;
            } else if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                        code == EXCEPTION_STACK_OVERFLOW) && (!ex.dwFirstChance || firstAvs++ < 2)) {
                reportProbeException(pi.hProcess, e.dwThreadId, ex, exe.parent_path().wstring());
            }
            break;
        }
        case EXIT_PROCESS_DEBUG_EVENT:
            exitCode = e.u.ExitProcess.dwExitCode;
            ended = true;
            break;
        }
        if (!ContinueDebugEvent(e.dwProcessId, e.dwThreadId, disposition)) break;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exitCode);
}
