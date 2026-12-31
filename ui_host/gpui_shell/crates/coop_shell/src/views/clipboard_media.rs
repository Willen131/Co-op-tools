// Purpose: Bounded GPU RenderImage LRU cache, PNG validator, thumb scheduler, and row text/path formatters.
// Entry: LruImageCache, DetailThumbScheduler, decode_png_to_render_image(), clean_body_preview(), split_file_summary().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_media.rs (W2-04 WRITE_LOCK).
// Ownership: Owns bounded Arc<RenderImage> textures and releases evicted GPU sprites via cx.drop_image().
// Thread: PNG decode runs on background executor; LruImageCache and DetailThumbScheduler live on UI-Thread.
// Failure: Rejects malformed/oversized PNG payloads cleanly and degrades to SVG icons without status noise.

use std::collections::{HashMap, HashSet, VecDeque};
use std::ops::Range;
use std::sync::Arc;

use base64::Engine as _;
use gpui_kit::{App, Image, ImageFormat, RenderImage, SvgRenderer};

use super::client::{ClipboardDetailResponse, ClipboardEntry};

pub(super) const MAX_ROW_THUMBS: usize = 96;
pub(super) const HIDE_KEEP_HOT_THUMBS: usize = 16;
pub(super) const MAX_THUMB_IN_FLIGHT: usize = 3;

const MAX_PNG_BYTES: usize = 512 * 1024;
const MAX_BASE64_BYTES: usize = 720 * 1024;
const MAX_PNG_DIM: u32 = 2048;
const VIEWPORT_KEEP_MARGIN: usize = 6;
const MAX_BODY_PREVIEW_CHARS: usize = 240;

pub(super) fn is_image_kind(kind: &str) -> bool {
    matches!(kind, "png" | "dib")
}

/// Validate Base64 PNG header, IHDR chunk, and dimension bounds before decoding.
pub(super) fn decode_verified_png_bytes(raw_b64: &str) -> Option<Vec<u8>> {
    let trimmed = raw_b64
        .trim()
        .strip_prefix("data:image/png;base64,")
        .unwrap_or(raw_b64.trim());
    if trimmed.is_empty() || trimmed.len() > MAX_BASE64_BYTES {
        return None;
    }
    let bytes = base64::engine::general_purpose::STANDARD.decode(trimmed).ok()?;
    if bytes.len() < 33 || bytes.len() > MAX_PNG_BYTES {
        return None;
    }
    if !bytes.starts_with(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR") {
        return None;
    }
    let w = u32::from_be_bytes(bytes.get(16..20)?.try_into().ok()?);
    let h = u32::from_be_bytes(bytes.get(20..24)?.try_into().ok()?);
    if !(1..=MAX_PNG_DIM).contains(&w) || !(1..=MAX_PNG_DIM).contains(&h) {
        return None;
    }
    Some(bytes)
}

/// Decode a validated Base64 PNG into a GPUI RenderImage off the UI thread.
pub(super) fn decode_png_to_render_image(
    raw_b64: &str,
    svg_renderer: SvgRenderer,
) -> Option<Arc<RenderImage>> {
    let bytes = decode_verified_png_bytes(raw_b64)?;
    Image::from_bytes(ImageFormat::Png, bytes)
        .to_image_data(svg_renderer)
        .ok()
}

/// Generic bounded LRU core for row textures so eviction order is unit-testable without a GPU.
struct BoundedLru<V> {
    map: HashMap<i64, V>,
    order: VecDeque<i64>,
}

impl<V> Default for BoundedLru<V> {
    fn default() -> Self {
        Self {
            map: HashMap::new(),
            order: VecDeque::new(),
        }
    }
}

impl<V> BoundedLru<V> {
    fn get(&self, id: i64) -> Option<&V> {
        self.map.get(&id)
    }

    fn contains(&self, id: i64) -> bool {
        self.map.contains_key(&id)
    }

    fn touch(&mut self, id: i64) {
        if !self.map.contains_key(&id) {
            return;
        }
        if self.order.back().copied() == Some(id) {
            return;
        }
        if let Some(pos) = self.order.iter().position(|&k| k == id) {
            self.order.remove(pos);
        }
        self.order.push_back(id);
    }

    fn insert_capped(&mut self, id: i64, val: V, cap: usize) -> Vec<V> {
        let mut evicted = Vec::new();
        if let Some(old) = self.map.remove(&id) {
            evicted.push(old);
            if let Some(pos) = self.order.iter().position(|&k| k == id) {
                self.order.remove(pos);
            }
        }
        while self.map.len() >= cap {
            let Some(oldest) = self.order.pop_front() else {
                break;
            };
            if let Some(old) = self.map.remove(&oldest) {
                evicted.push(old);
            }
        }
        if cap > 0 {
            self.map.insert(id, val);
            self.order.push_back(id);
        } else {
            evicted.push(val);
        }
        evicted
    }

