// View: a window onto a document. Which part of the text is on screen, and
// drawing that part into a grid.
//
// Drawing is a pure function of the document, the view and the theme. It
// writes cells and reports where the terminal's own cursor belongs; it
// sends nothing anywhere.
#ifndef CELIX_EDITOR_VIEW_H
#define CELIX_EDITOR_VIEW_H

#include "base/base.h"
#include "core/grid.h"
#include "core/jump_label.h"
#include "core/wrap.h"
#include "editor/document.h"
#include "editor/theme.h"

typedef struct Regex Regex;

// With soft wrap (core/wrap) a line too long for the view goes on in the
// rows below it, and the view's first row may be any row of a line: it
// starts `top_offset` bytes into `top_line`. Without, each line is one row,
// cut at the view's edges, and the view scrolls sideways instead. The
// functions below that take `wrap` say which; given the same text, width
// and `wrap`, they agree with each other and with what view_render draws.
//
// A frame costs in proportion to what is on screen, not to the length of the
// lines shown, because view_scroll_to keeps what it worked out of the text
// for the next frame to go on from (`known` and the fields after it). That
// holds while the text before `known_to` is as it was at the document's
// change `known_changes` (document_unchanged_before) and the tab width is
// `known_tab_width`. `mark` is a cluster start in the line of the cursor the
// view was scrolled to, at column `mark_column` of that line: without soft
// wrap the cluster drawn in the view's first column, with it the start of the
// cursor's row. With soft wrap, the view's first row is known to start where
// it does while it is still at `known_top` and rows are `known_wrap_width`
// columns wide. `rows` keeps the starts of some rows of one line, for going
// back up it (wrap_rows_start); it is for `rows_wrap_width` and
// `rows_tab_width` and, but for what a change reached, the text as it was at
// the document's change `rows_changes`. A view belongs to one document: to
// show another, start from a zeroed one.
typedef struct View {
    isize top_line;    // first line shown
    isize top_offset;  // with soft wrap: where in `top_line` the first row starts; else 0
    isize left_column; // without soft wrap: first text column shown, when a line is too long
    bool known;        // false until view_scroll_to has worked anything out
    u64 known_changes;
    isize known_to;
    i32 known_tab_width;
    i32 known_wrap_width; // 0 without soft wrap
    isize known_top;
    isize mark;
    isize mark_column;
    WrapRows rows;
    u64 rows_changes;
    i32 rows_wrap_width;
    i32 rows_tab_width;
} View;

// What the gutter numbers lines by.
typedef enum ViewNumbers {
    VIEW_NUMBERS_ABSOLUTE, // each line's own number
    VIEW_NUMBERS_RELATIVE, // how far each line is from the cursor's, which is 0
    VIEW_NUMBERS_BOTH      // the same, but the cursor's line has its own number
} ViewNumbers;

// Which blanks are drawn as marks in the theme's whitespace: a space as
// "·", a tab as "→" in its first column, a line break as "⏎".
typedef enum ViewWhitespace {
    VIEW_WHITESPACE_NONE,
    VIEW_WHITESPACE_ALL,     // every space, tab and line break
    VIEW_WHITESPACE_TRAILING // the spaces and tabs a line ends with
} ViewWhitespace;

typedef struct ViewOptions {
    i32 tab_width;
    ViewNumbers numbers;
    // In insert mode the cursor is a bar between characters, shown by the
    // terminal's own cursor, rather than a highlighted character.
    bool insert_mode;
    bool cursorline; // the primary cursor's line is drawn in the theme's cursorline
    // Text columns, counting from 1, drawn in the theme's ruler.
    const i32 *rulers;
    i32 ruler_count;
    // Every match of this pattern among the lines on screen is drawn in the
    // theme's search_match; NULL for none.
    Regex *search;
    ViewWhitespace whitespace;
    // The columns from one indent guide to the next, 0 for none. A guide,
    // "│" in the theme's indent_guide, is drawn at each multiple of it in
    // the blanks a line begins with. A blank line has the guides of the
    // shallower of the nearest lines above and below it that are not blank.
    i32 indent_guides;
    // Soft wrap. A continuation row has its line's indentation and a "↪"
    // in the theme's overflow before its text, and nothing in the gutter.
    // There is no sideways scrolling and no mark at either edge.
    bool wrap;
    // Labels drawn over the first two cells of the characters at their
    // `pos`, in the theme's jump_label, after everything else: `label_count`
    // of them, in ascending order of `pos`. One whose two cells are not both
    // in the text area (scrolled off, or the last column of a row) is not
    // drawn.
    const JumpLabel *labels;
    isize label_count;
} ViewOptions;

// Where the terminal's cursor should be put, in grid coordinates.
typedef struct ViewCursor {
    i32 x;
    i32 y;
    bool visible; // false if the primary cursor is scrolled out of view
} ViewCursor;

// The lines kept between the cursor and the top or bottom of a view
// `height` lines tall, when `scrolloff` are asked for: as many as leave
// the cursor a line of its own.
i32 view_margin(i32 height, i32 scrolloff);

// The columns soft wrap breaks rows at in a view `width` wide: those left
// for text once the gutter has its share, but never less than one.
i32 view_wrap_width(Rope text, i32 width);

