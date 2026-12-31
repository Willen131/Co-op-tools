// Purpose: Implements CommandBus Kernel.v1 client and single-instance forward.
// Entry: viewer_ipc.h functions.
// Layer: L5 ui_host
// Thread: safe on worker or UI thread (bounded pipe timeout).
// Ownership: RAII UniqueHandle from coop::platform_win::open_user_pipe.
// License: GPL-3.0

#include "viewer_ipc.h"
#include "viewer_constants.h"
#include "viewer_folder.h"

#include <coop/KernelIpc.hpp>
#include <coop/platform_win.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <vector>

namespace coop::viewer {
namespace {

std::string json_escape_utf8(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 16u);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

bool overlapped_transfer(
    HANDLE pipe, void* data, size_t size, bool isWrite,
    ULONGLONG deadline, HANDLE cancelEvent, bool& timedOut, bool& canceled) noexcept {
    if (size == 0) return true;
    coop::foundation::UniqueHandle ev(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!ev) return false;
    auto* cursor = static_cast<uint8_t*>(data);
    while (size > 0) {
        if (cancelEvent && WaitForSingleObject(cancelEvent, 0) == WAIT_OBJECT_0) { canceled = true; return false; }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) { timedOut = true; return false; }
        ResetEvent(ev.get());
        OVERLAPPED ov{};
        ov.hEvent = ev.get();
        DWORD bytes = 0;
        const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(size, 65536u));
        const BOOL ok = isWrite
            ? WriteFile(pipe, cursor, chunk, &bytes, &ov)
            : ReadFile(pipe, cursor, chunk, &bytes, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            HANDLE handles[2]{ev.get(), cancelEvent};
            const DWORD count = cancelEvent ? 2u : 1u;
            const DWORD rem = static_cast<DWORD>((std::min<ULONGLONG>)(deadline - now, 0x7FFFFFFFull));
            const DWORD wr = WaitForMultipleObjects(count, handles, FALSE, rem);
            if (wr != WAIT_OBJECT_0) {
                if (wr == WAIT_OBJECT_0 + 1u) canceled = true;
                else if (wr == WAIT_TIMEOUT) timedOut = true;
                CancelIoEx(pipe, &ov);
                DWORD ignored = 0;
                (void)GetOverlappedResult(pipe, &ov, &ignored, TRUE);
                return false;
            }
            if (!GetOverlappedResult(pipe, &ov, &bytes, FALSE)) return false;
        }
        if (bytes == 0) return false;
        cursor += bytes;
        size -= bytes;
    }
    return true;
}

