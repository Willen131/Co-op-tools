// Purpose: Keycast smart filter, combo tokenizer, password suppression and spring animation
// Entry: KeycastEngine
// Layer: L4 present_assist (private)
// Thread: Caller-synchronized; static helpers thread-safe
// Ownership: Value types only
// License: GPL-3.0
#include "keycast_core.h"
#include <coop/foundation.h>
#include <objbase.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <new>
#include <thread>

namespace coop::present_assist::detail {
namespace {
std::string trimA(std::string_view sv) {
    size_t a = 0, b = sv.size();
    while (a < b && static_cast<unsigned char>(sv[a]) <= ' ') ++a;
    while (b > a && static_cast<unsigned char>(sv[b - 1]) <= ' ') --b;
    return std::string(sv.substr(a, b - a));
}

bool isFunctionalVk(DWORD vk) noexcept {
    return (vk >= VK_F1 && vk <= VK_F24) || vk == VK_ESCAPE || vk == VK_TAB ||
           vk == VK_RETURN || vk == VK_BACK || vk == VK_DELETE || vk == VK_INSERT ||
           vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT ||
           (vk >= VK_LEFT && vk <= VK_DOWN) || vk == VK_CAPITAL || vk == VK_NUMLOCK ||
           vk == VK_SCROLL || vk == VK_SNAPSHOT || vk == VK_PAUSE || vk == VK_APPS;
}

std::string vkName(DWORD vk) {
    if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk));
    if (vk >= '0' && vk <= '9') return std::string(1, static_cast<char>(vk));
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "Num" + std::to_string(vk - VK_NUMPAD0);
    switch (vk) {
        case VK_CAPITAL: return "Caps";
        case VK_NUMLOCK: return "NumLock";
        case VK_SCROLL: return "ScrLk";
        case VK_SNAPSHOT: return "PrtSc";
        case VK_PAUSE: return "Pause";
        case VK_APPS: return "Menu";
        case VK_MULTIPLY: return "Num*";
        case VK_ADD: return "Num+";
        case VK_SUBTRACT: return "Num-";
        case VK_DECIMAL: return "Num.";
        case VK_DIVIDE: return "Num/";
        case VK_SEPARATOR: return "NumSep";
        case VK_CLEAR: return "Clear";
        case VK_VOLUME_UP: return "VolUp";
        case VK_VOLUME_DOWN: return "VolDown";
        case VK_VOLUME_MUTE: return "Mute";
        case VK_MEDIA_PLAY_PAUSE: return "Play/Pause";
        case VK_MEDIA_NEXT_TRACK: return "Next";
        case VK_MEDIA_PREV_TRACK: return "Prev";
        case VK_MEDIA_STOP: return "Stop";
        case VK_OEM_102: return "OEM102";
        case VK_SPACE: return "Space";
        case VK_RETURN: return "Enter";
        case VK_ESCAPE: return "Esc";
        case VK_BACK: return "Backspace";
        case VK_TAB: return "Tab";
        case VK_DELETE: return "Del";
        case VK_INSERT: return "Ins";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_PRIOR: return "PgUp";
        case VK_NEXT: return "PgDn";
        case VK_LEFT: return "Left";
        case VK_RIGHT: return "Right";
        case VK_UP: return "Up";
        case VK_DOWN: return "Down";
        case VK_OEM_PLUS: return "+";
        case VK_OEM_MINUS: return "-";
        case VK_OEM_COMMA: return ",";
        case VK_OEM_PERIOD: return ".";
        case VK_OEM_1: return ";";
        case VK_OEM_2: return "/";
        case VK_OEM_3: return "`";
        case VK_OEM_4: return "[";
        case VK_OEM_5: return "\\";
        case VK_OEM_6: return "]";
        case VK_OEM_7: return "'";
        default: {
            constexpr char digits[] = "0123456789ABCDEF";
            std::string name = "VK_";
            name += digits[(vk >> 4) & 15];
            name += digits[vk & 15];
            return name;
        }
    }
}
} // namespace

KeycastSettings KeycastEngine::sanitizeSettings(const KeycastSettings& raw) noexcept {
    KeycastSettings s = raw;
    s.mergeTimeoutMs = std::clamp(s.mergeTimeoutMs, 200, 5000);
    s.displayDurationMs = std::clamp(s.displayDurationMs, 600, 10000);
    s.fontSize = std::clamp(s.fontSize, 14, 64);
    s.customXPct = std::isfinite(s.customXPct) ? std::clamp(s.customXPct, 0.f, 100.f) : 4.f;
    s.customYPct = std::isfinite(s.customYPct) ? std::clamp(s.customYPct, 0.f, 100.f) : 6.f;
    s.opacity = std::clamp(s.opacity, 20, 100);
    if (!validKeycastPosition(s.position)) s.position = "top_left";
    if (s.filterMode > KeycastFilterMode::ShortcutsOnly)
        s.filterMode = KeycastFilterMode::ShortcutsAndConfirm;
    return s;
}

