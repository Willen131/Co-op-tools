// Purpose: SID-protected local named pipe client for CoopTools.Search.v1
// Entry: WinPipeSearchBackend::is_pipe_available, exchange
// Layer: L5 cli
// Thread: Caller confined
// Ownership: Scoped Win32 pipe handles, bounded frames per search.md
// License: GPL-3.0
#include "pipe_client.h"
#include "policy.h"
#include <coop/foundation.h>
#include <windows.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace coop::cli {
namespace {
bool io_exact(HANDLE pipe, HANDLE event, void* buf, DWORD bytes, bool write, ULONGLONG deadline) noexcept {
    auto* ptr = static_cast<char*>(buf);
    while (bytes > 0) {
        if (GetTickCount64() >= deadline) return false;
        OVERLAPPED ov{};
        ov.hEvent = event;
        ResetEvent(event);
        DWORD done = 0;
        const BOOL ok = write ? WriteFile(pipe, ptr, bytes, &done, &ov) : ReadFile(pipe, ptr, bytes, &done, &ov);
        if (!ok) {
            const DWORD gle = GetLastError();
            if (gle != ERROR_IO_PENDING) return false;
            const auto now = GetTickCount64();
            const DWORD wait_ms = now >= deadline ? 0u : static_cast<DWORD>(deadline - now);
            if (WaitForSingleObject(event, wait_ms) != WAIT_OBJECT_0) {
                CancelIoEx(pipe, &ov);
                GetOverlappedResult(pipe, &ov, &done, TRUE);
                return false;
            }
            if (!GetOverlappedResult(pipe, &ov, &done, FALSE)) return false;
        }
        if (done == 0 || done > bytes) return false;
        ptr += done;
        bytes -= done;
    }
    return true;
}

bool is_valid_endpoint(const std::wstring& endpoint) noexcept {
    return !endpoint.empty() && endpoint.size() <= 200u &&
           endpoint.find_first_of(L"\\/:") == std::wstring::npos &&
           endpoint.find(L'\0') == std::wstring::npos;
}

bool verify_pipe_owner(HANDLE pipe) noexcept try {
    if (!pipe || GetFileType(pipe) != FILE_TYPE_PIPE) return false;
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) return false;
    coop::foundation::UniqueHandle token(rawToken);
    DWORD tokenBytes = 0;
    SetLastError(ERROR_SUCCESS);
    GetTokenInformation(rawToken, TokenUser, nullptr, 0, &tokenBytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !tokenBytes || tokenBytes > 65536u) return false;
    std::vector<std::byte> tokenStorage(tokenBytes);
    if (!GetTokenInformation(rawToken, TokenUser, tokenStorage.data(), tokenBytes, &tokenBytes)) return false;
    PSID selfSid = reinterpret_cast<TOKEN_USER*>(tokenStorage.data())->User.Sid;
    DWORD sdBytes = 0;
    constexpr SECURITY_INFORMATION kPipeSecInfo = OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    SetLastError(ERROR_SUCCESS);
    GetKernelObjectSecurity(pipe, kPipeSecInfo, nullptr, 0, &sdBytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !sdBytes || sdBytes > 65536u) return false;
    std::vector<std::byte> sdStorage(sdBytes);
    if (!GetKernelObjectSecurity(pipe, kPipeSecInfo, sdStorage.data(), sdBytes, &sdBytes))
        return false;
    PSID ownerSid = nullptr;
    BOOL defaulted = FALSE;
    if (!GetSecurityDescriptorOwner(sdStorage.data(), &ownerSid, &defaulted) || !ownerSid ||
        !EqualSid(ownerSid, selfSid))
        return false;
    BOOL daclPresent = FALSE;
    BOOL daclDefaulted = FALSE;
    PACL dacl = nullptr;
    if (!GetSecurityDescriptorDacl(sdStorage.data(), &daclPresent, &dacl, &daclDefaulted) ||
        !daclPresent || !dacl)
        return false;
    ACL_SIZE_INFORMATION aclInfo{};
    if (!GetAclInformation(dacl, &aclInfo, sizeof(aclInfo), AclSizeInformation) || aclInfo.AceCount == 0u)
        return false;
    bool selfAllowed = false;
    for (DWORD i = 0; i < aclInfo.AceCount; ++i) {
        LPVOID acePtr = nullptr;
        if (!GetAce(dacl, i, &acePtr) || !acePtr) return false;
        const auto* hdr = static_cast<const ACE_HEADER*>(acePtr);
        if (hdr->AceType == ACCESS_ALLOWED_ACE_TYPE) {
            const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(acePtr);
            PSID aceSid = const_cast<DWORD*>(&allowed->SidStart);
            if (EqualSid(aceSid, selfSid)) {
                selfAllowed = true;
            } else if (!IsWellKnownSid(aceSid, WinLocalSystemSid)) {
                return false;
            }
        }
    }
    return selfAllowed;
} catch (...) {
    return false;
}

