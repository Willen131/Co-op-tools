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

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) struct PreviewHeaderMeta {
    pub icon_slug: &'static str,
    pub summary: String,
    pub stamp: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) struct ImagePreviewMeta {
    pub caption: String,
    pub dim_badge: String,
    pub exact_time: String,
    pub group: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) struct FilePreviewLine {
    pub leaf: String,
    pub dir: String,
}

pub(super) fn build_preview_header_meta(
    entry: &ClipboardEntry,
    detail: Option<&client::ClipboardDetailResponse>,
    i18n: &crate::i18n::I18nCatalog,
) -> PreviewHeaderMeta {
    let title = clip_text(ClipText::PreviewTitle, i18n);
    let kind_text = kind_label(&entry.kind, i18n);
    let stamp = time_clear::format_exact_local_time(entry.time, true);
    let (icon_slug, summary) = match entry.kind.as_str() {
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
            let count = detail.map(|d| d.file_count).filter(|&v| v > 0).unwrap_or(fallback_count);
            let badge = format_file_count_badge(count, i18n);
            ("folder-open", format!("{title} · {badge}"))
        }
        "html" | "rtf" => ("clipboard-list", format!("{title} · {}", entry.kind.to_ascii_uppercase())),
        _ => ("clipboard-list", format!("{title} · {kind_text}")),
    };
    PreviewHeaderMeta { icon_slug, summary, stamp }
}

pub(super) fn build_image_preview_meta(
    entry: &ClipboardEntry,
    detail: Option<&client::ClipboardDetailResponse>,
    i18n: &crate::i18n::I18nCatalog,
) -> ImagePreviewMeta {
    let w = detail.map(|d| d.width).filter(|&v| v > 0).unwrap_or(entry.width);
    let h = detail.map(|d| d.height).filter(|&v| v > 0).unwrap_or(entry.height);
    let fmt = entry.kind.to_ascii_uppercase();
    let dim_badge = if w > 0 && h > 0 { format!("{w} × {h} · {fmt}") } else { fmt };
    let trimmed_name = entry.name.trim();
    let caption = if !trimmed_name.is_empty() {
        trimmed_name.to_string()
    } else {
        kind_label(&entry.kind, i18n)
    };
    ImagePreviewMeta {
        caption,
        dim_badge,
        exact_time: time_clear::format_exact_local_time(entry.time, true),
        group: entry.group.trim().to_string(),
    }
}

pub(super) fn collect_file_preview_lines(
    entry: &ClipboardEntry,
    detail: Option<&client::ClipboardDetailResponse>,
) -> Vec<FilePreviewLine> {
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
        .unwrap_or(entry.parent_dir.as_str())
        .trim();
    raw_paths
        .into_iter()
        .map(|path| {
            let (leaf, parent) = media::split_path_leaf_and_parent(&path);
            let dir = if parent.is_empty() { fallback_parent.to_string() } else { parent };
            FilePreviewLine { leaf, dir }
        })
        .collect()
}

