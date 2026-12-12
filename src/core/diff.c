#include "core/diff.h"

// A line of one of the texts: its bytes before the line break, and whether
// it has one.
typedef struct DiffLine {
    const u8 *ptr;
    isize len;
    bool broken;
} DiffLine;

// The line of `t` that starts at `at`, which is before the text's end, and
// where the next line starts.
static DiffLine line_at(Str t, isize at, isize *out_next) {
    const u8 *nl = memchr(t.ptr + at, '\n', (usize)(t.len - at));
    DiffLine line = {t.ptr + at, 0, nl != NULL};
    isize end = nl ? nl - t.ptr : t.len;
    *out_next = nl ? end + 1 : t.len;
    if (nl && end > at && t.ptr[end - 1] == '\r') end--;
    line.len = end - at;
    return line;
}

// Where the line of `t` that ends at `end` starts, looking no further back
// than `from`, which is a line start before `end`.
static isize line_start_before(Str t, isize from, isize end) {
    isize at = end;
    if (t.ptr[at - 1] == '\n') at--;
    while (at > from && t.ptr[at - 1] != '\n') at--;
    return at;
}

static bool line_eq(DiffLine a, DiffLine b) {
    return a.broken == b.broken && a.len == b.len &&
           (a.len == 0 || memcmp(a.ptr, b.ptr, (usize)a.len) == 0);
}

static u64 line_hash(DiffLine line) {
    u64 h = 14695981039346656037ULL;
    isize i;
    for (i = 0; i < line.len; i++) h = (h ^ line.ptr[i]) * 1099511628211ULL;
    return (h ^ (u64)line.broken) * 1099511628211ULL;
}

// The lines that are the same get the same number, the others different
// ones, so that the search compares numbers.
typedef struct Interner {
    i32 *table; // a place for each hash, holding a line's number or -1
    u64 mask;
    DiffLine *lines; // by number
    u64 *hashes;
    i32 count;
} Interner;

// Numbers the lines of `t` from `from` to `to`, `n` of them, into `out`.
static void intern_lines(Interner *in, Str t, isize from, isize to, i32 *out) {
    isize at = from, i = 0;
    while (at < to) {
        DiffLine line = line_at(t, at, &at);
        u64 h = line_hash(line), slot = h & in->mask;
        i32 id;
        while ((id = in->table[slot]) >= 0) {
            if (in->hashes[id] == h && line_eq(in->lines[id], line)) break;
            slot = (slot + 1) & in->mask;
        }
        if (id < 0) {
            id = in->count++;
            in->table[slot] = id;
            in->lines[id] = line;
            in->hashes[id] = h;
        }
        out[i++] = id;
    }
}

static isize count_lines(Str t, isize from, isize to) {
    isize n = 0;
    while (from < to) {
        const u8 *nl = memchr(t.ptr + from, '\n', (usize)(to - from));
        from = nl ? nl - t.ptr + 1 : to;
        n++;
    }
    return n;
}

// The furthest a path of `d` edits reaches on diagonal `k` (x - y = k) by its
// last edit, from the furthest that `d - 1` edits reached on the diagonals
// beside it (`prev`, by (k + d - 1) / 2): a line taken from the new text
// (down from k + 1) or one left out of the old (right from k - 1), whichever
// goes further and stays inside the old text's `n` lines and the new's `m`.
// -1 if neither does. `*out_from_k` is the diagonal it came from.
static i32 furthest_move(const i32 *prev, i32 d, i32 k, i32 n, i32 m, i32 *out_from_k) {
    i32 down = k + 1 <= d - 1 ? prev[(k + d) / 2] : -1;
    i32 right = k - 1 >= -(d - 1) && prev[(k + d - 2) / 2] >= 0 ? prev[(k + d - 2) / 2] + 1 : -1;
    if (down >= 0 && down - k > m) down = -1;
    if (right > n) right = -1;
    *out_from_k = down >= right ? k + 1 : k - 1;
    return down >= right ? down : right;
}

