// Purpose: Unit tests for central popup focus-dismiss, Search+QuickLook group, and warm routing.
// Entry: cargo test --manifest-path ui_host/gpui_shell/Cargo.toml --lib -- focus_dismiss::tests
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/focus_dismiss_tests.rs (N-01 lifecycle).
// Ownership: Headless state-machine and source-contract checks with zero Win32 desktop mutation.
// Thread: Standard Rust test threads (single-threaded / offline cargo test harness).
// Failure: Any assertion failure indicates a regression in group blur, standby restore, or routing.

use super::*;
use crate::views::AuxiliarySurfaceKind as Kind;

#[cfg(windows)]
#[test]
fn synthetic_outside_click_hides_native_popup() {
    use windows::core::w;
    use windows::Win32::UI::WindowsAndMessaging::{
        CreateWindowExW, DestroyWindow, IsWindowVisible, ShowWindow, SW_SHOWNOACTIVATE,
        WS_EX_NOACTIVATE, WS_EX_TOOLWINDOW, WS_POPUP,
    };
    // Only our off-screen window. No global input injection or focus changes.
    let hwnd = unsafe {
        CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, w!("STATIC"), w!(""),
            WS_POPUP, -31000, -31000, 16, 16, None, None, None, None).unwrap()
    };
    let mut times = Vec::new();
    for kind in [Kind::OmniSearch, Kind::QuickLook, Kind::TrayBento,
                 Kind::SuperPanel, Kind::ClipboardDrawer].into_iter().cycle().take(50) {
        let mut tracker = DismissTracker::default();
        unsafe { let _ = ShowWindow(hwnd, SW_SHOWNOACTIVATE); }
        assert!(unsafe { IsWindowVisible(hwnd) }.as_bool());
        tracker.register(1, kind, Some(hwnd.0 as isize), true, 0);
        let pt = PointI32 { x: 0, y: 0 };
        let start = std::time::Instant::now();
        let ids = tracker.evaluate_outside_click(pt, win32_watch::root_hwnd_at_point(pt),
                                                 win32_watch::window_rect, 0);
        assert_eq!(ids, vec![1]);
        crate::standby::native_hide(&[hwnd]);
        assert!(!unsafe { IsWindowVisible(hwnd) }.as_bool());
        times.push(start.elapsed());
    }
    unsafe { DestroyWindow(hwnd).unwrap(); }
    times.sort();
    eprintln!("Synthetic decision to hidden (50 samples): p50 {:?}, p95 {:?}, max {:?}",
              times[24], times[47], times[49]);
}

#[test]
fn surface_groups_and_20ms_dismiss_budget() {
    assert!(ACTIVATE_SETTLE_MS < DISMISS_BUDGET_MS);
    assert!(DISMISS_BUDGET_MS <= 20);
    assert_eq!(NOACTIVATE_REVEAL_GRACE_MS, 0);
    assert!(GROUP_TRANSITION_GRACE_MS <= 20);
    assert_eq!(dismiss_group_for(Kind::OmniSearch), Some(DismissGroup::SearchQuickLook));
    assert_eq!(dismiss_group_for(Kind::QuickLook), Some(DismissGroup::SearchQuickLook));
    assert_eq!(dismiss_group_for(Kind::TrayBento), Some(DismissGroup::Tray));
    assert_eq!(dismiss_group_for(Kind::SuperPanel), Some(DismissGroup::SuperPanel));
    assert_eq!(dismiss_group_for(Kind::ClipboardDrawer), Some(DismissGroup::Clipboard));
    assert_eq!(dismiss_group_for(Kind::Ocr), None);
    assert_eq!(dismiss_group_for(Kind::TodoWindow), None);
    assert_eq!(dismiss_group_for(Kind::TranslatorWindow), None);
    assert_eq!(trigger_mode_for(DismissGroup::Clipboard), DismissTriggerMode::NoActivateOutsideClick);
    assert_eq!(trigger_mode_for(DismissGroup::SearchQuickLook), DismissTriggerMode::WindowActivation);
}