pub(super) fn resolve_text_preview_body(
    entry: &ClipboardEntry,
    detail: Option<&client::ClipboardDetailResponse>,
    i18n: &crate::i18n::I18nCatalog,
) -> String {
    let body = detail
        .map(|d| d.text.as_str())
        .filter(|s| !s.is_empty())
        .unwrap_or(entry.preview.as_str());
    if body.trim().is_empty() {
        kind_label(&entry.kind, i18n)
    } else {
        body.to_string()
    }
}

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

        let PreviewHeaderMeta {
            icon_slug,
            summary: header_summary,
            stamp,
        } = build_preview_header_meta(entry, detail, i18n);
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
            .flex_shrink_0()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .justify_between()
            .w_full()
            .h(px(if expanded { PREVIEW_COLLAPSED_H } else { PREVIEW_COLLAPSED_H - 2.0 }))
            .overflow_hidden()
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
                    .overflow_hidden()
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
                    )
                    .when(!stamp.is_empty(), |d| d.child(
                        div().flex_shrink_0().whitespace_nowrap().text_caption_regular()
                            .font_features(tabular_num_features()).text_color(tokens.text_2).child(stamp)
                    )),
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
                                .max_w(px(120.0))
                                .truncate()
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
                            .flex_shrink_0()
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
        let ImagePreviewMeta { caption, dim_badge, exact_time, group } =
            build_image_preview_meta(entry, detail, i18n);
        let loading = self.preview_loading && self.preview_detail_id == Some(entry.id);

        let stage_visual: AnyElement = if let Some(image) = render_img {
            img(image).size_full().object_fit(ObjectFit::Contain).into_any_element()
        } else if loading {
            div()
                .flex().flex_col().items_center().justify_center().max_w_full().gap(px(5.0)).px(px(6.0))
                .child(div().w(px(64.0)).h(px(6.0)).rounded(px(3.0)).bg(acrylic.border))
                .child(
                    div().max_w_full().truncate().text_caption_regular().text_color(tokens.text_3)
                        .child(clip_text(ClipText::PreviewLoading, i18n)),
                )
                .into_any_element()
        } else {
            coop_icon("image", 22.0).text_color(tokens.text_3).into_any_element()
        };

        div()
            .flex().flex_row().when(rtl, |d| d.flex_row_reverse()).items_center()
            .flex_1().min_h_0().w_full().overflow_hidden().px(px(10.0)).py(px(6.0)).gap(px(10.0))
            .child(
                div()
                    .flex().items_center().justify_center().flex_1().min_w_0().h_full()
                    .overflow_hidden().rounded(px(tokens.radius_control)).bg(tokens.tile)
                    .border_1().border_color(acrylic.border).child(stage_visual),
            )
            .child(
                div()
                    .flex().flex_col().flex_shrink_0().min_w_0().max_w(px(184.0)).overflow_hidden()
                    .when(rtl, |d| d.items_end().text_right()).gap(px(3.0))
                    .child(
                        div().w_full().min_w_0().truncate().when(rtl, |d| d.text_right())
                            .text_ui_regular().text_color(tokens.text).child(caption),
                    )
                    .child(
                        div()
                            .max_w_full().truncate().px(px(6.0)).py(px(1.0))
                            .rounded(px(tokens.radius_keycap)).bg(tokens.tile)
                            .font_family(cached_mono_font()).font_features(tabular_num_features())
                            .text_caption_regular().text_color(tokens.text)
                            .whitespace_nowrap().child(dim_badge),
                    )
                    .child(
                        div()
                            .flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                            .items_center().w_full().min_w_0().overflow_hidden().gap(px(5.0))
                            .when(!exact_time.is_empty(), |row| {
                                row.child(
                                    div().flex_shrink_0().whitespace_nowrap()
                                        .text_caption_regular().text_color(tokens.text_2)
                                        .font_features(tabular_num_features()).child(exact_time),
                                )
                            })
                            .when(!group.is_empty(), |row| {
                                row.child(
                                    div().min_w_0().truncate().when(rtl, |d| d.text_right())
                                        .text_caption_regular().text_color(tokens.text_2).child(group),
                                )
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
        let file_lines = collect_file_preview_lines(entry, detail);

        div()
            .id("clip-preview-files-scroll")
            .overflow_y_scroll()
            .flex()
            .flex_col()
            .flex_1()
            .min_h_0()
            .w_full()
            .px(px(10.0))
            .py(px(6.0))
            .gap(px(4.0))
            .children(file_lines.into_iter().map(|FilePreviewLine { leaf, dir }| {
                let has_dir = !dir.is_empty();
                div()
                    .flex()
                    .flex_row()
                    .flex_shrink_0()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .w_full()
                    .min_w_0()
                    .overflow_hidden()
                    .gap(px(6.0))
                    .child(coop_icon("scroll", 12.0).text_color(tokens.text_2))
                    .child(
                        div()
                            .min_w_0()
                            .when(has_dir, |d| d.max_w(px(210.0)))
                            .when(!has_dir, |d| d.flex_1())
                            .truncate()
                            .when(rtl, |d| d.text_right())
                            .text_caption_regular()
                            .text_color(tokens.text)
                            .child(leaf),
                    )
                    .when(has_dir, |row| {
                        row.child(
                            div()
                                .flex_1()
                                .min_w_0()
                                .truncate()
                                .when(rtl, |d| d.text_right())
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
        let display_text = resolve_text_preview_body(entry, detail, &self.ctx.i18n);

        div()
            .id("clip-preview-text-scroll")
            .overflow_y_scroll()
            .flex_1()
            .min_h_0()
            .w_full()
            .px(px(10.0))
            .py(px(6.0))
            .child(
                div()
                    .w_full()
                    .min_w_0()
                    .text_caption_regular()
                    .when(rtl, |d| d.text_right())
                    .text_color(tokens.text)
                    .child(display_text),
            )
            .into_any_element()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::{I18nCatalog, LOCALE_SPECS};

    #[cfg(windows)]
    fn is_exact_timestamp(text: &str, with_seconds: bool) -> bool {
        let b = text.as_bytes();
        let expected = if with_seconds { 19 } else { 16 };
        if b.len() != expected || b[4] != b'-' || b[7] != b'-' || b[10] != b' ' || b[13] != b':' {
            return false;
        }
        if with_seconds && b[16] != b':' {
            return false;
        }
        b.iter().enumerate().all(|(i, c)| matches!(i, 4 | 7 | 10 | 13 | 16) || c.is_ascii_digit())
    }

    fn sample_entry(kind: &str, preview: String, name: String, group: String, time: i64) -> ClipboardEntry {
        ClipboardEntry {
            id: 42,
            kind: kind.to_string(),
            preview,
            name,
            pinned: true,
            group,
            time,
            width: 0,
            height: 0,
            has_thumb: false,
            file_count: 0,
            parent_dir: String::new(),
        }
    }

    #[test]
    fn files_row_and_preview_isolate_extreme_filename_from_count_and_timestamp() {
        let long_leaf = format!("{}.xlsx", "Quarterly_Financial_Consolidation_Report_2026_Final_".repeat(5));
        let long_dir = format!("F:\\{}", "Department_Archive_Subfolder\\".repeat(7));
        let long_remark = "紧急审阅备注_".repeat(20);
        let long_group = "财务归档组_".repeat(20);
        let mut entry = sample_entry(
            "files",
            format!("{long_dir}{long_leaf}\n{long_dir}second.pdf"),
            format!("  {long_remark}  "),
            format!("  {long_group}  "),
            1_766_803_992,
        );
        entry.file_count = 17;
        entry.parent_dir = long_dir.trim_end_matches('\\').to_string();

        let mut detail = client::ClipboardDetailResponse::default();
        detail.id = entry.id;
        detail.kind = "files".into();
        detail.file_count = 17;
        detail.parent_dir = entry.parent_dir.clone();
        detail.paths = (0..40).map(|i| format!("{long_dir}item_{i:02}_{long_leaf}")).collect();

        assert_eq!(LOCALE_SPECS.len(), 16);
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let row = panels::build_files_row_model(&entry, &cat);
            assert_eq!(row.leaf, long_leaf);
            let extra = row.extra_count.as_deref().expect("multi-file suffix must stay separate");
            assert!(!extra.is_empty() && !row.leaf.contains(extra), "suffix leaked into leaf for {}", spec.code);
            assert_eq!(row.remark, long_remark);
            assert_eq!(row.parent_dir, entry.parent_dir);
            assert_eq!(row.group, long_group);
            assert!(!row.parent_dir.contains(&long_group), "parent_dir and group must stay independent");

            let header = build_preview_header_meta(&entry, Some(&detail), &cat);
            assert_eq!(header.icon_slug, "folder-open");
            assert!(header.summary.contains("17"), "missing count in {} header: {}", spec.code, header.summary);
            if spec.code == "ar" {
                assert!(cat.is_rtl());
                assert!(extra.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
                assert!(header.summary.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
            }
            #[cfg(windows)]
            {
                assert!(is_exact_timestamp(&row.stamp, false), "bad row stamp: {}", row.stamp);
                assert!(is_exact_timestamp(&header.stamp, true), "bad header stamp: {}", header.stamp);
                assert!(header.stamp.starts_with(&row.stamp));
            }
        }

        let lines = collect_file_preview_lines(&entry, Some(&detail));
        assert_eq!(lines.len(), 32, "file preview stage must cap rendered paths at 32");
        assert_eq!(lines[0].leaf, format!("item_00_{long_leaf}"));
        assert_eq!(lines[0].dir, entry.parent_dir);
    }

    #[test]
    fn text_row_and_preview_preserve_timestamp_with_extreme_remark_and_group() {
        let noisy_body = format!("\r\n\t  {}  \n\n  {}  ", "AlphaBetaGammaDelta_".repeat(18), "TailToken");
        let long_remark = "超长备注标签RemarkLabel_".repeat(12);
        let long_group = "超长分组名称GroupName_".repeat(12);
        let entry = sample_entry(
            "html",
            noisy_body,
            format!("  {long_remark}  "),
            format!("  {long_group}  "),
            1_766_803_992,
        );
        let mut detail = client::ClipboardDetailResponse::default();
        detail.id = entry.id;
        detail.kind = "html".into();
        detail.text = "Full detail body\nsecond line".into();

        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let row = panels::build_text_row_model(&entry, &cat);
            assert!(row.is_rich && row.kind_badge == "HTML");
            assert!(row.body.chars().count() <= 240);
            assert!(!row.body.contains('\n') && !row.body.contains('\t'));
            assert_eq!(row.remark, long_remark);
            assert_eq!(row.group, long_group);
            assert_eq!(resolve_text_preview_body(&entry, Some(&detail), &cat), detail.text);
            let header = build_preview_header_meta(&entry, Some(&detail), &cat);
            assert!(header.summary.contains("HTML"));
            #[cfg(windows)]
            {
                assert!(is_exact_timestamp(&row.stamp, false), "bad text stamp: {}", row.stamp);
                assert!(is_exact_timestamp(&header.stamp, true), "bad preview stamp: {}", header.stamp);
                assert!(header.stamp.starts_with(&row.stamp));
            }
        }

        let empty_entry = sample_entry("text", "   \n\t ".into(), String::new(), String::new(), 0);
        let en = I18nCatalog::load("en");
        let row_empty = panels::build_text_row_model(&empty_entry, &en);
        assert_eq!(row_empty.stamp, "");
        assert!(!row_empty.body.is_empty());
        assert_eq!(resolve_text_preview_body(&empty_entry, None, &en), kind_label("text", &en));
    }

    #[test]
    fn image_row_and_rtl_preview_separate_timestamp_from_arabic_metadata() {
        let ar_name = "لقطة_شاشة_طويلة_جداً_لتقرير_التصميم_النهائي_".repeat(6);
        let ar_group = "مجموعة_تصميم_الواجهات_متعددة_اللغات_".repeat(6);
        let mut entry = sample_entry("png", String::new(), format!(" {ar_name} "), format!(" {ar_group} "), 1_766_803_992);
        entry.width = 1920;
        entry.height = 1080;

        let mut detail = client::ClipboardDetailResponse::default();
        detail.id = entry.id;
        detail.kind = "png".into();
        detail.width = 3840;
        detail.height = 2160;

        let ar = I18nCatalog::load("ar");
        assert!(ar.is_rtl());
        let row = panels::build_image_row_model(&entry);
        assert_eq!(row.custom_name, ar_name);
        assert_eq!(row.dim_badge, "1920 × 1080 · PNG");
        assert_eq!(row.group, ar_group);

        let preview_meta = build_image_preview_meta(&entry, Some(&detail), &ar);
        assert_eq!(preview_meta.caption, ar_name);
        assert_eq!(preview_meta.dim_badge, "3840 × 2160 · PNG");
        assert_eq!(preview_meta.group, ar_group);
        assert!(!preview_meta.exact_time.contains(&ar_group), "RTL group must never merge into timestamp string");
        assert!(!preview_meta.exact_time.contains(" · "));

        let header = build_preview_header_meta(&entry, Some(&detail), &ar);
        assert_eq!(header.icon_slug, "image");
        assert!(header.summary.contains("3840 × 2160 · PNG"));
        assert!(header.summary.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
        #[cfg(windows)]
        {
            assert!(is_exact_timestamp(&row.stamp, false));
            assert!(is_exact_timestamp(&preview_meta.exact_time, true));
            assert_eq!(preview_meta.exact_time, header.stamp);
            assert!(preview_meta.exact_time.starts_with(&row.stamp));
        }
    }

    #[test]
    fn hover_action_hints_and_fixed_layout_budgets_hold_across_16_locales() {
        let kinds = [
            panels::RowActionKind::Paste,
            panels::RowActionKind::Pin,
            panels::RowActionKind::Queue,
            panels::RowActionKind::Rename,
            panels::RowActionKind::Group,
            panels::RowActionKind::Delete,
        ];
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            for kind in kinds {
                for (pinned, queued) in [(false, false), (true, true)] {
                    let hint = panels::row_action_hint(kind, pinned, queued, &cat);
                    assert!(!hint.trim().is_empty(), "empty hint for {kind:?} in {}", spec.code);
                    if spec.code == "ar" {
                        assert!(hint.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
                    }
                }
            }
        }
        assert_eq!(panels::CLIPBOARD_ROW_H, 72.0);
        assert_eq!(PREVIEW_COLLAPSED_H, 28.0);
        assert_eq!(PREVIEW_EXPANDED_H, 124.0);
        use crate::typography::{LH_BODY, LH_CAPTION};
        let height = panels::CLIPBOARD_ROW_H - 1.0; // bottom border
        let available = height - 2.0 * panels::ROW_PAD_Y;
        let gap = panels::TEXT_META_GAP;
        assert!(available >= 2.0 * panels::TEXT_LINE_H + gap + LH_CAPTION);
        // Single-line text places the timestamp closest to the action strip.
        let meta_top = (height + panels::TEXT_LINE_H + gap - LH_CAPTION) / 2.0;
        let strip_end = panels::HOVER_TOP + panels::HOVER_H;
        for scale in [1.0_f32, 1.25, 1.5, 2.0] {
            assert!((strip_end * scale).ceil() <= (meta_top * scale).floor());
        }
        let image_meta = 12.0 + 2.0 * LH_BODY + 6.0 + LH_CAPTION;
        assert!(PREVIEW_EXPANDED_H - 2.0 - PREVIEW_COLLAPSED_H >= image_meta);
    }
}
