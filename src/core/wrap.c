#include "core/wrap.h"

#include "core/num.h"
#include "core/text.h"

i32 wrap_prefix(Rope r, isize line_start, i32 width, i32 tab_width) {
    i32 most = width / 2;
    isize pos = line_start, column = 0;
    while (column < most && pos < r.len) {
        u8 c = rope_byte_at(r, pos);
        if (c != ' ' && c != '\t') break;
        column += text_cluster_columns(r, pos, pos + 1, column, tab_width);
        pos++;
    }
    return (i32)num_min(column + WRAP_MARK_COLUMNS, most);
}

bool wrap_row(Rope r, isize from, isize line_end, i32 room, i32 tab_width, isize *out_next) {
    isize reach = num_min(WRAP_REACH_MAX, room / 2);
    isize pos = from, column = 0, after_blank = from, blank_column = 0;
    ASSERT(room >= 1 && from <= line_end);
    while (pos <= line_end) {
        isize next = pos < line_end ? num_min(text_next_grapheme(r, pos), line_end) : pos + 1;
        isize columns =
            pos < line_end ? text_cluster_columns(r, pos, next, column, tab_width) : 1;
        bool blank = false;
        if (pos < line_end && next - pos == 1) {
            u8 c = rope_byte_at(r, pos);
            blank = c == ' ' || c == '\t';
        }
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
static i32 row_room(Rope r, isize row, i32 width, i32 tab_width) {
    isize start = text_line_start(r, row);
    return row == start ? width : width - wrap_prefix(r, start, width, tab_width);
}

isize wrap_row_start(Rope r, isize pos, i32 width, i32 tab_width) {
    isize start = text_line_start(r, pos), end = text_line_end(r, pos), row = start, next;
    i32 room = width, continued = width - wrap_prefix(r, start, width, tab_width);
    while (wrap_row(r, row, end, room, tab_width, &next) && next <= pos) {
        row = next;
        room = continued;
    }
    return row;
}

// Walks the rows of the line starting at `start` that start before
// `before`. Returns how many there are; the start of the one numbered
// `index`, counting from 0, goes in `*out_row` if there is such a row.
static isize line_rows(Rope r, isize start, isize before, isize index, i32 width, i32 tab_width,
                       isize *out_row) {
    isize end = text_line_end(r, start), row = start, n = 0, next;
    i32 room = width, continued = width - wrap_prefix(r, start, width, tab_width);
    while (row < before) {
        if (n == index) *out_row = row;
        n++;
        if (!wrap_row(r, row, end, room, tab_width, &next)) break;
        row = next;
        room = continued;
    }
    return n;
}

isize wrap_step(Rope r, isize *row, isize count, i32 width, i32 tab_width) {
    isize moved = 0;
    while (moved < count) {
        isize end = text_line_end(r, *row), next;
        if (wrap_row(r, *row, end, row_room(r, *row, width, tab_width), tab_width, &next)) {
            *row = next;
        } else if (end < r.len) {
            *row = text_next_line_start(r, end);
        } else {
            break;
        }
        moved++;
    }
    while (moved < -count) {
        isize start = text_line_start(r, *row), before, take;
        if (*row == start) {
            if (start == 0) break;
            *row = wrap_row_start(r, text_line_end(r, start - 1), width, tab_width);
            moved++;
            continue;
        }
        before = line_rows(r, start, *row, -1, width, tab_width, row);
        take = num_min(before, -count - moved);
        line_rows(r, start, *row, before - take, width, tab_width, row);
        moved += take;
    }
    return count < 0 ? -moved : moved;
}

isize wrap_count(Rope r, isize from, isize to, isize limit, i32 width, i32 tab_width) {
    isize n = 0, row = from;
    while (n < limit) {
        isize next = row;
        if (wrap_step(r, &next, 1, width, tab_width) == 0 || next > to) break;
        row = next;
        n++;
    }
    return n;
}

isize wrap_at_column(Rope r, isize row, isize column, i32 width, i32 tab_width) {
    isize start = text_line_start(r, row), end = text_line_end(r, row), next, at;
    i32 shift = row == start ? 0 : wrap_prefix(r, start, width, tab_width);
    bool more = wrap_row(r, row, end, width - shift, tab_width, &next);
    at = text_at_column(r, row, num_max(column - shift, 0), tab_width);
    return more && at >= next ? text_prev_grapheme(r, next) : at;
}

isize wrap_move(Rope r, isize pos, isize count, i32 width, i32 tab_width, isize *goal_column) {
    isize row = wrap_row_start(r, pos, width, tab_width);
    if (*goal_column < 0) {
        isize start = text_line_start(r, pos), at = row, column = 0;
        while (at < pos) {
            isize next = text_next_grapheme(r, at);
            column += text_cluster_columns(r, at, next, column, tab_width);
            at = next;
        }
        *goal_column = column + (row == start ? 0 : wrap_prefix(r, start, width, tab_width));
    }
    if (wrap_step(r, &row, count, width, tab_width) == 0) return pos;
    return wrap_at_column(r, row, *goal_column, width, tab_width);
}
