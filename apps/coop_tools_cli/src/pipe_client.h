// Purpose: SID-protected local named pipe client for CoopTools.Search.v1
// Entry: SearchBackend, WinPipeSearchBackend
// Layer: L5 cli
// Thread: Caller confined
// Ownership: Scoped Win32 pipe handles, bounded frames per search.md
// License: GPL-3.0
#pragma once
#include "cli_json.h"
#include <string>
#include <string_view>

namespace coop::cli {

inline constexpr std::wstring_view kSearchPipeEndpoint = L"CoopTools.Search.v1";
inline constexpr std::size_t kMaxSearchRequestBytes = 65536u;
inline constexpr std::size_t kMaxSearchResponseBytes = 1048576u;

struct SearchBackend {
    virtual ~SearchBackend() = default;
    virtual bool is_pipe_available() const noexcept = 0;
    virtual bool exchange(const Json& request, Json& out_response, std::string& out_error) const = 0;
};

class WinPipeSearchBackend final : public SearchBackend {
    std::wstring endpoint_;
    unsigned timeout_ms_;
public:
    explicit WinPipeSearchBackend(std::wstring endpoint = std::wstring(kSearchPipeEndpoint), unsigned timeout_ms = 3000u)
        : endpoint_(std::move(endpoint)), timeout_ms_(timeout_ms) {}
    bool is_pipe_available() const noexcept override;
    bool exchange(const Json& request, Json& out_response, std::string& out_error) const override;
};

} // namespace coop::cli
