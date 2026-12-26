// Purpose: 40x20 tactile toggle switch with hover expand and active press elongation.
// Entry: coop_switch(), SWITCH_WIDTH_PX, SWITCH_HEIGHT_PX.
// Scope: L5 ui_host/gpui_shell form controls respecting Clay/Blue dual-theme tokens.
// Ownership: Stateless GPUI switch element builder.
// Thread: UI-Thread GPUI render pass.
// Failure: Pure visual builder; invalid states are impossible by bool typing.

use gpui_kit::{
    div, px, ElementId, InteractiveElement, ParentElement, Stateful, StatefulInteractiveElement as _, Styled as _,
};

use crate::theme::CoopThemeTokens;

pub const SWITCH_WIDTH_PX: f32 = 40.0;
pub const SWITCH_HEIGHT_PX: f32 = 20.0;
pub const SWITCH_THUMB_BASE_PX: f32 = 12.0;
pub const SWITCH_THUMB_HOVER_PX: f32 = 14.0;
pub const SWITCH_THUMB_ACTIVE_W_PX: f32 = 17.0;

/// Size the thumb from the entire track's interaction state, including its empty half.
pub fn coop_switch(
    id: impl Into<ElementId>,
    checked: bool,
    pressed: bool,
    tokens: &CoopThemeTokens,
) -> Stateful<gpui_kit::Div> {
    const TRACK: &str = "coop-switch";
    let diameter = if checked || pressed {
        SWITCH_THUMB_HOVER_PX
    } else {
        SWITCH_THUMB_BASE_PX
    };
    let width = if pressed { SWITCH_THUMB_ACTIVE_W_PX } else { diameter };
    let mut track = div()
        .id(id)
        .group(TRACK)
        .tab_index(0)
        .cursor_pointer()
        .flex()
        .items_center()
        .flex_shrink_0()
        .w(px(SWITCH_WIDTH_PX))
        .h(px(SWITCH_HEIGHT_PX))
        .rounded(px(SWITCH_HEIGHT_PX * 0.5));
    track = if checked {
        track.justify_end().pr(px(3.0)).bg(tokens.accent)
            .hover(|s| s.bg(tokens.accent.opacity(0.9)))
            .focus_visible(|s| s.border_1().border_color(tokens.text).pr(px(2.0)))
    } else {
        track.pl(px(3.0)).bg(tokens.switch_off_track)
            .border_1().border_color(tokens.text_2)
            .hover(|s| s.border_color(tokens.text))
            .focus_visible(|s| s.border_color(tokens.text).bg(tokens.tile))
    };
    track.child(
        div()
            .id("thumb")
            .w(px(width))
            .h(px(diameter))
            .rounded(px(7.0))
            .bg(if checked { tokens.switch_on_thumb } else { tokens.text_2 })
            .group_hover(TRACK, |s| s.w(px(width.max(SWITCH_THUMB_HOVER_PX)))
                .h(px(SWITCH_THUMB_HOVER_PX)))
            .group_active(TRACK, |s| s.w(px(SWITCH_THUMB_ACTIVE_W_PX))
                .h(px(SWITCH_THUMB_HOVER_PX))),
    )
}
