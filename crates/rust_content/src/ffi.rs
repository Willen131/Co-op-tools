// Purpose: ffi
// Entry: coop_rs_scan_mapped_text
// Layer: L1 content kernel
// Thread: worker, no shared mutable document state
// Ownership: buffers borrowed synchronously, caller retains storage
// Copyright (c) 2026 yuan278501381 & contributors. GPL-3.0. Adapted for Co-op Tools.
// C ABI data contracts and panic-free FFI entrypoints for CoopTools_Service and CoopToolsTests.

use std::borrow::Cow;
use std::mem::{align_of, size_of};
use std::ptr;
use std::slice;

use crate::constants::{
    CANCEL_CHECK_BYTE_INTERVAL, CANCEL_CHECK_DOC_LINE_MASK, CANCEL_CHECK_LINE_MASK,
    CANCEL_CHECK_UTF16_UNIT_MASK, HUGE_LINE_BYTE_THRESHOLD, HUGE_LINE_WINDOW_RADIUS,
    INITIAL_FOLD_BUFFER_CAPACITY,
};
use crate::encoding::{detect_encoding_slice, read_utf16_unit, CoopDetectedEncoding};
use crate::matcher::{fold_u16_case, LinearUtf16Regex, RegexCompileStatus, RustMultiTermMatcher};
use crate::simd::{find_ascii_bytes_simd, find_byte_simd, find_exact_bytes_simd};

#[repr(C)]
#[derive(Copy, Clone, Debug)]
pub struct CoopUtf16Slice {
    pub ptr: *const u16,
    pub len: usize,
}

#[repr(C)]
#[derive(Copy, Clone, Debug)]
pub struct CoopByteSlice {
    pub ptr: *const u8,
    pub len: usize,
}

#[repr(C)]
#[derive(Copy, Clone, Debug)]
pub struct CoopByteTermVariants {
    pub is_ascii: u8,
    pub ascii_ptr: *const u8,
    pub ascii_len: usize,
    pub variants_ptr: *const CoopByteSlice,
    pub variants_count: usize,
}

pub struct CoopRegexHandle {
    inner: LinearUtf16Regex,
}

pub type CoopCancelCheckFn = Option<extern "C" fn(*const std::ffi::c_void) -> u8>;
pub type CoopFallbackDecodeLineFn = Option<
    extern "C" fn(
        *const std::ffi::c_void,
        *const u8,
        usize,
        u32,
        *mut u16,
        usize,
    ) -> usize,
>;
pub type CoopEmitSnippetFn = Option<
    extern "C" fn(
        *mut std::ffi::c_void,
        u32,
        *const u16,
        usize,
        u32,
        u32,
    ),
>;

#[inline]
unsafe fn safe_u8_slice<'a>(ptr: *const u8, len: usize) -> Option<&'a [u8]> {
    if ptr.is_null() || len > (isize::MAX as usize) {
        return None;
    }
    if len == 0 {
        return Some(&[]);
    }
    Some(slice::from_raw_parts(ptr, len))
}

#[inline]
unsafe fn safe_copy_slice<'a, T: Copy>(ptr: *const T, len: usize) -> Option<Cow<'a, [T]>> {
    if ptr.is_null() {
        return None;
    }
    if len == 0 {
        return Some(Cow::Borrowed(&[]));
    }
    let byte_len = len.checked_mul(size_of::<T>())?;
    if byte_len > (isize::MAX as usize) {
        return None;
    }
    if (ptr as usize) % align_of::<T>() == 0 {
        Some(Cow::Borrowed(slice::from_raw_parts(ptr, len)))
    } else {
        let mut owned = Vec::new();
        owned.try_reserve_exact(len).ok()?;
        for idx in 0..len {
            owned.push(ptr::read_unaligned(ptr.add(idx)));
        }
        Some(Cow::Owned(owned))
    }
}

#[no_mangle]
pub unsafe extern "C" fn coop_rs_detect_encoding(
    data_ptr: *const u8,
    len: usize,
    out_bom_offset: *mut usize,
) -> u32 {
    std::panic::catch_unwind(|| {
        if !out_bom_offset.is_null() && (out_bom_offset as usize) % align_of::<usize>() == 0 {
            *out_bom_offset = 0;
        } else if !out_bom_offset.is_null() {
            ptr::write_unaligned(out_bom_offset, 0);
        }
        let Some(slice) = safe_u8_slice(data_ptr, len) else {
            return CoopDetectedEncoding::UnknownBinary as u32;
        };
        if slice.is_empty() {
            return CoopDetectedEncoding::UnknownBinary as u32;
        }
        let (enc, bom) = detect_encoding_slice(slice);
        if !out_bom_offset.is_null() {
            if (out_bom_offset as usize) % align_of::<usize>() == 0 {
                *out_bom_offset = bom;
            } else {
                ptr::write_unaligned(out_bom_offset, bom);
            }
        }
        enc as u32
    }).unwrap_or(0)
}

#[no_mangle]
pub unsafe extern "C" fn coop_rs_find_ascii_pattern(
    data_ptr: *const u8,
    data_len: usize,
    pat_ptr: *const u8,
    pat_len: usize,
    case_sensitive: u8,
) -> usize {
    std::panic::catch_unwind(|| {
        if data_len == 0 || pat_len == 0 || data_len < pat_len {
            return usize::MAX;
        }
        let (Some(hay), Some(needle)) = (
            safe_u8_slice(data_ptr, data_len),
            safe_u8_slice(pat_ptr, pat_len),
        ) else {
            return usize::MAX;
        };
        find_ascii_bytes_simd(hay, needle, case_sensitive != 0).unwrap_or(usize::MAX)
    }).unwrap_or(usize::MAX)
}

