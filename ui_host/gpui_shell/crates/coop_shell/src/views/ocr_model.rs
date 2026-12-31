// Purpose: Pure geometry, state, offline-lock, and outbound-consent helpers for OCR Workbench.
// Entry: StageRect, ProjectedBox, project_blocks_into_stage(), is_offline_locked(), PendingOutboundConsent.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/ocr_model.rs (NU03).
// Ownership: Stateless value helpers and unit-tested projection math; zero OS or UI side effects.
// Thread: Pure Send+Sync helpers safe on any thread.
// Failure: Clamps degenerate image/stage sizes cleanly; offline lock fails closed.

use std::path::Path;
use gpui_kit::Hsla;

use crate::settings_store::{SettingsSnapshot, SettingsStore};
use crate::views::translator::client::OcrBlock;

pub(super) const MIN_WIDTH: f32 = 540.0;
pub(super) const MIN_HEIGHT: f32 = 440.0;
pub(super) const HEADER_HEIGHT: f32 = 44.0;
pub(super) const FOOTER_HEIGHT: f32 = 30.0;
pub(super) const PANE_GAP: f32 = 12.0;
pub(super) const PANE_PADDING: f32 = 12.0;

// Reflect edits in the Markdown pane, including the backend's escaped cell pipes.
fn table_rows(markdown: &str) -> impl Iterator<Item = Vec<String>> + '_ {
    markdown.lines().map(str::trim).filter(|s| !s.is_empty()).enumerate().filter_map(|(i, line)| {
        let row = line.strip_prefix('|').unwrap_or(line);
        let row = row.strip_suffix('|').unwrap_or(row);
        let mut fields = Vec::new();
        let mut field = String::new();
        let mut chars = row.chars().peekable();
        while let Some(ch) = chars.next() {
            match ch {
                '\\' if chars.peek() == Some(&'|') => {
                    chars.next();
                    field.push('|');
                }
                '|' => {
                    fields.push(field.trim().to_owned());
                    field.clear();
                }
                '\0' => {}
                _ => field.push(ch),
            }
        }
        fields.push(field.trim().to_owned());
        let separator = i == 1 && fields.iter().all(|s| {
            let dashes = s.trim_matches(':');
            dashes.len() >= 3 && dashes.bytes().all(|b| b == b'-')
        });
        (!separator).then_some(fields)
    })
}

