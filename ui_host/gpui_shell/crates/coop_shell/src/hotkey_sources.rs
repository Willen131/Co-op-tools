// Purpose: Explain global shortcut conflicts already reported by the host.
// Entry: diagnose, called once per batch of conflicting bindings.
// Scope: Windows shortcuts and process-name hints, without registering or sending keys.
// Ownership: Snapshot handles, file handles and results belong to this call.
// Thread: Background worker only. No timers, hooks or shared mutable state.
// Failure: Skip inaccessible or malformed evidence and leave unmatched keys unknown.

use std::{
    collections::HashMap,
    sync::atomic::{AtomicBool, Ordering},
};

type Key = (u8, u8);

#[derive(Clone, Debug, Eq, PartialEq)]
pub(crate) enum Source {
    Reserved,
    Shortcut(String),
    Possible(String),
    Configured(String),
    Unknown,
}

pub(crate) fn diagnose(keys: &[Key], cancelled: &AtomicBool) -> HashMap<Key, Source> {
    let mut result: HashMap<_, _> = keys.iter().map(|&key| (key, Source::Unknown)).collect();
    #[cfg(windows)]
    win::collect(&mut result, cancelled);
    result
}

#[cfg(windows)]
mod win {
    use super::*;
    use std::{
        collections::HashSet,
        ffi::OsString,
        fs::{self, File},
        io::Read,
        os::windows::{
            ffi::OsStringExt,
            fs::{MetadataExt, OpenOptionsExt},
        },
        path::{Path, PathBuf},
    };
    use windows::{
        core::{Owned, GUID},
        Win32::{
            Storage::FileSystem::{
                FILE_ATTRIBUTE_OFFLINE, FILE_ATTRIBUTE_REPARSE_POINT, FILE_FLAG_OPEN_REPARSE_POINT,
            },
            System::{
                Com::CoTaskMemFree,
                Diagnostics::ToolHelp::{
                    CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W,
                    TH32CS_SNAPPROCESS,
                },
            },
            UI::Shell::{
                FOLDERID_CommonStartMenu, FOLDERID_Desktop, FOLDERID_PublicDesktop,
                FOLDERID_RoamingAppData, FOLDERID_StartMenu, SHGetKnownFolderPath,
                KF_FLAG_DONT_VERIFY,
            },
        },
    };

    const ALT: u8 = 1;
    const CTRL: u8 = 2;
    const SHIFT: u8 = 4;
    const WIN: u8 = 8;
    const TAB: u8 = 9;
    const ESC: u8 = 27;
    const F1: u8 = 112;
    const PRINT_SCREEN: u8 = 44;

    // A Windows modifier alone is insufficient evidence. Alt+Space is commonly
    // registered by launchers, and Alt+F4 is also handled by individual windows.
    fn reserved((vk, mods): Key) -> bool {
        match mods {
            0 => vk == F1 + 11, // F12 is reserved for the debugger.
            ALT => matches!(vk, TAB | ESC),
            CTRL => vk == ESC,
            WIN => matches!(
                vk,
                TAB | b' ' | b'D' | b'E' | b'I' | b'L' | b'R' | b'V' | b'X' | 37..=40
            ),
            m if m == ALT | SHIFT => matches!(vk, TAB | ESC),
            m if m == CTRL | SHIFT => vk == ESC,
            m if m == CTRL | ALT => matches!(vk, TAB | 46), // Task switcher, secure attention
            m if m == WIN | SHIFT => vk == b'S',
            m if m == WIN | CTRL => matches!(vk, b'D' | 37 | 39 | 115),
            _ => false,
        }
    }

