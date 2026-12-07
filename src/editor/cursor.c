#include "editor/cursor.h"

#include "core/text.h"

isize cursor_pos(Rope text, Range r) {
    if (r.head > r.anchor) return text_prev_grapheme(text, r.head);
    return r.head;
}

Range cursor_widen(Rope text, Range r) {
    if (!range_is_empty(r)) return r;
    return range_new(r.head, text_next_grapheme(text, r.head));
}

Range cursor_move(Rope text, Range r, isize pos, bool extend) {
    isize anchor_char;
    if (!extend) return range_new(pos, text_next_grapheme(text, pos));

    // The character at the fixed end, which must stay selected.
    r = cursor_widen(text, r);
    anchor_char = r.head > r.anchor ? r.anchor : text_prev_grapheme(text, r.anchor);
    if (pos >= anchor_char) return range_new(anchor_char, text_next_grapheme(text, pos));
    return range_new(text_next_grapheme(text, anchor_char), pos);
}
