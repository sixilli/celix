#include "editor/view.h"

#include <stdio.h>

#include "core/grapheme.h"
#include "core/num.h"
#include "core/text.h"
#include "editor/cursor.h"

#define GUTTER_MIN_DIGITS 3

// Columns taken by the gutter for this text: a column for a diagnostic's
// mark, the line numbers, and a space before the text.
static i32 view_gutter_width(Rope text) {
    isize lines = rope_line_count(text);
    i32 digits = 1;
    while (lines >= 10) {
        lines /= 10;
        digits++;
    }
    if (digits < GUTTER_MIN_DIGITS) digits = GUTTER_MIN_DIGITS;
    return 1 + digits + 1; // the mark, the number, a space before the text
}

i32 view_margin(i32 height, i32 scrolloff) {
    i32 most = height > 0 ? (height - 1) / 2 : 0;
    return scrolloff < most ? scrolloff : most;
}

void view_scroll_to(View *v, Rope text, isize pos, i32 width, i32 height, i32 tab_width,
                    i32 scrolloff) {
    isize line = rope_byte_to_line(text, pos);
    isize column = text_column_at(text, pos, tab_width);
    i32 text_width = width - view_gutter_width(text);

    if (height > 0) {
        // Above, the text's first line stops the view; below, nothing is
        // scrolled into view for the sake of lines the text does not have.
        isize above = num_min(view_margin(height, scrolloff), line);
        isize below = num_min(view_margin(height, scrolloff), text.newlines - line);
        if (line - above < v->top_line) v->top_line = line - above;
        if (line + below >= v->top_line + height) v->top_line = line + below - height + 1;
    }
    if (text_width > 0) {
        if (column < v->left_column) v->left_column = column;
        if (column >= v->left_column + text_width) v->left_column = column - text_width + 1;
    }
}

// Walks the selection alongside the text. As positions are visited in
// increasing order it keeps track of the range, if any, at each one.
typedef struct SelectionWalk {
    const Selection *selection;
    Rope text;
    isize index;      // the first range not yet wholly behind us
    isize cursor_pos; // where that range's cursor character starts
    bool insert_mode;
} SelectionWalk;

static void walk_load(SelectionWalk *w) {
    if (w->index < w->selection->len) {
        Range r = w->selection->items[w->index];
        w->cursor_pos = w->insert_mode ? r.head : cursor_pos(w->text, r);
    }
}

typedef enum CellKind { CELL_TEXT, CELL_SELECTED, CELL_CURSOR, CELL_CURSOR_PRIMARY } CellKind;

// What the character starting at `pos` is, as far as selections go.
static CellKind walk_at(SelectionWalk *w, isize pos) {
    const Selection *s = w->selection;
    Range r;
    // Leave behind the ranges that end at or before `pos`; an empty range
    // exactly at `pos` is still of interest.
    while (w->index < s->len) {
        r = s->items[w->index];
        if (range_to(r) > pos || (range_is_empty(r) && range_to(r) == pos)) break;
        w->index++;
        walk_load(w);
    }
    if (w->index >= s->len) return CELL_TEXT;
    r = s->items[w->index];
    if (pos == w->cursor_pos) return w->index == s->primary ? CELL_CURSOR_PRIMARY : CELL_CURSOR;
    if (pos >= range_from(r) && pos < range_to(r)) return CELL_SELECTED;
    return CELL_TEXT;
}

// No diagnostic: what a byte of `marks` holds where nothing is said.
#define NO_DIAGNOSTIC 0xFF

// The style of a cell: what the selection makes of it, with the colour of
// what the text is, and then what is said of it, laid over that. A
// cursor's cell keeps its own look.
static Style cell_style(const Theme *theme, CellKind kind, Scope scope, u8 diagnostic) {
    Style style = theme->text, syntax = theme->syntax[scope];
    switch (kind) {
    case CELL_TEXT: break;
    case CELL_SELECTED: style = theme->selection; break;
    case CELL_CURSOR: return theme->cursor_secondary;
    case CELL_CURSOR_PRIMARY: return theme->cursor;
    }
    if (syntax.fg != COLOR_DEFAULT) style.fg = syntax.fg;
    style.attrs |= syntax.attrs;
    if (diagnostic < DIAGNOSTIC_SEVERITY_COUNT) {
        Style said = theme->diagnostic_text[diagnostic];
        if (said.fg != COLOR_DEFAULT) style.fg = said.fg;
        style.attrs |= said.attrs;
    }
    return style;
}

