#include "core/text.h"

#include <utf8proc.h>

#include "core/grapheme.h"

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

isize text_line_end(Rope r, isize at) {
    isize line = rope_byte_to_line(r, at);
    isize end;
    if (line >= r.newlines) return r.len; // the last line has no line break
    end = rope_line_to_byte(r, line + 1) - 1; // the '\n'
    if (end > 0 && end > rope_line_to_byte(r, line) && rope_byte_at(r, end - 1) == '\r') end--;
    return end;
}

// ---------------------------------------------------------------------------
// Display columns
// ---------------------------------------------------------------------------

isize text_cluster_columns(Rope r, isize from, isize to, isize column, i32 tab_width) {
    if (to - from == 1 && rope_byte_at(r, from) == TAB_BYTE) {
        return tab_width > 0 ? tab_width - column % tab_width : 1;
    }
    // The width is settled by the first few code points, so a prefix is
    // enough for a cluster too long for the buffer.
    u8 buf[64];
    return grapheme_width(text_slice(r, from, to, buf, (isize)sizeof buf));
}

isize text_column_at(Rope r, isize at, i32 tab_width) {
    isize pos = text_line_start(r, at), column = 0;
    while (pos < at) {
        isize next = text_next_grapheme(r, pos);
        if (next > at) break; // `at` is inside a cluster
        column += text_cluster_columns(r, pos, next, column, tab_width);
        pos = next;
    }
    return column;
}

isize text_at_column(Rope r, isize line_start, isize column, i32 tab_width) {
    isize end = text_line_end(r, line_start);
    isize pos = line_start, col = 0;
    while (pos < end) {
        isize next = text_next_grapheme(r, pos);
        isize width;
        if (next > end) next = end;
        width = text_cluster_columns(r, pos, next, col, tab_width);
        if (col + width > column) break; // the target lies in or before this cluster
        col += width;
        pos = next;
    }
    return pos;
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

u32 text_to_upper(u32 codepoint) {
    if (codepoint < 0x80) return codepoint >= 'a' && codepoint <= 'z' ? codepoint - 32 : codepoint;
    return (u32)utf8proc_toupper((utf8proc_int32_t)codepoint);
}

u32 text_to_lower(u32 codepoint) {
    if (codepoint < 0x80) return codepoint >= 'A' && codepoint <= 'Z' ? codepoint + 32 : codepoint;
    return (u32)utf8proc_tolower((utf8proc_int32_t)codepoint);
}