std::vector<std::string> KeycastEngine::splitComboTokens(std::string_view combo) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < combo.size()) {
        const size_t plus = combo.find('+', pos);
        if (plus == pos && pos + 1 == combo.size()) {
            out.emplace_back("+");
            break;
        }
        std::string tok = trimA(plus == std::string_view::npos ? combo.substr(pos) : combo.substr(pos, plus - pos));
        if (tok == "Num" && plus != std::string_view::npos && plus + 1 == combo.size()) {
            out.emplace_back("Num+");
            break;
        }
        if (!tok.empty()) out.push_back(std::move(tok));
        if (plus == std::string_view::npos) break;
        pos = plus + 1;
        if (pos < combo.size() && combo[pos] == '+' && (pos + 1 == combo.size() || combo[pos + 1] == ' ')) {
            out.emplace_back("+");
            break;
        }
    }
    return out;
}

bool KeycastEngine::isPowerPointSlideshowClass(std::wstring_view className) noexcept {
    return className == L"screenClass" || className == L"PPTFrameClass" ||
           className == L"PP97FrameClass" || className == L"PP10FrameClass" ||
           className == L"PP11FrameClass" || className == L"PP12FrameClass" ||
           className == L"wpspresentation";
}

namespace {
enum class ProbeVerdict : uint8_t {
    SafeNonPassword = 0,
    Password = 1,
    UnknownOrTimeout = 2,
};

bool isNativeEditClass(const wchar_t* cls) noexcept {
    return cls && *cls &&
           (_wcsicmp(cls, L"Edit") == 0 || _wcsnicmp(cls, L"RichEdit", 8) == 0 ||
            _wcsicmp(cls, L"RICHEDIT") == 0);
}

bool isNativeNonEditableLeafClass(const wchar_t* cls) noexcept {
    return cls && *cls && (_wcsicmp(cls, L"Static") == 0 || _wcsicmp(cls, L"Button") == 0);
}

bool isCredentialWindowClass(const wchar_t* cls) noexcept {
    return cls && *cls &&
           (_wcsicmp(cls, L"Credential Dialog Xaml Host") == 0 || _wcsnicmp(cls, L"AuthUI", 6) == 0);
}

bool isNativeLeafWindow(HWND target) noexcept {
    if (!target || !IsWindow(target)) return false;
    wchar_t cls[128]{}, realCls[128]{};
    if (GetClassNameW(target, cls, static_cast<int>(std::size(cls))) <= 0) return false;
    if (RealGetWindowClassW(target, realCls, static_cast<UINT>(std::size(realCls))) == 0) return false;
    if (isNativeEditClass(cls) && isNativeEditClass(realCls)) return true;
    return isNativeNonEditableLeafClass(cls) && isNativeNonEditableLeafClass(realCls) &&
           GetWindow(target, GW_CHILD) == nullptr;
}

struct FocusProbeState {
    std::mutex mutex;
    std::condition_variable wake, ready;
    uint64_t requested{}, checked{};
    HWND reqTarget{};
    DWORD reqPid{};
    bool reqAllowLeafFallback{};
    bool reqWarmOnly{};
    ProbeVerdict lastVerdict{ProbeVerdict::UnknownOrTimeout};
    bool desiredTracking{};
    bool closing{};
    bool exited{};
    std::atomic<uint64_t> focusEpoch{1};
    std::atomic<bool> inPassword{false};
    std::atomic<HWND> lastPasswordFocus{nullptr};
    std::atomic<HWND> lastPasswordFg{nullptr};
    std::atomic<DWORD> passwordExitTick{0};
    std::atomic<HWND> passwordExitFg{nullptr};
    std::atomic<bool> hasPasswordExit{false};
    std::atomic<HWND> lastVerifiedSafeEdit{nullptr};
};

class FocusChangedHandler final : public IUIAutomationFocusChangedEventHandler {
    std::atomic<ULONG> refs_{1};
    std::weak_ptr<FocusProbeState> state_;

public:
    explicit FocusChangedHandler(std::weak_ptr<FocusProbeState> state) noexcept : state_(std::move(state)) {}
    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const ULONG next = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (next == 0) delete this;
        return next;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IUIAutomationFocusChangedEventHandler)) {
            *ppv = static_cast<IUIAutomationFocusChangedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE HandleFocusChangedEvent(IUIAutomationElement* sender) noexcept override {
        const auto s = state_.lock();
        if (!s) return S_OK;
        s->focusEpoch.fetch_add(1, std::memory_order_acq_rel);
        const HWND fg = GetForegroundWindow();
        HWND nativeHwnd = nullptr;
        if (sender) {
            UIA_HWND raw{};
            if (SUCCEEDED(sender->get_CachedNativeWindowHandle(&raw)) && raw) {
                nativeHwnd = reinterpret_cast<HWND>(raw);
            }
        }
        BOOL pwd = FALSE;
        const bool hasPwd = sender && SUCCEEDED(sender->get_CachedIsPassword(&pwd));
        const HWND mark = nativeHwnd ? nativeHwnd : fg;
        if (s->lastVerifiedSafeEdit.load(std::memory_order_acquire) != mark) {
            s->lastVerifiedSafeEdit.store(nullptr, std::memory_order_release);
        }
        const bool isPwd = (hasPwd && pwd != FALSE) || (!hasPwd && !isNativeLeafWindow(mark));
        if (isPwd) {
            s->lastPasswordFocus.store(mark, std::memory_order_release);
            s->lastPasswordFg.store(fg, std::memory_order_release);
            s->inPassword.store(true, std::memory_order_release);
        } else if (s->inPassword.exchange(false, std::memory_order_acq_rel)) {
            const HWND prevFg = s->lastPasswordFg.load(std::memory_order_acquire);
            const HWND prevFocus = s->lastPasswordFocus.load(std::memory_order_acquire);
            s->passwordExitFg.store(prevFg ? prevFg : prevFocus, std::memory_order_release);
            s->passwordExitTick.store(GetTickCount(), std::memory_order_release);
            s->hasPasswordExit.store(true, std::memory_order_release);
        }
        return S_OK;
    }
};

