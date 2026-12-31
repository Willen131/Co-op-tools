// Purpose: Single-use process boundary for Windows document filters.
// Entry: runIFilterWorkerMain in the search service and regression executable.
// Layer: L4 search
// Thread: One MTA in the child, synchronized command overrides in the parent.
// Ownership: Only byte frames cross the process boundary.
// Failure: Invalid requests and filter failures exit with a nonzero code.
#pragma once
#include <string>

namespace coop::search_omni {
int runIFilterWorkerMain(bool enableTestFaults = false) noexcept;
void setIFilterWorkerCommandForTests(std::wstring exePath, std::wstring argsPrefix);
void resetIFilterWorkerCommandForTests() noexcept;
}
