// Purpose: Mapped text and UTF-16 regression tests
// Entry: cargo test -p rust_content
// Layer: L1 content
// Thread: Test workers
// Ownership: Each test owns its data
// License: GPL-3.0
use crate::*;
use std::ptr;
use std::sync::atomic::{AtomicUsize, Ordering};

fn query(term: &[u16]) -> CoopUtf16Slice {
    CoopUtf16Slice { ptr: term.as_ptr(), len: term.len() }
}

fn scan(body: &[u8], enc: CoopDetectedEncoding, term: &str) -> bool {
    let units: Vec<_> = term.encode_utf16().collect();
    unsafe {
        coop_rs_scan_mapped_text(body.as_ptr(), body.len(), enc as u32, &query(&units),
            ptr::null(), 1, 0, usize::MAX, None, ptr::null(), None, ptr::null(),
            None, ptr::null_mut()) != 0
    }
}

#[test]
fn mapped_hints_preserve_mixed_case_and_endian() {
    let needle = "abc中文";
    let units: Vec<_> = needle.encode_utf16().collect();
    let variant = CoopByteSlice { ptr: needle.as_ptr(), len: needle.len() };
    let hint = CoopByteTermVariants {
        is_ascii: 0, ascii_ptr: ptr::null(), ascii_len: 0,
        variants_ptr: &variant, variants_count: 1,
    };
    let input = "other line\naBc中文";
    let run = |bytes: &[u8], enc: CoopDetectedEncoding, sensitive: bool| unsafe {
        coop_rs_scan_mapped_text(bytes.as_ptr(), bytes.len(), enc as u32, &query(&units),
            &hint, 1, sensitive.into(), 1, None, ptr::null(), None, ptr::null(),
            None, ptr::null_mut()) != 0
    };
    for (bytes, enc) in [
        (input.as_bytes().to_vec(), CoopDetectedEncoding::Utf8),
        (input.encode_utf16().flat_map(u16::to_le_bytes).collect(), CoopDetectedEncoding::Utf16Le),
        (input.encode_utf16().flat_map(u16::to_be_bytes).collect(), CoopDetectedEncoding::Utf16Be),
    ] {
        assert!(run(&bytes, enc, false));
        assert!(!run(&bytes, enc, true));
    }
}

#[test]
fn huge_line_accumulates_terms_but_emits_only_once() {
    extern "C" fn emit(ctx: *mut std::ffi::c_void, line: u32, _: *const u16, _: usize, _: u32, _: u32) {
        unsafe { (*ctx.cast::<Vec<u32>>()).push(line) };
    }
    let body = format!("first{}second\nfirst", ".".repeat(80000));
    let words = ["first", "second"];
    let units = words.map(|s| s.encode_utf16().collect::<Vec<_>>());
    let terms = [query(&units[0]), query(&units[1])];
    let hints = words.map(|s| CoopByteTermVariants {
        is_ascii: 1, ascii_ptr: s.as_ptr(), ascii_len: s.len(),
        variants_ptr: ptr::null(), variants_count: 0,
    });
    let mut lines = Vec::<u32>::new();
    let result = unsafe { coop_rs_scan_mapped_text(body.as_ptr(), body.len(), CoopDetectedEncoding::Utf8 as u32,
        terms.as_ptr(), hints.as_ptr(), 2, 1, 3, None, ptr::null(), None, ptr::null(),
        Some(emit), std::ptr::from_mut(&mut lines).cast()) };
    assert_ne!(result, 0);
    assert_eq!(lines, [1, 2]);
}

#[test]
fn huge_line_without_byte_hints() {
    let body = "a".repeat(80000) + "ÉCOLE Straße 你好";
    assert!(scan(body.as_bytes(), CoopDetectedEncoding::Utf8, "ecole strasse 你好"));
    assert!(!scan(body.as_bytes(), CoopDetectedEncoding::Utf8, "missing"));
}

