#include "core/motion.h"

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
// Within the line
// ---------------------------------------------------------------------------

isize motion_line_start(Rope r, isize pos) {
    return text_line_start(r, pos);
}

isize motion_line_end(Rope r, isize pos) {
    return text_line_end(r, pos);
}

isize motion_first_nonblank(Rope r, isize pos) {
    isize at = text_line_start(r, pos);
    isize end = text_line_end(r, pos);
    while (at < end) {
        u8 c = rope_byte_at(r, at);
        if (c != ' ' && c != '\t') break;
        at++;
    }
    return at;
}

// ---------------------------------------------------------------------------
// Between lines
// ---------------------------------------------------------------------------

static isize move_lines(Rope r, isize pos, isize delta, i32 tab_width, isize *goal_column) {
    isize line = rope_byte_to_line(r, pos);
    isize target = line + delta;
    if (*goal_column < 0) *goal_column = text_column_at(r, pos, tab_width);
    if (target < 0) target = 0;
    if (target > r.newlines) target = r.newlines;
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

// What kind of thing a word motion sees at a code point: WORD_BLANK for
// spaces and tabs, WORD_BREAK for line breaks, otherwise a value shared by
// characters that belong to the same kind of word.
enum { WORD_BREAK = -1, WORD_BLANK = 0 };

static int word_kind(u32 codepoint, bool big) {
    switch (text_char_class(codepoint)) {
    case CHAR_EOL: return WORD_BREAK;
    case CHAR_SPACE: return WORD_BLANK;
    case CHAR_WORD: return 1;
    case CHAR_PUNCT: return big ? 1 : 2;
    }
    return 0;
}

static int kind_at(Rope r, isize pos, bool big) {
    return word_kind(text_codepoint_at(r, pos).codepoint, big);
}

static int kind_before(Rope r, isize pos, bool big) {
    return kind_at(r, text_prev_codepoint(r, pos), big);
}

// Forwards over code points while they are of `kind`.
static isize skip_forward(Rope r, isize pos, bool big, int kind) {
    while (pos < r.len) {
        Utf8Decoded d = text_codepoint_at(r, pos);
        if (word_kind(d.codepoint, big) != kind) break;
        pos += d.len;
    }
    return pos;
}

// Backwards over code points while they are of `kind`.
static isize skip_backward(Rope r, isize pos, bool big, int kind) {
    while (pos > 0) {
        isize prev = text_prev_codepoint(r, pos);
        if (kind_at(r, prev, big) != kind) break;
        pos = prev;
    }
    return pos;
}

isize motion_skip_line_breaks(Rope r, isize pos, bool forward) {
    return forward ? skip_forward(r, pos, false, WORD_BREAK)
                   : skip_backward(r, pos, false, WORD_BREAK);
}

isize motion_next_word_start(Rope r, isize pos, bool big) {
    int kind;
    pos = motion_skip_line_breaks(r, pos, true);
    if (pos >= r.len) return r.len;
    // Leave the word the cursor is in, then cross the space after it; the
    // end of the line stops either.
    kind = kind_at(r, pos, big);
    if (kind != WORD_BLANK) pos = skip_forward(r, pos, big, kind);
    return skip_forward(r, pos, big, WORD_BLANK);
}

isize motion_prev_word_start(Rope r, isize pos, bool big) {
    pos = motion_skip_line_breaks(r, pos, false);
    if (pos <= 0) return 0;
    // Cross any space behind the cursor, then go to the start of the word
    // that is found there, if the start of the line does not come first.
    pos = skip_backward(r, pos, big, WORD_BLANK);
    if (pos == 0 || kind_before(r, pos, big) == WORD_BREAK) return pos;
    return skip_backward(r, pos, big, kind_before(r, pos, big));
}

isize motion_next_word_end(Rope r, isize pos, bool big) {
    pos = motion_skip_line_breaks(r, pos, true);
    if (pos >= r.len) return r.len;
    // Cross any space ahead of the cursor, then go to the end of the word
    // that is found there, if the end of the line does not come first.
    pos = skip_forward(r, pos, big, WORD_BLANK);
    if (pos >= r.len || kind_at(r, pos, big) == WORD_BREAK) return pos;
    return skip_forward(r, pos, big, kind_at(r, pos, big));
}
