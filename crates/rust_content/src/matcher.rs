// Purpose: matcher
// Entry: RustMultiTermMatcher
// Layer: L1 content kernel
// Thread: worker, no shared mutable document state
// Ownership: buffers borrowed synchronously, caller retains storage
// Copyright (c) 2026 yuan278501381 & contributors. GPL-3.0. Adapted for Co-op Tools.
// Zero-line-allocation multi-term AND document matcher and linear-time O(N) Thompson NFA regex engine.

use crate::constants::INITIAL_FOLD_BUFFER_CAPACITY;
use crate::ffi::CoopEmitSnippetFn;
use crate::snippet::{build_aligned_snippet, BuiltSnippet};

#[inline(always)]
fn is_combining_diacritic_u16(ch: u16) -> bool {
    (0x0300..=0x036F).contains(&ch)
}

#[inline(always)]
fn fold_latin_diacritic_u16(ch: u16) -> Option<u16> {
    match ch {
        // Latin-1 Supplement (0x00C0..=0x00FF): German, French, Spanish, Portuguese, Italian, Nordic
        0x00C0..=0x00C5 | 0x00E0..=0x00E5 => Some(b'a' as u16),
        0x00C7 | 0x00E7 => Some(b'c' as u16),
        0x00C8..=0x00CB | 0x00E8..=0x00EB => Some(b'e' as u16),
        0x00CC..=0x00CF | 0x00EC..=0x00EF => Some(b'i' as u16),
        0x00D0 | 0x00F0 => Some(b'd' as u16),
        0x00D1 | 0x00F1 => Some(b'n' as u16),
        0x00D2..=0x00D6 | 0x00D8 | 0x00F2..=0x00F6 | 0x00F8 => Some(b'o' as u16),
        0x00D9..=0x00DC | 0x00F9..=0x00FC => Some(b'u' as u16),
        0x00DD | 0x00FD | 0x00FF => Some(b'y' as u16),
        0x00DF => Some(b's' as u16), // German ß (1-to-1 fold; ss<->ß handled in multi-term matcher)

        // Latin Extended-A (0x0100..=0x017F): Polish, Turkish (incl. İ U+0130 & ı U+0131), Vietnamese đ/ă, Czech, etc.
        0x0100..=0x0105 => Some(b'a' as u16),
        0x0106..=0x010D => Some(b'c' as u16),
        0x010E..=0x0111 => Some(b'd' as u16),
        0x0112..=0x011B => Some(b'e' as u16),
        0x011C..=0x0123 => Some(b'g' as u16),
        0x0124..=0x0127 => Some(b'h' as u16),
        0x0128..=0x0131 => Some(b'i' as u16), // Fixes U+0130 'İ' (2-char to_lowercase) and U+0131 'ı'
        0x0134..=0x0135 => Some(b'j' as u16),
        0x0136..=0x0137 => Some(b'k' as u16),
        0x0139..=0x0142 => Some(b'l' as u16),
        0x0143..=0x0148 => Some(b'n' as u16),
        0x014C..=0x0151 => Some(b'o' as u16),
        0x0154..=0x0159 => Some(b'r' as u16),
        0x015A..=0x0161 => Some(b's' as u16),
        0x0162..=0x0167 => Some(b't' as u16),
        0x0168..=0x0173 => Some(b'u' as u16),
        0x0174..=0x0175 => Some(b'w' as u16),
        0x0176..=0x0178 => Some(b'y' as u16),
        0x0179..=0x017E => Some(b'z' as u16),

        // Latin Extended-B (Vietnamese Ơ/ơ Ư/ư, Romanian Ș/ș Ț/ț, Pinyin caron vowels)
        0x01A0..=0x01A1 => Some(b'o' as u16),
        0x01AF..=0x01B0 => Some(b'u' as u16),
        0x01CD..=0x01CE => Some(b'a' as u16),
        0x01CF..=0x01D0 => Some(b'i' as u16),
        0x01D1..=0x01D2 => Some(b'o' as u16),
        0x01D3..=0x01DC => Some(b'u' as u16),
        0x0218..=0x0219 => Some(b's' as u16),
        0x021A..=0x021B => Some(b't' as u16),

        // Latin Extended Additional (German capital ẞ & full Vietnamese precomposed toned vowels)
        0x1E9E => Some(b's' as u16),
        0x1EA0..=0x1EB7 => Some(b'a' as u16),
        0x1EB8..=0x1EC7 => Some(b'e' as u16),
        0x1EC8..=0x1ECB => Some(b'i' as u16),
        0x1ECC..=0x1EE3 => Some(b'o' as u16),
        0x1EE4..=0x1EF1 => Some(b'u' as u16),
        0x1EF2..=0x1EF9 => Some(b'y' as u16),

        _ => None,
    }
}

