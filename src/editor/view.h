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

typedef struct View {
    isize top_line;    // first line shown
    isize left_column; // first text column shown, when a line is too long
} View;

typedef struct ViewOptions {
    i32 tab_width;
    // In insert mode the cursor is a bar between characters, shown by the
    // terminal's own cursor, rather than a highlighted character.
    bool insert_mode;
} ViewOptions;

// Where the terminal's cursor should be put, in grid coordinates.
typedef struct ViewCursor {
    i32 x;
    i32 y;
    bool visible; // false if the primary cursor is scrolled out of view
} ViewCursor;

// Columns taken by the gutter for this text: a column for a diagnostic's
// mark, the line numbers, and a space before the text.
i32 view_gutter_width(Rope text);

// Scrolls as little as needed to bring `pos` into a view of the given size.
void view_scroll_to(View *v, Rope text, isize pos, i32 width, i32 height, i32 tab_width);

// How much text one frame will ask the syntax tree about. A screen of
// ordinary lines is a few kilobytes; this is only met by lines far too
// long to read, whose far ends are then drawn as plain text.
#define VIEW_HIGHLIGHT_MAX_BYTES KB(256)

// Draws the document into the rectangle of `g` at (x, y), coloured by its
// syntax tree if that is up to date (see syntax_update). Uses `scratch`
// and leaves it as it found it.
MUST_CHECK Status view_render(const View *v, Document *d, const Theme *theme, Arena *scratch,
                              ViewOptions options, Grid *g, i32 x, i32 y, i32 width, i32 height,
                              ViewCursor *out_cursor);

#endif
