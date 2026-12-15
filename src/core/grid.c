#include "core/grid.h"

#include "core/grapheme.h"
#include "core/utf8.h"

static void cell_set_blank(Cell *c, Style style) {
    c->style = style;
    c->width = 1;
    c->len = 1;
    c->text[0] = ' ';
}

static void cell_set_continuation(Cell *c, Style style) {
    c->style = style;
    c->width = 0;
    c->len = 0;
}

Status grid_init(Grid *g, Arena *a, i32 width, i32 height) {
    Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    *g = (Grid){0};
    if (width < 0 || height < 0) return CX_ERR_INVALID_ARG;
    g->cells = ARENA_ARRAY(a, Cell, (isize)width * height);
    if (!g->cells) return CX_ERR_OOM;
    g->width = width;
    g->height = height;
    strbuf_init(&g->overflow, a);
    grid_clear(g, plain, false);
    return CX_OK;
}

void grid_clear(Grid *g, Style style, bool ambiguous_wide) {
    isize i, count = (isize)g->width * g->height;
    for (i = 0; i < count; i++) cell_set_blank(&g->cells[i], style);
    strbuf_clear(&g->overflow);
    g->ambiguous_wide = ambiguous_wide;
}

Str grid_cell_text(const Grid *g, const Cell *c) {
    u32 offset, len;
    if (c->len != CELL_OVERFLOW) return (Str){c->text, c->len};
    memcpy(&offset, c->text, sizeof offset);
    memcpy(&len, c->text + sizeof offset, sizeof len);
    return (Str){g->overflow.ptr + offset, (isize)len};
}

bool grid_cell_eq(const Grid *ga, const Cell *a, const Grid *gb, const Cell *b) {
    if (a->width != b->width || !style_eq(a->style, b->style)) return false;
    return str_eq(grid_cell_text(ga, a), grid_cell_text(gb, b));
}

static bool in_bounds(const Grid *g, i32 x, i32 y) {
    return x >= 0 && y >= 0 && x < g->width && y < g->height;
}

// Before a cell is overwritten: if it is half of a wide character, blank
// the other half so that no half is left behind.
static void release_cell(Grid *g, i32 x, i32 y) {
    Cell *c = grid_cell(g, x, y);
    if (c->width == 0 && x > 0) {
        cell_set_blank(grid_cell(g, x - 1, y), grid_cell(g, x - 1, y)->style);
    } else if (c->width == 2 && x + 1 < g->width) {
        cell_set_blank(grid_cell(g, x + 1, y), grid_cell(g, x + 1, y)->style);
    }
}

Status grid_put_cluster(Grid *g, i32 x, i32 y, Str cluster, i32 width, Style style) {
    Cell *c;
    if (width < 1 || width > 2 || cluster.len <= 0) return CX_ERR_INVALID_ARG;
    if (!in_bounds(g, x, y)) return CX_OK;
    if (!utf8_is_valid(cluster)) cluster = S("\xEF\xBF\xBD");

    release_cell(g, x, y);
    c = grid_cell(g, x, y);
    if (width == 2 && x + 1 >= g->width) {
        // A wide character does not fit in the last column.
        cell_set_blank(c, style);
        return CX_OK;
    }

    if (cluster.len <= CELL_INLINE_BYTES) {
        memcpy(c->text, cluster.ptr, (usize)cluster.len);
        c->len = (u8)cluster.len;
    } else {
        u32 offset = (u32)g->overflow.len;
        u32 len = (u32)cluster.len;
        Status st = strbuf_append(&g->overflow, cluster);
        if (st != CX_OK) {
            cell_set_blank(c, style); // leave the grid consistent
            return st;
        }
        memcpy(c->text, &offset, sizeof offset);
        memcpy(c->text + sizeof offset, &len, sizeof len);
        c->len = CELL_OVERFLOW;
    }
    c->style = style;
    c->width = (u8)width;
    if (width == 2) {
        release_cell(g, x + 1, y);
        cell_set_continuation(grid_cell(g, x + 1, y), style);
    }
    return CX_OK;
}

Status grid_put_text(Grid *g, i32 x, i32 y, Str text, Style style, i32 *out_columns) {
    return grid_put_text_within(g, x, y, g->width - x, text, style, out_columns);
}

