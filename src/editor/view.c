#include "editor/view.h"

#include <stdio.h>

#include "core/grapheme.h"
#include "core/num.h"
#include "core/regex.h"
#include "core/text.h"
#include "core/textobject.h"
#include "core/utf8.h"
#include "core/wrap.h"
#include "editor/cursor.h"
#include "prof/prof.h"

#define GUTTER_MIN_DIGITS 3
// The columns the text must be left with for the gutter to be drawn.
#define GUTTER_TEXT_MIN 4

// Columns taken by the gutter for this text in a view `width` wide: a column
// for a diagnostic's mark, the line numbers, and a space before the text; or
// none, when the text would be left with fewer than GUTTER_TEXT_MIN columns.
static i32 view_gutter_width(Rope text, i32 width) {
    isize lines = rope_line_count(text);
    i32 digits = 1;
    while (lines >= 10) {
        lines /= 10;
        digits++;
    }
    if (digits < GUTTER_MIN_DIGITS) digits = GUTTER_MIN_DIGITS;
    digits += 2; // the mark, the number, a space before the text
    return width - digits >= GUTTER_TEXT_MIN ? digits : 0;
}

i32 view_margin(i32 height, i32 scrolloff) {
    i32 most = height > 0 ? (height - 1) / 2 : 0;
    return scrolloff < most ? scrolloff : most;
}

i32 view_wrap_width(Rope text, i32 width) {
    i32 text_width = width - view_gutter_width(text, width);
    return text_width > 1 ? text_width : 1;
}

// The row starts `v` has found in a line, for `d`'s text as it is now: those
// that a change since has reached, or that were found for other columns, are
// forgotten.
static WrapRows *view_rows(View *v, const Document *d, i32 wrap_at, i32 tab_width) {
    if (v->rows_wrap_width != wrap_at || v->rows_tab_width != tab_width) {
        v->rows = (WrapRows){.walked = v->rows.walked};
    } else {
        wrap_rows_forget(&v->rows, d->text, document_unchanged_before(d, v->rows_changes));
    }
    v->rows_changes = d->changes;
    v->rows_wrap_width = wrap_at;
    v->rows_tab_width = tab_width;
    return &v->rows;
}

// With soft wrap: where the view's first row starts, in the text as it is
// now. That is the row holding the byte `top_offset` into `top_line`, which
// is a row start unless the text or the width has changed since the view
// was scrolled; the last line if the text has fewer lines now.
static isize wrap_top(View *v, const Document *d, i32 wrap_at, i32 tab_width) {
    Rope text = d->text;
    isize start = rope_line_to_byte(text, num_min(v->top_line, text.newlines));
    isize at = num_min(start + v->top_offset, text_line_end(text, start));
    return wrap_rows_start(view_rows(v, d, wrap_at, tab_width), text, at, wrap_at, tab_width);
}

// Makes the row starting at `row` the view's first.
static void wrap_set_top(View *v, Rope text, isize row) {
    v->top_line = rope_byte_to_line(text, row);
    v->top_offset = row - rope_line_to_byte(text, v->top_line);
}

// True if what `v` worked out of the text (View) still holds for `d`'s
// text and `tab_width`.
static bool view_knows(const View *v, const Document *d, i32 tab_width) {
    return v->known && v->known_tab_width == tab_width &&
           document_unchanged_before(d, v->known_changes) >= v->known_to;
}

// Steps from `pos`, at column `*io_column` of its line, over whole clusters
// of the line until `stop` (no further than the line's end) or the first
// cluster that reaches past column `target`, which is then the one that
// covers it. Returns where it stopped, its column in `*io_column`.
static isize walk_line(Rope text, isize pos, isize stop, isize target, i32 tab_width,
                       isize *io_column) {
    isize column = *io_column;
    while (pos < stop) {
        isize next = text_next_grapheme(text, pos);
        isize columns = text_cluster_columns(text, pos, next, column, tab_width);
        if (column + columns > target) break;
        column += columns;
        pos = next;
    }
    *io_column = column;
    return pos;
}

// Steps back from `*io_pos`, at column `*io_column` of its line, a cluster
// at a time until it is at `to_pos` or at a column no greater than
// `to_column`. False, where it got to, if it meets a tab: how wide a tab is
// depends on the column it starts at, which is not known going back.
static bool walk_back(Rope text, isize *io_pos, isize *io_column, isize to_pos, isize to_column,
                      i32 tab_width) {
    isize pos = *io_pos, column = *io_column;
    bool ok = true;
    while (pos > to_pos && column > to_column) {
        isize prev = text_prev_grapheme(text, pos);
        if (pos - prev == 1 && rope_byte_at(text, prev) == '\t') {
            ok = false;
            break;
        }
        column -= text_cluster_columns(text, prev, pos, 0, tab_width);
        pos = prev;
    }
    *io_pos = pos;
    *io_column = column;
    return ok;
}