    fn shrink_to(&mut self, keep: usize) -> Vec<V> {
        let mut evicted = Vec::new();
        while self.map.len() > keep {
            let Some(oldest) = self.order.pop_front() else {
                break;
            };
            if let Some(old) = self.map.remove(&oldest) {
                evicted.push(old);
            }
        }
        evicted
    }
}

#[derive(Default)]
pub(super) struct LruImageCache {
    thumbs: BoundedLru<Arc<RenderImage>>,
    hd_preview: Option<(i64, Arc<RenderImage>)>,
    detail: Option<(i64, ClipboardDetailResponse)>,
}

impl LruImageCache {
    pub(super) fn peek_thumb(&self, id: i64) -> Option<Arc<RenderImage>> {
        self.thumbs.get(id).cloned()
    }

    pub(super) fn has_thumb(&self, id: i64) -> bool {
        self.thumbs.contains(id)
    }

    pub(super) fn touch_thumb(&mut self, id: i64) {
        self.thumbs.touch(id);
    }

    pub(super) fn insert_thumb(&mut self, id: i64, img: Arc<RenderImage>, cx: &mut App) {
        for evicted in self.thumbs.insert_capped(id, img, MAX_ROW_THUMBS) {
            let _ = cx.drop_image(evicted, None);
        }
    }

    pub(super) fn hd_preview_for(&self, id: i64) -> Option<Arc<RenderImage>> {
        self.hd_preview
            .as_ref()
            .and_then(|(cached_id, img)| (*cached_id == id).then(|| Arc::clone(img)))
    }

    pub(super) fn set_hd_preview(&mut self, id: i64, img: Arc<RenderImage>, cx: &mut App) {
        if let Some((_, old)) = self.hd_preview.replace((id, img)) {
            let _ = cx.drop_image(old, None);
        }
    }

    pub(super) fn detail_for(&self, id: i64) -> Option<&ClipboardDetailResponse> {
        self.detail
            .as_ref()
            .and_then(|(cached_id, detail)| (*cached_id == id).then_some(detail))
    }

    pub(super) fn set_detail(&mut self, id: i64, detail: ClipboardDetailResponse) {
        self.detail = Some((id, detail));
    }

    pub(super) fn shrink_on_hide(&mut self, keep_thumbs: usize, cx: &mut App) {
        if let Some((_, old)) = self.hd_preview.take() {
            let _ = cx.drop_image(old, None);
        }
        for evicted in self.thumbs.shrink_to(keep_thumbs) {
            let _ = cx.drop_image(evicted, None);
        }
    }

    pub(super) fn clear_all(&mut self, cx: &mut App) {
        self.shrink_on_hide(0, cx);
        self.detail = None;
    }
}

pub(super) struct DetailThumbScheduler {
    in_flight: HashSet<i64>,
    failed: HashSet<i64>,
    pending_lifo: VecDeque<(usize, i64)>,
    active_pipes: usize,
    visible_range: Range<usize>,
    detail_supported: bool,
    session_gen: u64,
}

impl Default for DetailThumbScheduler {
    fn default() -> Self {
        Self {
            in_flight: HashSet::new(),
            failed: HashSet::new(),
            pending_lifo: VecDeque::new(),
            active_pipes: 0,
            visible_range: 0..0,
            detail_supported: true,
            session_gen: 1,
        }
    }
}

impl DetailThumbScheduler {
    pub(super) fn is_supported(&self) -> bool {
        self.detail_supported
    }

    pub(super) fn mark_unsupported(&mut self) {
        self.detail_supported = false;
        self.pending_lifo.clear();
        self.in_flight.clear();
    }

    pub(super) fn session_gen(&self) -> u64 {
        self.session_gen
    }

    pub(super) fn visible_range(&self) -> Range<usize> {
        self.visible_range.clone()
    }

    pub(super) fn set_visible_range(&mut self, range: Range<usize>) {
        self.visible_range = range;
    }

    pub(super) fn is_in_flight(&self, id: i64) -> bool {
        self.in_flight.contains(&id)
    }

    pub(super) fn is_failed(&self, id: i64) -> bool {
        self.failed.contains(&id)
    }
    pub(super) fn enqueue(&mut self, row_idx: usize, id: i64, already_cached: bool) -> bool {
        if !self.detail_supported
            || already_cached
            || self.in_flight.contains(&id)
            || self.failed.contains(&id)
        {
            return false;
        }
        self.in_flight.insert(id);
        self.pending_lifo.push_back((row_idx, id));
        true
    }

