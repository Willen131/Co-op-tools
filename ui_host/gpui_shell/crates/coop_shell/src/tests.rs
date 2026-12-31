// Purpose: Unit tests for N-03: 4 themes, 32-key tool-map, 16 locales, IPC v1, sandbox, conflicts.
// Entry: cargo test --manifest-path ui_host/gpui_shell/Cargo.toml
// Scope: Headless + portable sandbox verification without touching system registry/services/desktop.
// Ownership: L5 ui_host/gpui_shell test suite (N-03).
// Thread: Standard Rust test threads.
// Failure: Any regression in wire framing, 32 keys, 16 locales, icons, or conflict detection fails.

use std::io::Cursor;

use gpui_kit::{AssetSource, FontWeight};

use crate::assets::{coop_icon_path, CoopAssets, BRAND_BLUE_SVG_KEY, BRAND_SVG_KEY};
use crate::catalog::{
    featured_home_tools, filter_tools, find_tool_by_id, find_tool_by_key, loaded_tool_map,
    resolve_tool_icon, tools_for_module, ModulePageId, NAV_ITEMS, TOOL_CATALOG,
};
use crate::command_palette::{CommandPaletteState, PaletteAction};
use crate::i18n::{I18nCatalog, LOCALE_SPECS};
use crate::kernel_ipc::{
    decode_ack, encode, encode_frame_preview, exchange, KernelCommand, KernelIpcClient,
    KernelStatus,
};
use crate::primitives::{measure_keycap_row_width_px, measure_shortcut_button_min_width_px};
use crate::settings_store::{SettingsSnapshot, SettingsStore, StorageMode};
use crate::spring::{NavElasticIndicator, Spring1D};
use crate::theme::{ColorSchemeMode, CoopThemeTokens, IconTileTone, ThemeVariant};
use crate::typography::{
    TYPE_CARD_TITLE, TYPE_KEYCAP, TYPE_PAGE_TITLE, TYPE_SECTION, WEIGHT_HEADING_SEMIBOLD,
    WEIGHT_UI_REGULAR,
};

#[test]
fn orthogonal_dual_themes_match_design_tokens() {
    let clay_l = CoopThemeTokens::resolve(ThemeVariant::Clay, ColorSchemeMode::Light, false);
    let clay_d = CoopThemeTokens::resolve(ThemeVariant::Clay, ColorSchemeMode::Dark, false);
    let blue_l = CoopThemeTokens::resolve(ThemeVariant::Blue, ColorSchemeMode::Light, false);
    let blue_d = CoopThemeTokens::resolve(ThemeVariant::Blue, ColorSchemeMode::Dark, false);
    let sys_d = CoopThemeTokens::resolve(ThemeVariant::Clay, ColorSchemeMode::System, true);

    assert!(clay_l.use_colored_icon_tiles && !blue_l.use_colored_icon_tiles);
    assert_eq!(
        (
            clay_l.radius_card,
            clay_l.radius_control,
            clay_l.list_divider_inset
        ),
        (12.0, 6.0, 70.0)
    );
    assert_eq!(
        (
            blue_l.radius_card,
            blue_l.radius_control,
            blue_l.list_divider_inset
        ),
        (8.0, 4.0, 58.0)
    );
    assert!(clay_d.dark && blue_d.dark && sys_d.dark);
    assert_ne!(blue_d.switch_on_thumb, clay_d.switch_on_thumb);
    assert!(clay_l.icon_tile_colors(IconTileTone::Blue).bg.a > 0.5);
    assert_eq!(blue_l.icon_tile_colors(IconTileTone::Blue).bg.a, 0.0);
}

#[test]
fn canonical_32_tools_match_kernel_contract_and_tool_map() {
    assert_eq!(TOOL_CATALOG.len(), 32);
    let routes: Vec<_> = NAV_ITEMS.iter().map(|item| item.route.id()).collect();
    assert_eq!(routes, ["home", "capture", "search", "translate", "input", "window", "settings"]);
    for item in NAV_ITEMS {
        assert_eq!(crate::catalog::ShellRoute::from_arg(item.route.id()), item.route);
    }
    assert_eq!(featured_home_tools().len(), 2);

    let mut total_in_5_modules = 0usize;
    for mp in ModulePageId::all() {
        let count = tools_for_module(*mp).len();
        let expected = match mp {
            ModulePageId::Capture => 11,
            ModulePageId::Search => 6,
            ModulePageId::Translate => 2,
            ModulePageId::Input => 4,
            ModulePageId::Window => 9,
        };
        assert_eq!(count, expected, "module {:?}", mp);
        total_in_5_modules += count;
    }
    assert_eq!(total_in_5_modules, 32);

    let map = loaded_tool_map();
    assert_eq!(map.len(), 32, "tool-map.json must contain all 32 keys");

    let assets = CoopAssets::new();
    assert!(assets.load(BRAND_SVG_KEY).expect("clay brand").is_some());
    assert!(assets
        .load(BRAND_BLUE_SVG_KEY)
        .expect("blue brand")
        .is_some());

    for expected_id in 1..=32u16 {
        let tool = find_tool_by_id(expected_id).expect("contiguous 1..=32 ToolId");
        assert_eq!(find_tool_by_key(tool.key).unwrap().tool_id, expected_id);
        let slug = resolve_tool_icon(tool.key);
        let p = coop_icon_path(&slug);
        let bytes = assets
            .load(p.as_ref())
            .expect("svg load")
            .unwrap_or_else(|| panic!("missing svg for {} ({slug})", tool.key));
        assert!(String::from_utf8_lossy(&bytes).contains("<svg"));
    }
    for nav in NAV_ITEMS {
        let p = coop_icon_path(nav.icon);
        assert!(assets.load(p.as_ref()).expect("nav svg").is_some());
    }
}

#[test]
fn i18n_loads_all_16_locales_with_arabic_rtl_and_fallback() {
    assert_eq!(LOCALE_SPECS.len(), 16);
    let zh = I18nCatalog::load("zh");
    assert_eq!(
        zh.available_locale_count(),
        16,
        "all 16 locale files must load"
    );
    assert!(!zh.is_rtl());
    assert_eq!(zh.tr("coop.theme.clay", ""), "陶土暖橙");

    let en = I18nCatalog::load("en");
    assert!(!en.is_rtl());
    assert_eq!(en.tr("app.title", ""), "Co-op Tools");
    assert!(!en.tr("coop.featured.launch_main", "").is_empty());

    let ar = I18nCatalog::load("ar");
    assert!(ar.is_rtl());
    assert_eq!(ar.tr("app.title", ""), "Co-op Tools");

    let required = [
        "app.title",
        "nav.settings",
        "coop.theme.clay",
        "coop.theme.blue",
        "coop.theme.light",
        "coop.theme.dark",
        "coop.featured.launch_main",
        "coop.tools.color_picker",
        "coop.tools.port_process_killer",
        "coop.tools.awake_night_dimmer",
        "coop.tools.audio_clean_paste",
    ];
    let report = zh.verify_all_16_locales(&required);
    assert_eq!(report.len(), 16, "must verify all 16 locales");
    for (code, missing) in report {
        assert!(
            missing.is_empty(),
            "locale {code} missing keys: {missing:?}"
        );
    }
}

