// Grid: a rectangle of character cells. What the screen should look like.
//
// The editor draws each frame into a grid. The terminal layer compares it
// with the previous frame's grid and sends the terminal only what changed.
// Nothing above the terminal layer writes escape sequences, and the editor
// can be run and tested with no terminal at all by reading the grid.
//
// A cell holds one grapheme cluster and a style. A wide character (CJK,
// most emoji) occupies two cells: its own, and a continuation cell to its
// right that holds nothing.
#ifndef CELIX_CORE_GRID_H
#define CELIX_CORE_GRID_H

#include "base/base.h"
#include "core/strbuf.h"
#include "mem/arena.h"

// --- Style -----------------------------------------------------------------

// A colour: the terminal's default, one of its 256 palette entries, or RGB.
typedef u32 Color;

#define COLOR_DEFAULT ((Color)0)
#define COLOR_KIND_INDEXED 0x01000000U
#define COLOR_KIND_RGB 0x02000000U

static inline Color color_indexed(u8 index) {
    return COLOR_KIND_INDEXED | index;
}

static inline Color color_rgb(u8 r, u8 g, u8 b) {
    return COLOR_KIND_RGB | ((u32)r << 16) | ((u32)g << 8) | b;
}

static inline bool color_is_default(Color c) {
    return c == COLOR_DEFAULT;
}

static inline bool color_is_indexed(Color c) {
    return (c & 0xFF000000U) == COLOR_KIND_INDEXED;
}

static inline bool color_is_rgb(Color c) {
    return (c & 0xFF000000U) == COLOR_KIND_RGB;
}

// The attributes of a style. ATTR_UNDERLINE is a plain line; the four after
// ATTR_MODIFIERS are the other shapes an underline can take. A style may hold
// several underlines (one laid over another): the terminal is sent one.
enum {
    ATTR_BOLD = 1 << 0,
    ATTR_DIM = 1 << 1,
    ATTR_ITALIC = 1 << 2,
    ATTR_UNDERLINE = 1 << 3,
    ATTR_REVERSE = 1 << 4,
    ATTR_STRIKE = 1 << 5,
    ATTR_MODIFIERS = (1 << 6) - 1, // those a theme names as modifiers
    ATTR_UNDERCURL = 1 << 6,
    ATTR_UNDERDOTTED = 1 << 7,
    ATTR_UNDERDASHED = 1 << 8,
    ATTR_UNDERDOUBLE = 1 << 9,
    ATTR_UNDERLINES = ATTR_UNDERLINE | ATTR_UNDERCURL | ATTR_UNDERDOTTED | ATTR_UNDERDASHED |
                      ATTR_UNDERDOUBLE
};

typedef struct Style {
    Color fg;
    Color bg;
    u32 attrs;       // ATTR_* bits
    Color underline; // the colour of an underline; the default is the foreground's
} Style;

static inline bool style_eq(Style a, Style b) {
    return a.fg == b.fg && a.bg == b.bg && a.attrs == b.attrs && a.underline == b.underline;
}

// `over` laid on `under`: its colours where they are not the default, and
// its attributes added to those beneath.
static inline Style style_over(Style under, Style over) {
    if (over.fg != COLOR_DEFAULT) under.fg = over.fg;
    if (over.bg != COLOR_DEFAULT) under.bg = over.bg;
    if (over.underline != COLOR_DEFAULT) under.underline = over.underline;
    under.attrs |= over.attrs;
    return under;
}

// --- Cells -------------------------------------------------------------------

// Clusters up to this many bytes are stored in the cell itself. That covers
// everything but joined emoji and the like, which go to the grid's overflow
// buffer.
#define CELL_INLINE_BYTES 14

typedef struct Cell {
    Style style;
    u8 width; // 1 or 2 for a cell that shows something; 0 for a continuation
    u8 len;   // bytes of text, or CELL_OVERFLOW
    // The cluster's bytes; or, for an overflow cell, its offset and length
    // in the grid's overflow buffer (two u32).
    u8 text[CELL_INLINE_BYTES];
} Cell;

#define CELL_OVERFLOW 0xFF

// A screen is tens of thousands of these and every frame compares them all.
_Static_assert(sizeof(Cell) == 32, "Cell is meant to be half a cache line");