    fn known_folder(id: &GUID) -> Option<PathBuf> {
        // The shell returns a task-allocated NUL-terminated path. Preserve UTF-16.
        unsafe {
            let raw = SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, None).ok()?;
            let path = OsString::from_wide(raw.as_wide());
            CoTaskMemFree(Some(raw.0.cast()));
            Some(path.into())
        }
    }

    fn processes() -> HashSet<String> {
        let mut names = HashSet::new();
        // ToolHelp provides the executable basename without opening any process.
        unsafe {
            let Ok(handle) = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) else {
                return names;
            };
            let snapshot = Owned::new(handle);
            let mut entry = PROCESSENTRY32W {
                dwSize: std::mem::size_of::<PROCESSENTRY32W>() as u32,
                ..Default::default()
            };
            let mut status = Process32FirstW(*snapshot, &mut entry);
            while status.is_ok() {
                let name = &entry.szExeFile;
                let end = name.iter().position(|&c| c == 0).unwrap_or(name.len());
                names.insert(String::from_utf16_lossy(&name[..end]).to_ascii_lowercase());
                status = Process32NextW(*snapshot, &mut entry);
            }
        }
        names
    }

    fn regular(meta: &fs::Metadata) -> bool {
        meta.file_attributes() & (FILE_ATTRIBUTE_REPARSE_POINT.0 | FILE_ATTRIBUTE_OFFLINE.0) == 0
    }

    // Walk from the filesystem root so an intermediate junction in a known
    // folder or user-selected profile path cannot redirect the scan.
    fn plain_path(path: &Path) -> bool {
        if !path.is_absolute() {
            return false;
        }
        let mut current = PathBuf::new();
        for part in path.components() {
            current.push(part);
            if current.is_absolute() && !current.symlink_metadata().is_ok_and(|m| regular(&m)) {
                return false;
            }
        }
        true
    }

    fn open_file(path: &Path) -> Option<File> {
        let file = File::options()
            .read(true)
            .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0)
            .open(path)
            .ok()?;
        let meta = file.metadata().ok()?;
        (meta.is_file() && regular(&meta)).then_some(file)
    }

    // [MS-SHLLINK] 2.1 ShellLinkHeader, 2.1.3 HotKeyFlags. Only read the
    // fixed header. Never ask the shell to load, resolve or launch the link.
    const LINK_PREFIX: [u8; 20] = [
        0x4c, 0, 0, 0, 1, 0x14, 2, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46,
    ];

    fn link_key(path: &Path) -> Option<Key> {
        let mut header = [0; 0x4c];
        open_file(path)?.read_exact(&mut header).ok()?;
        let (vk, flags) = (header[0x40], header[0x41]);
        if !header.starts_with(&LINK_PREFIX) || vk == 0 || flags & !7 != 0 {
            return None;
        }
        // HOTKEYF_SHIFT and HOTKEYF_ALT are swapped relative to RegisterHotKey.
        Some((vk, (flags & 1) << 2 | (flags & 2) | (flags & 4) >> 2))
    }

    fn needs_links(result: &HashMap<Key, Source>) -> bool {
        // Shell Link cannot express Win or the host's double-tap gestures.
        result.iter().any(|(&(vk, mods), source)| {
            *source == Source::Unknown && !matches!(vk, 0 | 16..=18 | 91) && mods < WIN
        })
    }

    fn scan(
        root: PathBuf,
        result: &mut HashMap<Key, Source>,
        max_depth: usize,
        cancelled: &AtomicBool,
    ) {
        if !plain_path(&root) {
            return;
        }
        // Per known folder. Keep large or redirected trees from monopolizing a worker.
        let mut budget = 16_384;
        let mut pending = vec![(root, 0)];
        while let Some((dir, depth)) = pending.pop() {
            if cancelled.load(Ordering::Relaxed) {
                return;
            }
            let Ok(entries) = fs::read_dir(dir) else {
                continue;
            };
            for entry in entries.flatten() {
                if budget == 0 || cancelled.load(Ordering::Relaxed) {
                    return;
                }
                budget -= 1;
                // DirEntry::metadata on Windows uses directory enumeration data
                // and does not follow symlinks, junctions or cloud placeholders.
                let Ok(meta) = entry.metadata() else { continue };
                if !regular(&meta) {
                    continue;
                }
                let path = entry.path();
                if meta.is_dir() {
                    if depth < max_depth {
                        pending.push((path, depth + 1));
                    }
                } else if path
                    .extension()
                    .is_some_and(|ext| ext.eq_ignore_ascii_case("lnk"))
                {
                    if let Some(slot @ Source::Unknown) =
                        link_key(&path).and_then(|k| result.get_mut(&k))
                    {
                        *slot = Source::Shortcut(entry.file_name().to_string_lossy().into_owned());
                        if !needs_links(result) {
                            return;
                        }
                    }
                }
            }
        }
    }

    // Exact process basenames and commonly shipped global bindings only.
    // Several running apps can share a default. Keep all candidates in stable order.
    type App = (&'static str, &'static [&'static str], &'static [Key]);
    const APPS: &[App] = &[
        (
            "微信",
            &["wechat.exe", "weixin.exe"],
            &[(b'A', ALT), (b'Z', ALT)],
        ),
        ("QQ", &["qq.exe"], &[(b'A', CTRL | ALT), (b'Z', CTRL | ALT)]),
        (
            "TIM",
            &["tim.exe"],
            &[(b'A', CTRL | ALT), (b'Z', CTRL | ALT)],
        ),
        ("钉钉", &["dingtalk.exe"], &[(b'A', CTRL | SHIFT)]),
        ("飞书", &["feishu.exe", "lark.exe"], &[(b'A', CTRL | SHIFT)]),
        (
            "企业微信",
            &["wxwork.exe"],
            &[(b'A', ALT | SHIFT), (b'Z', ALT | SHIFT)],
        ),
        (
            "Snipaste",
            &["snipaste.exe"],
            &[(F1, 0), (F1 + 2, 0), (F1 + 2, SHIFT)],
        ),
        ("PixPin", &["pixpin.exe"], &[(b'1', CTRL), (b'2', CTRL)]),
        (
            "ShareX",
            &["sharex.exe"],
            &[
                (PRINT_SCREEN, 0),
                (PRINT_SCREEN, CTRL),
                (PRINT_SCREEN, ALT),
                (PRINT_SCREEN, SHIFT),
            ],
        ),
        (
            "PowerToys Run",
            &["powertoys.powerlauncher.exe", "powertoys.exe"],
            &[(b' ', ALT)],
        ),
        (
            "PowerToys",
            &["powertoys.colorpickerui.exe", "powertoys.exe"],
            &[(b'C', WIN | SHIFT)],
        ),
        (
            "PowerToys",
            &["powertoys.alwaysontop.exe", "powertoys.exe"],
            &[(b'T', WIN | CTRL)],
        ),
        (
            "PowerToys",
            &["powertoys.fancyzones.exe", "powertoys.exe"],
            &[(192, WIN | SHIFT)],
        ),
        ("Listary", &["listary.exe"], &[(17, 0)]), // double Ctrl in hotkeys::binding
        ("uTools", &["utools.exe"], &[(b' ', ALT)]),
        (
            "NVIDIA",
            &["nvidia overlay.exe", "nvidia share.exe"],
            &[(b'Z', ALT), (F1 + 8, ALT), (F1 + 9, ALT | SHIFT)],
        ),
        (
            "AMD Radeon",
            &["radeonsoftware.exe"],
            &[(b'R', ALT), (b'L', CTRL | SHIFT), (b'O', CTRL | SHIFT)],
        ),
        (
            "网易云音乐",
            &["cloudmusic.exe"],
            &[(37, CTRL | ALT), (39, CTRL | ALT)],
        ),
    ];

    // A matching local configuration is stronger evidence than a common
    // default. Neither establishes which process owns the registration.
    fn suggest(result: &mut HashMap<Key, Source>, key: Key, label: &str, configured: bool) {
        let Some(slot) = result.get_mut(&key) else {
            return;
        };
        let names = match slot {
            Source::Unknown => {
                *slot = if configured {
                    Source::Configured(label.into())
                } else {
                    Source::Possible(label.into())
                };
                return;
            }
            Source::Possible(_) if configured => {
                *slot = Source::Configured(label.into());
                return;
            }
            Source::Possible(names) => names,
            Source::Configured(names) if configured => names,
            _ => return,
        };
        if !names.split(" / ").any(|n| n == label) {
            names.push_str(" / ");
            names.push_str(label);
        }
    }

    fn match_apps(result: &mut HashMap<Key, Source>, names: &HashSet<String>) {
        for &(label, exes, keys) in APPS {
            if exes.iter().any(|&exe| names.contains(exe)) {
                for &key in keys {
                    suggest(result, key, label, false);
                }
            }
        }
    }

    // Everything and OBS have no reliable default global bindings. Only inspect
    // their standard per-user settings if the matching process is running.
    fn ini(path: &Path) -> Option<String> {
        if !plain_path(path) {
            return None;
        }
        let mut text = String::new();
        const LIMIT: u64 = 1024 * 1024;
        open_file(path)?
            .take(LIMIT + 1)
            .read_to_string(&mut text)
            .ok()?;
        (text.len() <= LIMIT as usize).then_some(text)
    }

    fn section<'a>(text: &'a str, header: &str) -> impl Iterator<Item = (&'a str, &'a str)> {
        let mut lines = text.trim_start_matches('\u{feff}').lines().map(str::trim);
        lines.find(|line| line.eq_ignore_ascii_case(header));
        lines
            .take_while(|line| !line.starts_with('['))
            .filter_map(|line| {
                let (name, value) = line.split_once('=')?;
                Some((name.trim(), value.trim()))
            })
    }

    fn everything(result: &mut HashMap<Key, Source>, appdata: &Path) {
        for file in ["Everything.ini", "Everything-1.5a.ini"] {
            let Some(text) = ini(&appdata.join("Everything").join(file)) else {
                continue;
            };
            for (name, value) in section(&text, "[Everything]") {
                if !matches!(
                    name,
                    "new_window_key" | "show_window_key" | "toggle_window_key"
                ) {
                    continue;
                }
                let Ok(code) = value.parse::<u16>() else {
                    continue;
                };
                // voidtools INI hotkey code uses Control=1 and Alt=2.
                let [vk, flags] = code.to_le_bytes();
                if vk != 0 && flags < 16 {
                    let mods = (flags & 1) << 1 | (flags & 2) >> 1 | (flags & 12);
                    suggest(result, (vk, mods), "Everything", true);
                }
            }
        }
    }

    fn obs_key(binding: &serde_json::Value) -> Option<Key> {
        let name = binding.get("key")?.as_str()?.strip_prefix("OBS_KEY_")?;
        let vk = match name.as_bytes() {
            [key @ (b'A'..=b'Z' | b'0'..=b'9')] => *key,
            b"SPACE" => b' ',
            b"TAB" => TAB,
            b"LEFT" => 37,
            b"UP" => 38,
            b"RIGHT" => 39,
            b"DOWN" => 40,
            _ => {
                let n = name.strip_prefix('F')?.parse::<u8>().ok()?;
                if !(1..=24).contains(&n) {
                    return None;
                }
                F1 + n - 1
            }
        };
        let mut mods = 0;
        for (field, flag) in [
            ("alt", ALT),
            ("control", CTRL),
            ("shift", SHIFT),
            ("command", WIN),
        ] {
            if let Some(value) = binding.get(field) {
                if value.as_bool()? {
                    mods |= flag;
                }
            }
        }
        Some((vk, mods))
    }

    fn obs(result: &mut HashMap<Key, Source>, appdata: &Path) {
        let dir = appdata.join("obs-studio");
        let Some(user) = ini(&dir.join("user.ini")).or_else(|| ini(&dir.join("global.ini"))) else {
            return;
        };
        let Some((_, profile)) = section(&user, "[Basic]").find(|&(k, _)| k == "ProfileDir") else {
            return;
        };
        // Never interpret an INI value as a path, device or alternate stream.
        if profile.is_empty() || profile.contains(['/', '\\', ':']) || profile.ends_with(['.', ' '])
        {
            return;
        }
        let Some(text) = ini(&dir.join("basic/profiles").join(profile).join("basic.ini")) else {
            return;
        };
        for (name, value) in section(&text, "[Hotkeys]") {
            if !name.starts_with("OBSBasic.") {
                continue;
            }
            let Ok(json) = serde_json::from_str::<serde_json::Value>(value) else {
                continue;
            };
            if let Some(bindings) = json["bindings"].as_array() {
                for key in bindings.iter().filter_map(obs_key) {
                    suggest(result, key, "OBS Studio", true);
                }
            }
        }
    }

    pub(super) fn collect(result: &mut HashMap<Key, Source>, cancelled: &AtomicBool) {
        for (&key, source) in result.iter_mut() {
            if reserved(key) {
                *source = Source::Reserved;
            }
        }
        for (id, depth) in [
            (FOLDERID_Desktop, 0),
            (FOLDERID_PublicDesktop, 0),
            (FOLDERID_StartMenu, 12),
            (FOLDERID_CommonStartMenu, 12),
        ] {
            if cancelled.load(Ordering::Relaxed) {
                return;
            }
            if !needs_links(result) {
                break;
            }
            if let Some(root) = known_folder(&id) {
                scan(root, result, depth, cancelled);
            }
        }
        if cancelled.load(Ordering::Relaxed) || !result.values().any(|s| *s == Source::Unknown) {
            return;
        }
        let names = processes();
        match_apps(result, &names);
        let has_everything = names.contains("everything.exe") || names.contains("everything64.exe");
        let has_obs = names.contains("obs64.exe") || names.contains("obs32.exe");
        if has_everything || has_obs {
            if let Some(dir) = known_folder(&FOLDERID_RoamingAppData) {
                if has_everything {
                    everything(result, &dir);
                }
                if has_obs {
                    obs(result, &dir);
                }
            }
        }
    }

    #[cfg(test)]
    mod tests {
        use super::*;

        struct Fixture(PathBuf);
        impl Fixture {
            fn new(name: &str) -> Self {
                let base = Path::new(env!("CARGO_MANIFEST_DIR"))
                    .join("../../../../.build/conflicts/sources");
                fs::create_dir_all(&base).unwrap();
                let path = base.join(format!("{name}-{}", std::process::id()));
                fs::create_dir(&path).unwrap();
                Self(path)
            }
        }

        impl Drop for Fixture {
            fn drop(&mut self) {
                fs::remove_dir_all(&self.0).unwrap();
            }
        }

        #[test]
        fn actual_process_snapshot_includes_this_test_binary() {
            let exe = std::env::current_exe().unwrap();
            let name = exe
                .file_name()
                .unwrap()
                .to_string_lossy()
                .to_ascii_lowercase();
            assert!(processes().contains(&name));
        }

        #[test]
        fn reservations_are_exact_and_unknown_keys_stay_in_the_batch() {
            assert!(diagnose(&[], &AtomicBool::new(false)).is_empty());
            let batch = diagnose(
                &[(b'D', WIN), (TAB, ALT), (TAB, ALT), (0, 0)],
                &AtomicBool::new(false),
            );
            assert_eq!(batch.len(), 3);
            assert_eq!(batch[&(TAB, ALT)], Source::Reserved);
            assert_eq!(batch[&(b'D', WIN)], Source::Reserved);
            assert_eq!(batch[&(0, 0)], Source::Unknown);
            for key in [
                (b' ', ALT),
                (b'D', WIN | SHIFT),
                (b'A', CTRL | ALT),
                (F1, 0),
                (b'C', WIN | SHIFT),
            ] {
                assert!(!reserved(key));
            }
        }

        #[test]
        fn recursive_link_scan_checks_header_and_converts_hotkey_flags() {
            let root = Fixture::new("links");
            let subdir = root.0.join("菜单/应用");
            fs::create_dir_all(&subdir).unwrap();
            // Independent minimal Shell Link with Unicode relative path to an
            // absent target and a TerminalBlock. Shell resolution would fail.
            let mut link = vec![0u8; 76];
            link[..20].copy_from_slice(&[
                76, 0, 0, 0, 1, 20, 2, 0, 0, 0, 0, 0, 192, 0, 0, 0, 0, 0, 0, 70,
            ]);
            link[20] = 0x88;
            link[60] = 1;
            let target: Vec<_> = "missing.exe".encode_utf16().collect();
            link.extend_from_slice(&(target.len() as u16).to_le_bytes());
            link.extend(target.into_iter().flat_map(u16::to_le_bytes));
            link.extend_from_slice(&[0; 4]);
            link[64..66].copy_from_slice(&[b'A', 6]);
            let path = subdir.join("测试.LnK");
            fs::write(&path, &link).unwrap();
            link[64..66].copy_from_slice(&[b'X', 3]);
            fs::write(root.0.join("second.lnk"), &link).unwrap();
            link[64..66].copy_from_slice(&[b'Y', 4]);
            fs::write(subdir.join("wrong.txt"), &link).unwrap();
            fs::write(subdir.join("truncated.lnk"), &link[..66]).unwrap();
            link[4] = 0;
            fs::write(subdir.join("bad-id.lnk"), &link).unwrap();
            link[4] = 1;
            link[65] = 8;
            fs::write(subdir.join("bad-flags.lnk"), &link).unwrap();

            let mut found = HashMap::from([
                ((b'A', CTRL | ALT), Source::Unknown),
                ((b'X', CTRL | SHIFT), Source::Unknown),
                ((b'Y', ALT), Source::Unknown),
                ((b'Y', WIN), Source::Unknown),
            ]);
            scan(root.0.clone(), &mut found, 12, &AtomicBool::new(true));
            assert!(found.values().all(|s| *s == Source::Unknown));
            scan(root.0.clone(), &mut found, 0, &AtomicBool::new(false));
            assert_eq!(found[&(b'A', 3)], Source::Unknown);
            scan(root.0.clone(), &mut found, 12, &AtomicBool::new(false));
            match_apps(&mut found, &HashSet::from(["qq.exe".into()]));
            assert_eq!(found[&(b'A', 3)], Source::Shortcut("测试.LnK".into()));
            assert_eq!(found[&(b'X', 6)], Source::Shortcut("second.lnk".into()));
            assert_eq!(found[&(b'Y', ALT)], Source::Unknown);
            assert_eq!(found[&(b'Y', WIN)], Source::Unknown);
            assert_eq!(link_key(&path), Some((b'A', 3)));
        }

        #[test]
        fn reparse_points_do_not_expose_links_outside_the_scan() {
            use std::os::windows::fs::{symlink_dir, symlink_file};
            let root = Fixture::new("reparse");
            let desktop = root.0.join("Desktop");
            let other = root.0.join("Elsewhere");
            fs::create_dir(&desktop).unwrap();
            fs::create_dir(&other).unwrap();
            let path = other.join("hidden.lnk");
            let mut header = [0; 76];
            header[..20].copy_from_slice(&LINK_PREFIX);
            header[64..66].copy_from_slice(&[b'A', 6]);
            fs::write(&path, header).unwrap();
            let alias = desktop.join("alias");
            match symlink_dir(&other, &alias) {
                // Some Windows test accounts lack SeCreateSymbolicLinkPrivilege.
                Err(err) if err.raw_os_error() == Some(1314) => return,
                result => result.unwrap(),
            }
            symlink_file(&path, desktop.join("alias.lnk")).unwrap();
            let key = (b'A', CTRL | ALT);
            let mut found = HashMap::from([(key, Source::Unknown)]);
            scan(desktop, &mut found, 12, &AtomicBool::new(false));
            scan(alias, &mut found, 12, &AtomicBool::new(false));
            assert_eq!(found[&key], Source::Unknown);
            scan(other, &mut found, 12, &AtomicBool::new(false));
            assert_eq!(found[&key], Source::Shortcut("hidden.lnk".into()));
        }

        #[test]
        fn exact_process_and_key_pairs_only_contribute_possible_sources() {
            let names = [
                "weixin.exe",
                "wechat.exe",
                "qq.exe",
                "tim.exe",
                "mysnipaste.exe",
                "obs64.exe",
                "everything.exe",
                "utools.exe",
                "powertoys.exe",
            ];
            let mut found = [
                (b'A', 1),
                (b'A', 3),
                (b'A', 7),
                (b' ', 1),
                (F1, 0),
                (F1 + 8, 0),
            ]
            .into_iter()
            .map(|key| (key, Source::Unknown))
            .collect();
            match_apps(&mut found, &names.map(String::from).into_iter().collect());
            assert_eq!(found[&(b'A', 1)], Source::Possible("微信".into()));
            assert_eq!(found[&(b'A', 3)], Source::Possible("QQ / TIM".into()));
            assert_eq!(
                found[&(b' ', 1)],
                Source::Possible("PowerToys Run / uTools".into())
            );
            assert_eq!(found[&(b'A', 7)], Source::Unknown);
            assert_eq!(found[&(F1, 0)], Source::Unknown);
            assert_eq!(found[&(F1 + 8, 0)], Source::Unknown);
        }

        #[test]
        fn configurable_apps_require_exact_bindings_in_the_expected_sections() {
            let root = Fixture::new("profiles");
            let dir = root.0.join("obs-studio");
            let profile = dir.join("basic/profiles/测试");
            fs::create_dir_all(&profile).unwrap();
            fs::write(dir.join("user.ini"), "[Basic]\nProfileDir=测试\n").unwrap();
            fs::write(
                profile.join("basic.ini"),
                r#"[Hotkeys]
OBSBasic.StartRecording={"bindings":[{"key":"OBS_KEY_F9","control":true,"shift":true}]}
OBSBasic.StopRecording=invalid
[Other]
OBSBasic.StartRecording={"bindings":[{"key":"OBS_KEY_F9"}]}"#,
            )
            .unwrap();
            fs::create_dir(root.0.join("Everything")).unwrap();
            fs::write(
                root.0.join("Everything/Everything.ini"),
                "\u{feff}[Everything]\r\ntoggle_window_key=325\r\nshow_window_key=0\r\n",
            )
            .unwrap();
            let mut found = [(b'E', CTRL), (b'E', ALT), (120, 6), (120, 0)]
                .into_iter()
                .map(|key| (key, Source::Unknown))
                .collect();
            everything(&mut found, &root.0);
            obs(&mut found, &root.0);
            assert_eq!(
                found[&(b'E', CTRL)],
                Source::Configured("Everything".into())
            );
            assert_eq!(found[&(b'E', ALT)], Source::Unknown);
            assert_eq!(found[&(120, 6)], Source::Configured("OBS Studio".into()));
            assert_eq!(found[&(120, 0)], Source::Unknown);
        }
    }
}
