// LineEdit: one line of text being typed, such as the command line or a
// picker's query. The owner supplies a fixed buffer; this holds the text in
// it and a cursor, and does to them what the editing keys ask. Which key
// does what is the editor's business.
//
// The cursor is a byte offset that moves by grapheme cluster. Inserting a
// combining mark in front of the character it combines with can leave the
// cursor inside a cluster; moving on from there still lands on boundaries.
#ifndef CELIX_CORE_LINE_EDIT_H
#define CELIX_CORE_LINE_EDIT_H

#include "base/base.h"

typedef struct LineEdit {
    u8 *buf;
    isize cap;
    isize len;
    isize cursor; // byte offset into the text, 0..len
    isize scroll; // the first byte shown when the line is wider than its room
} LineEdit;

// The places in the line, counted from the cursor, that it moves to or
// deletes up to.
typedef enum LineEditTarget {
    LINE_EDIT_CLUSTER_BACK,    // the start of the cluster before the cursor
    LINE_EDIT_CLUSTER_FORWARD, // the end of the cluster after it
    LINE_EDIT_WORD_BACK,       // the start of the word before it, past any blanks
    LINE_EDIT_START,
    LINE_EDIT_END
} LineEditTarget;

// An empty line over `buf`, which holds `cap` bytes and must outlive `e`.
void line_edit_init(LineEdit *e, u8 *buf, isize cap);

static inline Str line_edit_text(const LineEdit *e) {
    Str s = {e->buf, e->len};
    return s;
}

// Empties the line.
void line_edit_clear(LineEdit *e);

// Inserts `text` at the cursor and puts the cursor after it.
// CX_ERR_OVERFLOW, and nothing changes, if it does not fit.
MUST_CHECK Status line_edit_insert(LineEdit *e, Str text);
// Replaces the bytes from `from` to `to` (0 <= from <= to <= len) with
// `text` and puts the cursor after it. CX_ERR_OVERFLOW, and nothing
// changes, if the result does not fit.
MUST_CHECK Status line_edit_replace(LineEdit *e, isize from, isize to, Str text);

// Where `target` is in the line: a byte offset, `e->cursor` itself if there
// is nowhere to go (the start, going back; the end, going forward).
isize line_edit_target(const LineEdit *e, LineEditTarget target);
// Moves the cursor to `target`.
void line_edit_move(LineEdit *e, LineEditTarget target);
// Deletes what lies between the cursor and `target`; the cursor ends where
// the deleted text began.
void line_edit_delete(LineEdit *e, LineEditTarget target);

// Fits the line into a row `width` columns wide (at least 1): chooses
// `e->scroll`, the first byte to show, so that the cursor and the column it
// is drawn in are on the row, keeping the part shown where it was if it can
// and showing as much of the line as fits. Returns the column of the cursor,
// counted from `e->scroll`. With the cursor at the end the row shows the
// tail of the line. Widths are counted as grapheme_width does with
// `ambiguous_wide`.
isize line_edit_fit(LineEdit *e, isize width, bool ambiguous_wide);

#endif