// Never reuse a negative result across fields sharing a browser HWND.
class FocusProbe {
    std::shared_ptr<FocusProbeState> state_;
    std::thread thread_;

    static ProbeVerdict evalElement(IUIAutomationElement* el, DWORD expectedPid) noexcept {
        if (!el) return ProbeVerdict::UnknownOrTimeout;
        int elPid = 0;
        if (FAILED(el->get_CachedProcessId(&elPid)) || elPid <= 0 ||
            static_cast<DWORD>(elPid) != expectedPid) {
            return ProbeVerdict::UnknownOrTimeout;
        }
        BOOL password = TRUE;
        if (FAILED(el->get_CachedIsPassword(&password))) return ProbeVerdict::UnknownOrTimeout;
        return password != FALSE ? ProbeVerdict::Password : ProbeVerdict::SafeNonPassword;
    }

    static void run(std::shared_ptr<FocusProbeState> s) noexcept {
        const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            Microsoft::WRL::ComPtr<IUIAutomation> automation;
            Microsoft::WRL::ComPtr<IUIAutomationCacheRequest> cacheReq;
            Microsoft::WRL::ComPtr<FocusChangedHandler> handler;
            if (SUCCEEDED(init) &&
                (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_PPV_ARGS(&automation))) ||
                 SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_PPV_ARGS(&automation)))) &&
                automation) {
                Microsoft::WRL::ComPtr<IUIAutomation2> automation2;
                if (SUCCEEDED(automation.As(&automation2)) && automation2) {
                    (void)automation2->put_ConnectionTimeout(40);
                    (void)automation2->put_TransactionTimeout(50);
                }
                if (SUCCEEDED(automation->CreateCacheRequest(&cacheReq)) && cacheReq) {
                    (void)cacheReq->AddProperty(UIA_IsPasswordPropertyId);
                    (void)cacheReq->AddProperty(UIA_ProcessIdPropertyId);
                    (void)cacheReq->AddProperty(UIA_NativeWindowHandlePropertyId);
                    (void)cacheReq->AddProperty(UIA_ControlTypePropertyId);
                }
                handler.Attach(new (std::nothrow) FocusChangedHandler(s));
            }
            bool trackingRegistered = false;
            for (;;) {
                std::unique_lock guard(s->mutex);
                s->wake.wait(guard, [&] {
                    return s->requested != s->checked || s->desiredTracking != trackingRegistered || s->closing;
                });
                if (s->closing) break;
                if (s->desiredTracking != trackingRegistered) {
                    const bool want = s->desiredTracking;
                    guard.unlock();
                    if (automation && cacheReq && handler) {
                        if (want) {
                            trackingRegistered = SUCCEEDED(
                                automation->AddFocusChangedEventHandler(cacheReq.Get(), handler.Get()));
                        } else {
                            (void)automation->RemoveFocusChangedEventHandler(handler.Get());
                            trackingRegistered = false;
                        }
                    } else {
                        trackingRegistered = want;
                    }
                    continue;
                }
                const uint64_t ticket = s->requested;
                const HWND target = s->reqTarget;
                const DWORD pid = s->reqPid;
                const bool allowLeaf = s->reqAllowLeafFallback;
                const bool warmOnly = s->reqWarmOnly;
                guard.unlock();
                ProbeVerdict verdict = ProbeVerdict::UnknownOrTimeout;
                if (!warmOnly && automation && cacheReq) {
                    Microsoft::WRL::ComPtr<IUIAutomationElement> element;
                    if (automation->GetFocusedElementBuildCache(cacheReq.Get(), &element) == S_OK && element) {
                        verdict = evalElement(element.Get(), pid);
                    }
                    if (verdict == ProbeVerdict::UnknownOrTimeout && allowLeaf && target && IsWindow(target)) {
                        Microsoft::WRL::ComPtr<IUIAutomationElement> leaf;
                        if (automation->ElementFromHandleBuildCache(
                                reinterpret_cast<UIA_HWND>(target), cacheReq.Get(), &leaf) == S_OK && leaf) {
                            verdict = evalElement(leaf.Get(), pid);
                        }
                    }
                }
                guard.lock();
                s->checked = ticket;
                s->lastVerdict = verdict;
                s->ready.notify_all();
            }
            if (trackingRegistered && automation && handler) {
                (void)automation->RemoveFocusChangedEventHandler(handler.Get());
            }
        }
        if (SUCCEEDED(init)) CoUninitialize();
        std::lock_guard guard(s->mutex);
        s->exited = true;
        s->ready.notify_all();
    }

