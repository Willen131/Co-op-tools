// Purpose: Apply the local D3D11 idle Trim patch and compile HLSL shaders.
// Entry: Cargo build script for the offline GPUI D3D11 backend.
// Scope: No network access or changes to the Cargo registry.
// Ownership: Generated sources and .cso shaders are confined to Cargo OUT_DIR.
// Thread: One build process, no background tasks.
// Failure: Fail the build on missing archive, checksum, patch or fxc errors.

use std::io::ErrorKind;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitStatus};

const SHADER_MODULES: [&str; 8] = [
    "quad", "opaque_quad", "shadow", "path_tile",
    "underline", "monochrome_sprite", "subpixel_sprite", "polychrome_sprite",
];
const SHADER_STAGES: [(&str, &str); 2] = [("vertex", "vs"), ("fragment", "ps")];

fn normalize_win(path: &Path) -> String {
    let raw = path.to_string_lossy().replace('/', "\\");
    raw.strip_prefix(r"\\?\").unwrap_or(&raw).trim_end_matches('\\').to_ascii_lowercase()
}

fn is_under_root(path: &Path, root: &Path) -> bool {
    let (p, r) = (normalize_win(path), normalize_win(root));
    p == r || p.starts_with(&format!("{r}\\"))
}

fn repo_root() -> PathBuf {
    PathBuf::from(std::env::var_os("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR missing"))
        .ancestors().nth(4).expect("gpui-pre-d3d11 must reside under ui_host/gpui_shell/patches")
        .to_path_buf()
}

fn run_prepare(exe: &str, args: &[&str], tmp: &Path, cargo_home: &Path) -> std::io::Result<ExitStatus> {
    Command::new(exe)
        .args(args)
        .env("PYTHONDONTWRITEBYTECODE", "1")
        .env("PYTHONNOUSERSITE", "1")
        .env("TEMP", tmp).env("TMP", tmp).env("CARGO_HOME", cargo_home)
        .status()
}

fn prepare_sources() {
    let root = repo_root();
    let tmp = root.join(".build").join("tmp");
    let default_home = root.join(".build").join("cargo");
    std::fs::create_dir_all(&tmp).expect("failed to create .build/tmp");
    std::fs::create_dir_all(&default_home).expect("failed to create .build/cargo");
    let cargo_home = std::env::var_os("CARGO_HOME")
        .filter(|v| !v.is_empty()).map(PathBuf::from)
        .filter(|p| is_under_root(p, &root)).unwrap_or(default_home);
    let mut cmds: Vec<(String, Vec<&str>)> = Vec::new();
    if let Ok(custom) = std::env::var("COOP_PYTHON") {
        if !custom.trim().is_empty() { cmds.push((custom.trim().to_string(), vec!["-B", "prepare.py"])); }
    }
    cmds.push(("py".to_string(), vec!["-3", "-B", "prepare.py"]));
    cmds.push(("python.exe".to_string(), vec!["-B", "prepare.py"]));
    for (exe, args) in &cmds {
        match run_prepare(exe, args, &tmp, &cargo_home) {
            Ok(st) => { assert!(st.success(), "GPUI D3D11 patch failed via `{exe}` ({st})"); return; }
            Err(e) if e.kind() == ErrorKind::NotFound => continue,
            Err(e) => panic!("failed to launch `{exe}` for offline D3D11 patch: {e}"),
        }
    }
    panic!("Python 3 interpreter required for offline GPUI D3D11 patch");
}

fn find_fxc() -> PathBuf {
    if let Ok(p) = std::env::var("GPUI_FXC_PATH") {
        let path = PathBuf::from(p);
        if path.exists() { return path; }
    }
    let arch = std::env::var("CARGO_CFG_TARGET_ARCH").unwrap();
    let sdk = find_msvc_tools::find_windows_sdk(&arch).expect("Windows SDK not found");
    sdk.path().map(|d| d.join("fxc.exe")).find(|p| p.is_file()).expect("fxc.exe not found")
}

fn compile_shaders(out_dir: &Path, debug: bool) {
    let shader = out_dir.join("src").join("shaders.hlsl");
    let fxc = find_fxc();
    let flags: &[&str] = if debug { &["/Od", "/Zi"] } else { &["/O3"] };
    for module in SHADER_MODULES {
        for (entry_sfx, file_sfx) in SHADER_STAGES {
            let entry = format!("{module}_{entry_sfx}");
            let profile = format!("{file_sfx}_4_1");
            let out = out_dir.join(format!("{module}_{file_sfx}.cso"));
            let res = Command::new(&fxc)
                .args(["/nologo", "/T", &profile, "/E", &entry, "/Fo"]).arg(&out)
                .args(flags).arg(&shader).output()
                .unwrap_or_else(|e| panic!("fxc failed for {entry}: {e}"));
            assert!(res.status.success(), "fxc failed for {entry}: {}", String::from_utf8_lossy(&res.stderr));
        }
    }
}

fn main() {
    println!("cargo:rerun-if-changed=prepare.py");
    println!("cargo:rerun-if-changed=trim.patch");
    println!("cargo:rerun-if-env-changed=CARGO_HOME");
    println!("cargo:rerun-if-env-changed=COOP_PYTHON");
    println!("cargo:rerun-if-env-changed=GPUI_FXC_PATH");
    prepare_sources();
    if std::env::var("CARGO_CFG_TARGET_OS").is_ok_and(|os| os == "windows") {
        let out_dir = PathBuf::from(std::env::var("OUT_DIR").unwrap());
        let debug = std::env::var_os("CARGO_CFG_DEBUG_ASSERTIONS").is_some();
        compile_shaders(&out_dir, debug);
    }
}
