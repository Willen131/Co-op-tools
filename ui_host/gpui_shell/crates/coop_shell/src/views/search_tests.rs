// Purpose: Offline sandbox unit tests for NU02 Omni Search (58px compact, <10ms, icons, HU01 wire).
// Entry: cargo test --offline --locked -j 1 -- views::search::tests
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/search_tests.rs (NU02 WRITE_LOCK).
// Ownership: Uses isolated TEMP sandbox only; zero real desktop, registry, or user data access.
// Thread: Single-threaded / offline cargo test harness.
// Failure: Any assertion failure indicates a regression in layout, ranking, HU01 wire, or icons.

use super::engine::*;
use super::icons::*;
use super::{
    compute_search_window_height, golden_origin_px, OmniSearchView, SEARCH_COMPACT_H,
    SEARCH_WINDOW_W,
};
use crate::i18n::I18nCatalog;
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView};
use std::io::Cursor;
use std::time::Instant;

fn nu02_sandbox(tag: &str) -> std::path::PathBuf {
    let base = crate::test_temp_dir();
    base.join(format!("{tag}-{}", std::process::id()))
}

#[test]
fn acrylic_captions_meet_contrast_on_all_four_themes() {
    use crate::theme::{ColorSchemeMode, CoopThemeTokens, ThemeVariant};
    use gpui_kit::{hsla, Hsla};

    fn luminance(color: Hsla) -> f32 {
        let linear = |c: f32| {
            if c <= 0.04045 { c / 12.92 } else { ((c + 0.055) / 1.055).powf(2.4) }
        };
        let rgb = color.to_rgb();
        0.2126 * linear(rgb.r) + 0.7152 * linear(rgb.g) + 0.0722 * linear(rgb.b)
    }

    fn contrast(fg: Hsla, bg: Hsla) -> f32 {
        let (a, b) = (luminance(bg.blend(fg)), luminance(bg));
        (a.max(b) + 0.05) / (a.min(b) + 0.05)
    }

    for variant in [ThemeVariant::Clay, ThemeVariant::Blue] {
        for mode in [ColorSchemeMode::Light, ColorSchemeMode::Dark] {
            let tokens = CoopThemeTokens::resolve(variant, mode, false);
            let palette = super::acrylic_palette(tokens.dark);
            // Dark text over black and light text over white bound all desktop colors.
            let desktop = hsla(0.0, 0.0, if tokens.dark { 1.0 } else { 0.0 }, 1.0);
            let base = desktop.blend(tokens.acrylic);
            let mut minimum = contrast(tokens.text_2, tokens.tile); // Enter and Space keycaps
            for bg in [base, base.blend(palette.hover), base.blend(palette.selected), base.blend(tokens.accent_soft)] {
                for tone in [tokens.text, tokens.text_2, tokens.accent] {
                    minimum = minimum.min(contrast(super::acrylic_caption(&tokens, tone), bg));
                }
            }
            assert!(minimum >= 4.5, "{variant:?} {mode:?} contrast {minimum}");
        }
    }
}

#[test]
fn compact_58px_golden_position_and_empty_query_no_32_tools() {
    assert_eq!(compute_search_window_height(false, 0, false), SEARCH_COMPACT_H);
    assert_eq!(SEARCH_COMPACT_H, 58.0);
    let expanded_one = compute_search_window_height(true, 1, false);
    assert!(expanded_one > SEARCH_COMPACT_H);
    let expanded_many = compute_search_window_height(true, 20, false);
    assert!(expanded_many > expanded_one && expanded_many <= 500.0);

    let (gx, gy) = golden_origin_px(0.0, 0.0, 1920.0, 1080.0, SEARCH_WINDOW_W);
    assert_eq!(gx, ((1920.0 - SEARCH_WINDOW_W) * 0.5).round());
    assert!((gy - 238.0).abs() <= 2.0);

    // Empty query with no active filter MUST NOT enumerate the 32 tools.
    let zh = I18nCatalog::load("zh");
    let (items, _) = run_local_search_i18n(
        "",
        r"\\.\pipe\CoopTools.NonExistent.NU02",
        &[],
        &CategoryOrder::default(),
        None,
        &zh,
    );
    assert!(items.is_empty(), "empty query must not enumerate 32 tools");
    let instant = run_instant_local_search_i18n("", &[], &CategoryOrder::default(), None, &zh);
    assert!(instant.is_empty());
}

