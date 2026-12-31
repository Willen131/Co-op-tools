// Purpose: Fail closed identity checks for selected processes
// Entry: identify, authorized, protectedName
// Layer: L4 dev_inspector
// Thread: Background snapshots and UI revalidation
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#pragma once
#include "internal.h"
#include <map>
#include <set>
namespace coop::dev_inspector {
struct Identity {
    DWORD pid{};
    ULONGLONG born{};
    std::wstring path;
    bool operator==(const Identity &) const = default;
};
struct Target {
    Handle handle;
    Identity identity;
};
struct ProcessSnapshot {
    struct Row {
        DWORD parent;
        std::wstring name;
        std::optional<Identity> shown;
    };
    std::map<DWORD, Row> rows;
    ULONGLONG stamp{};
    static ProcessSnapshot capture();
    std::vector<Target> select(const Identity &, bool tree) const;

  private:
    bool collect(std::vector<Target> &, DWORD pid, ULONGLONG parentBorn, bool tree, const Identity &root) const;
};
inline bool portsStillMatch(const std::set<unsigned> &shown, const std::vector<unsigned> &current,
                            unsigned filter) {
    if (current.empty())
        return false;
    return filter ? shown.contains(filter) && std::ranges::find(current, filter) != current.end()
                  : std::ranges::equal(current, shown);
}
bool protectedName(DWORD, std::wstring_view);
std::optional<Identity> identify(HANDLE);
bool authorized(const Target &);
std::vector<Target> prepareSelection(const Identity &, bool tree);
std::vector<unsigned> ownedPorts(DWORD);
} // namespace coop::dev_inspector
