// Purpose: Pure C ABI
// Entry: coop_rs_*
// Layer: L1 content kernel
// Thread: worker, no shared mutable document state
// Ownership: buffers borrowed synchronously, caller retains storage
// Copyright (c) 2026 yuan278501381 & contributors. GPL-3.0. Adapted for Co-op Tools.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct CoopUtf16Slice {
    const uint16_t* ptr;
    size_t len;
} CoopUtf16Slice;

typedef struct CoopByteSlice {
    const uint8_t* ptr;
    size_t len;
} CoopByteSlice;

typedef struct CoopByteTermVariants {
    uint8_t is_ascii;
    const uint8_t* ascii_ptr;
    size_t ascii_len;
    const CoopByteSlice* variants_ptr;
    size_t variants_count;
} CoopByteTermVariants;

typedef struct CoopRegexHandle CoopRegexHandle;

typedef uint8_t (*CoopCancelCheckFn)(const void* ctx);
typedef size_t (*CoopFallbackDecodeLineFn)(
    const void* ctx,
    const uint8_t* bytes_ptr,
    size_t bytes_len,
    uint32_t encoding,
    uint16_t* out_u16_ptr,
    size_t out_u16_cap
);
typedef void (*CoopEmitSnippetFn)(
    void* ctx,
    uint32_t line_number,
    const uint16_t* content_ptr,
    size_t content_len,
    uint32_t match_offset,
    uint32_t match_length
);

uint32_t coop_rs_detect_encoding(
    const uint8_t* data_ptr,
    size_t len,
    size_t* out_bom_offset
);

size_t coop_rs_find_ascii_pattern(
    const uint8_t* data_ptr,
    size_t data_len,
    const uint8_t* pat_ptr,
    size_t pat_len,
    uint8_t case_sensitive
);

size_t coop_rs_find_exact_bytes(
    const uint8_t* data_ptr,
    size_t data_len,
    const uint8_t* pat_ptr,
    size_t pat_len
);

uint8_t coop_rs_match_utf16_document(
    const uint16_t* text_ptr,
    size_t text_len,
    const CoopUtf16Slice* terms_ptr,
    size_t terms_count,
    uint8_t case_sensitive,
    size_t max_snippets,
    CoopCancelCheckFn cancel_fn,
    const void* cancel_ctx,
    CoopEmitSnippetFn emit_fn,
    void* emit_ctx
);

uint8_t coop_rs_scan_mapped_text(
    const uint8_t* body_ptr,
    size_t body_len,
    uint32_t encoding,
    const CoopUtf16Slice* u16_terms_ptr,
    const CoopByteTermVariants* byte_terms_ptr,
    size_t terms_count,
    uint8_t case_sensitive,
    size_t max_snippets,
    CoopCancelCheckFn cancel_fn,
    const void* cancel_ctx,
    CoopFallbackDecodeLineFn fallback_decode_fn,
    const void* fallback_ctx,
    CoopEmitSnippetFn emit_fn,
    void* emit_ctx
);

CoopRegexHandle* coop_rs_regex_compile(
    const uint16_t* pat_ptr,
    size_t pat_len,
    uint8_t case_sensitive,
    uint32_t* out_status
);

void coop_rs_regex_free(CoopRegexHandle* handle);

uint8_t coop_rs_regex_is_match(
    const CoopRegexHandle* handle,
    const uint16_t* text_ptr,
    size_t text_len
);

#ifdef __cplusplus
}
#endif
