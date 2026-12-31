// Purpose: Exercise temporary paste recovery under extended clipboard contention
// Entry: coop_clipboard_restore_tests
// Layer: L4 test only
// Thread: test message pump and production thread pool timer
// Ownership: in-memory clipboard only, no desktop access
// License: GPL-3.0
#include "../src/transient.h"
#include <cstdlib>
#include <cstring>
#include <iostream>

// Compile the production implementation once against an in-memory clipboard.
// The stub names shadow Win32 only in this translation unit.
namespace coop::clipboard_input {
std::optional<ULONGLONG> fixedTick;
ULONGLONG GetTickCount64() { return fixedTick.value_or(::GetTickCount64()); }
struct FakeClipboard {
    HWND owner{}, opener{};
    bool busy{};
    unsigned transientDenials{};
    bool replaceOnDenial{}, bumpNextClose{};
    unsigned denied{};
    DWORD sequence{};
    std::map<UINT, HANDLE> data;
    void clear() {
        for (const auto& part : data) GlobalFree(part.second);
        data.clear();
    }
    ~FakeClipboard() { clear(); }
} clip;

UINT RegisterClipboardFormatW(const wchar_t* name) {
    static std::map<std::wstring, UINT> formats;
    return formats.emplace(name, static_cast<UINT>(0xc000 + formats.size())).first->second;
}
constexpr auto OpenClipboard = [](HWND hwnd) {
    if (clip.busy || clip.transientDenials) {
        if (clip.transientDenials) --clip.transientDenials;
        if (clip.replaceOnDenial) ++clip.sequence;
        ++clip.denied;
        return false;
    }
    if (clip.opener) return false;
    clip.opener = hwnd;
    return true;
};
bool CloseClipboard() {
    if (!std::exchange(clip.opener,nullptr)) return false;
    if (std::exchange(clip.bumpNextClose,false)) ++clip.sequence;
    return true;
}
HWND GetClipboardOwner() { return clip.owner; }
DWORD GetClipboardSequenceNumber() { return clip.sequence; }
bool EmptyClipboard() {
    if (!clip.opener) return false;
    clip.clear();
    clip.owner = clip.opener;
    ++clip.sequence;
    return true;
}
HANDLE SetClipboardData(UINT format, HANDLE data) {
    if (!clip.opener) {
        SetLastError(ERROR_CLIPBOARD_NOT_OPEN);
        return nullptr;
    }
    if (auto it = clip.data.find(format); it != clip.data.end()) {
        if (it->second && it->second != data) GlobalFree(it->second);
        it->second = data;
    } else {
        clip.data.emplace(format, data);
    }
    ++clip.sequence;
    SetLastError(ERROR_SUCCESS);
    return data;
}
HANDLE GetClipboardData(UINT format) {
    if (!clip.opener || !clip.data.contains(format)) return nullptr;
    if (!clip.data.at(format) && clip.owner)
        SendMessageW(clip.owner, WM_RENDERFORMAT, format, 0);
    return clip.data.at(format);
}
UINT EnumClipboardFormats(UINT previous) {
    const auto next = clip.data.upper_bound(previous);
    return next == clip.data.end() ? 0 : next->first;
}
bool IsClipboardFormatAvailable(UINT format) { return clip.data.contains(format); }
}
#include "../src/transient.cpp"

