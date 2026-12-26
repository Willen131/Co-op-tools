// Purpose: Module root for Co-op Tools GPUI UI primitives.
// Entry: Re-exports button, keycap, switch, inset list, and virtual list primitives.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/primitives.
// Ownership: Stateless GPUI element builders backed by CoopThemeTokens.
// Thread: UI-Thread GPUI render pass; measurement helpers are pure Send+Sync.
// Failure: Layout helpers clamp all dimensions to non-negative finite DIP values.

use std::sync::{Arc, OnceLock};

use gpui_kit::{
    canvas, div, point, px, size, App, Bounds, Image, ImageFormat, IntoElement, ParentElement,
    RenderImage, Styled as _,
};

use crate::theme::CoopThemeTokens;

pub mod button;
pub mod list;
pub mod switch;

pub use button::{
    coop_segmented_control, coop_button, coop_keycap, coop_keycap_row, coop_shortcut_button,
    measure_keycap_row_width_px, measure_shortcut_button_min_width_px, ButtonKind,
};
pub use list::{
    coop_clipped_list_container, coop_inset_divider, coop_inset_divider_rtl, coop_list_icon,
    coop_list_row, coop_list_row_rtl, coop_virtual_list_shell, LIST_ROW_PAD_X, LIST_ROW_PAD_Y,
};
pub use switch::{coop_switch, SWITCH_HEIGHT_PX, SWITCH_WIDTH_PX};

/// Match the two-pillar mark in assets/brand without a first-frame SVG decode.
pub fn brand_icon(tokens: &CoopThemeTokens) -> impl IntoElement {
    let stroke = |x, y, w, h| {
        div()
            .absolute()
            .left(px(x))
            .top(px(y))
            .w(px(w))
            .h(px(h))
            .rounded(px(1.25))
            .bg(tokens.pri_fg)
    };
    div()
        .relative()
        .flex_shrink_0()
        .size(px(20.0))
        .rounded(px(5.0))
        .bg(tokens.brand_tint())
        .child(stroke(3.75, 4.75, 12.5, 2.5))
        .child(stroke(5.25, 4.75, 2.5, 11.0))
        .child(stroke(12.25, 4.75, 2.5, 11.0))
}

const GRAIN_SIZE: usize = 128;

/// One small reusable PAM tile. Black and white fibres share an opacity
/// distribution, preserving the palette without keeping a full-screen bitmap.
fn grain_tile(cx: &App) -> Option<&'static Arc<RenderImage>> {
    static TILE: OnceLock<Option<Arc<RenderImage>>> = OnceLock::new();
    TILE.get_or_init(|| {
        let mut bytes = format!(
            "P7\nWIDTH {GRAIN_SIZE}\nHEIGHT {GRAIN_SIZE}\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n"
        ).into_bytes();
        let mut seed = 0x1b2a_39f4u32;
        for _ in 0..GRAIN_SIZE * GRAIN_SIZE {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            let tone = if seed & 1 == 0 { 255 } else { 0 };
            bytes.extend_from_slice(&[tone, tone, tone, (seed >> 30) as u8]);
        }
        Image::from_bytes(ImageFormat::Pnm, bytes)
            .to_image_data(cx.svg_renderer())
            .ok()
    }).as_ref()
}

/// Paint without a hitbox, so the topmost paper layer never intercepts input.
pub fn paper_grain(tokens: &CoopThemeTokens) -> impl IntoElement {
    let opacity = if tokens.dark { 0.65 } else { 1.0 };
    canvas(
        |_, _, cx| grain_tile(cx),
        |bounds, tile, window, _| {
            let Some(tile) = tile else { return };
            let step = px(GRAIN_SIZE as f32 / window.scale_factor());
            let mut y = bounds.top();
            while y < bounds.bottom() {
                let mut x = bounds.left();
                while x < bounds.right() {
                    let cell = Bounds::new(point(x, y), size(step, step));
                    let _ = window.paint_image(
                        bounds, cell, Default::default(), tile.clone(), 0, false,
                    );
                    x += step;
                }
                y += step;
            }
        },
    )
    .absolute()
    .top(px(0.0))
    .left(px(0.0))
    .size_full()
    .opacity(opacity)
}