#[test]
fn search_and_quicklook_stay_open_within_group_and_hide_together_outside() {
    let mut tracker = DismissTracker::default();
    tracker.register(10, Kind::OmniSearch, Some(1001), true, 100);
    assert_eq!(tracker.on_activation_changed(10, true, 105), None);

    // Opening QuickLook from Search: Search deactivates while QuickLook is opening -> must NOT close.
    tracker.begin_opening(Kind::QuickLook, 200);
    let (group, gen1) = tracker.on_activation_changed(10, false, 205).expect("schedule settle");
    assert_eq!(group, DismissGroup::SearchQuickLook);
    assert!(tracker.evaluate_group_settle(group, gen1, Some(9999), None, 230).is_empty());

    // QuickLook finishes opening and becomes active.
    tracker.register(20, Kind::QuickLook, Some(2002), true, 240);
    tracker.end_opening(Kind::QuickLook, 240);
    assert_eq!(tracker.on_activation_changed(20, true, 245), None);

    // Switching focus from QuickLook back to Search must NOT dismiss either window.
    let (group, gen2) = tracker.on_activation_changed(20, false, 300).expect("schedule settle");
    assert_eq!(tracker.on_activation_changed(10, true, 305), None);
    assert!(tracker.evaluate_group_settle(group, gen2, Some(1001), Some(10), 330).is_empty());

    // Clicking outside both Search and QuickLook dismisses BOTH simultaneously.
    let (group, gen3) = tracker.on_activation_changed(10, false, 400).expect("schedule settle");
    let mut dismissed = tracker.evaluate_group_settle(group, gen3, Some(8888), None, 425);
    dismissed.sort_unstable();
    assert_eq!(dismissed, vec![10, 20]);
}

#[test]
fn explicit_deactivation_overrides_stale_handles_but_preserves_an_active_sibling() {
    let mut tracker = DismissTracker::default();
    tracker.register(10, Kind::OmniSearch, Some(1001), true, 100);
    tracker.register(20, Kind::QuickLook, Some(2002), true, 100);
    tracker.on_activation_changed(10, true, 105);
    let (group, gen) = tracker.on_activation_changed(10, false, 110).unwrap();
    // Windows may still report Search as the thread's active window while QuickLook gains focus.
    assert!(tracker.evaluate_group_settle(group, gen, Some(2002), Some(10), 135).is_empty());
    tracker.on_activation_changed(20, true, 140);
    let (group, gen) = tracker.on_activation_changed(20, false, 150).unwrap();
    // WM_ACTIVATE(WA_INACTIVE) has arrived, but both snapshots still name the losing HWND.
    let mut hidden = tracker.evaluate_group_settle(group, gen, Some(2002), Some(20), 175);
    hidden.sort_unstable();
    assert_eq!(hidden, vec![10, 20]);
}

#[test]
fn tray_and_superpanel_dismiss_on_blur_and_cancel_stale_settle_on_reactivate() {
    let mut tracker = DismissTracker::default();
    tracker.register(30, Kind::TrayBento, Some(3003), true, 100);
    tracker.register(40, Kind::SuperPanel, Some(4004), true, 100);
    tracker.on_activation_changed(30, true, 105);
    tracker.on_activation_changed(40, true, 110);

    // Tray blurs then immediately reactivates -> stale settle gen must be ignored.
    let (tg, tgen1) = tracker.on_activation_changed(30, false, 200).expect("tray settle");
    tracker.on_activation_changed(30, true, 210);
    assert!(tracker.evaluate_group_settle(tg, tgen1, Some(9999), None, 230).is_empty());

    // Genuine blur dismisses Tray.
    let (tg, tgen2) = tracker.on_activation_changed(30, false, 300).expect("tray settle");
    assert_eq!(tracker.evaluate_group_settle(tg, tgen2, Some(9999), None, 325), vec![30]);

    // Genuine blur dismisses SuperPanel.
    let (sg, sgen) = tracker.on_activation_changed(40, false, 400).expect("sp settle");
    assert_eq!(tracker.evaluate_group_settle(sg, sgen, Some(9999), None, 425), vec![40]);
}