    pub(super) fn pop_next_runnable(&mut self) -> Option<(usize, i64)> {
        if !self.detail_supported || self.active_pipes >= MAX_THUMB_IN_FLIGHT {
            return None;
        }
        while let Some((row_idx, id)) = self.pending_lifo.pop_back() {
            let outside = !self.visible_range.is_empty()
                && (row_idx.saturating_add(VIEWPORT_KEEP_MARGIN) < self.visible_range.start
                    || row_idx > self.visible_range.end.saturating_add(VIEWPORT_KEEP_MARGIN));
            if outside {
                self.in_flight.remove(&id);
                continue;
            }
            self.active_pipes += 1;
            return Some((row_idx, id));
        }
        None
    }

    pub(super) fn finish_pipe(&mut self, id: i64, succeeded: bool, session_gen: u64) {
        self.active_pipes = self.active_pipes.saturating_sub(1);
        if self.session_gen == session_gen {
            self.in_flight.remove(&id);
            if !succeeded {
                self.failed.insert(id);
            }
        }
    }

    pub(super) fn cancel_pending_on_hide(&mut self) {
        self.session_gen = self.session_gen.wrapping_add(1);
        self.pending_lifo.clear();
        self.in_flight.clear();
        self.visible_range = 0..0;
    }

    pub(super) fn reset_for_list_reload(&mut self) {
        self.session_gen = self.session_gen.wrapping_add(1);
        self.pending_lifo.clear();
        self.in_flight.clear();
        self.failed.clear();
        self.visible_range = 0..0;
    }
}

/// Remove empty lines and collapse repeated whitespace/newlines/tabs into crisp single spaces.
pub(super) fn clean_body_preview(raw: &str) -> String {
    let mut out = String::new();
    let mut chars = 0usize;
    for line in raw.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        for word in trimmed.split_whitespace() {
            if chars >= MAX_BODY_PREVIEW_CHARS {
                return out;
            }
            if !out.is_empty() {
                out.push(' ');
                chars += 1;
            }
            for ch in word.chars() {
                if chars >= MAX_BODY_PREVIEW_CHARS {
                    return out;
                }
                out.push(ch);
                chars += 1;
            }
        }
    }
    out
}

/// Split a Windows/POSIX file path into `(leaf_name, parent_dir)`.
pub(super) fn split_path_leaf_and_parent(raw: &str) -> (String, String) {
    let clean = raw.trim().trim_end_matches(['\\', '/']);
    if clean.is_empty() {
        return (String::new(), String::new());
    }
    if let Some(pos) = clean.rfind(['\\', '/']) {
        let leaf = clean[pos + 1..].trim();
        let parent = clean[..pos].trim_end_matches(['\\', '/']);
        let parent_out = if parent.len() == 2 && parent.ends_with(':') {
            format!("{parent}\\")
        } else {
            parent.to_string()
        };
        if !leaf.is_empty() {
            return (leaf.to_string(), parent_out);
        }
    }
    (clean.to_string(), String::new())
}

