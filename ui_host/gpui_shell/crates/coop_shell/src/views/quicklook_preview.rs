// Purpose: Bounded multi-format file preview decoder for Spacebar QuickLook (code/md/json/csv/img/hex).
// Entry: QuickLookDocument, PreviewContent, MarkdownBlock, load_quicklook_document().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/quicklook_preview.rs (N-04 WRITE_LOCK).
// Ownership: Pure read-only file inspection with hard byte caps (never OOMs on large files).
// Thread: Safe to execute on background worker threads; output structs are Send+Sync.
// Failure: Unreadable/missing/binary files produce structured Error or HexDump previews without panic.

use std::fs::File;
use std::io::Read;
use std::path::{Path, PathBuf};

pub const MAX_TEXT_PREVIEW_BYTES: usize = 512 * 1024;
pub const MAX_FULL_COPY_BYTES: u64 = 4 * 1024 * 1024;
pub const MAX_JSON_PRETTY_BYTES: usize = 256 * 1024;
pub const MAX_PREVIEW_LINES: usize = 10_000;
pub const MAX_HEX_PREVIEW_BYTES: usize = 4 * 1024;
pub const MAX_HEADER_PROBE_BYTES: usize = 64 * 1024;

/// 44 image formats supported by the standalone Photo Viewer (including RAW/PSD/AVIF/HEIC/SVG).
pub const VIEWER_IMAGE_EXTENSIONS: &[&str] = &[
    "jpg", "jpeg", "jpe", "jfif", "pjpeg",
    "png", "apng",
    "webp",
    "gif",
    "bmp", "dib", "rle",
    "ico", "cur",
    "tif", "tiff",
    "svg", "svgz",
    "psd", "psb",
    "avif", "heic", "heif", "hif",
    "wdp", "hdp", "jxr",
    "tga", "qoi", "ppm", "pgm", "pbm", "dds",
    "raw", "dng", "cr2", "cr3", "nef", "arw", "orf", "rw2", "pef", "raf", "srw",
];

pub fn is_viewer_image_ext(ext: &str) -> bool {
    VIEWER_IMAGE_EXTENSIONS.iter().any(|&e| e.eq_ignore_ascii_case(ext))
}