IpcDispatchResult send_kernel_summon(
    coop::ToolId tool, std::string_view payload,
    HANDLE cancelEvent, uint32_t timeoutMs, std::wstring_view endpoint) noexcept {
    IpcDispatchResult res{};
    try {
        const ULONGLONG start = GetTickCount64();
        const ULONGLONG deadline = start + (std::max<uint32_t>)(50u, timeoutMs);
        const ULONGLONG connectDeadline = start + (std::min<uint32_t>)(timeoutMs, 500u);
        const std::wstring fullPipe = LR"(\\.\pipe\CoopTools.)" + std::wstring(endpoint);
        coop::foundation::UniqueHandle pipe;
        DWORD lastErr = ERROR_FILE_NOT_FOUND;
        for (;;) {
            if (cancelEvent && WaitForSingleObject(cancelEvent, 0) == WAIT_OBJECT_0) {
                res.message = L"联动请求已取消";
                return res;
            }
            auto pipeRes = coop::platform_win::open_user_pipe(endpoint, true);
            if (pipeRes) { pipe = std::move(pipeRes.value()); break; }
            lastErr = pipeRes.error();
            if (lastErr != ERROR_PIPE_BUSY) break;
            const ULONGLONG now = GetTickCount64();
            if (now >= connectDeadline) break;
            const DWORD slice = static_cast<DWORD>((std::min<ULONGLONG>)(connectDeadline - now, 80ull));
            (void)WaitNamedPipeW(fullPipe.c_str(), (std::max<DWORD>)(1u, slice));
        }
        if (!pipe) {
            res.message = (lastErr == ERROR_PIPE_BUSY)
                ? L"Co-op Tools 主宿主繁忙，请稍后重试"
                : L"Co-op Tools 主宿主未运行，无法联动该功能";
            return res;
        }
        static std::atomic<uint32_t> sSeq{1};
        const uint32_t seq = sSeq.fetch_add(1, std::memory_order_relaxed);
        coop::Request req{seq, coop::Summon{tool, payload}};
        std::vector<uint8_t> frame(20u + payload.size());
        const size_t n = coop::EncodeCommand(req, frame);
        if (n == 0) { res.message = L"IPC 帧编码失败"; return res; }
        bool timedOut = false, canceled = false;
        if (!overlapped_transfer(pipe.get(), frame.data(), n, true, deadline, cancelEvent, timedOut, canceled)) {
            res.message = canceled ? L"联动请求已取消" : (timedOut ? L"IPC 发送超时" : L"IPC 发送失败");
            return res;
        }
        std::array<uint8_t, 20> ack{};
        if (!overlapped_transfer(pipe.get(), ack.data(), ack.size(), false, deadline, cancelEvent, timedOut, canceled)) {
            res.message = canceled ? L"联动请求已取消" : (timedOut ? L"宿主应答超时" : L"未收到宿主应答");
            return res;
        }
        res.statusDetail = static_cast<uint16_t>(ack[10] | (uint16_t(ack[11]) << 8));
        res.ok = (ack[0] == 'C' && ack[1] == 'O' && ack[2] == 'O' && ack[3] == 'P' && res.statusDetail == 0u);
        res.message = res.ok ? L"已通过 CommandBus 提交任务" : (L"宿主返回状态码 " + std::to_wstring(res.statusDetail));
        return res;
    } catch (...) {
        res.message = L"IPC 异常";
        return res;
    }
}

} // namespace

std::string build_ocr_payload_json(std::wstring_view imagePath, std::string_view jobId) {
    const std::string utf8 = wide_to_utf8(imagePath);
    return std::string("{\"id\":\"") + json_escape_utf8(jobId) +
           "\",\"image\":\"" + json_escape_utf8(utf8) +
           "\",\"language\":\"auto\",\"engine\":\"auto\",\"tier\":\"small\"}";
}

IpcDispatchResult send_command_bus_ocr(
    std::wstring_view imagePath, HANDLE cancelEvent, uint32_t timeoutMs, std::wstring_view endpoint) noexcept {
    try {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::string jobId = "pv_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(now & 0xFFFFF);
        auto r = send_kernel_summon(coop::ToolId::Ocr, build_ocr_payload_json(imagePath, jobId),
                                    cancelEvent, timeoutMs, endpoint);
        if (r.ok) r.message = L"已发送离线 OCR 识字请求";
        return r;
    } catch (...) {
        return IpcDispatchResult{false, 0, L"IPC 异常"};
    }
}

IpcDispatchResult send_command_bus_pin(
    std::wstring_view imagePath, HANDLE cancelEvent, uint32_t timeoutMs, std::wstring_view endpoint) noexcept {
    try {
        const std::string utf8 = wide_to_utf8(imagePath);
        auto r = send_kernel_summon(coop::ToolId::Pin, utf8, cancelEvent, timeoutMs, endpoint);
        if (r.ok) r.message = L"已发送贴图请求";
        return r;
    } catch (...) {
        return IpcDispatchResult{false, 0, L"IPC 异常"};
    }
}

bool try_forward_to_existing_viewer(std::wstring_view imagePath) noexcept {
    HWND existing = FindWindowW(kWindowClass, nullptr);
    if (!existing) return false;
    std::wstring path(imagePath);
    COPYDATASTRUCT cds{};
    cds.dwData = kIpcCopyDataMagic;
    cds.cbData = static_cast<DWORD>((path.size() + 1u) * sizeof(wchar_t));
    cds.lpData = path.data();
    DWORD_PTR result = 0;
    const LRESULT ok = SendMessageTimeoutW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds),
                                           SMTO_ABORTIFHUNG | SMTO_NORMAL, 1000, &result);
    if (ok != 0 && result == 1) {
        SetForegroundWindow(existing);
        return true;
    }
    return false;
}

} // namespace coop::viewer