// The most severe diagnostic over each byte from `from` to `to`, or
// NO_DIAGNOSTIC; NULL if nothing is said of any of them. One that covers
// no text is shown on the character where it is.
static u8 *visible_diagnostics(const Document *d, Arena *a, isize from, isize to) {
    const Diagnostics *list = &d->diagnostics;
    u8 *marks = NULL;
    isize i, k;
    if (list->count == 0 || to <= from) return NULL;
    for (i = 0; i < list->count && list->items[i].from < to; i++) {
        const Diagnostic *item = &list->items[i];
        isize start = item->from, end = item->to > item->from ? item->to : item->from + 1;
        if (end <= from) continue;
        if (!marks) {
            marks = arena_push(a, (usize)(to - from), 1);
            if (!marks) return NULL; // drawn without them
            memset(marks, NO_DIAGNOSTIC, (usize)(to - from));
        }
        start = num_max(start, from);
        end = num_min(end, to);
        for (k = start; k < end; k++) {
            if ((u8)item->severity < marks[k - from]) marks[k - from] = (u8)item->severity;
        }
    }
    return marks;
}

// What the syntax tree says of the text on screen: the scope of each byte
// from `*out_from`, or NULL if it says nothing.
static Status visible_scopes(const View *v, Document *d, Arena *a, i32 height, isize *out_from,
                             isize *out_to, u8 **out_scopes) {
    Rope text = d->text;
    isize last_line = v->top_line + height - 1;
    isize from, to;

    *out_scopes = NULL;
    *out_from = *out_to = 0;
    if (height <= 0 || v->top_line > text.newlines) return CX_OK;
    if (last_line > text.newlines) last_line = text.newlines;
    from = rope_line_to_byte(text, v->top_line);
    to = text_line_end(text, rope_line_to_byte(text, last_line));
    if (to - from > (isize)VIEW_HIGHLIGHT_MAX_BYTES) to = from + (isize)VIEW_HIGHLIGHT_MAX_BYTES;
    *out_from = from;
    *out_to = to;
    return syntax_highlight(&d->syntax, a, text, from, to, out_scopes);
}

// What drawing one frame needs, row after row.
typedef struct ViewFrame {
    const View *v;
    Document *d;
    const Theme *theme;
    Grid *g;
    ViewOptions options;
    i32 x;      // where the gutter starts
    i32 gutter; // its width
    i32 text_x; // where the text starts
    i32 text_width;
    SelectionWalk walk;
    // What the syntax tree and the diagnostics say of each byte from
    // `scopes_from` to `scopes_to`; NULL when they say nothing.
    isize scopes_from;
    isize scopes_to;
    u8 *scopes;
    u8 *marks;
    ViewCursor *out_cursor;
} ViewFrame;

// The gutter of a line: the mark of the worst thing said of it, in the
// first column, and its number, right-aligned against the space before
// the text.
static Status draw_gutter(ViewFrame *f, i32 y, isize line, isize cursor_line) {
    Rope text = f->d->text;
    isize start = rope_line_to_byte(text, line);
    isize next = line < text.newlines ? rope_line_to_byte(text, line + 1) : text.len + 1;
    DiagnosticSeverity worst = diagnostics_worst_in(&f->d->diagnostics, start, next);
    bool current = line == cursor_line;
    isize shown = line + 1;
    char number[24];
    int number_len;
    if (f->options.numbers != VIEW_NUMBERS_ABSOLUTE &&
        !(current && f->options.numbers == VIEW_NUMBERS_BOTH)) {
        shown = line > cursor_line ? line - cursor_line : cursor_line - line;
    }
    number_len = snprintf(number, sizeof number, "%d", (int)shown);
    TRY(grid_put_text(f->g, f->x + f->gutter - 1 - number_len, y,
                      (Str){(const u8 *)number, number_len},
                      current ? f->theme->line_number_current : f->theme->line_number, NULL));
    if (worst == DIAGNOSTIC_SEVERITY_COUNT) return CX_OK;
    return grid_put_cluster(f->g, f->x, y, S("\xE2\x97\x8F"), 1, f->theme->diagnostic[worst]);
}