// The column of `pos` in its line. Counted from the view's mark if `known`
// says it holds and it is in the same line: forward from it, or back from it
// when that is nearer than the line's start and crosses no tab; otherwise
// from the line's start.
static isize column_near(const View *v, bool known, Rope text, isize pos, i32 tab_width) {
    isize start = text_line_start(text, pos), at = start, column = 0;
    if (known && v->mark >= start && v->mark <= text_line_end(text, pos)) {
        if (v->mark <= pos) {
            at = v->mark;
            column = v->mark_column;
        } else if (v->mark - pos < pos - start) {
            at = v->mark;
            column = v->mark_column;
            if (walk_back(text, &at, &column, pos, -1, tab_width)) return column;
            at = start;
            column = 0;
        }
    }
    walk_line(text, at, pos, PTRDIFF_MAX, tab_width, &column);
    return column;
}

isize view_column(const View *v, const Document *d, isize pos, i32 tab_width) {
    return column_near(v, view_knows(v, d, tab_width), d->text, pos, tab_width);
}

isize view_row_hint(const View *v, const Document *d, isize pos, i32 wrap_at, i32 tab_width) {
    Rope text = d->text;
    isize start = text_line_start(text, pos), best = -1;
    isize candidates[] = {v->known_top, v->mark}, unchanged;
    usize i;
    if (!v->known || v->known_wrap_width != wrap_at || v->known_tab_width != tab_width) return -1;
    unchanged = document_unchanged_before(d, v->known_changes);
    for (i = 0; i < sizeof candidates / sizeof candidates[0]; i++) {
        isize keep = candidates[i];
        if (keep < start || keep > pos || (best >= 0 && keep >= best)) continue;
        if (unchanged >= wrap_row_extent(text, keep)) best = candidates[i];
    }
    return best;
}

isize view_wrap_move(View *v, const Document *d, isize pos, isize count, i32 wrap_at,
                     i32 tab_width, isize *goal_column) {
    if (count < 0) {
        return wrap_rows_move(view_rows(v, d, wrap_at, tab_width), d->text, pos, count, wrap_at,
                              tab_width, goal_column);
    }
    return wrap_move(d->text, pos, count, view_row_hint(v, d, pos, wrap_at, tab_width), wrap_at,
                     tab_width, goal_column);
}

void view_scroll_to(View *v, const Document *d, isize pos, i32 width, i32 height, i32 tab_width,
                    i32 scrolloff, bool wrap) {
    Rope text = d->text;
    bool known = view_knows(v, d, tab_width);
    isize line, column, columns = 1, start, at;
    i32 text_width = width - view_gutter_width(text, width);

    if (wrap) {
        i32 wrap_at = view_wrap_width(text, width);
        isize margin = view_margin(height, scrolloff);
        isize top = v->top_line <= text.newlines
                        ? rope_line_to_byte(text, v->top_line) + v->top_offset
                        : -1;
        isize row, below, rows, after, keep;
        if (!known || v->known_wrap_width != wrap_at || v->known_top != top) {
            top = wrap_top(v, d, wrap_at, tab_width);
        }
        // The cursor's row, and how many rows below the first it is: counted
        // on from the first row when that is in the cursor's line, which is
        // then not walked from its start.
        start = text_line_start(text, pos);
        row = top;
        rows = 0;
        if (top >= start && top <= pos) {
            for (at = row; wrap_step(text, &at, 1, wrap_at, tab_width) == 1 && at <= pos; rows++) {
                row = at;
            }
        } else {
            row = wrap_rows_start(view_rows(v, d, wrap_at, tab_width), text, pos, wrap_at,
                                  tab_width);
            rows = row < top ? -1 : wrap_count(text, top, pos, height, wrap_at, tab_width);
        }
        below = row;
        v->left_column = 0;
        if (height > 0) {
            WrapRows *index = view_rows(v, d, wrap_at, tab_width);
            rows = num_min(rows, height);
            after = wrap_step(text, &below, margin, wrap_at, tab_width);
            if (rows < margin && top > 0) {
                top = row;
                wrap_rows_step(index, text, &top, -margin, wrap_at, tab_width);
            } else if (rows + after > height - 1 && rows < height) {
                wrap_step(text, &top, rows + after - (height - 1), wrap_at, tab_width);
            } else if (rows + after > height - 1) {
                top = row;
                wrap_rows_step(index, text, &top, -(height - 1 - after), wrap_at, tab_width);
            }
        }
        wrap_set_top(v, text, top);
        v->mark_column = column_near(v, known, text, row, tab_width);
        v->mark = row;
        keep = wrap_row_extent(text, top);
        v->known = true;
        v->known_changes = d->changes;
        v->known_to = num_max(keep, text_next_grapheme(text, row));
        v->known_tab_width = tab_width;
        v->known_wrap_width = wrap_at;
        v->known_top = top;
        return;
    }
    v->top_offset = 0;
    line = rope_byte_to_line(text, pos);
    column = column_near(v, known, text, pos, tab_width);
    if (height > 0) {
        // Above, the text's first line stops the view; below, nothing is
        // scrolled into view for the sake of lines the text does not have.
        isize above = num_min(view_margin(height, scrolloff), line);
        isize below = num_min(view_margin(height, scrolloff), text.newlines - line);
        if (line - above < v->top_line) v->top_line = line - above;
        if (line + below >= v->top_line + height) v->top_line = line + below - height + 1;
    }
    if (text_width > 0) {
        if (pos < text_line_end(text, pos)) {
            columns = text_cluster_columns(text, pos, text_next_grapheme(text, pos), column,
                                           tab_width);
        }
        if (column + columns > v->left_column + text_width) {
            v->left_column = column + num_min(columns, text_width) - text_width;
        }
        if (column < v->left_column) v->left_column = column;
    }
    // The mark: the cluster drawn in the first column, found back from the
    // cursor, or else on from the old mark or the line's start.
    start = rope_line_to_byte(text, line);
    at = pos;
    if (!walk_back(text, &at, &column, start, v->left_column, tab_width)) {
        bool on = known && v->mark >= start && v->mark <= pos && v->mark_column <= v->left_column;
        at = on ? v->mark : start;
        column = on ? v->mark_column : 0;
    }
    v->mark = walk_line(text, at, text_line_end(text, pos), v->left_column, tab_width, &column);
    v->mark_column = column;
    v->known = true;
    v->known_changes = d->changes;
    v->known_to = text_next_grapheme(text, v->mark);
    v->known_tab_width = tab_width;
    v->known_wrap_width = 0;
    v->known_top = 0;
}

