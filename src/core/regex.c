#include "core/regex.h"

#include "core/text.h"
#include "core/utf8.h"

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

// How much work one search may do before it is abandoned, in PCRE2's own
// unit (roughly, backtracking steps). A search that finds nothing spends a
// step or more on every position of the text, so the allowance grows with
// the text; a pattern that has gone exponential passes any such allowance
// almost at once.
#define REGEX_WORK_BASE 1000000U
#define REGEX_WORK_PER_BYTE 32U

// True if the pattern contains a capital letter that is meant as text:
// the one in "\W" is part of an escape, not a letter to match.
static bool has_capital(Str pattern) {
    isize at = 0;
    while (at < pattern.len) {
        Utf8Decoded d = utf8_decode(pattern, at);
        at += d.len;
        if (d.codepoint == '\\') {
            if (at < pattern.len) at += utf8_decode(pattern, at).len;
            continue;
        }
        if (d.valid && text_to_lower(d.codepoint) != d.codepoint) return true;
    }
    return false;
}

Status regex_compile(Str pattern, u32 flags, Regex *out, Err *err) {
    u32 options = PCRE2_UTF | PCRE2_UCP | PCRE2_MULTILINE | PCRE2_MATCH_INVALID_UTF;
    pcre2_compile_context *compile_context;
    pcre2_code *code;
    int error = 0, jit;
    PCRE2_SIZE error_at = 0;

    *out = (Regex){0};
    if ((flags & REGEX_CASELESS) || ((flags & REGEX_SMART_CASE) && !has_capital(pattern))) {
        options |= PCRE2_CASELESS;
    }
    compile_context = pcre2_compile_context_create(NULL);
    if (!compile_context) return ERR(err, CX_ERR_OOM, "out of memory compiling the pattern");
    pcre2_set_newline(compile_context, PCRE2_NEWLINE_ANYCRLF);
    // PCRE2 wants a pointer even for an empty pattern.
    code = pcre2_compile(pattern.len > 0 ? pattern.ptr : (const u8 *)"", (PCRE2_SIZE)pattern.len,
                         options, &error, &error_at, compile_context);
    pcre2_compile_context_free(compile_context);
    if (!code) {
        u8 reason[120];
        if (error == PCRE2_ERROR_NOMEMORY) {
            return ERR(err, CX_ERR_OOM, "out of memory compiling the pattern");
        }
        if (pcre2_get_error_message(error, reason, sizeof reason) < 0) reason[0] = 0;
        return ERR(err, CX_ERR_INVALID_ARG, "%s (at character %d of the pattern)",
                   (const char *)reason, (int)error_at + 1);
    }
    // Translating the pattern to machine code makes searching several times
    // faster. Where that is not possible (an unsupported processor, a system
    // that forbids generated code) the result says so, and nothing need be
    // done about it: the pattern still works, interpreted.
    jit = pcre2_jit_compile(code, PCRE2_JIT_COMPLETE);
    (void)jit;

    out->code = code;
    out->match = pcre2_match_data_create_from_pattern(code, NULL);
    out->context = pcre2_match_context_create(NULL);
    if (!out->match || !out->context) {
        regex_destroy(out);
        return ERR(err, CX_ERR_OOM, "out of memory compiling the pattern");
    }
    return CX_OK;
}

void regex_destroy(Regex *re) {
    // Each of these accepts NULL.
    pcre2_match_context_free(re->context);
    pcre2_match_data_free(re->match);
    pcre2_code_free(re->code);
    *re = (Regex){0};
}

Status regex_find(Regex *re, Str text, isize from, bool *out_found, isize *out_from,
                  isize *out_to) {
    u64 work = (u64)REGEX_WORK_BASE + (u64)text.len * REGEX_WORK_PER_BYTE;
    const PCRE2_SIZE *span;
    int rc;

    ASSERT(re->code && from >= 0 && from <= text.len);
    *out_found = false;
    *out_from = 0;
    *out_to = 0;
    pcre2_set_match_limit(re->context, work > UINT32_MAX ? UINT32_MAX : (u32)work);
    rc = pcre2_match(re->code, text.len > 0 ? text.ptr : (const u8 *)"", (PCRE2_SIZE)text.len,
                     (PCRE2_SIZE)from, PCRE2_NOTEMPTY, re->match, re->context);
    if (rc == PCRE2_ERROR_NOMATCH) return CX_OK;
    if (rc == PCRE2_ERROR_NOMEMORY) return CX_ERR_OOM;
    // Every other failure is a limit of some kind being reached (steps,
    // nesting depth, the machine-code matcher's stack).
    if (rc < 0) return CX_ERR_BUSY;

    span = pcre2_get_ovector_pointer(re->match);
    *out_found = true;
    *out_from = (isize)span[0];
    *out_to = (isize)span[1];
    // "\K" inside a look-around can put the start after the end.
    if (*out_from > *out_to) *out_from = *out_to;
    return CX_OK;
}

Status regex_escape(StrBuf *out, Str literal) {
    static const char SPECIAL[] = "\\^$.|?*+()[]{}-#";
    isize i;
    for (i = 0; i < literal.len; i++) {
        u8 c = literal.ptr[i];
        if (c != 0 && c < 0x80 && strchr(SPECIAL, (int)c) != NULL) {
            TRY(strbuf_append_byte(out, '\\'));
        }
        TRY(strbuf_append_byte(out, c));
    }
    return CX_OK;
}