#[test]
fn apps_folder_is_launcher_only_and_icons_are_cached() {
    let target = r"shell:AppsFolder\Contoso.Draw_123!App";
    let png = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jRZkAAAAASUVORK5CYII=";
    let payload = serde_json::json!({"ok":true,"results":[
        {"kind":"app","path":target,"icon":png},
        {"kind":"file","path":target},
        {"kind":"app","path":format!("{target} --arg")},
        {"kind":"app","path":format!("{target}\\..")},
        {"kind":"app","path":"shell:AppsFolder\\!"},
        {"kind":"app","path":"shell:startup"}
    ]}).to_string();
    assert!(parse_search_pipe_response("files", payload.as_bytes()).unwrap().is_empty());
    let rows = parse_search_pipe_response("launcher", payload.as_bytes()).unwrap();
    assert_eq!(rows.len(), 1);
    assert_eq!(rows[0].action, SearchAction::OpenApp(target.into()));
    assert!(rows[0].path.is_none());
    let icon = rows[0].system_icon.as_ref().unwrap();
    assert!(std::sync::Arc::ptr_eq(&icon.image().unwrap(), &icon.image().unwrap()));
    assert!(WireIcon::new("data:image/png;base64,iVBORw0KGgo!".into()).unwrap().image().is_none());
}

#[test]
fn content_offsets_count_utf16_units_inside_exact_snippet() {
    for (offset, len, expected) in [(3, 2, Some("你好")), (1, 2, Some("😀")), (2, 1, None), (1, 99, None)] {
        let payload = serde_json::json!({"ok":true,"results":[
            {"kind":"content","path":r"C:\a.txt","line":8,"snippet":" 😀你好 ",
             "match_offset":offset,"match_len":len}
        ]}).to_string();
        let rows = parse_search_pipe_response("content", payload.as_bytes()).unwrap();
        assert_eq!(rows[0].highlight.clone().map(|r| &rows[0].subtitle[r]), expected);
    }
}

#[test]
fn hu01_calculation_cmd_and_bookmark_wire_mapping() {
    let payload = br#"{
        "ok": true,
        "results": [
            {"path": "", "name": "48", "kind": "calculation"},
            {"path": "cmd://control", "name": "Control Panel", "kind": "command"},
            {"path": "cmd://snip", "name": "Snip", "kind": "command"},
            {"path": "https://example.com/docs", "name": "Docs", "kind": "bookmark"},
            {"path": "\\\\?\\C:\\Work\\Sub\\report.md", "name": "report.md", "kind": "file"}
        ]
    }"#;
    let items = parse_search_pipe_response("launcher", payload).expect("parse HU01 launcher");
    assert_eq!(items.len(), 5);

    // 1. calculation -> Bookmarks + CopyMathResult + path None
    assert_eq!(items[0].category, SearchCategory::Bookmarks);
    assert_eq!(items[0].action, SearchAction::CopyMathResult("48".to_string()));
    assert!(items[0].path.is_none());

    // 2. non-catalog cmd://122 -> SystemCommand, NEVER SummonTool { tool_id: 3 }
    assert_eq!(items[1].category, SearchCategory::Commands);
    assert_eq!(items[1].action, SearchAction::SystemCommand("control".to_string()));
    assert_eq!(items[1].subtitle, "Windows Tools");
    assert!(super::commands::resolve("nonexistent_cmd").is_none());

    // 3. exact catalog cmd://snip -> SummonTool { tool_id: 7 }
    assert_eq!(
        items[2].action,
        SearchAction::SummonTool { tool_id: 7, payload: String::new() }
    );

    // 4. bookmark -> OpenUrl, path None
    assert_eq!(items[3].category, SearchCategory::Bookmarks);
    assert_eq!(items[3].action, SearchAction::OpenUrl("https://example.com/docs".to_string()));
    assert!(items[3].path.is_none());

    // 5. file -> OpenFile (Enter opens, Space previews) + parent path subtitle
    assert_eq!(items[4].title, "report.md");
    assert_eq!(items[4].subtitle, r"C:\Work\Sub");
    assert!(matches!(items[4].action, SearchAction::OpenFile(_)));
    assert!(items[4].path.is_some());
}