#[inline(always)]
pub fn fold_u16_case(ch: u16) -> u16 {
    if ch < 128 {
        if (b'A' as u16..=b'Z' as u16).contains(&ch) {
            return ch + 32;
        }
        return ch;
    }
    // Fast path for CJK Unified Ideographs and symbols (0x3000..=0x9FFF): caseless
    if (0x3000..=0x9FFF).contains(&ch) {
        return ch;
    }
    // High-frequency Latin diacritics & Turkish İ/ı folding (O(1) table, zero alloc)
    if (0x00C0..=0x024F).contains(&ch) || (0x1E00..=0x1EFF).contains(&ch) {
        if let Some(folded) = fold_latin_diacritic_u16(ch) {
            return folded;
        }
    }
    // Fullwidth Latin capital letters (FF21..=FF3A -> FF41..=FF5A)
    if (0xFF21..=0xFF3A).contains(&ch) {
        return ch + 0x20;
    }
    if let Some(c) = char::from_u32(ch as u32) {
        let mut lower = c.to_lowercase();
        if let Some(first) = lower.next() {
            if lower.next().is_none() && (first as u32) <= 0xFFFF {
                return first as u16;
            }
        }
    }
    ch
}

#[inline]
fn expand_u16_folded_with_map(src: &[u16], out_folded: &mut Vec<u16>, out_map: &mut Vec<usize>) -> bool {
    out_folded.clear();
    out_map.clear();
    if out_folded.try_reserve(src.len()).is_err() || out_map.try_reserve(src.len()).is_err() {
        return false;
    }
    for (idx, &ch) in src.iter().enumerate() {
        if is_combining_diacritic_u16(ch) {
            continue;
        }
        if ch == 0x00DF || ch == 0x1E9E {
            if out_folded.try_reserve(2).is_err() || out_map.try_reserve(2).is_err() {
                out_folded.clear();
                out_map.clear();
                return false;
            }
            out_folded.push(b's' as u16);
            out_map.push(idx);
            out_folded.push(b's' as u16);
            out_map.push(idx);
        } else {
            out_folded.push(fold_u16_case(ch));
            out_map.push(idx);
        }
    }
    true
}

#[inline]
fn slice_contains_double_s(folded: &[u16]) -> bool {
    let s = b's' as u16;
    folded.windows(2).any(|w| w[0] == s && w[1] == s)
}

#[inline]
fn slice_needs_multi_char_expansion(raw: &[u16]) -> bool {
    raw.iter()
        .any(|&ch| ch == 0x00DF || ch == 0x1E9E || is_combining_diacritic_u16(ch))
}

