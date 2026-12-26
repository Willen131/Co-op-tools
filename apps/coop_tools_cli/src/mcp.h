// Purpose: Read-only stdio JSON-RPC 2.0 MCP server (NDJSON & Content-Length)
// Entry: coop::cli::run_mcp_stdio, run_mcp_loop, handle_rpc_message
// Layer: L5 cli
// Thread: Single stdio loop thread
// Ownership: Zero persistent state; reloads config.json on every tools/call
// License: GPL-3.0
#pragma once
#include "cli_json.h"
#include "pipe_client.h"
#include "policy.h"
#include <functional>
#include <istream>
#include <optional>
#include <ostream>
#include <string>

namespace coop::cli {

inline constexpr std::string_view kCliVersion = "0.1.0";
inline constexpr std::string_view kMcpServerName = "coop-tools-search";
inline constexpr std::string_view kMcpProtocolVersion = "2024-11-05";

enum class FramingMode { Ndjson, ContentLength };

std::optional<Json> handle_rpc_message(
    const Json& msg,
    const SearchBackend& backend,
    const std::function<LoadedCliConfig()>& config_loader);

bool run_mcp_loop(
    std::istream& in,
    std::ostream& out,
    const SearchBackend& backend,
    const std::function<LoadedCliConfig()>& config_loader);

int run_mcp_stdio(const SearchBackend& backend);

} // namespace coop::cli