// Only the two CP936 pairs used below and ASCII are valid in these fixtures.
extern "C" fn decode_gbk_fixture(
    _: *const std::ffi::c_void, src: *const u8, len: usize, _: u32, dst: *mut u16, cap: usize,
) -> usize {
    let mut bytes = unsafe { std::slice::from_raw_parts(src, len) };
    let out = unsafe { std::slice::from_raw_parts_mut(dst, cap) };
    let mut written = 0;
    for unit in out {
        match bytes {
            [0x81, b'A', rest @ ..] => {
                *unit = 0x4e04;
                bytes = rest;
            }
            [0x81, 0x81, rest @ ..] => {
                *unit = 0x4e96;
                bytes = rest;
            }
            [b, rest @ ..] if b.is_ascii() => {
                *unit = u16::from(*b);
                bytes = rest;
            }
            [] => break,
            _ => return 0,
        }
        written += 1;
    }
    written
}

fn scan_gbk_abc(body: &[u8], case_sensitive: bool) -> bool {
    scan_gbk_abc_with_cancel(body, case_sensitive, None, ptr::null())
}

fn scan_gbk_abc_with_cancel(
    body: &[u8], case_sensitive: bool, cancel: CoopCancelCheckFn, ctx: *const std::ffi::c_void,
) -> bool {
    let term = [65u16, 66, 67];
    let hint = CoopByteTermVariants {
        is_ascii: 1, ascii_ptr: b"ABC".as_ptr(), ascii_len: 3,
        variants_ptr: ptr::null(), variants_count: 0,
    };
    unsafe {
        coop_rs_scan_mapped_text(
            body.as_ptr(), body.len(), CoopDetectedEncoding::Gbk as u32, &query(&term),
            &hint, 1, case_sensitive.into(), 1, cancel, ctx,
            Some(decode_gbk_fixture), ptr::null(), None, ptr::null_mut(),
        ) != 0
    }
}

fn gbk_false_candidates() -> Vec<u8> {
    let mut line = b"\x81ABC".to_vec();
    line.resize(constants::HUGE_LINE_BYTE_THRESHOLD + 1, b'.');
    line.extend_from_slice(b"\x81ABC");
    line.resize(line.len() + 2 * constants::HUGE_LINE_WINDOW_RADIUS, b'.');
    line
}

#[test]
fn huge_gbk_ascii_after_trail_bytes() {
    let mut line = gbk_false_candidates();
    assert!(!scan_gbk_abc(&line, true));
    line.extend_from_slice(b"ABC");
    assert!(scan_gbk_abc(&line, true));
}

#[test]
fn huge_gbk_ascii_after_trail_bytes_caseless() {
    let mut line = gbk_false_candidates();
    assert!(!scan_gbk_abc(&line, false));
    line.extend_from_slice(b"aBc");
    assert!(!scan_gbk_abc(&line, true));
    assert!(scan_gbk_abc(&line, false));
}

#[test]
fn huge_gbk_ascii_across_scan_block_with_split_context_pairs() {
    let mut line = b"\x81ABC".to_vec();
    line.resize(constants::CANCEL_CHECK_BYTE_INTERVAL - 2, 0x81);
    // ABC starts at the last candidate position of the first block. Both
    // unadjusted context edges cut through 81 81 pairs.
    line.extend_from_slice(b".ABC..");
    line.extend_from_slice(&[0x81; 2 * constants::HUGE_LINE_WINDOW_RADIUS]);
    assert!(scan_gbk_abc(&line, true));
}

#[test]
fn huge_gbk_cancel_during_candidate_retries() {
    extern "C" fn cancel(ctx: *const std::ffi::c_void) -> u8 {
        let count = unsafe { &*ctx.cast::<AtomicUsize>() };
        // Allow the entry and newline scan checks, then cancel the byte search.
        u8::from(count.fetch_add(1, Ordering::Relaxed) >= 2)
    }
    let mut line = b"\x81ABC".repeat(constants::CANCEL_CHECK_BYTE_INTERVAL / 4);
    line.extend_from_slice(b"ABC");
    assert!(scan_gbk_abc(&line, true));
    let count = AtomicUsize::new(0);
    assert!(!scan_gbk_abc_with_cancel(
        &line, true, Some(cancel), ptr::from_ref(&count).cast(),
    ));
    assert_eq!(count.load(Ordering::Relaxed), 3);
}