pub fn is_inline_gpui_image_ext(ext: &str) -> bool {
    matches!(
        ext.to_ascii_lowercase().as_str(),
        "png" | "jpg" | "jpeg" | "gif" | "bmp" | "webp" | "ico"
    )
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum MarkdownBlock {
    Heading { level: u8, text: String },
    CodeBlock { lang: String, lines: Vec<String> },
    Bullet(String),
    Quote(String),
    Divider,
    Paragraph(String),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PreviewContent {
    Markdown {
        blocks: Vec<MarkdownBlock>,
        raw_lines: Vec<String>,
        truncated: bool,
    },
    Code {
        language: String,
        lines: Vec<String>,
        truncated: bool,
    },
    Json {
        pretty_lines: Vec<String>,
        raw_lines: Vec<String>,
        valid: bool,
        truncated: bool,
    },
    Csv {
        headers: Vec<String>,
        rows: Vec<Vec<String>>,
        delimiter: char,
        truncated: bool,
    },
    Image {
        format: String,
        width: Option<u32>,
        height: Option<u32>,
        path: PathBuf,
        inline_supported: bool,
    },
    Directory {
        entries: Vec<(String, bool, u64)>,
        total_shown: usize,
    },
    BinaryHex {
        format_hint: String,
        lines: Vec<String>,
        truncated: bool,
    },
    Error(String),
}

#[derive(Debug, Clone)]
pub struct QuickLookDocument {
    pub path: PathBuf,
    pub display_path: String,
    pub file_name: String,
    pub extension: String,
    pub byte_size: u64,
    pub format_badge: String,
    // Keep the bounded decoded snapshot: lines() and pretty printing lose
    // delimiters, line endings and the final newline.
    pub source_text: Option<String>,
    pub content: PreviewContent,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum MarkdownDisplayRow {
    Heading { level: u8, text: String },
    CodeHeader { lang: String },
    CodeLine(String),
    Bullet(String),
    Quote(String),
    Divider,
    Paragraph(String),
}

pub fn flatten_markdown_rows(blocks: &[MarkdownBlock]) -> Vec<MarkdownDisplayRow> {
    let mut rows = Vec::new();
    for block in blocks {
        match block {
            MarkdownBlock::Heading { level, text } => {
                rows.push(MarkdownDisplayRow::Heading { level: *level, text: text.clone() });
            }
            MarkdownBlock::CodeBlock { lang, lines } => {
                rows.push(MarkdownDisplayRow::CodeHeader {
                    lang: if lang.is_empty() { "code".to_string() } else { lang.clone() },
                });
                if lines.is_empty() {
                    rows.push(MarkdownDisplayRow::CodeLine(String::new()));
                } else {
                    for line in lines {
                        rows.push(MarkdownDisplayRow::CodeLine(line.clone()));
                    }
                }
            }
            MarkdownBlock::Bullet(t) => rows.push(MarkdownDisplayRow::Bullet(t.clone())),
            MarkdownBlock::Quote(t) => rows.push(MarkdownDisplayRow::Quote(t.clone())),
            MarkdownBlock::Divider => rows.push(MarkdownDisplayRow::Divider),
            MarkdownBlock::Paragraph(t) => rows.push(MarkdownDisplayRow::Paragraph(t.clone())),
        }
    }
    rows
}

impl QuickLookDocument {
    pub fn is_image(&self) -> bool {
        matches!(self.content, PreviewContent::Image { .. })
    }

    pub fn supports_raw_toggle(&self) -> bool {
        matches!(
            self.content,
            PreviewContent::Markdown { .. } | PreviewContent::Json { .. }
        )
    }

    pub fn is_truncated(&self) -> bool {
        match &self.content {
            PreviewContent::Markdown { truncated, .. }
            | PreviewContent::Code { truncated, .. }
            | PreviewContent::Json { truncated, .. }
            | PreviewContent::Csv { truncated, .. }
            | PreviewContent::BinaryHex { truncated, .. } => *truncated,
            PreviewContent::Image { .. }
            | PreviewContent::Directory { .. }
            | PreviewContent::Error(_) => false,
        }
    }

    pub fn line_count(&self) -> usize {
        match &self.content {
            PreviewContent::Markdown { raw_lines, .. } => raw_lines.len(),
            PreviewContent::Code { lines, .. } => lines.len(),
            PreviewContent::Json { pretty_lines, .. } => pretty_lines.len(),
            PreviewContent::Csv { rows, .. } => rows.len() + 1,
            PreviewContent::Directory { entries, .. } => entries.len(),
            PreviewContent::BinaryHex { lines, .. } => lines.len(),
            PreviewContent::Image { .. } | PreviewContent::Error(_) => 0,
        }
    }
}

pub fn format_byte_size(bytes: u64) -> String {
    const KB: f64 = 1024.0;
    const MB: f64 = 1024.0 * 1024.0;
    const GB: f64 = 1024.0 * 1024.0 * 1024.0;
    let b = bytes as f64;
    if b >= GB {
        format!("{:.2} GB", b / GB)
    } else if b >= MB {
        format!("{:.2} MB", b / MB)
    } else if b >= KB {
        format!("{:.1} KB", b / KB)
    } else {
        format!("{bytes} B")
    }
}

fn clean_display_path(path: &Path) -> String {
    let s = path.to_string_lossy();
    if let Some(unc) = s.strip_prefix(r"\\?\UNC\") {
        format!(r"\\{unc}")
    } else if let Some(local) = s.strip_prefix(r"\\?\") {
        local.to_string()
    } else {
        s.to_string()
    }
}

fn read_bounded(path: &Path, limit: usize) -> std::io::Result<(Vec<u8>, bool)> {
    let mut file = File::open(path)?;
    let mut buf = Vec::new();
    let mut handle = (&mut file).take((limit + 1) as u64);
    handle.read_to_end(&mut buf)?;
    let truncated = buf.len() > limit;
    if truncated {
        buf.truncate(limit);
    }
    Ok((buf, truncated))
}

// Read only on an explicit copy request. Reject growth, truncation and a
// changed preview prefix instead of publishing a partial or unrelated file.
pub(super) fn full_text(path: &Path, size: u64, prefix: &str) -> Option<String> {
    if size == 0 || size > MAX_FULL_COPY_BYTES {
        return None;
    }
    let file = File::open(path).ok()?;
    let meta = file.metadata().ok()?;
    if !meta.is_file() || meta.len() != size {
        return None;
    }
    let mut bytes = Vec::new();
    bytes.try_reserve_exact(usize::try_from(size.checked_add(1)?).ok()?).ok()?;
    file.take(size + 1).read_to_end(&mut bytes).ok()?;
    if bytes.len() as u64 != size || decode_text_bytes(bytes.get(..MAX_TEXT_PREVIEW_BYTES)?)? != prefix {
        return None;
    }
    decode_text_bytes(&bytes).filter(|text| !text.contains('\0'))
}

fn decode_text_bytes(bytes: &[u8]) -> Option<String> {
    if bytes.starts_with(&[0xEF, 0xBB, 0xBF]) {
        return Some(String::from_utf8_lossy(&bytes[3..]).into_owned());
    }
    if bytes.starts_with(&[0xFF, 0xFE]) && bytes.len() >= 2 {
        let u16s: Vec<u16> = bytes[2..]
            .chunks_exact(2)
            .map(|c| u16::from_le_bytes([c[0], c[1]]))
            .collect();
        return Some(String::from_utf16_lossy(&u16s));
    }
    if bytes.starts_with(&[0xFE, 0xFF]) && bytes.len() >= 2 {
        let u16s: Vec<u16> = bytes[2..]
            .chunks_exact(2)
            .map(|c| u16::from_be_bytes([c[0], c[1]]))
            .collect();
        return Some(String::from_utf16_lossy(&u16s));
    }
    let sample = &bytes[..bytes.len().min(4096)];
    if sample.contains(&0) {
        return None;
    }
    let non_text = sample
        .iter()
        .filter(|&&b| b < 0x09 || (b > 0x0D && b < 0x20))
        .count();
    if !sample.is_empty() && non_text * 10 > sample.len() {
        return None;
    }
    Some(String::from_utf8_lossy(bytes).into_owned())
}

pub fn probe_image_dimensions(bytes: &[u8]) -> Option<(&'static str, u32, u32)> {
    // PNG: 8-byte sig + IHDR (width @ 16..20, height @ 20..24 BE)
    if bytes.len() >= 24 && &bytes[0..8] == b"\x89PNG\r\n\x1A\n" && &bytes[12..16] == b"IHDR" {
        let w = u32::from_be_bytes([bytes[16], bytes[17], bytes[18], bytes[19]]);
        let h = u32::from_be_bytes([bytes[20], bytes[21], bytes[22], bytes[23]]);
        return Some(("PNG", w, h));
    }
    // GIF: GIF87a / GIF89a (width @ 6..8, height @ 8..10 LE)
    if bytes.len() >= 10 && (&bytes[0..6] == b"GIF87a" || &bytes[0..6] == b"GIF89a") {
        let w = u16::from_le_bytes([bytes[6], bytes[7]]) as u32;
        let h = u16::from_le_bytes([bytes[8], bytes[9]]) as u32;
        return Some(("GIF", w, h));
    }
    // BMP: BM (width @ 18..22, height @ 22..26 LE signed)
    if bytes.len() >= 26 && &bytes[0..2] == b"BM" {
        let w = i32::from_le_bytes([bytes[18], bytes[19], bytes[20], bytes[21]]).unsigned_abs();
        let h = i32::from_le_bytes([bytes[22], bytes[23], bytes[24], bytes[25]]).unsigned_abs();
        return Some(("BMP", w, h));
    }
    // WebP: RIFF....WEBP + VP8X/VP8L/VP8
    if bytes.len() >= 30 && &bytes[0..4] == b"RIFF" && &bytes[8..12] == b"WEBP" {
        if &bytes[12..16] == b"VP8X" {
            let w = 1 + (bytes[24] as u32 | ((bytes[25] as u32) << 8) | ((bytes[26] as u32) << 16));
            let h = 1 + (bytes[27] as u32 | ((bytes[28] as u32) << 8) | ((bytes[29] as u32) << 16));
            return Some(("WEBP", w, h));
        }
    }
    // JPEG: SOI + scan SOF0/SOF2
    if bytes.len() >= 4 && bytes[0] == 0xFF && bytes[1] == 0xD8 {
        let mut i = 2usize;
        while i + 9 < bytes.len() {
            if bytes[i] != 0xFF {
                i += 1;
                continue;
            }
            let marker = bytes[i + 1];
            i += 2;
            if marker == 0xD9 || marker == 0xDA {
                break;
            }
            if i + 2 > bytes.len() {
                break;
            }
            let seg_len = u16::from_be_bytes([bytes[i], bytes[i + 1]]) as usize;
            if matches!(marker, 0xC0 | 0xC1 | 0xC2) && i + 7 <= bytes.len() {
                let h = u16::from_be_bytes([bytes[i + 3], bytes[i + 4]]) as u32;
                let w = u16::from_be_bytes([bytes[i + 5], bytes[i + 6]]) as u32;
                return Some(("JPEG", w, h));
            }
            if seg_len < 2 || i + seg_len > bytes.len() {
                break;
            }
            i += seg_len;
        }
    }
    // PSD / PSB: "8BPS", height @ 14..18 BE, width @ 18..22 BE
    if bytes.len() >= 22 && &bytes[0..4] == b"8BPS" {
        let h = u32::from_be_bytes([bytes[14], bytes[15], bytes[16], bytes[17]]);
        let w = u32::from_be_bytes([bytes[18], bytes[19], bytes[20], bytes[21]]);
        if w > 0 && h > 0 {
            let tag = if u16::from_be_bytes([bytes[4], bytes[5]]) == 2 { "PSB" } else { "PSD" };
            return Some((tag, w, h));
        }
    }
    // QOI: "qoif", width @ 4..8 BE, height @ 8..12 BE
    if bytes.len() >= 12 && &bytes[0..4] == b"qoif" {
        let w = u32::from_be_bytes([bytes[4], bytes[5], bytes[6], bytes[7]]);
        let h = u32::from_be_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
        if w > 0 && h > 0 {
            return Some(("QOI", w, h));
        }
    }
    // DDS: "DDS ", height @ 12..16 LE, width @ 16..20 LE
    if bytes.len() >= 20 && &bytes[0..4] == b"DDS " {
        let h = u32::from_le_bytes([bytes[12], bytes[13], bytes[14], bytes[15]]);
        let w = u32::from_le_bytes([bytes[16], bytes[17], bytes[18], bytes[19]]);
        if w > 0 && h > 0 {
            return Some(("DDS", w, h));
        }
    }
    None
}

pub fn parse_markdown_blocks(text: &str) -> Vec<MarkdownBlock> {
    let mut blocks = Vec::new();
    let mut in_code = false;
    let mut code_lang = String::new();
    let mut code_lines = Vec::new();

    for line in text.lines() {
        let trimmed = line.trim_end_matches('\r');
        if let Some(fence) = trimmed.trim_start().strip_prefix("```") {
            if in_code {
                blocks.push(MarkdownBlock::CodeBlock {
                    lang: std::mem::take(&mut code_lang),
                    lines: std::mem::take(&mut code_lines),
                });
                in_code = false;
            } else {
                in_code = true;
                code_lang = fence.trim().to_string();
            }
            continue;
        }
        if in_code {
            code_lines.push(trimmed.to_string());
            continue;
        }
        let s = trimmed.trim();
        if s.is_empty() {
            continue;
        }
        if s == "---" || s == "***" {
            blocks.push(MarkdownBlock::Divider);
        } else if let Some(h) = s.strip_prefix("### ") {
            blocks.push(MarkdownBlock::Heading { level: 3, text: h.to_string() });
        } else if let Some(h) = s.strip_prefix("## ") {
            blocks.push(MarkdownBlock::Heading { level: 2, text: h.to_string() });
        } else if let Some(h) = s.strip_prefix("# ") {
            blocks.push(MarkdownBlock::Heading { level: 1, text: h.to_string() });
        } else if let Some(q) = s.strip_prefix("> ") {
            blocks.push(MarkdownBlock::Quote(q.to_string()));
        } else if let Some(b) = s.strip_prefix("- ").or_else(|| s.strip_prefix("* ")) {
            blocks.push(MarkdownBlock::Bullet(b.to_string()));
        } else {
            blocks.push(MarkdownBlock::Paragraph(s.to_string()));
        }
    }
    if in_code && !code_lines.is_empty() {
        blocks.push(MarkdownBlock::CodeBlock {
            lang: code_lang,
            lines: code_lines,
        });
    }
    blocks
}

pub fn format_hex_dump(bytes: &[u8]) -> Vec<String> {
    let mut out = Vec::new();
    for (row_idx, chunk) in bytes.chunks(16).enumerate() {
        let offset = row_idx * 16;
        let mut hex = String::with_capacity(48);
        let mut ascii = String::with_capacity(16);
        for i in 0..16 {
            if let Some(&b) = chunk.get(i) {
                hex.push_str(&format!("{b:02X} "));
                ascii.push(if (0x20..=0x7E).contains(&b) { b as char } else { '.' });
            } else {
                hex.push_str("   ");
                ascii.push(' ');
            }
            if i == 7 {
                hex.push(' ');
            }
        }
        out.push(format!("{offset:08X}  {hex} |{ascii}|"));
    }
    out
}

fn parse_delimited(text: &str, delimiter: char) -> (Vec<String>, Vec<Vec<String>>) {
    let mut lines = text.lines();
    let headers = lines
        .next()
        .map(|l| l.split(delimiter).map(|c| c.trim().trim_matches('"').to_string()).collect())
        .unwrap_or_default();
    let rows = lines
        .take(500)
        .map(|l| l.split(delimiter).map(|c| c.trim().trim_matches('"').to_string()).collect())
        .collect();
    (headers, rows)
}

fn code_language_for_ext(ext: &str) -> Option<&'static str> {
    match ext {
        "rs" => Some("Rust"),
        "cpp" | "cc" | "cxx" | "hpp" | "h" => Some("C++"),
        "c" => Some("C"),
        "ts" | "tsx" => Some("TypeScript"),
        "js" | "jsx" | "mjs" => Some("JavaScript"),
        "py" => Some("Python"),
        "go" => Some("Go"),
        "java" => Some("Java"),
        "cs" => Some("C#"),
        "toml" => Some("TOML"),
        "yaml" | "yml" => Some("YAML"),
        "xml" | "html" | "htm" => Some("Markup"),
        "css" | "scss" => Some("CSS"),
        "ps1" | "sh" | "bat" | "cmd" => Some("Shell"),
        "ini" | "cfg" | "conf" | "log" | "txt" | "cmake" | "sql" | "lua" => Some("Text"),
        _ => None,
    }
}

fn magic_binary_hint(bytes: &[u8], ext: &str) -> String {
    if bytes.starts_with(b"%PDF-") {
        "PDF Document".to_string()
    } else if bytes.starts_with(b"PK\x03\x04") {
        match ext {
            "docx" => "Word Document (OOXML)".to_string(),
            "xlsx" => "Excel Workbook (OOXML)".to_string(),
            "pptx" => "PowerPoint (OOXML)".to_string(),
            _ => "ZIP / OOXML Archive".to_string(),
        }
    } else if bytes.starts_with(b"MZ") {
        "Windows PE Binary".to_string()
    } else if bytes.starts_with(b"\x7FELF") {
        "ELF Binary".to_string()
    } else if !ext.is_empty() {
        format!("{} Binary", ext.to_ascii_uppercase())
    } else {
        "Binary".to_string()
    }
}

fn classify_io_error_code(err: &std::io::Error) -> &'static str {
    match err.kind() {
        std::io::ErrorKind::NotFound => "NOT_FOUND",
        std::io::ErrorKind::PermissionDenied => "PERMISSION_DENIED",
        _ => "IO",
    }
}

fn bounded_lines(text: &str) -> (Vec<String>, bool) {
    let mut out = Vec::new();
    let mut hit_cap = false;
    for line in text.lines() {
        if out.len() >= MAX_PREVIEW_LINES {
            hit_cap = true;
            break;
        }
        out.push(line.to_owned());
    }
    (out, hit_cap)
}

fn image_format_label(ext: &str) -> String {
    match ext {
        "raw" | "dng" | "cr2" | "cr3" | "nef" | "arw" | "orf" | "rw2" | "pef" | "raf" | "srw" => {
            format!("{} (RAW)", ext.to_ascii_uppercase())
        }
        _ => ext.to_ascii_uppercase(),
    }
}

pub fn load_quicklook_document(path: &Path) -> QuickLookDocument {
    let display_path = clean_display_path(path);
    let file_name = path
        .file_name()
        .and_then(|s| s.to_str())
        .map(ToOwned::to_owned)
        .unwrap_or_else(|| display_path.clone());
    let extension = path
        .extension()
        .and_then(|s| s.to_str())
        .map(|s| s.to_ascii_lowercase())
        .unwrap_or_default();

    let meta = match std::fs::metadata(path) {
        Ok(m) => m,
        Err(err) => {
            return QuickLookDocument {
                path: path.to_path_buf(),
                display_path,
                file_name,
                extension,
                byte_size: 0,
                format_badge: "Unavailable".to_string(),
                source_text: None,
                content: PreviewContent::Error(format!(
                    "UNREADABLE_PATH:{}",
                    classify_io_error_code(&err)
                )),
            };
        }
    };

    if meta.is_dir() {
        let mut entries = Vec::new();
        if let Ok(rd) = std::fs::read_dir(path) {
            for ent in rd.flatten().take(400) {
                let name = ent.file_name().to_string_lossy().to_string();
                let em = ent.metadata().ok();
                let is_dir = em.as_ref().map(|m| m.is_dir()).unwrap_or(false);
                let sz = em.as_ref().map(|m| m.len()).unwrap_or(0);
                entries.push((name, is_dir, sz));
            }
        }
        entries.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.to_lowercase().cmp(&b.0.to_lowercase())));
        let total_shown = entries.len();
        return QuickLookDocument {
            path: path.to_path_buf(),
            display_path,
            file_name,
            extension,
            byte_size: 0,
            format_badge: "Directory".to_string(),
            source_text: None,
            content: PreviewContent::Directory { entries, total_shown },
        };
    }

    let byte_size = meta.len();
    if is_viewer_image_ext(&extension) {
        let header = read_bounded(path, MAX_HEADER_PROBE_BYTES).ok().map(|(b, _)| b).unwrap_or_default();
        let (fmt, width, height) = match probe_image_dimensions(&header) {
            Some((f, w, h)) => (f.to_string(), Some(w), Some(h)),
            None => (image_format_label(&extension), None, None),
        };
        let badge = match (width, height) {
            (Some(w), Some(h)) => format!("{fmt} · {w}×{h}"),
            _ => fmt.clone(),
        };
        let inline_supported = is_inline_gpui_image_ext(&extension);
        return QuickLookDocument {
            path: path.to_path_buf(),
            display_path,
            file_name,
            extension,
            byte_size,
            format_badge: badge,
            source_text: None,
            content: PreviewContent::Image {
                format: fmt,
                width,
                height,
                path: path.to_path_buf(),
                inline_supported,
            },
        };
    }

    let (bytes, truncated) = match read_bounded(path, MAX_TEXT_PREVIEW_BYTES) {
        Ok(v) => v,
        Err(err) => {
            return QuickLookDocument {
                path: path.to_path_buf(),
                display_path,
                file_name,
                extension,
                byte_size,
                format_badge: "Error".to_string(),
                source_text: None,
                content: PreviewContent::Error(format!(
                    "READ_FAILED:{}",
                    classify_io_error_code(&err)
                )),
            };
        }
    };

    if let Some(text) = decode_text_bytes(&bytes) {
        if matches!(extension.as_str(), "md" | "markdown") {
            let blocks = parse_markdown_blocks(&text);
            let (raw_lines, lines_cut) = bounded_lines(&text);
            return QuickLookDocument {
                path: path.to_path_buf(),
                display_path,
                file_name,
                extension,
                byte_size,
                format_badge: "Markdown".to_string(),
                source_text: Some(text),
                content: PreviewContent::Markdown { blocks, raw_lines, truncated: truncated || lines_cut },
            };
        }
        if extension == "json" {
            let (raw_lines, raw_cut) = bounded_lines(&text);
            let (pretty_lines, valid, pretty_cut) = if !truncated && text.len() <= MAX_JSON_PRETTY_BYTES {
                match serde_json::from_str::<serde_json::Value>(&text) {
                    Ok(v) => {
                        let pretty = serde_json::to_string_pretty(&v).unwrap_or_else(|_| text.clone());
                        let (lines, cut) = bounded_lines(&pretty);
                        (lines, true, cut)
                    }
                    Err(_) => (raw_lines.clone(), false, raw_cut),
                }
            } else {
                (raw_lines.clone(), false, raw_cut)
            };
            return QuickLookDocument {
                path: path.to_path_buf(),
                display_path,
                file_name,
                extension,
                byte_size,
                format_badge: if valid { "JSON".to_string() } else { "JSON (Raw)".to_string() },
                source_text: Some(text),
                content: PreviewContent::Json {
                    pretty_lines,
                    raw_lines,
                    valid,
                    truncated: truncated || raw_cut || pretty_cut,
                },
            };
        }
        if matches!(extension.as_str(), "csv" | "tsv") {
            let delim = if extension == "tsv" { '\t' } else { ',' };
            let (headers, rows) = parse_delimited(&text, delim);
            let badge = extension.to_ascii_uppercase();
            return QuickLookDocument {
                path: path.to_path_buf(),
                display_path,
                file_name,
                extension,
                byte_size,
                format_badge: badge,
                source_text: Some(text),
                content: PreviewContent::Csv { headers, rows, delimiter: delim, truncated },
            };
        }
        let lang = code_language_for_ext(&extension).unwrap_or("Text").to_string();
        let (lines, lines_cut) = bounded_lines(&text);
        return QuickLookDocument {
            path: path.to_path_buf(),
            display_path,
            file_name,
            extension,
            byte_size,
            format_badge: lang.clone(),
            source_text: Some(text),
            content: PreviewContent::Code { language: lang, lines, truncated: truncated || lines_cut },
        };
    }

    let hex_slice = &bytes[..bytes.len().min(MAX_HEX_PREVIEW_BYTES)];
    let hint = magic_binary_hint(&bytes, &extension);
    QuickLookDocument {
        path: path.to_path_buf(),
        display_path,
        file_name,
        extension,
        byte_size,
        format_badge: hint.clone(),
        source_text: None,
        content: PreviewContent::BinaryHex {
            format_hint: hint,
            lines: format_hex_dump(hex_slice),
            truncated: truncated || bytes.len() > MAX_HEX_PREVIEW_BYTES,
        },
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn quicklook_decodes_markdown_json_csv_png_viewer_formats_hex_and_dir() {
        let sandbox = crate::test_temp_dir().join(format!("unit-ql-{}", std::process::id()));
        std::fs::create_dir_all(&sandbox).expect("mkdir ql sandbox");

        let md_path = sandbox.join("guide.md");
        std::fs::write(&md_path, "# Title\n- item 1\n> note\n```rs\nfn main() {\n    println!(\"ok\");\n}\n```\n").unwrap();
        let md_doc = load_quicklook_document(&md_path);
        assert_eq!(md_doc.source_text, Some(std::fs::read_to_string(&md_path).unwrap()));
        let code_path = sandbox.join("sample.cpp");
        let source = "// 示例\r\nint x;\r\n";
        std::fs::write(&code_path, source).unwrap();
        assert_eq!(load_quicklook_document(&code_path).source_text.as_deref(), Some(source));
        let large = "a".repeat(MAX_TEXT_PREVIEW_BYTES - 1) + "示例\r\n";
        std::fs::write(&code_path, &large).unwrap();
        let doc = load_quicklook_document(&code_path);
        let prefix = doc.source_text.as_deref().unwrap();
        assert_ne!(prefix, large);
        assert_eq!(full_text(&doc.path, doc.byte_size, prefix), Some(large));
        assert!(full_text(&doc.path, MAX_FULL_COPY_BYTES + 1, prefix).is_none());
        std::fs::write(&code_path, source).unwrap();
        assert!(full_text(&doc.path, doc.byte_size, prefix).is_none());
        assert_eq!(md_doc.format_badge, "Markdown");
        assert!(md_doc.supports_raw_toggle());
        match &md_doc.content {
            PreviewContent::Markdown { blocks, .. } => {
                let flat = flatten_markdown_rows(blocks);
                assert!(blocks.len() >= 4);
                assert!(flat.iter().any(|r| matches!(r, MarkdownDisplayRow::CodeLine(l) if l.contains("println!"))));
                assert!(flat.iter().any(|r| matches!(r, MarkdownDisplayRow::CodeLine(l) if l == "}")));
            }
            other => panic!("expected Markdown, got {other:?}"),
        }

        let json_path = sandbox.join("data.json");
        std::fs::write(&json_path, r#"{"app":"Co-op Tools","count":32}"#).unwrap();
        let json_doc = load_quicklook_document(&json_path);
        assert_eq!(json_doc.source_text.as_deref(), Some(r#"{"app":"Co-op Tools","count":32}"#));
        assert!(matches!(json_doc.content, PreviewContent::Json { valid: true, ref pretty_lines, .. } if pretty_lines.len() >= 3));

        let csv_path = sandbox.join("table.csv");
        std::fs::write(&csv_path, "name,port\napi,8080\nweb,3000\n").unwrap();
        assert!(matches!(load_quicklook_document(&csv_path).content, PreviewContent::Csv { ref rows, .. } if rows.len() == 2));

        let png_path = sandbox.join("sample.png");
        let mut png_hdr = Vec::from(&b"\x89PNG\r\n\x1A\n"[..]);
        png_hdr.extend_from_slice(&13u32.to_be_bytes());
        png_hdr.extend_from_slice(b"IHDR");
        png_hdr.extend_from_slice(&640u32.to_be_bytes());
        png_hdr.extend_from_slice(&480u32.to_be_bytes());
        png_hdr.extend_from_slice(&[8, 6, 0, 0, 0]);
        std::fs::write(&png_path, &png_hdr).unwrap();
        let img_doc = load_quicklook_document(&png_path);
        assert!(img_doc.is_image());
        assert_eq!(img_doc.format_badge, "PNG · 640×480");

        // 41+ viewer formats (AVIF/HEIC/PSD/SVG/DNG) recognized as Image with inline_supported=false.
        assert!(VIEWER_IMAGE_EXTENSIONS.len() >= 41);
        for ext in ["avif", "heic", "psd", "svg", "dng", "qoi", "dds", "tga", "tiff"] {
            assert!(is_viewer_image_ext(ext), "missing viewer ext {ext}");
            assert!(!is_inline_gpui_image_ext(ext));
        }
        let avif_path = sandbox.join("photo.avif");
        std::fs::write(&avif_path, b"\x00\x00\x00\x1cftypavif").unwrap();
        let avif_doc = load_quicklook_document(&avif_path);
        assert!(matches!(avif_doc.content, PreviewContent::Image { inline_supported: false, .. }));

        let bin_path = sandbox.join("doc.pdf");
        std::fs::write(&bin_path, b"%PDF-1.7\x00\x01\x02\x03\x04\x05\x06\x07").unwrap();
        assert!(matches!(load_quicklook_document(&bin_path).content, PreviewContent::BinaryHex { ref format_hint, .. } if format_hint == "PDF Document"));

        let dir_doc = load_quicklook_document(&sandbox);
        assert!(matches!(dir_doc.content, PreviewContent::Directory { total_shown, .. } if total_shown >= 5));
        let u16_path = sandbox.join("utf16.txt");
        let mut u16_bytes = vec![0xFF, 0xFE];
        for cu in "Co-op Tools".encode_utf16() {
            u16_bytes.extend_from_slice(&cu.to_le_bytes());
        }
        std::fs::write(&u16_path, &u16_bytes).unwrap();
        assert!(matches!(load_quicklook_document(&u16_path).content, PreviewContent::Code { ref lines, .. } if lines == &vec!["Co-op Tools"]));
    }
}
