// Purpose: Single-layer rounded-clipped inset list and GPUI uniform_list virtual scroll shell.
// Entry: coop_clipped_list_container(), coop_list_row(), coop_inset_divider(), coop_virtual_list_shell().
// Scope: Enforces zero box-in-box nesting, 14x18 padding, 70px/58px inset hairline dividers, and rounded clip.
// Ownership: L5 ui_host/gpui_shell list layout primitives.
// Thread: UI-Thread GPUI render pass.
// Failure: Clamps all padding and heights; never clips bottom text lines.

use std::ops::Range;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, uniform_list, AnyElement, App, Div, ElementId, InteractiveElement,
    ParentElement, SharedString, Stateful, StatefulInteractiveElement as _, Styled as _,
    UniformListScrollHandle, Window,
};

use crate::assets::coop_icon;
use crate::theme::{CoopThemeTokens, IconTileTone};
use crate::typography::{
    fpx, LH_BODY, LH_CAPTION, TYPE_BODY, TYPE_CAPTION, WEIGHT_UI_REGULAR,
};

pub const LIST_ROW_PAD_Y: f32 = 14.0;
pub const LIST_ROW_PAD_X: f32 = 18.0;
pub const LIST_BOTTOM_SAFE_PAD: f32 = 0.0;

/// Single-layer list card with strict rounded-corner clipping (no nested inner boxes).
pub fn coop_clipped_list_container(tokens: &CoopThemeTokens) -> Div {
    div()
        .flex()
        .flex_col()
        .w_full()
        .overflow_hidden()
        .rounded(px(tokens.radius_card))
        .bg(tokens.surface)
        .border_1()
        .border_color(tokens.line)
        .pb(px(LIST_BOTTOM_SAFE_PAD))
}

/// 1px hairline divider indented to text left edge (70px in Clay, 58px in Blue).
pub fn coop_inset_divider(tokens: &CoopThemeTokens) -> Div {
    coop_inset_divider_rtl(tokens, false)
}

/// RTL-aware 1px hairline divider indented to text reading-start edge.
pub fn coop_inset_divider_rtl(tokens: &CoopThemeTokens, rtl: bool) -> Div {
    div()
        .w_full()
        .flex_shrink_0()
        .when(rtl, |el| el.pr(px(tokens.list_divider_inset)))
        .when(!rtl, |el| el.pl(px(tokens.list_divider_inset)))
        .child(div().w_full().h(px(1.0)).bg(tokens.line))
}

/// Theme-aware list icon:
/// - Clay: 36x36 rounded-8px low-saturation tile + centered 19px SVG;
/// - Blue: zero tile background, pure 24px monochrome SVG matching --text.
pub fn coop_list_icon(icon_name: &str, tone: IconTileTone, tokens: &CoopThemeTokens) -> Div {
    let colors = tokens.icon_tile_colors(tone);
    if tokens.use_colored_icon_tiles {
        div()
            .flex()
            .items_center()
            .justify_center()
            .flex_shrink_0()
            .w(px(36.0))
            .h(px(36.0))
            .rounded(px(8.0))
            .bg(colors.bg)
            .text_color(colors.fg)
            .child(coop_icon(icon_name, 19.0).text_color(colors.fg))
    } else {
        div()
            .flex()
            .items_center()
            .justify_center()
            .flex_shrink_0()
            .w(px(24.0))
            .h(px(24.0))
            .text_color(tokens.text)
            .child(coop_icon(icon_name, 24.0).text_color(tokens.text))
    }
}

/// Single list row with 14px 18px padding, weight-400 title, and right-aligned non-wrapping controls.
pub fn coop_list_row(
    id: impl Into<ElementId>,
    icon_name: &str,
    tone: IconTileTone,
    title: impl Into<SharedString>,
    subtitle: impl Into<SharedString>,
    trailing: AnyElement,
    tokens: &CoopThemeTokens,
) -> Stateful<Div> {
    coop_list_row_rtl(id, icon_name, tone, title, subtitle, trailing, tokens, false)
}

