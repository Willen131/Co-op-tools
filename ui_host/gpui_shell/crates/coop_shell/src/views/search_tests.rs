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
fn frame_query_batch_collapses_prefixes_and_invalidates_stale_results() {
    use super::session::{ColdRequeryController, FrameQueryBatch};

    let mut cold = ColdRequeryController::new(true);
    let mut batch = FrameQueryBatch::default();
    let mut tickets = Vec::new();
    let mut applied = Vec::new();
    let mut seqs = Vec::new();
    let mut input = String::new();
    for ch in "wuxsample".chars() {
        input.push(ch);
        let seq = cold.on_query_changed(&input, None);
        seqs.push(seq);
        tickets.push(batch.enqueue(seq));
        assert!(!batch.results_current(seq));
    }
    assert!(tickets.iter().all(|ticket| *ticket == tickets[0]));
    let final_seq = *seqs.last().unwrap();
    assert!(batch.is_pending());
    // A single callback slot at the native queue boundary commits the final
    // generation; an empty queue (even one character) closes the turn.
    applied.push(batch.take_frame(tickets[0]).unwrap());
    batch.mark_applied(final_seq, true);
    assert_eq!(applied, vec![final_seq], "one contiguous native input burst must never commit an intermediate height");
    assert!(!batch.is_pending());
    assert_eq!(batch.take_frame(tickets[0]), None);
    assert!(!cold.accept_results(seqs[0], 1, "w", None));
    assert!(cold.accept_results(final_seq, 1, "wuxsample", None));
}

#[test]
fn frame_query_batch_flush_hide_and_single_key_do_not_replay_stale_work() {
    use super::session::FrameQueryBatch;

    let mut batch = FrameQueryBatch::default();
    let first = batch.enqueue(1);
    assert_eq!(batch.take_frame(first), Some(1), "single edit settles at the immediate empty queue boundary");
    assert!(!batch.is_pending());
    assert_eq!(batch.take_frame(first), None);
    let second = batch.enqueue(2);
    assert_eq!(batch.enqueue(3), second);
    assert_eq!(batch.take_now(), Some(3), "result consumer gets newest generation");
    let third = batch.enqueue(4);
    assert_eq!(batch.enqueue(5), third);
    assert_eq!(batch.take_frame(second), None, "old callback cannot consume new pending work");
    assert_eq!(batch.take_frame(third), Some(5));
    let before_hide = batch.enqueue(6);
    assert_eq!(batch.enqueue(7), before_hide);
    batch.cancel();
    assert_eq!(batch.take_now(), None);
    let after_show = batch.enqueue(8);
    assert_eq!(batch.enqueue(9), after_show);
    assert_eq!(batch.take_frame(before_hide), None);
    assert_eq!(batch.take_frame(after_show), Some(9));
}

#[test]
fn frame_query_batch_failed_or_cancelled_callback_never_marks_results_current() {
    use super::session::FrameQueryBatch;

    let mut batch = FrameQueryBatch::default();
    let first = batch.enqueue(1);
    assert_eq!(batch.take_frame(first), Some(1));
    batch.mark_applied(1, true);
    assert!(batch.results_current(1));
    let next = batch.enqueue(2);
    assert!(!batch.results_current(2));
    assert_eq!(batch.take_frame(next), Some(2));
    // A generation/visibility failure in the callback discards its ticket.
    // A later key still must not act on old results.
    assert_eq!(batch.take_now(), None);
    assert!(!batch.results_current(2));
    assert_eq!(batch.applied_generation(), 1);
    let next = batch.enqueue(3);
    assert_eq!(batch.take_frame(next), Some(3));
    batch.mark_applied(3, true);
    assert!(batch.results_current(3));
    let cancelled = batch.enqueue(4);
    batch.cancel();
    assert_eq!(batch.take_frame(cancelled), None);
    assert!(!batch.results_current(4));
    assert_eq!(batch.applied_generation(), 3);
    let resumed = batch.enqueue(5);
    assert_eq!(batch.take_frame(resumed), Some(5));
    batch.mark_applied(5, true);
    assert!(batch.results_current(5));
}