#[test]
fn unpinned_noactivate_clipboard_dismisses_outside_and_stops_watcher_when_hidden_or_pinned() {
    let mut tracker = DismissTracker::default();
    // Prewarmed hidden clipboard MUST NOT arm any global watcher.
    tracker.register(50, Kind::ClipboardDrawer, Some(5005), false, 100);
    assert!(!tracker.needs_noactivate_watcher());

    // Revealed unpinned -> arms watcher and records target app foreground HWND (7777).
    tracker.mark_visible(50, true, 200);
    tracker.set_initial_foreground(DismissGroup::Clipboard, Some(7777));
    assert!(tracker.needs_noactivate_watcher());

    let clip_rect = |h: isize| {
        (h == 5005).then_some(RectI32 { left: 100, top: 100, right: 640, bottom: 740 })
    };

    // Click INSIDE clipboard must NOT dismiss.
    assert!(tracker.evaluate_outside_click(PointI32 { x: 250, y: 250 }, Some(5005), clip_rect, 300).is_empty());
    // Staying on initial target app foreground must NOT dismiss.
    assert!(tracker.evaluate_foreground_switch(7777, 300).is_empty());

    // Click OUTSIDE clipboard dismisses immediately after reveal grace.
    assert_eq!(
        tracker.evaluate_outside_click(PointI32 { x: 20, y: 20 }, Some(7777), clip_rect, 300),
        vec![50]
    );
    tracker.mark_dismissed(50);
    assert!(!tracker.needs_noactivate_watcher());

    // Warm restore: reveal again, pin drawer -> watcher disarms and outside click/Alt+Tab keep it open.
    tracker.mark_visible(50, true, 500);
    tracker.set_initial_foreground(DismissGroup::Clipboard, Some(7777));
    assert!(tracker.needs_noactivate_watcher());
    tracker.set_pinned(50, true, 520);
    assert!(!tracker.needs_noactivate_watcher());
    assert!(tracker.evaluate_outside_click(PointI32 { x: 10, y: 10 }, Some(7777), clip_rect, 600).is_empty());
    assert!(tracker.evaluate_foreground_switch(8888, 600).is_empty());

    // Unpin -> watcher re-arms and Alt+Tab foreground switch dismisses.
    tracker.set_pinned(50, false, 700);
    tracker.set_initial_foreground(DismissGroup::Clipboard, Some(7777));
    assert!(tracker.needs_noactivate_watcher());
    assert_eq!(tracker.evaluate_foreground_switch(8888, 800), vec![50]);
}

#[test]
fn warm_standby_restore_requires_native_show_after_sw_hide_without_racing_minimize() {
    // Previously hidden by SW_HIDE (not initial_placement, not iconic): MUST un-hide natively.
    assert!(needs_native_show_on_reveal(true, true, false, false, false));
    // Even if logical hidden flag already flipped, invisible non-iconic activated window needs show.
    assert!(needs_native_show_on_reveal(true, false, false, false, false));
    // First-time initial placement is handled by GPUI set_window_placement.
    assert!(!needs_native_show_on_reveal(true, true, true, false, false));
    // Minimized window is restored by GPUI activate() via SW_RESTORE.
    assert!(!needs_native_show_on_reveal(true, false, false, false, true));
    // Already visible window needs no extra ShowWindow.
    assert!(!needs_native_show_on_reveal(true, false, false, true, false));
    // Non-activating reveal (WS_EX_NOACTIVATE clipboard) uses apply_noactivate_style instead.
    assert!(!needs_native_show_on_reveal(false, true, false, false, false));
}

#[test]
fn surface_router_is_idempotent_single_flight_and_upgrades_prewarm_to_real() {
    let mut router = SurfaceRouter::default();
    assert_eq!(router.request(Kind::TrayBento, true), RouteDecision::DispatchNow);
    // Duplicate prewarm coalesces cleanly.
    assert_eq!(router.request(Kind::TrayBento, true), RouteDecision::Coalesced);
    // Real open arriving mid-prewarm upgrades pending replay to real (prewarming=false).
    assert_eq!(router.request(Kind::TrayBento, false), RouteDecision::Coalesced);
    assert_eq!(router.finish(Kind::TrayBento), Some(false));
    // Replaying real open now in-flight; a trailing prewarm must NOT schedule a second replay.
    assert_eq!(router.request(Kind::TrayBento, true), RouteDecision::Coalesced);
    assert_eq!(router.finish(Kind::TrayBento), None);
    // Idle again -> next request dispatches immediately.
    assert_eq!(router.request(Kind::TrayBento, false), RouteDecision::DispatchNow);
    assert_eq!(router.finish(Kind::TrayBento), None);
}