#[no_mangle]
pub unsafe extern "C" fn coop_rs_find_exact_bytes(
    data_ptr: *const u8,
    data_len: usize,
    pat_ptr: *const u8,
    pat_len: usize,
) -> usize {
    std::panic::catch_unwind(|| {
        if data_len == 0 || pat_len == 0 || data_len < pat_len {
            return usize::MAX;
        }
        let (Some(hay), Some(needle)) = (
            safe_u8_slice(data_ptr, data_len),
            safe_u8_slice(pat_ptr, pat_len),
        ) else {
            return usize::MAX;
        };
        find_exact_bytes_simd(hay, needle).unwrap_or(usize::MAX)
    }).unwrap_or(usize::MAX)
}

#[no_mangle]
pub unsafe extern "C" fn coop_rs_match_utf16_document(
    text_ptr: *const u16,
    text_len: usize,
    terms_ptr: *const CoopUtf16Slice,
    terms_count: usize,
    case_sensitive: u8,
    max_snippets: usize,
    cancel_fn: CoopCancelCheckFn,
    cancel_ctx: *const std::ffi::c_void,
    emit_fn: CoopEmitSnippetFn,
    emit_ctx: *mut std::ffi::c_void,
) -> u8 {
    std::panic::catch_unwind(|| {
        if text_len == 0 || terms_count == 0 || cancel_fn.is_some_and(|f| f(cancel_ctx) != 0) {
            return 0;
        }
        let (Some(full_text_cow), Some(raw_term_structs)) = (
            safe_copy_slice(text_ptr, text_len),
            safe_copy_slice(terms_ptr, terms_count),
        ) else {
            return 0;
        };
        let full_text: &[u16] = &full_text_cow;

        let mut owned_terms: Vec<Cow<'_, [u16]>> = Vec::new();
        if owned_terms.try_reserve_exact(terms_count).is_err() {
            return 0;
        }
        for ts in raw_term_structs.iter() {
            if ts.len > 0 {
                let Some(term) = safe_copy_slice(ts.ptr, ts.len) else { return 0; };
                owned_terms.push(term);
            }
        }
        if owned_terms.is_empty() {
            return 0;
        }
        let mut term_slices: Vec<&[u16]> = Vec::new();
        if term_slices.try_reserve_exact(owned_terms.len()).is_err() {
            return 0;
        }
        for c in &owned_terms {
            term_slices.push(c.as_ref());
        }

        let mut matcher = RustMultiTermMatcher::new(&term_slices, case_sensitive != 0, max_snippets);
        if !matcher.has_valid_terms() {
            return 0;
        }

        let mut line_number: u32 = 1;
        let mut line_start: usize = 0;
        let nl = b'\n' as u16;

        let max_term_u16 = term_slices.iter().map(|t| t.len()).max().unwrap_or(0);
        const MAX_DOC_LINE_CHUNK: usize = 32768;
        let overlap = max_term_u16
            .max(HUGE_LINE_WINDOW_RADIUS)
            .min(MAX_DOC_LINE_CHUNK / 2);

        for i in 0..=full_text.len() {
            if i != 0 && i & CANCEL_CHECK_UTF16_UNIT_MASK == 0
                && cancel_fn.is_some_and(|f| f(cancel_ctx) != 0)
            {
                return 0;
            }
            if i == full_text.len() || full_text[i] == nl {
                if (line_number & CANCEL_CHECK_DOC_LINE_MASK) == 0 {
                    if let Some(chk) = cancel_fn {
                        if chk(cancel_ctx) != 0 {
                            return 0;
                        }
                    }
                }
                if let Some(line_view) = full_text.get(line_start..i) {
                    if !line_view.is_empty() {
                        if line_view.len() <= MAX_DOC_LINE_CHUNK {
                            matcher.process_line(line_number, line_view);
                        } else {
                            let mut pos = 0usize;
                            while pos < line_view.len() {
                                if pos != 0 && cancel_fn.is_some_and(|f| f(cancel_ctx) != 0) {
                                    return 0;
                                }
                                let mut seg_start = pos;
                                if seg_start > 0
                                    && (0xDC00..=0xDFFF).contains(&line_view[seg_start])
                                    && seg_start + 1 < line_view.len()
                                {
                                    seg_start += 1;
                                }
                                let mut seg_end =
                                    pos.saturating_add(MAX_DOC_LINE_CHUNK).min(line_view.len());
                                if seg_end < line_view.len()
                                    && seg_end > seg_start
                                    && (0xD800..=0xDBFF).contains(&line_view[seg_end - 1])
                                {
                                    seg_end -= 1;
                                }
                                if let Some(seg) = line_view.get(seg_start..seg_end) {
                                    if !seg.is_empty() {
                                        matcher.process_line(line_number, seg);
                                        if matcher.can_stop_early() {
                                            break;
                                        }
                                    }
                                }
                                if seg_end >= line_view.len() {
                                    break;
                                }
                                let next_pos = seg_end.saturating_sub(overlap);
                                pos = if next_pos > pos { next_pos } else { seg_end };
                            }
                        }
                        if matcher.can_stop_early() {
                            break;
                        }
                    }
                }
                line_start = i.saturating_add(1);
                line_number = line_number.saturating_add(1);
            }
        }

        u8::from(matcher.finalize(emit_fn, emit_ctx))
    }).unwrap_or(0)
}

const MAX_FALLBACK_DECODE_CHUNK_BYTES: usize = 64 * 1024;

