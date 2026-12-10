#include "core/textobject.h"

#include "core/motion.h"
#include "core/text.h"

// --- Words -------------------------------------------------------------------------

bool textobject_word(Rope r, isize pos, bool big, bool around, isize *out_from, isize *out_to) {
    isize from, to, blank_to;
    int kind;
    *out_from = *out_to = pos;
    if (pos < 0 || pos >= r.len) return false;
    kind = text_word_kind(text_codepoint_at(r, pos).codepoint, big);
    if (kind == TEXT_WORD_BREAK) return false;
    from = motion_skip_backward(r, pos, big, kind);
    to = motion_skip_forward(r, pos, big, kind);
    if (around && kind != TEXT_WORD_BLANK) {
        // The blanks after it; failing those, the blanks before.
        blank_to = motion_skip_forward(r, to, big, TEXT_WORD_BLANK);
        if (blank_to > to) {
            to = blank_to;
        } else {
            from = motion_skip_backward(r, from, big, TEXT_WORD_BLANK);
        }
    }
    *out_from = from;
    *out_to = to;
    return true;
}

// --- Paragraphs --------------------------------------------------------------------

// Where the run of lines that are all empty, or all not, around the line
// at `line_start` begins and ends: the start of its first line, and the
// start of the line after its last.
static void lines_alike(Rope r, isize line_start, bool empty, isize *out_from, isize *out_to) {
    isize from = line_start, to = line_start;
    while (from > 0) {
        isize before = text_line_start(r, from - 1);
        if (text_line_is_blank(r, before) != empty) break;
        from = before;
    }
    while (to < r.len && text_line_is_blank(r, to) == empty) {
        isize next = text_next_line_start(r, to);
        if (next == to) break;
        to = next;
    }
    *out_from = from;
    *out_to = to;
}

bool textobject_paragraph(Rope r, isize pos, bool around, isize *out_from, isize *out_to) {
    isize line, from, to, more_from, more_to;
    bool empty;
    *out_from = *out_to = pos;
    if (pos < 0 || pos > r.len || r.len == 0) return false;
    line = text_line_start(r, pos);
    // The end of a text that ends with a line break is a line with
    // nothing on it and nothing to select.
    if (line >= r.len) return false;
    empty = text_line_is_blank(r, line);
    lines_alike(r, line, empty, &from, &to);
    if (around && !empty && to < r.len && text_line_is_blank(r, to)) {
        lines_alike(r, to, true, &more_from, &more_to);
        to = more_to;
    }
    *out_from = from;
    *out_to = to;
    return to > from;
}

// --- Pairs -------------------------------------------------------------------------

bool textobject_delimiters(u32 ch, u32 *out_open, u32 *out_close) {
    static const char OPEN[] = "([{<", CLOSE[] = ")]}>";
    usize i;
    *out_open = *out_close = ch;
    for (i = 0; i < sizeof OPEN - 1; i++) {
        if (ch == (u32)OPEN[i] || ch == (u32)CLOSE[i]) {
            *out_open = (u32)OPEN[i];
            *out_close = (u32)CLOSE[i];
            return true;
        }
    }
    return ch == '\'' || ch == '"' || ch == '`';
}

// The delimiters are single bytes, so the text is walked a byte at a time:
// no byte of a longer character is ever equal to one.

// A quote and its partner on the line that holds [from, to).
static bool quote_pair(Rope r, isize from, isize to, u8 quote, isize *out_open, isize *out_close) {
    isize at = text_line_start(r, from), end = text_line_end(r, from), open = -1;
    for (; at < end; at++) {
        if (rope_byte_at(r, at) != quote) continue;
        if (open < 0) {
            open = at;
            continue;
        }
        // A pair, open to here. The range is within it if it lies between
        // the two, or is one of them.
        if (open <= from && to <= at + 1) {
            *out_open = open;
            *out_close = at;
            return true;
        }
        open = -1;
    }
    return false;
}