public:
    FocusProbe() : state_(std::make_shared<FocusProbeState>()), thread_(&FocusProbe::run, state_) {}
    ~FocusProbe() {
        {
            std::lock_guard guard(state_->mutex);
            state_->closing = true;
        }
        state_->wake.notify_all();
        bool finished = false;
        {
            std::unique_lock guard(state_->mutex);
            finished = state_->ready.wait_for(
                guard, std::chrono::milliseconds(200), [this] { return state_->exited; });
        }
        if (thread_.joinable()) {
            if (finished) thread_.join();
            else thread_.detach();
        }
    }
    const std::shared_ptr<FocusProbeState>& state() const noexcept { return state_; }
    void warm() {
        std::lock_guard guard(state_->mutex);
        if (state_->requested != state_->checked) return;
        state_->reqWarmOnly = true;
        ++state_->requested;
        state_->wake.notify_one();
    }
    void setTracking(bool active) {
        {
            std::lock_guard guard(state_->mutex);
            state_->desiredTracking = active;
            if (!active) state_->inPassword.store(false, std::memory_order_release);
        }
        state_->wake.notify_one();
    }
    ProbeVerdict probeWindow(HWND target, DWORD expectedPid, bool allowLeafFallback) {
        std::unique_lock guard(state_->mutex);
        state_->reqTarget = target;
        state_->reqPid = expectedPid;
        state_->reqAllowLeafFallback = allowLeafFallback;
        state_->reqWarmOnly = false;
        const uint64_t ticket = ++state_->requested;
        state_->wake.notify_one();
        if (!state_->ready.wait_for(guard, std::chrono::milliseconds(50),
                                    [&] { return state_->checked >= ticket; })) {
            return ProbeVerdict::UnknownOrTimeout;
        }
        return state_->lastVerdict;
    }
    void markNonPassword(HWND target, HWND fg) noexcept {
        if (!state_->inPassword.load(std::memory_order_acquire)) return;
        const HWND prevFg = state_->lastPasswordFg.load(std::memory_order_acquire);
        const HWND prevFocus = state_->lastPasswordFocus.load(std::memory_order_acquire);
        if (prevFg == fg || prevFocus == target) {
            if (state_->inPassword.exchange(false, std::memory_order_acq_rel)) {
                state_->passwordExitFg.store(fg, std::memory_order_release);
                state_->passwordExitTick.store(GetTickCount(), std::memory_order_release);
                state_->hasPasswordExit.store(true, std::memory_order_release);
            }
        } else {
            state_->inPassword.store(false, std::memory_order_release);
        }
    }
};
std::atomic<bool> probeCreated{false};
FocusProbe& probe() {
    static FocusProbe instance;
    probeCreated.store(true, std::memory_order_release);
    return instance;
}
}
void KeycastEngine::warmFocus() noexcept try { probe().warm(); } catch (...) {}
void KeycastEngine::setFocusTrackingActive(bool active) noexcept try {
    if (!active && !probeCreated.load(std::memory_order_acquire)) return;
    probe().setTracking(active);
} catch (...) {}
uint64_t KeycastEngine::currentFocusEpoch() noexcept {
    if (!probeCreated.load(std::memory_order_acquire)) return 1;
    return probe().state()->focusEpoch.load(std::memory_order_acquire);
}
bool KeycastEngine::isCurrentlyInPasswordStateFor(HWND focusHwnd, HWND fgHwnd) noexcept {
    if (!probeCreated.load(std::memory_order_acquire)) return false;
    const auto& s = *probe().state();
    if (!s.inPassword.load(std::memory_order_acquire)) return false;
    const HWND pwdFocus = s.lastPasswordFocus.load(std::memory_order_acquire);
    const HWND pwdFg = s.lastPasswordFg.load(std::memory_order_acquire);
    if (focusHwnd && pwdFocus && focusHwnd == pwdFocus) return true;
    return fgHwnd && pwdFg && fgHwnd == pwdFg && pwdFocus == pwdFg;
}
bool KeycastEngine::isPasswordExitStale(HWND fgHwnd, DWORD eventTimeMs) noexcept {
    if (!fgHwnd || !probeCreated.load(std::memory_order_acquire)) return false;
    const auto& s = *probe().state();
    if (!s.hasPasswordExit.load(std::memory_order_acquire)) return false;
    if (s.passwordExitFg.load(std::memory_order_acquire) != fgHwnd) return false;
    const DWORD exitTick = s.passwordExitTick.load(std::memory_order_acquire);
    const int32_t delta = static_cast<int32_t>(eventTimeMs - exitTick);
    return delta <= 0 && delta > -60000;
}
void KeycastEngine::notifyPasswordObserved(HWND targetHwnd, HWND fgHwnd, DWORD) noexcept try {
    auto& s = *probe().state();
    const HWND mark = targetHwnd ? targetHwnd : fgHwnd;
    s.lastVerifiedSafeEdit.store(nullptr, std::memory_order_release);
    s.lastPasswordFocus.store(mark, std::memory_order_release);
    s.lastPasswordFg.store(fgHwnd ? fgHwnd : mark, std::memory_order_release);
    s.inPassword.store(true, std::memory_order_release);
    s.focusEpoch.fetch_add(1, std::memory_order_acq_rel);
} catch (...) {}
bool KeycastEngine::isNativeEditWindow(HWND targetHwnd) noexcept {
    if (!targetHwnd || !IsWindow(targetHwnd)) return false;
    wchar_t cls[128]{}, realCls[128]{};
    const bool hasCls = GetClassNameW(targetHwnd, cls, static_cast<int>(std::size(cls))) > 0;
    const bool hasReal = RealGetWindowClassW(targetHwnd, realCls, static_cast<UINT>(std::size(realCls))) > 0;
    return (hasCls && isNativeEditClass(cls)) || (hasReal && isNativeEditClass(realCls));
}
bool KeycastEngine::isNativeLeafFocusWindow(HWND targetHwnd) noexcept {
    return isNativeLeafWindow(targetHwnd);
}
bool KeycastEngine::protectedProcess(HWND window) noexcept {
    DWORD pid{};
    if (!window || !GetWindowThreadProcessId(window, &pid) || !pid) return true;
    coop::foundation::UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) return true;
    wchar_t path[32768];
    DWORD length = static_cast<DWORD>(std::size(path));
    if (!QueryFullProcessImageNameW(process.get(), 0, path, &length)) return true;
    const auto slash = wcsrchr(path, L'\\');
    const auto name = slash ? slash + 1 : path;
    static constexpr const wchar_t* kProtected[] = {
        L"CredentialUIBroker.exe", L"LogonUI.exe", L"consent.exe", L"LockApp.exe",
        L"mstsc.exe", L"msrdc.exe", L"vmconnect.exe",
        L"KeePass.exe", L"KeePassXC.exe", L"1Password.exe", L"Bitwarden.exe",
        L"Enpass.exe", L"Dashlane.exe", L"LastPass.exe", L"RoboForm.exe",
        L"NordPass.exe", L"ProtonPass.exe", L"Vaultwarden.exe", L"pwsafe.exe",
    };
    for (const wchar_t* blocked : kProtected) {
        if (_wcsicmp(name, blocked) == 0) return true;
    }
    return false;
}
bool KeycastEngine::isFocusedControlPasswordBox(HWND fgHwnd, uint64_t* outFocusEpoch,
                                                bool periodicRecheck) noexcept try {
    const uint64_t epochBefore = currentFocusEpoch();
    if (outFocusEpoch) *outFocusEpoch = epochBefore;
    if (!fgHwnd || !IsWindow(fgHwnd) || GetForegroundWindow() != fgHwnd) return true;
    if (protectedProcess(fgHwnd)) {
        notifyPasswordObserved(fgHwnd, fgHwnd, GetTickCount());
        return true;
    }
    DWORD pid{};
    const DWORD tid = GetWindowThreadProcessId(fgHwnd, &pid);
    if (!tid || !pid) return true;
    GUITHREADINFO info{sizeof(info)};
    if (!GetGUIThreadInfo(tid, &info)) return true;
    const HWND target = info.hwndFocus ? info.hwndFocus : fgHwnd;
    wchar_t cls[128]{}, realCls[128]{}, fgCls[128]{};
    if (GetClassNameW(target, cls, static_cast<int>(std::size(cls))) <= 0 ||
        RealGetWindowClassW(target, realCls, static_cast<UINT>(std::size(realCls))) == 0) {
        return true;
    }
    if (GetClassNameW(fgHwnd, fgCls, static_cast<int>(std::size(fgCls))) > 0 &&
        isCredentialWindowClass(fgCls)) {
        notifyPasswordObserved(target, fgHwnd, GetTickCount());
        return true;
    }
    if (isCredentialWindowClass(cls) || isCredentialWindowClass(realCls)) {
        notifyPasswordObserved(target, fgHwnd, GetTickCount());
        return true;
    }
    // Tier A: native Edit / RichEdit fast path (ES_PASSWORD + 50ms EM_GETPASSWORDCHAR Fail-Closed)
    const bool clsEdit = isNativeEditClass(cls);
    const bool realEdit = isNativeEditClass(realCls);
    if (clsEdit || realEdit) {
        if ((GetWindowLongPtrW(target, GWL_STYLE) & ES_PASSWORD) != 0) {
            notifyPasswordObserved(target, fgHwnd, GetTickCount());
            return true;
        }
        DWORD_PTR mask{};
        SetLastError(ERROR_SUCCESS);
        if (!SendMessageTimeoutW(target, EM_GETPASSWORDCHAR, 0, 0,
                                 SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &mask)) {
            const DWORD err = GetLastError();
            if (periodicRecheck && clsEdit && realEdit && err == ERROR_TIMEOUT &&
                probeCreated.load(std::memory_order_acquire) &&
                probe().state()->lastVerifiedSafeEdit.load(std::memory_order_acquire) == target &&
                GetForegroundWindow() == fgHwnd &&
                (GetWindowLongPtrW(target, GWL_STYLE) & ES_PASSWORD) == 0) {
                return false;
            }
            return true;
        }
        if (mask != 0) {
            notifyPasswordObserved(target, fgHwnd, GetTickCount());
            return true;
        }
        if (clsEdit && realEdit) {
            GUITHREADINFO after{sizeof(after)};
            if (GetForegroundWindow() != fgHwnd || !GetGUIThreadInfo(tid, &after) ||
                after.hwndFocus != info.hwndFocus) {
                return true;
            }
            probe().state()->lastVerifiedSafeEdit.store(target, std::memory_order_release);
            probe().markNonPassword(target, fgHwnd);
            return false;
        }
    }
    if (probeCreated.load(std::memory_order_acquire)) {
        probe().state()->lastVerifiedSafeEdit.store(nullptr, std::memory_order_release);
    }
    // Tier B (childless Static/Button leaf: bounded ElementFromHandle fallback) vs Tier C (strict UIA)
    const bool allowLeafFallback = isNativeNonEditableLeafClass(cls) &&
                                   isNativeNonEditableLeafClass(realCls) &&
                                   GetWindow(target, GW_CHILD) == nullptr;
    const ProbeVerdict verdict = probe().probeWindow(target, pid, allowLeafFallback);
    if (verdict != ProbeVerdict::SafeNonPassword) {
        if (verdict == ProbeVerdict::Password) notifyPasswordObserved(target, fgHwnd, GetTickCount());
        return true;
    }
    GUITHREADINFO after{sizeof(after)};
    if (GetForegroundWindow() != fgHwnd || !GetGUIThreadInfo(tid, &after) ||
        after.hwndFocus != info.hwndFocus) {
        return true;
    }
    const uint64_t epochAfter = currentFocusEpoch();
    if (outFocusEpoch) *outFocusEpoch = epochAfter;
    if (!allowLeafFallback && epochAfter != epochBefore) return true;
    probe().markNonPassword(target, fgHwnd);
    return false;
} catch (...) { return true; }

