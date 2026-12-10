#include "core/motion.h"

#include "core/num.h"
#include "core/text.h"

// ---------------------------------------------------------------------------
// Characters
// ---------------------------------------------------------------------------

isize motion_right(Rope r, isize pos, isize count) {
    while (count-- > 0 && pos < r.len) pos = text_next_grapheme(r, pos);
    return pos;
}

isize motion_left(Rope r, isize pos, isize count) {
    while (count-- > 0 && pos > 0) pos = text_prev_grapheme(r, pos);
    return pos;
}

// ---------------------------------------------------------------------------
// Between lines
// ---------------------------------------------------------------------------

static isize move_lines(Rope r, isize pos, isize delta, i32 tab_width, isize *goal_column) {
    isize line = rope_byte_to_line(r, pos);
    isize target = line + delta;
    if (*goal_column < 0) *goal_column = text_column_at(r, pos, tab_width);
    target = num_clamp(target, 0, r.newlines);
    if (target == line) return pos;
    return text_at_column(r, rope_line_to_byte(r, target), *goal_column, tab_width);
}

isize motion_down(Rope r, isize pos, isize count, i32 tab_width, isize *goal_column) {
    return count > 0 ? move_lines(r, pos, count, tab_width, goal_column) : pos;
}

isize motion_up(Rope r, isize pos, isize count, i32 tab_width, isize *goal_column) {
    return count > 0 ? move_lines(r, pos, -count, tab_width, goal_column) : pos;
}

// ---------------------------------------------------------------------------
// Words
// ---------------------------------------------------------------------------

static int kind_at(Rope r, isize pos, bool big) {
    return text_word_kind(text_codepoint_at(r, pos).codepoint, big);
}

static int kind_before(Rope r, isize pos, bool big) {
    return kind_at(r, text_prev_codepoint(r, pos), big);
}

// Forwards over code points while they are of `kind`.
isize motion_skip_forward(Rope r, isize pos, bool big, int kind) {
    while (pos < r.len) {
        Utf8Decoded d = text_codepoint_at(r, pos);
        if (text_word_kind(d.codepoint, big) != kind) break;
        pos += d.len;
    }
    return pos;
}

// Backwards over code points while they are of `kind`.
isize motion_skip_backward(Rope r, isize pos, bool big, int kind) {
    while (pos > 0) {
        isize prev = text_prev_codepoint(r, pos);
        if (kind_at(r, prev, big) != kind) break;
        pos = prev;
    }
    return pos;
}

isize motion_skip_line_breaks(Rope r, isize pos, bool forward) {
    return forward ? motion_skip_forward(r, pos, false, TEXT_WORD_BREAK)
                   : motion_skip_backward(r, pos, false, TEXT_WORD_BREAK);
}

isize motion_next_word_start(Rope r, isize pos, bool big) {
    int kind;
    pos = motion_skip_line_breaks(r, pos, true);
    if (pos >= r.len) return r.len;
    // Leave the word the cursor is in, then cross the space after it; the
    // end of the line stops either.
    kind = kind_at(r, pos, big);
    if (kind != TEXT_WORD_BLANK) pos = motion_skip_forward(r, pos, big, kind);
    return motion_skip_forward(r, pos, big, TEXT_WORD_BLANK);
}

isize motion_prev_word_start(Rope r, isize pos, bool big) {
    pos = motion_skip_line_breaks(r, pos, false);
    if (pos <= 0) return 0;
    // Cross any space behind the cursor, then go to the start of the word
    // that is found there, if the start of the line does not come first.
    pos = motion_skip_backward(r, pos, big, TEXT_WORD_BLANK);
    if (pos == 0 || kind_before(r, pos, big) == TEXT_WORD_BREAK) return pos;
    return motion_skip_backward(r, pos, big, kind_before(r, pos, big));
}

isize motion_next_word_end(Rope r, isize pos, bool big) {
    pos = motion_skip_line_breaks(r, pos, true);
    if (pos >= r.len) return r.len;
    // Cross any space ahead of the cursor, then go to the end of the word
    // that is found there, if the end of the line does not come first.
    pos = motion_skip_forward(r, pos, big, TEXT_WORD_BLANK);
    if (pos >= r.len || kind_at(r, pos, big) == TEXT_WORD_BREAK) return pos;
    return motion_skip_forward(r, pos, big, kind_at(r, pos, big));
}

isize motion_word_starts(Rope r, isize from, isize to, bool big, isize *out, isize cap) {
    isize pos = from, count = 0;
    int prev = from > 0 ? kind_before(r, from, big) : TEXT_WORD_BLANK;
    while (pos < to && pos < r.len && count < cap) {
        int kind = kind_at(r, pos, big);
        if (kind > TEXT_WORD_BLANK && kind != prev) out[count++] = pos;
        prev = kind;
        pos = text_next_grapheme(r, pos);
    }
    return count;
}

isize motion_word_end(Rope r, isize pos, bool big) {
    return motion_skip_forward(r, pos, big, kind_at(r, pos, big));
}

// ---------------------------------------------------------------------------
// Paragraphs
// ---------------------------------------------------------------------------

isize motion_next_paragraph(Rope r, isize pos, isize count) {
    pos = text_line_start(r, pos);
    while (count-- > 0 && pos < r.len) {
        while (pos < r.len && !text_line_is_blank(r, pos)) pos = text_next_line_start(r, pos);
        while (pos < r.len && text_line_is_blank(r, pos)) pos = text_next_line_start(r, pos);
    }
    return pos;
}

isize motion_prev_paragraph(Rope r, isize pos, isize count) {
    while (count-- > 0 && pos > 0) {
        isize line = text_line_start(r, pos);
        // From a line start, the search begins on the line above.
        if (line == pos) line = text_line_start(r, pos - 1);
        while (line > 0 && text_line_is_blank(r, line)) line = text_line_start(r, line - 1);
        while (line > 0 && !text_line_is_blank(r, line - 1)) line = text_line_start(r, line - 1);
        pos = line;
    }
    return pos;
}