pub(super) fn table_clipboard(markdown: &str) -> (String, String) {
    let mut text = String::new();
    let mut fragment = String::from("<table>");
    for (index, row) in table_rows(markdown).enumerate() {
        if index != 0 { text.push_str("\r\n"); }
        text.push_str(&row.join("\t"));
        fragment.push_str("<tr>");
        for cell in row {
            fragment.push_str("<td>");
            fragment.push_str(&cell.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;"));
            fragment.push_str("</td>");
        }
        fragment.push_str("</tr>");
    }
    fragment.push_str("</table>");
    let before = "<html><body><!--StartFragment-->";
    let after = "<!--EndFragment--></body></html>";
    let header = |a: usize, b: usize, c: usize, d: usize| format!(
        "Version:1.0\r\nStartHTML:{a:010}\r\nEndHTML:{b:010}\r\nStartFragment:{c:010}\r\nEndFragment:{d:010}\r\n"
    );
    let html = header(0, 0, 0, 0).len();
    let start = html + before.len();
    let end = start + fragment.len();
    let offsets = header(html, end + after.len(), start, end);
    (text, format!("{offsets}{before}{fragment}{after}"))
}

pub(super) fn table_csv(markdown: &str) -> String {
    let mut csv = String::from("\u{feff}");
    for row in table_rows(markdown) {
        for (i, cell) in row.iter().enumerate() {
            if i > 0 { csv.push(','); }
            csv.push('"');
            // Keep OCR text from becoming a spreadsheet formula.
            if cell.starts_with(['=', '+', '-', '@']) && cell.parse::<f64>().is_err() {
                csv.push('\'');
            }
            csv.push_str(&cell.replace('"', "\"\""));
            csv.push('"');
        }
        csv.push_str("\r\n");
    }
    csv
}

#[test]
fn table_offsets_use_utf8_bytes_and_csv_quotes_cells() {
    let md = "| 姓名 | 地址 |\n| --- | :---: |\n| A\\|B | <&> |\n| =1 | a,\"b\" |";
    let (text, html) = table_clipboard(md);
    assert_eq!(text, "姓名\t地址\r\nA|B\t<&>\r\n=1\ta,\"b\"");
    let offsets: Vec<usize> = html.lines().skip(1).take(4)
        .map(|l| l.split_once(':').unwrap().1.parse().unwrap()).collect();
    assert!(html[offsets[0]..offsets[1]].starts_with("<html>"));
    assert_eq!(offsets[1], html.len());
    let fragment = &html[offsets[2]..offsets[3]];
    assert!(fragment.starts_with("<table>") && fragment.ends_with("</table>"));
    assert!(fragment.contains("&lt;&amp;&gt;"));
    assert!(table_csv(md).ends_with("\"'=1\",\"a,\"\"b\"\"\"\r\n"));
}
const PANE_INSET: f32 = 2.0 * (PANE_PADDING + 1.0);

#[derive(Debug, PartialEq)]
pub(super) enum Preview<T> {
    Empty,
    Loading,
    Ready(T),
    Failed,
}

// Resolve only the current source. A late asset notification for an old path
// can redraw the view but cannot replace the new image or release its lease.
pub(super) fn preview_for<T, E>(
    path: Option<&Path>,
    load: impl FnOnce(&Path) -> Option<Result<T, E>>,
) -> Preview<T> {
    let Some(path) = path else { return Preview::Empty };
    match load(path) {
        None => Preview::Loading,
        Some(Ok(image)) => Preview::Ready(image),
        Some(Err(_)) => Preview::Failed,
    }
}

pub(super) fn scan_blocked(busy: bool, active: Option<&Path>, input: &str) -> bool {
    busy && (active == Some(Path::new(input.trim()))
        || !crate::views::translator::client::is_valid_local_image_path(input))
}

pub(super) struct WorkbenchLayout {
    pub stacked: bool,
    pub preview_width: f32,
    pub pane_height: f32,
}

impl WorkbenchLayout {
    pub fn new(width: f32, height: f32) -> Self {
        // Hidden/prewarmed windows may initially report a zero-sized viewport.
        let width = width.max(MIN_WIDTH);
        let stacked = width < 760.0;
        let preview_width = if stacked {
            width - 2.0 * PANE_GAP
        } else {
            ((width - 3.0 * PANE_GAP) * 0.44).floor()
        };
        let available = height - HEADER_HEIGHT - FOOTER_HEIGHT - 2.0 * PANE_GAP;
        Self { stacked, preview_width, pane_height: available.max(420.0) }
    }

    pub fn stage_size(&self) -> (f32, f32) {
        // Account for card and canvas borders, the path row and the row gap.
        let inset = PANE_INSET + 2.0;
        (self.preview_width - inset, self.pane_height - inset - 32.0 - 10.0)
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct ProjectedBox {
    pub index: usize,
    pub left: f32,
    pub top: f32,
    pub width: f32,
    pub height: f32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PendingOutboundConsent {
    pub engines: Vec<&'static str>,
    pub target_lang: &'static str,
    pub preview: String,
    pub overlay_image: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OcrRightTab {
    Text,
    TableMarkdown,
    Translate,
}

#[derive(Debug, PartialEq, Eq)]
pub(super) struct ResultActions {
    pub copy_text: bool,
    pub copy_markdown: bool,
    pub translate_text: bool,
    pub translate_image: bool,
}

// Derive from the live editors, including edits made since the last OCR result.
pub(super) fn result_actions(text: &str, markdown: &str, image: &str, busy: bool) -> ResultActions {
    let copy_text = !text.trim().is_empty();
    ResultActions {
        copy_text,
        copy_markdown: !markdown.trim().is_empty(),
        translate_text: !busy && copy_text,
        translate_image: !busy && crate::views::translator::client::is_valid_local_image_path(image),
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OcrInputField {
    ImagePath,
    RecognizedText,
    MarkdownTable,
    Glossary,
}

/// Keep the source legible even when a theme's soft accent is fully opaque.
pub(super) fn box_colors(accent: Hsla, selected: bool) -> (Hsla, Hsla) {
    let stroke = Hsla { a: if selected { 1.0 } else { 0.45 }, ..accent };
    let tint = Hsla { a: if selected { 0.10 } else { 0.025 }, ..accent };
    (stroke, tint)
}

/// Project OCR physical-pixel bounding boxes onto an ObjectFit::Contain stage.
pub fn project_blocks_into_stage(
    blocks: &[OcrBlock],
    img_w: u32,
    img_h: u32,
    stage_w: f32,
    stage_h: f32,
) -> Vec<ProjectedBox> {
    if img_w == 0 || img_h == 0 || stage_w <= 1.0 || stage_h <= 1.0
        || !stage_w.is_finite() || !stage_h.is_finite() {
        return Vec::new();
    }
    let iw = img_w as f32;
    let ih = img_h as f32;
    let scale = (stage_w / iw).min(stage_h / ih);
    let draw_w = iw * scale;
    let draw_h = ih * scale;
    let ox = (stage_w - draw_w) * 0.5;
    let oy = (stage_h - draw_h) * 0.5;

    blocks
        .iter()
        .enumerate()
        .filter(|(_, b)| {
            [b.x, b.y, b.width, b.height].iter().all(|n| n.is_finite())
                && b.width > 0.0 && b.height > 0.0
                && b.x < f64::from(iw) && b.y < f64::from(ih)
                && b.x + b.width > 0.0 && b.y + b.height > 0.0
        })
        .take(256)
        .map(|(index, b)| {
            let x0 = (ox + (b.x as f32) * scale).clamp(ox, ox + draw_w);
            let y0 = (oy + (b.y as f32) * scale).clamp(oy, oy + draw_h);
            let x1 = (ox + ((b.x + b.width) as f32) * scale).clamp(x0, ox + draw_w);
            let y1 = (oy + ((b.y + b.height) as f32) * scale).clamp(y0, oy + draw_h);
            ProjectedBox {
                index,
                left: x0,
                top: y0,
                width: (x1 - x0).max(6.0).min(stage_w - x0),
                height: (y1 - y0).max(6.0).min(stage_h - y0),
            }
        })
        .collect()
}

/// Advance gentle scanline normalized phase in [0.0, 1.0]; returns steady midpoint on reduced motion.
pub fn advance_scanline_phase(phase: f32, step: f32, reduced_motion: bool) -> f32 {
    if reduced_motion {
        return 0.48;
    }
    let next = phase + step;
    if next >= 1.0 {
        next - 1.0
    } else if next < 0.0 {
        0.0
    } else {
        next
    }
}

/// Fail-closed pure-offline lock evaluation matching SettingsStore and C++ translate.cpp.
pub fn is_offline_locked(data_dir: &Path, settings: &SettingsSnapshot) -> bool {
    let store = SettingsStore::from_data_dir(data_dir.to_path_buf(), true);
    store.is_pure_offline_locked(settings)
}

pub fn make_consent_preview(text: &str, max_chars: usize) -> String {
    let trimmed = text.trim();
    let count = trimmed.chars().count();
    if count <= max_chars {
        return trimmed.to_string();
    }
    let prefix: String = trimmed.chars().take(max_chars).collect();
    format!("{prefix}…")
}

pub fn has_no_text_result(status: &str, error: &str, text: &str, blocks_len: usize) -> bool {
    (status == "error" && error == "no_text")
        || (status == "ok" && blocks_len == 0 && text.trim().is_empty())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn result_actions_follow_manual_input_and_deletion() {
        let mut text = String::from(" \n");
        let mut markdown = String::from("\t");
        let empty = result_actions("", "", "", false);
        assert_eq!(empty, ResultActions {
            copy_text: false, copy_markdown: false, translate_text: false, translate_image: false,
        });
        assert_eq!(result_actions(&text, &markdown, "", false), empty);
        text.push('字');
        let edited = result_actions(&text, &markdown, "", false);
        assert!(edited.copy_text && edited.translate_text);
        assert!(!edited.copy_markdown && !edited.translate_image);
        text.pop();
        markdown.push_str("| A |");
        let table = result_actions(&text, &markdown, "", false);
        assert!(table.copy_markdown && !table.copy_text && !table.translate_text);
        markdown.clear();
        assert_eq!(result_actions(&text, &markdown, "", false), empty);
    }

    #[test]
    fn busy_blocks_translation_but_preserves_copyable_content() {
        let image = r"C:\sample.png";
        assert_eq!(result_actions("", "", image, true), result_actions("", "", "", false));
        let busy = result_actions("A", "| B |", image, true);
        assert!(busy.copy_text && busy.copy_markdown);
        assert!(!busy.translate_text && !busy.translate_image);
        let blank = result_actions("", "", image, false);
        assert!(blank.translate_image && !blank.translate_text);
        assert!(!blank.copy_text && !blank.copy_markdown);
    }

    #[test]
    fn preview_starts_immediately_and_tracks_only_the_current_path() {
        let first = Path::new(r"C:\a.png");
        let next = Path::new(r"C:\b.png");
        let standby = preview_for::<(), ()>(None, |_| panic!("standby must not request a file"));
        assert_eq!(standby, Preview::Empty);
        let lookup = |path: &Path| (path == first).then_some(Ok::<_, ()>(1));
        assert_eq!(preview_for::<u8, ()>(Some(first), |_| None), Preview::Loading);
        assert_eq!(preview_for(Some(first), lookup), Preview::Ready(1));
        assert_eq!(preview_for(Some(next), lookup), Preview::Loading);
        assert_eq!(preview_for(Some(next), |_| Some(Ok::<_, ()>(2))), Preview::Ready(2));
        assert_eq!(preview_for::<u8, ()>(Some(next), |_| Some(Err(()))), Preview::Failed);
    }

    #[test]
    fn repeated_submissions_preserve_busy_job_but_switch_and_retry_are_allowed() {
        let path = Some(Path::new(r"C:\a.png"));
        for repeat in [r"C:\a.png", r" C:\a.png ", "C:/a.png", ""] {
            assert!(scan_blocked(true, path, repeat));
        }
        assert!(!scan_blocked(true, path, r"C:\b.png"));
        assert!(!scan_blocked(false, path, r"C:\a.png"));
        assert!(!scan_blocked(false, None, r"C:\a.png"));
    }

    #[test]
    fn preview_and_controls_fit_logical_viewports() {
        for (width, height) in [(540., 440.), (760., 520.), (1225. / 1.25, 812.5 / 1.25), (1280., 800.)] {
            let layout = WorkbenchLayout::new(width, height);
            let (w, h) = layout.stage_size();
            assert!(w >= 280. && h >= 340.);
            let result_width = if layout.stacked {
                width - 2. * PANE_GAP
            } else {
                width - 3. * PANE_GAP - layout.preview_width
            };
            assert!(result_width - PANE_INSET >= 370.);
            assert_eq!(layout.stacked, width < 760.);
        }
    }

    #[test]
    fn localized_controls_fit_wrapping_rows() {
        use super::super::i18n_local::{text, OcrText};
        use crate::i18n::{I18nCatalog, LOCALE_SPECS};
        use crate::primitives::measure_shortcut_button_min_width_px;

        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let button = |key| measure_shortcut_button_min_width_px(text(key, &cat), true, &[]);
            for width in [MIN_WIDTH, 760., 1225. / 1.25] {
                let layout = WorkbenchLayout::new(width, MIN_HEIGHT);
                let result_width = if layout.stacked {
                    width - 2. * PANE_GAP
                } else {
                    width - 3. * PANE_GAP - layout.preview_width
                } - PANE_INSET;
                assert!(button(OcrText::ChooseImage) + 40. <= layout.stage_size().0);
                for row in [
                    &[OcrText::TabText, OcrText::TabMarkdown, OcrText::TabTranslate][..],
                    &[OcrText::CopyText, OcrText::CopyMarkdown, OcrText::SendToTranslate],
                    &[OcrText::SendToTranslate, OcrText::OverlayTranslate],
                ] {
                    let mut used = 0.;
                    let mut lines = 1;
                    for &key in row {
                        let size = button(key);
                        assert!(size <= result_width, "{} {key:?}", spec.code);
                        if used + size > result_width {
                            lines += 1;
                            used = 0.;
                        }
                        used += size + 6.;
                    }
                    assert!(lines <= 2, "{} {row:?}", spec.code);
                }
            }
        }
    }

    #[test]
    fn dense_overlay_limits_visible_boxes_and_keeps_original_indices() {
        let mut blocks = vec![OcrBlock {
            text: "x".into(), x: 10., y: 5., width: 5., height: 10., confidence: 1.,
        }; 4096];
        blocks[0].x = -10.;
        blocks[1].y = 300.;
        blocks[2].height = f64::NAN;
        let boxes = project_blocks_into_stage(&blocks, 100, 100, 400., 400.);
        assert_eq!(boxes.len(), 256);
        assert_eq!(boxes[0].index, 3);
    }

    #[test]
    fn projects_blocks_with_letterbox_aspect_preservation() {
        let blocks = vec![
            OcrBlock { text: "HELLO".into(), x: 0.0, y: 0.0, width: 100.0, height: 50.0, confidence: 0.98 },
            OcrBlock { text: "WORLD".into(), x: 700.0, y: 150.0, width: 100.0, height: 50.0, confidence: 0.95 },
        ];
        // 800x200 image inside 400x400 stage -> scale 0.5, draw 400x100, oy = 150.
        let boxes = project_blocks_into_stage(&blocks, 800, 200, 400.0, 400.0);
        assert_eq!(boxes.len(), 2);
        assert!((boxes[0].left - 0.0).abs() < 0.01);
        assert!((boxes[0].top - 150.0).abs() < 0.01);
        assert!((boxes[0].width - 50.0).abs() < 0.01);
        assert!((boxes[0].height - 25.0).abs() < 0.01);
        assert!((boxes[1].left - 350.0).abs() < 0.01);
        assert!((boxes[1].top - 225.0).abs() < 0.01);
    }

    #[test]
    fn scanline_and_no_text_and_offline_lock_helpers() {
        assert!((advance_scanline_phase(0.1, 0.2, false) - 0.3).abs() < 0.001);
        assert!((advance_scanline_phase(0.95, 0.2, false) - 0.15).abs() < 0.001);
        assert!((advance_scanline_phase(0.1, 0.2, true) - 0.48).abs() < 0.001);
        assert!(has_no_text_result("error", "no_text", "", 0));
        assert!(has_no_text_result("ok", "", "   ", 0));
        assert!(!has_no_text_result("ok", "", "HELLO", 1));

        let base = crate::test_temp_dir().join(format!("coop_nu03_offline_{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let mut snap = SettingsSnapshot::default();
        snap.pure_offline = false;
        assert!(!is_offline_locked(&base, &snap));
        snap.pure_offline = true;
        assert!(is_offline_locked(&base, &snap));
        snap.pure_offline = false;
        std::fs::write(base.join("pure_offline.flag"), b"1").unwrap();
        assert!(is_offline_locked(&base, &snap));
        let _ = std::fs::remove_dir_all(&base);
        assert_eq!(make_consent_preview("  abcdef  ", 4), "abcd…");
    }

    #[test]
    fn four_themes_resolve_clean_tokens_for_ocr_workbench() {
        use crate::theme::{ColorSchemeMode, CoopThemeTokens, ThemeVariant};
        let mut accents = Vec::new();
        for v in [ThemeVariant::Clay, ThemeVariant::Blue] {
            for m in [ColorSchemeMode::Light, ColorSchemeMode::Dark] {
                let t = CoopThemeTokens::resolve(v, m, false);
                assert!(t.mica.a > 0.0 && t.mica.a < 1.0);
                let (stroke, tint) = box_colors(t.accent, true);
                let (idle_stroke, idle_tint) = box_colors(t.accent, false);
                assert!(tint.a <= 0.10 && idle_tint.a < tint.a);
                assert!(stroke.a >= 2.0 * idle_stroke.a && stroke.h == t.accent.h);
                accents.push((v, m, t.dark));
            }
        }
        assert_eq!(accents.len(), 4);
    }
}
