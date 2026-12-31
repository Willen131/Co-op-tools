// Purpose: Expose the pinned GPUI D3D11 backend with idle DXGI Trim support.
// Entry: Same library name and public API as gpui-pre-d3d11 0.3.16.
// Scope: Windows only. See README.md for upstream revision and license.
// Ownership: Cargo generates the patched modules and CSO shaders in OUT_DIR.
// Thread: UI thread D3D11 session and device monitor.
// Failure: Missing generated code or shaders fails compilation.

#![cfg(target_os = "windows")]

include!(concat!(env!("OUT_DIR"), "/src/gpui_d3d11.rs"));