// The look of the character at `pos`, as far as the syntax tree and the
// diagnostics go.
static Style text_style(const ViewFrame *f, CellKind kind, isize pos) {
    Scope scope = SCOPE_NONE;
    u8 said = NO_DIAGNOSTIC;
    if (pos >= f->scopes_from && pos < f->scopes_to) {
        if (f->scopes) scope = (Scope)f->scopes[pos - f->scopes_from];
        if (f->marks) said = f->marks[pos - f->scopes_from];
    }
    return cell_style(f->theme, kind, scope, said);
}

// The text of a line, from the view's left edge. One step past the end of
// the line's text, so that the line break itself (or the end of the
// document) can show a cursor or selection.
static Status draw_line(ViewFrame *f, i32 y, isize line) {
    Rope text = f->d->text;
    isize pos = rope_line_to_byte(text, line);
    isize end = text_line_end(text, pos), column = 0;
    while (pos <= end) {
        isize next = pos < end ? text_next_grapheme(text, pos) : pos;
        isize columns =
            pos < end ? text_cluster_columns(text, pos, next, column, f->options.tab_width) : 1;
        CellKind kind = walk_at(&f->walk, pos);
        i32 screen = (i32)(column - f->v->left_column);
        u8 buf[64];
        Str cluster;

        if (screen >= f->text_width) break; // the rest is off to the right
        if (kind == CELL_CURSOR_PRIMARY && screen >= 0) {
            *f->out_cursor = (ViewCursor){f->text_x + screen, y, true};
            // In insert mode the terminal's cursor marks the spot; the
            // character under it is drawn as ordinary text.
            if (f->options.insert_mode) kind = CELL_TEXT;
        }
        if (pos == end) {
            // The line break. Nothing to draw unless it is highlighted.
            if (kind == CELL_TEXT || screen < 0) return CX_OK;
            return grid_put_cluster(f->g, f->text_x + screen, y, S(" "), 1,
                                    cell_style(f->theme, kind, SCOPE_NONE, NO_DIAGNOSTIC));
        }
        if (columns == 0) {
            // No width of its own (a stray combining mark, a control
            // character): nothing to draw.
            pos = next;
            continue;
        }
        cluster = text_slice(text, pos, next, buf, (isize)sizeof buf);
        if (screen < 0 || columns != grapheme_width(cluster) || screen + columns > f->text_width) {
            // A tab, a character with no width of its own, or one cut by the
            // edge of the view: fill the columns it covers that are on screen.
            i32 from = screen < 0 ? 0 : screen;
            i32 to = (i32)num_min(screen + columns, f->text_width);
            if (to > from)
                grid_fill(f->g, f->text_x + from, y, to - from, 1, text_style(f, kind, pos));
        } else {
            TRY(grid_put_cluster(f->g, f->text_x + screen, y, cluster, (i32)columns,
                                 text_style(f, kind, pos)));
        }
        column += columns;
        pos = next;
    }
    return CX_OK;
}

Status view_render(const View *v, Document *d, const Theme *theme, Arena *scratch,
                   ViewOptions options, Grid *g, i32 x, i32 y, i32 width, i32 height,
                   ViewCursor *out_cursor, Status *out_highlight) {
    Rope text = d->text;
    i32 gutter = view_gutter_width(text);
    i32 text_width = width - gutter;
    isize primary_line = rope_byte_to_line(text, selection_primary(&d->selection).head);
    ArenaMark mark = arena_mark(scratch);
    ViewFrame frame = {
        v, d,      theme,      g,          options,
        x, gutter, x + gutter, text_width, {&d->selection, text, 0, 0, options.insert_mode},
        0, 0,      NULL,       NULL,       out_cursor};
    Status st = CX_OK;
    i32 row;

    *out_cursor = (ViewCursor){0, 0, false};
    *out_highlight = CX_OK;
    grid_fill(g, x, y, width, height, theme->text);
    if (text_width <= 0) return CX_OK;
    walk_load(&frame.walk);
    *out_highlight =
        visible_scopes(v, d, scratch, height, &frame.scopes_from, &frame.scopes_to, &frame.scopes);
    frame.marks = visible_diagnostics(d, scratch, frame.scopes_from, frame.scopes_to);

    for (row = 0; row < height && st == CX_OK; row++) {
        isize line = v->top_line + row;
        if (line > text.newlines) {
            // Past the last line: mark the row as not part of the text.
            st = grid_put_cluster(g, x, y + row, S("~"), 1, theme->past_end);
            continue;
        }
        st = draw_gutter(&frame, y + row, line, primary_line);
        if (st == CX_OK) st = draw_line(&frame, y + row, line);
    }
    arena_rewind(mark);
    return st;
}