fn find_ascii_bytes_cancelable(
    hay: &[u8],
    pat: &[u8],
    case_sensitive: bool,
    cancelled: &impl Fn() -> bool,
) -> Result<Option<usize>, ()> {
    if pat.is_empty() || pat.len() > hay.len() {
        return Ok(None);
    }
    let mut from = 0usize;
    let starts = hay.len() - pat.len() + 1;
    while from < starts {
        if from != 0 && cancelled() {
            return Err(());
        }
        let end = from.saturating_add(CANCEL_CHECK_BYTE_INTERVAL).min(starts);
        let block = &hay[from..end + pat.len() - 1];
        if let Some(rel) = find_ascii_bytes_simd(block, pat, case_sensitive) {
            return Ok(Some(from + rel));
        }
        from = end;
    }
    Ok(None)
}

fn find_exact_bytes_cancelable(
    hay: &[u8],
    pat: &[u8],
    cancelled: &impl Fn() -> bool,
) -> Result<Option<usize>, ()> {
    if pat.is_empty() || pat.len() > hay.len() {
        return Ok(None);
    }
    let mut from = 0usize;
    let starts = hay.len() - pat.len() + 1;
    while from < starts {
        if from != 0 && cancelled() {
            return Err(());
        }
        let end = from.saturating_add(CANCEL_CHECK_BYTE_INTERVAL).min(starts);
        let block = &hay[from..end + pat.len() - 1];
        if let Some(rel) = find_exact_bytes_simd(block, pat) {
            return Ok(Some(from + rel));
        }
        from = end;
    }
    Ok(None)
}

fn is_ascii_cancellable(bytes: &[u8], cancelled: &impl Fn() -> bool) -> Result<bool, ()> {
    let mut offset = 0usize;
    while offset < bytes.len() {
        if offset != 0 && cancelled() {
            return Err(());
        }
        let end = offset.saturating_add(CANCEL_CHECK_BYTE_INTERVAL).min(bytes.len());
        if !bytes[offset..end].is_ascii() {
            return Ok(false);
        }
        offset = end;
    }
    Ok(true)
}

fn is_utf16_ascii_cancellable(
    line: &[u8],
    is_be: bool,
    cancelled: &impl Fn() -> bool,
) -> Result<bool, ()> {
    let hi = usize::from(!is_be);
    let lo = usize::from(is_be);
    let stride = CANCEL_CHECK_BYTE_INTERVAL & !1usize;
    let mut offset = 0usize;
    while offset < line.len() {
        if offset != 0 && cancelled() {
            return Err(());
        }
        let end = offset.saturating_add(stride).min(line.len());
        if !line[offset..end]
            .chunks_exact(2)
            .all(|c| c[hi] == 0 && c[lo].is_ascii())
        {
            return Ok(false);
        }
        offset = end;
    }
    Ok(true)
}

/// Checks whether a UTF-8 byte slice may contain Latin diacritics (Latin-1/Ext-A/Ext-B,
/// Turkish İ/ı, Polish, German, French, Vietnamese precomposed/NFD marks). Pure ASCII and
/// CJK-only lines return false immediately so the byte-level SIMD prefilter stays full speed.
#[inline]
fn utf8_line_may_have_latin_diacritics(
    line_bytes: &[u8],
    cancelled: &impl Fn() -> bool,
) -> Result<bool, ()> {
    let len = line_bytes.len();
    let mut i = 0usize;
    while i < len {
        if i != 0 && (i & (CANCEL_CHECK_BYTE_INTERVAL - 1)) == 0 && cancelled() {
            return Err(());
        }
        let b = line_bytes[i];
        if b >= 0x80 {
            if (0xC3..=0xC9).contains(&b) || b == 0xCC || b == 0xCD {
                return Ok(true);
            }
            // The Kelvin sign folds to ASCII k.
            if b == 0xE2 && line_bytes[i..].starts_with(&[0xE2, 0x84, 0xAA]) {
                return Ok(true);
            }
            if b == 0xE1 && i + 1 < len {
                let b1 = line_bytes[i + 1];
                if (0xB8..=0xBB).contains(&b1) {
                    return Ok(true);
                }
            }
        }
        i += 1;
    }
    Ok(false)
}

#[inline]
unsafe fn line_find_term_byte_offset(
    line_bytes: &[u8],
    term_byte_info: &CoopByteTermVariants,
    case_sensitive: bool,
    cancelled: &impl Fn() -> bool,
) -> Result<Option<usize>, ()> {
    if term_byte_info.is_ascii != 0 {
        if term_byte_info.ascii_len == 0 {
            return Ok(None);
        }
        let Some(ascii_pat) = safe_u8_slice(term_byte_info.ascii_ptr, term_byte_info.ascii_len) else {
            return Ok(None);
        };
        return find_ascii_bytes_cancelable(line_bytes, ascii_pat, case_sensitive, cancelled);
    }

    if term_byte_info.variants_count == 0 {
        return Ok(None);
    }
    let Some(variants) = safe_copy_slice(term_byte_info.variants_ptr, term_byte_info.variants_count) else {
        return Ok(None);
    };
    let mut best: Option<usize> = None;
    for v in variants.iter() {
        if v.len == 0 {
            continue;
        }
        let Some(pat) = safe_u8_slice(v.ptr, v.len) else {
            continue;
        };
        if let Some(off) = find_exact_bytes_cancelable(line_bytes, pat, cancelled)? {
            best = Some(best.map_or(off, |cur| cur.min(off)));
            if case_sensitive {
                break;
            }
        }
    }
    Ok(best)
}

// In valid GBK, a run of possible lead bytes starts at a character boundary.
// An odd run immediately before pos means pos is the second byte of a pair.
fn gbk_boundary_before(
    bytes: &[u8], pos: usize, cancelled: &impl Fn() -> bool,
) -> Result<usize, ()> {
    let mut start = pos;
    while start > 0 && (0x81..=0xfe).contains(&bytes[start - 1]) {
        start -= 1;
        if (pos - start) % CANCEL_CHECK_BYTE_INTERVAL == 0 && cancelled() {
            return Err(());
        }
    }
    Ok(pos - ((pos - start) & 1))
}

