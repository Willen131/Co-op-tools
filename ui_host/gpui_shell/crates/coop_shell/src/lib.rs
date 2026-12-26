// Purpose: Library root for Co-op Tools GPUI 120Hz shell primitives, IPC, i18n, and views.
// Entry: Re-exports theme, typography, assets, i18n, kernel_ipc, settings_store, catalog, views.
// Scope: L5 ui_host/gpui_shell only.
// Ownership: Crate root module (N-03).
// Thread: UI-Thread for GPUI views; Send+Sync for pure token/physics/i18n/IPC modules.
// Failure: Compilation error if any submodule fails gpui-kit typecheck.

pub mod assets;
pub mod catalog;
pub mod command_palette;
pub mod focus_dismiss;
pub mod host_events;
mod hotkeys;
pub mod i18n;
// Production integration commands are owned by the authenticated host.
// Keep the legacy COM helper only for the isolated ShellLink fixture.
#[cfg(test)]
mod integration;
pub mod kernel_ipc;
mod pipe;
pub mod primitives;
pub mod settings_store;
pub mod shell_view;
pub mod spring;
pub mod standby;
pub mod theme;
pub mod typography;
pub mod views;
pub mod win32_host;
pub mod win32_shell_ops;

#[cfg(test)]
mod tests;

// The headless library suite type-checks the real host bootstrap too.
#[cfg(test)]
extern crate self as coop_gpui_shell;
#[cfg(test)]
#[allow(dead_code)]
#[path = "main.rs"]
mod bootstrap_tests;

pub const APP_DISPLAY_NAME: &str = "Co-op Tools";

static TRACE: std::sync::OnceLock<std::path::PathBuf> = std::sync::OnceLock::new();

pub fn enable_sandbox_trace(dir: &std::path::Path) -> bool {
    if cfg!(debug_assertions)
        && dir.join("portable.flag").is_file()
        && std::env::var("COOP_HOSTLINK_TEST").as_deref() == Ok("1")
    {
        return TRACE.set(dir.join("hostlink.log")).is_ok();
    }
    false
}

pub fn trace(message: &str) {
    use std::io::Write;
    if let Some(path) = TRACE.get() {
        if let Ok(mut log) = std::fs::OpenOptions::new()
            .create(true)
            .append(true)
            .open(path)
        {
            let _ = log.write_all(format!("{} {message}\n", std::process::id()).as_bytes());
        }
    }
}

#[cfg(test)]
pub(crate) fn test_temp_dir() -> std::path::PathBuf {
    let dir = std::env::var_os("CARGO_TARGET_DIR")
        .map(std::path::PathBuf::from)
        .filter(|p| {
            !p.as_os_str().is_empty()
                && !p
                    .to_string_lossy()
                    .trim_start()
                    .to_ascii_uppercase()
                    .starts_with("C:")
        })
        .map(|p| p.join("test-tmp"))
        .unwrap_or_else(|| {
            std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
                .join("../../../../.build/tmp/rust-tests")
        });
    let _ = std::fs::create_dir_all(&dir);
    dir
}