bool KeycastEngine::shouldDisplayKey(const KeyEventInfo& info, const KeycastSettings& settings) noexcept {
    if (!settings.enabled) return false;
    if (settings.privacyPauseOnPassword && info.isPasswordFieldFocused) return false;
    if (!info.vk || info.vk >= 0xFF || info.vk == VK_NONAME ||
        info.vk == VK_PROCESSKEY || info.vk == VK_PACKET) return false;
    if (modifierFamily(info.vk)) {
        return settings.filterMode == KeycastFilterMode::WithSingleModifiers &&
               info.singleModifierRelease && !isAltGr(info);
    }
    if (settings.filterMode == KeycastFilterMode::AllKeys) return true;
    if (isAltGr(info)) return false;
    if (info.ctrl || info.alt || info.win) return true;
    if (settings.filterMode == KeycastFilterMode::ShortcutsOnly)
        return info.vk == VK_ESCAPE && !info.shift;
    return isFunctionalVk(info.vk);
}

std::vector<std::string> KeycastEngine::formatKeyTokens(const KeyEventInfo& info) {
    if (!info.explicitLabel.empty()) return splitComboTokens(info.explicitLabel);
    std::vector<std::string> t;
    if (info.singleModifierRelease) {
        switch (modifierFamily(info.vk)) {
        case MOD_CONTROL: return {"Ctrl"};
        case MOD_ALT: return {"Alt"};
        case MOD_SHIFT: return {"Shift"};
        case MOD_WIN: return {"Win"};
        }
    }
    if (info.altGr) t.emplace_back("AltGr");
    else {
        if (info.ctrl) t.emplace_back("Ctrl");
        if (info.alt) t.emplace_back("Alt");
    }
    if (info.shift) t.emplace_back("Shift");
    if (info.win)   t.emplace_back("Win");
    if (info.vk != 0 && !modifierFamily(info.vk)) {
        t.push_back(vkName(info.vk));
    }
    return t;
}

