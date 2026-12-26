// Purpose: Validate a phrase target and replace the matched trigger in one input batch
// Entry: Expander::apply, expand
// Layer: L4
// Thread: host STA outside low-level hook callbacks
// Ownership: no keystroke log or persistent input buffer
// License: GPL-3.0
#include "native.h"
#include <coop/PhysicalInput.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <memory>
#include <mutex>
#include <thread>

namespace coop::clipboard_input {
using foundation::ComPtr;
namespace {
std::wstring uuid() {
    GUID guid{};
    wchar_t buf[40]{};
    check(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, buf, 40) == 39);
    return {buf + 1, 36};
}
bool startsWithI(std::wstring_view text, std::wstring_view prefix) noexcept {
    return text.size() >= prefix.size() && !_wcsnicmp(text.data(), prefix.data(), prefix.size());
}
bool equalsI(std::wstring_view a, std::wstring_view b) noexcept {
    return a.size() == b.size() && !_wcsnicmp(a.data(), b.data(), a.size());
}
struct UiaProbeResult {
    bool ok{};
    DWORD pid{};
    bool isPassword{true};
    long controlType{};
};
struct UiaProbeState {
    std::mutex mutex;
    std::condition_variable cv;
    bool stopping{};
    bool inFlight{};
    uint64_t reqSeq{};
    uint64_t doneSeq{};
    Target reqTarget{};
    unsigned reqGen{};
    UiaProbeResult lastResult{};
    Target cachedTarget{};
    unsigned cachedGen{};
    ULONGLONG cachedTick{};
    bool hasCache{};
};
void uiaProbeWorker(std::shared_ptr<UiaProbeState> state) noexcept {
    const HRESULT initHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct CoGuard {
        bool active;
        ~CoGuard() { if (active) CoUninitialize(); }
    } coGuard{SUCCEEDED(initHr)};
    ComPtr<IUIAutomation> uia;
    ComPtr<IUIAutomationCacheRequest> cacheReq;
    if (SUCCEEDED(initHr)) {
        if (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia))) && uia) {
            ComPtr<IUIAutomation2> uia2;
            if (SUCCEEDED(uia->QueryInterface(IID_PPV_ARGS(&uia2))) && uia2) {
                (void)uia2->put_ConnectionTimeout(40);
                (void)uia2->put_TransactionTimeout(50);
            }
        } else {
            (void)CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia));
        }
        if (uia && SUCCEEDED(uia->CreateCacheRequest(&cacheReq)) && cacheReq) {
            if (FAILED(cacheReq->AddProperty(UIA_ProcessIdPropertyId)) ||
                FAILED(cacheReq->AddProperty(UIA_IsPasswordPropertyId)) ||
                FAILED(cacheReq->AddProperty(UIA_ControlTypePropertyId)) ||
                FAILED(cacheReq->put_TreeScope(TreeScope_Element))) {
                cacheReq.Reset();
            }
        }
    }
    std::unique_lock lock(state->mutex);
    for (;;) {
        state->cv.wait(lock, [&]{ return state->stopping || state->reqSeq != state->doneSeq; });
        if (state->stopping) break;
        const uint64_t seq = state->reqSeq;
        const Target target = state->reqTarget;
        const unsigned gen = state->reqGen;
        lock.unlock();
        UiaProbeResult res{};
        if (uia && cacheReq) {
            ComPtr<IUIAutomationElement> elem;
            if (SUCCEEDED(uia->GetFocusedElementBuildCache(cacheReq.Get(), &elem)) && elem) {
                int pid{};
                BOOL password = TRUE;
                CONTROLTYPEID ctrl{};
                if (SUCCEEDED(elem->get_CachedProcessId(&pid)) &&
                    SUCCEEDED(elem->get_CachedIsPassword(&password)) &&
                    SUCCEEDED(elem->get_CachedControlType(&ctrl))) {
                    res.ok = true;
                    res.pid = static_cast<DWORD>(pid);
                    res.isPassword = password != FALSE;
                    res.controlType = static_cast<long>(ctrl);
                }
            }
        }
        lock.lock();
        state->lastResult = res;
        state->doneSeq = seq;
        state->inFlight = false;
        if (!state->stopping && res.ok) {
            state->cachedTarget = target;
            state->cachedGen = gen;
            state->cachedTick = GetTickCount64();
            state->hasCache = true;
        } else {
            state->hasCache = false;
        }
        state->cv.notify_all();
    }
    cacheReq.Reset();
    uia.Reset();
}
}
// A native Edit exposes the actual caret and its line without fetching the entire document.
std::optional<EditSnapshot> editSuffix(HWND edit) {
    if (!ordinaryEdit(edit)) return {};
    auto call = [edit](UINT msg, WPARAM w = 0, LPARAM l = 0) -> LONG {
        DWORD_PTR result{};
        check(SendMessageTimeoutW(edit, msg, w, l, SMTO_BLOCK | SMTO_ABORTIFHUNG, 100, &result) != 0);
        return static_cast<LONG>(result);
    };
    DWORD start{}, end{};
    call(EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    if (!start || start != end || end > INT_MAX) return {};
    LONG line = call(EM_LINEFROMCHAR, end);
    LONG base = call(EM_LINEINDEX, line);
    if (base < 0 || base > static_cast<LONG>(end)) return {};
    bool newline = base == static_cast<LONG>(end);
    LONG pos = static_cast<LONG>(end) - base;
    if (newline) {
        if (!line) return {};
        --line;
        base = call(EM_LINEINDEX, line);
        if (base < 0) return {};
        pos = call(EM_LINELENGTH, base);
    }
    if (pos <= 0 || pos > 65534) return {};
    std::wstring buf(static_cast<size_t>(pos) + 1, 0);
    buf.front() = static_cast<wchar_t>(pos);
    if (call(EM_GETLINE, line, reinterpret_cast<LPARAM>(buf.data())) < pos) return {};
    buf.resize(pos);
    if (buf.size() > 66) buf.erase(0, buf.size()-66);
    const LONG breakWidth = static_cast<LONG>(end) - base - pos;
    if (newline) {
        if (breakWidth < 1 || breakWidth > 2) return {};
        buf.push_back(L'\r');
    }
    return EditSnapshot{std::move(buf), static_cast<LONG>(end), breakWidth};
}
ExpandedOutput expand(std::wstring_view pattern, std::wstring_view sample, bool preview) {
    TemplateExpansionContext ctx;
    ctx.now = TextExpanderMatcher::currentLocalDateTime();
    ctx.clipboardText = sample;
    ctx.uuidGenerator = uuid;
    wchar_t user[257]{};
    DWORD n = static_cast<DWORD>(std::size(user));
    if (preview) ctx.userName = L"Example";
    else if (pattern.find(L"{{user}}") != pattern.npos && GetUserNameW(user, &n)) ctx.userName = user;
    wchar_t lang[LOCALE_NAME_MAX_LENGTH]{};
    GetUserDefaultLocaleName(lang, LOCALE_NAME_MAX_LENGTH);
    const auto locale = detail::utf16ToUtf8(lang);
    ctx.localeCode = locale;
    auto out = TextExpanderMatcher::expandTemplateWithContext(pattern, ctx);
    require(out.text.size() <= 65536);
    return out;
}
namespace {
class UiaProbeController {
    std::mutex ctrlMutex_;
    std::shared_ptr<UiaProbeState> state_;
    std::thread worker_;
    std::shared_ptr<UiaProbeState> ensureState() noexcept {
        std::lock_guard lock(ctrlMutex_);
        if (!state_) {
            try {
                auto fresh = std::make_shared<UiaProbeState>();
                worker_ = std::thread(uiaProbeWorker, fresh);
                state_ = std::move(fresh);
            } catch (...) {
                return {};
            }
        }
        return state_;
    }
public:
    ~UiaProbeController() { shutdown(); }
    UiaProbeResult query(const Target& target, unsigned generation, DWORD timeoutMs) noexcept {
        auto state = ensureState();
        if (!state) return {};
        std::unique_lock lock(state->mutex);
        const auto now = GetTickCount64();
        if (state->hasCache && state->cachedGen == generation &&
            state->cachedTarget.window == target.window &&
            state->cachedTarget.focus == target.focus &&
            state->cachedTarget.process == target.process &&
            state->cachedTarget.focus_process == target.focus_process &&
            now >= state->cachedTick && now - state->cachedTick <= 150) {
            return state->lastResult;
        }
        if (state->inFlight || state->stopping) return {};
        const uint64_t seq = ++state->reqSeq;
        state->reqTarget = target;
        state->reqGen = generation;
        state->inFlight = true;
        state->cv.notify_one();
        const bool ready = state->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&]{
            return state->doneSeq == seq || state->stopping;
        });
        if (!ready || state->stopping) return {};
        return state->lastResult;
    }
    void invalidateCache() noexcept {
        std::shared_ptr<UiaProbeState> state;
        {
            std::lock_guard lock(ctrlMutex_);
            state = state_;
        }
        if (!state) return;
        std::lock_guard lock(state->mutex);
        state->hasCache = false;
    }
    void shutdown() noexcept {
        std::shared_ptr<UiaProbeState> state;
        std::thread worker;
        {
            std::lock_guard lock(ctrlMutex_);
            state = std::move(state_);
            worker = std::move(worker_);
        }
        if (!state) return;
        bool busy = false;
        {
            std::unique_lock lock(state->mutex);
            state->stopping = true;
            state->hasCache = false;
            state->cv.notify_all();
            if (state->inFlight) {
                state->cv.wait_for(lock, std::chrono::milliseconds(150), [&]{ return !state->inFlight; });
            }
            busy = state->inFlight;
        }
        if (worker.joinable()) {
            if (!busy) worker.join();
            else worker.detach();
        }
    }
};
UiaProbeController& uiaProbe() noexcept {
    static UiaProbeController controller;
    return controller;
}
}
void invalidateUiaProbeCache() noexcept {
    uiaProbe().invalidateCache();
}
void shutdownUiaProbe() noexcept {
    uiaProbe().shutdown();
}
bool evaluateUiaSafetyPolicy(bool verifiedNativeEdit,
                             const Target& target,
                             bool uiaSucceeded,
                             DWORD uiaPid,
                             bool uiaIsPassword,
                             long uiaControlType) noexcept {
    if (!uiaSucceeded) return verifiedNativeEdit;
    const bool pidMatch = (uiaPid == target.focus_process || uiaPid == target.process);
    if (!pidMatch || uiaIsPassword) return false;
    if (!verifiedNativeEdit) {
        const std::wstring_view cls(target.window_class);
        const bool browserLike = startsWithI(cls, L"Chrome_WidgetWin_") ||
                                 equalsI(cls, L"MozillaWindowClass") ||
                                 equalsI(cls, L"ApplicationFrameWindow");
        if (browserLike &&
            (uiaControlType == UIA_PaneControlTypeId || uiaControlType == UIA_WindowControlTypeId)) {
            return false;
        }
    }
    return true;
}
bool Expander::safe(const Target& target) const {
    if (!focused(target) || sensitive(target.window) || !target.focus || sensitive(target.focus)) return false;
    const bool edit = nativeEdit(target.focus);
    if (edit && !ordinaryEdit(target.focus)) return false;
    const auto probe = uiaProbe().query(target, generation, 50);
    return evaluateUiaSafetyPolicy(edit, target, probe.ok, probe.pid, probe.isPassword, probe.controlType) &&
           focused(target);
}
bool Expander::apply(const MatchResult& match, const Target& target) {
    const auto ticket = generation;
    if (!store || !safe(target) || generation != ticket || count) return false;
    const auto pattern = detail::utf8ToUtf16(match.rule.replacement);
    std::wstring sample;
    if (TextExpanderMatcher::templateUsesClipboard(pattern)) {
        auto value = capture(sink, true);
        if (!value.clip) return false;
        sample = detail::utf8ToUtf16(value.clip->bytes);
    }
    auto output = expand(pattern, sample, false);
    TextExpanderMatcher::applyDelimiterRetention(output, match);
    const bool direct = TextExpanderMatcher::isFastDirectUnicodeCandidate(output.text);
    std::vector<INPUT> keys;
    auto key = [&](WORD vk, DWORD flags = 0, WORD scan = 0) {
        INPUT k{};
        k.type = INPUT_KEYBOARD;
        k.ki.wVk = vk;
        k.ki.dwExtraInfo = physical_input::SELF_TAG;
        k.ki.wScan = scan;
        k.ki.dwFlags = flags;
        keys.push_back(k);
    };
    auto pair = [&](WORD vk, DWORD flags = 0, WORD scan = 0) {
        key(vk, flags, scan);
        key(vk, flags | KEYEVENTF_KEYUP, scan);
    };
    for (size_t i = 0; i < match.eraseCount; ++i) pair(VK_BACK);
    if (direct) {
        for (auto ch : output.text) pair(0, KEYEVENTF_UNICODE, ch);
    } else {
        // One batch prevents physical keystrokes from interleaving with the erase and paste.
        using platform_win::PasteShortcut;
        auto shortcut = platform_win::ClassifyPasteShortcut(target.window_class);
        if (shortcut == PasteShortcut::CtrlV) shortcut = platform_win::ClassifyPasteShortcut(target.focus_class);
        if (shortcut != PasteShortcut::ShiftInsert) key(VK_LCONTROL);
        if (shortcut != PasteShortcut::CtrlV) key(VK_LSHIFT);
        if (shortcut == PasteShortcut::ShiftInsert) pair(VK_INSERT, KEYEVENTF_EXTENDEDKEY);
        else pair('V');
        if (shortcut != PasteShortcut::CtrlV) key(VK_LSHIFT, KEYEVENTF_KEYUP);
        if (shortcut != PasteShortcut::ShiftInsert) key(VK_LCONTROL, KEYEVENTF_KEYUP);
    }
    for (size_t i = 0; i < output.moveLeftSteps; ++i) pair(VK_LEFT, KEYEVENTF_EXTENDEDKEY);
    for (int vk : {VK_CONTROL,VK_MENU,VK_SHIFT,VK_LWIN,VK_RWIN})
        if (GetAsyncKeyState(vk) & 0x8000) return false;
    if (!direct && !temporary.begin(sink, output.text)) return false;
    if (!focused(target) || count || generation != ticket || (!direct && !temporary.current())) {
        if (!direct) temporary.stop();
        return false;
    }
    const auto sent = SendInput(static_cast<UINT>(keys.size()), keys.data(), sizeof(INPUT));
    if (sent != keys.size()) {
        // A short write can leave the paste modifiers or the last character down.
        for (size_t i = sent; i > 0; --i) {
            auto event = keys[i-1];
            if (event.ki.dwFlags & KEYEVENTF_KEYUP) continue;
            const auto released = std::any_of(keys.begin()+i,keys.begin()+sent,[&](const INPUT& later) {
                return later.ki.wVk == event.ki.wVk && (later.ki.dwFlags & KEYEVENTF_KEYUP);
            });
            if (!released) {
                event.ki.dwFlags |= KEYEVENTF_KEYUP;
                SendInput(1,&event,sizeof(event));
            }
        }
        if (!direct && !sent) temporary.stop();
        return false;
    }
    store->recordHit(match.rule.id);
    return true;
}
}
