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
#include "editor/document.h"
#include "editor/theme.h"

typedef struct Regex Regex;

// With soft wrap (core/wrap) a line too long for the view goes on in the
// rows below it, and the view's first row may be any row of a line: it
// starts `top_offset` bytes into `top_line`. Without, each line is one row,
// cut at the view's edges, and the view scrolls sideways instead. The
// functions below that take `wrap` say which; given the same text, width
// and `wrap`, they agree with each other and with what view_render draws.
typedef struct View {
    isize top_line;    // first line shown
    isize top_offset;  // with soft wrap: where in `top_line` the first row starts; else 0
    isize left_column; // without soft wrap: first text column shown, when a line is too long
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
// changes and before drawing or asking where rows are.
void view_scroll_to(View *v, Rope text, isize pos, i32 width, i32 height, i32 tab_width,
                    i32 scrolloff, bool wrap);

// Scrolls the view `rows` rows down (up, if negative), no further up than
// the text's first row and no further down than its last.
void view_scroll(View *v, Rope text, isize rows, i32 width, i32 tab_width, bool wrap);

// Scrolls the view so that the row holding `pos` is `row` rows from its
// top, or as near as the start of the text allows.
void view_align(View *v, Rope text, isize pos, isize row, i32 width, i32 tab_width, bool wrap);

// The start of the row drawn `row` rows from the view's top: a line start,
// without soft wrap. The start of the text's last row if the text ends
// sooner.
isize view_row_start(const View *v, Rope text, isize row, i32 width, i32 tab_width, bool wrap);

// How many rows below the view's top the row holding `pos` is drawn,
// negative if above it, counting no further than `limit` either way.
isize view_row_of(const View *v, Rope text, isize pos, isize limit, i32 width, i32 tab_width,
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
isize view_byte_at(const View *v, Rope text, i32 width, i32 tab_width, i32 column, i32 row,
                   bool wrap);

// How much text one frame will ask the syntax tree about. A screen of
// ordinary lines is a few kilobytes; this is only met by lines far too
// long to read, whose far ends are then drawn as plain text.
#define VIEW_HIGHLIGHT_MAX_BYTES KB(256)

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
