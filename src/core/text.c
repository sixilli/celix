#include "core/text.h"

#include <utf8proc.h>

#include "core/grapheme.h"
#include "core/hash.h"
#include "core/num.h"
#include "core/strbuf.h"

#define TEXT_WINDOW_FIRST 64
#define TAB_BYTE 0x09

// ---------------------------------------------------------------------------
// Code points
// ---------------------------------------------------------------------------

Utf8Decoded text_codepoint_at(Rope r, isize at) {
    isize chunk_start;
    Str chunk = rope_chunk_at(r, at, &chunk_start);
    return utf8_decode(chunk, at - chunk_start);
}

isize text_prev_codepoint(Rope r, isize at) {
    isize start = at - 1, steps;
    ASSERT(at > 0 && at <= r.len);
    for (steps = 0; steps < UTF8_MAX_BYTES - 1 && start > 0; steps++) {
        if (!utf8_is_continuation(rope_byte_at(r, start))) break;
        start--;
    }
    // If what starts there does not reach `at`, the bytes are ill-formed
    // and the byte before `at` stands alone.
    return start + text_codepoint_at(r, start).len == at ? start : at - 1;
}

// ---------------------------------------------------------------------------
// Grapheme clusters
// ---------------------------------------------------------------------------

// Shortens `s` so that it does not end part-way through a code point.
static Str trim_partial_codepoint(Str s) {
    isize start = s.len, steps;
    for (steps = 0; steps < UTF8_MAX_BYTES && start > 0; steps++) {
        start--;
        if (!utf8_is_continuation(s.ptr[start])) {
            Utf8Decoded d = utf8_decode(s, start);
            // Ill-formed and running into the end: it may be the first
            // bytes of a code point that continues past `s`.
            if (!d.valid && start + d.len == s.len && start > 0) s.len = start;
            break;
        }
    }
    return s;
}

isize text_next_grapheme(Rope r, isize at) {
    u8 buf[TEXT_CLUSTER_MAX];
    isize chunk_start, window, end;
    Str chunk, rest;

    ASSERT(at >= 0 && at <= r.len);
    if (at >= r.len) return r.len;

    // Usually the cluster ends inside the chunk it starts in.
    chunk = rope_chunk_at(r, at, &chunk_start);
    rest = (Str){chunk.ptr + (at - chunk_start), chunk.len - (at - chunk_start)};
    end = grapheme_next(rest, 0);
    if (end < rest.len || at + rest.len == r.len) return at + end;

    // It reached the end of the chunk and may continue into the next. Copy
    // out a window that spans chunks, widening until the cluster ends
    // inside it.
    for (window = TEXT_WINDOW_FIRST;; window *= 4) {
        isize avail = r.len - at < window ? r.len - at : window;
        Str text;
        if (avail > TEXT_CLUSTER_MAX) avail = TEXT_CLUSTER_MAX;
        rope_copy(r, at, at + avail, buf);
        text = (Str){buf, avail};
        if (at + avail < r.len) text = trim_partial_codepoint(text);
        end = grapheme_next(text, 0);
        if (end < text.len || at + text.len == r.len || avail == TEXT_CLUSTER_MAX) return at + end;
    }
}

isize text_cluster_start(Rope r, isize at) {
    isize steps;
    ASSERT(at >= 0);
    if (at >= r.len) return r.len;
    // Back to the start of the code point, then of the cluster it is in.
    for (steps = 0; steps < UTF8_MAX_BYTES - 1 && at > 0; steps++) {
        if (!utf8_is_continuation(rope_byte_at(r, at))) break;
        at--;
    }
    return text_prev_grapheme(r, text_next_grapheme(r, at));
}

isize text_prev_grapheme(Rope r, isize at) {
    u8 buf[TEXT_CLUSTER_MAX];
    isize chunk_start, window, start;
    bool certain;
    Str chunk, before;

    ASSERT(at >= 0 && at <= r.len);
    if (at <= 0) return 0;

    // Usually the cluster starts inside the chunk it ends in.
    chunk = rope_chunk_at(r, at - 1, &chunk_start);
    before = (Str){chunk.ptr, at - chunk_start};
    start = grapheme_prev_checked(before, before.len, &certain);
    if (certain || chunk_start == 0) return chunk_start + start;

    for (window = TEXT_WINDOW_FIRST;; window *= 4) {
        isize from = at > window ? at - window : 0;
        Str text;
        if (at - from > TEXT_CLUSTER_MAX) from = at - TEXT_CLUSTER_MAX;
        // Begin the window on a code point.
        while (from > 0 && from < at && utf8_is_continuation(rope_byte_at(r, from))) from++;
        rope_copy(r, from, at, buf);
        text = (Str){buf, at - from};
        start = grapheme_prev_checked(text, text.len, &certain);
        if (certain || from == 0 || window >= TEXT_CLUSTER_MAX) return from + start;
    }
}

