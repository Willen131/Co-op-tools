// Purpose: read-only context after a station guard has already refused
// Entry: desktop supervisor/controller rejection and standalone metadata probe
// Scope: last-input clock, clipboard counts/sequences and three process basenames
// Thread: current observer's desktop; missing/inaccessible owner stays unknown
// Ownership: no input, clipboard payload, process paths or window text
// Failure: best effort only; never authorizes launch, cleanup or a retry
#pragma once
#include <windows.h>
#include <tlhelp32.h>
#include <array>
#include <cstdio>
#include <cwchar>
#include <cstring>

namespace station {
struct MetaBaseline { DWORD tick{}, sequence{}; bool tickValid{}; };
inline MetaBaseline observeClock() noexcept {
    LASTINPUTINFO input{sizeof input,0};
    const bool ok=GetLastInputInfo(&input)!=FALSE;
    return {input.dwTime,GetClipboardSequenceNumber(),ok};
}
struct PeerMeta {
    HWND window{};
    DWORD pid{};
    wchar_t name[MAX_PATH]{};
};
struct MetaSample {
    MetaBaseline clock{};
    DWORD now{}, countError{};
    int formats{};
    std::array<PeerMeta,3> peers{};
};
inline DWORD windowPid(HWND w) noexcept {
    DWORD pid{};
    if (w) GetWindowThreadProcessId(w,&pid);
    return pid;
}
inline void resolvePeers(std::array<PeerMeta,3>& peers) noexcept {
    if (!peers[0].pid && !peers[1].pid && !peers[2].pid) return;
    // A single basename-only snapshot. Only the three observed PIDs are copied.
    const auto snap=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if (snap==INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W e{};
    e.dwSize=sizeof e;
    if (Process32FirstW(snap,&e)) do {
        for (auto& p : peers) if (p.pid && p.pid==e.th32ProcessID) {
            const wchar_t* base=e.szExeFile;
            for (const auto* q=base; *q; ++q) if (*q==L'\\' || *q==L'/') base=q+1;
            wcsncpy_s(p.name,base,_TRUNCATE);
        }
    } while (Process32NextW(snap,&e));
    CloseHandle(snap);
    // Another window/process may have taken over while we sampled. Never
    // label a replacement as the owner from the first observation.
    for (auto& p : peers) if (p.pid!=windowPid(p.window)) p.name[0]=0;
}
inline MetaSample sampleMeta() noexcept {
    MetaSample m{};
    m.clock=observeClock();
    m.now=GetTickCount();
    SetLastError(ERROR_SUCCESS);
    m.formats=CountClipboardFormats();
    m.countError=m.formats==0 ? GetLastError() : ERROR_SUCCESS;
    m.peers[0].window=GetForegroundWindow();
    m.peers[1].window=GetClipboardOwner();
    m.peers[2].window=GetOpenClipboardWindow();
    for (auto& p : m.peers) p.pid=windowPid(p.window);
    return m;
}
constexpr DWORD delta32(DWORD before,DWORD after) noexcept { return after-before; }
// JSON tokens for nullable measurements, not sentinel zeros.
struct MetaNumber {
    char value[16]{};
    MetaNumber(bool ok,DWORD n) noexcept {
        if (ok) sprintf_s(value,"%lu",n);
        else strcpy_s(value,"null");
    }
};
struct MetaName {
    char value[MAX_PATH*6+3]{};
    explicit MetaName(const wchar_t* base) noexcept {
        if (!*base) { strcpy_s(value,"null"); return; }
        static constexpr char hex[]="0123456789abcdef";
        char* out=value;
        *out++='"';
        for (size_t i=0;i<MAX_PATH-1 && base[i];++i) {
            const unsigned c=static_cast<unsigned>(base[i]);
            if (c>=0x20 && c<=0x7e && c!='"' && c!='\\') { *out++=static_cast<char>(c); continue; }
            *out++='\\'; *out++='u';
            for (int shift=12;shift>=0;shift-=4) *out++=hex[(c>>shift)&15];
        }
        *out++='"'; *out=0;
    }
};
inline int formatMeta(char (&line)[6144],const char* stage,MetaBaseline before,const MetaSample& m) noexcept {
    // stage is a fixed call-site literal, never user text. All other strings are escaped.
    const bool both=before.tickValid && m.clock.tickValid;
    const bool seq=before.sequence && m.clock.sequence;
    const auto& f=m.peers[0]; const auto& o=m.peers[1]; const auto& l=m.peers[2];
    return sprintf_s(line,"station_metadata {\"stage\":\"%s\",\"attribution\":\"observation_only\","
        "\"input_tick_before\":%s,\"input_tick_after\":%s,\"input_tick_delta_mod32\":%s,\"idle_ms\":%s,"
        "\"sequence_before\":%s,\"sequence_after\":%s,\"sequence_delta_mod32\":%s,"
        "\"format_count\":%s,\"count_error\":%lu,"
        "\"foreground\":{\"has_window\":%s,\"pid\":%s,\"exe\":%s},"
        "\"clipboard_owner\":{\"has_window\":%s,\"pid\":%s,\"exe\":%s},"
        "\"clipboard_open\":{\"has_window\":%s,\"pid\":%s,\"exe\":%s}}\n",stage,
        MetaNumber(before.tickValid,before.tick).value,MetaNumber(m.clock.tickValid,m.clock.tick).value,
        MetaNumber(both,delta32(before.tick,m.clock.tick)).value,
        MetaNumber(m.clock.tickValid,delta32(m.clock.tick,m.now)).value,
        MetaNumber(before.sequence!=0,before.sequence).value,MetaNumber(m.clock.sequence!=0,m.clock.sequence).value,
        MetaNumber(seq,delta32(before.sequence,m.clock.sequence)).value,
        MetaNumber(!m.countError && m.formats>=0,static_cast<DWORD>(m.formats)).value,m.countError,
        f.window?"true":"false",MetaNumber(f.pid!=0,f.pid).value,MetaName(f.name).value,
        o.window?"true":"false",MetaNumber(o.pid!=0,o.pid).value,MetaName(o.name).value,
        l.window?"true":"false",MetaNumber(l.pid!=0,l.pid).value,MetaName(l.name).value);
}
inline void emitMeta(const char* stage,MetaBaseline before,MetaSample& m,HANDLE log=nullptr) noexcept {
    const DWORD saved=GetLastError();
    resolvePeers(m.peers);
    char line[6144]{};
    const int n=formatMeta(line,stage,before,m);
    if (n>0) {
        std::fputs(line,stderr); std::fflush(stderr);
        if (log) { DWORD written{}; WriteFile(log,line,static_cast<DWORD>(n),&written,nullptr); }
    }
    SetLastError(saved);
}
inline void logMetadata(const char* stage,MetaBaseline before,HANDLE log=nullptr) noexcept {
    const DWORD saved=GetLastError();
    auto sample=sampleMeta();
    emitMeta(stage,before,sample,log);
    SetLastError(saved);
}
// During a live run the controller stores only cheap scalar context. Job
// drain and the attempt to restore the desktop precede enumeration/log I/O.
struct PendingMeta {
    const char* stage{};
    MetaBaseline before{};
    MetaSample sample{};
    DWORD error{};
    bool terminal{};
    void capture(const char* reason,MetaBaseline base,DWORD code,bool stop) noexcept {
        stage=reason; before=base; error=code; terminal=stop; sample=sampleMeta();
    }
    void flush() noexcept {
        if (!stage) return;
        emitMeta(stage,before,sample);
        if (terminal) std::fprintf(stderr,"%s (code %lu)\n",stage,error);
        stage=nullptr;
    }
};
inline bool offlineMetadata() noexcept {
    static_assert(delta32(0xfffffffe,2)==4);
    MetaSample fake{};
    fake.clock={2,11,true}; fake.now=9; fake.formats=3;
    fake.peers[0].pid=42;
    wcscpy_s(fake.peers[0].name,L"f\"x\n\u6c49.exe");
    char line[6144]{};
    if (formatMeta(line,"fixture",{0xfffffffe,10,true},fake)<=0 ||
        !std::strstr(line,"\"input_tick_delta_mod32\":4,\"idle_ms\":7") ||
        !std::strstr(line,"\"sequence_delta_mod32\":1,\"format_count\":3") ||
        !std::strstr(line,"\"exe\":\"f\\u0022x\\u000a\\u6c49.exe\"") ||
        !std::strstr(line,"\"clipboard_open\":{\"has_window\":false,\"pid\":null,\"exe\":null}")) return false;
    fake={}; fake.countError=ERROR_ACCESS_DENIED;
    return formatMeta(line,"fixture",{},fake)>0 &&
        std::strstr(line,"\"input_tick_delta_mod32\":null,\"idle_ms\":null") &&
        std::strstr(line,"\"format_count\":null,\"count_error\":5");
}
} // namespace station