#[test]
fn detected_utf16_drives_mapped_search() {
    let term: Vec<_> = "needle".encode_utf16().collect();
    let detect = |bytes: &[u8]| {
        let mut bom = usize::MAX;
        let encoding = unsafe { coop_rs_detect_encoding(bytes.as_ptr(), bytes.len(), &mut bom) };
        (encoding, bom)
    };
    for (encoding, bom) in [
        (CoopDetectedEncoding::Utf16Le, [0xff, 0xfe]),
        (CoopDetectedEncoding::Utf16Be, [0xfe, 0xff]),
    ] {
        let body: Vec<_> = "first line\nfind needle".encode_utf16().flat_map(|u| {
            if encoding == CoopDetectedEncoding::Utf16Be { u.to_be_bytes() } else { u.to_le_bytes() }
        }).collect();
        for has_bom in [true, false] {
            let mut bytes = Vec::new();
            if has_bom { bytes.extend_from_slice(&bom); }
            bytes.extend_from_slice(&body);
            let (detected, skip) = detect(&bytes);
            assert_eq!(skip, if has_bom { 2 } else { 0 });
            let data = &bytes[skip..];
            // Use the detected tag, not the fixture's known encoding, as content.cpp does.
            let matched = unsafe { coop_rs_scan_mapped_text(
                data.as_ptr(), data.len(), detected, &query(&term), ptr::null(), 1, 1, 1,
                None, ptr::null(), None, ptr::null(), None, ptr::null_mut(),
            ) };
            assert_ne!(matched, 0, "search missed {encoding:?}, BOM={has_bom}");
            assert_eq!(detected, encoding as u32);
        }
    }
    // One opposite-lane NUL in mixed ASCII/non-ASCII text is not a parity tie.
    let mixed = "find needle\u{6c00}\u{4e16}\n";
    let be: Vec<_> = mixed.encode_utf16().flat_map(u16::to_be_bytes).collect();
    assert_eq!(detect(&be), (CoopDetectedEncoding::Utf16Be as u32, 0));
    assert!(scan(&be, CoopDetectedEncoding::Utf16Be, "needle"));
    // Equal or sparse evidence on both byte lanes: preserve the established LE fallback.
    assert_eq!(detect(&[0, b'A', b'B', 0]), (CoopDetectedEncoding::Utf16Le as u32, 0));
    assert_eq!(detect(&[0, b'A']), (CoopDetectedEncoding::Utf16Le as u32, 0));
    assert_eq!(detect(&[0, b'A', 0x4e, 0x2d, 0x56, 0xfd, 0x65, 0x87]),
        (CoopDetectedEncoding::Utf16Le as u32, 0));
    // Alternating NULs do not override the text validator's rejection of U+0000.
    assert_eq!(detect(&[0, b'A', 0, 0, 0, b'B']), (CoopDetectedEncoding::UnknownBinary as u32, 0));
}