#[test]
fn borrowed_window_callbacks_never_probe_the_root_view() {
    // GPUI removes the window from its slot during handle.update. Home, OCR and Todo
    // never enter DismissTracker, so a lookup on a tracker miss would panic every time.
    let bridge = include_str!("focus_dismiss_gpui.rs");
    for name in [
        "on_window_revealed",
        "on_window_hidden",
        "set_surface_pinned",
        "handle_window_activation",
    ] {
        let (_, body) = bridge.split_once(&format!("fn {name}(")).unwrap();
        let (body, _) = body.split_once("\n}").unwrap();
        for lookup in ["ensure_attached(", "detect_surface_kind(", ".read::<", ".window(cx)"] {
            assert!(!body.contains(lookup), "{name} re-enters a borrowed window via {lookup}");
        }
    }

    let mut tracker = DismissTracker::default();
    tracker.register(1, Kind::OmniSearch, Some(1001), false, 0);
    tracker.register(2, Kind::Ocr, Some(1002), true, 0);
    tracker.register(3, Kind::TodoWindow, Some(1003), true, 0);
    for id in [0, 2, 3] {
        assert_eq!(tracker.mark_visible(id, true, 10), None);
        assert_eq!(tracker.mark_visible(id, false, 11), None);
    }
    tracker.mark_visible(1, true, 12);
    assert_eq!(tracker.visible_in_group(DismissGroup::SearchQuickLook), vec![1]);
}

#[test]
fn shell_and_secondary_menu_lifecycle_contracts_are_wired() {
    let root = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("src");
    let shell = std::fs::read_to_string(root.join("shell_view.rs")).unwrap();
    let nav = std::fs::read_to_string(root.join("views/nav.rs")).unwrap();
    let tray = std::fs::read_to_string(root.join("views/tray.rs")).unwrap();
    let superpanel = std::fs::read_to_string(root.join("views/superpanel.rs")).unwrap();
    let ocr = std::fs::read_to_string(root.join("views/ocr.rs")).unwrap();
    let clipboard = std::fs::read_to_string(root.join("views/clipboard.rs")).unwrap();

    // Ctrl+K command palette & shell overlays must dismiss on window focus loss and stop card click bubble.
    assert!(shell.contains("observe_window_activation"), "CoopShellView missing blur observer");
    assert!(nav.contains("stop_propagation"), "command palette card must stop click bubbling");
    // Tray & SuperPanel must register with standby/central close handler instead of raw remove_window.
    assert!(tray.contains("install_close_handler"), "tray must register with standby/focus");
    assert!(tray.contains("prepare_window"), "tray must call prepare_window");
    assert!(superpanel.contains("install_close_handler"), "superpanel must register with standby/focus");
    assert!(superpanel.contains("views::dismiss("), "superpanel must dismiss via standby");
    // OCR secondary dropdown menus must dismiss when OCR window loses focus.
    assert!(ocr.contains("observe_window_activation"), "OcrView missing blur observer for secondary menus");
    // Clipboard must support drawer pin toggle for unpinned WS_EX_NOACTIVATE auto-dismiss.
    assert!(clipboard.contains("drawer_pinned"), "ClipboardDrawerView missing drawer_pinned state");
    // OmniSearch must hook dismiss cleanup and guard opening/transition without blocking warmup.
    let search = std::fs::read_to_string(root.join("views/search.rs")).unwrap();
    assert!(search.contains("register_dismiss_hook"), "OmniSearchView missing register_dismiss_hook");
    assert!(search.contains("begin_surface_opening"), "OmniSearchView missing begin_surface_opening");
    assert!(search.contains("end_surface_opening"), "OmniSearchView missing end_surface_opening");
    assert!(search.contains("notify_group_transition"), "OmniSearchView missing notify_group_transition");
}

