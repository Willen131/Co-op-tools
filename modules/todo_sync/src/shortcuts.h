// Purpose: Portable shortcut management for local JSON and IPC
// Entry: coop::todo_sync::shortcuts::dispatch
// Layer: L4 todo_sync
// Thread: Synchronous caller, per-data-directory writer lock
// Ownership: Only manifest-owned links and recognized portable cache
// License: GPL-3.0
#pragma once
#include "json.h"
#include "paths.h"

namespace coop::todo_sync::shortcuts {
inline bool supports(std::string_view op) {
    return op == "shortcuts_create" || op == "shortcuts_remove" ||
           op == "portable_clean" || op == "shortcuts_status";
}

int dispatch(const json::Json& req, const paths::StoragePaths& sp, json::Json& reply);
}
