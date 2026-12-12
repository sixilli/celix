#include "core/wrap.h"

#include "core/num.h"
#include "core/text.h"

i32 wrap_prefix(Rope r, isize line_start, i32 width, TextColumns cols) {
    i32 most = width / 2;
    isize pos = line_start, column = 0;
    while (column < most && pos < r.len) {
        u8 c = rope_byte_at(r, pos);
        if (c != ' ' && c != '\t') break;
        column += text_cluster_columns(r, pos, pos + 1, column, cols);
        pos++;
    }
    return (i32)num_min(column + WRAP_MARK_COLUMNS, most);
}

bool wrap_row(Rope r, isize from, isize line_end, i32 room, TextColumns cols,
              const VirtualTexts *virt, isize *out_next) {
    TextWalk w = text_walk(r);
    isize reach = num_min(WRAP_REACH_MAX, room / 2);
    isize pos = from, column = 0, after_blank = from, blank_column = 0, index = -1;
    ASSERT(room >= 1 && from <= line_end);
    while (pos <= line_end) {
        isize extra = virtual_text_at(virt, pos, &index), columns = 1, next = pos + 1;
        bool blank = false;
        if (pos < line_end) {
            next = num_min(text_step(&w, pos, column + extra, cols, &columns), line_end);
            if (next - pos == 1) {
                u8 c = w.chunk.ptr[pos - w.chunk_start];
                blank = c == ' ' || c == '\t';
            }
        }
        columns += extra;
        if (column + columns > room && pos > from) {
            *out_next =
                !blank && after_blank > from && room - blank_column <= reach ? after_blank : pos;
            return true;
        }
        column += columns;
        if (blank) {
            after_blank = next;
            blank_column = column;
        }
        pos = next;
    }
    *out_next = line_end;
    return false;
}

// The columns a row starting at `row` has for its text.
static i32 row_room(Rope r, isize row, i32 width, TextColumns cols) {
    isize start = text_line_start(r, row);
    return row == start ? width : width - wrap_prefix(r, start, width, cols);
}

isize wrap_row_start(Rope r, isize pos, isize known, i32 width, TextColumns cols,
                     const VirtualTexts *virt) {
    isize start = text_line_start(r, pos), end = text_line_end(r, pos), next;
    isize row = known < 0 ? start : known;
    i32 continued = width - wrap_prefix(r, start, width, cols);
    i32 room = row == start ? width : continued;
    ASSERT(known < 0 || (known >= start && known <= pos));
    while (wrap_row(r, row, end, room, cols, virt, &next) && next <= pos) {
        row = next;
        room = continued;
    }
    return row;
}

// Walks the rows of the line starting at `start`, from its row starting at
// `from`, that start before `before`. Returns how many there are; the start
// of the one numbered `index`, counting from 0 at `from`, goes in `*out_row`
// if there is such a row.
static isize line_rows(Rope r, isize start, isize from, isize before, isize index, i32 width,
                       TextColumns cols, const VirtualTexts *virt, isize *out_row) {
    isize end = text_line_end(r, start), row = from, n = 0, next;
    i32 continued = width - wrap_prefix(r, start, width, cols);
    i32 room = from == start ? width : continued;
    while (row < before) {
        if (n == index) *out_row = row;
        n++;
        if (!wrap_row(r, row, end, room, cols, virt, &next)) break;
        row = next;
        room = continued;
    }
    return n;
}

// wrap_step, going up from a row of the line starting at `known`, a row
// start of the line before `*row`, with the rows before it not looked for
// unless the move needs them; negative if there is none.
static isize step_from(Rope r, isize *row, isize count, isize known, i32 width, TextColumns cols,
                       const VirtualTexts *virt) {
    isize moved = 0;
    while (moved < count) {
        isize end = text_line_end(r, *row), next;
        if (wrap_row(r, *row, end, row_room(r, *row, width, cols), cols, virt, &next)) {
            *row = next;
        } else if (end < r.len) {
            *row = text_next_line_start(r, end);
        } else {
            break;
        }
        moved++;
    }
    while (moved < -count) {
        isize start = text_line_start(r, *row), before, take, from = start;
        if (*row == start) {
            if (start == 0) break;
            *row = wrap_row_start(r, text_line_end(r, start - 1), -1, width, cols, virt);
            moved++;
            continue;
        }
        if (known > start && known < *row) from = known;
        before = line_rows(r, start, from, *row, -1, width, cols, virt, row);
        if (from != start && before < -count - moved) {
            from = start;
            before = line_rows(r, start, from, *row, -1, width, cols, virt, row);
        }
        take = num_min(before, -count - moved);
        line_rows(r, start, from, *row, before - take, width, cols, virt, row);
        moved += take;
        known = -1;
    }
    return count < 0 ? -moved : moved;
}

