# Windows GPUI frame scheduling

The shell patches [gpui-pre-windows 0.3.16](https://crates.io/crates/gpui-pre-windows/0.3.16),
based on [Zed 344bcda](https://github.com/zed-industries/zed/tree/344bcda06a42124147911e689684d48a8853ef6b/crates/gpui_windows).
Copyright 2022–2025 Zed Industries, Inc. The upstream Apache-2.0 license
is reproduced unchanged in `LICENSE-APACHE`. The local modifications are
recorded in `frames.patch`.

Run the normal `scripts/build_gpui.ps1` command. Cargo uses the local
manifest and invokes `py -3 -B prepare.py` through `build.rs`. The original
archive must be present in `$CARGO_HOME/registry/cache/*/`. Its SHA-256
from the original Cargo lockfile is
`04e1ede9f667cf0963cd268c308f547e66a23b66f756ef55bf638c097b516504`.
Only Cargo's private build output receives generated source. No registry
file is changed. The local manifest retains the upstream package version,
dependencies and feature definitions, enables Win32 accessibility events,
selects the build script and library entry point, and disables publishing.

## Local changes

* `dispatcher.rs` routes GPUI work and timers to a process-lifetime pool
  with its minimum and maximum set to four workers. If initialization fails, the dispatcher
  uses the Windows default pool. Driver-owned pools remain independent.
* `platform.rs` blocks the VSync worker on a bounded channel. One token
  covers every window with a pending request. Dropping the sender wakes
  the worker on shutdown. A process and thread scoped WinEvent hook
  observes virtual desktop visibility changes.
* `window.rs` implements GPUI's frame waker and scheduling hooks with a
  coalescing flag per window. The waker keeps only a weak window reference.
  Activation coalesces on the UI thread, restores or shows the window when
  needed and respects Windows foreground policy. A denied request flashes
  the window once. No synthetic keyboard or mouse events are sent.
* `events.rs` delivers frame notifications on the UI thread, retries
  reentrant draws and restores the renderer at the current client size.
  Hidden windows retain a 1×1 swap chain and the atlas. Closing the shell
  releases the process. No working set limits are applied.
  The first frame after a hidden-to-visible transition requests presentation
  immediately after the resize and visibility callback. Subsequent frames
  use the normal DWM scheduler. Mouse clicks respect WS_EX_NOACTIVATE.
* `direct_manipulation.rs` keeps touchpad updates running during a gesture
  or inertia. Pointer hit tests request the first frame.
* `gpui_windows.rs` moves its Windows-only crate attribute to `lib.rs`
  so the original module tree can be included from the build directory.
* Local IME, focus-routing, and search-turn companion modules in this
  directory (`ime_focus.rs`, `ime_keys.rs`, `ime_prewarm.rs`,
  `search_turn.rs`, plus opt-in diagnostic modules `focus_trace.rs`,
  `focus_tsf.rs`, `focus_wait.rs`, `focus_wait_unwind.rs`) are wired from
  `lib.rs` and `frames.patch` and covered by `cargo test -p gpui-pre-windows --lib`.

When updating GPUI, compare its Windows backend with the local changes.
Regenerate the unified diff against the exact new archive and update the
manifest, digest and license together. Verify idle, navigation, touchpad
inertia, hide/show, minimize/restore, virtual desktop switches and close
in a portable sandbox. Check that animation schedules further frames and
that the worker blocks again after it settles.