fn find_gbk_ascii_hit(
    line: &[u8], pat: &[u8], case_sensitive: bool, cancelled: &impl Fn() -> bool,
) -> Result<Option<usize>, ()> {
    if pat.is_empty() || pat.len() > line.len() {
        return Ok(None);
    }
    let mut from = 0;
    let starts = line.len() - pat.len() + 1;
    while from < starts {
        if from != 0 && cancelled() {
            return Err(());
        }
        // Bound candidate starts, retaining enough overlap for a cross-block match.
        let end = from.saturating_add(CANCEL_CHECK_BYTE_INTERVAL).min(starts);
        let block = &line[..end + pat.len() - 1];
        while let Some(rel) = find_ascii_bytes_simd(&block[from..], pat, case_sensitive) {
            let hit = from + rel;
            if gbk_boundary_before(line, hit, cancelled)? == hit {
                return Ok(Some(hit));
            }
            from = hit + 1;
        }
        from = end;
    }
    Ok(None)
}

fn align_chunk_end(
    bytes: &[u8],
    start: usize,
    proposed_end: usize,
    encoding: u32,
    cancelled: &impl Fn() -> bool,
) -> Result<usize, ()> {
    if proposed_end >= bytes.len() {
        return Ok(bytes.len());
    }
    if encoding == (CoopDetectedEncoding::Utf8 as u32)
        || encoding == (CoopDetectedEncoding::MixedText as u32)
    {
        let mut end = proposed_end;
        let mut back = 0usize;
        while end > start && back < 4 && (bytes[end] & 0xC0) == 0x80 {
            end -= 1;
            back += 1;
        }
        return Ok(if end > start { end } else { proposed_end });
    }
    if encoding == (CoopDetectedEncoding::Gbk as u32) {
        let aligned = gbk_boundary_before(bytes, proposed_end, cancelled)?;
        return Ok(if aligned > start { aligned } else { proposed_end });
    }
    Ok(proposed_end)
}

fn decode_bytes_to_u16_with_fallback(
    bytes: &[u8],
    encoding: u32,
    out_buf: &mut Vec<u16>,
    fallback_decode_fn: CoopFallbackDecodeLineFn,
    fallback_ctx: *const std::ffi::c_void,
    cancelled: &impl Fn() -> bool,
) -> Result<bool, ()> {
    out_buf.clear();
    if bytes.is_empty() {
        return Ok(true);
    }

    // 1. Pure ASCII fast-path (zero syscall, zero intermediate allocation)
    if bytes.is_ascii() {
        if out_buf.try_reserve(bytes.len()).is_err() {
            return Ok(false);
        }
        out_buf.extend(bytes.iter().map(|&b| b as u16));
        return Ok(true);
    }

    // 2. Native Rust UTF-8 fast-path for Utf8 and MixedText
    if encoding == (CoopDetectedEncoding::Utf8 as u32)
        || encoding == (CoopDetectedEncoding::MixedText as u32)
    {
        if let Ok(s) = core::str::from_utf8(bytes) {
            if out_buf.try_reserve(bytes.len()).is_err() {
                return Ok(false);
            }
            out_buf.extend(s.encode_utf16());
            return Ok(true);
        }
    }

    // 3. Fallback to Win32 MultiByteToWideChar (CP936 / ACP) with strict <= i32::MAX chunking
    let Some(cb) = fallback_decode_fn else {
        return Ok(true);
    };
    let max_chunk = MAX_FALLBACK_DECODE_CHUNK_BYTES.min((i32::MAX as usize) - 4);
    let mut offset = 0usize;
    while offset < bytes.len() {
        if offset != 0 && cancelled() {
            return Err(());
        }
        let raw_end = offset.saturating_add(max_chunk).min(bytes.len());
        let end = align_chunk_end(bytes, offset, raw_end, encoding, cancelled)?;
        let chunk = &bytes[offset..end];
        let Some(cap) = chunk.len().checked_add(4) else {
            return Ok(false);
        };
        if cap > (i32::MAX as usize) {
            return Ok(false);
        }
        let base_len = out_buf.len();
        let Some(new_len) = base_len.checked_add(cap) else {
            out_buf.clear();
            return Ok(false);
        };
        if out_buf.try_reserve(cap).is_err() {
            out_buf.clear();
            return Ok(false);
        }
        out_buf.resize(new_len, 0);
        let written = cb(
            fallback_ctx,
            chunk.as_ptr(),
            chunk.len(),
            encoding,
            unsafe { out_buf.as_mut_ptr().add(base_len) },
            cap,
        );
        let clamped = written.min(cap);
        out_buf.truncate(base_len + clamped);
        offset = end;
    }
    Ok(true)
}