Str text_slice(Rope r, isize from, isize to, u8 *buf, isize cap) {
    isize chunk_start, len = to - from;
    Str chunk;

    ASSERT(from >= 0 && from <= to && to <= r.len);
    if (len == 0) return (Str){0};
    chunk = rope_chunk_at(r, from, &chunk_start);
    if (to - chunk_start <= chunk.len) return (Str){chunk.ptr + (from - chunk_start), len};
    if (len <= cap) {
        rope_copy(r, from, to, buf);
        return (Str){buf, len};
    }
    rope_copy(r, from, from + cap, buf);
    return trim_partial_codepoint((Str){buf, cap});
}

// ---------------------------------------------------------------------------
// Lines
// ---------------------------------------------------------------------------

isize text_line_start(Rope r, isize at) {
    return rope_line_to_byte(r, rope_byte_to_line(r, at));
}

isize text_next_line_start(Rope r, isize at) {
    return rope_line_to_byte(r, rope_byte_to_line(r, at) + 1);
}

isize text_last_line_start(Rope r) {
    isize start = rope_line_to_byte(r, r.newlines);
    return start == r.len && start > 0 ? text_line_start(r, start - 1) : start;
}

isize text_line_end(Rope r, isize at) {
    isize line = rope_byte_to_line(r, at);
    isize end;
    if (line >= r.newlines) return r.len; // the last line has no line break
    end = rope_line_to_byte(r, line + 1) - 1; // the '\n'
    if (end > 0 && end > rope_line_to_byte(r, line) && rope_byte_at(r, end - 1) == '\r') end--;
    return end;
}

isize text_indent_end(Rope r, isize at) {
    isize end = text_line_end(r, at);
    at = text_line_start(r, at);
    while (at < end) {
        u8 c = rope_byte_at(r, at);
        if (c != ' ' && c != TAB_BYTE) break;
        at++;
    }
    return at;
}

isize text_trailing_start(Rope r, isize at) {
    isize start = text_line_start(r, at), end = text_line_end(r, at);
    while (end > start) {
        isize chunk_start;
        Str chunk = rope_chunk_at(r, end - 1, &chunk_start);
        isize stop = num_max(chunk_start, start);
        while (end > stop) {
            u8 c = chunk.ptr[end - 1 - chunk_start];
            if (c != ' ' && c != TAB_BYTE) return end;
            end--;
        }
    }
    return start;
}

bool text_detect_indent(Rope r, i32 *out_indent) {
    isize votes[TEXT_INDENT_DETECT_MAX + 1] = {0};
    isize tab_lines = 0, space_lines = 0, prev = 0, line, lines = rope_line_count(r);
    i32 best = 0, width;
    *out_indent = 0;
    if (lines > TEXT_INDENT_SAMPLE_LINES) lines = TEXT_INDENT_SAMPLE_LINES;
    for (line = 0; line < lines; line++) {
        isize start = rope_line_to_byte(r, line), first = text_indent_end(r, start), spaces = 0;
        if (first == text_line_end(r, start) || rope_byte_at(r, first) == '*') continue;
        if (rope_byte_at(r, start) == TAB_BYTE) {
            tab_lines++;
            continue;
        }
        while (start + spaces < first && rope_byte_at(r, start + spaces) == ' ') spaces++;
        if (start + spaces < first) continue;
        if (spaces > 0) space_lines++;
        if (spaces > prev && spaces - prev <= TEXT_INDENT_DETECT_MAX) votes[spaces - prev]++;
        prev = spaces;
    }
    if (tab_lines > space_lines) return true;
    for (width = 1; width <= TEXT_INDENT_DETECT_MAX; width++) {
        if (votes[width] > votes[best]) best = width;
    }
    *out_indent = best;
    return best > 0;
}

