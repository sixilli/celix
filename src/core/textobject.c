#include "core/textobject.h"

#include "core/motion.h"
#include "core/num.h"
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

// A quote and its partner on the line that holds [from, to), within [lo, hi).
static bool quote_pair(Rope r, isize lo, isize hi, isize from, isize to, u8 quote, isize *out_open,
                       isize *out_close) {
    isize at = num_max(text_line_start(r, from), lo), end = num_min(text_line_end(r, from), hi);
    isize open = -1;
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

// The innermost brackets around [from, to), within [lo, hi). With `skip`,
// only brackets it answers `literal` for are counted.
static bool bracket_pair(Rope r, isize lo, isize hi, isize from, isize to, u8 open, u8 close,
                         TextObjectSkip skip, const void *user, bool literal, isize *out_open,
                         isize *out_close) {
    // Where to start looking backward for an opening bracket: just before
    // the range, or, if the range starts on one, there.
    isize look = from < hi && rope_byte_at(r, from) == open ? from : from - 1;
    // Outward from the range, a pair at a time, until one is found whose
    // closing bracket is at or beyond the range's end.
    for (;;) {
        isize at, depth = 0, opened = -1, closed = -1;
        // The nearest opening bracket that is not closed again on the way.
        for (at = look; at >= lo && opened < 0; at--) {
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
        for (at = opened; at < hi && closed < 0; at++) {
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

bool textobject_pair_within(Rope r, isize lo, isize hi, isize from, isize to, u32 open, u32 close,
                            TextObjectSkip skip, const void *user, isize *out_open,
                            isize *out_close) {
    static const char OPEN[] = "([{", CLOSE[] = ")]}";
    isize best_open = -1, best_close = -1;
    bool literal;
    usize i;
    *out_open = *out_close = from;
    if (lo < 0 || lo > from || from > to || to > hi || hi > r.len || open > 0x7F || close > 0x7F) {
        return false;
    }
    if (to == from && to < hi) to = from + 1; // a bare position is the character there
    if (open != 0 && open == close) {
        return quote_pair(r, lo, hi, from, to, (u8)open, out_open, out_close);
    }
    literal = skip && from < hi && skip(user, from);
    for (i = 0; i < sizeof OPEN - 1; i++) {
        u32 o = open ? open : (u32)OPEN[i], c = open ? close : (u32)CLOSE[i];
        isize a, b;
        // Whole pairs are compared: the innermost opens last.
        if (bracket_pair(r, lo, hi, from, to, (u8)o, (u8)c, skip, user, literal, &a, &b) &&
            a > best_open) {
            best_open = a;
            best_close = b;
        }
        if (open) break;
    }
    if (best_open < 0) return false;
    *out_open = best_open;
    *out_close = best_close;
    return true;
}

bool textobject_pair(Rope r, isize from, isize to, u32 open, u32 close, bool around,
                     isize *out_from, isize *out_to) {
    isize opened, closed;
    *out_from = from;
    *out_to = to;
    if (!textobject_pair_within(r, 0, r.len, from, to, open, close, NULL, NULL, &opened, &closed)) {
        return false;
    }
    *out_from = around ? opened : opened + 1;
    *out_to = around ? closed + 1 : closed;
    return true;
}

bool textobject_matching_bracket_skipping(Rope r, isize pos, isize from, isize to,
                                          TextObjectSkip skip, const void *user, isize *out) {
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