/// Derive `(first_file_name, parent_dir, file_count)` with full legacy preview fallback.
pub(super) fn split_file_summary(entry: &ClipboardEntry) -> (String, String, u32) {
    let lines: Vec<&str> = entry
        .preview
        .lines()
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .collect();
    let first_line = lines.first().copied().unwrap_or_default();
    let (leaf, inferred_parent) = split_path_leaf_and_parent(first_line);
    let parent = if !entry.parent_dir.trim().is_empty() {
        entry.parent_dir.trim().to_string()
    } else {
        inferred_parent
    };
    let count = if entry.file_count > 0 {
        entry.file_count
    } else {
        lines.len().max(1) as u32
    };
    (leaf, parent, count)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bounded_lru_caps_at_96_and_shrinks_to_16() {
        let mut lru: BoundedLru<i64> = BoundedLru::default();
        for id in 1..=120 {
            let dropped = lru.insert_capped(id, id * 10, MAX_ROW_THUMBS);
            if id <= MAX_ROW_THUMBS as i64 {
                assert!(dropped.is_empty());
            } else {
                assert_eq!(dropped, vec![(id - MAX_ROW_THUMBS as i64) * 10]);
            }
        }
        assert_eq!(lru.map.len(), MAX_ROW_THUMBS);
        assert!(!lru.contains(1));
        assert!(lru.contains(25));
        lru.touch(25);
        let shrunk = lru.shrink_to(HIDE_KEEP_HOT_THUMBS);
        assert_eq!(shrunk.len(), MAX_ROW_THUMBS - HIDE_KEEP_HOT_THUMBS);
        assert_eq!(lru.map.len(), HIDE_KEEP_HOT_THUMBS);
        assert!(lru.contains(25));
        assert!(lru.contains(120));
    }

    #[test]
    fn thumb_scheduler_enforces_cap_3_dedup_and_viewport_lifo() {
        let mut sched = DetailThumbScheduler::default();
        sched.set_visible_range(10..15);
        assert!(sched.enqueue(0, 100, false));
        assert!(sched.enqueue(11, 101, false));
        assert!(!sched.enqueue(11, 101, false));
        assert!(sched.enqueue(12, 102, false));
        assert!(sched.enqueue(13, 103, false));
        assert!(sched.enqueue(14, 104, false));

        assert_eq!(sched.pop_next_runnable(), Some((14, 104)));
        assert_eq!(sched.pop_next_runnable(), Some((13, 103)));
        assert_eq!(sched.pop_next_runnable(), Some((12, 102)));
        assert_eq!(sched.pop_next_runnable(), None);

        let g = sched.session_gen();
        sched.finish_pipe(104, false, g);
        assert!(sched.is_failed(104));
        assert!(!sched.enqueue(14, 104, false));
        assert_eq!(sched.pop_next_runnable(), Some((11, 101)));
        // Row 0 is far outside visible range 10..15 and should be pruned.
        sched.finish_pipe(103, true, g);
        assert_eq!(sched.pop_next_runnable(), None);
        assert!(!sched.is_in_flight(100));
    }

    #[test]
    fn png_validator_accepts_valid_header_and_rejects_bad_payloads() {
        let mut png = Vec::new();
        png.extend_from_slice(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR");
        png.extend_from_slice(&160u32.to_be_bytes());
        png.extend_from_slice(&90u32.to_be_bytes());
        png.extend_from_slice(&[8, 6, 0, 0, 0, 0, 0, 0, 0]);
        let b64 = base64::engine::general_purpose::STANDARD.encode(&png);
        assert!(decode_verified_png_bytes(&b64).is_some());
        assert!(decode_verified_png_bytes("not-base64!!!").is_none());
        let bad = base64::engine::general_purpose::STANDARD.encode(b"GIF89a012345678901234567890123456789");
        assert!(decode_verified_png_bytes(&bad).is_none());
    }

    #[test]
    fn clean_body_and_file_summary_handle_legacy_and_v3() {
        assert_eq!(clean_body_preview("\r\n  \n  hello\t\tworld \n\n  foo  "), "hello world foo");
        let legacy = ClipboardEntry {
            id: 7,
            kind: "files".into(),
            preview: "F:\\Docs\\report.pdf\nF:\\Docs\\notes.md".into(),
            name: String::new(),
            pinned: false,
            group: String::new(),
            time: 0,
            width: 0,
            height: 0,
            has_thumb: false,
            file_count: 0,
            parent_dir: String::new(),
        };
        assert_eq!(split_file_summary(&legacy), ("report.pdf".into(), "F:\\Docs".into(), 2));
    }

    #[test]
    fn image_cache_peek_touch_and_replacement_at_capacity() {
        // Frame-less images provide distinct identities without a renderer or GPU atlas.
        let image = || Arc::new(RenderImage::new(Vec::new()));
        let mut cache = LruImageCache::default();
        assert_eq!(MAX_ROW_THUMBS, 96);
        for id in 1..=96 {
            assert!(cache.thumbs.insert_capped(id, image(), MAX_ROW_THUMBS).is_empty());
        }
        let first = cache.peek_thumb(1).unwrap();
        let evicted = cache.thumbs.insert_capped(97, image(), MAX_ROW_THUMBS);
        assert_eq!(evicted.len(), 1);
        assert!(Arc::ptr_eq(&evicted[0], &first));
        assert!(!cache.has_thumb(1));

        cache.touch_thumb(2);
        cache.touch_thumb(2);
        cache.touch_thumb(1);
        let third = cache.peek_thumb(3).unwrap();
        let evicted = cache.thumbs.insert_capped(98, image(), MAX_ROW_THUMBS);
        assert_eq!(evicted.len(), 1);
        assert!(Arc::ptr_eq(&evicted[0], &third));
        assert!(cache.has_thumb(2) && !cache.has_thumb(3));

        let old = cache.peek_thumb(4).unwrap();
        let replacement = image();
        let evicted = cache.thumbs.insert_capped(4, replacement.clone(), MAX_ROW_THUMBS);
        assert_eq!(evicted.len(), 1);
        assert!(Arc::ptr_eq(&evicted[0], &old));
        assert!(Arc::ptr_eq(&cache.peek_thumb(4).unwrap(), &replacement));
        assert_eq!(cache.thumbs.map.len(), 96);
        assert_eq!(cache.thumbs.order.len(), 96);
        assert_eq!(cache.thumbs.order.front(), Some(&5));
        assert_eq!(cache.thumbs.shrink_to(4).len(), 92);
        assert_eq!(cache.thumbs.order, VecDeque::from([97, 2, 98, 4]));
        assert_eq!(cache.thumbs.shrink_to(0).len(), 4);
        assert!(cache.thumbs.map.is_empty() && cache.thumbs.order.is_empty());
    }
}
