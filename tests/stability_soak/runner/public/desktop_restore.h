// Purpose: bounded recovery for the two private desktop supervisors
// Entry: restoreDesktop after the Job is drained
// Scope: switch only while our disposable desktop owns input
// Thread: controller or independent supervising parent
// Ownership: supplied predicates never open another desktop for writing
// Failure: refuse to switch from secure, inaccessible or unknown input
#pragma once
#include <windows.h>

namespace station {
template<class Now, class Original, class Owned, class Restore, class Delay>
bool restoreDesktop(Now now, Original original, Owned owned, Restore restore, Delay delay) noexcept {
    const auto deadline=now()+3000;
    while (now()<deadline) {
        if (original()) return true;
        if (owned()) {
            restore();
            delay(30);
        } else {
            delay(100);
        }
    }
    return original();
}

inline bool offlineDesktop() noexcept {
    ULONGLONG ms{};
    unsigned switches{};
    const auto simulate=[&](ULONGLONG unlock) {
        ms=0;
        switches=0;
        return restoreDesktop([&] { return ms; },[&] { return switches==1; },
            [&] { return ms>=unlock; },[&] { ++switches; },[&](DWORD delay) { ms+=delay; });
    };
    return !simulate(5000) && !switches && ms==3000 && simulate(200) && switches==1 && ms==230;
}
} // namespace station
