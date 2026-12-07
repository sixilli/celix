#include "editor/info_box.h"

#include "core/grapheme.h"
#include "core/num.h"
#include "core/strbuf.h"

// A space on either side of the text inside the frame, and between the
// key column and the text.
#define PAD 1
#define GAP 2

Status info_box_render(Str title, const InfoRow *rows, isize count, const Theme *theme,
                       Arena *scratch, Grid *g, i32 x, i32 y, i32 width, i32 height) {
    ArenaMark mark = arena_mark(scratch);
    isize key_width = 0, text_width = 0, i, shown;
    i32 box_width, box_height, inner, left, top;
    Status st = CX_OK;

    for (i = 0; i < count; i++) {
        key_width = num_max(key_width, grapheme_str_width(rows[i].key));
        text_width = num_max(text_width, grapheme_str_width(rows[i].text));
    }
    // Wide enough for its lines and its title; no wider than allowed.
    inner = (i32)num_max(PAD + key_width + GAP + text_width + PAD,
                         grapheme_str_width(title) + (isize)2 * PAD + 2);
    box_width = (i32)num_min(num_min(inner + 2, INFO_BOX_MAX_WIDTH), width);
    box_height = (i32)num_min(count + 2, height);
    if (count == 0 || box_width < 10 || box_height < 3) return CX_OK;
    inner = box_width - 2;
    left = x + width - box_width;
    top = y + height - box_height;
    // The rows there is room for; if not all, the last says how many more.
    shown = box_height - 2;
    if (shown < count) shown--;

    grid_fill(g, left, top, box_width, box_height, theme->info);
    TRY(grid_put_frame(g, left, top, box_width, box_height, title, theme->info));
    for (i = 0; i < shown && st == CX_OK; i++) {
        i32 row = top + 1 + (i32)i;
        i32 key_columns = (i32)num_min(key_width, inner - 2 * PAD);
        i32 text_at = PAD + key_columns + GAP;
        st = grid_put_text_within(g, left + 1 + PAD, row, key_columns, rows[i].key, theme->info_key,
                                  NULL);
        if (st == CX_OK && inner - text_at - PAD > 0) {
            st = grid_put_text_within(g, left + 1 + text_at, row, inner - text_at - PAD,
                                      rows[i].text, theme->info, NULL);
        }
    }
    if (st == CX_OK && shown < count) {
        StrBuf more;
        strbuf_init(&more, scratch);
        st = strbuf_appendf(&more, "... and %d more", (int)(count - shown));
        if (st == CX_OK) {
            st = grid_put_text_within(g, left + 1 + PAD, top + 1 + (i32)shown, inner - 2 * PAD,
                                      strbuf_str(&more), theme->info, NULL);
        }
    }
    arena_rewind(mark);
    return st;
}
