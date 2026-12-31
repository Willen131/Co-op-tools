// Purpose: Expose the pinned GPUI Windows backend with demand-driven frames.
// Entry: Same library name and public API as gpui-pre-windows 0.3.16.
// Scope: Windows only. See README.md for upstream revision and license.
// Ownership: Cargo generates the patched modules in OUT_DIR.
// Thread: Application UI thread and on-demand VSync worker.
// Failure: Missing generated code fails compilation.

#![cfg(target_os = "windows")]

#[cfg(target_arch = "x86_64")]
mod focus_wait;
#[cfg(target_arch = "x86_64")]
mod focus_wait_unwind;
#[cfg(target_arch = "x86_64")]
mod focus_tsf;
pub mod focus_trace;
pub mod ime_prewarm;
pub mod search_turn;

include!(concat!(env!("OUT_DIR"), "/src/gpui_windows.rs"));