// The innermost brackets around [from, to). With `skip`, only brackets it
// answers `literal` for are counted.
static bool bracket_pair(Rope r, isize from, isize to, u8 open, u8 close, TextObjectSkip skip,
                         void *user, bool literal, isize *out_open, isize *out_close) {
    // Where to start looking backward for an opening bracket: just before
    // the range, or, if the range starts on one, there.
    isize look = from < r.len && rope_byte_at(r, from) == open ? from : from - 1;
    // Outward from the range, a pair at a time, until one is found whose
    // closing bracket is at or beyond the range's end.
    for (;;) {
        isize at, depth = 0, opened = -1, closed = -1;
        // The nearest opening bracket that is not closed again on the way.
        for (at = look; at >= 0 && opened < 0; at--) {
            u8 b = rope_byte_at(r, at);
            if ((b == open || b == close) && skip && skip(user, at) != literal) continue;
            if (b == close) depth++;
            if (b == open) {
                if (depth == 0) opened = at;
                depth--;
            }
        }
        if (opened < 0) return false;
        // Its partner.
        depth = 0;
        for (at = opened; at < r.len && closed < 0; at++) {
            u8 b = rope_byte_at(r, at);
            if ((b == open || b == close) && skip && skip(user, at) != literal) continue;
            if (b == open) depth++;
            if (b == close && --depth == 0) closed = at;
        }
        if (closed < 0) return false;
        if (closed + 1 >= to) {
            *out_open = opened;
            *out_close = closed;
            return true;
        }
        // That pair ends before the range does: it is beside the range,
        // not around it. Further out, from before it.
        look = opened - 1;
    }
}

// textobject_pair, with brackets counted as textobject_any_pair says.
static bool pair_skipping(Rope r, isize from, isize to, u32 open, u32 close, bool around,
                          TextObjectSkip skip, void *user, isize *out_from, isize *out_to) {
    isize opened = 0, closed = 0;
    bool found, literal;
    *out_from = from;
    *out_to = to;
    if (from < 0 || from > to || to > r.len || open > 0x7F || close > 0x7F) return false;
    literal = skip && from < r.len && skip(user, from);
    if (to == from && to < r.len) to = from + 1; // a bare position is the character there
    found = open == close
                ? quote_pair(r, from, to, (u8)open, &opened, &closed)
                : bracket_pair(r, from, to, (u8)open, (u8)close, skip, user, literal, &opened,
                               &closed);
    if (!found) return false;
    *out_from = around ? opened : opened + 1;
    *out_to = around ? closed + 1 : closed;
    return true;
}

bool textobject_pair(Rope r, isize from, isize to, u32 open, u32 close, bool around,
                     isize *out_from, isize *out_to) {
    return pair_skipping(r, from, to, open, close, around, NULL, NULL, out_from, out_to);
}

bool textobject_any_pair(Rope r, isize from, isize to, bool around, TextObjectSkip skip,
                         void *user, isize *out_from, isize *out_to) {
    static const char OPEN[] = "([{", CLOSE[] = ")]}";
    isize best_from = -1, best_to = 0;
    usize i;
    *out_from = from;
    *out_to = to;
    for (i = 0; i < sizeof OPEN - 1; i++) {
        isize a, b;
        // Whole pairs are compared: the innermost opens last.
        if (!pair_skipping(r, from, to, (u32)OPEN[i], (u32)CLOSE[i], true, skip, user, &a, &b)) {
            continue;
        }
        if (a > best_from) {
            best_from = a;
            best_to = b;
        }
    }
    if (best_from < 0) return false;
    *out_from = around ? best_from : best_from + 1;
    *out_to = around ? best_to : best_to - 1;
    return true;
}

bool textobject_matching_bracket_skipping(Rope r, isize pos, isize from, isize to,
                                          TextObjectSkip skip, void *user, isize *out) {
    u32 open, close;
    isize at, depth = 0;
    u8 here;
    bool literal;
    ASSERT(from >= 0 && to <= r.len);
    *out = pos;
    if (pos < from || pos >= to) return false;
    here = rope_byte_at(r, pos);
    if (!textobject_delimiters(here, &open, &close) || open == close) return false;
    literal = skip && skip(user, pos);
    if (here == open) {
        for (at = pos; at < to; at++) {
            u8 b = rope_byte_at(r, at);
            if ((b != open && b != close) || (skip && skip(user, at) != literal)) continue;
            if (b == open) depth++;
            if (b == close && --depth == 0) break;
        }
        if (at == to) return false;
    } else {
        for (at = pos; at >= from; at--) {
            u8 b = rope_byte_at(r, at);
            if ((b != open && b != close) || (skip && skip(user, at) != literal)) continue;
            if (b == close) depth++;
            if (b == open && --depth == 0) break;
        }
        if (at < from) return false;
    }
    *out = at;
    return true;
}

bool textobject_matching_bracket(Rope r, isize pos, isize from, isize to, isize *out) {
    return textobject_matching_bracket_skipping(r, pos, from, to, NULL, NULL, out);
}

bool textobject_open_before(Rope r, isize pos, isize from, u32 open, u32 close, isize *out) {
    isize at, depth = 0;
    ASSERT(from >= 0 && pos <= r.len);
    *out = pos;
    for (at = pos - 1; at >= from; at--) {
        u8 b = rope_byte_at(r, at);
        if (b == close) depth++;
        if (b == open && depth-- == 0) {
            *out = at;
            return true;
        }
    }
    return false;
}