#[test]
fn kernel_ipc_wire_matches_sdk_and_never_fakes_success() {
    let mut buf = [0u8; 64];
    let cmd = KernelCommand::Summon {
        tool_id: 32,
        payload: "ok".to_string(),
    };
    assert_eq!(encode(123, &cmd, &mut buf), Some(22));
    assert_eq!(&buf[..22], b"COOP\x01\0\x01\0 \0\0\0{\0\0\0\x02\0\0\0ok");

    assert!(encode(0, &KernelCommand::Trim { level: 3 }, &mut buf).is_none());
    assert!(encode(0, &KernelCommand::Dismiss { tool_id: 33 }, &mut buf).is_none());
    assert!(encode(0, &KernelCommand::Power { state: 4 }, &mut buf).is_none());
    assert!(encode(
        1,
        &KernelCommand::Summon {
            tool_id: 1,
            payload: "a\0b".to_string()
        },
        &mut buf
    )
    .is_none());

    let ack = b"COOP\x01\0\0\x80\0\0\x03\0{\0\0\0\0\0\0\0";
    assert_eq!(decode_ack(123, ack), Some(KernelStatus::NotRegistered));
    assert_eq!(decode_ack(0, ack), None);

    // Loopback stream exchange test (zero OS side effects).
    struct MockPipe {
        written: Vec<u8>,
        reply: Cursor<Vec<u8>>,
    }
    impl std::io::Write for MockPipe {
        fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
            self.written.extend_from_slice(b);
            Ok(b.len())
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }
    impl std::io::Read for MockPipe {
        fn read(&mut self, b: &mut [u8]) -> std::io::Result<usize> {
            self.reply.read(b)
        }
    }
    let mut mock = MockPipe {
        written: Vec::new(),
        reply: Cursor::new(b"COOP\x01\0\0\x80\0\0\x00\0\x07\0\0\0\0\0\0\0".to_vec()),
    };
    let mut scratch = [0u8; 64];
    let st = exchange(
        &mut mock,
        7,
        &KernelCommand::Dismiss { tool_id: 7 },
        &mut scratch,
    )
    .expect("loopback exchange");
    assert_eq!(st, KernelStatus::Ok);
    assert_eq!(mock.written.len(), 20);

    let (preview_bytes, hex) = encode_frame_preview(1, &cmd).expect("frame preview");
    assert_eq!(preview_bytes.len(), 22);
    assert!(hex.starts_with("43 4F 4F 50"));

    // Non-existent pipe MUST return TransportError, never fake Ok.
    let client = KernelIpcClient::new(Some(r"\\.\pipe\CoopTools.NonExistent.N03Test".to_string()));
    let outcome = client.summon(1, "ping");
    assert!(
        !outcome.is_ok(),
        "disconnected pipe must never fake success"
    );
}

#[test]
fn all_auxiliary_windows_are_available_without_flags() {
    use crate::catalog::ShellRoute;
    use crate::views::AuxiliarySurfaceKind as Kind;

    for (name, kind) in [
        ("search", Kind::OmniSearch),
        ("ocr", Kind::Ocr),
        ("quicklook", Kind::QuickLook),
        ("tray", Kind::TrayBento),
        ("clipboard", Kind::ClipboardDrawer),
        ("superpanel", Kind::SuperPanel),
        ("todo", Kind::TodoWindow),
        ("translator", Kind::TranslatorWindow),
    ] {
        assert_eq!(Kind::parse(name), Some(kind));
        assert_eq!(kind.id(), name);
        assert!(kind.opener().is_some());
    }
    assert_eq!(Kind::parse("home"), None);
    assert_eq!(Kind::parse("unknown"), None);
    assert_eq!(
        ShellRoute::from_arg("search"),
        ShellRoute::Module(ModulePageId::Search)
    );
}

#[test]
fn rejected_hotkey_edits_leave_settings_saveable_and_allow_retry() {
    use crate::settings_store::SettingsEditError;

    let sandbox = fixture_root("coop-hotkey-retry");
    let store = SettingsStore::detect(Some(&sandbox));
    let mut current = SettingsSnapshot::default();
    current.enabled_tools.insert("clipboard".into(), false);
    store.save(&current).unwrap();
    let files = [
        store.config_path.clone(),
        store.data_dir.join("hotkeys.ini"),
        store.data_dir.join("runtime_settings.json"),
    ];
    let read_files = || files.each_ref().map(|path| std::fs::read(path).unwrap());
    let original = read_files();
    let save_shortcut = |snapshot: &mut SettingsSnapshot, keys: &[&str]| {
        store.save_edit(snapshot, |candidate| {
            candidate.set_shortcut("clipboard", keys.iter().map(|s| s.to_string()).collect());
            candidate.enabled_tools.insert("clipboard".into(), true);
        })
    };
    // Valid input alone, but equivalent to dialog_jump.reverse.
    assert!(matches!(
        save_shortcut(&mut current, &["Shift", "Ctrl", "G"]),
        Err(SettingsEditError::HotkeyConflict)
    ));
    assert_eq!(read_files(), original);
    assert_eq!(current.intended_shortcut_for("clipboard"), ["Alt", "V"]);
    assert!(!current.tool_enabled("clipboard"));
    assert!(current.detect_hotkey_conflicts().is_empty());

    current.awake_minutes = 120;
    store.save(&current).unwrap();
    assert_eq!(store.load().awake_minutes, 120);
    assert!(save_shortcut(&mut current, &["Ctrl", "Q"]).unwrap());
    assert!(current.tool_enabled("clipboard"));
    assert_eq!(store.load().intended_shortcut_for("clipboard"), ["Ctrl", "Q"]);

    // An inactive binding can also collide when its module is re-enabled.
    current.enabled_tools.insert("dialog_jump".into(), false);
    assert!(save_shortcut(&mut current, &["Ctrl", "G"]).unwrap());
    let before_enable = read_files();
    assert!(matches!(
        store.save_edit(&mut current, |candidate| {
            candidate.enabled_tools.insert("dialog_jump".into(), true);
        }),
        Err(SettingsEditError::HotkeyConflict)
    ));
    assert!(!current.tool_enabled("dialog_jump"));
    assert_eq!(read_files(), before_enable);
    std::fs::remove_dir_all(sandbox).unwrap();
}