#[inline]
fn find_u16_subslice(haystack: &[u16], needle: &[u16]) -> Option<usize> {
    let nlen = needle.len();
    let hlen = haystack.len();
    if nlen == 0 || hlen < nlen {
        return None;
    }
    let first = needle[0];
    let last = needle[nlen - 1];
    let end = hlen - nlen + 1;

    #[cfg(target_arch = "x86_64")]
    unsafe {
        use core::arch::x86_64::*;
        let ptr = haystack.as_ptr();
        let v_first = _mm_set1_epi16(first as i16);
        let v_last = _mm_set1_epi16(last as i16);
        let mut i = 0usize;
        while i + 8 <= end {
            let c_first = _mm_loadu_si128(ptr.add(i) as *const __m128i);
            let m_first = _mm_cmpeq_epi16(c_first, v_first);
            let mut mask = if nlen == 1 {
                _mm_movemask_epi8(m_first) as u32
            } else {
                let c_last = _mm_loadu_si128(ptr.add(i + nlen - 1) as *const __m128i);
                let m_last = _mm_cmpeq_epi16(c_last, v_last);
                _mm_movemask_epi8(_mm_and_si128(m_first, m_last)) as u32
            };
            while mask != 0 {
                let lane = (mask.trailing_zeros() >> 1) as usize;
                let pos = i + lane;
                if nlen <= 2 || haystack.get(pos + 1..pos + nlen - 1) == needle.get(1..nlen - 1) {
                    return Some(pos);
                }
                mask &= !(0x3u32 << (lane * 2));
            }
            i += 8;
        }
        for idx in i..end {
            if haystack[idx] == first
                && haystack[idx + nlen - 1] == last
                && (nlen <= 2 || haystack.get(idx + 1..idx + nlen - 1) == needle.get(1..nlen - 1))
            {
                return Some(idx);
            }
        }
        return None;
    }

    #[cfg(target_arch = "aarch64")]
    unsafe {
        use core::arch::aarch64::*;
        let ptr = haystack.as_ptr();
        let v_first = vdupq_n_u16(first);
        let v_last = vdupq_n_u16(last);
        let mut i = 0usize;
        while i + 8 <= end {
            let c_first = vld1q_u16(ptr.add(i));
            let m_first = vceqq_u16(c_first, v_first);
            let m_combined = if nlen == 1 {
                m_first
            } else {
                let c_last = vld1q_u16(ptr.add(i + nlen - 1));
                vandq_u16(m_first, vceqq_u16(c_last, v_last))
            };
            if vmaxvq_u16(m_combined) != 0 {
                let narrowed = vshrn_n_u16(m_combined, 8);
                let mut byte_mask = vget_lane_u64(vreinterpret_u64_u8(narrowed), 0);
                while byte_mask != 0 {
                    let lane = (byte_mask.trailing_zeros() >> 3) as usize;
                    let pos = i + lane;
                    if nlen <= 2 || haystack.get(pos + 1..pos + nlen - 1) == needle.get(1..nlen - 1)
                    {
                        return Some(pos);
                    }
                    byte_mask &= !(0xFFu64 << (lane * 8));
                }
            }
            i += 8;
        }
        for idx in i..end {
            if haystack[idx] == first
                && haystack[idx + nlen - 1] == last
                && (nlen <= 2 || haystack.get(idx + 1..idx + nlen - 1) == needle.get(1..nlen - 1))
            {
                return Some(idx);
            }
        }
        return None;
    }

    #[cfg(not(any(target_arch = "x86_64", target_arch = "aarch64")))]
    {
        for i in 0..end {
            if haystack[i] == first
                && haystack[i + nlen - 1] == last
                && (nlen <= 2 || haystack.get(i + 1..i + nlen - 1) == needle.get(1..nlen - 1))
            {
                return Some(i);
            }
        }
        None
    }
}

#[inline(always)]
fn ascii_u16_upper_pair(folded: u16) -> u16 {
    if (b'a' as u16..=b'z' as u16).contains(&folded) {
        folded - 32
    } else {
        folded
    }
}

#[inline(always)]
fn verify_u16_caseless_at(haystack: &[u16], needle_folded: &[u16], pos: usize) -> bool {
    for j in 0..needle_folded.len() {
        let hc = haystack[pos + j];
        let nc = needle_folded[j];
        if hc == nc {
            continue;
        }
        if hc < 128 {
            let folded_hc = if (b'A' as u16..=b'Z' as u16).contains(&hc) {
                hc + 32
            } else {
                hc
            };
            if folded_hc != nc {
                return false;
            }
        } else if fold_u16_case(hc) != nc {
            return false;
        }
    }
    true
}

