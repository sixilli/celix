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
#include "core/text.h"
#include "core/wrap.h"
#include "editor/document.h"
#include "editor/theme.h"

typedef struct Regex Regex;

// The columns of a view's gutter, drawn left to right in the order a
// ViewGutters lists them: the mark of the worst diagnostic on a line; its
// number, right-aligned in as many columns as the last line's number needs
// (three at least), or with VIEW_NUMBERS_BOTH two such numbers a blank apart;
// the diff's mark, which takes a column only while the
// document has one (VcsDiff.column); a blank column; the sign of the
// decoration (core/decoration.h) drawn over the others that start on a line,
// which takes a column only while the document holds a sign.
typedef enum ViewGutter {
    VIEW_GUTTER_DIAGNOSTICS,
    VIEW_GUTTER_LINE_NUMBERS,
    VIEW_GUTTER_DIFF,
    VIEW_GUTTER_SPACER,
    VIEW_GUTTER_SIGNS
} ViewGutter;

// The most columns a gutter can be made of.
#define VIEW_GUTTERS_MAX 8

// What the gutter numbers lines by: the `line-number` setting. A distance
// is counted in lines, not rows, from the line of the primary cursor.
typedef enum ViewNumbers {
    VIEW_NUMBERS_ABSOLUTE, // each line's own number
    // The primary cursor's line its own number, every other its distance;
    // each its own while ViewOptions.absolute_numbers says so.
    VIEW_NUMBERS_RELATIVE,
    VIEW_NUMBERS_BOTH // each line its own number and its distance, in two columns
} ViewNumbers;

typedef struct ViewGutters {
    ViewGutter items[VIEW_GUTTERS_MAX];
    i32 count;
    ViewNumbers numbers;
    bool reserve_signs; // keep VIEW_GUTTER_SIGNS reserved even before signs arrive
} ViewGutters;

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
// change `known_changes` (document_unchanged_before) and columns are counted
// as `known_cols` says. `mark` is a cluster start in the line of the cursor the
// view was scrolled to, at column `mark_column` of that line: without soft
// wrap the cluster drawn in the view's first column, with it the start of the
// cursor's row. With soft wrap, the view's first row is known to start where
// it does while it is still at `known_top` and rows are `known_wrap_width`
// columns wide. `rows` keeps the starts of some rows of one line, for going
// back up it (wrap_rows_start); it is for `rows_wrap_width` and
// `rows_cols` and, but for what a change reached, the text as it was at
// the document's change `rows_changes`. All of it holds only while the
// document's inlay hints are of the generation it was worked out with
// (`known_virtual`, `rows_virtual`; InlayHints.generation). A view belongs to
// one document: to show another, start from a zeroed one.
//
// `gutters` is what the gutter beside the text is made of, NULL for no
// gutter; it is owned by whoever shows the view. A gutter is drawn only
// where it leaves the text at least four columns.
//
// The document's inlay hints are virtual text (core/virtual_text.h), and
// every function here counts them where it counts columns: drawing, soft
// wrap, scrolling, the column of a position and the position at a cell.
typedef struct View {
    isize top_line;    // first line shown
    isize top_offset;  // with soft wrap: where in `top_line` the first row starts; else 0
    isize left_column; // without soft wrap: first text column shown, when a line is too long
    bool known;        // false until view_scroll_to has worked anything out
    u64 known_changes;
    isize known_to;
    TextColumns known_cols;
    i32 known_wrap_width; // 0 without soft wrap
    isize known_top;
    isize mark;
    isize mark_column;
    WrapRows rows;
    u64 rows_changes;
    i32 rows_wrap_width;
    TextColumns rows_cols;
    u64 known_virtual;
    u64 rows_virtual;
    const ViewGutters *gutters;
} View;

