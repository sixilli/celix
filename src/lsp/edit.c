#include "lsp/edit.h"

#include "core/sort.h"

// A replacement and where it stood in the server's list, so that sorting
// keeps the server's order for edits at one place.
typedef struct Placed {
    TextEdit edit;
    isize index;
} Placed;

static int compare_placed(const void *a, const void *b, void *ctx) {
    const Placed *x = a, *y = b;
    (void)ctx;
    if (x->edit.from != y->edit.from) return x->edit.from < y->edit.from ? -1 : 1;
    if (x->edit.to != y->edit.to) return x->edit.to < y->edit.to ? -1 : 1;
    return x->index < y->index ? -1 : x->index > y->index;
}

Status lsp_edit_resolve(Arena *a, Rope text, LspEncoding encoding, TextLineEnding ending,
                        const LspEdit *edits, isize count, TextEdit **out) {
    Placed *placed = ARENA_ARRAY(a, Placed, count > 0 ? count : 1);
    TextEdit *result = ARENA_ARRAY(a, TextEdit, count > 0 ? count : 1);
    isize i;
    *out = NULL;
    if (!placed || !result) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        Placed *p = &placed[i];
        p->index = i;
        p->edit.from = lsp_position_offset(text, edits[i].range.start, encoding);
        p->edit.to = lsp_position_offset(text, edits[i].range.end, encoding);
        if (p->edit.to < p->edit.from) return CX_ERR_INVALID_ARG;
        TRY(text_convert_line_breaks(a, edits[i].text, ending, &p->edit.text));
    }
    sort_array(placed, count, sizeof *placed, compare_placed, NULL);
    for (i = 0; i < count; i++) {
        if (i > 0 && placed[i].edit.from < result[i - 1].to) return CX_ERR_INVALID_ARG;
        result[i] = placed[i].edit;
    }
    *out = result;
    return CX_OK;
}
