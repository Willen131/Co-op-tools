// Purpose: RAII message routing for transient top level windows
// Entry: Window::create
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#pragma once
#include "internal.h"
#include <coop/WindowIcon.h>
namespace coop::dev_inspector {
class Window {
    static LRESULT CALLBACK route(HWND h, UINT msg, WPARAM w, LPARAM l) noexcept {
        if ((msg == WM_CREATE || msg == WM_DPICHANGED) &&
            (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_APPWINDOW))
            coop::ApplyWindowIcons(h);
        auto *self = reinterpret_cast<Window *>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Window *>(reinterpret_cast<CREATESTRUCTW *>(l)->lpCreateParams);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd = h;
        }
        if (self) {
            if (msg == WM_NCDESTROY) {
                SetWindowLongPtrW(h, GWLP_USERDATA, 0);
                self->hwnd = nullptr;
            } else
                try {
                    return self->message(msg, w, l);
                } catch (...) {
                    PostMessageW(h, WM_CLOSE, 0, 0);
                    return 0;
                }
        }
        return DefWindowProcW(h, msg, w, l);
    }

  public:
    HWND hwnd{};
    Window() = default;
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;
    virtual ~Window() { close(); }
    void close() noexcept {
        if (hwnd)
            DestroyWindow(hwnd);
    }
    virtual LRESULT message(UINT msg, WPARAM w, LPARAM l) { return DefWindowProcW(hwnd, msg, w, l); }
    bool create(DWORD ex = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, DWORD style = WS_POPUP,
                PCWSTR title = L"Co-op Tools", HWND parent = nullptr) {
        close();
        WNDCLASSW wc{};
        wc.lpfnWndProc = route;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(101));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"CoopTools.DevInspector.v1";
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;
        return CreateWindowExW(ex, wc.lpszClassName, title, style, 0, 0, 1, 1, parent, nullptr, wc.hInstance,
                               this) != nullptr;
    }
};
inline bool excluded(HWND h) noexcept {
    DWORD value{};
    if (GetWindowDisplayAffinity(h, &value) && value == WDA_EXCLUDEFROMCAPTURE)
        return true;
    return SetWindowDisplayAffinity(h, WDA_EXCLUDEFROMCAPTURE) && GetWindowDisplayAffinity(h, &value) &&
           value == WDA_EXCLUDEFROMCAPTURE;
}
} // namespace coop::dev_inspector
