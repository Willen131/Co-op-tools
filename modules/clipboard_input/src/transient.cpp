// Purpose: Guard a temporary clipboard by sequence number and private nonce
// Entry: TemporaryPaste::begin, TemporaryPaste::restore
// Layer: L4
// Thread: UI thread, no sleeping in hook callbacks
// Ownership: transfer Win32 and GDI handles once
// License: GPL-3.0
#include "transient.h"
#include <coop/foundation.h>
#include <ole2.h>
#include <bit>
#include <atomic>
#include <cstring>

namespace coop::clipboard_input {
namespace {
std::atomic<const ClipboardTestFence*> testFence{};
}
void setClipboardTestFence(const ClipboardTestFence* fence) noexcept {
    testFence.store(fence,std::memory_order_release);
}
bool openClipboardFenced(HWND owner) noexcept {
    if (!OpenClipboard(owner)) return false;
    if (const auto fence=testFence.load(std::memory_order_acquire); fence && !fence->opened(owner)) {
        CloseClipboard(); // Refused before any format data or mutation.
        return false;
    }
    return true;
}
bool closeClipboardFenced() noexcept {
    const auto fence=testFence.load(std::memory_order_acquire);
    if (fence) fence->closing();
    const bool ok=CloseClipboard()!=FALSE;
    if (fence && fence->closed) {
        const DWORD error=GetLastError();
        fence->closed(ok);
        SetLastError(error);
    }
    return ok;
}
HANDLE setClipboardExplicit(UINT format,HANDLE data) noexcept {
    const HANDLE result=SetClipboardData(format,data);
    if (result && data) {
        if (const auto fence=testFence.load(std::memory_order_acquire); fence && fence->published) {
            const DWORD error=GetLastError();
            fence->published(format,data,result);
            SetLastError(error);
        }
    }
    return result;
}
namespace {
struct OpenScope {
    std::unique_lock<std::recursive_mutex>& guard;
    ~OpenScope() {
        closeClipboardFenced();
        if (guard.owns_lock()) guard.unlock();
    }
};
using Block = std::unique_ptr<std::remove_pointer_t<HGLOBAL>, decltype(&GlobalFree)>;
Block duplicate(const void* src, size_t bytes) {
    Block copy(GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes), GlobalFree);
    check(!!copy);
    auto p = GlobalLock(copy.get());
    check(p != nullptr);
    std::memcpy(p, src, bytes);
    GlobalUnlock(copy.get());
    return copy;
}
bool publishBlock(UINT format, Block& data) {
    if (!setClipboardExplicit(format, data.get())) return false;
    data.release();
    return true;
}
bool publishDelayedFormat(UINT format) noexcept {
    SetLastError(ERROR_SUCCESS);
    return SetClipboardData(format, nullptr) != nullptr || GetLastError() == ERROR_SUCCESS;
}
}
bool openForActionLocked(HWND hwnd, std::unique_lock<std::recursive_mutex>& guard) noexcept {
    // Another clipboard consumer often opens newly published data for a few
    // milliseconds. Do not pump nested input or replace a newer copy while waiting.
    const DWORD before = GetClipboardSequenceNumber();
    const auto start = GetTickCount64();
    for (DWORD delay = 1;; delay *= 2) {
        // The other thread can be waiting for this UI pump to render data.
        if (guard.try_lock() && openClipboardFenced(hwnd)) {
            if (GetClipboardSequenceNumber() == before) return true;
            closeClipboardFenced();
            guard.unlock();
            return false;
        }
        if (guard.owns_lock()) guard.unlock();
        if (delay > 8 || GetTickCount64() - start >= 16) return false;
        Sleep(delay);
    }
}
void CALLBACK PasteWake::notify(PTP_CALLBACK_INSTANCE, void* context, PTP_TIMER) noexcept {
    auto& wake = *static_cast<PasteWake*>(context);
    if (!PostMessageW(wake.receiver, wake.message, wake.ticket, 0))
        OutputDebugStringW(L"CoopTools: paste notification failed\n");
}
PasteWake::~PasteWake() {
    cancel();
    if (timer) CloseThreadpoolTimer(timer);
}
bool PasteWake::prepare() noexcept {
    if (!timer) timer = CreateThreadpoolTimer(notify, this, nullptr);
    return timer != nullptr;
}
void PasteWake::cancel() noexcept {
    if (!receiver) return;
    SetThreadpoolTimer(timer, nullptr, 0, 0);
    WaitForThreadpoolTimerCallbacks(timer, TRUE);
    receiver = nullptr;
}
bool PasteWake::arm(HWND window, UINT msg, DWORD ms) noexcept {
    cancel();
    if (!window || !ms || !prepare()) return false;
    static thread_local WPARAM sequence{};
    ticket = ++sequence;
    receiver = window;
    message = msg;
    auto due = std::bit_cast<FILETIME>(-10000LL * ms);
    SetThreadpoolTimer(timer, &due, 0, 0);
    return true;
}
bool PasteWake::consume(WPARAM token) noexcept {
    if (!receiver || ticket != token) return false;
    cancel();
    return true;
}
ClipboardBackup::Part::~Part() {
    if (!handle) return;
    if (format == CF_BITMAP || format == CF_PALETTE) DeleteObject(handle);
    else if (format == CF_ENHMETAFILE) DeleteEnhMetaFile(static_cast<HENHMETAFILE>(handle));
    else GlobalFree(handle);
}
bool ClipboardBackup::save() {
    clear();
    size_t remaining = 128u << 20;
    UINT f = 0;
    for (;;) {
        SetLastError(ERROR_SUCCESS);
        f = EnumClipboardFormats(f);
        if (!f) return GetLastError() == ERROR_SUCCESS;
        // Owner-drawn, private and nested handles cannot be copied as flat bytes.
        if (f == CF_METAFILEPICT && IsClipboardFormatAvailable(CF_ENHMETAFILE)) continue;
        if (f == CF_METAFILEPICT || (f >= CF_OWNERDISPLAY && f < 0xc000)) return false;
        auto original = GetClipboardData(f);
        if (!original) return false;
        parts.emplace_back(f, nullptr);
        if (f == CF_BITMAP || f == CF_PALETTE || f == CF_ENHMETAFILE) {
            if (f == CF_BITMAP) {
                BITMAP bm{};
                if (!GetObjectW(original, sizeof(bm), &bm) || bm.bmWidthBytes <= 0 || bm.bmHeight <= 0) return false;
                const auto rowBytes = static_cast<uint64_t>(bm.bmWidthBytes);
                const auto rows = static_cast<uint64_t>(bm.bmHeight);
                const auto planes = static_cast<uint64_t>(bm.bmPlanes > 0 ? bm.bmPlanes : 1);
                if (rowBytes > remaining / rows || (rowBytes * rows) > remaining / planes) return false;
                remaining -= static_cast<size_t>(rowBytes * rows * planes);
            } else if (f == CF_ENHMETAFILE) {
                const UINT emfBytes = GetEnhMetaFileBits(static_cast<HENHMETAFILE>(original), 0, nullptr);
                if (!emfBytes || emfBytes > remaining) return false;
                remaining -= emfBytes;
            } else if (f == CF_PALETTE) {
                const UINT entries = GetPaletteEntries(static_cast<HPALETTE>(original), 0, 0, nullptr);
                const uint64_t palBytes = sizeof(LOGPALETTE) + static_cast<uint64_t>(entries) * sizeof(PALETTEENTRY);
                if (palBytes > remaining) return false;
                remaining -= static_cast<size_t>(palBytes);
            }
            parts.back().handle = OleDuplicateData(original, static_cast<CLIPFORMAT>(f), GMEM_MOVEABLE);
            if (!parts.back().handle) return false;
        } else {
            const auto size = GlobalSize(original);
            if (!size || size > remaining) return false;
            remaining -= size;
            auto ptr = GlobalLock(original);
            if (!ptr) return false;
            struct Unlock { HANDLE h; ~Unlock() { GlobalUnlock(h); } } unlock{original};
            parts.back().handle = duplicate(ptr, size).release();
        }
    }
}
bool ClipboardBackup::put() noexcept {
    if (!EmptyClipboard()) return false;
    bool ok = true;
    for (auto& part : parts) {
        if (setClipboardExplicit(part.format, part.handle)) part.handle = nullptr;
        else ok = false;
    }
    return ok;
}
bool TemporaryPaste::begin(HWND hwnd, const std::wstring& text) {
    if (!hwnd || text.empty() || text.find(L'\0') != text.npos || !wake.prepare()) return false;
    if (owner && (GetTickCount64() < due || !tryRestore(Restore::Explicit))) return false;
    format = RegisterClipboardFormatW(L"CoopTools.TextExpander.Nonce");
    const UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    const UINT ignore = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");
    if (!format || !exclude || !ignore || FAILED(CoCreateGuid(&nonce))) return false;
    DWORD one = 1;
    auto a = duplicate(&one, sizeof(one)), b = duplicate(&one, sizeof(one));
    auto tag = duplicate(&nonce, sizeof(nonce));
    std::wstring prepared(text); // Allocate before EmptyClipboard invalidates the original.
    {
        std::unique_lock<std::recursive_mutex> clipLock(foundation::process_clipboard_mutex(), std::defer_lock);
        if (!openForActionLocked(hwnd, clipLock)) return false;
        OpenScope scope{clipLock};
        if (!backup.save() || !EmptyClipboard()) {
            backup.clear();
            return false;
        }
        pendingText.swap(prepared);
        rendered = false;
        if (!publishBlock(exclude,a) || !publishBlock(ignore,b) || !publishBlock(format,tag) ||
            !publishDelayedFormat(CF_UNICODETEXT)) {
            backup.put();
            abandon();
            return false;
        }
    }
    sequence = GetClipboardSequenceNumber();
    owner = hwnd;
    retryStep = 0;
    restoreAttempts = 0;
    startedAt = GetTickCount64();
    due = startedAt + unconsumedPasteDelayMs;
    // Allocate the timer before replacing the clipboard, arm only after publishing.
    wake.arm(hwnd, ready, unconsumedPasteDelayMs);
    return true;
}
void TemporaryPaste::renderFormat(UINT fmt) noexcept {
    // The requesting thread already has the clipboard open. Reopening or
    // acquiring its process lock here would deadlock a synchronous reader.
    if (fmt != CF_UNICODETEXT || rendered || !current()) return;
    try {
        auto body = duplicate(pendingText.c_str(), (pendingText.size() + 1) * sizeof(wchar_t));
        if (!publishBlock(CF_UNICODETEXT, body)) return;
        rendered = true;
        sequence = GetClipboardSequenceNumber();
        due = GetTickCount64() + postRenderRestoreDelayMs;
        wake.arm(owner, ready, postRenderRestoreDelayMs);
    } catch (...) {
        OutputDebugStringW(L"CoopTools: delayed clipboard render failed\n");
    }
}
void TemporaryPaste::renderAllFormats() noexcept {
    if (!owner) return;
    wake.cancel();
    (void)tryRestore(Restore::Shutdown);
    abandon();
}
bool TemporaryPaste::current() const noexcept {
    return owner && GetClipboardOwner() == owner && GetClipboardSequenceNumber() == sequence;
}
void TemporaryPaste::abandon() noexcept {
    wake.cancel();
    if (!pendingText.empty()) {
        SecureZeroMemory(pendingText.data(), pendingText.size() * sizeof(wchar_t));
        pendingText.clear();
    }
    rendered = false;
    owner = nullptr;
    startedAt = 0;
    due = 0;
    retryStep = 0;
    restoreAttempts = 0;
    backup.clear();
}
bool TemporaryPaste::restore(WPARAM token) noexcept {
    if (!wake.consume(token)) return false;
    const auto now = GetTickCount64();
    if (now < due) {
        wake.arm(owner, ready, static_cast<DWORD>(due - now));
        return false;
    }
    return tryRestore(Restore::Timer);
}
bool TemporaryPaste::tryRestore(Restore reason) noexcept {
    if (!owner) return true;
    bool restored = true;
    if (current()) {
        // Only final HWND teardown has no message pump left to service a retry.
        const bool closing = reason == Restore::Shutdown;
        const bool stopping = reason == Restore::Stop;
        const bool explicitOpen = reason == Restore::Explicit || stopping;
        unsigned retries = closing ? 30u : 0u;
        std::unique_lock<std::recursive_mutex> clipLock(foundation::process_clipboard_mutex(), std::defer_lock);
        auto tryOpen = [&]() noexcept {
            if (explicitOpen) return openForActionLocked(owner, clipLock);
            if (!clipLock.try_lock()) return false;
            if (openClipboardFenced(owner)) return true;
            clipLock.unlock();
            return false;
        };
        while (!tryOpen()) {
            if (!retries) {
                if (closing || stopping) {
                    abandon();
                    return false;
                }
                ++restoreAttempts;
                const auto now = GetTickCount64();
                const auto elapsed = now >= startedAt ? now - startedAt : 0ull;
                if (restoreBudgetExceeded(restoreAttempts, elapsed)) {
                    OutputDebugStringW(L"CoopTools: abandoned clipboard restore after contention limit\n");
                    abandon();
                    return false;
                }
                wake.arm(owner, ready, restoreDelay(retryStep));
                if (retryStep < maxRestoreStep) ++retryStep;
                return false;
            }
            --retries;
            Sleep(5);
        }
        OpenScope scope{clipLock};
        if (current()) {
            auto tag = GetClipboardData(format);
            auto ptr = tag && GlobalSize(tag) >= sizeof(nonce) ? GlobalLock(tag) : nullptr;
            const bool same = ptr && !std::memcmp(ptr, &nonce, sizeof(nonce));
            if (ptr) GlobalUnlock(tag);
            if (same) restored = backup.put();
        }
    }
    abandon();
    return restored;
}
}