void view_scroll(View *v, const Document *d, isize rows, i32 width, i32 tab_width, bool wrap) {
    Rope text = d->text;
    if (wrap) {
        i32 wrap_at = view_wrap_width(text, width);
        isize top = wrap_top(v, d, wrap_at, tab_width);
        wrap_rows_step(view_rows(v, d, wrap_at, tab_width), text, &top, rows, wrap_at, tab_width);
        wrap_set_top(v, text, top);
        return;
    }
    v->top_line = num_clamp(v->top_line + rows, 0, text.newlines);
}

void view_align(View *v, const Document *d, isize pos, isize row, i32 width, i32 tab_width,
                bool wrap) {
    Rope text = d->text;
    if (wrap) {
        i32 wrap_at = view_wrap_width(text, width);
        WrapRows *index = view_rows(v, d, wrap_at, tab_width);
        isize top = wrap_rows_start(index, text, pos, wrap_at, tab_width);
        wrap_rows_step(index, text, &top, -row, wrap_at, tab_width);
        wrap_set_top(v, text, top);
        return;
    }
    v->top_line = num_max(rope_byte_to_line(text, pos) - row, 0);
}

isize view_row_start(View *v, const Document *d, isize row, i32 width, i32 tab_width, bool wrap) {
    Rope text = d->text;
    if (wrap) {
        i32 wrap_at = view_wrap_width(text, width);
        isize top = wrap_top(v, d, wrap_at, tab_width);
        wrap_rows_step(view_rows(v, d, wrap_at, tab_width), text, &top, row, wrap_at, tab_width);
        return top;
    }
    return rope_line_to_byte(text, num_min(v->top_line + row, text.newlines));
}

isize view_row_of(View *v, const Document *d, isize pos, isize limit, i32 width, i32 tab_width,
                  bool wrap) {
    Rope text = d->text;
    if (wrap) {
        i32 wrap_at = view_wrap_width(text, width);
        isize top = wrap_top(v, d, wrap_at, tab_width), row;
        if (pos >= top) return wrap_count(text, top, pos, limit, wrap_at, tab_width);
        row = wrap_rows_start(view_rows(v, d, wrap_at, tab_width), text, pos, wrap_at, tab_width);
        return -wrap_count(text, row, top, limit, wrap_at, tab_width);
    }
    return num_clamp(rope_byte_to_line(text, pos) - v->top_line, -limit, limit);
}

void view_center_column(View *v, Rope text, isize pos, i32 width, i32 tab_width) {
    i32 text_width = width - view_gutter_width(text, width);
    isize column = text_column_at(text, pos, tab_width);
    v->left_column = num_max(column - num_max(text_width, 0) / 2, 0);
}