/// RTL-aware single list row preserving 14px 18px padding and single-layer clipping.
pub fn coop_list_row_rtl(
    id: impl Into<ElementId>,
    icon_name: &str,
    tone: IconTileTone,
    title: impl Into<SharedString>,
    subtitle: impl Into<SharedString>,
    trailing: AnyElement,
    tokens: &CoopThemeTokens,
    rtl: bool,
) -> Stateful<Div> {
    let subtitle = subtitle.into();
    let hover_bg = tokens.hover;
    let press_bg = tokens.press;
    div()
        .id(id)
        .focusable()
        .tab_index(0)
        .focus_visible(|s| s.bg(tokens.tile))
        .flex()
        .when(rtl, |el| el.flex_row_reverse())
        .when(!rtl, |el| el.flex_row())
        .items_center()
        .justify_between()
        .w_full()
        .px(px(LIST_ROW_PAD_X))
        .py(px(LIST_ROW_PAD_Y))
        .gap(px(16.0))
        .hover(move |s| s.bg(hover_bg))
        .active(move |s| s.bg(press_bg))
        .child(
            div()
                .flex()
                .when(rtl, |el| el.flex_row_reverse())
                .when(!rtl, |el| el.flex_row())
                .items_center()
                .flex_1()
                .min_w_0()
                .gap(px(16.0))
                .child(coop_list_icon(icon_name, tone, tokens))
                .child(
                    div()
                        .flex()
                        .flex_col()
                        .flex_1()
                        .min_w_0()
                        .when(rtl, |el| el.items_end())
                        .gap(px(2.0))
                        .child(
                            div()
                                .text_size(fpx(TYPE_BODY))
                                .line_height(fpx(LH_BODY))
                                .font_weight(WEIGHT_UI_REGULAR)
                                .text_color(tokens.text)
                                .child(title.into()),
                        )
                        .when(!subtitle.is_empty(), |column| column.child(
                            div()
                                .text_size(fpx(TYPE_CAPTION))
                                .line_height(fpx(LH_CAPTION))
                                .font_weight(WEIGHT_UI_REGULAR)
                                .text_color(tokens.text_2)
                                .child(subtitle),
                        )),
                ),
        )
        .child(
            div()
                .flex()
                .when(rtl, |el| el.flex_row_reverse())
                .when(!rtl, |el| el.flex_row())
                .items_center()
                .flex_shrink_0()
                .gap(px(10.0))
                .child(trailing),
        )
}

/// Virtualized scroll container using GPUI `uniform_list` with strict rounded clipping.
pub fn coop_virtual_list_shell<R>(
    id: impl Into<ElementId>,
    item_count: usize,
    height_px: f32,
    scroll_handle: &UniformListScrollHandle,
    tokens: &CoopThemeTokens,
    render_range: R,
) -> Div
where
    R: 'static + Fn(Range<usize>, &mut Window, &mut App) -> Vec<AnyElement>,
{
    div()
        .w_full()
        .h(px(height_px))
        .overflow_hidden()
        .rounded(px(tokens.radius_card))
        .bg(tokens.surface)
        .border_1()
        .border_color(tokens.line)
        .child(
            uniform_list(id, item_count, render_range)
                .track_scroll(scroll_handle)
                .h_full()
                .w_full(),
        )
}

/// Flex-growing virtualized scroll container that fills remaining height without clipping.
pub fn coop_virtual_list_flex<R>(
    id: impl Into<ElementId>,
    item_count: usize,
    scroll_handle: &UniformListScrollHandle,
    tokens: &CoopThemeTokens,
    render_range: R,
) -> Div
where
    R: 'static + Fn(Range<usize>, &mut Window, &mut App) -> Vec<AnyElement>,
{
    div()
        .w_full()
        .flex_1()
        .min_h_0()
        .overflow_hidden()
        .rounded(px(tokens.radius_card))
        .bg(tokens.surface)
        .border_1()
        .border_color(tokens.line)
        .child(
            uniform_list(id, item_count, render_range)
                .track_scroll(scroll_handle)
                .h_full()
                .w_full(),
        )
}