void KeycastEngine::setSettings(const KeycastSettings& raw) {
    settings_ = sanitizeSettings(raw);
    if (!settings_.enabled && !previewing_) clear();
}

void KeycastEngine::clear() noexcept {
    previewing_ = lastPrintable_ = false;
    rows_.clear();
    lastRawKey_.clear();
    lastPushMs_ = 0;
}

void KeycastEngine::pushTokensInternal(const std::vector<std::string>& tokens,
                                       std::string raw,
                                       uint64_t nowMs, bool printable) {
    if (tokens.empty()) return;
    if (previewing_) clear();
    const bool mergeWindow = settings_.mergeRecentKeys &&
                             !rows_.empty() && !rows_.back().isExiting && nowMs >= lastPushMs_ &&
                             (nowMs - lastPushMs_) <= static_cast<uint64_t>(settings_.mergeTimeoutMs);
    const bool append = mergeWindow && printable && lastPrintable_ && rows_.back().items.size() < 10;
    lastPrintable_ = printable;
    if (mergeWindow && raw == lastRawKey_) {
        auto& item = rows_.back().items.back();
        item.repeatCount = (std::min)(999, item.repeatCount + 1);
        item.pushTimeMs = nowMs;
        item.badgeScaleVel = 4.5f;
        item.badgeOpacity = 1.0f;
        rows_.back().lastActiveMs = nowMs;
        lastPushMs_ = nowMs;
        return;
    }
    KeycastItem item{};
    item.rawKey = raw;
    item.tokens = tokens;
    item.pushTimeMs = nowMs;
    if (append) {
        item.isFirstInRow = false;
        item.opacity = settings_.subsequentKeyAnim == "none" ? 1.f : 0.f;
        rows_.back().items.push_back(std::move(item));
        rows_.back().lastActiveMs = lastPushMs_ = nowMs;
        lastRawKey_ = std::move(raw);
        return;
    }
    item.offsetX = (settings_.firstKeyAnim == "slide") ? -24.0f : 0.0f;
    item.offsetY = (settings_.firstKeyAnim == "pop") ? 10.0f : 0.0f;
    item.scale = (settings_.firstKeyAnim == "pop") ? 0.85f : 1.0f;
    item.opacity = (settings_.firstKeyAnim == "none") ? 1.0f : 0.0f;

    KeycastRow row{};
    row.items.push_back(std::move(item));
    row.lastActiveMs = nowMs;
    if (settings_.rowCascadeAnim) {
        // Slot positions already account for all previous rows. Animate only
        // the residual motion within the gap, independent of the font size.
        for (auto& existing : rows_) {
            if (!existing.isExiting) existing.offsetY = 4.f;
        }
    }
    rows_.push_back(std::move(row));
    while (rows_.size() > 3) rows_.erase(rows_.begin());
    lastRawKey_ = std::move(raw);
    lastPushMs_ = nowMs;
}