#[test]
fn shgetfileinfow_extracts_valid_hd_png_and_caches_by_type() {
    let sandbox = nu02_sandbox("unit-icons");
    std::fs::create_dir_all(&sandbox).expect("mkdir icons sandbox");
    let sample = sandbox.join("demo.txt");
    std::fs::write(&sample, b"hello").expect("write demo.txt");

    assert_eq!(icon_cache_key(&sample), "ext:.txt");
    assert!(icon_cache_key(&sandbox.join("app.exe")).starts_with("path:"));

    #[cfg(windows)]
    {
        let png = extract_file_icon_png(&sample).expect("SHGetFileInfoW PNG for .txt");
        assert!(png.len() > 64 && &png[0..8] == b"\x89PNG\r\n\x1A\n");
        let w = u32::from_be_bytes([png[16], png[17], png[18], png[19]]);
        let h = u32::from_be_bytes([png[20], png[21], png[22], png[23]]);
        assert!(w >= 16 && h >= 16, "unexpected icon dimensions {w}x{h}");

        let dir_png = extract_file_icon_png(&sandbox).expect("SHGetFileInfoW PNG for folder");
        assert!(&dir_png[0..8] == b"\x89PNG\r\n\x1A\n");
    }
}

#[test]
fn instant_search_expands_under_10ms_and_persists_category_order() {
    let mut order = CategoryOrder::default();
    assert_eq!(order.order.len(), 6);
    assert!(order.reorder(SearchCategory::Processes, SearchCategory::Apps));
    assert_eq!(order.order[0], SearchCategory::Processes);

    let sandbox = nu02_sandbox("unit-search");
    std::fs::create_dir_all(&sandbox).expect("mkdir nu02 sandbox");
    std::fs::write(sandbox.join("portable.flag"), b"1").expect("portable.flag");
    let data_dir = sandbox.join("data");
    order.save_to(&data_dir).expect("save category order");
    assert_eq!(CategoryOrder::load_from(&data_dir), order);

    let files_dir = sandbox.join("files");
    std::fs::create_dir_all(&files_dir).expect("mkdir files");
    for i in 0..80 {
        std::fs::write(files_dir.join(format!("coop_nu02_item_{i}.md")), b"# ok").expect("file");
    }
    let snap = build_fallback_snapshot(&[files_dir], 512);
    let zh = I18nCatalog::load("zh");
    let t0 = Instant::now();
    let hits = run_instant_local_search_i18n("coop_nu02_item_7", &snap, &order, None, &zh);
    let elapsed_ms = t0.elapsed().as_secs_f64() * 1000.0;
    assert!(!hits.is_empty());
    assert!(elapsed_ms < 10.0, "instant search took {elapsed_ms:.2}ms (target <10ms)");
}