bool text_line_is_blank(Rope r, isize at) {
    isize end = text_line_end(r, at);
    at = text_line_start(r, at);
    while (at < end) {
        Utf8Decoded d = text_codepoint_at(r, at);
        if (text_char_class(d.codepoint) != CHAR_SPACE) return false;
        at += d.len;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Display columns
// ---------------------------------------------------------------------------

isize text_cluster_columns(Rope r, isize from, isize to, isize column, TextColumns cols) {
    u8 buf[64];
    if (to - from == 1 && rope_byte_at(r, from) == TAB_BYTE) {
        return cols.tab_width > 0 ? cols.tab_width - column % cols.tab_width : 1;
    }
    // The width is settled by the first few code points, so a prefix is
    // enough for a cluster too long for the buffer.
    return num_max(
        grapheme_width(text_slice(r, from, to, buf, (isize)sizeof buf), cols.ambiguous_wide), 1);
}

bool text_is_binary(Rope r) {
    RopeIter it;
    Str chunk;
    isize start;
    rope_iter_init(&it, r, 0);
    while (rope_iter_next(&it, &chunk, &start) && start < TEXT_BINARY_SAMPLE) {
        isize len = num_min(chunk.len, TEXT_BINARY_SAMPLE - start);
        if (memchr(chunk.ptr, 0, (usize)len)) return true;
    }
    return false;
}

bool text_is_utf8(Rope r) {
    RopeIter it;
    Str chunk;
    isize start;
    rope_iter_init(&it, r, 0);
    while (rope_iter_next(&it, &chunk, &start)) {
        if (!utf8_is_valid(chunk)) return false;
    }
    return true;
}

u64 text_hash(Rope r) {
    Hash h = hash_start();
    RopeIter it;
    Str chunk;
    isize start;
    rope_iter_init(&it, r, 0);
    while (rope_iter_next(&it, &chunk, &start)) hash_add(&h, chunk);
    return hash_end(&h);
}

TextLineEnding text_detect_line_ending(Rope r, TextLineEnding none) {
    isize line_feed;
    if (r.newlines == 0) return none;
    line_feed = rope_line_to_byte(r, 1) - 1;
    return line_feed > 0 && rope_byte_at(r, line_feed - 1) == '\r' ? TEXT_LINE_ENDING_CRLF
                                                                   : TEXT_LINE_ENDING_LF;
}

Str text_line_ending_str(TextLineEnding ending) {
    return ending == TEXT_LINE_ENDING_CRLF ? S("\r\n") : S("\n");
}

Status text_convert_line_breaks(Arena *a, Str s, TextLineEnding ending, Str *out) {
    Str eol = text_line_ending_str(ending);
    StrBuf buf;
    isize at = 0, i;
    *out = s;
    for (i = 0; i < s.len; i++) {
        bool before_lf = i + 1 < s.len && s.ptr[i + 1] == '\n';
        bool after_cr = i > 0 && s.ptr[i - 1] == '\r';
        if (s.ptr[i] == '\r' && (!before_lf || ending == TEXT_LINE_ENDING_LF)) break;
        if (s.ptr[i] == '\n' && !after_cr && ending == TEXT_LINE_ENDING_CRLF) break;
    }
    if (i == s.len) return CX_OK;
    *out = (Str){0};
    strbuf_init(&buf, a);
    while (at < s.len) {
        isize end = at;
        while (end < s.len && s.ptr[end] != '\r' && s.ptr[end] != '\n') end++;
        TRY(strbuf_append(&buf, (Str){s.ptr + at, end - at}));
        if (end == s.len) break;
        TRY(strbuf_append(&buf, eol));
        at = end + (s.ptr[end] == '\r' && end + 1 < s.len && s.ptr[end + 1] == '\n' ? 2 : 1);
    }
    *out = strbuf_str(&buf);
    return CX_OK;
}

Status text_tidy_changes(Arena *a, Rope r, bool trim, bool final_newline, Str eol,
                         ChangeSet *out) {
    ChangeSet cs = {0};
    isize at = 0, kept = 0, tail = r.len;
    *out = (ChangeSet){0};
    while (trim && at < r.len) {
        isize start = text_trailing_start(r, at), end = text_line_end(r, at);
        if (start < end) {
            TRY(changeset_retain(a, &cs, start - kept));
            TRY(changeset_delete(a, &cs, end - start));
            kept = end;
            if (end == r.len) tail = start;
        }
        at = text_next_line_start(r, at);
    }
    TRY(changeset_retain(a, &cs, r.len - kept));
    if (final_newline && tail > 0 && rope_byte_at(r, tail - 1) != '\n') {
        TRY(changeset_insert(a, &cs, eol));
    }
    *out = cs;
    return CX_OK;
}

isize text_column_walk(Rope r, isize pos, isize stop, isize target, TextColumns cols,
                       isize *io_column) {
    TextWalk w = text_walk(r);
    isize column = *io_column;
    while (pos < stop) {
        isize width, next = text_step(&w, pos, column, cols, &width);
        if (next > stop || column + width > target) break;
        column += width;
        pos = next;
    }
    *io_column = column;
    return pos;
}

isize text_column_at(Rope r, isize at, TextColumns cols) {
    isize column = 0;
    text_column_walk(r, text_line_start(r, at), at, PTRDIFF_MAX, cols, &column);
    return column;
}

isize text_at_column(Rope r, isize line_start, isize column, TextColumns cols) {
    isize col = 0;
    return text_column_walk(r, line_start, text_line_end(r, line_start), column, cols, &col);
}

// ---------------------------------------------------------------------------
// Character classes
// ---------------------------------------------------------------------------

int text_word_kind(u32 codepoint, bool big) {
    switch (text_char_class(codepoint)) {
    case CHAR_EOL: return TEXT_WORD_BREAK;
    case CHAR_SPACE: return TEXT_WORD_BLANK;
    case CHAR_WORD: return 1;
    case CHAR_PUNCT: return big ? 1 : 2;
    }
    return 0;
}

CharClass text_char_class(u32 codepoint) {
    utf8proc_category_t cat;
    if (codepoint == '\n' || codepoint == '\r') return CHAR_EOL;
    if (codepoint == ' ' || codepoint == '\t') return CHAR_SPACE;
    if (codepoint < 0x80) {
        bool word = (codepoint >= '0' && codepoint <= '9') || (codepoint >= 'A' && codepoint <= 'Z') ||
                    (codepoint >= 'a' && codepoint <= 'z') || codepoint == '_';
        return word ? CHAR_WORD : CHAR_PUNCT;
    }
    cat = utf8proc_category((utf8proc_int32_t)codepoint);
    // Letters, marks, numbers and connector punctuation.
    if (cat == UTF8PROC_CATEGORY_LU || cat == UTF8PROC_CATEGORY_LL || cat == UTF8PROC_CATEGORY_LT ||
        cat == UTF8PROC_CATEGORY_LM || cat == UTF8PROC_CATEGORY_LO || cat == UTF8PROC_CATEGORY_MN ||
        cat == UTF8PROC_CATEGORY_MC || cat == UTF8PROC_CATEGORY_ME || cat == UTF8PROC_CATEGORY_ND ||
        cat == UTF8PROC_CATEGORY_NL || cat == UTF8PROC_CATEGORY_NO || cat == UTF8PROC_CATEGORY_PC) {
        return CHAR_WORD;
    }
    if (cat == UTF8PROC_CATEGORY_ZS) return CHAR_SPACE;
    if (cat == UTF8PROC_CATEGORY_ZL || cat == UTF8PROC_CATEGORY_ZP) return CHAR_EOL;
    return CHAR_PUNCT;
}

isize text_word_start(Rope r, isize at) {
    while (at > 0) {
        isize prev = text_prev_codepoint(r, at);
        if (text_char_class(text_codepoint_at(r, prev).codepoint) != CHAR_WORD) break;
        at = prev;
    }
    return at;
}

u32 text_to_upper(u32 codepoint) {
    if (codepoint < 0x80) return codepoint >= 'a' && codepoint <= 'z' ? codepoint - 32 : codepoint;
    return (u32)utf8proc_toupper((utf8proc_int32_t)codepoint);
}

u32 text_to_lower(u32 codepoint) {
    if (codepoint < 0x80) return codepoint >= 'A' && codepoint <= 'Z' ? codepoint + 32 : codepoint;
    return (u32)utf8proc_tolower((utf8proc_int32_t)codepoint);
}
