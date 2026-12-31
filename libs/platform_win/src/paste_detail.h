// Purpose: Validate editor selections and dispatch paste chords.
// Entry: ReadSelection, SendChord.
// Thread: Input caller, outside the hook callback.
// Ownership: Caller retains the focus snapshot and key ledger.
// Scope: Internal to platform_win.
// SPDX-License-Identifier: GPL-3.0-only
// Private Win32 input helpers, shared with tests that must never inject real input.
#pragma once
#include <coop/platform_win.h>

namespace coop::platform_win::detail {
bool ReadSelection(const FocusSnapshot&, DWORD& start, DWORD& end) noexcept;
bool SendChord(PasteShortcut, HeldKeyLedger&, ULONG_PTR extra, HeldKeyLedger::Sender) noexcept;
}