#[test]
fn audio_shortcut_migrates_and_conflicts_only_when_enabled() {
    let sandbox = fixture_root("coop-audio-shortcut");
    let store = SettingsStore::detect(Some(&sandbox));
    std::fs::create_dir_all(&store.data_dir).unwrap();
    let mut old = SettingsSnapshot::default();
    let audio = "audio_clean_paste.audio";
    old.enabled_tools.remove(audio);
    old.hotkeys.remove(audio);
    std::fs::write(&store.config_path, serde_json::to_vec(&old).unwrap()).unwrap();
    let mut snap = store.load();
    assert!(snap.tool_enabled(audio));
    assert_eq!(snap.intended_shortcut_for(audio), ["Ctrl", "Alt", "M"]);
    let chord = snap.intended_shortcut_for(audio);
    snap.set_shortcut("pin", chord);
    assert_eq!(snap.detect_hotkey_conflicts()[0].tool_keys, [audio, "pin"]);
    snap.enabled_tools.insert("audio_clean_paste".into(), false);
    assert!(snap.detect_hotkey_conflicts().is_empty());
    snap.enabled_tools.insert("audio_clean_paste".into(), true);
    snap.set_shortcut(audio, vec![]);
    assert!(snap.detect_hotkey_conflicts().is_empty());
    store.save(&snap).unwrap();
    let loaded = store.load();
    assert!(loaded.intended_shortcut_for(audio).is_empty());
    assert!(loaded.tool_enabled("audio_clean_paste"));
    std::fs::remove_dir_all(sandbox).unwrap();
}