#[test]
fn search_v1_wire_frame_protected_procs_and_5000_ranking() {
    struct Loopback { tx: Vec<u8>, rx: Cursor<Vec<u8>> }
    impl std::io::Write for Loopback {
        fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> { self.tx.extend_from_slice(buf); Ok(buf.len()) }
        fn flush(&mut self) -> std::io::Result<()> { Ok(()) }
    }
    impl std::io::Read for Loopback {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> { self.rx.read(buf) }
    }
    let body = br#"{"ok":true,"mftVolumes":2,"results":[]}"#;
    let mut resp_frame = (body.len() as u32).to_le_bytes().to_vec();
    resp_frame.extend_from_slice(body);
    let mut io = Loopback { tx: Vec::new(), rx: Cursor::new(resp_frame) };
    let req = br#"{"op":"status"}"#;
    assert_eq!(exchange_search_frame(&mut io, req).expect("frame"), body);
    assert!(exchange_search_frame(&mut io, b"{\"op\":\"a\0b\"}").is_err());
    assert!(exchange_search_frame(&mut io, b"\xEF\xBB\xBF{\"op\":\"status\"}").is_err());

    assert_eq!(evaluate_inline_math("=(128 + 64) / 4"), Some("48".to_string()));
    assert_eq!(display_extended_path(r"\\?\C:\Work\a.rs"), r"C:\Work\a.rs");
    assert_eq!(parent_display_path(r"\\?\UNC\srv\share\f.txt"), r"\\srv\share");
    assert!(is_protected_process(4, "System"));
    assert!(is_protected_process(std::process::id(), "self.exe"));
    assert!(is_protected_process(902, "CoopTools.exe"));
    assert!(!is_protected_process(42424, r"C:\Dev\demo_app.exe"));

    let procs = query_live_ports_and_processes(false, "");
    assert!(procs.iter().any(|p| p.pid == std::process::id() && p.protected));

    assert_eq!(OmniSearchView::surface_kind(), AuxiliarySurfaceKind::OmniSearch);
    assert!(AuxiliarySurfaceKind::OmniSearch.opener().is_some());
    let mut big = Vec::with_capacity(5000);
    for i in 0..5000usize {
        let cat = SearchCategory::ALL[i % 6];
        big.push(SearchResultItem {
            id: format!("bulk-{i}"),
            category: cat,
            title: format!("Item {i}"),
            subtitle: String::new(),
            badge: cat.id().to_string(),
            icon: cat.icon().to_string(),
            system_icon: None,
            highlight: None,
            path: None,
            line: None,
            protected: false,
            action: SearchAction::CopyMathResult(i.to_string()),
        });
    }
    let mut ord = CategoryOrder::default();
    assert!(ord.reorder(SearchCategory::Processes, SearchCategory::Apps));
    let ranked = rank_and_filter_results(big, &ord, None);
    assert_eq!(ranked.len(), 5000);
    assert_eq!(ranked[0].category, SearchCategory::Processes);
}

#[test]
fn search_i18n_16_locales_no_tech_ids_and_rtl() {
    let has_cjk = |s: &str| s.chars().any(|c| ('\u{4E00}'..='\u{9FFF}').contains(&c));
    for code in ["zh", "en", "ja", "ko", "de", "fr", "ar"] {
        let cat = I18nCatalog::load(code);
        let (items, _) = run_local_search_i18n(
            "",
            r"\\.\pipe\CoopTools.NonExistent.NU02",
            &[],
            &CategoryOrder::default(),
            Some(SearchCategory::Commands),
            &cat,
        );
        assert!(!items.is_empty());
        assert!(items.iter().all(|it| !it.badge.starts_with('#')));
        let ph = super::i18n::placeholder(&cat);
        let empty = super::i18n::no_results_empty(&cat);
        assert!(!ph.is_empty() && !empty.is_empty());
        if matches!(code, "en" | "de" | "fr" | "ar") {
            assert!(!has_cjk(&ph), "{code} placeholder leaked CJK: {ph}");
            assert!(!has_cjk(&empty), "{code} empty leaked CJK: {empty}");
        }
    }
    let ar = I18nCatalog::load("ar");
    assert!(ar.is_rtl());
    assert_ne!(super::i18n::category_label(&ar, SearchCategory::Apps), "Apps");
    assert_ne!(super::i18n::preview_label(&I18nCatalog::load("de")), "Preview");
}

