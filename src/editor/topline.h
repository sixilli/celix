// Topline: custom top-line spans set by code at run time.
//
// When any owner has active spans, row 0 shows them in place of the built-in
// buffer line, even when `bufferline` is "never". Each owner holds up to
// TOPLINE_SPANS_MAX retained spans; nothing is asked of the owner when a frame
// is drawn. Zero-initialised and owns no external resources.
#ifndef CELIX_EDITOR_TOPLINE_H
#define CELIX_EDITOR_TOPLINE_H

#include "base/base.h"

typedef struct Editor Editor;
typedef struct Grid Grid;
typedef struct Theme Theme;

#define TOPLINE_OWNERS_MAX 8
#define TOPLINE_SPANS_MAX 32
#define TOPLINE_NAME_MAX 32
#define TOPLINE_TEXT_MAX 128
#define TOPLINE_STYLE_MAX 48

// Input description of one span passed to topline_set.
typedef struct ToplineItem {
    Str text;
    Str style;     // theme style name; empty for ui.bufferline
    bool right;    // false: left-aligned; true: right-aligned
    i32 buffer_id; // > 0 to switch to this buffer on row-0 click; 0 for none
} ToplineItem;

// Retained copy of one span inside a ToplineOwner.
typedef struct ToplineSpan {
    u8 text[TOPLINE_TEXT_MAX];
    u8 len;
    u8 style[TOPLINE_STYLE_MAX];
    u8 style_len;
    bool right;
    i32 buffer_id;
} ToplineSpan;

// Retained spans for one named owner (`active` false for a free slot).
typedef struct ToplineOwner {
    u8 name[TOPLINE_NAME_MAX];
    u8 name_len;
    bool active;
    ToplineSpan spans[TOPLINE_SPANS_MAX];
    isize span_count;
} ToplineOwner;

typedef struct Topline {
    ToplineOwner items[TOPLINE_OWNERS_MAX];
} Topline;

// Replaces `owner`'s retained spans with `items[0..count)`.
// `owner` must be 1..TOPLINE_NAME_MAX bytes of [a-zA-Z0-9._-], not starting
// with '.' (CX_ERR_INVALID_ARG otherwise).
// `count == 0` clears `owner`'s entry and returns CX_OK.
// `count < 0` returns CX_ERR_INVALID_ARG; `count > TOPLINE_SPANS_MAX` returns
// CX_ERR_OVERFLOW.
// Each item's `text` must be valid UTF-8 (CX_ERR_ENCODING otherwise) and is
// truncated cleanly on a grapheme boundary to TOPLINE_TEXT_MAX bytes with
// control bytes (< 0x20 or 0x7F) replaced by spaces. Each `style` must be at
// most TOPLINE_STYLE_MAX bytes (CX_ERR_INVALID_ARG otherwise).
// Returns CX_ERR_OVERFLOW if TOPLINE_OWNERS_MAX owners are already active and
// `owner` is new. Calls editor_wake(ed) only if the owner's spans changed.
MUST_CHECK Status topline_set(Editor *ed, Str owner, const ToplineItem *items, isize count);

// Clears `owner`'s spans if active, calling editor_wake(ed) if it was active.
void topline_remove(Editor *ed, Str owner);

// True if any owner is active with at least one span.
bool topline_active(const Topline *t);

// Draws all active spans on row 0 of `g` across `width` columns, filling the
// row with `theme->bufferline` first. Left-aligned spans draw left-to-right;
// right-aligned spans are placed flush against `width` (not overlapping left
// spans) and clipped at `width`.
MUST_CHECK Status topline_render(const Topline *t, const Theme *theme, bool ambiguous_wide, Grid *g,
                                 i32 width);

// Returns the positive `buffer_id` of the span covering `column` on row 0 for
// a screen of `width` columns, or 0 if none covers it or its `buffer_id <= 0`.
i32 topline_buffer_at(const Topline *t, bool ambiguous_wide, i32 width, i32 column);

#endif
