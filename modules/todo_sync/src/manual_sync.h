// Purpose: One-shot encrypted package transfer boundary
// Entry: sync::transfer, sync::prepare_request
// Layer: L4 todo_sync
// Thread: Explicit CLI caller only
// Ownership: Synchronous borrowed parameters, caller-owned wire and response
// License: GPL-3.0
#pragma once
#include "json.h"
#include <functional>

namespace coop::todo_sync::sync {
struct Request {
    std::string method, host, path, headers;
    unsigned short port{443};
    ~Request();
};
using Exchange = std::function<unsigned(const Request&, const std::string&, std::string&)>;
bool prepare_request(const json::Json& options, const json::Json& auth, std::string_view body,
                     const std::string& timestamp, Request& request);
int transfer(const json::Json& options, const json::Json& auth, const Exchange& exchange, std::string& result);
} // namespace coop::todo_sync::sync
