// Purpose: fence explicit fixture accesses to empty or synthetic data only
// Entry: OpenTestClipboard, checked, finish
// Layer: acceptance policy on the original native library's actual clipboard lock
// Thread: one worker STA; no clipboard contents in errors or receipts
// Ownership: exact HWND + process + sequence, never a user snapshot
// Failure: preserve unexpected data; an unverifiable cleanup is a test failure
#pragma once
#include "private_station.h"
#include "../src/transient.h"
#include <type_traits>
#include <optional>
#include <array>
#include <cstring>
#include <utility>
#include <chrono>

namespace clipcase {
inline HWND window{}, owner{}, opener{};
inline DWORD sequence{}, suiteThread{};
inline unsigned writes{};
inline bool seeded=false, invalid=false, finished=false;
inline void bindFixtureWindow(HWND w) {
    clipstation::checkLocal();
    clipstation::require(w && !window,"duplicate/invalid fixture owner");
    window=w;
    sequence=clipstation::baseline;
}
inline const char* mismatchLocked() noexcept {
    if (invalid) return "already_invalid";
    if (suiteThread!=GetCurrentThreadId() || !clipstation::local()) return "private_scope";
    if (!(GetClipboardSequenceNumber()==sequence)) return "sequence";
    if (seeded) return clipstation::ownedLocked(owner) ? nullptr : "owner";
    return clipstation::vacantLocked() ? nullptr : "not_vacant";
}
inline bool matchesLocked() noexcept { return !mismatchLocked(); }
inline void diagnose(const char* stage,const char* reason,bool held,DWORD error,bool first) noexcept {
    const bool local=suiteThread==GetCurrentThreadId() && clipstation::local();
    const bool owned=held && local && clipstation::ownedLocked(owner);
    const bool vacant=held && local && clipstation::vacantLocked();
    std::fprintf(stderr,"fixture clipboard refused stage=%s reason=%s first=%d error=%lu expected_seq=%lu "
        "actual_seq=%lu held=%d local=%d seeded=%d owned=%d vacant=%d\n",
        stage,reason,first,error,sequence,GetClipboardSequenceNumber(),held,local,seeded,owned,vacant);
    SetLastError(error);
}
inline bool reject(const char* stage,const char* reason,bool held=false,DWORD error=GetLastError()) noexcept {
    const bool first=!invalid;
    invalid=true;
    diagnose(stage,reason,held,error,first);
    return false;
}
// Retry only a failed Win32 lock acquisition. Never retry a failed identity/receipt check.
struct FixtureLock {
    const HWND requested;
    const DWORD thread=GetCurrentThreadId();
    bool held{};
    inline static thread_local bool pumping{};
    DWORD firstError{};
    const char* failure="open_busy";
    explicit FixtureLock(HWND w) noexcept : requested(w) {
        using Clock=std::chrono::steady_clock;
        const auto deadline=Clock::now()+std::chrono::milliseconds(60);
        const auto initial=sequence;
        bool attempted=false;
        if (pumping) { failure="reentrant_open"; return; }
        for (DWORD delay=1;;delay=delay<4 ? delay+1 : 4) {
            if (suiteThread!=thread || !clipstation::local()) { failure="private_scope"; return; }
            if (sequence!=initial) { failure="reentered_sequence"; return; }
            if (attempted && Clock::now()>=deadline) return;
            SetLastError(ERROR_SUCCESS);
            if (OpenClipboard(w)) { held=true; return; }
            const DWORD error=GetLastError();
            if (!attempted) firstError=error;
            attempted=true;
            if (!clipstation::local() || Clock::now()>=deadline) return;
            MSG sent{};
            pumping=true;
            PeekMessageW(&sent,nullptr,0,0,PM_NOREMOVE|PM_QS_SENDMESSAGE);
            pumping=false;
            const auto left=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
            if (left<=0) return;
            Sleep(left<delay ? static_cast<DWORD>(left) : delay);
        }
    }
    FixtureLock(const FixtureLock&)=delete;
    FixtureLock& operator=(const FixtureLock&)=delete;
    bool nullHeld() const noexcept {
        return held && requested==nullptr && thread==GetCurrentThreadId() && GetOpenClipboardWindow()==nullptr;
    }
    bool close() noexcept {
        if (!std::exchange(held,false)) return false;
        return CloseClipboard()!=FALSE;
    }
    ~FixtureLock() { if (held) close(); }
};
inline void observe(const char* stage="observe") {
    FixtureLock lock(nullptr);
    const char* reason=lock.held ? mismatchLocked() : lock.failure;
    if (reason) reject(stage,reason,lock.held,lock.held ? GetLastError() : lock.firstError);
    else if (lock.close()) return;
    else reject(stage,"close");
    throw std::runtime_error("clipboard ownership/sequence unverified; preserved");
}
enum class Write { seed, richCopy, png, temporary, restoreRich, plainCopy };
inline bool format(const wchar_t* name) noexcept {
    const auto f=RegisterClipboardFormatW(name);
    return f && IsClipboardFormatAvailable(f);
}
inline bool shape(Write kind) noexcept {
    const bool nonce=format(L"CoopTools.TextExpander.Nonce");
    if (kind==Write::temporary)
        return nonce && format(L"Clipboard Viewer Ignore") &&
               format(L"ExcludeClipboardContentFromMonitorProcessing") && IsClipboardFormatAvailable(CF_UNICODETEXT);
    if (nonce) return false;
    if (kind==Write::png)
        return format(L"PNG") && IsClipboardFormatAvailable(CF_DIB) && IsClipboardFormatAvailable(CF_DIBV5);
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return false;
    if (kind==Write::plainCopy) return format(L"ExcludeClipboardContentFromMonitorProcessing");
    if (!format(L"HTML Format") || !format(L"Rich Text Format")) return false;
    return kind==Write::richCopy ? format(L"ExcludeClipboardContentFromMonitorProcessing") :
        format(L"Chromium internal source URL") && format(L"Chromium internal source RFH token");
}
struct Expected {
    Write kind;
    bool drawer{};
};
inline std::optional<Expected> expected;
inline HWND drawerSink(HWND requested) noexcept {
    // The domain creates exactly one message-only sink lazily during the real paste.
    // Resolve it in THIS private desktop/STA, not by title and never globally.
    const auto found=FindWindowExW(HWND_MESSAGE,nullptr,L"CoopTools.ClipboardInput.v1",nullptr);
    DWORD pid{};
    return found && found==requested &&
        GetWindowThreadProcessId(found,&pid)==suiteThread && pid==GetCurrentProcessId() &&
        !FindWindowExW(HWND_MESSAGE,found,L"CoopTools.ClipboardInput.v1",nullptr) ? found : nullptr;
}
// Only the successfully transferred, ORIGINAL handles may prove a publication. No
// payload discovery: the fixed registry whitelist excludes private/unknown formats.
using Mask=unsigned;
inline const std::array<UINT,15>& ids() noexcept {
    static const std::array<UINT,15> f{CF_UNICODETEXT, RegisterClipboardFormatW(L"HTML Format"),
        RegisterClipboardFormatW(L"Rich Text Format"),RegisterClipboardFormatW(L"Chromium internal source URL"),
        RegisterClipboardFormatW(L"Chromium internal source RFH token"),RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"),
        RegisterClipboardFormatW(L"Clipboard Viewer Ignore"),RegisterClipboardFormatW(L"CoopTools.TextExpander.Nonce"),
        RegisterClipboardFormatW(L"PNG"),CF_DIB,CF_DIBV5,CF_BITMAP,CF_TEXT,CF_OEMTEXT,CF_LOCALE};
    return f;
}
inline Mask bit(UINT f) noexcept {
    for (size_t i=0;f && i<ids().size();++i) if (f==ids()[i]) return 1u<<i;
    return 0;
}
constexpr Mask text=1u, rich=7u, chromium=(1u<<3)|(1u<<4), exclude=1u<<5,
    temporaryMarkers=exclude|(1u<<6)|(1u<<7), pictures=15u<<8, companions=7u<<12;
constexpr Mask required(Write k,bool body) noexcept {
    switch (k) {
    case Write::seed: case Write::restoreRich: return rich|chromium;
    case Write::richCopy: return rich|exclude;
    case Write::png: return pictures|exclude;
    case Write::temporary: return temporaryMarkers|(body?text:0u);
    case Write::plainCopy: return text|exclude;
    }
    return 0;
}
inline bool fixtureOwner(HWND h) noexcept {
    DWORD pid{};
    return suiteThread==GetCurrentThreadId() && clipstation::local() &&
        clipstation::ownedLocked(h) && GetWindowThreadProcessId(h,&pid)==suiteThread && pid==GetCurrentProcessId();
}
inline bool ownedHere(HWND h) noexcept { return !invalid && !finished && fixtureOwner(h); }
struct Part { UINT format{}; HANDLE original{}; };
struct Proof {
    Write kind{};
    HWND writer{};
    DWORD locked{},sealed{};
    bool body{},hasNonce{};
    GUID nonce{};
    Mask set{};
    std::array<Part,15> parts{};
    size_t count{};
};
inline Proof draft{}, active{};
inline std::optional<Proof> pendingSeal;
inline HWND renderReader{};
inline bool renderProof{};
inline bool nonceValue(HANDLE h,GUID& out) noexcept {
    // Only the original handle of OUR actual successful nonce Set may be locked.
    if (!h || GlobalSize(h)<sizeof(out)) return false;
    const auto p=GlobalLock(h);
    if (!p) return false;
    std::memcpy(&out,p,sizeof(out));
    GlobalUnlock(h);
    return true;
}
inline bool sameSnapshot(const Proof& p,HWND reader,DWORD stamp) noexcept {
    return reader && stamp && ownedHere(p.writer) && GetOpenClipboardWindow()==reader &&
           GetClipboardSequenceNumber()==stamp;
}
// Only teardown can use this capability. A successful thread-owned NULL-open is
// both the verification lock and the EmptyClipboard lock. A bare null HWND is never proof.
struct CleanupReader { const FixtureLock& lock; };
inline bool sameSnapshot(const Proof& p,CleanupReader reader,DWORD stamp) noexcept {
    return finished && reader.lock.nullHeld() && &p==&active && seeded && stamp && sequence==stamp &&
        active.sealed==stamp && active.locked && active.count && active.writer==owner && fixtureOwner(owner) &&
        !pendingSeal && !expected && !opener && !renderReader && !renderProof && !draft.writer &&
        !draft.count && GetClipboardSequenceNumber()==stamp;
}
inline bool refuse(const char* reason) noexcept {
    diagnose("proof",reason,true,GetLastError(),false);
    return false;
}
template<class Reader> inline bool proofLocked(const Proof& p,Reader reader,DWORD stamp,bool bodyData=true) noexcept {
    const auto need=required(p.kind,p.body);
    if (!need || (p.set&need)!=need || !sameSnapshot(p,reader,stamp) || !shape(p.kind)) return refuse("snapshot_shape");
    const Mask allowed=need|(p.kind==Write::png?0u:companions)|(p.kind==Write::temporary?text:0u);
    Mask seen{};
    for (UINT f=0;;) {
        SetLastError(ERROR_SUCCESS);
        f=EnumClipboardFormats(f);
        if (!f) { if (GetLastError()!=ERROR_SUCCESS) return refuse("enumeration"); break; }
        const auto b=bit(f);
        if (!(allowed&b) || (seen&b)) return refuse("format_whitelist");
        seen|=b;
    }
    if ((seen&p.set)!=p.set || (p.kind==Write::temporary && !(seen&text))) return refuse("format_missing");
    for (size_t i=0;i<p.count;++i) {
        const auto& part=p.parts[i];
        // WM_RENDERFORMAT is still on the stack: never request the body recursively.
        if (!bodyData && part.format==CF_UNICODETEXT) continue;
        if (!sameSnapshot(p,reader,stamp) || GetClipboardData(part.format)!=part.original ||
            !sameSnapshot(p,reader,stamp)) return refuse("original_handle");
        if (part.format==ids()[7]) {
            GUID actual{};
            if (!p.hasNonce || !nonceValue(part.original,actual) ||
                std::memcmp(&actual,&p.nonce,sizeof(actual))!=0) return refuse("nonce_identity");
        }
    }
    return sameSnapshot(p,reader,stamp) || refuse("snapshot_end");
}
inline void published(UINT f,HANDLE original,HANDLE result) noexcept {
    if (suiteThread!=GetCurrentThreadId()) return;
    const bool render=renderReader && !opener;
    if (render && (!renderProof || f!=CF_UNICODETEXT || draft.body)) { reject("publish","render_state",true); return; }
    const HWND reader=render?renderReader:opener;
    if (!render && (!expected || !opener)) { reject("publish","unarmed",!!opener); return; }
    if (!draft.writer) { draft.writer=opener; draft.kind=expected->kind; }
    const auto b=bit(f);
    const auto allowed=required(draft.kind,render)|(draft.kind==Write::restoreRich?companions:0u);
    if (!reader || original!=result || !original || !sameSnapshot(draft,reader,GetClipboardSequenceNumber()) ||
        !(b&allowed) || (draft.set&b) || draft.count==draft.parts.size()) { reject("publish","identity_or_format",!!reader); return; }
    draft.parts[draft.count++]={f,original};
    draft.set|=b;
    if (render) draft.body=true;
    if (f==ids()[7] && !(draft.hasNonce=nonceValue(original,draft.nonce))) reject("publish","nonce",true);
}
inline bool opened(HWND requested) noexcept {
    if (suiteThread!=GetCurrentThreadId()) return false;
    if (opener || pendingSeal || renderReader || !window || finished) return reject("opened","transaction_state",true);
    if (const char* reason=mismatchLocked()) return reject("opened",reason,true);
    if (requested!=window && !(expected && expected->drawer && drawerSink(requested))) return reject("opened","writer",true);
    draft={};
    opener=requested;
    return !!opener;
}
inline void closing() noexcept {
    if (suiteThread!=GetCurrentThreadId() || !opener) return;
    const auto next=GetClipboardSequenceNumber();
    if (!invalid && clipstation::local() && next && GetOpenClipboardWindow()==opener) {
        if (next!=sequence) {
            if (expected && draft.writer==opener && draft.kind==expected->kind &&
                !pendingSeal && proofLocked(draft,opener,next)) {
                draft.locked=next;
                pendingSeal=draft;
            } else reject("closing","write_receipt",true);
        } else if (draft.count || !matchesLocked()) reject("closing","read_receipt",true);
    } else reject("closing","scope_or_open_window",true);
    opener=nullptr;
    draft={};
}
inline void sealAfterClose(bool ok,DWORD requiredStamp=0) noexcept {
    auto ticket=std::exchange(pendingSeal,std::nullopt); // even failures consume the single ticket
    if (!ok) { reject("seal","native_close"); return; }
    if (!ticket) return; // read-only Close NEVER accepts a different sequence
    const auto stamp=GetClipboardSequenceNumber();
    if (!ticket->locked || (requiredStamp && stamp!=requiredStamp) || !stamp || !ownedHere(ticket->writer)) { reject("seal","writer_or_stamp"); return; }
    FixtureLock verified(ticket->writer);
    if (!verified.held) { reject("seal",verified.failure,false,verified.firstError); return; }
    if (!proofLocked(*ticket,ticket->writer,stamp)) { reject("seal","proof",true); return; }
    if (!verified.close()) { reject("seal","close"); return; }
    if (!ownedHere(ticket->writer) || GetClipboardSequenceNumber()!=stamp) { reject("seal","post_close_snapshot"); return; }
    owner=ticket->writer;
    active=*ticket;
    active.sealed=stamp;
    sequence=stamp;
    seeded=true;
    if (!ticket->body) ++writes; // synchronous render is part of the original temporary publication
}
inline void closed(bool ok) noexcept {
    if (suiteThread==GetCurrentThreadId()) sealAfterClose(ok);
}
inline constexpr coop::clipboard_input::ClipboardTestFence callbacks{opened,closing,closed,published};
struct SuiteFence {
    SuiteFence() {
        suiteThread=GetCurrentThreadId();
        coop::clipboard_input::setClipboardTestFence(&callbacks);
    }
    ~SuiteFence() { coop::clipboard_input::setClipboardTestFence(nullptr); }
};
struct Mutation {
    const unsigned previous;
    Mutation(Write kind,bool drawer=false) : previous(writes) {
        observe("mutation_begin");
        clipstation::require(!expected,"overlapping clipboard mutations");
        expected=Expected{kind,drawer};
    }
    ~Mutation() { expected.reset(); }
    void verify(bool success) {
        observe("mutation_verify");
        // A call that reports success must have produced exactly one observed real mutation.
        clipstation::require(writes==previous+(success?1u:0u),"unexpected number of sealed clipboard writes");
    }
};
struct OpenTestClipboard {
    std::unique_lock<std::recursive_mutex> guard{coop::foundation::process_clipboard_mutex(),std::defer_lock};
    explicit OpenTestClipboard(HWND w) {
        clipstation::checkLocal();
        clipstation::require(w==window && coop::clipboard_input::openForActionLocked(w,guard),
                             "cannot open fixture clipboard");
    }
    ~OpenTestClipboard() noexcept {
        if (!coop::clipboard_input::closeClipboardFenced()) reject("test_close","native_close");
        // Strict verification of the completed one-shot seal; never adopt on observation.
        try { observe("test_close_observe"); } catch (...) { /* observe already recorded the permanent failure */ }
    }
};
template<class Fn> auto checked(Fn&& fn) {
    observe("checked_enter");
    if constexpr (std::is_void_v<decltype(fn())>) { fn(); observe("checked_exit"); }
    else { auto result=fn(); observe("checked_exit"); return result; }
}
template<class Fn> auto mutate(Write kind,Fn&& fn,bool drawer=false) {
    Mutation scope(kind,drawer);
    if constexpr (std::is_void_v<decltype(fn())>) { fn(); scope.verify(true); }
    else {
        auto result=fn();
        if constexpr (std::is_same_v<decltype(result),bool>) scope.verify(result);
        else scope.verify(result==coop::Status::Ok);
        return result;
    }
}
// Forward the stock EDIT procedure, including its real clipboard read. Hold a verified
// lock on its own HWND during Ctrl+V/WM_PASTE. A native handler which cannot open
// under that lock fails the original text assertion; never substitute EM_REPLACESEL.
struct EditGuard {
    HWND edit;
    inline static WNDPROC original{};
    inline static thread_local bool forwarding{};
    inline static HWND target{};
    explicit EditGuard(HWND w) : edit(w) {
        checkWindow();
        target=w;
        original=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(edit,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(&proc)));
        clipstation::require(original!=nullptr,"cannot fence stock EDIT paste");
    }
    void checkWindow() const {
        DWORD pid{};
        clipstation::checkLocal();
        clipstation::require(edit && GetParent(edit)==window && GetWindowThreadProcessId(edit,&pid) &&
                            pid==GetCurrentProcessId(),"unexpected paste sink");
    }
    ~EditGuard() { if (IsWindow(edit)) SetWindowLongPtrW(edit,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(original)); }
    static LRESULT CALLBACK proc(HWND h,UINT msg,WPARAM w,LPARAM l) noexcept {
        const bool paste=msg==WM_PASTE || (msg==WM_CHAR && w==22) ||
            (msg==WM_KEYDOWN && ((w=='V' && (GetKeyState(VK_CONTROL)&0x8000)) ||
                                 (w==VK_INSERT && (GetKeyState(VK_SHIFT)&0x8000))));
        if (!paste || forwarding) return CallWindowProcW(original,h,msg,w,l);
        auto focused=[&] { return clipstation::local() && GetForegroundWindow()==window && GetFocus()==h; };
        if (!focused()) { reject("edit","foreground_or_focus"); return 0; }
        FixtureLock open(h);
        if (!open.held) { reject("edit",open.failure,false,open.firstError); return 0; }
        if (!focused() || GetOpenClipboardWindow()!=h || !seeded) { reject("edit","paste_scope",true); return 0; }
        if (const char* reason=mismatchLocked()) { reject("edit",reason,true); return 0; }
        forwarding=true;
        const auto result=CallWindowProcW(original,h,msg,w,l);
        forwarding=false;
        // The stock proc may have opened/closed the same clipboard on this thread.
        const auto remaining=GetOpenClipboardWindow();
        if (remaining==h) { sealAfterClose(open.close()); }
        else {
            open.held=false;
            if (remaining) reject("edit","unexpected_opener");
            if (pendingSeal && !invalid) {
                // The original EDIT closed internally (no BOOL exposed). Prove release by
                // acquiring a DIFFERENT HWND, verifying that exact end-of-call snapshot,
                // and observing a successful Close of this read-only confirmation lock.
                const DWORD stamp=GetClipboardSequenceNumber();
                FixtureLock release(window);
                if (!release.held) { reject("edit_release",release.failure,false,release.firstError); }
                const bool verified=release.held && pendingSeal && !invalid && proofLocked(*pendingSeal,window,stamp);
                const bool closedOk=release.close();
                sealAfterClose(verified && closedOk,stamp);
            }
        }
        try { observe("edit_exit"); } catch (...) { /* observe already recorded the permanent failure */ }
        return result;
    }
};
// The stock control is the opener; WM_RENDERFORMAT must be handled without reopening.
// Only a synchronous render from the exact guard may account for a changed sequence.
inline bool permittedRender(HWND renderer,UINT fmt) noexcept {
    if (renderReader || renderProof || opener || pendingSeal || !seeded || active.writer!=renderer ||
        active.kind!=Write::temporary || active.body || !active.hasNonce || fmt!=CF_UNICODETEXT ||
        !EditGuard::forwarding || renderer!=window || renderer!=owner ||
        !proofLocked(active,EditGuard::target,sequence)) return false;
    renderReader=EditGuard::target;
    draft=active;
    renderProof=true;
    return true;
}
inline void rendered(HWND renderer) noexcept {
    const bool armed=std::exchange(renderProof,false);
    const auto reader=std::exchange(renderReader,nullptr);
    const auto stamp=GetClipboardSequenceNumber();
    if (!armed || !reader || !EditGuard::forwarding || renderer!=window || renderer!=draft.writer ||
        pendingSeal || !draft.body || !(draft.set&bit(CF_UNICODETEXT)) ||
        !proofLocked(draft,reader,stamp,false)) { reject("render","receipt",reader && GetOpenClipboardWindow()==reader); return; }
    draft.locked=stamp;
    pendingSeal=draft;
    draft={};
}
inline bool finish() noexcept {
    if (finished) return !invalid;
    finished=true; // disables normal production callback paths; invalid is permanently sticky
    FixtureLock open(nullptr);
    if (!open.held) return reject("finish",open.failure,false,open.firstError);
    if (!open.nullHeld() || !clipstation::local() || suiteThread!=GetCurrentThreadId())
        return reject("finish","cleanup_scope",true);
    if (!seeded) {
        if (!clipstation::vacantLocked() || (!invalid && GetClipboardSequenceNumber()!=sequence))
            return reject("finish","unseeded_not_proven_vacant",true);
    } else {
        // The exact last completed seal is required even on the normal exit. Reading
        // explicit original handles never requests an unrendered delayed text body.
        if (EditGuard::forwarding || !proofLocked(active,CleanupReader{open},sequence))
            return reject("finish","unproven_last_seal",true);
        if (!EmptyClipboard()) return reject("finish","empty_failed",true);
    }
    const DWORD final=GetClipboardSequenceNumber();
    if (!final || !open.nullHeld() || !clipstation::vacantLocked())
        return reject("finish","not_vacant",true);
    if (!open.close()) return reject("finish","close");
    clipstation::cleanupSequence=final;
    return !invalid;
}
} // namespace clipcase
