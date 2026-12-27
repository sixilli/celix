#include "core/regex.h"

#include "core/num.h"
#include "core/str.h"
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
    u32 lookbehind = 0;
    isize i;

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
    //
    // Every search asks for partial matches (see match_bytes), so that one
    // copied out and one over a rope take the same shortcuts.
    jit = pcre2_jit_compile(code, PCRE2_JIT_PARTIAL_SOFT);
    (void)jit;

    out->code = code;
    out->empty_matches = (flags & REGEX_EMPTY_MATCHES) != 0;
    out->match = pcre2_match_data_create_from_pattern(code, NULL);
    out->context = pcre2_match_context_create(NULL);
    if (!out->match || !out->context) {
        regex_destroy(out);
        return ERR(err, CX_ERR_OOM, "out of memory compiling the pattern");
    }
    // Cannot fail: the pattern is compiled and the question is one it answers.
    pcre2_pattern_info(code, PCRE2_INFO_MAXLOOKBEHIND, &lookbehind);
    out->behind = ((isize)lookbehind + 1) * 4;
    // A false alarm ("\Q(*\E", "[\G]") only makes a RegexScan copy more.
    out->restartable = true;
    for (i = 0; i + 1 < pattern.len; i++) {
        if (pattern.ptr[i] == '\\' && pattern.ptr[i + 1] == 'G') out->restartable = false;
        if (pattern.ptr[i] == '(' && pattern.ptr[i + 1] == '*') out->restartable = false;
        if (pattern.ptr[i] == '\\') i++;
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

// Searches the `len` bytes at `subject` from `start`, with the allowance of
// work for that many bytes, and returns what PCRE2 returns. With `more`, the
// text goes on past them, and PCRE2_ERROR_PARTIAL is the answer as soon as
// one attempt needs a byte that is not there (a "hard" partial match).
//
// Without `more` the search still asks for partial matches ("soft": they are
// reported only if there is no match, and mean none). The answer is the one
// a plain search gives, but PCRE2 then takes the same shortcuts to where an
// attempt may start as with `more`. They differ: a plain search may try a
// pattern that starts with `^` between "\r" and "\n" (where PCRE2's `^`
// matches), a partial one never does.
static int match_bytes(Regex *re, const u8 *subject, isize len, isize start, bool more) {
    u64 work = (u64)REGEX_WORK_BASE + (u64)len * REGEX_WORK_PER_BYTE;
    pcre2_set_match_limit(re->context, work > UINT32_MAX ? UINT32_MAX : (u32)work);
    return pcre2_match(re->code, len > 0 ? subject : (const u8 *)"", (PCRE2_SIZE)len,
                       (PCRE2_SIZE)start,
                       (re->empty_matches ? 0U : PCRE2_NOTEMPTY) |
                           (more ? PCRE2_PARTIAL_HARD : PCRE2_PARTIAL_SOFT),
                       re->match, re->context);
}

// Turns what match_bytes returned without `more` into the result of a
// search: positions are offset by `base`.
static Status match_result(Regex *re, int rc, isize base, bool *out_found, isize *out_from,
                           isize *out_to) {
    const PCRE2_SIZE *span;
    if (rc == PCRE2_ERROR_NOMATCH || rc == PCRE2_ERROR_PARTIAL) return CX_OK;
    if (rc == PCRE2_ERROR_NOMEMORY) return CX_ERR_OOM;
    // Every other failure is a limit of some kind being reached (steps,
    // nesting depth, the machine-code matcher's stack).
    if (rc < 0) return CX_ERR_BUSY;

    span = pcre2_get_ovector_pointer(re->match);
    *out_found = true;
    *out_from = base + (isize)span[0];
    *out_to = base + (isize)span[1];
    // "\K" inside a look-around can put the start after the end.
    if (*out_from > *out_to) *out_from = *out_to;
    return CX_OK;
}

Status regex_find(Regex *re, Str text, isize from, bool *out_found, isize *out_from,
                  isize *out_to) {
    ASSERT(re->code && from >= 0 && from <= text.len);
    *out_found = false;
    *out_from = 0;
    *out_to = 0;
    return match_result(re, match_bytes(re, text.ptr, text.len, from, false), 0, out_found,
                        out_from, out_to);
}

void regex_scan_init(RegexScan *s, Regex *re, Arena *a, Rope text, isize window) {
    ASSERT(window > 0);
    *s = (RegexScan){.re = re, .arena = a, .text = text, .first_window = window};
}

void regex_scan_stop_when(RegexScan *s, RegexScanStopFn stop, void *user) {
    s->stop = stop;
    s->stop_user = user;
}

Status regex_scan_find(RegexScan *s, isize lo, isize hi, isize from, bool *out_found,
                       isize *out_from, isize *out_to) {
    Regex *re = s->re;
    Rope text = s->text;
    isize start = from, reach = 0;

    ASSERT(re->code && 0 <= lo && lo <= from && from <= hi && hi <= text.len);
    *out_found = false;
    *out_from = 0;
    *out_to = 0;
    if (!re->partial_compiled) {
        // As in regex_compile, PCRE2 interprets the pattern if this fails.
        int jit = pcre2_jit_compile(re->code, PCRE2_JIT_PARTIAL_HARD);
        (void)jit;
        re->partial_compiled = true;
    }
    if (s->lo != lo || s->hi != hi) s->held = false;
    s->lo = lo;
    s->hi = hi;
    for (;;) {
        // The window begins `behind` bytes before `start`, or up to three more
        // to begin with a whole character.
        isize begin = num_max(lo, start - re->behind), k;
        int rc;
        if (!s->held || (s->begin > lo && s->begin > begin - 3) ||
            (start >= s->end && s->end < hi) || reach > s->end) {
            isize end = re->restartable ? num_min(hi, num_max(start + s->first_window, reach)) : hi;
            if (s->stop && s->stop(s->stop_user)) return CX_ERR_CANCELLED;
            for (k = 0; k < 3 && begin > lo && utf8_is_continuation(rope_byte_at(text, begin));
                 k++) {
                begin--;
            }
            while (end < hi && (utf8_is_continuation(rope_byte_at(text, end)) ||
                                rope_byte_at(text, end - 1) == '\n' ||
                                rope_byte_at(text, end - 1) == '\r')) {
                end++;
            }
            if (end - begin > s->cap) {
                isize cap = num_max(end - begin, 2 * s->cap);
                s->held = false;
                s->window = arena_push(s->arena, (usize)cap, 1);
                s->cap = s->window ? cap : 0;
                if (!s->window) return CX_ERR_OOM;
            }
            if (end > begin) rope_copy(text, begin, end, s->window);
            s->begin = begin;
            s->end = end;
            s->held = true;
        }
        rc = match_bytes(re, s->window, s->end - s->begin, start - s->begin, s->end < hi);
        if (s->end == hi || (rc != PCRE2_ERROR_PARTIAL && rc != PCRE2_ERROR_NOMATCH)) {
            return match_result(re, rc, s->begin, out_found, out_from, out_to);
        }
        // No match starts before where the attempt that ran into the end
        // began, or if none did, before the end.
        start = rc == PCRE2_ERROR_PARTIAL
                    ? s->begin + (isize)pcre2_get_ovector_pointer(re->match)[0]
                    : s->end;
        reach = s->end + num_max(s->first_window, s->end - start);
    }
}

bool regex_scan_group(const RegexScan *s, i32 group, isize *out_from, isize *out_to) {
    pcre2_match_data *match = s->re->match;
    const PCRE2_SIZE *span = pcre2_get_ovector_pointer(match);
    *out_from = *out_to = 0;
    if (group < 0 || (u32)group >= pcre2_get_ovector_count(match)) return false;
    span += (isize)group * 2;
    if (span[0] == PCRE2_UNSET) return false;
    *out_from = s->begin + (isize)span[0];
    *out_to = s->begin + (isize)span[1];
    // "\K" inside a look-around can put the start after the end.
    if (*out_from > *out_to) *out_from = *out_to;
    return true;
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

bool regex_is_literal(Str pattern) {
    static const char META[] = "\\^$.|?*+()[{";
    isize i;
    for (i = 0; i < pattern.len; i++) {
        if (pattern.ptr[i] != 0 && strchr(META, (int)pattern.ptr[i])) return false;
    }
    return true;
}

Status regex_from_lua_pattern(StrBuf *out, Str pattern) {
    static const char LETTERS[] = "acdglpsuwx";
    static const char *const CLASSES[] = {"alpha", "cntrl", "digit", "graph", "lower",
                                          "punct", "space", "upper", "alnum", "xdigit"};
    isize i = 0;

    while (i < pattern.len) {
        u8 c = pattern.ptr[i];
        if (c == '^' && i == 0) {
            TRY(strbuf_append(out, S("\\A")));
            i++;
            continue;
        }
        if (c == '$' && i == pattern.len - 1) return strbuf_append(out, S("\\z"));
        if (c == '(' || c == ')') {
            TRY(strbuf_append_byte(out, c));
            i++;
            continue;
        }
        if (c == '[') {
            bool first = true;
            TRY(strbuf_append_byte(out, '['));
            i++;
            if (i < pattern.len && pattern.ptr[i] == '^') {
                TRY(strbuf_append_byte(out, '^'));
                i++;
            }
            for (;; i++, first = false) {
                const char *class;
                if (i >= pattern.len) return CX_ERR_INVALID_ARG;
                c = pattern.ptr[i];
                if (c == ']' && !first) break;
                if (c != '%') {
                    if (strchr("\\[]^", (int)c)) TRY(strbuf_append_byte(out, '\\'));
                    TRY(strbuf_append_byte(out, c));
                    continue;
                }
                if (++i >= pattern.len) return CX_ERR_INVALID_ARG;
                c = pattern.ptr[i];
                class = strchr(LETTERS, (int)str_ascii_lower(c));
                if (c != 0 && class) {
                    TRY(strbuf_appendf(out, "[:%s%s:]", c == str_ascii_lower(c) ? "" : "^",
                                       CLASSES[class - LETTERS]));
                } else {
                    TRY(regex_escape(out, (Str){&pattern.ptr[i], 1}));
                }
            }
            TRY(strbuf_append_byte(out, ']'));
            i++;
        } else if (c == '%') {
            const char *class;
            if (++i >= pattern.len) return CX_ERR_INVALID_ARG;
            c = pattern.ptr[i];
            class = strchr(LETTERS, (int)str_ascii_lower(c));
            if (c == 'b' || c == 'f') return CX_ERR_UNSUPPORTED;
            if (c != 0 && class) {
                TRY(strbuf_appendf(out, "[[:%s%s:]]", c == str_ascii_lower(c) ? "" : "^",
                                   CLASSES[class - LETTERS]));
            } else if (c >= '1' && c <= '9') {
                TRY(strbuf_appendf(out, "\\%c", (char)c));
            } else {
                TRY(regex_escape(out, (Str){&pattern.ptr[i], 1}));
            }
            i++;
        } else if (c == '.') {
            TRY(strbuf_append(out, S("(?s:.)")));
            i++;
        } else {
            TRY(regex_escape(out, (Str){&pattern.ptr[i], 1}));
            i++;
        }
        // What may follow one character, or one class of them, to repeat it.
        if (i < pattern.len && pattern.ptr[i] == '-') {
            TRY(strbuf_append(out, S("*?")));
            i++;
        } else if (i < pattern.len && strchr("*+?", (int)pattern.ptr[i])) {
            TRY(strbuf_append_byte(out, pattern.ptr[i]));
            i++;
        }
    }
    return CX_OK;
}