#[inline]
fn find_u16_ascii_caseless_simd(haystack: &[u16], needle_folded: &[u16]) -> Option<usize> {
    let nlen = needle_folded.len();
    let hlen = haystack.len();
    if nlen == 0 || hlen < nlen {
        return None;
    }
    let first_lo = needle_folded[0];
    let first_hi = ascii_u16_upper_pair(first_lo);
    let last_lo = needle_folded[nlen - 1];
    let last_hi = ascii_u16_upper_pair(last_lo);
    let end = hlen - nlen + 1;

    #[cfg(target_arch = "x86_64")]
    unsafe {
        use core::arch::x86_64::*;
        let ptr = haystack.as_ptr();
        let v_f_lo = _mm_set1_epi16(first_lo as i16);
        let v_f_hi = _mm_set1_epi16(first_hi as i16);
        let v_l_lo = _mm_set1_epi16(last_lo as i16);
        let v_l_hi = _mm_set1_epi16(last_hi as i16);
        // Any u16 >= 0x0080 (Latin-1 diacritics, Latin Extended, Turkish İ, Vietnamese, etc.)
        // has at least one bit set in 0xFF80; route those lanes through fold_u16_case verification.
        let v_non_ascii_mask = _mm_set1_epi16(-128i16); // 0xFF80
        let v_zero = _mm_setzero_si128();
        let mut i = 0usize;

        while i + 8 <= end {
            let c_first = _mm_loadu_si128(ptr.add(i) as *const __m128i);
            let ascii_first = _mm_cmpeq_epi16(_mm_and_si128(c_first, v_non_ascii_mask), v_zero);
            // ascii_first is 0xFFFF where c_first < 0x0080, 0x0000 where c_first >= 0x0080
            let non_ascii_first = _mm_andnot_si128(ascii_first, _mm_set1_epi16(-1));
            let m_first = _mm_or_si128(
                _mm_or_si128(
                    _mm_cmpeq_epi16(c_first, v_f_lo),
                    _mm_cmpeq_epi16(c_first, v_f_hi),
                ),
                non_ascii_first,
            );
            let mut mask = if nlen == 1 {
                _mm_movemask_epi8(m_first) as u32
            } else {
                let c_last = _mm_loadu_si128(ptr.add(i + nlen - 1) as *const __m128i);
                let ascii_last = _mm_cmpeq_epi16(_mm_and_si128(c_last, v_non_ascii_mask), v_zero);
                let non_ascii_last = _mm_andnot_si128(ascii_last, _mm_set1_epi16(-1));
                let m_last = _mm_or_si128(
                    _mm_or_si128(
                        _mm_cmpeq_epi16(c_last, v_l_lo),
                        _mm_cmpeq_epi16(c_last, v_l_hi),
                    ),
                    non_ascii_last,
                );
                _mm_movemask_epi8(_mm_and_si128(m_first, m_last)) as u32
            };
            while mask != 0 {
                let lane = (mask.trailing_zeros() >> 1) as usize;
                let pos = i + lane;
                // Quick reject CJK characters (0x3000..=0x9FFF) before full verify
                let h0 = haystack[pos];
                if (h0 == first_lo
                    || h0 == first_hi
                    || (h0 >= 0x0080 && !(0x3000..=0x9FFF).contains(&h0)))
                    && verify_u16_caseless_at(haystack, needle_folded, pos)
                {
                    return Some(pos);
                }
                mask &= !(0x3u32 << (lane * 2));
            }
            i += 8;
        }
        for idx in i..end {
            let h0 = haystack[idx];
            if (h0 == first_lo
                || h0 == first_hi
                || (h0 >= 0x0080 && !(0x3000..=0x9FFF).contains(&h0)))
                && verify_u16_caseless_at(haystack, needle_folded, idx)
            {
                return Some(idx);
            }
        }
        return None;
    }

    #[cfg(target_arch = "aarch64")]
    unsafe {
        use core::arch::aarch64::*;
        let ptr = haystack.as_ptr();
        let v_f_lo = vdupq_n_u16(first_lo);
        let v_f_hi = vdupq_n_u16(first_hi);
        let v_l_lo = vdupq_n_u16(last_lo);
        let v_l_hi = vdupq_n_u16(last_hi);
        let v_ascii_max = vdupq_n_u16(0x007F);
        let mut i = 0usize;

        while i + 8 <= end {
            let c_first = vld1q_u16(ptr.add(i));
            let m_first = vorrq_u16(
                vorrq_u16(vceqq_u16(c_first, v_f_lo), vceqq_u16(c_first, v_f_hi)),
                vcgtq_u16(c_first, v_ascii_max),
            );
            let m_combined = if nlen == 1 {
                m_first
            } else {
                let c_last = vld1q_u16(ptr.add(i + nlen - 1));
                let m_last = vorrq_u16(
                    vorrq_u16(vceqq_u16(c_last, v_l_lo), vceqq_u16(c_last, v_l_hi)),
                    vcgtq_u16(c_last, v_ascii_max),
                );
                vandq_u16(m_first, m_last)
            };
            if vmaxvq_u16(m_combined) != 0 {
                let narrowed = vshrn_n_u16(m_combined, 8);
                let mut byte_mask = vget_lane_u64(vreinterpret_u64_u8(narrowed), 0);
                while byte_mask != 0 {
                    let lane = (byte_mask.trailing_zeros() >> 3) as usize;
                    let pos = i + lane;
                    let h0 = haystack[pos];
                    if (h0 == first_lo
                        || h0 == first_hi
                        || (h0 >= 0x0080 && !(0x3000..=0x9FFF).contains(&h0)))
                        && verify_u16_caseless_at(haystack, needle_folded, pos)
                    {
                        return Some(pos);
                    }
                    byte_mask &= !(0xFFu64 << (lane * 8));
                }
            }
            i += 8;
        }
        for idx in i..end {
            let h0 = haystack[idx];
            if (h0 == first_lo
                || h0 == first_hi
                || (h0 >= 0x0080 && !(0x3000..=0x9FFF).contains(&h0)))
                && verify_u16_caseless_at(haystack, needle_folded, idx)
            {
                return Some(idx);
            }
        }
        return None;
    }

    #[cfg(not(any(target_arch = "x86_64", target_arch = "aarch64")))]
    {
        for idx in 0..end {
            let h0 = haystack[idx];
            if (h0 == first_lo
                || h0 == first_hi
                || (h0 >= 0x0080 && !(0x3000..=0x9FFF).contains(&h0)))
                && verify_u16_caseless_at(haystack, needle_folded, idx)
            {
                return Some(idx);
            }
        }
        None
    }
}