#[test]
fn portable_sandbox_settings_and_hotkey_conflict_detection() {
    let sandbox = fixture_root("coop-settings");
    std::fs::create_dir_all(&sandbox).expect("mkdir sandbox");
    std::fs::write(sandbox.join("portable.flag"), b"1").expect("portable.flag");

    let store = SettingsStore::detect(Some(&sandbox));
    assert_eq!(store.mode, StorageMode::SandboxOverride);
    assert!(store.config_path.starts_with(sandbox.join("data")));

    let mut snap = SettingsSnapshot::default();
    assert!(
        snap.detect_hotkey_conflicts().is_empty(),
        "defaults must have 0 conflicts"
    );

    snap.palette = ThemeVariant::Blue;
    snap.appearance = ColorSchemeMode::Dark;
    snap.language = "ar".to_string();
    snap.set_shortcut("pin", vec!["F1".to_string()]);
    let conflicts = snap.detect_hotkey_conflicts();
    assert_eq!(conflicts.len(), 1);
    assert_eq!(
        conflicts[0].tool_keys,
        vec!["pin".to_string(), "snip".to_string()]
    );

    assert!(store.save(&snap).is_err());
    assert!(!store.config_path.exists());
    snap.set_shortcut("pin", vec!["Ctrl".into(), "Alt".into(), "B".into()]);
    std::fs::write(&store.config_path, br#"{"foreign":17}"#).unwrap();
    store.save(&snap).expect("save sandbox settings");
    let saved: serde_json::Value =
        serde_json::from_slice(&std::fs::read(&store.config_path).unwrap()).unwrap();
    assert_eq!(saved["foreign"], 17);
    let ini = std::fs::read_to_string(store.data_dir.join("hotkeys.ini")).unwrap();
    assert!(ini.contains("[pin]\r\nenabled=1\r\nkey=66\r\nmods=3"));
    let reloaded = store.load();
    assert_eq!(reloaded.palette, ThemeVariant::Blue);
    assert_eq!(reloaded.appearance, ColorSchemeMode::Dark);
    assert_eq!(reloaded.language, "ar");
    assert!(reloaded.detect_hotkey_conflicts().is_empty());
}

#[test]
fn typography_buttons_springs_and_command_palette_invariants() {
    assert_eq!(
        (WEIGHT_UI_REGULAR, WEIGHT_HEADING_SEMIBOLD),
        (FontWeight::NORMAL, FontWeight::SEMIBOLD)
    );
    assert_eq!(
        (TYPE_KEYCAP, TYPE_SECTION, TYPE_CARD_TITLE, TYPE_PAGE_TITLE),
        (11.0, 14.0, 15.0, 28.0)
    );

    let w_short = measure_shortcut_button_min_width_px("启动主工具", false, &[]);
    let w_long =
        measure_shortcut_button_min_width_px("启动主工具", true, &["Ctrl", "Alt", "Shift", "C"]);
    let keys_w = measure_keycap_row_width_px(&["Ctrl", "Alt", "Shift", "C"]);
    assert!(w_long > w_short + keys_w);

    let mut ind = NavElasticIndicator::new(0.0, 20.0);
    ind.move_to(120.0, false);
    let mut frames = 0;
    while ind.step(1.0 / 120.0, false) && frames < 240 {
        frames += 1;
    }
    assert!(!ind.is_active());
    let mut snap = Spring1D::nav_indicator(0.0);
    snap.set_target(200.0, true);
    assert!(snap.is_settled());

    let mut pal = CommandPaletteState::default();
    pal.open_fresh();
    assert!(pal.entries().len() >= 38);
    pal.push_str("color_picker");
    assert!(pal
        .entries()
        .iter()
        .any(|e| e.action == PaletteAction::LaunchTool("color_picker")));
    assert!(!filter_tools("Ctrl").is_empty());
}

#[test]
fn shell_labels_are_native_and_palette_uses_current_language() {
    use std::sync::Arc;
    let mut required = vec![
        "coop.shell.ready",
        "coop.shell.memory",
        "coop.shell.offline",
        "gpui.core_modals_0001",
        "coop.shell.accepted",
        "coop.shell.invalid",
        "coop.shell.morning",
        "coop.shell.afternoon",
        "coop.shell.evening",
        "general.shortcutDisabled",
        "general.autoStart",
        "capture.pressToBind",
        "common.saveFailed",
        "general.portableModeActive",
        "general.portableModeStandard",
        "coop.shell.toolSearch",
        "searchPage.minutesOption",
    ];
    for item in NAV_ITEMS {
        required.push(item.i18n_key);
        if let crate::catalog::ShellRoute::Module(page) = item.route {
            assert_eq!(page.title_i18n_key(), item.i18n_key);
        }
    }
    for tool in TOOL_CATALOG {
        required.extend([tool.i18n_name_key, tool.action_label_i18n]);
    }
    let descriptions: Vec<_> = TOOL_CATALOG
        .iter()
        .map(|tool| format!("coop.descriptions.{}", tool.key))
        .collect();
    required.extend(descriptions.iter().map(String::as_str));
    let en = I18nCatalog::load("en-US");
    for (code, missing) in en.verify_all_16_locales(&required) {
        assert!(missing.is_empty(), "{code}: {missing:?}");
    }
    assert_eq!(en.text(NAV_ITEMS[0].i18n_key), "Home");
    assert_eq!(en.text("coop.shell.memory"), "Private working set");
    assert_eq!(en.text("coop.shell.ready"), "Ready");
    assert_eq!(en.text("missing.label"), "missing.label");
    assert_eq!(crate::i18n::resolve_locale_spec("zh_TW").code, "zh-TW");
    assert_eq!(crate::i18n::resolve_locale_spec("pt_BR").code, "pt-BR");
    assert_eq!(crate::i18n::resolve_locale_spec("unknown").code, "en");
    for spec in LOCALE_SPECS {
        let locale = Arc::new(I18nCatalog::load(spec.code));
        assert!(locale.text("coop.shell.toolSearch").contains("32"));
        assert!(!locale.text("coop.featured.dim_screen").contains(['%', '٪']));
        if spec.code == "ar" {
            assert_eq!(locale.text("coop.shell.memory"), "مجموعة العمل الخاصة");
            for tool in TOOL_CATALOG {
                assert!(
                    tool.description(&locale)
                        .chars()
                        .any(|c| ('ء'..='ي').contains(&c)),
                    "{}",
                    tool.key
                );
            }
        }
        let mut palette = CommandPaletteState::localized(locale.clone());
        palette.open_fresh();
        assert_eq!(palette.entries().len(), TOOL_CATALOG.len() + 6);
        let label = locale.text(TOOL_CATALOG[0].i18n_name_key);
        palette.push_str(&label);
        assert!(palette.entries().iter().any(|entry| entry.title == label
            && entry.action == PaletteAction::LaunchTool("file_search")));
        if spec.code == "ar" || spec.code == "en" {
            for entry in CommandPaletteState::localized(locale).entries() {
                for text in [&entry.title, &entry.subtitle] {
                    assert!(
                        !text.contains('_') && !text.chars().any(|c| ('一'..='鿿').contains(&c)),
                        "{text}"
                    );
                }
            }
        }
    }
}

#[cfg(windows)]
#[test]
fn process_reports_private_resident_pages() {
    let private = crate::win32_host::private_working_set_mib().expect("PrivateWorkingSetSize");
    let total = crate::win32_host::current_working_set_mb();
    assert!(
        private > 0. && private <= total,
        "private={private}, total={total}"
    );
}

#[test]
fn launch_clipboard_needs_ack_and_photo_is_reachable_from_palette() {
    use crate::kernel_ipc::KernelIpcOutcome::{Ack, TransportError};
    use crate::shell_view::launch::after_ack;
    use crate::views::AuxiliarySurfaceKind::ClipboardDrawer;
    let drawer = Some(ClipboardDrawer);
    for code in 0..=6 {
        let outcome = Ack {
            seq: 1,
            status: KernelStatus::from_u16(code).unwrap(),
        };
        assert_eq!(
            after_ack(drawer, &outcome),
            (code == 0).then_some(ClipboardDrawer)
        );
        assert_eq!(after_ack(None, &outcome), None);
    }
    let offline = TransportError {
        seq: 1,
        pipe: String::new(),
        message: "offline".into(),
    };
    assert_eq!(after_ack(drawer, &offline), None);
    let mut palette = CommandPaletteState::localized(std::sync::Arc::new(I18nCatalog::load("zh")));
    palette.open_fresh();
    palette.push_str("photo_viewer");
    assert!(matches!(
        palette.selected_action(),
        Some(PaletteAction::LaunchTool("photo_viewer"))
    ));
}

#[test]
fn launch_matrix_covers_every_tool_from_every_shell_entry() {
    use crate::shell_view::launch::{route, FileAction, Launch::*};
    use crate::views::AuxiliarySurfaceKind::*;
    let cases = [
        ("file_search", Show(OmniSearch)),
        ("content_search", Show(OmniSearch)),
        ("launcher", Palette),
        ("dialog_jump", Send(4, "show".into())),
        ("quick_look", Pick(FileAction::Preview)),
        ("cli_mcp", Send(6, "--help".into())),
        ("snip", Send(7, "blue.system".into())),
        ("annotation", Send(8, "blue.system".into())),
        ("scroll_capture", Send(9, "auto".into())),
        ("pin", Send(10, "clipboard".into())),
        ("pin_groups", Send(11, "show".into())),
        ("ocr", Show(Ocr)),
        ("translate", Show(TranslatorWindow)),
        ("recorder", Send(14, "show".into())),
        ("auto_zoom", Send(15, "show".into())),
        ("spotlight", Send(16, "toggle".into())),
        ("keycast", Send(17, "toggle".into())),
        ("mouse_gesture", Send(18, "on".into())),
        ("lua_automation", Pick(FileAction::CheckLua)),
        (
            "clipboard",
            SendThenShow(20, "show".into(), ClipboardDrawer),
        ),
        ("text_expander", Phrases),
        ("keyboard_remap", Send(22, "on".into())),
        ("snap_zones", Send(23, "on".into())),
        ("workspaces", Workspace),
        ("alt_tab", Send(25, "on".into())),
        ("photo_viewer", Pick(FileAction::Photo)),
        ("file_locksmith", Pick(FileAction::Scan)),
        ("todo_sync", Show(TodoWindow)),
        ("color_picker", Send(29, "rgb".into())),
        ("port_process_killer", Send(30, ":port".into())),
        ("awake_night_dimmer", Show(TrayBento)),
        ("audio_clean_paste", Show(TrayBento)),
    ];
    assert_eq!(cases.len(), TOOL_CATALOG.len());
    for (i, (key, expected)) in cases.into_iter().enumerate() {
        let id = find_tool_by_key(key).unwrap().tool_id;
        assert_eq!(id as usize, i + 1);
        for entry in [
            "home_hero",
            "home_quick",
            "module_preview",
            "module_toolbar",
            "module_list",
            "command_palette",
            "",
            r#"{"enabled":true,"source":"settings_sandbox","step":2}"#,
        ] {
            let actual = route(
                id,
                entry,
                ThemeVariant::Blue,
                ColorSchemeMode::System,
                "rgb",
            );
            assert_eq!(actual, expected, "{key} / {entry}");
            match actual {
                Send(tool_id, payload) | SendThenShow(tool_id, payload, _) => {
                    let command = KernelCommand::Summon {
                        tool_id,
                        payload: payload.clone(),
                    };
                    let (bytes, _) = encode_frame_preview(17, &command).unwrap();
                    assert_eq!(&bytes[20..], payload.as_bytes());
                }
                Show(surface) => assert!(surface.opener().is_some()),
                _ => {}
            }
        }
    }
}

#[test]
fn launch_explicit_commands_keep_their_original_bytes() {
    use crate::shell_view::launch::{route, Launch::*};
    let resolve =
        |id, input: &str| route(id, input, ThemeVariant::Clay, ColorSchemeMode::Light, "bad");
    for (id, input) in [
        (1, "serve"),
        (2, "home_quick guide"),
        (3, "  tools  "),
        (4, "reverse"),
        (7, r#"{"op":"beauty"}"#),
        (8, "undo"),
        (9, "manual -100 20 400 200"),
        (10, "restore"),
        (12, r#"{"op":"recognize","path":"A.png"}"#),
        (15, "pause"),
        (19, "check return 1"),
        (20, "next"),
        (23, "grid"),
        (24, "restore 3"),
        (26, r"F:\图片 A\hero.jpg"),
        (28, r#"{"op":"todo_list","query":"settings_sandbox"}"#),
        (29, "hsl"),
        (30, ":port 8080"),
        (31, "awake 15"),
        (32, "mic"),
    ] {
        assert_eq!(resolve(id, input), Send(id, input.into()));
    }
    assert_eq!(
        resolve(12, "show"),
        Show(crate::views::AuxiliarySurfaceKind::Ocr)
    );
    let path = r"F:\relative name\image.png";
    assert_eq!(resolve(12, path), OcrImage(path.into()));
    assert_eq!(resolve(29, "home_hero"), Send(29, "pick".into()));
    assert_eq!(resolve(7, "home_quick"), Send(7, "clay.light".into()));
    assert!(matches!(resolve(33, "home_hero"), Error(_)));
    for bad in [
        "relative.jpg",
        r"C:relative.png",
        r"\\.\NUL",
        "F:\\a\0b.png",
        r#""F:\a.jpg""#,
    ] {
        assert!(matches!(resolve(26, bad), Error(_)));
    }
}

#[test]
fn launch_picker_only_submits_selected_valid_inputs() {
    use crate::shell_view::launch::{FileAction, Launch::*};
    for action in [
        FileAction::Photo,
        FileAction::Preview,
        FileAction::Scan,
        FileAction::CheckLua,
    ] {
        assert_eq!(action.selection(None), None);
        assert!(matches!(action.selection(Some(vec![])), Some(Error(_))));
    }
    let image = r"F:\中文 目录\home_hero.HEIC";
    assert_eq!(
        FileAction::Photo.selected(image.into()),
        Send(26, image.into())
    );
    for invalid in ["test.png", r"F:\test.exe", r"F:\test", r"\\.\drive.jpg"] {
        assert!(matches!(
            FileAction::Photo.selected(invalid.into()),
            Error(_)
        ));
    }
    assert_eq!(
        FileAction::Preview.selected(image.into()),
        Preview(image.into())
    );
    assert_eq!(
        FileAction::Scan.selected(image.into()),
        Send(27, format!("scan {image}"))
    );
    assert!(matches!(
        FileAction::CheckLua.selected(image.into()),
        Error(_)
    ));
}

#[test]
fn launch_lua_file_is_bounded_and_only_checked() {
    use crate::shell_view::launch::{FileAction::CheckLua, Launch::*};
    let root = crate::test_temp_dir().join("launchfix");
    let sandbox = root.join(format!("lua-{}", std::process::id()));
    std::fs::create_dir_all(&sandbox).unwrap();
    std::fs::write(sandbox.join("portable.flag"), []).unwrap();
    let path = sandbox.join("sample.lua");
    std::fs::write(&path, "return 1").unwrap();
    assert_eq!(
        CheckLua.selected(path.clone()),
        Send(19, "check return 1".into())
    );
    for invalid in ["".into(), "a\0b".into(), "x".repeat(16385)] {
        std::fs::write(&path, invalid).unwrap();
        assert!(matches!(CheckLua.selected(path.clone()), Error(_)));
    }
}

fn fixture_root(tag: &str) -> std::path::PathBuf {
    crate::test_temp_dir()
        .join(format!(
            "{tag}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ))
}

#[test]
fn effective_shortcuts_do_not_rewrite_intent_or_local_bindings() {
    let root = fixture_root("hotkeys");
    std::fs::create_dir_all(&root).unwrap();
    std::fs::write(root.join("portable.flag"), b"1").unwrap();
    let store = SettingsStore::detect(Some(&root));
    let mut settings = SettingsSnapshot::default();
    settings.destroy_ui = true;
    settings.language = "en".into();
    settings.appearance = ColorSchemeMode::System;
    store.save(&settings).unwrap();
    let file = |name: &str| store.data_dir.join(name);
    assert_eq!(
        std::fs::read(file("appearance.txt")).unwrap(),
        b"clay system en\n"
    );
    assert!(file("destroy_ui.flag").is_file());
    assert!(std::fs::read_to_string(file("hotkeys.ini"))
        .unwrap()
        .contains("[ocr]\r\nenabled=1\r\nkey=88\r\nmods=1"));
    std::fs::write(
        file("hotkeys.effective.json"),
        br#"{"ocr":[],"color_picker":["Ctrl","Alt","Shift","C"]}"#,
    )
    .unwrap();
    let mut settings = store.load();
    assert!(settings.destroy_ui);
    assert_eq!(settings.intended_shortcut_for("ocr"), ["Alt", "X"]);
    assert!(settings.shortcut_for("ocr").is_empty());
    assert!(settings.shortcut_for("launcher").is_empty());
    assert_eq!(
        settings.shortcut_for("color_picker"),
        ["Ctrl", "Alt", "Shift", "C"]
    );
    std::fs::write(file("hotkeys.effective.json"), br#"{"ocr":["Alt","O"]}"#).unwrap();
    store.reload_hotkeys(&mut settings);
    assert!(settings.shortcut_for("ocr").is_empty(), "ignore stale host bindings");
    std::fs::write(file("hotkeys.effective.json"), br#"{"ocr":["Alt","X"]}"#).unwrap();
    store.reload_hotkeys(&mut settings);
    assert_eq!(settings.shortcut_for("ocr"), ["Alt", "X"]);
    settings.set_shortcut("ocr", vec!["Ctrl".into(), "Q".into()]);
    settings.destroy_ui = false;
    settings.palette = ThemeVariant::Blue;
    settings.appearance = ColorSchemeMode::Dark;
    settings.language = "zh".into();
    assert!(store.save_with_binding_change(&settings).unwrap());
    settings.discard_superseded_shortcuts();
    assert!(settings.shortcut_for("ocr").is_empty());
    assert!(!store.save_with_binding_change(&settings).unwrap());
    assert_eq!(
        std::fs::read(file("appearance.txt")).unwrap(),
        b"blue dark zh\n"
    );
    assert!(!file("destroy_ui.flag").exists());
    store.reload_hotkeys(&mut settings);
    assert!(settings.shortcut_for("ocr").is_empty());
    store.apply_hotkeys(&mut settings, br#"{"ocr":["Ctrl","Q"]}"#);
    assert_eq!(settings.shortcut_for("ocr"), ["Ctrl", "Q"]);
    store.apply_hotkeys(&mut settings, br#"{"ocr":[]}"#);
    assert!(settings.shortcut_for("ocr").is_empty());
    let ini = std::fs::read_to_string(file("hotkeys.ini")).unwrap();
    assert!(ini.contains("[ocr]\r\nenabled=1\r\nkey=81\r\nmods=2"));
    assert!(ini.contains("[color_picker]\r\nenabled=1\r\nkey=67\r\nmods=12"));
    assert!(!std::fs::read_to_string(file("settings.json"))
        .unwrap()
        .contains("effective_hotkeys"));
    std::fs::write(file("hotkeys.effective.json"), br#"{"ocr":["Ctrl","Q"]}"#).unwrap();
    store.reload_hotkeys(&mut settings);
    assert_eq!(settings.shortcut_for("ocr"), ["Ctrl", "Q"]);
    std::fs::write(file("hotkeys.effective.json"), b"{").unwrap();
    store.reload_hotkeys(&mut settings);
    assert!(settings.shortcut_for("ocr").is_empty());
    assert_eq!(settings.intended_shortcut_for("ocr"), ["Ctrl", "Q"]);
}

#[test]
fn late_failure_keeps_previous_settings_and_offline_lock() {
    let root = fixture_root("rollback");
    std::fs::create_dir_all(&root).unwrap();
    std::fs::write(root.join("portable.flag"), b"1").unwrap();
    let store = SettingsStore::detect(Some(&root));
    let mut settings = SettingsSnapshot::default();
    store.save(&settings).unwrap();
    let files = || {
        ["settings.json", "appearance.txt", "hotkeys.ini"]
            .map(|name| std::fs::read(store.data_dir.join(name)).unwrap())
    };
    let before = files();
    std::fs::create_dir(store.data_dir.join("destroy_ui.flag")).unwrap();
    settings.destroy_ui = true;
    settings.pure_offline = true;
    settings.palette = ThemeVariant::Blue;
    settings.set_shortcut("ocr", vec!["Ctrl".into(), "Q".into()]);
    let err = store.save(&settings).unwrap_err();
    assert!(store.is_pure_offline_flag_set());
    assert!(before == files(), "partial save");
    assert!(err.to_string().contains("destroy_ui.flag"));
    std::fs::remove_dir(store.data_dir.join("destroy_ui.flag")).unwrap();
    // Allow preflight reads but deny the final unlock, after every other rename.
    use std::os::windows::fs::OpenOptionsExt;
    let lock = std::fs::OpenOptions::new()
        .read(true)
        .share_mode(1)
        .open(store.pure_offline_flag_path())
        .unwrap();
    settings.pure_offline = false;
    let err = store.save(&settings).unwrap_err();
    assert!(err.to_string().contains("pure_offline.flag"));
    assert!(store.is_pure_offline_flag_set());
    assert!(!store.data_dir.join("destroy_ui.flag").exists());
    assert!(before == files(), "failed rollback");
    assert!(std::fs::read_dir(&store.data_dir)
        .unwrap()
        .all(|entry| !entry
            .unwrap()
            .file_name()
            .to_string_lossy()
            .ends_with(".tmp")));
    drop(lock);
    store.save(&settings).unwrap();
    assert!(!store.is_pure_offline_flag_set());
    assert!(store.load().destroy_ui);
}

fn sandbox_fixture_root(tag: &str) -> std::path::PathBuf {
    std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../../../.build/test_sandbox")
        .join(format!(
            "{tag}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ))
}

#[test]
fn keycast_legacy_settings_migrate_from_either_file() {
    use serde_json::{json, Value};
    use std::fs;

    let root = sandbox_fixture_root("keycast_legacy");
    let store = SettingsStore::detect(Some(&root));
    let runtime = store.runtime_settings_path();
    for (index, position) in [(0, "bottom_center"), (1, "bottom_left"), (2, "bottom_right")] {
        for (only, mode) in [(false, "all_keys"), (true, "shortcuts_and_confirm")] {
            for from_runtime in [false, true] {
                store.save(&SettingsSnapshot::default()).unwrap();
                // The runtime reader needs all host fields. Seed it via the real writer.
                let source = if from_runtime {
                    &runtime
                } else {
                    fs::remove_file(&runtime).unwrap();
                    &store.config_path
                };
                let mut old: Value = serde_json::from_slice(&fs::read(source).unwrap()).unwrap();
                old.as_object_mut().unwrap().remove("keycast_filter_mode");
                old["keycast_position"] = json!(index);
                old["keycast_shortcuts_only"] = json!(only);
                old["keycast_duration"] = json!(4100);
                old["awake_minutes"] = json!(83);
                fs::write(source, serde_json::to_vec(&old).unwrap()).unwrap();

                let migrated = SettingsStore::detect(Some(&root)).load();
                assert_eq!(migrated.keycast_position, position);
                assert_eq!(migrated.keycast_filter_mode, mode);
                assert_eq!(migrated.keycast_duration, 4100);
                assert_eq!(migrated.awake_minutes, 83);
                store.save(&migrated).unwrap();
                for path in [&store.config_path, &runtime] {
                    let saved: Value = serde_json::from_slice(&fs::read(path).unwrap()).unwrap();
                    assert_eq!(saved["keycast_position"], position);
                    assert_eq!(saved["keycast_filter_mode"], mode);
                    assert_eq!(saved["keycast_duration"], 4100);
                    assert_eq!(saved["awake_minutes"], 83);
                    if path == &runtime {
                        assert_eq!(saved["keycast_shortcuts_only"], only);
                    } else {
                        assert!(saved.get("keycast_shortcuts_only").is_none());
                    }
                }
            }
        }
    }
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn keycast_all_positions_and_modes_survive_two_saves() {
    use serde_json::Value;
    use std::fs;

    let root = sandbox_fixture_root("keycast_matrix");
    let store = SettingsStore::detect(Some(&root));
    for fresh in [SettingsSnapshot::default(), store.load()] {
        assert_eq!(fresh.keycast_position, "top_left");
        assert_eq!(fresh.keycast_filter_mode, "shortcuts_and_confirm");
    }
    // Allow the initial INI import to normalize unrelated default hotkeys.
    store.save(&store.load()).unwrap();
    let mut snapshot = store.load();
    snapshot.language = "ar".into();
    snapshot.color_picker_format = "oklch".into();
    snapshot.awake_minutes = 97;
    snapshot.dimmer_percent = 44;
    snapshot.enabled_tools.insert("snap_zones".into(), false);
    snapshot.keycast_duration = 3600;
    let files = [store.config_path.clone(), store.runtime_settings_path()];
    let read = || files.each_ref().map(|p| {
        serde_json::from_slice::<Value>(&fs::read(p).unwrap()).unwrap()
    });
    for position in [
        "top_left", "top_center", "top_right", "bottom_left", "bottom_center", "bottom_right",
    ] {
        for mode in [
            "all_keys", "shortcuts_and_confirm", "shortcuts_only", "with_single_modifiers",
        ] {
            snapshot.keycast_position = position.into();
            snapshot.keycast_filter_mode = mode.into();
            store.save(&snapshot).unwrap();
            let first = read();
            for doc in &first {
                assert_eq!(doc["keycast_position"], position);
                assert_eq!(doc["keycast_filter_mode"], mode);
                assert_eq!(doc["keycast_duration"], 3600);
                assert_eq!(doc["enabled_tools"]["snap_zones"], false);
                assert_eq!(doc["awake_minutes"], 97);
                assert_eq!(doc["dimmer_percent"], 44);
                assert_eq!(doc["color_picker_format"], "oklch");
            }
            assert!(first[0].get("keycast_shortcuts_only").is_none());
            assert_eq!(first[1]["keycast_shortcuts_only"], mode != "all_keys");
            let reopened = SettingsStore::detect(Some(&root));
            let loaded = reopened.load();
            assert_eq!(serde_json::to_value(&loaded).unwrap(), serde_json::to_value(&snapshot).unwrap());
            reopened.save(&loaded).unwrap();
            assert_eq!(read(), first, "{position} / {mode}");
        }
    }
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn appearance_save_preserves_external_runtime_enabled_tools_and_save_edit_merges_disk() {
    let root = sandbox_fixture_root("appearance_merge");
    std::fs::create_dir_all(&root).unwrap();
    std::fs::write(root.join("portable.flag"), b"1").unwrap();
    let store = SettingsStore::detect(Some(&root));
    let mut ui_snapshot = store.load();
    ui_snapshot.enabled_tools.insert("snap_zones".into(), true);
    ui_snapshot.enabled_tools.insert("mouse_gesture".into(), true);
    store.save(&ui_snapshot).unwrap();

    let runtime_path = store.runtime_settings_path();
    let hotkeys_path = store.data_dir.join("hotkeys.ini");
    let mut runtime_json: serde_json::Value =
        serde_json::from_slice(&std::fs::read(&runtime_path).unwrap()).unwrap();
    runtime_json["enabled_tools"]["snap_zones"] = serde_json::Value::Bool(false);
    runtime_json["enabled_tools"]["mouse_gesture"] = serde_json::Value::Bool(false);
    std::fs::write(&runtime_path, serde_json::to_vec_pretty(&runtime_json).unwrap()).unwrap();
    let runtime_before = std::fs::read(&runtime_path).unwrap();
    let hotkeys_before = std::fs::read(&hotkeys_path).unwrap();

    // Pure appearance persistence must update only palette/appearance/language and appearance.txt.
    store
        .save_appearance_only(ThemeVariant::Blue, ColorSchemeMode::Dark, "ar")
        .unwrap();
    assert_eq!(std::fs::read(&runtime_path).unwrap(), runtime_before);
    assert_eq!(std::fs::read(&hotkeys_path).unwrap(), hotkeys_before);
    assert_eq!(
        std::fs::read(store.data_dir.join("appearance.txt")).unwrap(),
        b"blue dark ar\n"
    );
    let after_appearance = SettingsStore::detect(Some(&root)).load();
    assert_eq!(after_appearance.palette, ThemeVariant::Blue);
    assert_eq!(after_appearance.appearance, ColorSchemeMode::Dark);
    assert_eq!(after_appearance.language, "ar");
    assert!(!after_appearance.pure_offline);
    assert!(!after_appearance.tool_enabled("snap_zones"));
    assert!(!after_appearance.tool_enabled("mouse_gesture"));

    // Regular save_edit from a stale UI snapshot must merge external runtime_settings.json switches.
    let _ = store
        .save_edit(&mut ui_snapshot, |s| {
            s.awake_minutes = 90;
        })
        .unwrap();
    assert_eq!(ui_snapshot.awake_minutes, 90);
    assert!(!ui_snapshot.tool_enabled("snap_zones"));
    assert!(!ui_snapshot.tool_enabled("mouse_gesture"));
    let reloaded = SettingsStore::detect(Some(&root)).load();
    assert_eq!(reloaded.awake_minutes, 90);
    assert!(!reloaded.tool_enabled("snap_zones"));
    assert!(!reloaded.tool_enabled("mouse_gesture"));
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn clipboard_drawer_reuses_unchanged_page_past_250ms_and_cancels_on_hide() {
    use crate::views::clipboard::requests::{HistoryCacheKey, Requests};
    use crate::views::clipboard::KindFilter;
    use std::time::{Duration, Instant};

    let mut requests = Requests::default();
    let key = HistoryCacheKey {
        sequence: 42,
        mutation_gen: requests.local_mutation_gen(),
        query: String::new(),
        filter: KindFilter::All,
    };
    requests.record_history_page(key.clone());

    std::thread::sleep(Duration::from_millis(260));
    assert!(requests.can_reuse_history(&key, false, true));
    assert!(!requests.can_reuse_history(&key, true, true));
    assert!(!requests.can_reuse_history(&key, false, false));
    assert!(!requests.can_reuse_history(&HistoryCacheKey { sequence: 0, ..key.clone() }, false, true));
    assert!(!requests.can_reuse_history(&HistoryCacheKey { sequence: 43, ..key.clone() }, false, true));
    assert!(!requests.can_reuse_history(&HistoryCacheKey { filter: KindFilter::Pinned, ..key.clone() }, false, true));
    assert!(!requests.can_reuse_history(&HistoryCacheKey { query: "abc".into(), ..key.clone() }, false, true));

    let next_gen = requests.note_local_mutation();
    assert_eq!(next_gen, 1);
    assert!(!requests.can_reuse_history(&key, false, true));

    let updated_key = HistoryCacheKey { mutation_gen: next_gen, ..key };
    let now = Instant::now();
    requests.schedule(0, now);
    let (in_flight, _) = requests.start(now).unwrap();
    requests.schedule(0, now + Duration::from_millis(180));
    assert!(requests.has_pending());
    requests.cancel_pending_on_hide();
    assert!(!requests.has_pending());
    assert!(!requests.finish(in_flight));
    assert!(requests.start(now + Duration::from_millis(500)).is_none());

    requests.record_history_page(updated_key.clone());
    requests.cancel_pending_on_hide();
    assert!(requests.can_reuse_history(&updated_key, false, true));
}

#[test]
fn keycast_full_params_custom_pos_and_external_drag_sync() {
    use serde_json::{json, Value};
    use std::fs;

    let root = sandbox_fixture_root("keycast_v4_full");
    let store = SettingsStore::detect(Some(&root));
    let mut snap = store.load();
    assert_eq!(snap.keycast_position, "top_left");
    assert_eq!((snap.keycast_custom_x, snap.keycast_custom_y), (4.0, 6.0));
    assert_eq!((snap.keycast_font_size, snap.keycast_opacity), (28, 86));
    assert_eq!((snap.keycast_duration, snap.keycast_merge_timeout), (2500, 1200));
    assert!(snap.keycast_merge_keys && snap.keycast_bypass_fullscreen);

    snap.keycast_position = "custom".into();
    snap.keycast_custom_x = 73.44;
    snap.keycast_custom_y = 18.76;
    snap.keycast_font_size = 42;
    snap.keycast_opacity = 68;
    snap.keycast_duration = 4200;
    snap.keycast_filter_mode = "with_single_modifiers".into();
    snap.keycast_merge_keys = false;
    snap.keycast_merge_timeout = 1850;
    snap.keycast_bypass_fullscreen = false;
    store.save(&snap).unwrap();

    for path in [&store.config_path, &store.runtime_settings_path()] {
        let doc: Value = serde_json::from_slice(&fs::read(path).unwrap()).unwrap();
        assert_eq!(doc["keycast_position"], "custom");
        assert_eq!(doc["keycast_custom_x"], 73.4);
        assert_eq!(doc["keycast_custom_y"], 18.8);
        assert_eq!(doc["keycast_font_size"], 42);
        assert_eq!(doc["keycast_opacity"], 68);
        assert_eq!(doc["keycast_duration"], 4200);
        assert_eq!(doc["keycast_merge_keys"], false);
        assert_eq!(doc["keycast_merge_timeout"], 1850);
        assert_eq!(doc["keycast_bypass_fullscreen"], false);
    }

    let reloaded = SettingsStore::detect(Some(&root)).load();
    assert_eq!(reloaded.keycast_position, "custom");
    assert!((reloaded.keycast_custom_x - 73.4).abs() < 0.05);
    assert!((reloaded.keycast_custom_y - 18.8).abs() < 0.05);
    assert_eq!((reloaded.keycast_font_size, reloaded.keycast_opacity), (42, 68));
    assert_eq!((reloaded.keycast_duration, reloaded.keycast_merge_timeout), (4200, 1850));
    assert!(!reloaded.keycast_merge_keys && !reloaded.keycast_bypass_fullscreen);

    // Simulate KeycastOverlay screen-drag writeback to runtime_settings.json + live reload.
    let runtime_path = store.runtime_settings_path();
    let mut rt: Value = serde_json::from_slice(&fs::read(&runtime_path).unwrap()).unwrap();
    rt["keycast_position"] = json!("custom");
    rt["keycast_custom_x"] = json!(12.5);
    rt["keycast_custom_y"] = json!(84.0);
    rt["keycast_font_size"] = json!(54);
    rt["keycast_opacity"] = json!(95);
    rt["keycast_merge_keys"] = json!(true);
    rt["keycast_merge_timeout"] = json!(900);
    rt["keycast_bypass_fullscreen"] = json!(true);
    fs::write(&runtime_path, serde_json::to_vec_pretty(&rt).unwrap()).unwrap();

    let mut live_snap = reloaded;
    store.apply_runtime_settings(&mut live_snap);
    assert_eq!(live_snap.keycast_position, "custom");
    assert!((live_snap.keycast_custom_x - 12.5).abs() < 0.05);
    assert!((live_snap.keycast_custom_y - 84.0).abs() < 0.05);
    assert_eq!((live_snap.keycast_font_size, live_snap.keycast_opacity), (54, 95));
    assert_eq!(live_snap.keycast_merge_timeout, 900);
    assert!(live_snap.keycast_merge_keys && live_snap.keycast_bypass_fullscreen);

    // Clamping & missing-field backward compatibility on wire deserialization.
    let clamped: SettingsSnapshot = serde_json::from_str(
        r#"{"keycast_position":"custom","keycast_custom_x":140.0,"keycast_custom_y":-9.0,"keycast_font_size":99,"keycast_opacity":5,"keycast_duration":100,"keycast_merge_timeout":9999}"#,
    )
    .unwrap();
    assert_eq!(clamped.keycast_position, "custom");
    assert_eq!((clamped.keycast_custom_x, clamped.keycast_custom_y), (100.0, 0.0));
    assert_eq!((clamped.keycast_font_size, clamped.keycast_opacity), (64, 20));
    assert_eq!((clamped.keycast_duration, clamped.keycast_merge_timeout), (600, 5000));
    assert!(clamped.keycast_merge_keys && clamped.keycast_bypass_fullscreen);

    let _ = fs::remove_dir_all(root);
}

#[test]
fn brand_png_decodes_to_128x128_bgra_render_image_with_expected_colors() {
    let image = crate::assets::brand_render_image()
        .expect("embedded coop_brand_128.png must decode into RenderImage");
    let cached = crate::assets::brand_render_image().expect("cached brand RenderImage");
    assert!(
        std::sync::Arc::ptr_eq(&image, &cached),
        "brand_render_image must decode once and reuse cached Arc"
    );

    let sz = image.size(0);
    assert_eq!((sz.width.0, sz.height.0), (128, 128));
    assert!(image.as_bytes(1).is_none());
    let bytes = image.as_bytes(0).expect("brand frame 0 bytes");
    assert_eq!(bytes.len(), 128 * 128 * 4);

    let pixel_bgra = |x: usize, y: usize| -> [u8; 4] {
        let idx = (y * 128 + x) * 4;
        [bytes[idx], bytes[idx + 1], bytes[idx + 2], bytes[idx + 3]]
    };

    for (x, y) in [(0, 0), (127, 0), (0, 127), (127, 127)] {
        let [b, g, r, a] = pixel_bgra(x, y);
        assert_eq!(
            a, 0,
            "corner ({x},{y}) must be transparent, got BGRA=({b},{g},{r},{a})"
        );
    }

    // GPUI RenderImage stores BGRA pixels: [B, G, R, A].
    for (x, y) in [(30, 56), (32, 60), (34, 64)] {
        let [b, g, r, a] = pixel_bgra(x, y);
        assert_eq!(a, 255, "deep blue C ({x},{y}) must be opaque");
        assert!(
            b > r + 20 && r < 110,
            "deep blue C ({x},{y}) must have B > R in BGRA, got BGRA=({b},{g},{r},{a})"
        );
    }
    for (x, y) in [(74, 56), (86, 40), (98, 56)] {
        let [b, g, r, a] = pixel_bgra(x, y);
        assert_eq!(a, 255, "orange O ({x},{y}) must be opaque");
        assert!(
            r > b + 100 && r > 200,
            "orange O ({x},{y}) must have R > B in BGRA, got BGRA=({b},{g},{r},{a})"
        );
    }

    let assets = CoopAssets::new();
    let svg = assets
        .load(BRAND_SVG_KEY)
        .expect("BRAND_SVG_KEY load")
        .expect("BRAND_SVG_KEY bytes");
    assert!(String::from_utf8_lossy(&svg).contains("<svg"));
}