// Scrolls as little as needed to bring `pos` into a view of the given
// size, with `scrolloff` rows between it and the top and bottom rows
// (see view_margin) wherever the text has that many to show. Without soft
// wrap, every column of the character at `pos` (both halves of a wide one,
// all of a tab) is brought in, as far as the view is wide enough. With it,
// rows are counted, and this also settles the view's first row on a row
// start of the text as it is now: call it after the text or the width
// changes and before drawing or asking where rows are. `d` is the document
// the view shows; what is worked out of its text is kept in the view (see
// View) for drawing and for the next call.
void view_scroll_to(View *v, const Document *d, isize pos, i32 width, i32 height, i32 tab_width,
                    i32 scrolloff, bool wrap);

// The column of `pos` in its line, as text_column_at counts it, for the
// document `d` the view shows: counted from what the view last worked out
// of the line (View) where that still holds, which costs in proportion to
// the distance from the view's first column or the cursor's row, rather
// than from the line's start.
isize view_column(const View *v, const Document *d, isize pos, i32 tab_width);

// With soft wrap at `wrap_at` columns (view_wrap_width): a row start in the
// line of `pos`, not after it, to go on from in walking the line's rows
// (wrap_row_start, wrap_move). It is what the last view_scroll_to worked
// out: the view's first row or the cursor's, whichever comes first in the
// line, while the text up to where that row's start was decided is as it
// was. -1 if there is none, or the view has not been scrolled with these
// columns and `tab_width`.
isize view_row_hint(const View *v, const Document *d, isize pos, i32 wrap_at, i32 tab_width);

// wrap_move for the document `d` the view shows, with soft wrap at `wrap_at`
// columns: going down, from view_row_hint; going up, from the row starts the
// view has found in the line (View.rows), so that either costs in proportion
// to the rows moved, once the line has been walked.
isize view_wrap_move(View *v, const Document *d, isize pos, isize count, i32 wrap_at,
                     i32 tab_width, isize *goal_column);

// The functions below take the document `d` the view shows, and with soft
// wrap use and add to what the view has found of the rows of a long line
// (View.rows): going up in the line costs the rows moved after the first walk.

// Scrolls the view `rows` rows down (up, if negative), no further up than
// the text's first row and no further down than its last.
void view_scroll(View *v, const Document *d, isize rows, i32 width, i32 tab_width, bool wrap);

// Scrolls the view so that the row holding `pos` is `row` rows from its
// top, or as near as the start of the text allows.
void view_align(View *v, const Document *d, isize pos, isize row, i32 width, i32 tab_width,
                bool wrap);

// The start of the row drawn `row` rows from the view's top: a line start,
// without soft wrap. The start of the text's last row if the text ends
// sooner.
isize view_row_start(View *v, const Document *d, isize row, i32 width, i32 tab_width, bool wrap);

// How many rows below the view's top the row holding `pos` is drawn,
// negative if above it, counting no further than `limit` either way.
isize view_row_of(View *v, const Document *d, isize pos, isize limit, i32 width, i32 tab_width,
                  bool wrap);

// Scrolls sideways so that `pos` is in the middle column of the text in a
// view `width` columns wide (the gutter included), or as near it as the
// start of the line allows.
void view_center_column(View *v, Rope text, isize pos, i32 width, i32 tab_width);

// The byte of the character that view_render draws at the cell (`column`,
// `row`), counted from the top left of a view `width` wide: the reverse of
// what it draws. All columns of a wide character, of a tab, and of a
// character with no width (drawn as one column) give its start. A cell in the
// gutter, or in a continuation's prefix, is read as the first text column
// of its row; one past the end of a row's text as the row's last character
// if the line goes on, otherwise as the end of the line's text (before its
// line break); one below the last row as that row.
isize view_byte_at(View *v, const Document *d, i32 width, i32 tab_width, i32 column, i32 row,
                   bool wrap);

// How much text one frame will ask the syntax tree about: the bytes from
// the first drawn on the view's first row to the last drawn on its last.
// A screen of ordinary lines is a few kilobytes, and so is a screen of one
// long line; this is only met without soft wrap, by several long lines
// scrolled sideways, whose parts beyond it are then drawn as plain text.
#define VIEW_HIGHLIGHT_MAX_BYTES KB(256)

// The bytes view_render draws in a view `width` wide and `height` rows
// tall, as [*out_from, *out_to): from the first drawn in the first row to the
// end of the last row, and no more than VIEW_HIGHLIGHT_MAX_BYTES. Empty if
// the view has no room for text.
void view_visible_range(const View *v, Document *d, i32 width, i32 height, i32 tab_width,
                        bool wrap, isize *out_from, isize *out_to);

// Draws the document, with `selection` (the document's own, or another
// window's that fits its text), into the rectangle of `g` at (x, y), coloured
// by its syntax tree if that is up to date (see syntax_update). With soft
// wrap, the view must have been settled by view_scroll_to since the text or
// the width last changed. Uses
// `scratch` and leaves it as it found it. If the colours cannot be worked out
// (there is not the memory), the text is drawn without them and
// `*out_highlight` says why; otherwise it is CX_OK.
MUST_CHECK Status view_render(const View *v, Document *d, const Selection *selection,
                              const Theme *theme, Arena *scratch, ViewOptions options, Grid *g,
                              i32 x, i32 y, i32 width, i32 height, ViewCursor *out_cursor,
                              Status *out_highlight);

#endif