#[derive(Copy, Clone, PartialEq, Eq)]
enum TermFastMode {
    ExactCodeUnits,
    AsciiAndCjkCaseless,
    GeneralUnicodeFold,
}

#[inline]
fn classify_folded_term_mode(folded_term: &[u16], case_sensitive: bool) -> TermFastMode {
    if case_sensitive {
        return TermFastMode::ExactCodeUnits;
    }
    let mut has_ascii_alpha = false;
    for &ch in folded_term {
        if (0x3000..=0x9FFF).contains(&ch) {
            continue;
        }
        if ch < 0x80 {
            if (b'a' as u16..=b'z' as u16).contains(&ch) {
                has_ascii_alpha = true;
            }
            continue;
        }
        return TermFastMode::GeneralUnicodeFold;
    }
    if has_ascii_alpha {
        TermFastMode::AsciiAndCjkCaseless
    } else {
        TermFastMode::ExactCodeUnits
    }
}

pub struct RustMultiTermMatcher {
    case_sensitive: bool,
    max_snippets: usize,
    terms: Vec<Vec<u16>>,
    expanded_terms: Vec<Option<Vec<u16>>>,
    term_modes: Vec<TermFastMode>,
    term_matched: Vec<bool>,
    matched_term_count: usize,
    primary_snippets: Vec<BuiltSnippet>,
    extra_snippets: Vec<BuiltSnippet>,
    reusable_fold_buf: Vec<u16>,
    reusable_expanded_buf: Vec<u16>,
    reusable_expanded_map: Vec<usize>,
}

