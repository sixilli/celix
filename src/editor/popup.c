#include "editor/popup.h"

#include "core/array.h"
#include "core/grapheme.h"
#include "core/num.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/wrap.h"
#include "editor/editor.h"

// A space between the frame's left side and the text. On the right, the
// column a line's end takes in core/wrap leaves the same.
#define PAD 1

// One row of the wrapped text: the bytes drawn in it.
typedef struct PopupRow {
    isize from;
    isize to;
} PopupRow;

static void hide(Popup *p) {
    if (!p->shown) return;
    rope_release(&p->text);
    *p = (Popup){0};
}

// Shows `text` in `p`, one of the editor's popups, in place of what it showed.
static Status show(Editor *ed, Popup *p, Str text) {
    ArenaMark mark = arena_mark(ed->scratch);
    Rope rope = {0};
    Status st;
    ASSERT(text.len > 0);
    st = text_convert_line_breaks(ed->scratch, text, TEXT_LINE_ENDING_LF, &text);
    if (st == CX_OK) st = rope_from_str(&ed->ropes, text, &rope);
    arena_rewind(mark);
    TRY(st);
    hide(p);
    p->shown = true;
    p->text = rope;
    p->doc = ed->doc;
    p->at = selection_primary(&ed->doc->selection).head;
    return CX_OK;
}

void popup_settle(Editor *ed) {
    Popup *popups[] = {&ed->popup, &ed->signature};
    usize i;
    for (i = 0; i < ARRAY_COUNT(popups); i++) {
        if (!popups[i]->shown) continue;
        popups[i]->doc = ed->doc;
        popups[i]->at = selection_primary(&ed->doc->selection).head;
    }
}

Status popup_show(Editor *ed, Str text) {
    return show(ed, &ed->popup, text);
}

Status popup_show_signature(Editor *ed, Str text, isize mark_from, isize mark_to, isize anchor) {
    Popup *p = &ed->signature;
    TRY(show(ed, p, text));
    p->mark_from = mark_from;
    p->mark_to = mark_to;
    p->anchor = anchor;
    p->window = ed->window->id;
    p->buffer = ed->buffer->id;
    return CX_OK;
}

void popup_hide(Editor *ed) {
    hide(&ed->popup);
}

void popup_hide_signature(Editor *ed) {
    hide(&ed->signature);
}

