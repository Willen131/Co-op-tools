// Purpose: CoreAudio switching, microphone capsule and foreground-only plain paste
// Entry: audio, copyText
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#include "window.h"
#include "feedback.h"
#include "actions.h"
#include <coop/foundation.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
namespace coop::dev_inspector {
namespace {
struct Clipboard {
    std::unique_lock<std::recursive_mutex> guard{foundation::process_clipboard_mutex(), std::defer_lock};
    bool open{};
    explicit Clipboard(HWND owner) {
        if (guard.try_lock()) {
            open = OpenClipboard(owner) != FALSE;
            if (!open) guard.unlock();
        }
        // A clipboard listener may still be reading the just-published text.
        // Retry only acquisition, never a partially completed write.
        const DWORD sequence = GetClipboardSequenceNumber();
        const auto deadline = GetTickCount64() + 30;
        for (int attempt = 0; !open && sequence && attempt < 15 && GetTickCount64() < deadline; ++attempt) {
            Sleep(2);
            if (GetClipboardSequenceNumber() != sequence) break;
            if (!guard.try_lock()) continue;
            open = OpenClipboard(owner) != FALSE;
            if (!open) {
                guard.unlock();
                continue;
            }
            if (GetClipboardSequenceNumber() != sequence) {
                CloseClipboard();
                guard.unlock();
                open = false;
                break;
            }
        }
    }
    ~Clipboard() {
        if (open)
            CloseClipboard();
    }
};
struct Locked {
    HGLOBAL handle;
    void *data;
    explicit Locked(HGLOBAL h) : handle(h), data(h ? GlobalLock(h) : nullptr) {}
    ~Locked() {
        if (data)
            GlobalUnlock(handle);
    }
};
std::optional<std::string> readClipboard(HWND owner, DWORD &sequence, bool &empty) {
    Clipboard cb(owner);
    if (!cb.open)
        return {};
    empty = !IsClipboardFormatAvailable(CF_UNICODETEXT);
    HGLOBAL h = GetClipboardData(CF_UNICODETEXT);
    if (!h)
        return {};
    size_t cap = GlobalSize(h) / sizeof(wchar_t);
    if (!cap || cap > 1048608)
        return {};
    Locked locked(h);
    if (!locked.data)
        return {};
    auto p = static_cast<PCWSTR>(locked.data);
    const auto length = wcsnlen_s(p, cap);
    empty = !length;
    if (length >= cap || !length)
        return {};
    const auto n = static_cast<int>(length);
    const auto bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, p, n, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0 || bytes > 1048576)
        return {};
    std::string s(bytes, 0);
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, p, n, s.data(), bytes, nullptr, nullptr))
        return {};
    sequence = GetClipboardSequenceNumber();
    return s;
}
// IPolicyConfig is optional on Windows. Preserve the ten preceding vtable slots.
struct __declspec(uuid("F8679F50-850A-41CF-9C72-430F290290C8")) Policy : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX *, WAVEFORMATEX *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
};
struct __declspec(uuid("CA286FC3-91FD-42C3-8E9B-CAAFA66242E3")) Policy10 : Policy {};
// Vista omits ResetDeviceFormat. Its SetDefaultEndpoint occupies slot 12, not 13.
struct __declspec(uuid("568B9108-44BF-40B4-9006-86AFE5B5A620")) IPolicyConfigVista : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX *, WAVEFORMATEX *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
};
struct Apartment {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() {
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
};
std::wstring endpointId(IMMDevice *device) {
    PWSTR raw = nullptr;
    if (!device || FAILED(device->GetId(&raw)) || !raw)
        return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> mem(raw, CoTaskMemFree);
    return raw;
}
std::wstring nameOf(IMMDevice *device, EDataFlow flow) {
    ComPtr<IPropertyStore> store;
    std::wstring label = flow == eCapture ? local("audio.input", L"音频输入", L"Audio input")
                                          : local("audio.output", L"音频输出", L"Audio output");
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store))) {
        PROPVARIANT v{};
        if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
            label = v.pwszVal;
        PropVariantClear(&v);
    }
    for (auto &ch : label)
        if (ch < L' ' || ch == 0x2028 || ch == 0x2029)
            ch = L' ';
    return label;
}
Status cycle(IMMDeviceEnumerator *devices, IMMDeviceCollection *list, UINT n, std::wstring &label, EDataFlow flow) {
    if (n < 2)
        return Status::Unsupported;
    constexpr ERole roles[]{eConsole, eMultimedia, eCommunications};
    std::wstring previous[3];
    for (auto role : roles) {
        ComPtr<IMMDevice> old;
        if (FAILED(devices->GetDefaultAudioEndpoint(flow, role, &old)) ||
            (previous[role] = endpointId(old.Get())).empty())
            return fail;
    }
    constexpr CLSID cls{0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
    constexpr CLSID vista{0x294935ce, 0xf637, 0x4e7c, {0xa4, 0x1b, 0xab, 0x25, 0x54, 0x60, 0xb8, 0x62}};
    ComPtr<Policy> policy;
    ComPtr<Policy10> modern;
    ComPtr<IPolicyConfigVista> legacy;
    if (FAILED(CoCreateInstance(cls, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&policy))) &&
        FAILED(CoCreateInstance(cls, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&modern))) &&
        FAILED(CoCreateInstance(vista, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&legacy))))
        return Status::Unsupported;
    auto set = [&](PCWSTR id, ERole role) {
        if (policy)
            return policy->SetDefaultEndpoint(id, role);
        return modern ? modern->SetDefaultEndpoint(id, role) : legacy->SetDefaultEndpoint(id, role);
    };
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> cur, next;
        if (FAILED(list->Item(i, &cur)) || endpointId(cur.Get()) != previous[0])
            continue;
        if (FAILED(list->Item((i + 1) % n, &next)))
            return fail;
        auto id = endpointId(next.Get());
        if (id.empty())
            return fail;
        label = nameOf(next.Get(), flow);
        return applyEndpoints(
            3, [&](UINT k) { return set(id.c_str(), roles[k]); },
            [&](UINT k) { set(previous[k].c_str(), roles[k]); });
    }
    return fail;
}
Status toggleMic(IMMDeviceCollection *list, UINT count, bool &muted, bool query) {
    struct Input {
        ComPtr<IAudioEndpointVolume> volume;
        BOOL old{};
    };
    std::vector<Input> inputs(count);
    BOOL mute = FALSE;
    for (UINT i = 0; i < count; ++i) {
        auto &v = inputs[i];
        ComPtr<IMMDevice> d;
        if (FAILED(list->Item(i, &d)) ||
            FAILED(d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void **>(v.volume.GetAddressOf()))) ||
            FAILED(v.volume->GetMute(&v.old)))
            return fail;
        if (!v.old)
            mute = TRUE;
    }
    if (query)
        return micStatus(count, mute != FALSE);
    muted = mute != FALSE;
    return applyEndpoints(
        count, [&](UINT i) { return inputs[i].volume->SetMute(mute, nullptr); },
        [&](UINT i) { inputs[i].volume->SetMute(inputs[i].old, nullptr); });
}
Status control(bool mic, std::wstring &label, bool &muted, bool query = false, EDataFlow flow = eRender) {
    Apartment apartment;
    if (FAILED(apartment.hr) && apartment.hr != RPC_E_CHANGED_MODE)
        return fail;
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDeviceCollection> list;
    UINT count{};
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) ||
        FAILED(devices->EnumAudioEndpoints(mic ? eCapture : flow, DEVICE_STATE_ACTIVE, &list)) ||
        FAILED(list->GetCount(&count)) || !available(mic, count))
        return query ? fail : Status::Unsupported;
    return mic ? toggleMic(list.Get(), count, muted, query) : cycle(devices.Get(), list.Get(), count, label, flow);
}
class Audio final : public Module, public Window {
    HWND target{}, focus{};
    DWORD sequence{}, pid{}, tid{};
    ULONGLONG timeout{};
    std::wstring pending;
    // Listen only during a held paste chord and never while showing feedback. Never consume input.
    static constexpr UINT released = WM_APP + 483;
    static inline thread_local Audio *listener{};
    HHOOK hook{};
    PTP_TIMER settle{};
    std::atomic<WPARAM> pasteTicket{};
    static void CALLBACK notify(PTP_CALLBACK_INSTANCE, void *context, PTP_TIMER) noexcept {
        const auto &self = *static_cast<Audio *>(context);
        PostMessageW(self.hwnd, released, self.pasteTicket.load(std::memory_order_acquire), 0);
    }
    static bool held() noexcept {
        for (int key : {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN, int('V')})
            if (GetAsyncKeyState(key) & 0x8000)
                return true;
        return false;
    }
    void armSettle() noexcept {
        if (!settle)
            return;
        LARGE_INTEGER delay{};
        delay.QuadPart = -100000;
        FILETIME due{delay.LowPart, static_cast<DWORD>(delay.HighPart)};
        SetThreadpoolTimer(settle, &due, 0, 0);
    }
    static LRESULT CALLBACK keyEvent(int code, WPARAM msg, LPARAM data) noexcept {
        const bool valid = code == HC_ACTION && data;
        const DWORD key = valid ? reinterpret_cast<const KBDLLHOOKSTRUCT *>(data)->vkCode : 0;
        const LRESULT next = CallNextHookEx(nullptr, code, msg, data);
        if (valid && listener) {
            if (pasteCancelKey(static_cast<UINT>(msg), key))
                PostMessageW(listener->hwnd, WM_CLOSE, 0, 0);
            if ((msg == WM_KEYUP || msg == WM_SYSKEYUP) && pasteKey(key)) {
                // Low-level hooks run before the asynchronous key state is updated.
                // Coalesce chord releases into one deferred check, with no repeat period.
                listener->armSettle();
            }
        }
        return next;
    }
    void OnUnhook() noexcept override {
        if (listener == this)
            listener = nullptr;
        if (hook) {
            UnhookWindowsHookEx(hook);
            hook = nullptr;
        }
    }
    void stopListening() noexcept {
        OnUnhook();
        if (settle) {
            SetThreadpoolTimer(settle, nullptr, 0, 0);
            WaitForThreadpoolTimerCallbacks(settle, TRUE);
            CloseThreadpoolTimer(settle);
            settle = nullptr;
        }
    }
  public:
    ~Audio() override { OnDismiss(); }
  private:
    void OnDismiss() noexcept override {
        pasteTicket.fetch_add(1, std::memory_order_acq_rel);
        if (hwnd)
            KillTimer(hwnd, 1);
        stopListening();
        close();
        if (!pending.empty())
            SecureZeroMemory(pending.data(), pending.size() * sizeof(wchar_t));
        pending.clear();
        target = nullptr;
        focus = nullptr;
        sequence = pid = tid = 0;
        timeout = 0;
    }
    void finish(Status state, bool cancel = false) noexcept {
        OnDismiss();
        if (cancel)
            cancelled();
        else if (state == ok)
            toast("toast.clean_paste.done");
        else
            failure();
    }
    bool focused() const {
        DWORD owner{};
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        return target && GetForegroundWindow() == target && GetWindowThreadProcessId(target, &owner) == tid &&
               owner == pid && GetGUIThreadInfo(tid, &info) && info.hwndFocus == focus;
    }
    bool paste() {
        if (held() || !focused() || !copyText(hwnd, pending, sequence, bus) || !focused() || held())
            return false;
        wchar_t name[256]{};
        if (!GetClassNameW(target, name, 256))
            return false;
        const auto chord = pasteChord(name);
        INPUT input[6]{};
        UINT count{};
        auto press = [&](WORD key) {
            auto &event = input[count++];
            event.type = INPUT_KEYBOARD;
            event.ki.wVk = key;
            if (key == VK_INSERT)
                event.ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
        };
        if (chord != PasteChord::ShiftInsert)
            press(VK_CONTROL);
        if (chord != PasteChord::ControlV)
            press(VK_SHIFT);
        press(chord == PasteChord::ShiftInsert ? VK_INSERT : 'V');
        for (UINT i = 0; i < count; ++i) {
            input[count + i] = input[count - 1 - i];
            input[count + i].ki.dwFlags |= KEYEVENTF_KEYUP;
        }
        if (!focused() || held())
            return false;
        const UINT sent = SendInput(2 * count, input, sizeof(INPUT));
        const UINT down = std::min(sent, 2 * count - sent);
        if (down)
            SendInput(down, input + 2 * count - down, sizeof(INPUT));
        return sent == 2 * count;
    }
    LRESULT message(UINT msg, WPARAM w, LPARAM l) override {
        if (msg == WM_DESTROY)
            stopListening();
        if (msg == WM_CLOSE || (msg == WM_KEYDOWN && w == VK_ESCAPE)) {
            finish(fail, true);
            return 0;
        }
        if (target && ((msg == released && w == pasteTicket.load(std::memory_order_acquire)) ||
                       (msg == WM_TIMER && w == 1))) {
            const auto action = onPasteRelease(focused(), msg == WM_TIMER || GetTickCount64() >= timeout, held());
            if (action == PasteAction::Cancel) {
                finish(fail, true);
                return 0;
            }
            if (action == PasteAction::Wait) {
                if (hook) {
                    armSettle();
                    return 0;
                }
                if (listener || !(settle = CreateThreadpoolTimer(notify, this, nullptr))) {
                    finish(fail);
                    return 0;
                }
                listener = this;
                if (!(hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyEvent, GetModuleHandleW(nullptr), 0))) {
                    finish(fail);
                    return 0;
                }
                // Close the race between the first state check and hook installation.
                if (held()) {
                    armSettle();
                    return 0;
                }
            }
            stopListening();
            KillTimer(hwnd, 1);
            if (!focused() || held() || GetTickCount64() >= timeout || GetClipboardSequenceNumber() != sequence)
                finish(fail, true);
            else
                finish(paste() ? ok : fail);
            return 0;
        }
        return Window::message(msg, w, l);
    }
    Status run(View s) override {
        if (s.starts_with("theme ")) {
            // Appearance is published centrally. Retain v1 payload validation.
            if (!s.starts_with("theme clay ") && !s.starts_with("theme blue "))
                return invalid;
            const auto mode = s.substr(11);
            return mode == "light" || mode == "dark" || mode == "system" ? ok : invalid;
        }
        const bool capture = s == "capture" || s == "next capture" || s == "next_input" || s == "mic_next";
        if (s.empty() || s == "audio" || s == "next" || s == "next render" || s == "render" ||
            capture || s == "mic" || s == "status mic") {
            std::wstring text;
            bool muted{};
            if (s == "status mic")
                return control(true, text, muted, true);
            const auto result = control(s == "mic", text, muted, false, capture ? eCapture : eRender);
            if (result != ok)
                return failure(result);
            if (s == "mic")
                toast(muted ? "toast.audio.muted" : "toast.audio.unmuted");
            else if (capture)
                ui_d2d::ShowGlobalToast(local("audio.input", L"音频输入", L"Audio input") + L" · " + text);
            else
                toast("toast.audio.switched", ToastTone::Success, text);
            return ok;
        }
        if (s != "paste" && s != "paste plain" && s != "paste json" && s != "paste base64" &&
            s != "paste encode" && s != "paste timestamp")
            return invalid;
        if (target)
            finish(fail, true);
        target = GetForegroundWindow();
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (!target || !(tid = GetWindowThreadProcessId(target, &pid)) || !GetGUIThreadInfo(tid, &info) ||
            !(focus = info.hwndFocus) || !create(0, 0, L"", HWND_MESSAGE)) {
            OnDismiss();
            return failure();
        }
        bool empty{};
        const auto original = GetClipboardSequenceNumber();
        auto source = readClipboard(hwnd, sequence, empty);
        struct ZeroOpt {
            std::optional<std::string> &v;
            ~ZeroOpt() {
                if (v && !v->empty())
                    SecureZeroMemory(v->data(), v->size());
            }
        } eraseSource{source};
        if (!source || !original || sequence != original || !focused()) {
            OnDismiss();
            toast(empty ? "toast.clean_paste.empty" : "common.failed", ToastTone::Warning);
            return fail;
        }
        auto result = clean(s == "paste" ? "utm" : s.substr(6), *source);
        ZeroOpt eraseResult{result};
        if (!result || result->empty()) {
            OnDismiss();
            return failure(invalid);
        }
        pending = wide(*result);
        timeout = GetTickCount64() + 1800;
        const auto ticket = pasteTicket.fetch_add(1, std::memory_order_acq_rel) + 1;
        // The first check covers releases during conversion. The timer is a deadline only.
        if (!SetTimer(hwnd, 1, 1800, nullptr) || !PostMessageW(hwnd, released, ticket, 0)) {
            OnDismiss();
            return failure();
        }
        return ok;
    }
};
} // namespace
bool copyText(HWND owner, std::wstring_view text, std::optional<DWORD> expected, CommandBus *bus) {
    if (!owner || text.empty())
        return false;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (!h)
        return false;
    {
        Locked locked(h);
        if (!locked.data) {
            GlobalFree(h);
            return false;
        }
        auto dest = static_cast<wchar_t *>(locked.data);
        std::copy(text.begin(), text.end(), dest);
        dest[text.size()] = 0;
    }
    Clipboard cb(owner);
    if (!cb.open || (expected && GetClipboardSequenceNumber() != *expected) || !EmptyClipboard() ||
        !SetClipboardData(CF_UNICODETEXT, h)) {
        GlobalFree(h);
        return false;
    }
    // Publish before CloseClipboard can notify the monitor. Color copies have no expected revision.
    if (expected && bus && bus->Contains(ToolId::Clipboard)) {
        char payload[48] = "ignore_sequence ";
        constexpr size_t prefix = sizeof("ignore_sequence ") - 1;
        const auto [end, ec] =
            std::to_chars(payload + prefix, payload + sizeof(payload), GetClipboardSequenceNumber());
        if (ec == std::errc{})
            (void)bus->Dispatch(Summon{ToolId::Clipboard, View(payload, static_cast<size_t>(end - payload))});
    }
    return true;
}
std::unique_ptr<IToolModule> audio() { return std::make_unique<Audio>(); }
} // namespace coop::dev_inspector
