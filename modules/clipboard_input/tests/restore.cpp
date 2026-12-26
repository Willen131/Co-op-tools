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
    bool replaceOnDenial{};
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
bool CloseClipboard() { return std::exchange(clip.opener, nullptr) != nullptr; }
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
    if (!clip.opener || !clip.data.emplace(format, data).second) return nullptr;
    ++clip.sequence;
    return data;
}
HANDLE GetClipboardData(UINT format) {
    return clip.opener && clip.data.contains(format) ? clip.data.at(format) : nullptr;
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
void earlyWake(HWND owner) {
    TemporaryPaste paste;
    copyText(owner, L"original");
    const auto start = ::GetTickCount64();
    fixedTick = start;
    CHECK(paste.begin(owner, L"temporary"));
    fixedTick.reset();
    MSG msg{};
    CHECK(receive(owner, msg, 2000));
    fixedTick = start + 159;
    CHECK(!paste.restore(msg.wParam));
    fixedTick.reset();
    expectText(owner, L"temporary");
    const auto stale = msg.wParam;
    CHECK(receive(owner, msg, 2000));
    // The Windows tick can still be between 144 and 159 ms when the 1 ms
    // rearm fires. Drive both sides of the deadline from the same clock.
    fixedTick = start + 160;
    CHECK(!paste.restore(stale) && paste.restore(msg.wParam));
    fixedTick.reset();
    expectText(owner, L"original");
    std::cout << "PASS early wake deferred to 160 ms\n";
}
void actionContention(HWND owner) {
    TemporaryPaste paste;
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
    std::cout << "PASS bounded action retry, newer sequence preserved\n";
}
enum class Scenario { restore, replace, shutdown };
void contention(HWND owner, Scenario scenario) {
    TemporaryPaste paste;
    copyText(owner, L"original");
    CHECK(paste.begin(owner, L"temporary"));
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
    std::cout << (scenario == Scenario::replace ? "PASS newer copy wins\n" : "PASS automatic restore\n");
}
}
}
int main() {
    using namespace coop::clipboard_input;
    auto owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    CHECK(owner);
    earlyWake(owner);
    actionContention(owner);
    contention(owner, Scenario::restore);
    contention(owner, Scenario::replace);
    contention(owner, Scenario::shutdown);
    CHECK(DestroyWindow(owner));
}