#[test]
fn reveal_during_open_resumes_blur_even_when_the_original_timer_is_stale() {
    let mut tracker = DismissTracker::default();
    tracker.register(10, Kind::OmniSearch, Some(1001), true, 100);
    tracker.register(20, Kind::QuickLook, Some(2002), false, 100);
    tracker.on_activation_changed(10, true, 105);
    let (group, stale) = tracker.on_activation_changed(10, false, 110).unwrap();
    tracker.begin_opening(Kind::QuickLook, 112);
    assert_eq!(tracker.mark_visible(20, true, 115), None);
    assert_eq!(
        tracker.evaluate_group_settle_outcome(group, stale, Some(9999), None, 135),
        SettleOutcome::NoAction
    );
    let (resumed, gen, delay) = tracker
        .end_opening(Kind::QuickLook, 140)
        .expect("the reveal invalidated the only scheduled blur check");
    assert_eq!((resumed, delay), (group, ACTIVATE_SETTLE_MS));
    let mut ids = tracker.evaluate_group_settle(group, gen, Some(9999), None, 140 + delay);
    ids.sort_unstable();
    assert_eq!(ids, vec![10, 20]);
}

#[test]
fn rapid_switch_then_outside_click_retries_after_grace_and_open_end() {
    let mut tracker = DismissTracker::default();
    tracker.register(10, Kind::OmniSearch, Some(1001), true, 100);
    tracker.register(20, Kind::QuickLook, Some(2002), false, 100);
    assert_eq!(tracker.on_activation_changed(10, true, 105), None);

    // Hidden-reused QuickLook revealed while user clicks outside before grace ends:
    // settle at t=215 (< transition_until 223) must request RetryAfter, then dismiss both.
    tracker.mark_visible(20, true, 205);
    let (group, gen1) = tracker.on_activation_changed(10, false, 208).expect("schedule settle");
    assert_eq!(
        tracker.evaluate_group_settle_outcome(group, gen1, Some(9999), None, 215),
        SettleOutcome::RetryAfter(8)
    );
    let SettleOutcome::Dismiss(mut ids) =
        tracker.evaluate_group_settle_outcome(group, gen1, Some(9999), None, 223)
    else {
        panic!("expected group dismissal after grace elapsed");
    };
    ids.sort_unstable();
    assert_eq!(ids, vec![10, 20]);
    tracker.mark_dismissed(10);
    tracker.mark_dismissed(20);

    // Cold open: blur arrives while QuickLook is still opening -> WaitForOpen, then end_opening
    // schedules follow-up settle which dismisses both if QuickLook never activated.
    tracker.mark_visible(10, true, 400);
    tracker.on_activation_changed(10, true, 405);
    tracker.begin_opening(Kind::QuickLook, 500);
    let (group, gen2) = tracker.on_activation_changed(10, false, 505).expect("blur during open");
    assert_eq!(
        tracker.evaluate_group_settle_outcome(group, gen2, Some(9999), None, 530),
        SettleOutcome::WaitForOpen
    );
    let (end_group, gen3, delay) = tracker
        .end_opening(Kind::QuickLook, 540)
        .expect("end_opening must resume deferred settle");
    assert_eq!((end_group, delay), (DismissGroup::SearchQuickLook, ACTIVATE_SETTLE_MS));
    assert_eq!(
        tracker.evaluate_group_settle_outcome(end_group, gen3, Some(9999), None, 550),
        SettleOutcome::Dismiss(vec![10])
    );
}