coop::foundation::UniqueHandle connect_pipe(const std::wstring& endpoint, unsigned timeout_ms, std::string& out_error) {
    if (!is_valid_endpoint(endpoint)) {
        out_error = "invalid_pipe_endpoint";
        return coop::foundation::UniqueHandle{};
    }
    const std::wstring full = L"\\\\.\\pipe\\" + endpoint;
    const auto start = GetTickCount64();
    for (;;) {
        HANDLE h = CreateFileW(
            full.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            coop::foundation::UniqueHandle pipe(h);
            if (!verify_pipe_owner(pipe.get())) {
                out_error = "pipe_owner_mismatch";
                return coop::foundation::UniqueHandle{};
            }
            return pipe;
        }
        const DWORD gle = GetLastError();
        if (gle != ERROR_PIPE_BUSY) {
            out_error = (gle == ERROR_FILE_NOT_FOUND) ? "service_not_running" : ("pipe_open_failed:" + std::to_string(gle));
            return coop::foundation::UniqueHandle{};
        }
        const auto elapsed = GetTickCount64() - start;
        if (elapsed >= timeout_ms) { out_error = "pipe_busy_timeout"; return coop::foundation::UniqueHandle{}; }
        if (!WaitNamedPipeW(full.c_str(), static_cast<DWORD>(std::min<std::uint64_t>(200u, timeout_ms - elapsed))) &&
            GetLastError() == ERROR_FILE_NOT_FOUND) {
            out_error = "service_not_running";
            return coop::foundation::UniqueHandle{};
        }
    }
}
} // namespace

bool WinPipeSearchBackend::is_pipe_available() const noexcept {
    if (!is_valid_endpoint(endpoint_)) return false;
    const std::wstring full = L"\\\\.\\pipe\\" + endpoint_;
    if (WaitNamedPipeW(full.c_str(), NMPWAIT_NOWAIT)) return true;
    const DWORD gle = GetLastError();
    return gle == ERROR_PIPE_BUSY;
}

bool WinPipeSearchBackend::exchange(const Json& request, Json& out_response, std::string& out_error) const {
    out_response = Json{};
    out_error.clear();
    if (!request.is_object()) { out_error = "invalid_request"; return false; }
    const std::string op = request.get_string("op");
    if (op != "files" && op != "content" && op != "status") {
        // Never forward launcher bookmarks or write/exec ops from CLI/MCP.
        out_error = "forbidden_op";
        return false;
    }
    const std::string body = request.dump();
    if (body.empty() || body.size() > kMaxSearchRequestBytes) { out_error = "request_size_out_of_bounds"; return false; }
    if (body.find('\0') != std::string::npos) { out_error = "invalid_request_nul"; return false; }

    const auto deadline = GetTickCount64() + timeout_ms_;
    auto pipe = connect_pipe(endpoint_, timeout_ms_, out_error);
    if (!pipe) return false;
    coop::foundation::UniqueHandle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) { out_error = "event_create_failed"; return false; }

    std::uint32_t req_len = static_cast<std::uint32_t>(body.size());
    if (!io_exact(pipe.get(), event.get(), &req_len, 4u, true, deadline) ||
        !io_exact(pipe.get(), event.get(), const_cast<char*>(body.data()), req_len, true, deadline)) {
        out_error = "pipe_write_failed";
        return false;
    }

    std::uint32_t resp_len = 0;
    if (!io_exact(pipe.get(), event.get(), &resp_len, 4u, false, deadline) ||
        resp_len == 0u || resp_len > kMaxSearchResponseBytes) {
        out_error = "invalid_response_frame";
        return false;
    }
    std::string resp_bytes(resp_len, '\0');
    if (!io_exact(pipe.get(), event.get(), resp_bytes.data(), resp_len, false, deadline)) {
        out_error = "pipe_read_failed";
        return false;
    }
    // Single-byte close ack per search_omni broker handshake.
    char ack = 1;
    (void)io_exact(pipe.get(), event.get(), &ack, 1u, true, std::min(deadline, GetTickCount64() + 500u));

    std::string perr;
    if (!parse_json(resp_bytes, out_response, perr) || !out_response.is_object()) {
        out_error = "invalid_response_json";
        return false;
    }
    return true;
}

} // namespace coop::cli
