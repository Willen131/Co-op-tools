// Purpose: Verify Rust static archive through C declarations
// Entry: main
// Layer: L3 tests
// Thread: One worker
// Ownership: Borrowed input and callback views, free regex handle
// License: GPL-3.0
#include <coop/RustContentKernel.h>
#include <coop/SettingsSchema.h>
#include <coop/KernelIpc.h>
#include <windows.h>
#include <limits.h>
#include <stdio.h>

static size_t decode_gbk(const void* ctx, const uint8_t* bytes, size_t length,
                         uint32_t encoding, uint16_t* out, size_t capacity) {
    (void)ctx;
    if (encoding != 4 || length > INT_MAX || capacity > INT_MAX) return 0;
    return (size_t)MultiByteToWideChar(936, MB_ERR_INVALID_CHARS, (const char*)bytes,
                                      (int)length, (wchar_t*)out, (int)capacity);
}

static void emit(void* ctx, uint32_t line, const uint16_t* text, size_t len,
                 uint32_t offset, uint32_t length) {
    if (line == 2 && len == 3 && offset == 1 && length == 2 && text[1] == 'H')
        *(int*)ctx = 1;
}

int main(void) {
    const uint8_t body[] = {0xef, 0xbb, 0xbf, 'a', '\n', ' ', 'H', 'i'};
    const uint16_t term[] = {'h', 'i'};
    const uint16_t wide[] = {'a', '\n', ' ', 'H', 'i'};
    const CoopUtf16Slice query = {term, 2};
    size_t bom = 0;
    int hit = 0;
    uint32_t status = 0;
    const uint32_t enc = coop_rs_detect_encoding(body, sizeof body, &bom);
    if (enc != 1 || bom != 3) return 1;
    if (coop_rs_find_exact_bytes(body, sizeof body, body + 6, 2) != 6) return 2;
    if (coop_rs_find_ascii_pattern(body, sizeof body, (const uint8_t*)"hi", 2, 0) != 6) return 3;
    if (!coop_rs_scan_mapped_text(body + bom, sizeof body - bom, enc, &query, NULL, 1, 0,
        1, NULL, NULL, NULL, NULL, emit, &hit) || !hit) return 4;
    hit = 0;
    if (!coop_rs_match_utf16_document(wide, 5, &query, 1, 0, 1, NULL, NULL, emit, &hit) || !hit)
        return 5;
    CoopRegexHandle* re = coop_rs_regex_compile(term, 2, 0, &status);
    if (!re || status != 1) return 6;
    hit = coop_rs_regex_is_match(re, wide, 5);
    coop_rs_regex_free(re);
    if (!hit) return 7;
    const uint8_t gbk[] = {0xd6, 0xd0, 0xce, 0xc4};
    const uint16_t chinese[] = {0x4e2d, 0x6587};
    const CoopUtf16Slice zh = {chinese, 2};
    if (!coop_rs_scan_mapped_text(gbk, sizeof gbk, 4, &zh, NULL, 1, 1, 1,
        NULL, NULL, decode_gbk, NULL, NULL, NULL)) return 8;
    puts("C ABI: 8 Rust exports, GBK decode and UTF-16 callbacks passed");
    return 0;
}
