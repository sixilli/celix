#include "editor/info_box.h"

#include "core/grapheme.h"
#include "core/num.h"
#include "core/strbuf.h"

// A space on either side of the text inside the frame; the columns between
// a key and its text, and between one column of lines and the next.
#define PAD 1
#define GAP 2
#define COLUMN_GAP 3

Status info_box_render(Str title, const InfoRow *rows, isize count, const Theme *theme,
                       Arena *scratch, Grid *g, i32 x, i32 y, i32 width, i32 height) {
    ArenaMark mark = arena_mark(scratch);
    isize key_width = 0, text_width = 0, i, shown, cell, columns, per;
    i32 box_width, box_height, inner, left, top;
    Status st = CX_OK;

    for (i = 0; i < count; i++) {
        key_width = num_max(key_width, grapheme_str_width(rows[i].key, g->ambiguous_wide));
        text_width = num_max(text_width, grapheme_str_width(rows[i].text, g->ambiguous_wide));
    }
    if (count == 0 || height < 3) return CX_OK;
    // One column of lines if they fit in the height; otherwise as many as
    // they need, of those the width has room for.
    cell = key_width + GAP + text_width;
    columns = num_min((count + height - 3) / (height - 2),
                      (width - 2 - 2 * PAD + COLUMN_GAP) / (cell + COLUMN_GAP));
    columns = num_max(columns, 1);
    per = num_min((count + columns - 1) / columns, height - 2);
    // The lines there is room for; if not all, the last place says how many more.
    shown = num_min(count, per * columns);
    if (shown < count) {
        StrBuf more;
        shown--;
        // Measure only the rows that will be drawn so off-screen rows do not
        // widen the key column and crowd out visible descriptions.
        key_width = 0;
        text_width = 0;
        for (i = 0; i < shown; i++) {
            key_width = num_max(key_width, grapheme_str_width(rows[i].key, g->ambiguous_wide));
            text_width = num_max(text_width, grapheme_str_width(rows[i].text, g->ambiguous_wide));
        }
        strbuf_init(&more, scratch);
        st = strbuf_appendf(&more, "... and %d more", (int)(count - shown));
        if (st != CX_OK) {
            arena_rewind(mark);
            return st;
        }
        cell = num_max(key_width + GAP + text_width,
                       grapheme_str_width(strbuf_str(&more), g->ambiguous_wide));
    }
    // Wide enough for its lines and its title; no wider than allowed.
    inner = (i32)num_max(PAD + columns * cell + (columns - 1) * COLUMN_GAP + PAD,
                         grapheme_str_width(title, g->ambiguous_wide) + (isize)2 * PAD + 2);
    box_width = (i32)num_min(inner + 2, columns > 1 ? width : num_min(INFO_BOX_MAX_WIDTH, width));
    box_height = (i32)per + 2;
    if (box_width < 10) {
        arena_rewind(mark);
        return CX_OK;
    }
    inner = box_width - 2;
    left = x + width - box_width;
    top = y + height - box_height;

    grid_fill(g, left, top, box_width, box_height, theme->info);
    st = grid_put_frame(g, left, top, box_width, box_height, title, theme->info);
    for (i = 0; i <= shown && i < per * columns && st == CX_OK; i++) {
        i32 row = top + 1 + (i32)(i % per);
        i32 at = PAD + (i32)((i / per) * (cell + COLUMN_GAP));
        i32 key_columns = (i32)num_min(key_width, inner - at - PAD);
        i32 text_at = at + key_columns + GAP;
        i32 text_columns = (i32)num_min(text_width, inner - text_at - PAD);
        if (i == shown) {
            StrBuf more;
            if (shown == count) break;
            strbuf_init(&more, scratch);
            st = strbuf_appendf(&more, "... and %d more", (int)(count - shown));
            if (st == CX_OK) {
                st = grid_put_text_within(g, left + 1 + at, row, inner - at - PAD,
                                          strbuf_str(&more), theme->info, NULL);
            }
            break;
        }
        st = grid_put_text_within(g, left + 1 + at, row, key_columns, rows[i].key, theme->info_key,
                                  NULL);
        if (st == CX_OK && text_columns > 0) {
            st = grid_put_text_within(g, left + 1 + text_at, row, text_columns, rows[i].text,
                                      theme->info, NULL);
        }
    }
    arena_rewind(mark);
    return st;
}