#[test]
fn no_active_window_sibling_hide_and_warmup_preserve_search_quicklook_invariants() {
    let mut tracker = DismissTracker::default();
    // Warmup pre-registers hidden OmniSearch without affecting visible QuickLook.
    tracker.register(20, Kind::QuickLook, Some(2002), true, 100);
    tracker.on_activation_changed(20, true, 105);
    tracker.register(10, Kind::OmniSearch, Some(1001), false, 110);
    assert_eq!(tracker.on_activation_changed(10, false, 112), None);

    // Reveal prewarmed Search and activate it; QuickLook's stale active bit must clear.
    tracker.mark_visible(10, true, 200);
    assert_eq!(tracker.on_activation_changed(10, true, 205), None);

    // No active window anywhere (live_fg=None, gpui_active=None) must dismiss both visible windows.
    let (group, gen1) = tracker.on_activation_changed(10, false, 300).expect("blur to none");
    let mut dismissed = tracker.evaluate_group_settle(group, gen1, None, None, 325);
    dismissed.sort_unstable();
    assert_eq!(dismissed, vec![10, 20]);
    tracker.mark_dismissed(10);
    tracker.mark_dismissed(20);

    // Hidden reuse of both windows, then dismissing QuickLook while Windows gives focus to
    // no window (or external app) must schedule a sibling settle to clean up orphaned Search.
    tracker.mark_visible(10, true, 500);
    tracker.mark_visible(20, true, 505);
    tracker.on_activation_changed(20, true, 510);
    let (s_group, s_gen) = tracker
        .mark_visible(20, false, 600)
        .expect("hiding active sibling must schedule orphan check");
    assert_eq!(s_group, DismissGroup::SearchQuickLook);
    // If Search regained focus, settle is a no-op; if no active window, Search dismisses.
    assert!(tracker.evaluate_group_settle(s_group, s_gen, Some(1001), Some(10), 625).is_empty());
    assert_eq!(tracker.evaluate_group_settle(s_group, s_gen, None, None, 625), vec![10]);
    tracker.mark_dismissed(10);

    // Rapid switch where Search blurs BEFORE hidden-reused QuickLook reveals and user clicks
    // outside: mark_visible(20, true) must carry forward pending blur instead of dropping it.
    tracker.mark_visible(10, true, 700);
    tracker.on_activation_changed(10, true, 705);
    let _ = tracker.on_activation_changed(10, false, 710).expect("blur");
    let (r_group, r_gen) = tracker
        .mark_visible(20, true, 712)
        .expect("reveal during pending blur must schedule post-grace check");
    assert_eq!(r_group, DismissGroup::SearchQuickLook);
    assert_eq!(
        tracker.evaluate_group_settle_outcome(r_group, r_gen, Some(9999), None, 720),
        SettleOutcome::RetryAfter(10)
    );
    let SettleOutcome::Dismiss(mut both) =
        tracker.evaluate_group_settle_outcome(r_group, r_gen, Some(9999), None, 730)
    else {
        panic!("expected both windows dismissed when neither activated after grace");
    };
    both.sort_unstable();
    assert_eq!(both, vec![10, 20]);
    tracker.mark_dismissed(10);
    tracker.mark_dismissed(20);

    // Destroy-mode close (unregister) of active QuickLook while Search stays visible must also
    // schedule orphan check for Search.
    tracker.mark_visible(10, true, 900);
    tracker.mark_visible(20, true, 902);
    tracker.on_activation_changed(20, true, 905);
    let (u_group, u_gen) = tracker
        .unregister(20, 920)
        .expect("closing active sibling must schedule orphan check");
    assert_eq!(tracker.evaluate_group_settle(u_group, u_gen, None, None, 930), vec![10]);
}

#[test]
fn outside_click_has_zero_grace_for_all_transient_popups_and_rescues_group_siblings() {
    let mut tracker = DismissTracker::default();
    tracker.register(10, Kind::OmniSearch, Some(1001), true, 100);
    tracker.register(20, Kind::QuickLook, Some(2002), true, 100);
    tracker.register(30, Kind::TrayBento, Some(3003), true, 100);
    assert!(tracker.needs_noactivate_watcher());

    let rects = |h: isize| match h {
        1001 => Some(RectI32 { left: 100, top: 100, right: 780, bottom: 420 }),
        2002 => Some(RectI32 { left: 800, top: 100, right: 1640, bottom: 720 }),
        3003 => Some(RectI32 { left: 1500, top: 600, right: 1860, bottom: 1000 }),
        _ => None,
    };

    // Immediate click (dt = 0ms!) inside QuickLook rescues Search+QuickLook, dismisses Tray.
    assert_eq!(
        tracker.evaluate_outside_click(PointI32 { x: 900, y: 200 }, Some(2002), rects, 100),
        vec![30]
    );
    tracker.mark_dismissed(30);

    // Immediate click (dt = 0ms!) outside both Search and QuickLook dismisses both at once.
    let mut both =
        tracker.evaluate_outside_click(PointI32 { x: 10, y: 10 }, Some(9999), rects, 100);
    both.sort_unstable();
    assert_eq!(both, vec![10, 20]);
    tracker.mark_dismissed(10);
    tracker.mark_dismissed(20);
    assert!(!tracker.needs_noactivate_watcher());
}
