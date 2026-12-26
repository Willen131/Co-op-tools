// Purpose: Compile the branded Windows application resources with the local SDK.
// Entry: Cargo build script for the GPUI shell.
// Scope: The GUI executable only. Tests and proc macros keep their default linker options.
// Ownership: Cargo owns generated inputs and the compiled resource in OUT_DIR.
// Thread: Single build process, no network or host configuration changes.
// Failure: Missing resources, SDK errors and invalid version fields stop the build.

use std::{env, fs, path::PathBuf, process::Command};

fn main() {
    // Existing cross-window links in search, tray and superpanel are conditional.
    // Keep them enabled for every build of this crate, including ordinary cargo test.
    for name in ["search", "quicklook", "clipboard", "todo", "translator"] {
        println!("cargo:rustc-check-cfg=cfg(coop_{name})");
        println!("cargo:rustc-cfg=coop_{name}");
    }

    let brand = "../../../../assets/brand";
    println!("cargo:rerun-if-changed={brand}/coop.ico");
    println!("cargo:rerun-if-changed=resources/shell.rc");
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let version = ["MAJOR", "MINOR", "PATCH"]
        .map(|field| env::var(format!("CARGO_PKG_VERSION_{field}")).unwrap().parse::<u16>().unwrap());
    let [major, minor, patch] = version;
    let version = format!("{major}.{minor}.{patch}.0");
    let source = fs::read_to_string("resources/shell.rc").unwrap()
        .replace("@VERSION@", &version)
        .replace("@NUMERIC_VERSION@", &version.replace('.', ","));
    fs::write(out.join("shell.rc"), source).unwrap();
    let res = out.join("shell.res");
    let status = Command::new("rc.exe")
        .args(["/nologo", "/c65001", "/I", brand])
        .arg("/fo")
        .arg(&res)
        .arg(out.join("shell.rc"))
        .status()
        .expect("Windows SDK rc.exe is required (run scripts/build_gpui.ps1)");
    assert!(status.success(), "resource compilation failed: {status}");
    // gpui-pre already links RT_MANIFEST 1. build_gpui.ps1 merges our additions with mt.exe.
    println!("cargo:rustc-link-arg-bin=CoopTools_GpuiShell=/BREPRO");
    println!("cargo:rustc-link-arg-bin=CoopTools_GpuiShell=/MANIFEST:NO");
    println!("cargo:rustc-link-arg-bin=CoopTools_GpuiShell={}", res.display());
}
