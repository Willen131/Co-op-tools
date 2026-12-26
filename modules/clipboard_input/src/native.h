// Purpose: clipboard privacy and foreground control ownership
// Entry: capture, deliver, Expander
// Layer: L4
// Thread: UI STA, out-of-context WinEvents
// Ownership: borrowed HWNDs validated before delivery
// License: GPL-3.0
#pragma once
#include "core.h"
#include "transient.h"
#include <coop/foundation.h>
#include <coop/platform_win.h>
#include <uiautomationclient.h>

namespace coop::clipboard_input {
// A swallowed V-down may never appear in GetAsyncKeyState. Track physical
// releases in the hook and keep left and right Ctrl independent.
struct PasteChord {
    bool left{}, right{}, v{};
    bool update(DWORD key, bool down) noexcept {
        if (key == 'V') v = down;
        else if (key == VK_LCONTROL) left = down;
        else if (key == VK_RCONTROL) right = down;
        else if (key == VK_CONTROL) left = right = down;
        else return false;
        return !v && !left && !right;
    }
};

// Only the UI thread arms and consumes retries. The pool callback posts its ticket.
struct RetryBudget {
    std::atomic<WPARAM> ticket{};
    unsigned attempts{};
    bool pending{};
    void reset() noexcept {
        ++ticket;
        attempts = 0;
        pending = false;
    }
    unsigned nextDelay() noexcept {
        if (attempts >= 6 || pending) return 0;
        ++ticket;
        pending = true;
        return 16u * ++attempts;
    }
    bool consume(WPARAM value) noexcept {
        if (!pending || value != ticket.load()) return false;
        pending = false;
        return true;
    }
};
// The exclusion marker is a presence-only veto, even if it represents delayed data.
template<class Present>
bool monitorExcluded(Present present) {
    return present(L"ExcludeClipboardContentFromMonitorProcessing") ||
        present(L"Clipboard Viewer Ignore") || present(L"Clipboard History Exclude") ||
        present(L"application/x-kde-passwordManagerHint") || present(L"CoopTools.TextExpander.Nonce");
}
template<class Present, class OwnerBlocked, class HistoryFlag>
bool monitorAllowed(Present present, OwnerBlocked ownerBlocked, HistoryFlag historyFlag) {
    if (monitorExcluded(present) || ownerBlocked()) return false;
    return !present(L"CanIncludeInClipboardHistory") || historyFlag() == 1;
}
bool blocked(std::wstring_view image);
bool sensitive(HWND);
bool nativeEdit(HWND);
bool unmaskedEdit(HWND);
bool ordinaryEdit(HWND);
bool replaceSelection(HWND, const std::wstring&);
struct EditSnapshot {
    std::wstring suffix;
    LONG position{};
    LONG breakWidth{};
};
std::optional<EditSnapshot> editSuffix(HWND);
using Target = platform_win::FocusSnapshot;
bool hideDrawer();
bool focused(const Target&) noexcept;
struct Capture {
    bool busy{};
    std::optional<Clip> clip;
};
enum class CaptureIntent { Action, Monitor };
Capture capture(HWND owner, bool textOnly = false, CaptureIntent intent = CaptureIntent::Action);
HRESULT dragData(const Clip&, IDataObject**);
Status deliver(HWND owner, const Target& target, const Clip&, std::string_view op);

class Expander {
    static thread_local Expander* active;
    HHOOK keyboard{}, mouse{};
    HWINEVENTHOOK foreground{}, focusChange{};
    HWND sink{};
    HWND verifiedTop{}, verifiedFocus{};
    DWORD verifiedPid{};
    Store* store{};
    TemporaryPaste temporary;
    struct Stroke {
        HWND top{}, focus{};
        DWORD vk{}, scan{};
        HKL layout{};
        bool shift{}, caps{};
    };
    std::array<Stroke, 64> pending{};
    size_t head{}, count{};
    unsigned generation{};
    TextExpanderMatcher matcher;
    static LRESULT CALLBACK onKey(int, WPARAM, LPARAM) noexcept;
    static LRESULT CALLBACK onMouse(int, WPARAM, LPARAM) noexcept;
    static void CALLBACK onFocus(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) noexcept;
    void reset() noexcept;
    void invalidateFocus() noexcept;
    bool safe(const Target&) const;
public:
    static constexpr UINT change = WM_APP + 21;
    static constexpr UINT verify = WM_APP + 24;
    ~Expander() { stop(); }
    void configure(HWND, Store&);
    void stop() noexcept;
    void shutdown() noexcept { stop(); temporary.shutdown(); }
    void changed();
    void verifyFocus();
    void restore(WPARAM token) noexcept { temporary.restore(token); }
    bool apply(const MatchResult&, const Target&);
};
}
