// Purpose: Test shell keyboard handling and grouped sidebar geometry.
// Entry: cargo test -p coop_gpui_shell
// Scope: Parent shell view state, no windows or host IPC.
// Thread: Rust unit test thread.
// Ownership: Test-local state only.
// Failure: A wrong route, position or key repeat fails the suite.

use super::*;

#[test]
fn ctrl_k_consumes_repeats_without_toggling_or_resetting_the_palette() {
    let mut palette = CommandPaletteState::default();
    let mut ev = KeyDownEvent {
        keystroke: Default::default(),
        is_held: false,
        prefer_character_input: false,
    };
    ev.keystroke.key = "k".into();
    ev.keystroke.modifiers.control = true;
    assert!(handle_palette_shortcut(&mut palette, &ev));
    assert!(palette.open);
    palette.push_str("test");
    ev.is_held = true;
    assert!(handle_palette_shortcut(&mut palette, &ev));
    assert!(palette.open);
    assert_eq!(palette.query, "test");
    ev.is_held = false;
    assert!(handle_palette_shortcut(&mut palette, &ev));
    assert!(!palette.open);
    ev.is_held = true;
    assert!(handle_palette_shortcut(&mut palette, &ev));
    assert!(!palette.open);
    ev.keystroke.modifiers.control = false;
    assert!(!handle_palette_shortcut(&mut palette, &ev));
}

#[test]
fn navigation_geometry_includes_one_group_and_no_footer_gap() {
    use crate::catalog::NAV_ITEMS;
    for (i, (id, center)) in [
        ("home", 19.),
        ("capture", 97.),
        ("search", 137.),
        ("translate", 177.),
        ("input", 217.),
        ("window", 257.),
        ("settings", 297.),
    ]
    .into_iter()
    .enumerate()
    {
        let route = ShellRoute::from_arg(id);
        assert_eq!(route, NAV_ITEMS[i].route);
        assert_eq!(route.id(), id);
        assert_eq!(
            CoopShellView::nav_indicator_y_for_index(i) + NAV_INDICATOR_HEIGHT_PX * 0.5,
            center
        );
    }
}