bool KeycastEngine::pushKeyEvent(const KeyEventInfo& info, uint64_t nowMs) {
    if (privacyPaused_ || (settings_.privacyPauseOnPassword && info.isPasswordFieldFocused)) {
        privacySuppressed_ = true;
        return false;
    }
    privacySuppressed_ = false;
    if (!shouldDisplayKey(info, settings_)) return false;
    const auto tokens = formatKeyTokens(info);
    if (tokens.empty()) return false;
    std::string raw;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (i) raw.push_back('+');
        raw += tokens[i];
    }
    pushTokensInternal(tokens, std::move(raw), nowMs, tokens.size() == 1 && tokens[0].size() == 1);
    return true;
}

bool KeycastEngine::pushCombo(std::string_view combo, uint64_t nowMs, bool isPasswordFocused) {
    if (!settings_.enabled) return false;
    if (privacyPaused_ || (settings_.privacyPauseOnPassword && isPasswordFocused)) {
        privacySuppressed_ = true;
        return false;
    }
    privacySuppressed_ = false;
    const auto tokens = splitComboTokens(combo);
    if (tokens.empty()) return false;
    pushTokensInternal(tokens, std::string(combo), nowMs);
    return true;
}

bool KeycastEngine::preview(std::string_view combo, uint64_t nowMs) {
    if (privacyPaused_) return false;
    const auto tokens = splitComboTokens(combo);
    if (tokens.empty()) return false;
    clear();
    pushTokensInternal(tokens, std::string(combo), nowMs);
    rows_.back().items.back().opacity = 1.f;
    previewing_ = true;
    return true;
}

