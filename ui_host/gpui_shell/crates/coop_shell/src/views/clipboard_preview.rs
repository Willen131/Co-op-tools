// Purpose: Collapsible 124px/28px bottom preview bay for text, HD image, and file clipboard entries.
// Entry: ClipboardDrawerView::render_preview_bay().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_preview.rs (W2-04 WRITE_LOCK).
// Ownership: Submodule of clipboard.rs borrowing LruImageCache and selected ClipboardEntry state.
// Thread: UI-Thread GPUI render pass only; async op:"detail" fetches live in clipboard_requests.rs.
// Failure: Falls back cleanly from HD preview to row thumb or SVG icon; zero child windows created.

use gpui_kit::{img, ObjectFit, Radians, StyledImage as _, Transformation};

use super::*;
use crate::typography::cached_mono_font;

pub(super) const PREVIEW_COLLAPSED_H: f32 = 28.0;
pub(super) const PREVIEW_EXPANDED_H: f32 = 124.0;
const PREVIEW_BODY_H: f32 = 96.0;

impl ClipboardDrawerView {
    pub(super) fn render_preview_bay(
        &self,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> Option<AnyElement> {
        let entry = self.entries.get(self.selected_idx)?;
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let acrylic = acrylic_palette(tokens.dark);
        let expanded = self.preview_expanded;
        let detail = self.media_cache.detail_for(entry.id);

        let (icon_slug, header_summary) = self.preview_header_meta(entry, detail);
        let chevron_deg: f32 = if expanded {
            90.0
        } else if rtl {
            180.0
        } else {
            0.0
        };
        let toggle_label = clip_text(
            if expanded {
                ClipText::PreviewCollapse
            } else {
                ClipText::PreviewExpand
            },
            i18n,
        );

        let header = div()
            .flex()
            .flex_row()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .justify_between()
            .w_full()
            .h(px(PREVIEW_COLLAPSED_H))
            .px(px(10.0))
            .gap(px(8.0))
            .bg(acrylic.bar)
            .when(expanded, |d| d.border_b_1().border_color(acrylic.divider))
            .child(
                div()
                    .id("clip-preview-toggle")
                    .cursor_pointer()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .flex_1()
                    .min_w_0()
                    .h_full()
                    .gap(px(6.0))
                    .on_click(cx.listener(|this, _, _, cx| {
                        this.preview_expanded = !this.preview_expanded;
                        if this.preview_expanded {
                            this.schedule_selected_detail(cx);
                        }
                        cx.notify();
                    }))
                    .child(
                        coop_icon("act-chevron-right", 12.0)
                            .with_transformation(Transformation::rotate(Radians(
                                chevron_deg.to_radians(),
                            )))
                            .text_color(tokens.text_2),
                    )
                    .child(coop_icon(icon_slug, 13.0).text_color(tokens.text_2))
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .truncate()
                            .text_caption_regular()
                            .when(rtl, |d| d.text_right())
                            .text_color(tokens.text_2)
                            .font_features(tabular_num_features())
                            .child(header_summary),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .flex_shrink_0()
                    .gap(px(6.0))
                    .when(detail.is_some_and(|d| d.truncated), |d| {
                        d.child(
                            div()
                                .px(px(5.0))
                                .py(px(1.0))
                                .rounded(px(tokens.radius_keycap))
                                .bg(tokens.tile)
                                .text_caption_regular()
                                .text_color(tokens.text_2)
                                .whitespace_nowrap()
                                .child(clip_text(ClipText::TruncatedHint, i18n)),
                        )
                    })
                    .child(
                        div()
                            .id("clip-preview-toggle-hint")
                            .cursor_pointer()
                            .px(px(6.0))
                            .py(px(2.0))
                            .rounded(px(tokens.radius_control))
                            .hover(move |s| s.bg(acrylic.hover))
                            .text_caption_regular()
                            .text_color(tokens.text_2)
                            .whitespace_nowrap()
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.preview_expanded = !this.preview_expanded;
                                if this.preview_expanded {
                                    this.schedule_selected_detail(cx);
                                }
                                cx.notify();
                            }))
                            .child(toggle_label),
                    ),
            );

        let body = expanded.then(|| self.render_preview_stage(entry, detail, tokens));

        Some(
            div()
                .flex()
                .flex_col()
                .flex_shrink_0()
                .w_full()
                .h(px(if expanded {
                    PREVIEW_EXPANDED_H
                } else {
                    PREVIEW_COLLAPSED_H
                }))
                .overflow_hidden()
                .rounded(px(tokens.radius_card))
                .bg(tokens.surface)
                .border_1()
                .border_color(acrylic.border)
                .child(header)
                .when_some(body, |d, el| d.child(el))
                .into_any_element(),
        )
    }

    fn preview_header_meta(
        &self,
        entry: &ClipboardEntry,
        detail: Option<&client::ClipboardDetailResponse>,
    ) -> (&'static str, String) {
        let i18n = &self.ctx.i18n;
        let title = clip_text(ClipText::PreviewTitle, i18n);
        let kind_text = kind_label(&entry.kind, i18n);
        match entry.kind.as_str() {
            "png" | "dib" => {
                let w = detail.map(|d| d.width).filter(|&v| v > 0).unwrap_or(entry.width);
                let h = detail.map(|d| d.height).filter(|&v| v > 0).unwrap_or(entry.height);
                let fmt = entry.kind.to_ascii_uppercase();
                let summary = if w > 0 && h > 0 {
                    format!("{title} · {w} × {h} · {fmt}")
                } else {
                    format!("{title} · {kind_text} · {fmt}")
                };
                ("image", summary)
            }
            "files" => {
                let (_, _, fallback_count) = media::split_file_summary(entry);
                let count = detail
                    .map(|d| d.file_count)
                    .filter(|&v| v > 0)
                    .unwrap_or(fallback_count);
                let badge = format_file_count_badge(count, i18n);
                ("folder-open", format!("{title} · {badge}"))
            }
            "html" | "rtf" => (
                "clipboard-list",
                format!("{title} · {}", entry.kind.to_ascii_uppercase()),
            ),
            _ => ("clipboard-list", format!("{title} · {kind_text}")),
        }
    }

    fn render_preview_stage(
        &self,
        entry: &ClipboardEntry,
        detail: Option<&client::ClipboardDetailResponse>,
        tokens: &CoopThemeTokens,
    ) -> AnyElement {
        match entry.kind.as_str() {
            "png" | "dib" => self.render_image_preview_stage(entry, detail, tokens),
            "files" => self.render_files_preview_stage(entry, detail, tokens),
            _ => self.render_text_preview_stage(entry, detail, tokens),
        }
    }

    fn render_image_preview_stage(
        &self,
        entry: &ClipboardEntry,
        detail: Option<&client::ClipboardDetailResponse>,
        tokens: &CoopThemeTokens,
    ) -> AnyElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let acrylic = acrylic_palette(tokens.dark);
        let render_img = self
            .media_cache
            .hd_preview_for(entry.id)
            .or_else(|| self.media_cache.peek_thumb(entry.id));
        let w = detail.map(|d| d.width).filter(|&v| v > 0).unwrap_or(entry.width);
        let h = detail.map(|d| d.height).filter(|&v| v > 0).unwrap_or(entry.height);
        let fmt = entry.kind.to_ascii_uppercase();
        let dim_badge = if w > 0 && h > 0 {
            format!("{w} × {h} · {fmt}")
        } else {
            fmt
        };
        let caption = if !entry.name.trim().is_empty() {
            entry.name.clone()
        } else {
            kind_label(&entry.kind, i18n)
        };
        let age = format_relative_age_i18n(entry.time, i18n);
        let loading = self.preview_loading && self.preview_detail_id == Some(entry.id);

        let stage_visual: AnyElement = if let Some(image) = render_img {
            img(image)
                .size_full()
                .object_fit(ObjectFit::Contain)
                .into_any_element()
        } else if loading {
            div()
                .flex()
                .flex_col()
                .items_center()
                .justify_center()
                .gap(px(5.0))
                .child(div().w(px(64.0)).h(px(6.0)).rounded(px(3.0)).bg(acrylic.border))
                .child(
                    div()
                        .text_caption_regular()
                        .text_color(tokens.text_3)
                        .child(clip_text(ClipText::PreviewLoading, i18n)),
                )
                .into_any_element()
        } else {
            coop_icon("image", 22.0)
                .text_color(tokens.text_3)
                .into_any_element()
        };

        div()
            .flex()
            .flex_row()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .w_full()
            .h(px(PREVIEW_BODY_H))
            .px(px(10.0))
            .py(px(8.0))
            .gap(px(10.0))
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_center()
                    .flex_1()
                    .min_w_0()
                    .h(px(80.0))
                    .overflow_hidden()
                    .rounded(px(tokens.radius_control))
                    .bg(tokens.tile)
                    .border_1()
                    .border_color(acrylic.border)
                    .child(stage_visual),
            )
            .child(
                div()
                    .flex()
                    .flex_col()
                    .flex_shrink_0()
                    .max_w(px(184.0))
                    .when(rtl, |d| d.items_end().text_right())
                    .gap(px(4.0))
                    .child(
                        div()
                            .max_w_full()
                            .truncate()
                            .text_ui_regular()
                            .text_color(tokens.text)
                            .child(caption),
                    )
                    .child(
                        div()
                            .px(px(6.0))
                            .py(px(2.0))
                            .rounded(px(tokens.radius_keycap))
                            .bg(tokens.tile)
                            .font_family(cached_mono_font())
                            .font_features(tabular_num_features())
                            .text_caption_regular()
                            .text_color(tokens.text)
                            .whitespace_nowrap()
                            .child(dim_badge),
                    )
                    .child(
                        div()
                            .max_w_full()
                            .truncate()
                            .text_caption_regular()
                            .text_color(tokens.text_2)
                            .child(if entry.group.trim().is_empty() {
                                age
                            } else {
                                format!("{age} · {}", entry.group.trim())
                            }),
                    ),
            )
            .into_any_element()
    }

    fn render_files_preview_stage(
        &self,
        entry: &ClipboardEntry,
        detail: Option<&client::ClipboardDetailResponse>,
        tokens: &CoopThemeTokens,
    ) -> AnyElement {
        let rtl = self.ctx.i18n.is_rtl();
        let raw_paths: Vec<String> = if let Some(d) = detail.filter(|d| !d.paths.is_empty()) {
            d.paths.iter().take(32).cloned().collect()
        } else {
            let lines: Vec<String> = entry
                .preview
                .lines()
                .map(str::trim)
                .filter(|s| !s.is_empty())
                .take(32)
                .map(ToOwned::to_owned)
                .collect();
            if lines.is_empty() {
                let (leaf, parent, _) = media::split_file_summary(entry);
                if leaf.is_empty() {
                    Vec::new()
                } else if parent.is_empty() {
                    vec![leaf]
                } else {
                    vec![format!("{parent}\\{leaf}")]
                }
            } else {
                lines
            }
        };
        let fallback_parent = detail
            .map(|d| d.parent_dir.as_str())
            .filter(|s| !s.trim().is_empty())
            .unwrap_or(entry.parent_dir.as_str());

        div()
            .id("clip-preview-files-scroll")
            .overflow_y_scroll()
            .flex()
            .flex_col()
            .w_full()
            .h(px(PREVIEW_BODY_H))
            .px(px(10.0))
            .py(px(6.0))
            .gap(px(4.0))
            .children(raw_paths.into_iter().map(|path| {
                let (leaf, parent) = media::split_path_leaf_and_parent(&path);
                let dir = if parent.is_empty() {
                    fallback_parent.to_string()
                } else {
                    parent
                };
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .w_full()
                    .gap(px(6.0))
                    .child(coop_icon("scroll", 12.0).text_color(tokens.text_2))
                    .child(
                        div()
                            .flex_shrink_0()
                            .max_w(px(210.0))
                            .truncate()
                            .text_caption_regular()
                            .text_color(tokens.text)
                            .child(leaf),
                    )
                    .when(!dir.is_empty(), |row| {
                        row.child(
                            div()
                                .flex_1()
                                .min_w_0()
                                .truncate()
                                .text_caption_regular()
                                .text_color(tokens.text_3)
                                .child(dir),
                        )
                    })
            }))
            .into_any_element()
    }

    fn render_text_preview_stage(
        &self,
        entry: &ClipboardEntry,
        detail: Option<&client::ClipboardDetailResponse>,
        tokens: &CoopThemeTokens,
    ) -> AnyElement {
        let rtl = self.ctx.i18n.is_rtl();
        let body = detail
            .map(|d| d.text.as_str())
            .filter(|s| !s.is_empty())
            .unwrap_or(entry.preview.as_str());
        let display_text = if body.trim().is_empty() {
            kind_label(&entry.kind, &self.ctx.i18n)
        } else {
            body.to_string()
        };

        div()
            .id("clip-preview-text-scroll")
            .overflow_y_scroll()
            .w_full()
            .h(px(PREVIEW_BODY_H))
            .px(px(10.0))
            .py(px(6.0))
            .child(
                div()
                    .w_full()
                    .text_caption_regular()
                    .when(rtl, |d| d.text_right())
                    .text_color(tokens.text)
                    .child(display_text),
            )
            .into_any_element()
    }
}
