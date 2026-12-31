// Purpose: Verify portable hotkey repair and host report validation.
// Entry: cargo test hotkey_store_tests.
// Scope: Temporary JSON, INI and effective host reports.
// Ownership: Test-local settings directories.
// Thread: Isolated Rust test threads.
// Failure: Reject stale reports, invalid edits and lost user preferences.

// Exercise the same settings, runtime and host files as a portable installation.
use super::*;
use crate::hotkeys::AUDIO;
use std::fs;
use std::sync::atomic::{AtomicU64, Ordering};

fn with_store(test: impl FnOnce(&SettingsStore)) {
    static NEXT: AtomicU64 = AtomicU64::new(0);
    let dir = crate::test_temp_dir().join(format!(
        "hotkey-store-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    fs::create_dir(&dir).unwrap();
    let store = SettingsStore::from_data_dir(dir.clone(), true);
    store.save(&SettingsSnapshot::default()).unwrap();
    test(&store);
    fs::remove_dir_all(dir).unwrap();
}

#[test]
fn only_explicit_current_conflicts_are_reported_and_never_saved() {
    with_store(|store| {
        let path = store.data_dir.join("hotkeys.effective.json");
        let report = br#"{
            "ocr":[], "@conflict:ocr":["x"," alt "],
            "clipboard":[], "pin":["F3"], "@conflict:pin":["F3"],
            "color_picker":["Ctrl","Alt","Shift","C"],
            "@conflict:color_picker":["Ctrl","Alt","Shift","C"],
            "@conflict:unknown":["Alt","X"], "@conflict:launcher":[],
            "@conflict:dialog_jump.reverse":["Shift","G","Ctrl"]
        }"#;
        fs::write(&path, report).unwrap();
        let mut settings = store.load();
        assert_eq!(settings.external_conflicts(), [REVERSE, "ocr"]);
        assert!(settings.shortcut_for("@conflict:ocr").is_empty());
        assert!(settings.shortcut_for("ocr").is_empty());
        assert_eq!(settings.shortcut_for("pin"), ["F3"]);
        assert_eq!(
            settings.shortcut_for("color_picker"),
            ["Ctrl", "Alt", "Shift", "C"]
        );
        store.save(&settings).unwrap();
        assert_eq!(fs::read(&path).unwrap(), report);
        for name in ["settings.json", "runtime_settings.json", "hotkeys.ini"] {
            let text = fs::read_to_string(store.data_dir.join(name)).unwrap();
            assert!(!text.contains("@conflict:") && !text.contains("conflicted_requests"));
        }
        store.apply_hotkeys(&mut settings, br#"{"ocr":[],"pin":["F3"]}"#);
        assert!(settings.external_conflicts().is_empty());
        assert_eq!(settings.shortcut_for("pin"), ["F3"]);
        store.reload_hotkeys(&mut settings);
        fs::write(path, b"{").unwrap();
        store.reload_hotkeys(&mut settings);
        assert!(settings.external_conflicts().is_empty());
    });
}

#[test]
fn crossed_events_must_match_both_disk_and_current_intent() {
    with_store(|store| {
        let old = br#"{"ocr":[],"@conflict:ocr":["Alt","X"]}"#;
        let new = br#"{"ocr":[],"@conflict:ocr":["Ctrl","Q"]}"#;
        let mut settings = store.load();
        store.apply_hotkeys(&mut settings, old);
        assert_eq!(settings.external_conflicts(), ["ocr"]);
        settings.set_shortcut("ocr", vec!["Ctrl".into(), "Q".into()]);
        assert!(settings.external_conflicts().is_empty());
        store.apply_hotkeys(&mut settings, new);
        assert!(settings.external_conflicts().is_empty());
        store.save(&settings).unwrap();
        store.apply_hotkeys(&mut settings, old);
        assert!(settings.external_conflicts().is_empty());
        store.apply_hotkeys(&mut settings, new);
        store.apply_hotkeys(&mut settings, br#"{"ocr":["Alt","X"]}"#);
        assert_eq!(settings.external_conflicts(), ["ocr"]);
        store.apply_hotkeys(&mut settings, br#"{"ocr":["Ctrl","Q"]}"#);
        store.apply_hotkeys(&mut settings, old);
        assert!(settings.external_conflicts().is_empty());
        assert_eq!(settings.shortcut_for("ocr"), ["Ctrl", "Q"]);
        fs::write(
            store.data_dir.join("hotkeys.ini"),
            "[ocr]\nenabled=0\nkey=81\nmods=2\n",
        )
        .unwrap();
        store.apply_hotkeys(&mut settings, new);
        assert!(settings.external_conflicts().is_empty());
        assert!(settings.shortcut_for("ocr").is_empty());
    });
}

#[test]
fn fallback_and_runtime_disabled_slots_cannot_claim_conflicts() {
    with_store(|store| {
        let mut settings = store.load();
        let mut runtime: serde_json::Value =
            serde_json::from_slice(&fs::read(store.runtime_settings_path()).unwrap()).unwrap();
        runtime["enabled_tools"]["ocr"] = false.into();
        runtime["enabled_tools"]["audio_clean_paste"] = false.into();
        fs::write(
            store.runtime_settings_path(),
            serde_json::to_vec(&runtime).unwrap(),
        )
        .unwrap();
        store.apply_hotkeys(
            &mut settings,
            br#"{
            "@conflict:ocr":["Alt","X"],
            "@conflict:audio_clean_paste.audio":["Alt","Ctrl","M"],
            "@conflict:color_picker":["Ctrl","Alt","Shift","C"]
        }"#,
        );
        assert!(settings.external_conflicts().is_empty());
        store.apply_hotkeys(
            &mut settings,
            br#"{"@conflict:color_picker":["Shift","Win","C"]}"#,
        );
        assert_eq!(settings.external_conflicts(), ["color_picker"]);
    });
}

#[test]
fn clearing_and_restoring_slots_keeps_parent_tools_independent() {
    with_store(|store| {
        let mut settings = store.load();
        let report = br#"{"@conflict:audio_clean_paste.audio":["Ctrl","Alt","M"],
            "@conflict:dialog_jump.reverse":["Shift","Ctrl","G"]}"#;
        store
            .save_edit(&mut settings, |s| {
                s.set_shortcut("dialog_jump", vec![]);
                s.set_shortcut("audio_clean_paste", vec![]);
            })
            .unwrap();
        store.apply_hotkeys(&mut settings, report);
        assert_eq!(settings.external_conflicts(), [AUDIO, REVERSE]);
        store
            .save_edit(&mut settings, |s| {
                for name in ["ocr", REVERSE, AUDIO] {
                    s.set_shortcut(name, vec![]);
                }
            })
            .unwrap();
        assert!(settings.external_conflicts().is_empty());
        let mut settings = store.load();
        for name in ["ocr", REVERSE, AUDIO] {
            assert!(settings.intended_shortcut_for(name).is_empty());
        }
        for tool in ["ocr", "dialog_jump", "audio_clean_paste"] {
            assert!(settings.tool_enabled(tool));
        }
        store
            .save_edit(&mut settings, |s| {
                s.enabled_tools.insert("dialog_jump".into(), false);
                s.reset_default_hotkeys();
            })
            .unwrap();
        let mut settings = store.load();
        for name in ["ocr", REVERSE, AUDIO] {
            assert_eq!(
                settings.intended_shortcut_for(name),
                SettingsSnapshot::default().intended_shortcut_for(name)
            );
        }
        assert!(!settings.tool_enabled("dialog_jump"));
        assert!(settings.tool_enabled(REVERSE));
        assert!(settings.shortcut_enabled(AUDIO));
        store.apply_hotkeys(&mut settings, report);
        assert_eq!(settings.external_conflicts(), [AUDIO]);
        settings
            .enabled_tools
            .insert("audio_clean_paste".into(), false);
        assert!(settings.external_conflicts().is_empty());
    });
}

#[test]
fn repairs_are_strict_subsets_of_saved_conflicts() {
    with_store(|store| {
        let ini = store.data_dir.join("hotkeys.ini");
        fs::write(
            &ini,
            concat!(
                "[pin]\nenabled=1\nkey=112\nmods=0\n",
                "[ocr]\nkey=112\nmods=0\n",
                "[clipboard]\nkey=71\nmods=6\n",
                "[foreign]\nvalue=keep\n",
            ),
        )
        .unwrap();
        let mut settings = store.load();
        let groups = settings.detect_hotkey_conflicts();
        assert_eq!(groups.len(), 2);
        assert!(groups.iter().any(|g| g.tool_keys == ["ocr", "pin", "snip"]));
        assert!(groups.iter().any(|g| g.tool_keys == ["clipboard", REVERSE]));
        let files = || {
            [&store.config_path, &store.runtime_settings_path(), &ini]
                .map(|path| fs::read(path).unwrap())
        };
        let before = files();
        assert!(store.save(&settings).is_err());
        assert!(store
            .save_edit(&mut settings, |s| s.awake_minutes = 200)
            .is_err());
        assert!(store
            .save_edit(&mut settings, |s| {
                s.set_shortcut("ocr", vec![]);
                s.set_shortcut("clipboard", vec![]);
                s.set_shortcut("launcher", vec!["f01".into()]);
            })
            .is_err());
        assert!(store
            .save_edit(&mut settings, |s| {
                s.set_shortcut("ocr", vec!["Win".into(), "L".into()]);
            })
            .is_err());
        assert_eq!(files(), before);
        assert_eq!(settings.detect_hotkey_conflicts(), groups);
        let mut stale = settings.clone();
        for (name, count) in [("ocr", 2), ("pin", 1), ("clipboard", 0)] {
            assert!(store
                .save_edit(&mut settings, |s| s.set_shortcut(name, vec![]))
                .unwrap());
            settings = store.load();
            assert!(settings.tool_enabled(name));
            assert!(settings.intended_shortcut_for(name).is_empty());
            assert_eq!(settings.detect_hotkey_conflicts().len(), count);
        }
        assert!(fs::read_to_string(&ini).unwrap().contains("value=keep"));
        let repaired = files();
        assert!(store
            .save_edit(&mut stale, |s| s.set_shortcut("ocr", vec![]))
            .is_err());
        assert_eq!(files(), repaired);
        store.save(&settings).unwrap();
        settings.set_shortcut("pin", vec!["f01".into()]);
        assert_eq!(settings.detect_hotkey_conflicts()[0].normalized, "f1");
        assert!(store.save(&settings).is_err());
    });
}

#[test]
fn ini_and_disk_acknowledgements_follow_host_parsing_and_ignore_old_chords() {
    with_store(|store| {
        fs::write(
            store.data_dir.join("hotkeys.ini"),
            "\u{feff}[clipboard] ; custom\nkey=\"0x7A\"\nkey=86\n[ocr]\nenabled=0\n",
        )
        .unwrap();
        let mut settings = store.load();
        assert_eq!(settings.intended_shortcut_for("clipboard"), ["F11"]);
        assert!(settings.tool_enabled("ocr"));
        assert!(settings.intended_shortcut_for("ocr").is_empty());
        let path = store.data_dir.join("hotkeys.effective.json");
        let old = br#"{"clipboard":[],"@conflict:clipboard":["Alt","V"]}"#;
        fs::write(&path, old).unwrap();
        assert!(!store.reload_hotkeys(&mut settings));
        assert!(store.apply_hotkeys(
            &mut settings,
            br#"{"clipboard":[],"@conflict:clipboard":["F11"]}"#
        ));
        assert!(!store.reload_hotkeys(&mut settings));
        assert_eq!(settings.external_conflicts(), ["clipboard"]);
        fs::write(path, br#"{"clipboard":["F11"]}"#).unwrap();
        assert!(store.reload_hotkeys(&mut settings));
        assert!(settings.external_conflicts().is_empty());
        assert_eq!(settings.shortcut_for("clipboard"), ["F11"]);
    });
}
