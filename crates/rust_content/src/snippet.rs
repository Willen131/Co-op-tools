// Purpose: snippet
// Entry: build_aligned_snippet
// Layer: L1 content kernel
// Thread: worker, no shared mutable document state
// Ownership: buffers borrowed synchronously, caller retains storage
// Copyright (c) 2026 yuan278501381 & contributors. GPL-3.0. Adapted for Co-op Tools.
// UTF-16 snippet sanitization, surrogate-safe windowing, and match offset alignment.

use crate::constants::{
    MAX_GARBLED_CHAR_RATIO, MAX_SNIPPET_LINE_CHARS, SNIPPET_CONTEXT_PADDING_CHARS,
};
use crate::encoding::{is_high_surrogate, is_low_surrogate};

#[derive(Clone, Debug)]
pub struct BuiltSnippet {
    pub line_number: u32,
    pub line_content: Vec<u16>,
    pub match_offset: u32,
    pub match_length: u32,
}

// Validate before selecting the window, without cloning the entire source line.
fn acceptable(line: &[u16]) -> bool {
    let mut bad = 0usize;
    let mut i = 0;
    while i < line.len() {
        let ch = line[i];
        if is_high_surrogate(ch) && line.get(i + 1).copied().is_some_and(is_low_surrogate) {
            i += 2;
            continue;
        }
        bad += usize::from(ch == 0xfffd || is_high_surrogate(ch) || is_low_surrogate(ch));
        i += 1;
    }
    (bad as f64) <= MAX_GARBLED_CHAR_RATIO * line.len() as f64
}

fn sanitize(line: &mut [u16]) {
    let mut i = 0;
    while i < line.len() {
        let ch = line[i];
        if ch < 0x20 && ch != 9 {
            line[i] = 32;
        } else if is_high_surrogate(ch) && line.get(i + 1).copied().is_some_and(is_low_surrogate) {
            i += 1;
        } else if is_high_surrogate(ch) || is_low_surrogate(ch) {
            line[i] = 0xfffd;
        }
        i += 1;
    }
}

pub fn build_aligned_snippet(
    line_number: u32,
    raw_line: &[u16],
    match_pos: usize,
    match_len: usize,
) -> Option<BuiltSnippet> {
    let match_end = match_pos.checked_add(match_len)?;
    if raw_line.is_empty() || match_len == 0 || match_end > raw_line.len() {
        return None;
    }

    let line = raw_line;
    if !acceptable(line) {
        return None;
    }

    let mut snippet_offset = match_pos.min(u32::MAX as usize) as u32;
    let mut line = if line.len() > MAX_SNIPPET_LINE_CHARS {
        let mut start = match_pos.saturating_sub(SNIPPET_CONTEXT_PADDING_CHARS);
        if start > 0 && start < line.len() && is_low_surrogate(line[start]) {
            start -= 1;
        }

        let mut end = match_end
            .saturating_add(SNIPPET_CONTEXT_PADDING_CHARS)
            .min(line.len());
        if end < line.len() && end > 0 && is_high_surrogate(line[end - 1]) {
            end += 1;
        }
        if start > end || end > line.len() {
            return None;
        }

        let slice_part = line.get(start..end)?;
        let mut truncated = Vec::with_capacity(slice_part.len().saturating_add(8));
        let dot = b'.' as u16;
        if start > 0 {
            truncated.extend_from_slice(&[dot, dot, dot]);
        }
        snippet_offset = truncated
            .len()
            .saturating_add(match_pos.saturating_sub(start))
            .min(u32::MAX as usize) as u32;
        truncated.extend_from_slice(slice_part);
        if end < line.len() {
            truncated.extend_from_slice(&[dot, dot, dot]);
        }
        truncated
    } else {
        line.to_vec()
    };
    sanitize(&mut line);

    Some(BuiltSnippet {
        line_number,
        line_content: line,
        match_offset: snippet_offset,
        match_length: match_len.min(u32::MAX as usize) as u32,
    })
}