Status grid_put_text_within(Grid *g, i32 x, i32 y, i32 max_columns, Str text, Style style,
                            i32 *out_columns) {
    i32 column = x;
    i32 edge = x + max_columns < g->width ? x + max_columns : g->width;
    isize at = 0;
    if (out_columns) *out_columns = 0;
    while (at < text.len && column < edge) {
        isize next = grapheme_next(text, at);
        Str cluster = {text.ptr + at, next - at};
        i32 width = grapheme_width(cluster, g->ambiguous_wide);
        at = next;
        if (width == 0) continue;
        // A wide character that would cross the right edge ends the line.
        if (column + width > edge && column >= 0) {
            TRY(grid_put_cluster(g, column, y, S(" "), 1, style));
            column += 1;
            break;
        }
        TRY(grid_put_cluster(g, column, y, cluster, width, style));
        column += width;
    }
    if (out_columns) *out_columns = column - x;
    return CX_OK;
}

// Clips a rectangle to the grid. False if nothing is left.
static bool clip(const Grid *g, i32 *x, i32 *y, i32 *width, i32 *height) {
    i32 x1 = *x + *width, y1 = *y + *height;
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
    if (x1 > g->width) x1 = g->width;
    if (y1 > g->height) y1 = g->height;
    *width = x1 - *x;
    *height = y1 - *y;
    return *width > 0 && *height > 0;
}

void grid_fill(Grid *g, i32 x, i32 y, i32 width, i32 height, Style style) {
    i32 row, col;
    if (!clip(g, &x, &y, &width, &height)) return;
    for (row = y; row < y + height; row++) {
        // The edges may cut a wide character in two.
        release_cell(g, x, row);
        release_cell(g, x + width - 1, row);
        for (col = x; col < x + width; col++) cell_set_blank(grid_cell(g, col, row), style);
    }
}

// --- Boxes -----------------------------------------------------------------------

Str grid_line(const Grid *g, GridLine which) {
    static const Str BOX[GRID_LINE_COUNT] = {
        S_INIT("\xE2\x94\x80"), S_INIT("\xE2\x94\x82"), S_INIT("\xE2\x94\x8C"),
        S_INIT("\xE2\x94\x9C"), S_INIT("\xE2\x94\x94"), S_INIT("\xE2\x94\x90"),
        S_INIT("\xE2\x94\xA4"), S_INIT("\xE2\x94\x98")};
    static const Str ASCII[GRID_LINE_COUNT] = {S_INIT("-"), S_INIT("|"), S_INIT("+"), S_INIT("+"),
                                               S_INIT("+"), S_INIT("+"), S_INIT("+"), S_INIT("+")};
    return g->ambiguous_wide ? ASCII[which] : BOX[which];
}

Status grid_put_rule(Grid *g, i32 x, i32 y, i32 width, GridRule kind, Str label, Str tail,
                     Style style) {
    static const GridLine LEFT[] = {GRID_LINE_LEFT_TOP, GRID_LINE_LEFT_MIDDLE,
                                    GRID_LINE_LEFT_BOTTOM};
    static const GridLine RIGHT[] = {GRID_LINE_RIGHT_TOP, GRID_LINE_RIGHT_MIDDLE,
                                     GRID_LINE_RIGHT_BOTTOM};
    i32 i, used = 0;
    if (width < 2) return CX_OK;
    TRY(grid_put_cluster(g, x, y, grid_line(g, LEFT[kind]), 1, style));
    for (i = 1; i < width - 1; i++) {
        TRY(grid_put_cluster(g, x + i, y, grid_line(g, GRID_LINE_HORIZONTAL), 1, style));
    }
    TRY(grid_put_cluster(g, x + width - 1, y, grid_line(g, RIGHT[kind]), 1, style));
    if (label.len > 0 && width > 6) {
        TRY(grid_put_text_within(g, x + 2, y, width - 4, label, style, &used));
    }
    if (tail.len > 0) {
        i32 tail_width = (i32)grapheme_str_width(tail, g->ambiguous_wide);
        if (used + tail_width + 6 <= width) {
            TRY(grid_put_text_within(g, x + width - 2 - tail_width, y, tail_width, tail, style,
                                     NULL));
        }
    }
    return CX_OK;
}

Status grid_put_frame(Grid *g, i32 x, i32 y, i32 width, i32 height, Str title, Style style) {
    i32 i;
    if (height < 2) return CX_OK;
    TRY(grid_put_rule(g, x, y, width, GRID_RULE_TOP, title, (Str){0}, style));
    for (i = 1; i < height - 1; i++) {
        TRY(grid_put_cluster(g, x, y + i, grid_line(g, GRID_LINE_VERTICAL), 1, style));
        TRY(grid_put_cluster(g, x + width - 1, y + i, grid_line(g, GRID_LINE_VERTICAL), 1, style));
    }
    return grid_put_rule(g, x, y + height - 1, width, GRID_RULE_BOTTOM, (Str){0}, (Str){0}, style);
}