#[test]
fn portable_search_fixture_flag_strictly_isolates_fallback_roots() {
    let sandbox = nu02_sandbox("unit-fixture-roots");
    let _ = std::fs::remove_dir_all(&sandbox);
    let data_dir = sandbox.join("data");
    std::fs::create_dir_all(&data_dir).expect("mkdir data");
    std::fs::write(sandbox.join("portable.flag"), b"1").expect("portable.flag");
    std::fs::write(data_dir.join("search-fixture.flag"), b"1").expect("fixture flag");

    // When search-fixtures/ does not exist, MUST return empty and NEVER fall back to user profile.
    assert!(resolve_fallback_roots(&data_dir).is_empty());

    // When search-fixtures/ exists (even empty), MUST return strictly [data_dir/search-fixtures].
    let fixtures = data_dir.join("search-fixtures");
    std::fs::create_dir_all(&fixtures).expect("mkdir fixtures");
    assert_eq!(resolve_fallback_roots(&data_dir), vec![fixtures.clone()]);
    assert!(build_fallback_snapshot(&resolve_fallback_roots(&data_dir), 64).is_empty());

    // Adding a fixture file indexes ONLY that sandbox file.
    std::fs::write(fixtures.join("isolated_fixture.txt"), b"ok").expect("fixture file");
    let snap = build_fallback_snapshot(&resolve_fallback_roots(&data_dir), 64);
    assert_eq!(snap.len(), 1);
    assert_eq!(snap[0].name, "isolated_fixture.txt");
}