void KeycastEngine::fadePreview() noexcept {
    if (previewing_ && !rows_.empty()) rows_.back().isExiting = true;
}

bool KeycastEngine::step(float dtSec, uint64_t nowMs) {
    const float dt = std::clamp(dtSec, 0.001f, 0.05f);
    const float k = 1.0f - std::exp(-16.0f * dt);
    const uint64_t life = static_cast<uint64_t>(settings_.displayDurationMs);
    for (auto& row : rows_) {
        row.offsetY += (row.targetOffsetY - row.offsetY) * k;
        for (auto& item : row.items) {
            item.offsetX += (0.0f - item.offsetX) * k;
            item.offsetY += (0.0f - item.offsetY) * k;
            item.scale += (1.0f - item.scale) * k;
            item.opacity = (std::min)(1.0f, item.opacity + dt * 9.0f);
            if (item.repeatCount > 1) {
                const float force = (1.0f - item.badgeScale) * 140.0f - item.badgeScaleVel * 14.0f;
                item.badgeScaleVel += force * dt;
                item.badgeScale = std::clamp(item.badgeScale + item.badgeScaleVel * dt, 0.0f, 1.45f);
                item.badgeWidthProgress = (std::min)(1.0f, item.badgeWidthProgress + dt * 10.0f);
            }
        }
        if (row.isExiting || (nowMs >= row.lastActiveMs && (nowMs - row.lastActiveMs) >= life)) {
            row.isExiting = true;
            row.opacity -= dt * 3.8f;
            if (settings_.exitDriftAnim) row.targetOffsetY = -6.f;
        }
    }
    rows_.erase(std::remove_if(rows_.begin(), rows_.end(),
                               [](const KeycastRow& r) { return r.isExiting && r.opacity <= 0.01f; }),
                rows_.end());
    return !rows_.empty();
}

} // namespace coop::present_assist::detail
