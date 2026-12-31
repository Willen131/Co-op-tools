// Purpose: Apply the local Windows frame patch to verified upstream sources.
// Entry: Cargo build script for the offline GPUI Windows backend.
// Scope: No network access or changes to the Cargo registry.
// Ownership: Build artifacts are confined to Cargo's OUT_DIR.
// Thread: One build process, no background tasks.
// Failure: Fail the build on missing archives, checksum or patch errors.

use std::io::ErrorKind;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitStatus};

fn normalize_win(path: &Path) -> String {
    let raw = path.to_string_lossy().replace('/', "\\");
    raw.strip_prefix(r"\\?\")
        .unwrap_or(&raw)
        .trim_end_matches('\\')
        .to_ascii_lowercase()
}

fn is_under_root(path: &Path, root: &Path) -> bool {
    let p = normalize_win(path);
    let r = normalize_win(root);
    p == r || p.starts_with(&format!("{r}\\"))
}

fn repo_root() -> PathBuf {
    let manifest = PathBuf::from(
        std::env::var_os("CARGO_MANIFEST_DIR")
            .expect("CARGO_MANIFEST_DIR must be set by Cargo"),
    );
    manifest
        .ancestors()
        .nth(4)
        .expect("gpui-pre-windows must reside under <repo>/ui_host/gpui_shell/patches")
        .to_path_buf()
}

fn run_prepare(
    exe: &str,
    args: &[&str],
    tmp_dir: &Path,
    cargo_home: &Path,
) -> std::io::Result<ExitStatus> {
    Command::new(exe)
        .args(args)
        .env("PYTHONDONTWRITEBYTECODE", "1")
        .env("PYTHONNOUSERSITE", "1")
        .env("TEMP", tmp_dir)
        .env("TMP", tmp_dir)
        .env("CARGO_HOME", cargo_home)
        .status()
}

fn main() {
    println!("cargo:rerun-if-changed=prepare.py");
    println!("cargo:rerun-if-changed=frames.patch");
    println!("cargo:rerun-if-env-changed=CARGO_HOME");
    println!("cargo:rerun-if-env-changed=COOP_PYTHON");

    let root = repo_root();
    let tmp_dir = root.join(".build").join("tmp");
    let default_cargo_home = root.join(".build").join("cargo");
    std::fs::create_dir_all(&tmp_dir).expect("failed to create repo .build/tmp");
    std::fs::create_dir_all(&default_cargo_home).expect("failed to create repo .build/cargo");

    let cargo_home = std::env::var_os("CARGO_HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .filter(|p| is_under_root(p, &root))
        .unwrap_or(default_cargo_home);

    let mut candidates: Vec<(String, Vec<&str>)> = Vec::new();
    if let Ok(custom) = std::env::var("COOP_PYTHON") {
        let trimmed = custom.trim();
        if !trimmed.is_empty() {
            candidates.push((trimmed.to_string(), vec!["-B", "prepare.py"]));
        }
    }
    candidates.push(("py".to_string(), vec!["-3", "-B", "prepare.py"]));
    candidates.push(("python.exe".to_string(), vec!["-B", "prepare.py"]));

    let mut last_err = None;
    for (exe, args) in &candidates {
        match run_prepare(exe, args, &tmp_dir, &cargo_home) {
            Ok(status) => {
                assert!(
                    status.success(),
                    "GPUI Windows patch failed via `{exe}` (status: {status})"
                );
                return;
            }
            Err(err) if err.kind() == ErrorKind::NotFound => {
                last_err = Some(err);
            }
            Err(err) => panic!("failed to launch `{exe}` for offline GPUI patch: {err}"),
        }
    }
    panic!(
        "Python 3 interpreter (COOP_PYTHON / py -3 / python.exe) required for offline GPUI patch: {:?}",
        last_err
    );
}