// Which blanks are drawn as marks in the theme's whitespace: a space as
// "·", a tab as "→" in its first column, a line break as "⏎".
typedef enum ViewWhitespace {
    VIEW_WHITESPACE_NONE,
    VIEW_WHITESPACE_ALL,     // every space, tab and line break
    VIEW_WHITESPACE_TRAILING // the spaces and tabs a line ends with
} ViewWhitespace;

typedef struct ViewOptions {
    TextColumns cols;
    // VIEW_NUMBERS_RELATIVE gives every line its own number, as the editor
    // has it in insert mode and in the windows not being edited.
    bool absolute_numbers;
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
    // Labels drawn over the first one or two cells of the characters at
    // their `pos` (`text[1] == 0` for one cell), in the theme's jump_label,
    // after everything else: `label_count` of them, in ascending order of
    // `pos`. One whose cells are not all in the text area is not drawn.
    const JumpLabel *labels;
    isize label_count;
    // The column of the primary cursor's character in its row (with soft
    // wrap, counting the continuation's prefix; with virtual text, after
    // what is drawn before it) is drawn in the theme's cursorcolumn on
    // every row, past the end of the text too.
    bool cursorcolumn;
    // Brackets are drawn by depth (Syntax's `rainbow`).
    bool rainbow;
    // Flash backdrop: syntax, diagnostics, styled decorations and matching
    // brackets are suppressed and unmatched text is drawn in
    // theme->jump_backdrop.
    bool backdrop;
} ViewOptions;

// Where the terminal's cursor should be put, in grid coordinates.
typedef struct ViewCursor {
    i32 x;
    i32 y;
    bool visible; // false if the primary cursor is scrolled out of view
} ViewCursor;

// What the layers of a frame (the editor's LAYERS) hand up to those drawn after
// them: the cell of the primary cursor of the window being edited, which
// popups stand beside, and where the terminal's own cursor is wanted. A layer
// that wants the cursor sets it, so the highest that does has it. It lives here
// because every module that draws a layer already includes this header for
// ViewCursor.
typedef struct LayerFrame {
    ViewCursor primary;
    ViewCursor cursor;
} LayerFrame;

// The lines kept between the cursor and the top or bottom of a view
// `height` lines tall, when `scrolloff` are asked for: as many as leave
// the cursor a line of its own.
i32 view_margin(i32 height, i32 scrolloff);

// The columns soft wrap breaks rows at in view `v` of `d`, `width` wide:
// those left for text once the gutter has its share, but never less than one.
i32 view_wrap_width(const View *v, const Document *d, i32 width);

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
void view_scroll_to(View *v, const Document *d, isize pos, i32 width, i32 height, TextColumns cols,
                    i32 scrolloff, bool wrap);

// The column of `pos` in its line, as text_column_at counts it (the line's
// virtual text not counted), for the document `d` the view shows: counted
// from what the view last worked out of the line (View) where that still
// holds, it is near and the line has no virtual text, which costs in
// proportion to the distance from the view's first column or the cursor's
// row; otherwise from the document's column index (document_column), never
// from the line's start.
isize view_column(const View *v, const Document *d, isize pos, TextColumns cols);

// With soft wrap at `wrap_at` columns (view_wrap_width): a row start in the
// line of `pos`, not after it, to go on from in walking the line's rows
// (wrap_row_start, wrap_move). It is what the last view_scroll_to worked
// out: the view's first row or the cursor's, whichever comes first in the
// line, while the text up to where that row's start was decided is as it
// was. -1 if there is none, or the view has not been scrolled with these
// columns and `cols`.
isize view_row_hint(const View *v, const Document *d, isize pos, i32 wrap_at, TextColumns cols);

// wrap_move for the document `d` the view shows, with soft wrap at `wrap_at`
// columns: going down, from view_row_hint; going up, from the row starts the
// view has found in the line (View.rows), so that either costs in proportion
// to the rows moved, once the line has been walked.
isize view_wrap_move(View *v, const Document *d, isize pos, isize count, i32 wrap_at,
                     TextColumns cols, isize *goal_column);