isize wrap_step(Rope r, isize *row, isize count, i32 width, TextColumns cols,
                const VirtualTexts *virt) {
    return step_from(r, row, count, -1, width, cols, virt);
}

isize wrap_count(Rope r, isize from, isize to, isize limit, i32 width, TextColumns cols,
                 const VirtualTexts *virt) {
    isize n = 0, row = from;
    while (n < limit) {
        isize next = row;
        if (wrap_step(r, &next, 1, width, cols, virt) == 0 || next > to) break;
        row = next;
        n++;
    }
    return n;
}

isize wrap_at_column(Rope r, isize row, isize column, i32 width, TextColumns cols,
                     const VirtualTexts *virt) {
    isize start = text_line_start(r, row), end = text_line_end(r, row), next, at = row;
    isize reached = 0, index = -1, target, columns;
    i32 shift = row == start ? 0 : wrap_prefix(r, start, width, cols);
    bool more = wrap_row(r, row, end, width - shift, cols, virt, &next);
    TextWalk w = text_walk(r);
    target = num_max(column - shift, 0);
    while (at < end) {
        isize extra = virtual_text_at(virt, at, &index);
        isize after = text_step(&w, at, reached + extra, cols, &columns);
        reached += extra + columns;
        if (reached > target) break;
        at = after;
    }
    return more && at >= next ? text_prev_grapheme(r, next) : at;
}

// wrap_move and wrap_rows_move: with `w`, rows are found by it, otherwise
// from `known`. The column aimed for is that of the character at `pos`,
// after the virtual text before it.
static isize move_rows(WrapRows *w, Rope r, isize pos, isize count, isize known, i32 width,
                       TextColumns cols, const VirtualTexts *virt, isize *goal_column) {
    isize row = w ? wrap_rows_start(w, r, pos, width, cols, virt)
                  : wrap_row_start(r, pos, known, width, cols, virt);
    isize moved;
    if (*goal_column < 0) {
        isize start = text_line_start(r, pos), at = row, column = 0, index = -1, columns;
        TextWalk walk = text_walk(r);
        while (at < pos) {
            isize extra = virtual_text_at(virt, at, &index);
            isize next = text_step(&walk, at, column + extra, cols, &columns);
            column += extra + columns;
            at = next;
        }
        column += virtual_text_at(virt, pos, &index);
        *goal_column = column + (row == start ? 0 : wrap_prefix(r, start, width, cols));
    }
    moved = w ? wrap_rows_step(w, r, &row, count, width, cols, virt)
              : step_from(r, &row, count, known, width, cols, virt);
    if (moved == 0) return pos;
    return wrap_at_column(r, row, *goal_column, width, cols, virt);
}

isize wrap_move(Rope r, isize pos, isize count, isize known, i32 width, TextColumns cols,
                const VirtualTexts *virt, isize *goal_column) {
    return move_rows(NULL, r, pos, count, known, width, cols, virt, goal_column);
}

isize wrap_rows_move(WrapRows *w, Rope r, isize pos, isize count, i32 width, TextColumns cols,
                     const VirtualTexts *virt, isize *goal_column) {
    return move_rows(w, r, pos, count, -1, width, cols, virt, goal_column);
}

isize wrap_row_extent(Rope r, isize row) {
    isize end = text_line_end(r, row), keep = row;
    int k;
    if (row == text_line_start(r, row)) return row;
    for (k = 0; k < WRAP_REACH_MAX + 2 && keep < end; k++) keep = text_next_grapheme(r, keep);
    return keep == end ? end + 1 : keep;
}

static bool row_forgotten(Rope r, isize row, isize valid_to) {
    return row > valid_to || wrap_row_extent(r, row) > valid_to;
}

static isize near_start(const WrapRows *w, isize number) {
    return w->near[number % WRAP_ROWS_NEAR];
}

void wrap_rows_forget(WrapRows *w, Rope r, isize valid_to) {
    while (w->grid_count > 0 && row_forgotten(r, w->grid[w->grid_count - 1], valid_to)) {
        w->grid_count--;
    }
    if (w->grid_count == 0) w->near_count = 0;
    while (w->near_count > 0 &&
           row_forgotten(r, near_start(w, w->near_first + w->near_count - 1), valid_to)) {
        w->near_count--;
    }
}

