// Purpose: Exercise the real Pin window created by an OCR overlay job.
// Entry: registerPin and verifyPin in coop_ocr_tests.
// Scope: public module registration and command bus only.
// Thread: the OCR test's UI thread.
// Ownership: the command bus owns the Pin module.
// License: GPL-3.0
#include "../../modules/capture_pin/register.h"
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <windows.h>

namespace ocr_test {
void registerPin(coop::CommandBus &bus) {
    if (coop::capture_pin::Register(bus) != coop::Status::Ok)
        throw std::runtime_error("register real Pin");
}

void verifyPin(coop::CommandBus &bus) {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
    HWND pin{};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND w, LPARAM arg) -> BOOL {
        wchar_t name[80]{};
        GetClassNameW(w, name, 80);
        if (std::wstring_view(name) != L"CoopTools.Pin") return TRUE;
        *reinterpret_cast<HWND *>(arg) = w;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&pin));
    RECT r{};
    if (!pin || !GetWindowRect(pin, &r) || !(GetWindowLongPtrW(pin, GWL_EXSTYLE) & WS_EX_TOPMOST) ||
        r.left != 37 || r.top != 53 || r.right != 677 || r.bottom != 293)
        throw std::runtime_error("1:1 UI-thread Pin");
    if (bus.Dispatch(coop::Dismiss{coop::ToolId::Pin}) != coop::Status::Ok)
        throw std::runtime_error("close pin");
    std::cout << "real Pin 640x240 @ (37,53) topmost passed\n";
}
} // namespace ocr_test