#[test]
fn detected_utf16be_bias_requires_printable_evidence() {
    let detect = |bytes: &[u8]| {
        let mut bom = usize::MAX;
        let encoding = unsafe { coop_rs_detect_encoding(bytes.as_ptr(), bytes.len(), &mut bom) };
        assert_eq!(bom, 0);
        encoding
    };
    // U+9000 has a zero low byte in LE; swapped it would be a C1 control.
    // Search must use automatic detection, not the fixture's known encoding.
    let term: Vec<_> = "\u{9000}\u{9000}".encode_utf16().collect();
    let le: Vec<_> = term.iter().copied().flat_map(u16::to_le_bytes).collect();
    let detected = detect(&le);
    let matched = unsafe { coop_rs_scan_mapped_text(
        le.as_ptr(), le.len(), detected, &query(&term), ptr::null(), 1, 1, 1,
        None, ptr::null(), None, ptr::null(), None, ptr::null_mut(),
    ) };
    assert_ne!(matched, 0, "C1 byte-swapped text hid a valid LE search");
    assert_eq!(detected, CoopDetectedEncoding::Utf16Le as u32);

    // Even when other pairs are strong ASCII evidence, a BE C1 control
    // is not compatible with overriding the established LE preference.
    assert_eq!(detect(&[0, b'A', 0, 0x90, 0, b'B', 0, b'C']),
        CoopDetectedEncoding::Utf16Le as u32);
    // High Latin-1 bytes alone are insufficient to switch an ambiguous LE input.
    assert_eq!(detect(&[0, 0xe9, 0, 0xe9]), CoopDetectedEncoding::Utf16Le as u32);
    // Printable ASCII and common whitespace remain genuine BE lane evidence.
    assert_eq!(detect(&[0, b'A', 0, b'\t']), CoopDetectedEncoding::Utf16Be as u32);
}

#[test]
fn utf16_endian_and_unterminated_last_line() {
    let data = "no\r\n世界 🌊";
    let le: Vec<_> = data.encode_utf16().flat_map(u16::to_le_bytes).collect();
    let be: Vec<_> = data.encode_utf16().flat_map(u16::to_be_bytes).collect();
    assert!(scan(&le, CoopDetectedEncoding::Utf16Le, "世界 🌊"));
    assert!(scan(&be, CoopDetectedEncoding::Utf16Be, "世界 🌊"));
}

#[test]
fn cancellation_during_unbroken_line() {
    extern "C" fn cancel(ctx: *const std::ffi::c_void) -> u8 {
        let count = unsafe { &*ctx.cast::<AtomicUsize>() };
        u8::from(count.fetch_add(1, Ordering::Relaxed) > 0)
    }
    let count = AtomicUsize::new(0);
    let data = vec![b'a'; 600000];
    let term = [97u16];
    let result = unsafe {
        coop_rs_scan_mapped_text(data.as_ptr(), data.len(), 1, &query(&term),
            ptr::null(), 1, 1, 1, Some(cancel), ptr::from_ref(&count).cast(),
            None, ptr::null(), None, ptr::null_mut())
    };
    assert_eq!(result, 0);
    assert_eq!(count.load(Ordering::Relaxed), 2);
}

#[test]
fn invalid_second_term_does_not_weaken_and() {
    let text = [97u16];
    let terms = [query(&text), CoopUtf16Slice { ptr: ptr::null(), len: 2 }];
    let matched = unsafe {
        coop_rs_match_utf16_document(text.as_ptr(), 1, terms.as_ptr(), 2, 0, 1,
            None, ptr::null(), None, ptr::null_mut())
    };
    assert_eq!(matched, 0);
}

#[test]
fn snippet_never_cuts_surrogate_pairs() {
    let text = "🌊".repeat(100) + "a" + &"🌊".repeat(100);
    let line: Vec<_> = text.encode_utf16().collect();
    let snip = snippet::build_aligned_snippet(7, &line, 200, 1).unwrap();
    assert_eq!(snip.line_content[snip.match_offset as usize], 97);
    assert!(String::from_utf16(&snip.line_content).is_ok());
    assert!(snip.line_content.len() < 110);
}

#[test]
fn simd_agrees_with_scalar_for_all_tail_lengths() {
    for n in 1..160 {
        let mut buf = vec![b'x'; n];
        for length in 1..=n.min(35) {
            let pat = vec![b'A'; length];
            buf.fill(b'x');
            buf[n - length..].fill(b'a');
            let exact = buf.windows(length).position(|s| s == pat);
            let folded = buf.windows(length).position(|s| s.eq_ignore_ascii_case(&pat));
            assert_eq!(simd::find_exact_bytes_simd(&buf, &pat), exact);
            assert_eq!(simd::find_ascii_bytes_simd(&buf, &pat, false), folded);
        }
    }
}