namespace coop::clipboard_input {
namespace {
#define CHECK(x) do { if (!(x)) { const auto error = GetLastError(); \
    std::cerr << "failed line " << __LINE__ << " " #x " error=" << error << '\n'; std::exit(1); } } while (false)

TemporaryPaste* activeTestPaste{};

LRESULT CALLBACK testOwnerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    if (msg == WM_RENDERFORMAT && activeTestPaste) {
        activeTestPaste->renderFormat(static_cast<UINT>(wp));
        return 0;
    }
    if (msg == WM_RENDERALLFORMATS && activeTestPaste) {
        activeTestPaste->renderAllFormats();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void copyText(HWND owner, const wchar_t* text) {
    const auto bytes = (std::wcslen(text) + 1) * sizeof(wchar_t);
    auto data = GlobalAlloc(GMEM_MOVEABLE, bytes);
    auto ptr = GlobalLock(data);
    CHECK(ptr);
    std::memcpy(ptr, text, bytes);
    GlobalUnlock(data);
    CHECK(OpenClipboard(owner) && EmptyClipboard());
    CHECK(SetClipboardData(CF_UNICODETEXT, data) && CloseClipboard());
}
void expectText(HWND owner, const wchar_t* text) {
    CHECK(OpenClipboard(owner));
    auto data = GetClipboardData(CF_UNICODETEXT);
    auto ptr = static_cast<const wchar_t*>(GlobalLock(data));
    CHECK(ptr && std::wstring_view(ptr) == text);
    GlobalUnlock(data);
    CHECK(CloseClipboard());
}
bool receive(HWND owner, MSG& msg, DWORD timeout) {
    constexpr auto id = TemporaryPaste::ready;
    const auto end = GetTickCount64() + timeout;
    while (!PeekMessageW(&msg, owner, id, id, PM_REMOVE)) {
        const auto now = GetTickCount64();
        if (now >= end) return false;
        CHECK(MsgWaitForMultipleObjects(0, nullptr, FALSE,
            static_cast<DWORD>(end - now), QS_POSTMESSAGE) != WAIT_FAILED);
    }
    return true;
}
void fencedOpenRejects(HWND owner) {
    // Pure in-memory Win32 shadow: validator sees the SAME open, never the body.
    // Change the simulated owner/content between external preflight and product Open.
    copyText(owner,L"unrecognized sentinel");
    const auto seq=clip.sequence;
    const auto original=clip.data.at(CF_UNICODETEXT);
    static bool heldDuringCheck{}, closingCalled{};
    const ClipboardTestFence deny{
        +[](HWND received) noexcept { heldDuringCheck=clip.opener==received; return false; },
        +[]() noexcept { closingCalled=true; }
    };
    setClipboardTestFence(&deny);
    TemporaryPaste temporary;
    CHECK(!temporary.begin(owner,L"must not replace"));
    CHECK(heldDuringCheck && !closingCalled && !clip.opener && !temporary.active());
    CHECK(clip.owner==owner && clip.sequence==seq && clip.data.at(CF_UNICODETEXT)==original);
    setClipboardTestFence(nullptr);
    expectText(owner,L"unrecognized sentinel");
    std::cout<<"PASS rejected native Open leaves existing in-memory clipboard untouched\n";
}
void explicitWriteBoundary(HWND owner) {
    static HANDLE backing{},returned{};
    static DWORD before{},after{};
    static bool setLocked{},closingHeld{},publishedAfterRelease{},closedOK{};
    const ClipboardTestFence probe{
        +[](HWND w) noexcept { return w && clip.opener==w; },
        +[]() noexcept { closingHeld=!!clip.opener; before=clip.sequence; },
        +[](bool ok) noexcept { closedOK=ok; publishedAfterRelease=!clip.opener; after=clip.sequence; },
        +[](UINT f,HANDLE in,HANDLE out) noexcept {
            setLocked=clip.opener && clip.opener==clip.owner && f==CF_UNICODETEXT;
            backing=in; returned=out;
        }
    };
    setClipboardTestFence(&probe);
    CHECK(openClipboardFenced(owner) && EmptyClipboard());
    auto original=GlobalAlloc(GMEM_MOVEABLE|GMEM_ZEROINIT,8);
    CHECK(original && setClipboardExplicit(CF_UNICODETEXT,original)==original);
    clip.bumpNextClose=true;
    CHECK(closeClipboardFenced() && closedOK && closingHeld && publishedAfterRelease && after==before+1);
    CHECK(setLocked && backing==original && returned==original && clip.data.at(CF_UNICODETEXT)==original);
    CHECK(!closeClipboardFenced() && !closedOK); // failure delivered as failure; no synthetic second success
    setClipboardTestFence(nullptr);
    std::cout<<"PASS original explicit handle and true pre/post-Close order with sequence synthesis in shadow\\n";
}
void delayedConsumptionAndFallback(HWND owner) {
    {
        TemporaryPaste paste;
        activeTestPaste = &paste;
        copyText(owner, L"original");
        const auto start = ::GetTickCount64();
        fixedTick = start;
        CHECK(paste.begin(owner, L"temporary") && !paste.wasRendered());
        fixedTick = start + 600;
        expectText(owner, L"temporary");
        CHECK(paste.wasRendered());
        MSG msg{};
        CHECK(receive(owner, msg, 2000));
        fixedTick = start + 600 + postRenderRestoreDelayMs - 1;
        CHECK(!paste.restore(msg.wParam));
        const auto stale = msg.wParam;
        CHECK(receive(owner, msg, 2000));
        fixedTick = start + 600 + postRenderRestoreDelayMs;
        CHECK(!paste.restore(stale) && paste.restore(msg.wParam));
        fixedTick.reset();
        expectText(owner, L"original");
        activeTestPaste = nullptr;
    }
    {
        TemporaryPaste paste;
        activeTestPaste = &paste;
        copyText(owner, L"original");
        const auto start = ::GetTickCount64();
        fixedTick = start;
        CHECK(paste.begin(owner, L"temporary"));
        fixedTick.reset();
        MSG msg{};
        CHECK(receive(owner, msg, 3000));
        fixedTick = start + unconsumedPasteDelayMs - 1;
        CHECK(!paste.restore(msg.wParam) && !paste.wasRendered());
        fixedTick.reset();
        const auto stale = msg.wParam;
        CHECK(receive(owner, msg, 3000));
        fixedTick = start + unconsumedPasteDelayMs;
        CHECK(!paste.restore(stale) && paste.restore(msg.wParam));
        fixedTick.reset();
        expectText(owner, L"original");
        activeTestPaste = nullptr;
    }
    std::cout << "PASS delayed WM_RENDERFORMAT receipt and unconsumed fallback\n";
}
void actionContention(HWND owner) {
    TemporaryPaste paste;
    activeTestPaste = &paste;
    copyText(owner, L"original");
    CHECK(!paste.begin(nullptr, L"invalid") && !paste.begin(owner, L""));
    CHECK(!paste.begin(owner, std::wstring(L"a\0b", 3)));
    CHECK(paste.begin(owner, L"pending"));
    CHECK(!paste.begin(owner, L"duplicate"));
    SendMessageW(owner, WM_RENDERFORMAT, CF_DIB, 0);
    CHECK(!paste.wasRendered());
    SendMessageW(owner, WM_RENDERALLFORMATS, 0, 0);
    CHECK(!paste.active() && !paste.backupParts());
    expectText(owner, L"original");
    CHECK(paste.begin(owner, L"replaced"));
    copyText(owner, L"new copy");
    SendMessageW(owner, WM_RENDERALLFORMATS, 0, 0);
    expectText(owner, L"new copy");
    copyText(owner, L"original");
    clip.denied = 0;
    clip.transientDenials = 1;
    CHECK(paste.begin(owner, L"temporary") && clip.denied == 1);
    expectText(owner, L"temporary");
    clip.transientDenials = 1;
    CHECK(paste.stop() && clip.denied == 2);
    expectText(owner, L"original");
    clip.transientDenials = 1;
    clip.replaceOnDenial = true;
    CHECK(!paste.begin(owner, L"stale") && !clip.opener && !paste.current());
    clip.replaceOnDenial = false;
    expectText(owner, L"original");
    activeTestPaste = nullptr;
    std::cout << "PASS bounded action retry, newer sequence preserved\n";
}
enum class Scenario { restore, replace, shutdown };
void contention(HWND owner, Scenario scenario) {
    TemporaryPaste paste;
    activeTestPaste = &paste;
    copyText(owner, L"original");
    CHECK(paste.begin(owner, L"temporary"));
    expectText(owner, L"temporary");
    clip.denied = 0;
    clip.busy = true;
    const auto start = GetTickCount64();
    MSG msg{};
    // Count real open attempts so an early notification cannot shorten the test.
    const unsigned target = scenario == Scenario::shutdown ? 1u : 8u;
    while (clip.denied < target) {
        CHECK(receive(owner, msg, 5000));
        CHECK(!paste.restore(msg.wParam) && paste.current());
    }
    if (scenario == Scenario::shutdown) {
        const auto closing = GetTickCount64();
        paste.shutdown();
        CHECK(GetTickCount64() - closing < 1500 && !paste.current());
    } else {
        CHECK(GetTickCount64() - start > 4064);
    }
    clip.busy = false;
    const auto released = GetTickCount64();
    std::cout << "simulated contention " << released - start << " ms" << std::endl;
    if (scenario == Scenario::shutdown) {
        CHECK(!paste.restore(msg.wParam) && !receive(owner, msg, 250));
        activeTestPaste = nullptr;
        std::cout << "PASS bounded shutdown and cancellation\n";
        return;
    }
    expectText(owner, L"temporary");
    // Deliberately use the same HWND so the owner check alone cannot save a new copy.
    if (scenario == Scenario::replace) copyText(owner, L"new copy");
    CHECK(receive(owner, msg, 5000));
    CHECK(paste.restore(msg.wParam) && !paste.restore(msg.wParam));
    std::cout << "next wake after " << GetTickCount64() - released << " ms\n";
    expectText(owner, scenario == Scenario::replace ? L"new copy" : L"original");
    CHECK(!receive(owner, msg, 100));
    activeTestPaste = nullptr;
    std::cout << (scenario == Scenario::replace ? "PASS newer copy wins\n" : "PASS automatic restore\n");
}
}
}
int main() {
    using namespace coop::clipboard_input;
    WNDCLASSW wc{};
    wc.lpfnWndProc = testOwnerProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"CoopTools.RestoreTestOwner";
    CHECK(RegisterClassW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
    auto owner = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    CHECK(owner);
    fencedOpenRejects(owner);
    explicitWriteBoundary(owner);
    delayedConsumptionAndFallback(owner);
    actionContention(owner);
    contention(owner, Scenario::restore);
    contention(owner, Scenario::replace);
    contention(owner, Scenario::shutdown);
    CHECK(DestroyWindow(owner));
}
