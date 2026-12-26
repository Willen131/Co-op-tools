// Purpose: shared ST-01 and WU02 station clipboard lease
// Entry: live controller before any tray, fixture or product process
// Scope: empty disposable station only, no user data or snapshot
// Thread: controller polls the private pipe and verifies after Job drain
// Ownership: only the fixture may clear its verified writes while still alive
// Failure: retain every unknown write, never attempt a post-drain rollback
#pragma once
#include <windows.h>
#include <cstdio>
#pragma comment(lib, "advapi32.lib")

namespace station {
struct Stamp { DWORD sequence, tick; };
constexpr bool unchanged(Stamp expected, Stamp observed) noexcept {
    return expected.sequence && expected.sequence==observed.sequence && expected.tick==observed.tick;
}
inline bool standardUser() noexcept {
    TOKEN_ELEVATION level{};
    DWORD size{};
    return GetTokenInformation(GetCurrentProcessToken(),TokenElevation,&level,sizeof level,&size)
        && size==sizeof level && !level.TokenIsElevated;
}
inline bool quiet(DWORD tick) noexcept {
    LASTINPUTINFO info{sizeof info,0};
    return GetLastInputInfo(&info) && tick==info.dwTime && GetTickCount()-tick>=1500;
}
struct Lock {
    bool held;
    explicit Lock(HWND owner) : held(OpenClipboard(owner)!=FALSE) {}
    bool close() noexcept {
        if (!held) return false;
        held=false;
        return CloseClipboard()!=FALSE;
    }
    ~Lock() { if (held) CloseClipboard(); }
    Stamp current() const noexcept {
        LASTINPUTINFO info{sizeof info,0};
        if (!held || !GetLastInputInfo(&info)) return {};
        return {GetClipboardSequenceNumber(),info.dwTime};
    }
    bool vacant() const noexcept {
        if (!held) return false;
        SetLastError(ERROR_SUCCESS);
        if (EnumClipboardFormats(0) || GetLastError()!=ERROR_SUCCESS) return false;
        SetLastError(ERROR_SUCCESS);
        if (CountClipboardFormats()!=0 || GetLastError()!=ERROR_SUCCESS) return false;
        SetLastError(ERROR_SUCCESS);
        return !GetClipboardOwner() && GetLastError()==ERROR_SUCCESS;
    }
};
inline bool preflight(Stamp expected) noexcept {
    Lock lock(nullptr);
    return unchanged(expected,lock.current()) && lock.vacant() &&
        unchanged(expected,lock.current()) && lock.close();
}

// Wire layout matches <IIIIIIQ. A picker observation is evidence of a
// separately verified product transition, never authority to roll back.
enum class Kind : DWORD { none, fixture, clear, picker };
struct Receipt {
    Kind kind;
    DWORD format, previous, sequence, tick, pid;
    ULONGLONG owner;
};
static_assert(sizeof(Receipt)==32);
struct Ledger {
    Stamp expected{};
    Kind last{};
    DWORD format{};
    ULONGLONG fixtureWindow{};
    constexpr bool accept(const Receipt& r, DWORD payload) noexcept {
        if (!payload || !r.owner || !r.pid || !r.previous || r.previous!=expected.sequence ||
            !r.sequence || r.sequence==r.previous) return false;
        if (r.kind==Kind::picker) {
            if (last!=Kind::fixture || format!=CF_UNICODETEXT || r.format!=CF_UNICODETEXT ||
                r.pid==payload || r.owner==fixtureWindow) return false;
        } else {
            if (r.pid!=payload || (fixtureWindow && fixtureWindow!=r.owner)) return false;
            if (r.kind==Kind::fixture) {
                if (r.format!=CF_DIB && r.format!=CF_UNICODETEXT) return false;
            } else if (r.kind!=Kind::clear || r.format) return false;
            fixtureWindow=r.kind==Kind::clear ? 0 : r.owner;
        }
        expected={r.sequence,r.tick};
        last=r.kind;
        format=r.format;
        return true;
    }
    constexpr bool finished(Stamp observed, bool vacant) const noexcept {
        return last==Kind::clear && vacant && unchanged(expected,observed);
    }
};

class Clipboard {
    HANDLE reader{},writer{};
    Ledger ledger{};
    DWORD payload{};
    bool valid=true;
public:
    Clipboard()=default;
    Clipboard(const Clipboard&)=delete;
    Clipboard& operator=(const Clipboard&)=delete;
    ~Clipboard() {
        if (reader) CloseHandle(reader);
        if (writer) CloseHandle(writer);
    }
    HANDLE pipe() const noexcept { return writer; }
    DWORD sequence() const noexcept { return ledger.expected.sequence; }
    const char* state() const noexcept {
        if (!valid) return "invalid";
        switch (ledger.last) {
        case Kind::fixture: return ledger.format==CF_DIB ? "dib" : "text";
        case Kind::picker: return "picker";
        case Kind::clear: return "clear";
        default: return "none";
        }
    }
    template<class Ready>
    bool prepare(HANDLE dirty, Stamp before, Ready ready) {
        if (!ready() || !preflight(before) || !CreatePipe(&reader,&writer,nullptr,4096)) return false;
        ledger.expected=before;
        return ready() && SetEvent(dirty);
    }
    bool readyForPayload() const noexcept { return preflight(ledger.expected); }
    bool identifyWriter(HANDLE child) noexcept {
        payload=GetProcessId(child);
        return payload!=0;
    }
    bool poll() noexcept {
        // Keep our writer open until destruction. Empty and broken channels
        // must remain distinguishable. Drain one full snapshot per wait.
        DWORD bytes{};
        if (!valid || !payload || !PeekNamedPipe(reader,nullptr,0,nullptr,&bytes,nullptr) ||
            bytes%sizeof(Receipt)) return valid=false;
        while (bytes) {
            Receipt next{};
            DWORD n{};
            if (!ReadFile(reader,&next,sizeof next,&n,nullptr) || n!=sizeof next ||
                !ledger.accept(next,payload)) return valid=false;
            bytes-=n;
        }
        return true;
    }
    template<class Active>
    bool finish(HANDLE dirty, Active active) noexcept {
        // After Job drain the writer HWND is gone. Even a matching DIB
        // receipt cannot establish current ownership. Never write here.
        if (!poll() || !active() || ledger.last!=Kind::clear) return false;
        Lock lock(nullptr);
        if (!unchanged(ledger.expected,lock.current())) return false;
        const bool vacant=lock.vacant();
        return active() && ledger.finished(lock.current(),vacant) && lock.close() && ResetEvent(dirty);
    }
};

constexpr bool offlineLedger() noexcept {
    Ledger picker{{10,90}};
    if (picker.accept({Kind::picker,CF_UNICODETEXT,10,11,90,43,52},42) ||
        !picker.accept({Kind::fixture,CF_UNICODETEXT,10,12,91,42,51},42) ||
        !picker.accept({Kind::picker,CF_UNICODETEXT,12,14,92,43,52},42) ||
        picker.finished({14,92},true) ||
        !picker.accept({Kind::clear,0,14,15,92,42,51},42) ||
        !picker.finished({15,92},true) ||
        !picker.accept({Kind::fixture,CF_DIB,15,17,100,42,53},42) ||
        picker.finished({17,100},true)) return false;
    Ledger ledger{{17,100}};
    for (DWORD i=17;i<317;++i) {
        if (!ledger.accept({Kind::fixture,CF_DIB,i,i+1,100,42,51},42) ||
            ledger.finished({i+1,100},true)) return false;
    }
    if (ledger.accept({Kind::clear,0,317,318,100,42,52},42) ||
        ledger.accept({Kind::clear,0,317,318,100,43,51},42) ||
        ledger.accept({Kind::clear,CF_DIB,317,318,100,42,51},42) ||
        ledger.accept({Kind::clear,0,316,318,100,42,51},42) ||
        ledger.accept({Kind::clear,0,317,317,100,42,51},42)) return false;
    return ledger.accept({Kind::clear,0,317,318,100,42,51},42) &&
           !ledger.finished({319,100},true) && !ledger.finished({318,101},true) &&
           !ledger.finished({318,100},false) && ledger.finished({318,100},true);
}
inline int offlineTest() noexcept {
    static_assert(offlineLedger());
    std::puts("Clipboard policy OK (offline)");
    return 0;
}
} // namespace station