// Draws `p`, one of the editor's popups, as popup_render says.
static Status render(Editor *ed, Grid *g, ViewCursor at, Popup *p) {
    Rope r = p->text;
    const Theme *theme = &ed->theme;
    const Menu *menu = &ed->menu;
    i32 top = editor_view_top(ed), bottom = top + editor_view_height(ed);
    bool signature = p == &ed->signature;
    // The text popup beside a menu drawn in insert mode, on the side with more
    // room; the signature above the menu where the menu is above the line.
    bool beside = !signature && ed->mode == MODE_INSERT && menu->width > 0;
    i32 ceiling = signature && menu->width > 0 && menu->y < at.y ? menu->y : at.y;
    i32 right = ed->width - menu->x - menu->width;
    i32 room =
        (i32)num_min(beside ? num_max(right, menu->x) : ed->width, POPUP_WIDTH_MAX) - 2 - PAD;
    i32 width, box_width, wanted, below, above, height, x, y;
    ARRAY_OF(PopupRow) rows = {0};
    isize widest = 0, line, k;
    ArenaMark mark;
    Status st = CX_OK;

    p->rows_shown = 0;
    if (p->shown && (p->doc != ed->doc || p->at != selection_primary(&ed->doc->selection).head)) {
        hide(p);
    }
    if (!p->shown || room < 1) return CX_OK;
    if (!beside &&
        (!at.visible || (signature ? ed->mode != MODE_INSERT
                                   : ed->mode != MODE_NORMAL && ed->mode != MODE_SELECT))) {
        return CX_OK;
    }
    // As wide as the longest line and the column its end takes, if there
    // is room for that.
    for (line = 0; line < rope_line_count(r); line++) {
        isize end = text_line_end(r, rope_line_to_byte(r, line));
        widest = num_max(widest, text_column_at(r, end, POPUP_TAB_WIDTH) + 1);
    }
    width = (i32)num_min(widest, room);
    mark = arena_mark(ed->scratch);
    for (line = 0; st == CX_OK && line < rope_line_count(r); line++) {
        isize from = rope_line_to_byte(r, line), end = text_line_end(r, from), next;
        bool more;
        do {
            PopupRow row;
            more = wrap_row(r, from, end, width, POPUP_TAB_WIDTH, &next);
            row = (PopupRow){from, next};
            st = ARRAY_PUSH(ed->scratch, &rows, &row);
            from = next;
        } while (more && st == CX_OK);
    }
    if (st != CX_OK) goto done;

    wanted = (i32)num_min(rows.len, POPUP_ROWS_MAX) + 2;
    below = bottom - at.y - 1;
    above = ceiling - top;
    box_width = width + 2 + PAD;
    if (beside) {
        height = (i32)num_min(wanted, bottom - menu->y);
        y = menu->y;
        x = right >= menu->x ? menu->x + menu->width : menu->x - box_width;
    } else if (!signature && (below >= wanted || below >= above)) {
        height = (i32)num_min(wanted, below);
        y = at.y + 1;
        x = (i32)num_min(at.x, ed->width - box_width);
    } else {
        height = (i32)num_min(wanted, above);
        y = ceiling - height;
        x = (i32)num_min(at.x, ed->width - box_width);
    }
    if (height < 3) goto done;
    p->rows_shown = height - 2;
    p->rows_total = rows.len;
    p->scroll = num_max(0, num_min(p->scroll, rows.len - p->rows_shown));

    grid_fill(g, x, y, box_width, height, theme->popup);
    st = grid_put_frame(g, x, y, box_width, height, S(""), theme->popup_border);
    if (st == CX_OK && rows.len > p->rows_shown) {
        // How far down the text the box has got, in the bottom of the frame.
        StrBuf tail;
        strbuf_init(&tail, ed->scratch);
        st = strbuf_appendf(&tail, "%d/%d", (int)(p->scroll + p->rows_shown), (int)rows.len);
        if (st == CX_OK) {
            st = grid_put_rule(g, x, y + height - 1, box_width, GRID_RULE_BOTTOM, S(""),
                               strbuf_str(&tail), theme->popup_border);
        }
    }
    for (k = 0; st == CX_OK && k < p->rows_shown; k++) {
        PopupRow row = rows.items[p->scroll + k];
        isize pos = row.from, column = 0;
        // Tabs and characters with no width of their own are left blank.
        while (st == CX_OK && pos < row.to) {
            isize next = num_min(text_next_grapheme(r, pos), row.to);
            isize columns = text_cluster_columns(r, pos, next, column, POPUP_TAB_WIDTH);
            u8 buf[64];
            Str cluster = text_slice(r, pos, next, buf, (isize)sizeof buf);
            i32 cells = grapheme_width(cluster);
            bool marked = signature && pos >= p->mark_from && pos < p->mark_to;
            if (cells > 0 && column + cells <= width) {
                st = grid_put_cluster(g, x + 1 + PAD + (i32)column, y + 1 + (i32)k, cluster, cells,
                                      marked ? theme->popup_active : theme->popup);
            }
            column += columns;
            pos = next;
        }
    }
done:
    arena_rewind(mark);
    return st;
}

Status popup_render(Editor *ed, Grid *g, ViewCursor at) {
    TRY(render(ed, g, at, &ed->signature));
    return render(ed, g, at, &ed->popup);
}

Status popup_scroll_down(Editor *ed) {
    Popup *p = &ed->popup;
    p->scroll = num_min(p->scroll + num_max(1, p->rows_shown / 2),
                        num_max(0, p->rows_total - p->rows_shown));
    return CX_OK;
}

Status popup_scroll_up(Editor *ed) {
    Popup *p = &ed->popup;
    p->scroll = num_max(0, p->scroll - num_max(1, p->rows_shown / 2));
    return CX_OK;
}

Status popup_close(Editor *ed) {
    popup_hide(ed);
    return CX_OK;
}