impl RustMultiTermMatcher {
    pub fn new(raw_terms: &[&[u16]], case_sensitive: bool, max_snippets_per_file: usize) -> Self {
        let mut terms = Vec::with_capacity(raw_terms.len());
        let mut expanded_terms = Vec::with_capacity(raw_terms.len());
        let mut term_modes = Vec::with_capacity(raw_terms.len());
        for &t in raw_terms {
            if t.is_empty() {
                continue;
            }
            let normalized: Vec<u16> = if case_sensitive {
                t.to_vec()
            } else {
                t.iter().map(|&c| fold_u16_case(c)).collect()
            };
            let expanded = if case_sensitive {
                None
            } else {
                let mut exp = Vec::new();
                let mut dummy_map = Vec::new();
                expand_u16_folded_with_map(t, &mut exp, &mut dummy_map);
                if !exp.is_empty() && (exp != normalized || slice_contains_double_s(&exp)) {
                    Some(exp)
                } else {
                    None
                }
            };
            let mode = classify_folded_term_mode(&normalized, case_sensitive);
            terms.push(normalized);
            expanded_terms.push(expanded);
            term_modes.push(mode);
        }
        let term_count = terms.len();
        Self {
            case_sensitive,
            max_snippets: max_snippets_per_file.max(1),
            terms,
            expanded_terms,
            term_modes,
            term_matched: vec![false; term_count],
            matched_term_count: 0,
            primary_snippets: Vec::with_capacity(max_snippets_per_file.clamp(1, 16)),
            extra_snippets: Vec::with_capacity(max_snippets_per_file.clamp(1, 16)),
            reusable_fold_buf: Vec::with_capacity(INITIAL_FOLD_BUFFER_CAPACITY),
            reusable_expanded_buf: Vec::new(),
            reusable_expanded_map: Vec::new(),
        }
    }

    #[inline(always)]
    pub fn has_valid_terms(&self) -> bool {
        !self.terms.is_empty()
    }

    #[inline(always)]
    pub fn all_terms_matched(&self) -> bool {
        !self.terms.is_empty() && self.matched_term_count == self.terms.len()
    }

    #[inline(always)]
    pub fn can_stop_early(&self) -> bool {
        self.all_terms_matched()
            && (self.primary_snippets.len() + self.extra_snippets.len()) >= self.max_snippets
    }