// A run of lines the same in both, from (x0, y0) to (x1, y1).
typedef struct Snake {
    i32 x0, y0, x1, y1;
} Snake;

// The edit graph of the old lines `a[0..n)` against the new `b[0..m)`,
// searched for the shortest path (Myers, "An O(ND) Difference Algorithm").
// The runs of equal lines on it go in `*out_snakes`, in order, in `scratch`,
// and `*out_found` is true; it is false, and there are none, if finding them
// would take more than `work_limit` steps.
static Status shortest_path(Arena *scratch, const i32 *a, i32 n, const i32 *b, i32 m,
                            isize work_limit, Snake **out_snakes, i32 *out_count, bool *out_found) {
    // The furthest x reached on each diagonal, round by round, kept for
    // going back along the path: a round's diagonals are -d, -d+2, ..., d.
    i32 **rounds;
    i32 max_rounds = 1, d, k = 0, x = 0, y, from_k;
    isize work = 0;
    Snake *snakes;
    bool found = false;

    *out_snakes = NULL;
    *out_count = 0;
    *out_found = false;
    while ((isize)max_rounds * (max_rounds + 1) / 2 <= work_limit && max_rounds <= n + m) {
        max_rounds++;
    }
    rounds = ARENA_ARRAY(scratch, i32 *, max_rounds);
    if (!rounds) return CX_ERR_OOM;
    for (d = 0; d < max_rounds && !found; d++) {
        i32 *v = ARENA_ARRAY(scratch, i32, d + 1);
        if (!v) return CX_ERR_OOM;
        rounds[d] = v;
        work += d + 1;
        for (k = -d; k <= d && !found; k += 2) {
            x = d == 0 ? 0 : furthest_move(rounds[d - 1], d, k, n, m, &from_k);
            if (x >= 0) {
                for (y = x - k; x < n && y < m && a[x] == b[y]; x++, y++) work++;
            }
            v[(k + d) / 2] = x;
            found = x == n && x - k == m;
        }
        if (!found && work > work_limit) return CX_OK;
    }
    if (!found) return CX_OK;

    // Back from the end: each round's edit, and the run after it.
    d--;
    k -= 2;
    snakes = ARENA_ARRAY(scratch, Snake, d + 1);
    if (!snakes) return CX_ERR_OOM;
    *out_count = d + 1;
    x = n;
    for (; d > 0; d--) {
        i32 mid = furthest_move(rounds[d - 1], d, k, n, m, &from_k);
        snakes[d] = (Snake){mid, mid - k, x, x - k};
        x = rounds[d - 1][(from_k + d - 1) / 2];
        k = from_k;
    }
    snakes[0] = (Snake){0, 0, x, x - k};
    *out_snakes = snakes;
    *out_found = true;
    return CX_OK;
}

