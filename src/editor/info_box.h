// InfoBox: a small framed box of lines, each a key and what it does, put
// against the bottom right of an area of the screen.
//
// One of the editor's ready-made interface parts: whoever has hints to
// give supplies the lines, and gets the layout and drawing. The hints for
// a half-typed key sequence (which_key.h) are drawn with it; plugins will
// give it lines of their own.
#ifndef CELIX_EDITOR_INFO_BOX_H
#define CELIX_EDITOR_INFO_BOX_H

#include "base/base.h"
#include "core/grid.h"
#include "editor/theme.h"
#include "mem/arena.h"

typedef struct InfoRow {
    Str key;  // in key notation: "g", "C-w"
    Str text; // what it does
} InfoRow;

// The widest a box of one column of lines is drawn, in columns, whatever its
// lines: hints are read at a glance, and text past this is cut short.
#define INFO_BOX_MAX_WIDTH 72

// Draws the box for `rows`, titled `title`, inside the rectangle at
// (x, y), against its bottom right corner. It is as wide as its longest
// line (up to INFO_BOX_MAX_WIDTH, and the area) and as tall as its rows.
// Lines that do not fit in the height go on in further columns, top to
// bottom and then left to right, as many as the area is wide enough for;
// when not all fit even so, the last place says how many more there are.
// Nothing is drawn if the area is too small for a box with one line.
// Uses `scratch` and leaves it as it found it.
MUST_CHECK Status info_box_render(Str title, const InfoRow *rows, isize count, const Theme *theme,
                                  Arena *scratch, Grid *g, i32 x, i32 y, i32 width, i32 height);

#endif
