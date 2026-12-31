// Purpose: Route the editor to GPUI and preserve nonvisual macro test commands.
// Entry: ShowPhrases, Editor::open
// Layer: L4 clipboard_input
// Thread: Host STA
// Ownership: No visible native controls. The message sink owns hidden string slots.
// License: GPL-3.0
#include "editor.h"
#include <coop/WindowIcon.h>

namespace coop::clipboard_input {
namespace {
thread_local bool (*launchPhrases)() noexcept = nullptr;
enum Control { Trigger=102, Label, Body, Sample, Preview, Save, NewRule, Macro=200 };
}
void SetPhraseLauncher(bool (*launcher)() noexcept) noexcept { launchPhrases = launcher; }
Status ShowPhrases() noexcept {
    if (!launchPhrases) return Status::NotRegistered;
    return launchPhrases() ? Status::Ok : Status::Failed;
}

Editor::~Editor() { close(); }
void Editor::close() noexcept { if (window) DestroyWindow(window); }
HWND Editor::open(bool, bool visible) {
    if (visible) {
        check(ShowPhrases() == Status::Ok);
        return nullptr; // The shell owns the GPUI HWND in a different process.
    }
    if (window) return window;
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(101));
    wc.lpszClassName = L"CoopTools.PhraseCommands";
    wc.lpfnWndProc = proc;
    check(RegisterClassW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
    window = CreateWindowExW(0, wc.lpszClassName, nullptr, 0, 0,0,0,0, HWND_MESSAGE, nullptr, wc.hInstance, this);
    check(window != nullptr);
    for (int id = Trigger; id <= Preview; ++id) {
        if (!CreateWindowExW(0, wc.lpszClassName, L"", WS_CHILD, 0,0,0,0, window,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), wc.hInstance, nullptr)) {
            close();
            check(false);
        }
    }
    return window;
}

std::wstring Editor::read(int id) const {
    auto control = GetDlgItem(window, id);
    const int len = GetWindowTextLengthW(control);
    check(len >= 0 && len <= 65536);
    std::wstring text(static_cast<size_t>(len)+1,0);
    text.resize(GetWindowTextW(control,text.data(),len+1));
    return text;
}

void Editor::command(int id) {
    if (id == NewRule) {
        for (int i = Trigger; i <= Preview; ++i) SetDlgItemTextW(window,i,L"");
    } else if (id >= Macro && id < Macro+15) {
        auto body = read(Body) + store.macroList().at(static_cast<size_t>(id-Macro));
        SetDlgItemTextW(window, Body, body.c_str());
        SetDlgItemTextW(window, Preview, expand(body,read(Sample),true).text.c_str());
    } else if (id == Save) {
        TextExpanderRule rule{};
        rule.id = detail::utf16ToUtf8(expand(L"{{uuid}}",{},true).text);
        rule.trigger = detail::utf16ToUtf8(read(Trigger));
        rule.label = detail::utf16ToUtf8(read(Label));
        rule.replacement = detail::utf16ToUtf8(read(Body));
        const auto payload = store.savePayload(rule);
        check(bus.Dispatch(Summon{ToolId::TextExpander,payload}) == Status::Ok);
    }
}

LRESULT CALLBACK Editor::proc(HWND hwnd,UINT msg,WPARAM w,LPARAM l) noexcept {
    if (msg == WM_NCCREATE) SetWindowLongPtrW(hwnd,GWLP_USERDATA,
        reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
    auto* self = reinterpret_cast<Editor*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if (self && (msg == WM_CREATE || msg == WM_DPICHANGED)) coop::ApplyWindowIcons(hwnd);
    if (self && msg == WM_COMMAND) {
        try { self->command(LOWORD(w)); } catch (...) { return FALSE; }
        return TRUE;
    }
    if (self && msg == WM_NCDESTROY) {
        self->window = nullptr;
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
    }
    return DefWindowProcW(hwnd,msg,w,l);
}
}
