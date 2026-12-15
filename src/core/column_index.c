#include "core/column_index.h"

#include "core/num.h"
#include "core/utf8.h"

void column_index_forget(ColumnIndex *ci, isize valid_to) {
    if (ci->count == 0) return;
    if (valid_to < ci->line_start) {
        ci->count = 0;
        return;
    }
    // Whether a cluster starts at a point depends on the character there
    // and what comes before it, not on what follows.
    while (ci->count > 1 && ci->pos[ci->count - 1] + UTF8_MAX_BYTES > valid_to) ci->count--;
}

isize column_index_column(ColumnIndex *ci, Rope r, isize at, TextColumns cols) {
    isize start = text_line_start(r, at), k, pos, column;
    if (ci->count == 0 || ci->line_start != start || !text_columns_eq(ci->cols, cols)) {
        ci->count = 1;
        ci->line_start = start;
        ci->cols = cols;
        ci->step = COLUMN_INDEX_STEP;
        ci->pos[0] = start;
        ci->column[0] = 0;
    }
    k = num_min((at - start) / ci->step, ci->count - 1);
    ASSERT(k >= 0);
    pos = ci->pos[k];
    column = ci->column[k];
    while (k == ci->count - 1 && start + (k + 1) * ci->step <= at) {
        isize i;
        pos = text_column_walk(r, pos, start + (k + 1) * ci->step, PTRDIFF_MAX, cols, &column);
        if (ci->count == COLUMN_INDEX_POINTS) {
            for (i = 0; i < COLUMN_INDEX_POINTS / 2; i++) {
                ci->pos[i] = ci->pos[2 * i];
                ci->column[i] = ci->column[2 * i];
            }
            ci->count = COLUMN_INDEX_POINTS / 2;
            ci->step *= 2;
        }
        k = ci->count++;
        ci->pos[k] = pos;
        ci->column[k] = column;
    }
    text_column_walk(r, pos, at, PTRDIFF_MAX, cols, &column);
    return column;
}