    pub fn process_line(&mut self, line_number: u32, raw_line: &[u16]) {
        if self.terms.is_empty() || raw_line.is_empty() {
            return;
        }

        let mut trimmed_len = raw_line.len();
        while trimmed_len > 0 {
            let last = raw_line[trimmed_len - 1];
            if last == b'\r' as u16 || last == b'\n' as u16 {
                trimmed_len -= 1;
            } else {
                break;
            }
        }
        if trimmed_len == 0 {
            return;
        }
        let clean_view = &raw_line[..trimmed_len];
        let mut folded_ready = false;
        let mut expanded_ready = false;
        let mut line_has_multi_char_opt: Option<bool> = None;

        let mut first_hit_pos: Option<usize> = None;
        let mut first_hit_len: usize = 0;
        let mut line_matched_unseen = false;

        for (idx, needle) in self.terms.iter().enumerate() {
            let mut hit_span: Option<(usize, usize)> = match self.term_modes[idx] {
                TermFastMode::ExactCodeUnits => {
                    find_u16_subslice(clean_view, needle).map(|p| (p, needle.len()))
                }
                TermFastMode::AsciiAndCjkCaseless => {
                    find_u16_ascii_caseless_simd(clean_view, needle).map(|p| (p, needle.len()))
                }
                TermFastMode::GeneralUnicodeFold => {
                    if !folded_ready {
                        self.reusable_fold_buf.clear();
                        if self.reusable_fold_buf.try_reserve(clean_view.len()).is_err() {
                            return;
                        }
                        self.reusable_fold_buf
                            .extend(clean_view.iter().map(|&c| fold_u16_case(c)));
                        folded_ready = true;
                    }
                    find_u16_subslice(&self.reusable_fold_buf, needle).map(|p| (p, needle.len()))
                }
            };

            // Multi-char folding fallback: German ß/ẞ <-> ss and NFD combining diacritics (0x0300..=0x036F)
            if hit_span.is_none() && !self.case_sensitive {
                let term_expanded_opt = self.expanded_terms[idx].as_deref();
                let line_needs_exp = *line_has_multi_char_opt
                    .get_or_insert_with(|| slice_needs_multi_char_expansion(clean_view));
                let should_try_expanded = term_expanded_opt.is_some() || line_needs_exp;
                if should_try_expanded {
                    let exp_needle = term_expanded_opt.unwrap_or(needle.as_slice());
                    if !exp_needle.is_empty() {
                        if !expanded_ready {
                            if !expand_u16_folded_with_map(
                                clean_view,
                                &mut self.reusable_expanded_buf,
                                &mut self.reusable_expanded_map,
                            ) {
                                return;
                            }
                            expanded_ready = true;
                        }
                        if let Some(epos) = find_u16_subslice(&self.reusable_expanded_buf, exp_needle) {
                            let orig_start = self.reusable_expanded_map[epos];
                            let mut orig_end =
                                self.reusable_expanded_map[epos + exp_needle.len() - 1] + 1;
                            while orig_end < clean_view.len()
                                && is_combining_diacritic_u16(clean_view[orig_end])
                            {
                                orig_end += 1;
                            }
                            hit_span = Some((orig_start, orig_end.saturating_sub(orig_start).max(1)));
                        }
                    }
                }
            }

            if let Some((pos, len)) = hit_span {
                if !self.term_matched[idx] {
                    self.term_matched[idx] = true;
                    self.matched_term_count += 1;
                    if !line_matched_unseen {
                        line_matched_unseen = true;
                        first_hit_pos = Some(pos);
                        first_hit_len = len;
                    }
                } else if first_hit_pos.is_none() {
                    first_hit_pos = Some(pos);
                    first_hit_len = len;
                }
            }
        }

        let Some(hit_pos) = first_hit_pos else {
            return;
        };

        // Windows for one physical line are contiguous. Count all term hits
        // above, but reserve at most one snippet slot across both queues.
        if self.primary_snippets.last().is_some_and(|s| s.line_number == line_number)
            || self.extra_snippets.last().is_some_and(|s| s.line_number == line_number) {
            return;
        }
        if line_matched_unseen && self.primary_snippets.len() < self.max_snippets {
            if let Some(snip) =
                build_aligned_snippet(line_number, clean_view, hit_pos, first_hit_len)
            {
                self.primary_snippets.push(snip);
            }
        } else if (self.primary_snippets.len() + self.extra_snippets.len()) < self.max_snippets {
            if let Some(snip) =
                build_aligned_snippet(line_number, clean_view, hit_pos, first_hit_len)
            {
                self.extra_snippets.push(snip);
            }
        }
    }

    pub fn finalize(
        &mut self,
        emit_cb: CoopEmitSnippetFn,
        emit_ctx: *mut std::ffi::c_void,
    ) -> bool {
        if !self.all_terms_matched() {
            return false;
        }
        if emit_cb.is_none() {
            return !self.primary_snippets.is_empty() || !self.extra_snippets.is_empty();
        }
        let mut out = Vec::with_capacity(
            self.max_snippets
                .min(self.primary_snippets.len() + self.extra_snippets.len()),
        );
        for snip in self.primary_snippets.drain(..) {
            if out.len() >= self.max_snippets {
                break;
            }
            out.push(snip);
        }
        for snip in self.extra_snippets.drain(..) {
            if out.len() >= self.max_snippets {
                break;
            }
            out.push(snip);
        }
        if out.is_empty() {
            return false;
        }
        out.sort_by_key(|s| s.line_number);
        if let Some(cb) = emit_cb {
            for s in &out {
                cb(
                    emit_ctx,
                    s.line_number,
                    s.line_content.as_ptr(),
                    s.line_content.len(),
                    s.match_offset,
                    s.match_length,
                );
            }
        }
        true
    }
}

pub use crate::regex::{LinearUtf16Regex, RegexCompileStatus};