#[test]
fn frame_query_batch_rejects_stale_rendered_file_and_port_actions() {
    use super::session::rendered_row_matches;
    let path = std::path::PathBuf::from("sample.txt");
    let first = SearchResultItem {
        id: "same-row".into(),
        category: SearchCategory::Files,
        title: "sample.txt".into(),
        subtitle: String::new(),
        badge: "File".into(),
        icon: "file".into(),
        system_icon: None,
        highlight: None,
        path: Some(path.clone()),
        line: None,
        protected: false,
        action: SearchAction::OpenFile(path),
    };
    assert!(rendered_row_matches(1, 1, Some(&first), &first));
    assert!(!rendered_row_matches(2, 1, Some(&first), &first));
    assert!(!rendered_row_matches(1, 1, None, &first));
    let mut other = first.clone();
    other.path = Some(std::path::PathBuf::from("another.txt"));
    assert!(!rendered_row_matches(1, 1, Some(&other), &first));
    let mut port = first.clone();
    port.category = SearchCategory::Processes;
    port.path = None;
    port.action = SearchAction::OpenPortKiller {query:"8080".into(), pid:42, protected:false};
    let mut replaced_port = port.clone();
    replaced_port.action = SearchAction::OpenPortKiller {query:"8080".into(), pid:43, protected:false};
    assert!(!rendered_row_matches(1, 1, Some(&replaced_port), &port));
    replaced_port = port.clone();
    replaced_port.protected = true;
    assert!(!rendered_row_matches(1, 1, Some(&replaced_port), &port));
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

fn fallback_fixture_entry(name: &str, category: SearchCategory) -> FallbackIndexEntry {
    FallbackIndexEntry {
        name: name.to_string(),
        lower_name: name.to_ascii_lowercase(),
        parent_display: "fallback-fixture".to_string(),
        path: std::path::Path::new("fallback-fixture").join(name),
        category,
        is_app: category == SearchCategory::Apps,
        is_dir: false,
    }
}

fn fallback_fixture_pipe(tag: &str) -> String {
    format!(r"\\.\pipe\CoopTools.NU02.{tag}.{}", std::process::id())
}

#[test]
fn fallback_app_filter_survives_file_hit_limit() {
    let mut snapshot: Vec<_> = (0..65)
        .map(|i| fallback_fixture_entry(&format!("nu02zzmarker_{i}.txt"), SearchCategory::Files))
        .collect();
    let app = fallback_fixture_entry("nu02zzmarker.exe", SearchCategory::Apps);
    snapshot.push(app.clone());

    let order = CategoryOrder::default();
    let i18n = I18nCatalog::load("en");
    let instant = run_instant_local_search_i18n(
        "NU02ZZMARKER", &snapshot, &order, Some(SearchCategory::Apps), &i18n,
    );
    let (background, unavailable) = run_background_search_i18n(
        "NU02ZZMARKER", &fallback_fixture_pipe("snapshot-filter"), &snapshot, &[],
        &order, Some(SearchCategory::Apps), &i18n,
    );
    assert!(!unavailable);
    assert_eq!((instant.len(), background.len()), (1, 1),
        "unrelated files must not consume the Apps category's 60-hit limit");
    for hits in [instant, background] {
        let hit = &hits[0];
        assert_eq!(hit.category, SearchCategory::Apps);
        assert_eq!(hit.path.as_ref(), Some(&app.path));
        assert_eq!(hit.action, SearchAction::OpenFile(app.path.clone()));
    }
}

#[test]
fn fallback_cold_scan_filters_before_limit() {
    let sandbox = nu02_sandbox("fallback-cold-category");
    let apps = sandbox.join("apps");
    let files = sandbox.join("files");
    std::fs::create_dir_all(&apps).expect("create app fixture root");
    std::fs::create_dir_all(&files).expect("create file fixture root");
    let app = apps.join("nu02zzmarker.exe");
    std::fs::write(&app, b"fixture, not executable").expect("create app fixture");
    for i in 0..65 {
        std::fs::write(files.join(format!("nu02zzmarker_{i}.txt")), b"fixture")
            .expect("create file fixture");
    }

    // The fallback scanner visits roots in reverse order, so the matching files
    // fill 60 slots before it sees the app, independently of read_dir ordering.
    let (hits, unavailable) = run_background_search_i18n(
        "nu02zzmarker", &fallback_fixture_pipe("cold-filter"), &[], &[apps, files],
        &CategoryOrder::default(), Some(SearchCategory::Apps), &I18nCatalog::load("en"),
    );
    assert!(!unavailable);
    assert_eq!(hits.len(), 1, "cold fallback must not lose the only matching app");
    assert_eq!(hits[0].category, SearchCategory::Apps);
    assert_eq!(hits[0].path.as_ref(), Some(&app));
}

#[test]
fn fallback_zero_hit_limit_returns_empty() {
    let sandbox = nu02_sandbox("fallback-zero-limit");
    std::fs::create_dir_all(&sandbox).expect("create zero-limit fixture root");
    std::fs::write(sandbox.join("nu02zzmarker.txt"), b"fixture").expect("create matching file");
    let entry = fallback_fixture_entry("nu02zzmarker.txt", SearchCategory::Files);
    let cached = match_fallback_snapshot(&[entry], "nu02zzmarker", 0);
    let cold = scan_local_fallback_roots(&[sandbox], "nu02zzmarker", 0);
    assert_eq!((cached.len(), cold.len()), (0, 0), "zero hit budget must not return an item");
}

#[test]
fn fallback_category_limits_stable_order_and_page_navigation() {
    use super::session::NavAndPreviewGuard;

    let mut snapshot: Vec<_> = (0..65)
        .map(|i| fallback_fixture_entry(&format!("nu02zzmarker_file{i:02}.txt"), SearchCategory::Files))
        .collect();
    snapshot.extend((0..65).map(|i|
        fallback_fixture_entry(&format!("nu02zzmarker_app{i:02}.exe"), SearchCategory::Apps)));
    let i18n = I18nCatalog::load("en");
    let order = CategoryOrder::default();
    let all = run_instant_local_search_i18n("nu02zzmarker", &snapshot, &order, None, &i18n);
    let apps = run_instant_local_search_i18n(
        "nu02zzmarker", &snapshot, &order, Some(SearchCategory::Apps), &i18n,
    );
    snapshot.reverse();
    let files = run_instant_local_search_i18n(
        "nu02zzmarker", &snapshot, &order, Some(SearchCategory::Files), &i18n,
    );

    assert_eq!(all.len(), 60);
    assert_eq!(apps.len(), 60);
    assert_eq!(files.len(), 60);
    assert!(all.iter().all(|item| item.category == SearchCategory::Files));
    assert!(apps.iter().all(|item| item.category == SearchCategory::Apps));
    assert!(files.iter().all(|item| item.category == SearchCategory::Files));
    assert_eq!((all[0].title.as_str(), all[59].title.as_str()),
        ("nu02zzmarker_file00.txt", "nu02zzmarker_file59.txt"));
    assert_eq!((apps[0].title.as_str(), apps[59].title.as_str()),
        ("nu02zzmarker_app00.exe", "nu02zzmarker_app59.exe"));
    assert_eq!((files[0].title.as_str(), files[59].title.as_str()),
        ("nu02zzmarker_file64.txt", "nu02zzmarker_file05.txt"));

    let mixed = [
        fallback_fixture_entry("nu02zzmarker_file2.txt", SearchCategory::Files),
        fallback_fixture_entry("nu02zzmarker_app2.exe", SearchCategory::Apps),
        fallback_fixture_entry("nu02zzmarker_file1.txt", SearchCategory::Files),
        fallback_fixture_entry("nu02zzmarker_app1.exe", SearchCategory::Apps),
    ];
    let default = run_instant_local_search_i18n("nu02zzmarker", &mixed, &order, None, &i18n);
    let mut custom = order.clone();
    assert!(custom.reorder(SearchCategory::Files, SearchCategory::Apps));
    let reordered = run_instant_local_search_i18n("nu02zzmarker", &mixed, &custom, None, &i18n);
    assert_eq!(
        default.iter().map(|hit| hit.title.as_str()).collect::<Vec<_>>(),
        vec!["nu02zzmarker_app2.exe", "nu02zzmarker_app1.exe",
             "nu02zzmarker_file2.txt", "nu02zzmarker_file1.txt"],
    );
    assert_eq!(
        reordered.iter().map(|hit| hit.title.as_str()).collect::<Vec<_>>(),
        vec!["nu02zzmarker_file2.txt", "nu02zzmarker_file1.txt",
             "nu02zzmarker_app2.exe", "nu02zzmarker_app1.exe"],
    );

    // Page keys use the same navigation guard as arrows, with a page-sized step.
    let mut nav = NavAndPreviewGuard::default();
    nav.selected_index = 53;
    assert_eq!(nav.step_selection(7, apps.len(), false), Some(0));
    assert_eq!(nav.step_selection(-7, apps.len(), false), Some(53));
    nav.clamp_selection(reordered.len());
    assert_eq!(nav.selected_index, 3);
}

#[test]
fn icon_lru_never_evicts_pending_and_keeps_recent_entries() {
    use super::IconCacheEntry;
    use std::collections::HashMap;

    let image = WireIcon::new("data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jRZkAAAAASUVORK5CYII=".into())
        .unwrap().image().unwrap();
    let mut cache = HashMap::from([
        ("pending".to_string(), IconCacheEntry::Pending { gen: 0 }),
        ("old-ready".to_string(), IconCacheEntry::Ready { image: image.clone(), last_used: 1 }),
        ("failed".to_string(), IconCacheEntry::Failed { last_used: 2 }),
        ("new-ready".to_string(), IconCacheEntry::Ready { image, last_used: 3 }),
    ]);
    assert!(OmniSearchView::evict_lru_icon(&mut cache));
    assert!(!cache.contains_key("old-ready"));
    assert!(cache.contains_key("failed") && cache.contains_key("new-ready"));
    assert!(OmniSearchView::evict_lru_icon(&mut cache));
    assert!(!cache.contains_key("failed"));
    assert!(cache.contains_key("new-ready"));
    assert!(OmniSearchView::evict_lru_icon(&mut cache));
    assert_eq!(cache.len(), 1);
    assert!(matches!(cache.get("pending"), Some(IconCacheEntry::Pending { gen: 0 })));
    assert!(!OmniSearchView::evict_lru_icon(&mut cache));
    assert_eq!(cache.len(), 1);
}

#[test]
fn c27_search_pending_query_expands_only_after_local_results_apply() {
    use super::session::FrameQueryBatch;
    let mut batch = FrameQueryBatch::default();
    for gen in 1..=9 {
        batch.enqueue(gen);
        assert!(!batch.presentation_expanded(true), "compact geometry still owns the visible result subtree");
    }
    assert_eq!(batch.take_now(), Some(9));
    batch.mark_applied(9, true);
    assert!(batch.presentation_expanded(true));
    batch.enqueue(10);
    assert!(batch.presentation_expanded(false), "while input is live, old results still own expanded geometry");
    assert_eq!(batch.take_now(), Some(10));
    batch.mark_applied(10, false);
    assert!(!batch.presentation_expanded(false));
}

#[test]
fn c27_search_probe_only_relayouts_on_real_footer_edges() {
    use super::probe::{ProbeImpact, probe_impact};
    let probing = SearchServiceStatus::OfflineNoService { reason: "probing".into() };
    let ready = SearchServiceStatus::UserModePipe;
    let building = |n| SearchServiceStatus::UserIndexBuilding { priority_ready: false, user_volumes: 1, user_entries: n };
    // Initial probe returning ready never had a visible footer; no redraw or monitor call.
    assert_eq!(probe_impact(&probing, &ready, true, false, true), ProbeImpact::None);
    assert_eq!(probe_impact(&ready, &building(10), true, false, false), ProbeImpact::Geometry);
    assert_eq!(probe_impact(&building(10), &ready, true, false, false), ProbeImpact::Geometry);
    assert_eq!(probe_impact(&building(10), &building(11), true, false, false), ProbeImpact::Paint);
    assert_eq!(probe_impact(&building(10), &building(10), true, false, true), ProbeImpact::None);
    // Explicit command feedback already owns the footer. Only an idle empty body can change text.
    assert_eq!(probe_impact(&ready, &building(10), true, true, true), ProbeImpact::Paint);
    assert_eq!(probe_impact(&ready, &building(10), true, true, false), ProbeImpact::None);
    assert_eq!(probe_impact(&ready, &building(10), false, false, true), ProbeImpact::None);
}