// The functions below take the document `d` the view shows, and with soft
// wrap use and add to what the view has found of the rows of a long line
// (View.rows): going up in the line costs the rows moved after the first walk.

// Scrolls the view `rows` rows down (up, if negative), no further up than
// the text's first row and no further down than its last.
void view_scroll(View *v, const Document *d, isize rows, i32 width, TextColumns cols, bool wrap);

// Scrolls the view so that the row holding `pos` is `row` rows from its
// top, or as near as the start of the text allows.
void view_align(View *v, const Document *d, isize pos, isize row, i32 width, TextColumns cols,
                bool wrap);

// The start of the row drawn `row` rows from the view's top: a line start,
// without soft wrap. The start of the text's last row if the text ends
// sooner.
isize view_row_start(View *v, const Document *d, isize row, i32 width, TextColumns cols, bool wrap);

// How many rows below the view's top the row holding `pos` is drawn,
// negative if above it, counting no further than `limit` either way.
isize view_row_of(View *v, const Document *d, isize pos, isize limit, i32 width, TextColumns cols,
                  bool wrap);

// True if a jump label (ViewOptions.labels) `cells` wide (1 or 2) at `pos`,
// which is in the rows shown by a view `width` wide and `height` rows tall,
// would be drawn: all of its cells are in the text area, not scrolled off to
// the left, nor cut by the right edge.
bool view_label_fits(View *v, const Document *d, isize pos, i32 cells, i32 width, i32 height,
                     TextColumns cols, bool wrap);

// Scrolls sideways so that `pos` is in the middle column of the text in a
// view `width` columns wide (the gutter included), or as near it as the
// start of the line allows.
void view_center_column(View *v, const Document *d, isize pos, i32 width, TextColumns cols);

// The byte of the character that view_render draws at the cell (`column`,
// `row`), counted from the top left of a view `width` wide: the reverse of
// what it draws. All columns of a wide character, of a tab, of a character
// with no width (drawn as one column), and of the virtual text drawn just
// before a character, give its start. A cell in the
// gutter, or in a continuation's prefix, is read as the first text column
// of its row; one past the end of a row's text as the row's last character
// if the line goes on, otherwise as the end of the line's text (before its
// line break); one below the last row as that row.
isize view_byte_at(View *v, const Document *d, i32 width, TextColumns cols, i32 column, i32 row,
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
void view_visible_range(const View *v, Document *d, i32 width, i32 height, TextColumns cols,
                        bool wrap, isize *out_from, isize *out_to);

// Draws the document, with `selection` (the document's own, or another
// window's that fits its text), into the rectangle of `g` at (x, y), coloured
// by its syntax tree if that is up to date (see syntax_update). With soft
// wrap, the view must have been settled by view_scroll_to since the text or
// the width last changed. Uses
// `scratch` and leaves it as it found it. If the colours cannot be worked out
// (there is not the memory), the text is drawn without them and
// `*out_highlight` says why; otherwise it is CX_OK.
//
// The document's decorations (core/decoration.h) are drawn with it, each
// kind's `style` an index into the theme's styles of source text laid over
// what is beneath with style_over. A styled stretch goes over the text's own
// colours and what is said of it, but not over a cursor, and over selected
// text only as a syntax style does; where several cover a byte, only the one
// drawn over the others styles it. A sign goes in the gutter's
// VIEW_GUTTER_SIGNS column on the row its line starts in. A text after the
// line follows the line's diagnostic and lenses, cut where the row ends. An
// overlay's text is drawn over the cells from that of the character it
// starts at, as far as the text area's edge, after everything but the jump
// labels; one whose character is not on screen is not drawn. None of them
// changes where anything else is.
MUST_CHECK Status view_render(const View *v, Document *d, const Selection *selection,
                              const Theme *theme, Arena *scratch, ViewOptions options, Grid *g,
                              i32 x, i32 y, i32 width, i32 height, ViewCursor *out_cursor,
                              Status *out_highlight);

#endif