isize view_byte_at(View *v, const Document *d, i32 width, i32 tab_width, i32 column, i32 row,
                   bool wrap) {
    Rope text = d->text;
    isize line = num_min(v->top_line + row, text.newlines);
    isize pos = rope_line_to_byte(text, line);
    isize end = text_line_end(text, pos);
    isize target = v->left_column + num_max(column - view_gutter_width(text, width), 0);
    isize at = 0;

    ASSERT(column >= 0 && row >= 0);
    if (wrap) {
        return wrap_at_column(text, view_row_start(v, d, row, width, tab_width, true),
                              num_max(column - view_gutter_width(text, width), 0),
                              view_wrap_width(text, width), tab_width);
    }
    while (pos < end) {
        isize next = text_next_grapheme(text, pos);
        at += text_cluster_columns(text, pos, next, at, tab_width);
        if (target < at) return pos;
        pos = next;
    }
    return end;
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

// A byte of `marks`: the most severe diagnostic over a byte of text in its
// low four bits, and in the bits above them the tags of all that cover it.
// No diagnostic: what it holds where nothing is said.
#define NO_DIAGNOSTIC 0x0F
#define MARK_SEVERITY(mark) ((mark) & 0x0F)

// What else a cell is, besides its selection, its scope and its diagnostic:
// the bits of a cell_style's `layers`.
enum {
    LAYER_CURSORLINE = 1 << 0, // on the primary cursor's line, with the cursorline setting
    LAYER_RULER = 1 << 1,      // in a column of the rulers setting
    LAYER_SEARCH = 1 << 2,     // in a match of the last search
    LAYER_MATCH = 1 << 3       // the partner of the bracket under the primary cursor
};

// `style` with `over` laid on it as a syntax style is: its foreground, where
// it is not the default, and its attributes added.
static Style style_tint(Style style, Style over) {
    if (over.fg != COLOR_DEFAULT) style.fg = over.fg;
    style.attrs |= over.attrs;
    return style;
}

// The style of a cell: what the selection makes of it (unselected text is
// the cursor line's and the ruler's, laid over the text's own), with the
// colour of what the text is, then what is said of it, then a search's
// match where nothing is selected, and last the bracket that pairs with
// the cursor's. A cursor's cell keeps its own look.
static Style cell_style(const Theme *theme, CellKind kind, Scope scope, u8 diagnostic,
                        u32 layers) {
    Style style = theme->text;
    switch (kind) {
    case CELL_TEXT:
        if (layers & LAYER_CURSORLINE) style = style_over(style, theme->cursorline);
        if (layers & LAYER_RULER) style = style_over(style, theme->ruler);
        break;
    case CELL_SELECTED: style = theme->selection; break;
    case CELL_CURSOR: return theme->cursor_secondary;
    case CELL_CURSOR_PRIMARY: return theme->cursor;
    }
    style = style_tint(style, theme->syntax[scope]);
    if (MARK_SEVERITY(diagnostic) < DIAGNOSTIC_SEVERITY_COUNT) {
        style = style_tint(style, theme->diagnostic_text[MARK_SEVERITY(diagnostic)]);
    }
    if (diagnostic & (DIAGNOSTIC_TAG_UNNECESSARY << 4)) {
        style = style_tint(style, theme->diagnostic_unnecessary);
    }
    if (diagnostic & (DIAGNOSTIC_TAG_DEPRECATED << 4)) {
        style = style_tint(style, theme->diagnostic_deprecated);
    }
    if ((layers & LAYER_SEARCH) && kind == CELL_TEXT) {
        style = style_over(style, theme->search_match);
    }
    if (layers & LAYER_MATCH) style = style_over(style, theme->cursor_match);
    return style;
}

// The most severe diagnostic over each byte from `from` to `to`, `to`
// itself included (the end of the last row, which may be the end of the
// text), or NO_DIAGNOSTIC; NULL if nothing is said of any of them. One that
// covers no text is shown on the character where it is, which may be a
// line break or the end of the text.
static u8 *visible_diagnostics(const Document *d, Arena *a, isize from, isize to) {
    const Diagnostics *list = &d->diagnostics;
    usize size = (usize)(to - from + 1);
    u8 *marks = NULL;
    isize i, k;
    for (i = diagnostics_first_reaching(list, from); i < list->count && list->items[i].from <= to;
         i++) {
        const Diagnostic *item = &list->items[i];
        isize start = item->from, end = item->to > item->from ? item->to : item->from + 1;
        if (end <= from) continue;
        if (!marks) {
            marks = arena_push(a, size, 1);
            if (!marks) return NULL; // drawn without them
            memset(marks, NO_DIAGNOSTIC, size);
        }
        start = num_max(start, from);
        end = num_min(end, to + 1);
        for (k = start; k < end; k++) {
            u8 mark = marks[k - from];
            u8 severity = (u8)item->severity < MARK_SEVERITY(mark) ? (u8)item->severity
                                                                   : (u8)MARK_SEVERITY(mark);
            marks[k - from] = (u8)((mark & 0xF0) | (item->tags << 4) | severity);
        }
    }
    return marks;
}

// The bytes before `from` a search is shown, for `^`, `\b` and look-behind.
#define VIEW_MATCH_BEHIND 64

// Where the matches of `re` lie among the bytes of `text` from `from` to
// `to`: a byte for each, 1 inside a match and 0 elsewhere; NULL if there is
// none. The pattern sees those bytes and up to VIEW_MATCH_BEHIND of the
// line before them, so a match that begins before `from` or reaches past
// `to` is not found. CX_ERR_BUSY if the pattern takes too long on them
// (regex_find).
static Status visible_matches(Regex *re, Arena *a, Rope text, isize from, isize to, u8 **out) {
    isize before = num_max(text_line_start(text, from),
                           text_cluster_start(text, num_max(from - VIEW_MATCH_BEHIND, 0)));
    Str flat;
    u8 *found = NULL;
    isize at = from - before, start = 0, end = 0;
    bool more = true;
    Status st;
    PROF_ZONE("view_search_matches");
    *out = NULL;
    st = rope_slice(a, text, before, to, &flat);
    while (st == CX_OK && more) {
        st = regex_find(re, flat, at, &more, &start, &end);
        if (st != CX_OK || !more) break;
        if (!found) found = arena_push_zero(a, (usize)(to - from), 1);
        if (!found) st = CX_ERR_OOM;
        if (found) memset(found + start - (from - before), 1, (usize)(end - start));
        at = end > start ? end : end + 1;
        more = at <= flat.len;
    }
    PROF_ZONE_END();
    if (st == CX_OK) *out = found;
    return st;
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
    // Over the same bytes: where the last search matches, or NULL.
    u8 *found;
    isize match; // the partner of the bracket under the primary cursor, or -1
    // The primary cursor's line, from its start to its line break.
    isize cursor_line_from;
    isize cursor_line_to;
    // For indent guides on blank lines: the columns of indentation of the
    // nearest line above that is not blank (-1 until known), and of the
    // nearest below, which is line `guide_below_line` (-1 until looked for).
    isize guide_above;
    isize guide_below;
    isize guide_below_line;
    isize left; // the first text column shown: the view's, without soft wrap; else 0
    // With trailing whitespace shown: where line `marked_line` (-1 for
    // none yet) starts its trailing blanks, kept for its later rows.
    isize marked_line;
    isize marked_from;
    bool known; // what the view worked out of the text holds (view_knows)
    // The next of the options' labels not yet passed, and for each label the
    // cell it is drawn at, as two numbers (x, y), or -1 for none; NULL
    // without labels.
    isize label_next;
    i32 *label_cells;
} ViewFrame;

// Where the line starting at `start` is drawn from without soft wrap: the
// cluster in the view's first column, or the line's end if it is shorter,
// with its column in `*out_column`. Goes on from the view's mark where that
// holds and is in this line, else from the line's start.
static isize left_edge(const ViewFrame *f, isize start, isize *out_column) {
    const View *v = f->v;
    Rope text = f->d->text;
    isize end = text_line_end(text, start), at = start;
    *out_column = 0;
    if (f->known && v->mark >= start && v->mark <= end && v->mark_column <= f->left) {
        at = v->mark;
        *out_column = v->mark_column;
    }
    return walk_line(text, at, end, f->left, f->options.tab_width, out_column);
}

// The bytes the rows of a view `height` rows tall draw: from the first
// drawn in its first row to the end of its last row (the end of the last
// row's line, if the row holds it), and no more than
// VIEW_HIGHLIGHT_MAX_BYTES. What colour, diagnostics and search matches are
// worked out over.
static void visible_bytes(const ViewFrame *f, i32 height, isize *out_from, isize *out_to) {
    const View *v = f->v;
    Rope text = f->d->text;
    i32 tab_width = f->options.tab_width;
    isize from, to, start, end, column;
    *out_from = *out_to = 0;
    if (height <= 0 || v->top_line > text.newlines) return;
    if (f->options.wrap) {
        i32 room = f->text_width;
        from = rope_line_to_byte(text, v->top_line) + v->top_offset;
        to = from;
        wrap_step(text, &to, height - 1, f->text_width, tab_width);
        start = text_line_start(text, to);
        end = text_line_end(text, start);
        if (to > start) room -= wrap_prefix(text, start, f->text_width, tab_width);
        wrap_row(text, to, end, room, tab_width, &to);
    } else {
        from = left_edge(f, rope_line_to_byte(text, v->top_line), &column);
        start = rope_line_to_byte(text, num_min(v->top_line + height - 1, text.newlines));
        end = text_line_end(text, start);
        to = left_edge(f, start, &column);
        to = walk_line(text, to, end, f->left + f->text_width, tab_width, &column);
        if (to < end) to = text_next_grapheme(text, to);
    }
    *out_from = from;
    *out_to = num_min(to, from + (isize)VIEW_HIGHLIGHT_MAX_BYTES);
}

void view_visible_range(const View *v, Document *d, i32 width, i32 height, i32 tab_width,
                        bool wrap, isize *out_from, isize *out_to) {
    ViewFrame frame = {.v = v,
                       .d = d,
                       .options = {.tab_width = tab_width, .wrap = wrap},
                       .text_width = width - view_gutter_width(d->text, width),
                       .left = wrap ? 0 : v->left_column,
                       .known = view_knows(v, d, tab_width)};
    *out_from = *out_to = 0;
    if (frame.text_width > 0) visible_bytes(&frame, height, out_from, out_to);
}

// A blank line's indent guides are looked for no further than this many
// lines away on either side.
#define GUIDE_LOOK_LINES 100

// The columns of indentation of the nearest line that is not blank, looking
// from `line` by `step` (1 or -1) at no more than GUIDE_LOOK_LINES lines; 0
// if there is none among them. `*out_line` is that line, or the first not
// looked at.
static isize nearest_indent(Rope text, isize line, isize step, i32 tab_width, isize *out_line) {
    isize k;
    for (k = 0; k < GUIDE_LOOK_LINES && line >= 0 && line <= text.newlines; k++, line += step) {
        isize start = rope_line_to_byte(text, line), first = text_indent_end(text, start);
        if (first < text_line_end(text, start)) {
            *out_line = line;
            return text_column_at(text, first, tab_width);
        }
    }
    *out_line = line;
    return 0;
}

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

// The look of the character at `pos`, which starts in text column
// `column`: what cell_style makes of it with all that is known of it.
static Style text_style(const ViewFrame *f, CellKind kind, isize pos, isize column) {
    Scope scope = SCOPE_NONE;
    u8 said = NO_DIAGNOSTIC;
    u32 layers = 0;
    i32 i;
    if (pos >= f->scopes_from && pos < f->scopes_to) {
        if (f->scopes) scope = (Scope)f->scopes[pos - f->scopes_from];
        if (f->found && f->found[pos - f->scopes_from]) layers |= LAYER_SEARCH;
    }
    if (f->marks && pos >= f->scopes_from && pos <= f->scopes_to) {
        said = f->marks[pos - f->scopes_from];
    }
    if (pos == f->match) layers |= LAYER_MATCH;
    if (f->options.cursorline && pos >= f->cursor_line_from && pos <= f->cursor_line_to) {
        layers |= LAYER_CURSORLINE;
    }
    for (i = 0; i < f->options.ruler_count; i++) {
        if (f->options.rulers[i] - 1 == column) layers |= LAYER_RULER;
    }
    return cell_style(f->theme, kind, scope, said, layers);
}

// One row of line `line`: its text from `from` up to `stop`, the next row's
// start, or one step past the end of the line's text, so that the line break
// itself (or the end of the document) can show a cursor or selection. On the
// line's first row (`first_row`), `from` is the line's start, or without soft wrap the
// cluster in the view's first column (left_edge), and `column` is its column
// in the line; on a continuation, `from` is the row's start (core/wrap) and
// `column` is 0, as its columns count from there. A text column `c` is
// drawn in the view's column `c + shift`: the first row is shifted left by
// the view's first column, a continuation right by its prefix.
//
// The line break, where it is not highlighted or marked, is drawn only if a
// diagnostic is shown there (visible_diagnostics), as a blank cell.
//
// What cannot be sent as it is gets a stand-in one column wide, with the
// theme's `control` laid over it: a control picture for a C0 control
// character or DEL, a dotted circle for any other cluster with no width of
// its own (a byte order mark, a stray combining mark), U+FFFD for bytes
// that are not UTF-8. A cursor on a tab covers its first column only; the
// rulers, which count the view's columns, cover every column of a tab.
// Without soft wrap, a line that runs off the left of the view is marked in
// the gutter's last column, where there is a gutter; one that runs off the
// right, in the text's last column unless a cursor is there.
//
// Blanks are drawn as the options' whitespace and indent_guides ask (see
// ViewOptions), a guide taking the place of a whitespace mark; guides only
// in a line's first row. Neither mark changes how a cursor's cell looks,
// only what it shows. A blank line has its guides drawn first, so that they
// show past the end of its text.
static Status draw_line(ViewFrame *f, i32 y, isize line, isize from, isize column, isize stop,
                        bool first_row, isize shift) {
    Rope text = f->d->text;
    isize start = rope_line_to_byte(text, line), pos = from;
    isize end = text_line_end(text, start);
    CellKind edge_kind = CELL_TEXT; // what is in the text's last column
    bool runs_off = false;
    i32 step = f->options.indent_guides;
    isize guides_to = 0;     // guides go in columns before this one
    isize marked_from = end; // blanks from here on are marked
    isize indent_end = first_row && step > 0 ? text_indent_end(text, start) : start;
    bool leading = first_row && step > 0 && from <= indent_end; // nothing but blanks yet
    bool blank_line = false;

    if (leading || f->options.whitespace == VIEW_WHITESPACE_TRAILING) {
        PROF_ZONE("view_blanks");
        if (f->options.whitespace == VIEW_WHITESPACE_TRAILING) {
            if (f->marked_line != line) f->marked_from = text_trailing_start(text, start);
            f->marked_line = line;
            marked_from = f->marked_from;
        }
        if (leading) {
            isize found;
            blank_line = indent_end == end;
            if (!blank_line) {
                f->guide_above = text_column_at(text, indent_end, f->options.tab_width);
                guides_to = f->guide_above;
            } else {
                if (f->guide_above < 0) {
                    f->guide_above =
                        nearest_indent(text, line - 1, -1, f->options.tab_width, &found);
                }
                if (f->guide_below_line <= line) {
                    f->guide_below = nearest_indent(text, line + 1, 1, f->options.tab_width,
                                                    &f->guide_below_line);
                }
                guides_to = num_min(f->guide_above, f->guide_below);
            }
        }
        PROF_ZONE_END();
    }
    if (f->options.whitespace == VIEW_WHITESPACE_ALL) marked_from = pos;
    if (blank_line) {
        isize at;
        for (at = f->left / step * step; at < guides_to; at += step) {
            isize screen = at - f->left;
            if (screen >= f->text_width) break;
            if (screen < 0) continue;
            TRY(grid_put_cluster(f->g, f->text_x + (i32)screen, y, S("\xE2\x94\x82"), 1,
                                 style_tint(text_style(f, CELL_TEXT, end, at),
                                            f->theme->indent_guide)));
        }
    }
    if (f->gutter > 0 && f->left > 0 && start < end) {
        TRY(grid_put_cluster(f->g, f->text_x - 1, y, S("<"), 1, f->theme->overflow));
    }
    while (pos <= end && pos < stop) {
        isize next = pos < end ? text_next_grapheme(text, pos) : pos;
        isize columns =
            pos < end ? text_cluster_columns(text, pos, next, column, f->options.tab_width) : 1;
        CellKind kind = walk_at(&f->walk, pos);
        i32 screen = (i32)(column + shift);
        u8 buf[64], picture[3] = {0xE2, 0x90, 0};
        Str cluster;
        i32 width;
        Style style;
        const Style *over = NULL; // laid over the cell, unless a cursor is on it
        bool blank;

        if (screen >= f->text_width) {
            runs_off = !f->options.wrap && pos < end;
            break;
        }
        while (f->label_next < f->options.label_count &&
               f->options.labels[f->label_next].pos <= pos) {
            if (f->options.labels[f->label_next].pos == pos && screen >= 0 &&
                screen + 1 < f->text_width) {
                f->label_cells[2 * f->label_next] = f->text_x + screen;
                f->label_cells[2 * f->label_next + 1] = y;
            }
            f->label_next++;
        }
        if (screen + columns >= f->text_width) edge_kind = kind;
        if (kind == CELL_CURSOR_PRIMARY && screen >= 0) {
            *f->out_cursor = (ViewCursor){f->text_x + screen, y, true};
            // In insert mode the terminal's cursor marks the spot; the
            // character under it is drawn as ordinary text.
            if (f->options.insert_mode) kind = CELL_TEXT;
        }
        if (pos == end) {
            // The line break. Nothing to draw unless it is highlighted,
            // marked or said something of.
            bool mark = f->options.whitespace == VIEW_WHITESPACE_ALL && line < text.newlines;
            bool said = f->marks && pos >= f->scopes_from && pos <= f->scopes_to &&
                        f->marks[pos - f->scopes_from] != NO_DIAGNOSTIC;
            if ((kind == CELL_TEXT && !mark && !said) || screen < 0) return CX_OK;
            style = kind == CELL_TEXT ? text_style(f, kind, pos, screen + f->left)
                                      : cell_style(f->theme, kind, SCOPE_NONE, NO_DIAGNOSTIC, 0);
            if (mark && (kind == CELL_TEXT || kind == CELL_SELECTED)) {
                style = style_tint(style, f->theme->whitespace);
            }
            return grid_put_cluster(f->g, f->text_x + screen, y,
                                    mark ? S("\xE2\x8F\x8E") : S(" "), 1, style);
        }
        cluster = text_slice(text, pos, next, buf, (isize)sizeof buf);
        width = grapheme_width(cluster);
        blank = next - pos == 1 && (cluster.ptr[0] == ' ' || cluster.ptr[0] == '\t');
        leading = leading && blank;
        if ((width == 0 && cluster.ptr[0] != '\t') || !utf8_is_valid(cluster)) {
            u8 first = cluster.ptr[0];
            if (width > 0) {
                cluster = S("\xEF\xBF\xBD");
            } else if (first < 0x20 || first == 0x7F) {
                picture[2] = first == 0x7F ? 0xA1 : (u8)(0x80 + first);
                cluster = (Str){picture, 3};
            } else {
                cluster = S("\xE2\x97\x8C");
            }
            width = 1;
            over = &f->theme->control;
        }
        if (screen < 0 || columns != width || screen + columns > f->text_width) {
            // A tab, or a character cut by the edge of the view: each column
            // it covers that is on screen, in that column's style.
            i32 c, to = (i32)num_min(screen + columns, f->text_width);
            for (c = screen < 0 ? 0 : screen; c < to; c++) {
                isize at = column + c - screen;
                CellKind cell = kind;
                Str shown = S(" ");
                over = NULL;
                if (c > screen && width == 0 &&
                    (kind == CELL_CURSOR || kind == CELL_CURSOR_PRIMARY)) {
                    const Range *r = &f->walk.selection->items[f->walk.index];
                    cell = pos >= range_from(*r) && pos < range_to(*r) ? CELL_SELECTED : CELL_TEXT;
                }
                if (leading && at < guides_to && at % step == 0) {
                    shown = S("\xE2\x94\x82");
                    over = &f->theme->indent_guide;
                } else if (blank && c == screen && pos >= marked_from) {
                    shown = S("\xE2\x86\x92");
                    over = &f->theme->whitespace;
                }
                style = text_style(f, cell, pos, c + f->left);
                if (over && (cell == CELL_TEXT || cell == CELL_SELECTED)) {
                    style = style_tint(style, *over);
                }
                TRY(grid_put_cluster(f->g, f->text_x + c, y, shown, 1, style));
            }
        } else {
            if (leading && column < guides_to && column % step == 0) {
                cluster = S("\xE2\x94\x82");
                over = &f->theme->indent_guide;
            } else if (blank && pos >= marked_from) {
                cluster = S("\xC2\xB7");
                over = &f->theme->whitespace;
            }
            style = text_style(f, kind, pos, screen + f->left);
            if (over && (kind == CELL_TEXT || kind == CELL_SELECTED)) {
                style = style_tint(style, *over);
            }
            TRY(grid_put_cluster(f->g, f->text_x + screen, y, cluster, width, style));
        }
        column += columns;
        pos = next;
    }
    if (runs_off && edge_kind != CELL_CURSOR && edge_kind != CELL_CURSOR_PRIMARY) {
        TRY(grid_put_cluster(f->g, f->text_x + f->text_width - 1, y, S(">"), 1,
                             f->theme->overflow));
    }
    return CX_OK;
}

Status view_render(const View *v, Document *d, const Selection *selection, const Theme *theme,
                   Arena *scratch, ViewOptions options, Grid *g, i32 x, i32 y, i32 width,
                   i32 height, ViewCursor *out_cursor, Status *out_highlight) {
    Rope text = d->text;
    i32 gutter = view_gutter_width(text, width);
    i32 text_width = width - gutter;
    Range primary = selection_primary(selection);
    isize primary_line = rope_byte_to_line(text, primary.head);
    isize primary_line_from = rope_line_to_byte(text, primary_line);
    ArenaMark mark = arena_mark(scratch);
    ViewFrame frame = {
        v, d,      theme,      g,          options,
        x, gutter, x + gutter, text_width, {selection, text, 0, 0, options.insert_mode},
        0, 0,      NULL,       NULL,       out_cursor,
        NULL, -1, primary_line_from, text_line_end(text, primary_line_from),
        -1,   0,  -1, options.wrap ? 0 : v->left_column, -1, 0,
        view_knows(v, d, options.tab_width), 0, NULL};
    Status st = CX_OK;
    isize line;
    i32 row, i;

    *out_cursor = (ViewCursor){0, 0, false};
    *out_highlight = CX_OK;
    grid_fill(g, x, y, width, height, theme->text);
    if (text_width <= 0) return CX_OK;
    visible_bytes(&frame, height, &frame.scopes_from, &frame.scopes_to);
    if (options.label_count > 0) {
        frame.label_cells = ARENA_ARRAY(scratch, i32, 2 * options.label_count);
        if (!frame.label_cells) {
            arena_rewind(mark);
            return CX_ERR_OOM;
        }
        memset(frame.label_cells, 0xFF, 2 * (usize)options.label_count * sizeof(i32));
    }
    frame.walk.index = selection_first_ending_at_or_after(selection, frame.scopes_from);
    walk_load(&frame.walk);
    *out_highlight = syntax_highlight(&d->syntax, scratch, text, frame.scopes_from,
                                      frame.scopes_to, &frame.scopes);
    frame.marks = visible_diagnostics(d, scratch, frame.scopes_from, frame.scopes_to);
    if (options.search) {
        // A pattern that takes too long on this text shows no matches; searching
        // with it says why.
        st = visible_matches(options.search, scratch, text, frame.scopes_from, frame.scopes_to,
                             &frame.found);
        if (st != CX_OK && st != CX_ERR_BUSY && *out_highlight == CX_OK) *out_highlight = st;
        st = CX_OK;
    }
    // The partner is looked for only among the bytes on screen, where it
    // would be drawn: a frame never reads more of the text than that.
    if (!textobject_matching_bracket(text,
                                     options.insert_mode ? primary.head : cursor_pos(text, primary),
                                     frame.scopes_from, frame.scopes_to, &frame.match)) {
        frame.match = -1;
    }

    for (row = 0, line = v->top_line; row < height && st == CX_OK; line++) {
        u32 row_layers = options.cursorline && line == primary_line ? LAYER_CURSORLINE : 0;
        Style row_style = cell_style(theme, CELL_TEXT, SCOPE_NONE, NO_DIAGNOSTIC, row_layers);
        isize start, end, from, column = 0, next = 0;
        i32 prefix;
        bool more;
        if (line > text.newlines) {
            // Past the last line: mark the row as not part of the text.
            st = grid_put_cluster(g, x, y + row, S("~"), 1, theme->past_end);
            row++;
            continue;
        }
        start = rope_line_to_byte(text, line);
        end = text_line_end(text, start);
        from = options.wrap ? start : left_edge(&frame, start, &column);
        prefix = options.wrap ? wrap_prefix(text, start, text_width, options.tab_width) : 0;
        if (options.wrap && line == v->top_line) {
            ASSERT(v->top_offset >= 0 && v->top_offset <= end - start);
            from += v->top_offset;
        }
        do {
            bool first = !options.wrap || from == start;
            more = options.wrap &&
                   wrap_row(text, from, end, first ? text_width : text_width - prefix,
                            options.tab_width, &next);
            // The cursor line and the rulers reach past the end of the text.
            if (row_layers) grid_fill(g, frame.text_x, y + row, text_width, 1, row_style);
            for (i = 0; i < options.ruler_count; i++) {
                isize at = options.rulers[i] - 1 - frame.left;
                if (at < 0 || at >= text_width) continue;
                grid_fill(g, frame.text_x + (i32)at, y + row, 1, 1,
                          cell_style(theme, CELL_TEXT, SCOPE_NONE, NO_DIAGNOSTIC,
                                     row_layers | LAYER_RULER));
            }
            if (gutter > 0 && first) st = draw_gutter(&frame, y + row, line, primary_line);
            if (st == CX_OK && !first && prefix > 0) {
                i32 mark_x = prefix > WRAP_MARK_COLUMNS ? prefix - WRAP_MARK_COLUMNS : 0;
                st = grid_put_cluster(g, frame.text_x + mark_x,
                                      y + row, S("\xE2\x86\xAA"), 1,
                                      style_over(row_style, theme->overflow));
            }
            if (st == CX_OK) {
                st = draw_line(&frame, y + row, line, from, first ? column : 0,
                               more ? next : end + 1, first, first ? -frame.left : prefix);
            }
            row++;
            from = next;
        } while (more && row < height && st == CX_OK);
    }
    for (i = 0; i < options.label_count && st == CX_OK; i++) {
        i32 cx = frame.label_cells[2 * i], cy = frame.label_cells[2 * i + 1];
        const JumpLabel *label = &options.labels[i];
        if (cx < 0) continue;
        st = grid_put_cluster(g, cx, cy, (Str){&label->text[0], 1}, 1, theme->jump_label);
        if (st == CX_OK) {
            st = grid_put_cluster(g, cx + 1, cy, (Str){&label->text[1], 1}, 1, theme->jump_label);
        }
    }
    arena_rewind(mark);
    return st;
}
