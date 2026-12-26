// Purpose: preserve the original empty clipboard on a dedicated test session.
// Entry: snapshot first, adopt while open, restore at exit.
// Scope: never clear unknown formats, unowned changes or preexisting data.
// Thread: verifier controller, including final cleanup.
// Ownership: an empty snapshot contains no handles or deferred formats.
// Failure: refuse nonempty clipboards and fail on any ownership conflict.
#pragma once
#include "physical.h"
#include <cstdlib>

namespace physical {
namespace clipboard {
inline bool armed{};
inline DWORD sequence{};
inline HWND owner{};
inline HWND reader{};

inline bool lock() noexcept {
    for (int retry=0; retry<100; ++retry) {
        if (OpenClipboard(reader)) return true;
        Sleep(10);
    }
    return false;
}
inline bool empty() noexcept {
    SetLastError(ERROR_SUCCESS);
    if (EnumClipboardFormats(0) || GetLastError()!=ERROR_SUCCESS) return false;
    return CountClipboardFormats()==0;
}
inline bool matches() noexcept {
    if (!armed || !sequence || sequence!=GetClipboardSequenceNumber()) return false;
    auto current=GetClipboardOwner();
    return owner ? current==owner || (!current && !IsWindow(owner)) : !current;
}
inline bool restore() noexcept {
    if (!armed) return true;
    if (!lock()) return false;
    bool ok=empty() || (matches() && EmptyClipboard() && empty());
    ok=CloseClipboard() && ok;
    if (ok) armed=false;
    return ok;
}
inline void cleanup() noexcept { (void)restore(); }

inline bool snapshot() noexcept {
    // Windows cannot faithfully re-publish arbitrary owner-rendered formats.
    // Refuse every nonempty session before requesting any payload.
    if (armed || !lock()) return false;
    sequence=GetClipboardSequenceNumber();
    owner=GetClipboardOwner();
    bool ok=sequence && empty();
    if (!CloseClipboard() || !ok || std::atexit(cleanup)!=0) return false;
    armed=true;
    return true;
}
inline bool unchanged() noexcept {
    if (!lock()) return false;
    bool ok=matches();
    return CloseClipboard() && ok;
}
}

// Windows may publish the synthesized bitmap/text formats on CloseClipboard.
// Recheck the same window and the original data handle under a new lock
// before accepting the final sequence. Never adopt a different publisher.
inline bool finish_fixture(HWND owner,UINT format,HANDLE original) noexcept {
    const bool same=original && owner && GetClipboardOwner()==owner &&
                    GetClipboardData(format)==original;
    if (!CloseClipboard() || !same || !clipboard::armed || !clipboard::lock()) return false;
    const bool ours=GetClipboardOwner()==owner && GetClipboardData(format)==original;
    if (ours) {
        clipboard::owner=owner;
        clipboard::sequence=GetClipboardSequenceNumber();
    }
    return CloseClipboard() && ours && clipboard::sequence;
}

// Only call while this thread owns the open clipboard following its write.
// A destroyed overlay can lose ownership. In that case Suite A also checks
// the complete checkerboard payload and format set under the same lock.
inline bool adopt_clipboard(HWND source) noexcept {
    if (!clipboard::armed || !source) return false;
    auto current=GetClipboardOwner();
    if (current!=source && (current || IsWindow(source))) return false;
    // A destroyed overlay has already relinquished ownership. Its numeric
    // HWND can be recycled before the next check, even by another process.
    // Bind to the observed owner under this lock and keep checking sequence.
    clipboard::owner=current;
    clipboard::sequence=GetClipboardSequenceNumber();
    return clipboard::sequence!=0;
}
}