Status diff_lines(Arena *perm, Arena *scratch, Str old, Str new_text, isize work_limit,
                  DiffHunk **out_hunks, isize *out_count, bool *out_exact) {
    ArenaMark mark = arena_mark(scratch);
    isize op = 0, np = 0, oe = old.len, ne = new_text.len, prefix = 0, n, m, at;
    Interner in = {0};
    i32 *a_ids, *b_ids, i, count = 0, snake_count = 0;
    u64 cap = 16;
    Snake *snakes = NULL;
    DiffHunk *hunks;
    bool found = false;
    Status st = CX_OK;

    *out_hunks = NULL;
    *out_count = 0;
    *out_exact = true;
    // The lines both begin with, and then those both end with.
    while (op < oe && np < ne) {
        isize on, nn;
        if (!line_eq(line_at(old, op, &on), line_at(new_text, np, &nn))) break;
        op = on;
        np = nn;
        prefix++;
    }
    while (oe > op && ne > np) {
        isize os = line_start_before(old, op, oe), ns = line_start_before(new_text, np, ne);
        if (!line_eq(line_at(old, os, &at), line_at(new_text, ns, &at))) break;
        oe = os;
        ne = ns;
    }
    n = count_lines(old, op, oe);
    m = count_lines(new_text, np, ne);
    ASSERT(n < INT32_MAX / 2 && m < INT32_MAX / 2);
    if (n == 0 && m == 0) return CX_OK;

    if (n > 0 && m > 0) {
        while (cap < 2 * (u64)(n + m)) cap <<= 1;
        in.mask = cap - 1;
        in.table = ARENA_ARRAY(scratch, i32, cap);
        in.lines = ARENA_ARRAY(scratch, DiffLine, n + m);
        in.hashes = ARENA_ARRAY(scratch, u64, n + m);
        a_ids = ARENA_ARRAY(scratch, i32, n);
        b_ids = ARENA_ARRAY(scratch, i32, m);
        if (!in.table || !in.lines || !in.hashes || !a_ids || !b_ids) st = CX_ERR_OOM;
        if (st == CX_OK) {
            memset(in.table, 0xFF, (usize)cap * sizeof *in.table);
            intern_lines(&in, old, op, oe, a_ids);
            intern_lines(&in, new_text, np, ne, b_ids);
            st = shortest_path(scratch, a_ids, (i32)n, b_ids, (i32)m, work_limit, &snakes,
                               &snake_count, &found);
        }
    }
    // Before each run of equal lines, and after the last, at most one hunk.
    // Without a path, all of the middle is one hunk, which is exact when one
    // side of it is empty.
    for (i = 0; found && i < snake_count; i++) count += snakes[i].x1 > snakes[i].x0;
    count++;
    hunks = st == CX_OK ? ARENA_ARRAY(perm, DiffHunk, count) : NULL;
    if (!hunks) {
        arena_rewind(mark);
        return st == CX_OK ? CX_ERR_OOM : st;
    }
    if (!found) {
        hunks[0] = (DiffHunk){prefix, prefix + n, prefix, prefix + m};
        *out_exact = n == 0 || m == 0;
    } else {
        i32 px = 0, py = 0;
        count = 0;
        for (i = 0; i <= snake_count; i++) {
            Snake s = i < snake_count ? snakes[i] : (Snake){(i32)n, (i32)m, (i32)n, (i32)m};
            if (i < snake_count && s.x1 == s.x0) continue;
            if (s.x0 > px || s.y0 > py) {
                hunks[count++] = (DiffHunk){prefix + px, prefix + s.x0, prefix + py, prefix + s.y0};
            }
            px = s.x1;
            py = s.y1;
        }
    }
    arena_rewind(mark);
    *out_hunks = hunks;
    *out_count = count;
    return CX_OK;
}

// How many of the hunks start at or before line `line` of the new text.
static isize hunks_starting_by(const DiffHunk *hunks, isize count, isize line) {
    isize lo = 0, hi = count;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (hunks[mid].new_from <= line) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

DiffMark diff_mark(const DiffHunk *hunks, isize count, isize line) {
    isize at = hunks_starting_by(hunks, count, line) - 1;
    const DiffHunk *h = at >= 0 ? &hunks[at] : NULL;
    if (!h) return DIFF_MARK_NONE;
    if (line < h->new_to) return h->old_from == h->old_to ? DIFF_MARK_ADDED : DIFF_MARK_CHANGED;
    return h->new_from == line && h->new_to == line ? DIFF_MARK_REMOVED : DIFF_MARK_NONE;
}

isize diff_old_line(const DiffHunk *hunks, isize count, isize line) {
    isize at = hunks_starting_by(hunks, count, line) - 1;
    if (at < 0) return line;
    if (line < hunks[at].new_to) return -1;
    return line - hunks[at].new_to + hunks[at].old_to;
}

isize diff_hunk_near(const DiffHunk *hunks, isize count, isize line, bool forward) {
    isize at = forward ? hunks_starting_by(hunks, count, line)
                       : hunks_starting_by(hunks, count, line - 1) - 1;
    return at >= 0 && at < count ? at : -1;
}