typedef struct Grid {
    Cell *cells; // rows of `width`, top to bottom
    i32 width;
    i32 height;
    StrBuf overflow;
    bool ambiguous_wide; // how wide what is drawn counts ambiguous characters (core/grapheme.h)
} Grid;

// A grid of blank cells, with ambiguous characters narrow. Its memory,
// including anything drawn into it later, comes from `a`.
MUST_CHECK Status grid_init(Grid *g, Arena *a, i32 width, i32 height);

// Makes every cell a space in `style`, for a new frame, whose text counts
// East Asian ambiguous characters two columns wide if `ambiguous_wide`.
void grid_clear(Grid *g, Style style, bool ambiguous_wide);

static inline Cell *grid_cell(Grid *g, i32 x, i32 y) {
    return &g->cells[(isize)y * g->width + x];
}

static inline const Cell *grid_cell_const(const Grid *g, i32 x, i32 y) {
    return &g->cells[(isize)y * g->width + x];
}

// The text shown in a cell. Empty for a continuation cell.
Str grid_cell_text(const Grid *g, const Cell *c);

// True if the two cells would look the same on screen.
bool grid_cell_eq(const Grid *ga, const Cell *a, const Grid *gb, const Cell *b);

// --- Drawing -------------------------------------------------------------------
//
// Coordinates count from 0 at the top left. Drawing outside the grid is
// clipped, not an error. Overwriting half of a wide character blanks the
// other half, so the grid never holds half a character.

// Puts one cluster of the given display width (1 or 2) at (x, y). A cluster
// that is not well-formed UTF-8 is put as U+FFFD, so that the terminal is
// never sent bytes it would read as something else.
MUST_CHECK Status grid_put_cluster(Grid *g, i32 x, i32 y, Str cluster, i32 width, Style style);

// Draws `text` rightwards from (x, y), stopping at the right edge. Each
// grapheme cluster takes the cells its width calls for. Clusters with no
// width of their own (control characters, stray combining marks) are
// skipped; the caller decides how to show those. `*out_columns`, if not
// NULL, receives the number of columns used.
MUST_CHECK Status grid_put_text(Grid *g, i32 x, i32 y, Str text, Style style, i32 *out_columns);
// The same, stopping after `max_columns` if that comes before the edge.
MUST_CHECK Status grid_put_text_within(Grid *g, i32 x, i32 y, i32 max_columns, Str text,
                                       Style style, i32 *out_columns);

// Fills the rectangle with spaces in `style`.
void grid_fill(Grid *g, i32 x, i32 y, i32 width, i32 height, Style style);

// --- Boxes -----------------------------------------------------------------------

// Which line of a box a horizontal rule is: its ends are the box's top
// corners, a join with its sides, or its bottom corners.
typedef enum GridRule {
    GRID_RULE_TOP,
    GRID_RULE_MIDDLE,
    GRID_RULE_BOTTOM
} GridRule;

// The characters lines are drawn with: frames, window separators, the
// picker's divider and indent guides. The box-drawing characters are of
// ambiguous width, so on a grid that counts those wide they are ASCII, which
// is one cell wide in every terminal.
typedef enum GridLine {
    GRID_LINE_HORIZONTAL,
    GRID_LINE_VERTICAL,
    // The ends of a rule, in the order of GridRule: the top, a join, the bottom.
    GRID_LINE_LEFT_TOP,
    GRID_LINE_LEFT_MIDDLE,
    GRID_LINE_LEFT_BOTTOM,
    GRID_LINE_RIGHT_TOP,
    GRID_LINE_RIGHT_MIDDLE,
    GRID_LINE_RIGHT_BOTTOM,
    GRID_LINE_COUNT
} GridLine;

// The character for `which` that `g` draws lines with.
Str grid_line(const Grid *g, GridLine which);

// A horizontal line `width` cells long from (x, y), with `label` set into
// it near the left and `tail` near the right where there is room for them
// (either may be empty).
MUST_CHECK Status grid_put_rule(Grid *g, i32 x, i32 y, i32 width, GridRule kind, Str label,
                                Str tail, Style style);
// The frame of a box: a top line with `title` set into it, the sides, and
// the bottom line. What is inside is left as it is.
MUST_CHECK Status grid_put_frame(Grid *g, i32 x, i32 y, i32 width, i32 height, Str title,
                                 Style style);

#endif
