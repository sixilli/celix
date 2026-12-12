#include "core/line_edit.h"

#include "core/grapheme.h"
#include "core/text.h"
#include "core/utf8.h"

void line_edit_init(LineEdit *e, u8 *buf, isize cap) {
    *e = (LineEdit){.buf = buf, .cap = cap};
}

void line_edit_clear(LineEdit *e) {
    e->len = 0;
    e->cursor = 0;
    e->scroll = 0;
}

Status line_edit_insert(LineEdit *e, Str text) {
    return line_edit_replace(e, e->cursor, e->cursor, text);
}

Status line_edit_replace(LineEdit *e, isize from, isize to, Str text) {
    ASSERT(0 <= from && from <= to && to <= e->len);
    if (text.len > e->cap - e->len + (to - from)) return CX_ERR_OVERFLOW;
    memmove(e->buf + from + text.len, e->buf + to, (usize)(e->len - to));
    if (text.len > 0) memcpy(e->buf + from, text.ptr, (usize)text.len);
    e->len += text.len - (to - from);
    e->cursor = from + text.len;
    return CX_OK;
}

// Going back by cluster, the whole line is at hand, so its start is a
// boundary and grapheme_prev_checked's answer is always certain.
isize line_edit_target(const LineEdit *e, LineEditTarget target) {
    Str text = line_edit_text(e);
    isize at = e->cursor;
    int kind = TEXT_WORD_BLANK;
    bool certain;

    switch (target) {
    case LINE_EDIT_CLUSTER_BACK: return at > 0 ? grapheme_prev_checked(text, at, &certain) : at;
    case LINE_EDIT_CLUSTER_FORWARD: return at < text.len ? grapheme_next(text, at) : at;
    case LINE_EDIT_WORD_BACK:
        // Blanks, then the run of clusters of one kind before them.
        while (at > 0) {
            isize prev = grapheme_prev_checked(text, at, &certain);
            int k = text_word_kind(utf8_decode(text, prev).codepoint, false);
            if (kind != TEXT_WORD_BLANK && k != kind) break;
            kind = k;
            at = prev;
        }
        return at;
    case LINE_EDIT_START: return 0;
    case LINE_EDIT_END: return text.len;
    }
    return at;
}

void line_edit_move(LineEdit *e, LineEditTarget target) {
    e->cursor = line_edit_target(e, target);
}

void line_edit_delete(LineEdit *e, LineEditTarget target) {
    isize to = line_edit_target(e, target);
    isize from = to < e->cursor ? to : e->cursor;
    if (to < e->cursor) to = e->cursor;
    memmove(e->buf + from, e->buf + to, (usize)(e->len - to));
    e->len -= to - from;
    e->cursor = from;
}

// A cursor left inside a cluster (see the top of line_edit.h) stops the
// scroll at the cursor rather than past it.
isize line_edit_fit(LineEdit *e, isize width, bool ambiguous_wide) {
    Str text = line_edit_text(e);
    isize shown, tail;
    bool certain;

    if (e->scroll > e->cursor) e->scroll = e->cursor;
    shown = grapheme_str_width((Str){text.ptr + e->scroll, e->cursor - e->scroll}, ambiguous_wide);
    while (shown + 1 > width && e->scroll < e->cursor) {
        isize next = grapheme_next(text, e->scroll);
        if (next > e->cursor) next = e->cursor;
        shown -= grapheme_width((Str){text.ptr + e->scroll, next - e->scroll}, ambiguous_wide);
        e->scroll = next;
    }
    // Room to the right: show more of what comes before.
    tail = grapheme_str_width((Str){text.ptr + e->scroll, text.len - e->scroll}, ambiguous_wide);
    while (e->scroll > 0) {
        isize prev = grapheme_prev_checked(text, e->scroll, &certain);
        isize w = grapheme_width((Str){text.ptr + prev, e->scroll - prev}, ambiguous_wide);
        if (tail + w + 1 > width) break;
        tail += w;
        e->scroll = prev;
    }
    return grapheme_str_width((Str){text.ptr + e->scroll, e->cursor - e->scroll}, ambiguous_wide);
}