#[test]
fn mft_zero_is_not_treated_as_no_index_and_frame_sends_ack() {
    assert!(
        !SearchServiceStatus::UserModePipe.show_gentle_banner(),
        "mftVolumes=0 user-mode pipe must not be treated as missing index"
    );

    struct Loopback {
        tx: Vec<u8>,
        rx: Cursor<Vec<u8>>,
    }
    impl std::io::Write for Loopback {
        fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
            self.tx.extend_from_slice(buf);
            Ok(buf.len())
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }
    impl std::io::Read for Loopback {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
            self.rx.read(buf)
        }
    }
    let body = br#"{"ok":true,"mftVolumes":0,"userFullReady":true,"userVolumes":2,"userEntries":4200,"userReady":true,"results":[]}"#;
    let mut resp_frame = (body.len() as u32).to_le_bytes().to_vec();
    resp_frame.extend_from_slice(body);
    let mut io = Loopback {
        tx: Vec::new(),
        rx: Cursor::new(resp_frame),
    };
    let req = br#"{"op":"status"}"#;
    let out = exchange_search_frame(&mut io, req).expect("exchange frame");
    assert_eq!(out, body);
    assert_eq!(
        io.tx.len(),
        4 + req.len() + 1,
        "client must send 1-byte ack after reading Search.v1 response"
    );
    assert_eq!(*io.tx.last().unwrap(), SEARCH_ACK_BYTE);

    // Peer closing before ack must still succeed because response body was completely read.
    struct FailAckPeer { writes: usize, rx: Cursor<Vec<u8>> }
    impl std::io::Write for FailAckPeer {
        fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
            self.writes += 1;
            if self.writes > 2 {
                return Err(std::io::Error::new(std::io::ErrorKind::BrokenPipe, "closed"));
            }
            Ok(buf.len())
        }
        fn flush(&mut self) -> std::io::Result<()> { Ok(()) }
    }
    impl std::io::Read for FailAckPeer {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> { self.rx.read(buf) }
    }
    let mut rf2 = (body.len() as u32).to_le_bytes().to_vec();
    rf2.extend_from_slice(body);
    let mut peer = FailAckPeer { writes: 0, rx: Cursor::new(rf2) };
    assert_eq!(exchange_search_frame(&mut peer, req).expect("ignore ack eof"), body);

    // A02 optional status fields parsing (mftVolumes=0 is NOT no-index).
    let building = parse_search_status_response(
        br#"{"ok":true,"mftVolumes":0,"userFullReady":false,"userVolumes":2,"userEntries":4200,"userReady":true}"#,
    );
    assert_eq!(
        building,
        SearchServiceStatus::UserIndexBuilding { priority_ready: true, user_volumes: 2, user_entries: 4200 }
    );
    assert!(building.has_index() && building.is_indexing() && !building.show_gentle_banner());

    let ready = parse_search_status_response(body);
    assert_eq!(ready, SearchServiceStatus::UserIndexReady { user_volumes: 2, user_entries: 4200 });
    assert!(ready.has_index() && ready.is_full_ready() && !ready.is_indexing() && !ready.show_gentle_banner());

    let legacy = parse_search_status_response(br#"{"ok":true,"mftVolumes":0}"#);
    assert_eq!(legacy, SearchServiceStatus::UserModePipe);
    assert!(legacy.has_index() && !legacy.is_indexing() && !legacy.show_gentle_banner());

    let mft = parse_search_status_response(br#"{"ok":true,"mftVolumes":3,"userFullReady":false}"#);
    assert_eq!(mft, SearchServiceStatus::MftReady { mft_volumes: 3 });
    assert!(mft.is_full_ready() && !mft.is_indexing());

    // Low-intrusion i18n progress only when cold-building; empty query remains strictly 58px.
    for code in ["zh", "en", "de", "fr", "ar"] {
        let cat = I18nCatalog::load(code);
        let (ok, msg) = super::i18n::format_indexing_progress(&cat, &building).expect("progress");
        assert!(ok && !msg.is_empty());
        assert!(super::i18n::format_indexing_progress(&cat, &ready).is_none());
    }
    assert_eq!(compute_search_window_height(false, 0, true), SEARCH_COMPACT_H);
}

#[test]
fn cold_requery_throttle_cancel_and_stale_result_guard() {
    use super::session::*;
    use std::time::Duration;

    assert!((1000..=2000).contains(&COLD_REQUERY_INTERVAL.as_millis()));
    let building = SearchServiceStatus::UserIndexBuilding {
        priority_ready: true,
        user_volumes: 1,
        user_entries: 1200,
    };
    let ready = SearchServiceStatus::UserIndexReady { user_volumes: 2, user_entries: 9800 };
    let t0 = Instant::now();
    let mut ctrl = ColdRequeryController::new(true);

    // Empty query, :port, and =math never schedule index requery.
    ctrl.on_query_changed("", None);
    assert!(!ctrl.should_poll(&building));
    ctrl.on_query_changed(":port 8080", None);
    assert!(!ctrl.should_poll(&building));
    ctrl.on_query_changed("=128 + 64", None);
    assert!(!ctrl.should_poll(&building));

    // Visible Omni query schedules throttled poll until UserIndexReady.
    let g1 = ctrl.on_query_changed("quarterly report", None);
    let (p1, qg1) = ctrl.start_poll_cycle(&building).expect("poll starts");
    assert_eq!(qg1, g1);
    let (act1, tick1) = ctrl.on_status_tick(p1, g1, &building, &building, t0);
    assert_eq!(act1, ColdTickAction::RequeryAndContinue);
    let tick1 = tick1.unwrap();
    assert_eq!(ctrl.next_delay(t0), COLD_REQUERY_INTERVAL);
    assert_eq!(ctrl.next_delay(t0 + Duration::from_millis(500)), Duration::from_millis(1000));

    // Newer rev wins; older rev or older gen cannot overwrite.
    assert!(ctrl.accept_results(g1, tick1.rev, "quarterly report", None));
    assert!(!ctrl.accept_results(g1, 1, "quarterly report", None));

    // Completion triggers one final requery then stops.
    let (act2, tick2) = ctrl.on_status_tick(p1, g1, &building, &ready, t0 + COLD_REQUERY_INTERVAL);
    assert_eq!(act2, ColdTickAction::RequeryOnceAndStop);
    assert!(ctrl.accept_results(g1, tick2.unwrap().rev, "quarterly report", None));
    assert!(!ctrl.should_poll(&ready));

    // Query change, hide, and exit cancel immediately and block stale results.
    let g2 = ctrl.on_query_changed("other query", None);
    assert!(!ctrl.accept_results(g1, 99, "quarterly report", None));
    let (p2, _) = ctrl.start_poll_cycle(&building).expect("poll g2");
    ctrl.on_hide();
    assert_eq!(ctrl.on_status_tick(p2, g2, &building, &building, t0).0, ColdTickAction::Cancel);
    assert!(!ctrl.accept_results(g2, 2, "other query", None));
    ctrl.on_show();
    let (p3, _) = ctrl.start_poll_cycle(&building).expect("poll resumed");
    ctrl.on_exit();
    assert_eq!(ctrl.on_status_tick(p3, g2, &building, &building, t0).0, ColdTickAction::Cancel);
}

#[test]
fn arrow_hold_and_20x_space_preview_safe_while_allowing_space_queries() {
    use super::session::*;
    use std::path::PathBuf;
    use std::time::Duration;

    let mut guard = NavAndPreviewGuard::default();
    let t0 = Instant::now();
    let paths: Vec<PathBuf> = (0..20)
        .map(|i| PathBuf::from(if cfg!(windows) { format!(r"C:\Sandbox\file_{i}.txt") } else { format!("/sandbox/file_{i}.txt") }))
        .collect();

    // While typing, Space inserts into query (allows queries with spaces).
    assert_eq!(
        guard.decide_space(false, false, false, false, Some(&paths[0]), t0),
        SpaceDecision::InsertIntoQuery
    );
    // Ctrl+Space previews even while typing, but held Ctrl+Space is swallowed.
    assert_eq!(
        guard.decide_space(true, false, false, false, Some(&paths[0]), t0),
        SpaceDecision::Preview(paths[0].clone())
    );
    assert_eq!(
        guard.decide_space(true, false, false, true, Some(&paths[0]), t0),
        SpaceDecision::SwallowOnly
    );

    // Hold Down 20x + Up 20x safely wraps without panic and activates nav mode.
    for _ in 0..20 {
        assert!(guard.step_selection(1, paths.len(), true).is_some());
    }
    for _ in 0..20 {
        assert!(guard.step_selection(-1, paths.len(), true).is_some());
    }
    assert!(guard.result_nav_active && guard.selected_index < paths.len());

    // Holding Space 20x never floods QuickLook and never leaks spaces into query.
    for i in 0..20 {
        assert_eq!(
            guard.decide_space(false, false, false, true, Some(&paths[0]), t0 + Duration::from_millis(i * 30)),
            SpaceDecision::SwallowOnly
        );
    }

    // Alternating Down + Space 20x across distinct files dispatches all 20 safely.
    let mut opened = 0usize;
    for i in 0..20 {
        let idx = guard.step_selection(1, paths.len(), false).unwrap();
        let at = t0 + Duration::from_millis(300 + (i as u64) * 20);
        if matches!(guard.decide_space(false, false, false, false, Some(&paths[idx]), at), SpaceDecision::Preview(_)) {
            opened += 1;
        }
    }
    assert_eq!(opened, 20);

    // Same-path rapid bounce is coalesced; caret edit restores space typing.
    let t_bounce = t0 + Duration::from_secs(2);
    assert_eq!(guard.decide_space(false, false, false, false, Some(&paths[1]), t_bounce), SpaceDecision::Preview(paths[1].clone()));
    assert_eq!(guard.decide_space(false, false, false, false, Some(&paths[1]), t_bounce + Duration::from_millis(40)), SpaceDecision::SwallowOnly);
    assert_eq!(guard.decide_space(false, false, false, false, Some(&paths[1]), t_bounce + SAME_PATH_PREVIEW_COOLDOWN), SpaceDecision::Preview(paths[1].clone()));
    guard.on_caret_or_edit_key();
    assert_eq!(guard.decide_space(false, false, false, false, Some(&paths[1]), t_bounce + Duration::from_secs(1)), SpaceDecision::InsertIntoQuery);
}

#[test]
fn space_separated_query_matches_multi_token_filenames() {
    let sandbox = nu02_sandbox("unit-space-query");
    let _ = std::fs::remove_dir_all(&sandbox);
    std::fs::create_dir_all(&sandbox).expect("mkdir space query sandbox");
    std::fs::write(sandbox.join("My_2026_Quarterly_Report.txt"), b"ok").expect("write file");
    let snap = build_fallback_snapshot(&[sandbox], 64);
    let hits = match_fallback_snapshot(&snap, "my report", 10);
    assert!(
        !hits.is_empty(),
        "space-separated query 'my report' must match multi-token filename"
    );
}
