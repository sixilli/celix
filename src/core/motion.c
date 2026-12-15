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

static isize move_lines(Rope r, isize pos, isize delta, TextColumns cols, isize *goal_column) {
    isize line = rope_byte_to_line(r, pos);
    isize target = line + delta;
    if (*goal_column < 0) *goal_column = text_column_at(r, pos, cols);
    target = num_clamp(target, 0, r.newlines);
    if (target == line) return pos;
    return text_at_column(r, rope_line_to_byte(r, target), *goal_column, cols);
}

isize motion_down(Rope r, isize pos, isize count, TextColumns cols, isize *goal_column) {
    return count > 0 ? move_lines(r, pos, count, cols, goal_column) : pos;
}

isize motion_up(Rope r, isize pos, isize count, TextColumns cols, isize *goal_column) {
    return count > 0 ? move_lines(r, pos, -count, cols, goal_column) : pos;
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
// Sub-words
// ---------------------------------------------------------------------------

// What a sub-word motion sees at a code point. Blanks and underscores are
// the gaps between parts.
enum {
    SW_BREAK = TEXT_WORD_BREAK,
    SW_GAP = TEXT_WORD_BLANK,
    SW_LOWER = 1,
    SW_UPPER = 2,
    SW_DIGIT = 3,
    SW_PUNCT = 4
};

static int subword_kind_of(u32 codepoint) {
    switch (text_char_class(codepoint)) {
    case CHAR_EOL: return SW_BREAK;
    case CHAR_SPACE: return SW_GAP;
    case CHAR_PUNCT: return SW_PUNCT;
    case CHAR_WORD: break;
    }
    if (codepoint == '_') return SW_GAP;
    if (codepoint >= '0' && codepoint <= '9') return SW_DIGIT;
    return text_to_lower(codepoint) != codepoint ? SW_UPPER : SW_LOWER;
}

static int subword_at(Rope r, isize pos) {
    return subword_kind_of(text_codepoint_at(r, pos).codepoint);
}

static int subword_before(Rope r, isize pos) {
    return subword_at(r, text_prev_codepoint(r, pos));
}

// `pos` moved over code points of `kind`, forwards or backwards.
static isize subword_skip(Rope r, isize pos, int kind, bool forward) {
    if (forward) {
        while (pos < r.len && subword_at(r, pos) == kind) pos += text_codepoint_at(r, pos).len;
    } else {
        while (pos > 0 && subword_before(r, pos) == kind) pos = text_prev_codepoint(r, pos);
    }
    return pos;
}

// The end of the part that starts at `pos`: a run of one kind, where a run
// of capitals followed by a small letter leaves its last capital to start
// the next part (HTTPServer is HTTP and Server), and a single capital
// takes the small letters after it.
static isize subword_part_end(Rope r, isize pos) {
    int kind = subword_at(r, pos);
    isize end = subword_skip(r, pos, kind, true);
    if (kind != SW_UPPER || end >= r.len || subword_at(r, end) != SW_LOWER) return end;
    if (text_prev_codepoint(r, end) > pos) return text_prev_codepoint(r, end);
    return subword_skip(r, end, SW_LOWER, true);
}

// The start of the part that ends at `pos`, as subword_part_end divides.
static isize subword_part_start(Rope r, isize pos) {
    int kind = subword_before(r, pos);
    isize start = subword_skip(r, pos, kind, false);
    if (kind == SW_LOWER && start > 0 && subword_before(r, start) == SW_UPPER) {
        start = text_prev_codepoint(r, start);
    }
    return start;
}

isize motion_next_subword_start(Rope r, isize pos) {
    pos = motion_skip_line_breaks(r, pos, true);
    if (pos >= r.len) return r.len;
    if (subword_at(r, pos) != SW_GAP) pos = subword_part_end(r, pos);
    return subword_skip(r, pos, SW_GAP, true);
}

isize motion_prev_subword_start(Rope r, isize pos) {
    pos = motion_skip_line_breaks(r, pos, false);
    if (pos <= 0) return 0;
    pos = subword_skip(r, pos, SW_GAP, false);
    if (pos == 0 || subword_before(r, pos) == SW_BREAK) return pos;
    return subword_part_start(r, pos);
}

isize motion_next_subword_end(Rope r, isize pos) {
    pos = motion_skip_line_breaks(r, pos, true);
    if (pos >= r.len) return r.len;
    pos = subword_skip(r, pos, SW_GAP, true);
    if (pos >= r.len || subword_at(r, pos) == SW_BREAK) return pos;
    return subword_part_end(r, pos);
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