/// Scans a byte buffer (UTF-8 / GBK / MixedText / UTF-16LE / UTF-16BE)
/// with SIMD newline leapfrogging and zero line-by-line heap allocations for non-matching lines.
#[no_mangle]
pub unsafe extern "C" fn coop_rs_scan_mapped_text(
    body_ptr: *const u8,
    body_len: usize,
    encoding: u32,
    u16_terms_ptr: *const CoopUtf16Slice,
    byte_terms_ptr: *const CoopByteTermVariants,
    terms_count: usize,
    case_sensitive: u8,
    max_snippets: usize,
    cancel_fn: CoopCancelCheckFn,
    cancel_ctx: *const std::ffi::c_void,
    fallback_decode_fn: CoopFallbackDecodeLineFn,
    fallback_ctx: *const std::ffi::c_void,
    emit_fn: CoopEmitSnippetFn,
    emit_ctx: *mut std::ffi::c_void,
) -> u8 {
    std::panic::catch_unwind(|| {
        if body_len == 0 || terms_count == 0 || cancel_fn.is_some_and(|f| f(cancel_ctx) != 0) {
            return 0;
        }

        let (Some(body), Some(raw_u16_terms)) = (
            safe_u8_slice(body_ptr, body_len),
            safe_copy_slice(u16_terms_ptr, terms_count),
        ) else {
            return 0;
        };

        let mut owned_terms: Vec<Cow<'_, [u16]>> = Vec::new();
        if owned_terms.try_reserve_exact(terms_count).is_err() {
            return 0;
        }
        for ts in raw_u16_terms.iter() {
            if ts.len > 0 {
                let Some(term) = safe_copy_slice(ts.ptr, ts.len) else { return 0; };
                owned_terms.push(term);
            }
        }
        if owned_terms.is_empty() {
            return 0;
        }
        let mut term_slices: Vec<&[u16]> = Vec::new();
        if term_slices.try_reserve_exact(owned_terms.len()).is_err() {
            return 0;
        }
        for c in &owned_terms {
            term_slices.push(c.as_ref());
        }
        let max_term_u16 = term_slices.iter().map(|t| t.len()).max().unwrap_or(0);
        let cancelled = || cancel_fn.is_some_and(|f| f(cancel_ctx) != 0);

        let cs = case_sensitive != 0;
        let mut matcher = RustMultiTermMatcher::new(&term_slices, cs, max_snippets);
        if !matcher.has_valid_terms() {
            return 0;
        }

        let mut line_u16_buf: Vec<u16> = Vec::with_capacity(INITIAL_FOLD_BUFFER_CAPACITY);

        // Branch A: UTF-16LE / UTF-16BE
        if encoding == (CoopDetectedEncoding::Utf16Le as u32)
            || encoding == (CoopDetectedEncoding::Utf16Be as u32)
        {
            let is_be = encoding == (CoopDetectedEncoding::Utf16Be as u32);
            // ASCII bytes on either side of the NUL can use the same SIMD
            // search. For caseless Unicode we defer to the full folding rules.
            let mut patterns: Vec<Vec<u8>> = Vec::new();
            if !byte_terms_ptr.is_null() {
                if patterns.try_reserve_exact(term_slices.len()).is_err() {
                    return 0;
                }
                for &term in &term_slices {
                    let Some(byte_len) = term.len().checked_mul(2) else {
                        return 0;
                    };
                    let mut pat = Vec::new();
                    if pat.try_reserve_exact(byte_len).is_err() {
                        return 0;
                    }
                    for &c in term {
                        let bytes = if is_be { c.to_be_bytes() } else { c.to_le_bytes() };
                        pat.extend_from_slice(&bytes);
                    }
                    patterns.push(pat);
                }
            }
            let ascii_terms = patterns.iter().all(|p| p.is_ascii());
            let w_count = body_len / 2;
            if w_count == 0 {
                return 0;
            }
            let mut line_number: u32 = 1;
            let mut line_start: usize = 0;

            for i in 0..w_count {
                if (i & CANCEL_CHECK_UTF16_UNIT_MASK) == 0 {
                    if let Some(chk) = cancel_fn {
                        if chk(cancel_ctx) != 0 {
                            return 0;
                        }
                    }
                }
                let ch = read_utf16_unit(body, i, is_be);
                if ch == (b'\n' as u16) || i == w_count - 1 {
                    if (line_number & CANCEL_CHECK_LINE_MASK) == 0 {
                        if let Some(chk) = cancel_fn {
                            if chk(cancel_ctx) != 0 {
                                return 0;
                            }
                        }
                    }
                    let line_end = if ch == (b'\n' as u16) { i } else { i + 1 };
                    let line = &body[line_start * 2..line_end * 2];
                    let mut candidate = patterns.is_empty() || (!cs && !ascii_terms);
                    if !candidate && !cs {
                        let Ok(line_is_ascii) = is_utf16_ascii_cancellable(line, is_be, &cancelled) else {
                            return 0;
                        };
                        if !line_is_ascii {
                            candidate = true;
                        }
                    }
                    if !candidate {
                        for pat in &patterns {
                            let Ok(hit) = find_ascii_bytes_cancelable(line, pat, cs, &cancelled) else {
                                return 0;
                            };
                            if hit.is_some() {
                                candidate = true;
                                break;
                            }
                        }
                    }
                    if line_end > line_start && candidate {
                        const MAX_U16_CHUNK: usize = 32768;
                        let line_units = line_end - line_start;
                        if line_units <= MAX_U16_CHUNK {
                            line_u16_buf.clear();
                            if line_u16_buf.try_reserve(line_units).is_err() {
                                return 0;
                            }
                            for k in line_start..line_end {
                                line_u16_buf.push(read_utf16_unit(body, k, is_be));
                            }
                            matcher.process_line(line_number, &line_u16_buf);
                        } else {
                            let overlap = max_term_u16.max(HUGE_LINE_WINDOW_RADIUS).min(MAX_U16_CHUNK / 2);
                            let mut pos = line_start;
                            while pos < line_end {
                                if pos != line_start && cancelled() {
                                    return 0;
                                }
                                let mut seg_start = pos;
                                if seg_start > line_start {
                                    let u = read_utf16_unit(body, seg_start, is_be);
                                    if (0xDC00..=0xDFFF).contains(&u) && seg_start + 1 < line_end {
                                        seg_start += 1;
                                    }
                                }
                                let mut seg_end = pos.saturating_add(MAX_U16_CHUNK).min(line_end);
                                if seg_end < line_end && seg_end > seg_start {
                                    let last = read_utf16_unit(body, seg_end - 1, is_be);
                                    if (0xD800..=0xDBFF).contains(&last) {
                                        seg_end -= 1;
                                    }
                                }
                                if seg_end > seg_start {
                                    line_u16_buf.clear();
                                    if line_u16_buf.try_reserve(seg_end - seg_start).is_err() {
                                        return 0;
                                    }
                                    for k in seg_start..seg_end {
                                        line_u16_buf.push(read_utf16_unit(body, k, is_be));
                                    }
                                    matcher.process_line(line_number, &line_u16_buf);
                                    if matcher.can_stop_early() {
                                        break;
                                    }
                                }
                                if seg_end >= line_end {
                                    break;
                                }
                                let next_pos = seg_end.saturating_sub(overlap);
                                pos = if next_pos > pos { next_pos } else { seg_end };
                            }
                        }
                        if matcher.can_stop_early() {
                            break;
                        }
                    }
                    line_start = i.saturating_add(1);
                    line_number = line_number.saturating_add(1);
                }
            }
            return u8::from(matcher.finalize(emit_fn, emit_ctx));
        }

        // Branch B: UTF-8 / GBK / MixedText with SIMD newline scan + byte-level candidate line filter!
        let byte_terms_cow = if !byte_terms_ptr.is_null() {
            safe_copy_slice(byte_terms_ptr, terms_count)
        } else {
            None
        };
        let byte_terms = byte_terms_cow.as_deref();
        // A byte sequence for a different encoding can be a false first hit.
        // Only window around unambiguous ASCII hints, otherwise verify the full line.
        let ascii_hints = byte_terms.is_some_and(|terms| terms.iter().all(|t| t.is_ascii != 0));
        let mixed_case = !cs && term_slices.iter().any(|t| {
            t.iter().any(|&c| c > 127) && t.iter().any(|&c|
                (c < 128 && (c as u8).is_ascii_alphabetic()) ||
                (c > 127 && !(0x4e00..=0x9fff).contains(&c)))
        });

        // When a case-insensitive query itself contains Latin diacritics (e.g. "straße", "café", "İstanbul"),
        // derive folded ASCII byte patterns once per file so pure-ASCII lines ("Hauptstrasse", "Cafe", "istanbul")
        // still hit the SIMD byte prefilter without full-file UTF-16 decoding.
        let mut folded_ascii_prefilters: Vec<Vec<u8>> = Vec::new();
        if !cs && byte_terms.is_some() {
            for &term in &term_slices {
                let mut has_non_ascii = false;
                let mut all_folded_ascii = true;
                let mut single_buf: Vec<u8> = Vec::new();
                let mut expanded_buf: Vec<u8> = Vec::new();
                let Some(expanded_cap) = term.len().checked_mul(2) else {
                    return 0;
                };
                if single_buf.try_reserve(term.len()).is_err()
                    || expanded_buf.try_reserve(expanded_cap).is_err()
                {
                    return 0;
                }
                for &ch in term {
                    if ch >= 0x80 {
                        has_non_ascii = true;
                    }
                    if (0x0300..=0x036F).contains(&ch) {
                        continue;
                    }
                    if ch == 0x00DF || ch == 0x1E9E {
                        single_buf.push(b's');
                        expanded_buf.push(b's');
                        expanded_buf.push(b's');
                        continue;
                    }
                    let fc = fold_u16_case(ch);
                    if fc < 0x80 {
                        single_buf.push(fc as u8);
                        expanded_buf.push(fc as u8);
                    } else {
                        all_folded_ascii = false;
                        break;
                    }
                }
                if has_non_ascii && all_folded_ascii {
                    let diff = !expanded_buf.is_empty() && expanded_buf != single_buf;
                    if !single_buf.is_empty() {
                        if folded_ascii_prefilters.try_reserve(1).is_err() {
                            return 0;
                        }
                        folded_ascii_prefilters.push(single_buf);
                    }
                    if diff {
                        if folded_ascii_prefilters.try_reserve(1).is_err() {
                            return 0;
                        }
                        folded_ascii_prefilters.push(expanded_buf);
                    }
                }
            }
        }

        let mut line_number: u32 = 1;
        let mut line_start: usize = 0;
        let mut last_cancel_check_offset: usize = 0;

        while line_start < body_len {
            if line_start.saturating_sub(last_cancel_check_offset) >= CANCEL_CHECK_BYTE_INTERVAL {
                last_cancel_check_offset = line_start;
                if let Some(chk) = cancel_fn {
                    if chk(cancel_ctx) != 0 {
                        return 0;
                    }
                }
            }
            if (line_number & CANCEL_CHECK_LINE_MASK) == 0 {
                if let Some(chk) = cancel_fn {
                    if chk(cancel_ctx) != 0 {
                        return 0;
                    }
                }
            }

            let Some(tail_slice) = body.get(line_start..) else {
                break;
            };
            let mut scanned = 0usize;
            let nl_rel = loop {
                let end = scanned.saturating_add(CANCEL_CHECK_BYTE_INTERVAL).min(tail_slice.len());
                if let Some(offset) = find_byte_simd(&tail_slice[scanned..end], b'\n') {
                    break Some(scanned + offset);
                }
                if end == tail_slice.len() {
                    break None;
                }
                if cancel_fn.is_some_and(|f| f(cancel_ctx) != 0) {
                    return 0;
                }
                scanned = end;
            };
            let (line_end, next_start) = match nl_rel {
                Some(rel) => {
                    let end = line_start.saturating_add(rel).min(body_len);
                    (end, end.saturating_add(1).min(body_len))
                }
                None => (body_len, body_len),
            };

            let line_len = line_end.saturating_sub(line_start);
            if line_len > 0 {
                if let Some(line_bytes) = body.get(line_start..line_end) {
                    // Without byte hints or when folding can change the match, keep the Unicode path.
                    let mut cached_line_is_ascii: Option<bool> = None;
                    let use_huge_ascii_fast = if line_len > HUGE_LINE_BYTE_THRESHOLD && ascii_hints {
                        if cs {
                            true
                        } else if folded_ascii_prefilters.is_empty() {
                            let Ok(is_ascii) = is_ascii_cancellable(line_bytes, &cancelled) else {
                                return 0;
                            };
                            cached_line_is_ascii = Some(is_ascii);
                            is_ascii
                        } else {
                            false
                        }
                    } else {
                        false
                    };
                    if use_huge_ascii_fast {
                        if let Some(b_terms) = byte_terms {
                            for (t_idx, bt) in b_terms.iter().enumerate() {
                                let gbk_ascii = encoding == CoopDetectedEncoding::Gbk as u32
                                    && bt.is_ascii != 0;
                                let hit = if gbk_ascii {
                                    let Some(pat) = safe_u8_slice(bt.ascii_ptr, bt.ascii_len) else {
                                        continue;
                                    };
                                    let Ok(hit) = find_gbk_ascii_hit(line_bytes, pat, cs, &cancelled) else {
                                        return 0;
                                    };
                                    hit
                                } else {
                                    let Ok(hit) = line_find_term_byte_offset(line_bytes, bt, cs, &cancelled) else {
                                        return 0;
                                    };
                                    hit
                                };
                                if let Some(hit_off) = hit {
                                    let term_u16_len =
                                        raw_u16_terms.get(t_idx).map_or(0, |s| s.len);
                                    let mut win_start =
                                        hit_off.saturating_sub(HUGE_LINE_WINDOW_RADIUS);
                                    let mut win_end = hit_off
                                        .saturating_add(term_u16_len.saturating_mul(4))
                                        .saturating_add(HUGE_LINE_WINDOW_RADIUS)
                                        .min(line_len);

                                    if encoding == (CoopDetectedEncoding::Utf8 as u32)
                                        || encoding == (CoopDetectedEncoding::MixedText as u32)
                                    {
                                        let mut step = 0;
                                        while step < 3
                                            && win_start < hit_off
                                            && line_bytes
                                                .get(win_start)
                                                .map_or(false, |&b| (b & 0xC0) == 0x80)
                                        {
                                            win_start += 1;
                                            step += 1;
                                        }
                                        while win_end < line_len
                                            && line_bytes
                                                .get(win_end)
                                                .map_or(false, |&b| (b & 0xC0) == 0x80)
                                        {
                                            win_end += 1;
                                        }
                                    } else if gbk_ascii {
                                        let Ok(start) = gbk_boundary_before(line_bytes, win_start, &cancelled) else {
                                            return 0;
                                        };
                                        win_start = start;
                                        let Ok(end) = gbk_boundary_before(line_bytes, win_end, &cancelled) else {
                                            return 0;
                                        };
                                        win_end = end;
                                    } else if encoding == (CoopDetectedEncoding::Gbk as u32)
                                        && win_start > 0
                                    {
                                        let mut back = 0;
                                        while back < 16 && win_start > 0 {
                                            if line_bytes.get(win_start).map_or(true, |&b| b < 0x80) {
                                                break;
                                            }
                                            win_start -= 1;
                                            back += 1;
                                        }
                                    }

                                    if let Some(window_slice) = line_bytes.get(win_start..win_end) {
                                        let Ok(ok) = decode_bytes_to_u16_with_fallback(
                                            window_slice,
                                            encoding,
                                            &mut line_u16_buf,
                                            fallback_decode_fn,
                                            fallback_ctx,
                                            &cancelled,
                                        ) else {
                                            return 0;
                                        };
                                        if ok && !line_u16_buf.is_empty() {
                                            matcher.process_line(line_number, &line_u16_buf);
                                            if matcher.can_stop_early() {
                                                break;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    } else {
                        let mut candidate_hit = true;
                        if let Some(b_terms) = byte_terms {
                            candidate_hit = false;
                            for bt in b_terms {
                                let Ok(hit) = line_find_term_byte_offset(line_bytes, bt, cs, &cancelled) else {
                                    return 0;
                                };
                                if hit.is_some() {
                                    candidate_hit = true;
                                    break;
                                }
                            }
                            if !candidate_hit
                                && !cs
                                && (mixed_case || encoding == CoopDetectedEncoding::Gbk as u32)
                            {
                                let line_is_ascii = match cached_line_is_ascii {
                                    Some(val) => val,
                                    None => {
                                        let Ok(val) = is_ascii_cancellable(line_bytes, &cancelled) else {
                                            return 0;
                                        };
                                        cached_line_is_ascii = Some(val);
                                        val
                                    }
                                };
                                if !line_is_ascii {
                                    candidate_hit = true;
                                }
                            }
                            if !candidate_hit && !folded_ascii_prefilters.is_empty() {
                                for pat in &folded_ascii_prefilters {
                                    let Ok(hit) = find_ascii_bytes_cancelable(line_bytes, pat, false, &cancelled) else {
                                        return 0;
                                    };
                                    if hit.is_some() {
                                        candidate_hit = true;
                                        break;
                                    }
                                }
                            }
                            if !candidate_hit
                                && !cs
                                && cached_line_is_ascii != Some(true)
                                && (encoding == (CoopDetectedEncoding::Utf8 as u32)
                                    || encoding == (CoopDetectedEncoding::MixedText as u32))
                            {
                                let Ok(has_diacritics) = utf8_line_may_have_latin_diacritics(line_bytes, &cancelled) else {
                                    return 0;
                                };
                                if has_diacritics {
                                    candidate_hit = true;
                                }
                            }
                        }

                        if candidate_hit {
                            if line_len <= HUGE_LINE_BYTE_THRESHOLD {
                                let Ok(ok) = decode_bytes_to_u16_with_fallback(
                                    line_bytes,
                                    encoding,
                                    &mut line_u16_buf,
                                    fallback_decode_fn,
                                    fallback_ctx,
                                    &cancelled,
                                ) else {
                                    return 0;
                                };
                                if ok && !line_u16_buf.is_empty() {
                                    matcher.process_line(line_number, &line_u16_buf);
                                }
                            } else {
                                let overlap = max_term_u16
                                    .saturating_mul(4)
                                    .max(HUGE_LINE_WINDOW_RADIUS)
                                    .min(MAX_FALLBACK_DECODE_CHUNK_BYTES / 2);
                                let mut pos = 0usize;
                                while pos < line_len {
                                    if pos != 0 && cancelled() {
                                        return 0;
                                    }
                                    let mut seg_start = pos;
                                    if seg_start > 0 {
                                        if encoding == (CoopDetectedEncoding::Utf8 as u32)
                                            || encoding == (CoopDetectedEncoding::MixedText as u32)
                                        {
                                            let mut step = 0usize;
                                            while step < 3
                                                && seg_start < line_len
                                                && (line_bytes[seg_start] & 0xC0) == 0x80
                                            {
                                                seg_start += 1;
                                                step += 1;
                                            }
                                        } else if encoding == (CoopDetectedEncoding::Gbk as u32) {
                                            let Ok(aligned) = gbk_boundary_before(line_bytes, seg_start, &cancelled) else {
                                                return 0;
                                            };
                                            seg_start = aligned;
                                        }
                                    }
                                    let raw_end = pos
                                        .saturating_add(MAX_FALLBACK_DECODE_CHUNK_BYTES)
                                        .min(line_len);
                                    let Ok(seg_end) = align_chunk_end(
                                        line_bytes, seg_start, raw_end, encoding, &cancelled,
                                    ) else {
                                        return 0;
                                    };
                                    if let Some(seg) = line_bytes.get(seg_start..seg_end) {
                                        let Ok(ok) = decode_bytes_to_u16_with_fallback(
                                            seg,
                                            encoding,
                                            &mut line_u16_buf,
                                            fallback_decode_fn,
                                            fallback_ctx,
                                            &cancelled,
                                        ) else {
                                            return 0;
                                        };
                                        if ok && !line_u16_buf.is_empty() {
                                            matcher.process_line(line_number, &line_u16_buf);
                                            if matcher.can_stop_early() {
                                                break;
                                            }
                                        }
                                    }
                                    if raw_end >= line_len {
                                        break;
                                    }
                                    let next_pos = seg_end.saturating_sub(overlap);
                                    pos = if next_pos > pos { next_pos } else { raw_end };
                                }
                            }
                        }
                    }

                    if matcher.can_stop_early() {
                        break;
                    }
                }
            }

            line_start = next_start;
            line_number = line_number.saturating_add(1);
        }

        u8::from(matcher.finalize(emit_fn, emit_ctx))
    }).unwrap_or(0)
}

/// Compiles a UTF-16 regular expression into a linear-time O(N) Thompson NFA automaton.
/// Status written to `out_status`:
/// - 1: Compiled into `out_handle` (must be freed via `coop_rs_regex_free`)
/// - 2: Valid or complex syntax requiring non-regular feature (e.g. backreference/lookaround)
/// - 0: Invalid regular expression syntax or null input
#[no_mangle]
pub unsafe extern "C" fn coop_rs_regex_compile(
    pat_ptr: *const u16,
    pat_len: usize,
    case_sensitive: u8,
    out_status: *mut u32,
) -> *mut CoopRegexHandle {
    std::panic::catch_unwind(|| {
        let write_status = |code: u32| {
            if !out_status.is_null() {
                if (out_status as usize) % align_of::<u32>() == 0 {
                    *out_status = code;
                } else {
                    ptr::write_unaligned(out_status, code);
                }
            }
        };

        if pat_ptr.is_null() && pat_len > 0 {
            write_status(RegexCompileStatus::InvalidSyntax as u32);
            return ptr::null_mut();
        }

        let pat_cow = if pat_len == 0 {
            Cow::Borrowed(&[][..])
        } else {
            let Some(s) = safe_copy_slice(pat_ptr, pat_len) else {
                write_status(RegexCompileStatus::InvalidSyntax as u32);
                return ptr::null_mut();
            };
            s
        };

        match LinearUtf16Regex::compile(&pat_cow, case_sensitive != 0) {
            Ok(compiled) => {
                write_status(RegexCompileStatus::Compiled as u32);
                Box::into_raw(Box::new(CoopRegexHandle { inner: compiled }))
            }
            Err(status) => {
                write_status(status as u32);
                ptr::null_mut()
            }
        }
    }).unwrap_or(ptr::null_mut())
}

#[no_mangle]
pub unsafe extern "C" fn coop_rs_regex_free(handle: *mut CoopRegexHandle) {
    std::panic::catch_unwind(|| {
        if !handle.is_null() {
            drop(Box::from_raw(handle));
        }
    }).unwrap_or(())
}

#[no_mangle]
pub unsafe extern "C" fn coop_rs_regex_is_match(
    handle: *const CoopRegexHandle,
    text_ptr: *const u16,
    text_len: usize,
) -> u8 {
    std::panic::catch_unwind(|| {
        if handle.is_null() {
            return 0;
        }
        if text_len == 0 {
            return u8::from((&(*handle).inner).is_match(&[]));
        }
        let Some(text_cow) = safe_copy_slice(text_ptr, text_len) else {
            return 0;
        };
        u8::from((&(*handle).inner).is_match(&text_cow))
    }).unwrap_or(0)
}
