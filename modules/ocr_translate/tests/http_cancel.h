// Purpose: Verify cancellation of a synchronous HTTPS request without sending data.
// Entry: coop::ocr_http_probe::cancellation
// Layer: L4 ocr_translate tests
// Thread: A helper requests cancellation while the sender owns all WinHTTP handles.
// Ownership: The sender closes each handle once after the blocked send returns.
// Failure: Throw on unsafe close order or a lost cancellation result.
#pragma once
#include "../src/translate.h"
#include "../src/layout_rules.h"
#include <winsock2.h>
#include <windows.h>
#include <winhttp.h>
#include <array>
#include <atomic>
#include <thread>

namespace coop::ocr_http_probe {
namespace fs = std::filesystem;
using ocr_translate::check;
using ocr_translate::Lines;
using ocr_translate::Plan;
using ocr_translate::protectedText;
using ocr_translate::Translation;
using ocr_translate::Transport;
bool isPureOfflineLocked(const fs::path &) noexcept;

struct Probe {
    std::stop_source cancel;
    DWORD sender{};
    std::atomic<bool> inSend{}, unsafeClose{};
    std::array<DWORD, 3> closed{};
    std::atomic<unsigned> count{};
};
inline Probe &sendProbe() {
    static Probe state;
    return state;
}

inline BOOL WINAPI blockedSend(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR) {
    auto &probe = sendProbe();
    probe.sender = GetCurrentThreadId();
    probe.inSend = true;
    // Any stop callback runs on a different thread while send still owns the request.
    std::thread other([&probe] { probe.cancel.request_stop(); });
    other.join();
    probe.inSend = false;
    SetLastError(ERROR_WINHTTP_OPERATION_CANCELLED);
    return FALSE;
}

inline BOOL WINAPI observeClose(HINTERNET handle) noexcept {
    auto &probe = sendProbe();
    const unsigned slot = probe.count.fetch_add(1);
    DWORD type{}, bytes = sizeof(type);
    if (probe.inSend || probe.sender != GetCurrentThreadId() || slot >= probe.closed.size() ||
        !WinHttpQueryOption(handle, WINHTTP_OPTION_HANDLE_TYPE, &type, &bytes)) {
        probe.unsafeClose = true;
    } else {
        probe.closed[slot] = type;
    }
    const auto ok = WinHttpCloseHandle(handle);
    if (!ok) probe.unsafeClose = true;
    return ok;
}
} // namespace coop::ocr_http_probe

// Keep the instrumented copy separate from the library used by other tests.
// Session, connection, request creation and the actual closes still use WinHTTP.
#define ocr_translate ocr_http_probe
#define WinHttpSendRequest blockedSend
#define WinHttpCloseHandle observeClose
#include "../src/translate.cpp"
#undef WinHttpCloseHandle
#undef WinHttpSendRequest
#undef ocr_translate

namespace coop::ocr_http_probe {
inline void cancellation() {
    auto &probe = sendProbe();
    Plan plan;
    plan.engines = {"google"};
    plan.online = true;
    plan.stop = probe.cancel.get_token();
    plan.dataRoot = fs::absolute("data");
    const auto result = coop::ocr_http_probe::compare({"Cancel this request"}, plan, {});
    constexpr std::array<DWORD, 3> expected{
        WINHTTP_HANDLE_TYPE_REQUEST, WINHTTP_HANDLE_TYPE_CONNECT, WINHTTP_HANDLE_TYPE_SESSION};
    if (!probe.sender || probe.unsafeClose || probe.count != expected.size() || probe.closed != expected)
        throw std::runtime_error("WinHTTP handles must close once on sender after synchronous send returns");
    if (result.size() != 1 || result[0].error != "cancelled" || !result[0].lines.empty())
        throw std::runtime_error("cancellation must take precedence over WinHTTP failure");
}
} // namespace coop::ocr_http_probe