// Remembers that row `number` starts at `start`, a row the walk has just got to.
static void rows_note(WrapRows *w, isize number, isize start) {
    if (number == w->grid_count * w->stride) {
        if (w->grid_count == WRAP_ROWS_GRID) {
            isize i;
            for (i = 0; i < WRAP_ROWS_GRID / 2; i++) w->grid[i] = w->grid[2 * i];
            w->grid_count = WRAP_ROWS_GRID / 2;
            w->stride *= 2;
        }
        w->grid[w->grid_count++] = start;
    }
    if (number >= w->near_first && number < w->near_first + w->near_count) return;
    if (w->near_count == 0 || number != w->near_first + w->near_count) {
        w->near_first = number;
        w->near_count = 0;
    }
    if (w->near_count == WRAP_ROWS_NEAR) {
        w->near_first++;
    } else {
        w->near_count++;
    }
    w->near[number % WRAP_ROWS_NEAR] = start;
}

// Finds a row of the line `w` is for, going on from the nearest row it knows
// at or before the target: the row numbered `want`, if that is not negative,
// else the one holding `pos`. If the line has no row `want` the last. Walks a
// few rows past the one found, so that a next lookup nearby needs no walk.
// Returns the row's start, and its number in `*out_number`.
static isize rows_find(WrapRows *w, Rope r, isize pos, isize want, i32 width, TextColumns cols,
                       const VirtualTexts *virt, isize *out_number) {
    isize start = w->grid[0], end = text_line_end(r, start), row = start, number = 0, next, i;
    isize found = -1, found_number = 0, ahead = 0;
    i32 continued = width - wrap_prefix(r, start, width, cols), room;
    bool near_base = false;

    if (want >= 0) {
        if (want >= w->near_first && want < w->near_first + w->near_count) {
            *out_number = want;
            return near_start(w, want);
        }
        i = num_min(want / w->stride, w->grid_count - 1);
        row = w->grid[i];
        number = i * w->stride;
    } else {
        for (i = 0; i < w->grid_count && w->grid[i] <= pos; i++) {
            row = w->grid[i];
            number = i * w->stride;
        }
        for (i = w->near_first; i < w->near_first + w->near_count && near_start(w, i) <= pos; i++) {
            if (near_start(w, i) < row) continue;
            row = near_start(w, i);
            number = i;
            near_base = i + 1 < w->near_first + w->near_count;
        }
        if (near_base) {
            *out_number = number;
            return row;
        }
    }
    room = number == 0 ? width : continued;
    for (;;) {
        bool more;
        w->walked++;
        rows_note(w, number, row);
        more = wrap_row(r, row, end, room, cols, virt, &next);
        if (found < 0 && (want >= 0 ? number == want : !more || next > pos)) {
            found = row;
            found_number = number;
        }
        if (!more || (found >= 0 && ahead++ == WRAP_ROWS_NEAR / 2)) break;
        row = next;
        number++;
        room = continued;
    }
    *out_number = found >= 0 ? found_number : number;
    return found >= 0 ? found : row;
}

// The row holding `pos`, and its number in its line, with `w` made over if it is for another line.
static isize rows_of(WrapRows *w, Rope r, isize pos, i32 width, TextColumns cols,
                     const VirtualTexts *virt, isize *out_number) {
    isize start = text_line_start(r, pos);
    if (w->grid_count == 0 || w->grid[0] != start) {
        *w = (WrapRows){.stride = 1, .walked = w->walked};
        w->grid[0] = start;
        w->grid_count = 1;
    }
    return rows_find(w, r, pos, -1, width, cols, virt, out_number);
}

isize wrap_rows_start(WrapRows *w, Rope r, isize pos, i32 width, TextColumns cols,
                      const VirtualTexts *virt) {
    isize number;
    return rows_of(w, r, pos, width, cols, virt, &number);
}

isize wrap_rows_step(WrapRows *w, Rope r, isize *row, isize count, i32 width, TextColumns cols,
                     const VirtualTexts *virt) {
    isize moved = 0;
    if (count >= 0) return wrap_step(r, row, count, width, cols, virt);
    while (moved < -count) {
        isize start = text_line_start(r, *row), number, take;
        if (*row == start) {
            if (start == 0) break;
            *row = wrap_rows_start(w, r, text_line_end(r, start - 1), width, cols, virt);
            moved++;
            continue;
        }
        rows_of(w, r, *row, width, cols, virt, &number);
        take = num_min(number, -count - moved);
        *row = rows_find(w, r, -1, number - take, width, cols, virt, &number);
        moved += take;
    }
    return -moved;
}
