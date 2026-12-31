# Local GPUI D3D11 Patch

The shell patches [gpui-pre-d3d11 0.3.16](https://crates.io/crates/gpui-pre-d3d11/0.3.16),
a snapshot of Zed's `gpui_d3d11` crate at `344bcda06a42124147911e689684d48a8853ef6b`
(Apache-2.0, Copyright 2022-2025 Zed Industries, Inc.).

## Changes

- Adds `D3D11Session::trim(&self)` in `trim.patch` to flush queued GPU commands and
  call `IDXGIDevice3::Trim()` once rendering becomes idle, releasing deferred GPU
  driver scratch allocations promptly instead of waking driver worker threads during
  idle windows.

## Verification

- `build.rs` runs `prepare.py`, verifies the offline crate archive SHA-256, applies
  `trim.patch` into Cargo's `OUT_DIR`, and compiles the HLSL shaders with `fxc.exe`.
