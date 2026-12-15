#include "core/selection.h"

#include "core/array.h"
#include "core/sort.h"

// Order by start, then by end.
static bool range_less(Range a, Range b) {
    isize af = range_from(a), bf = range_from(b);
    if (af != bf) return af < bf;
    return range_to(a) < range_to(b);
}

static int compare_ranges(const void *a, const void *b, void *ctx) {
    Range x = *(const Range *)a, y = *(const Range *)b;
    (void)ctx;
    if (range_less(x, y)) return -1;
    return range_less(y, x) ? 1 : 0;
}

// For a at or before b in sort order.
static bool ranges_merge(Range a, Range b) {
    isize a_to = range_to(a), b_from = range_from(b);
    if (b_from < a_to) return true;
    return b_from == a_to && (range_is_empty(a) || range_is_empty(b));
}

void selection_normalize(Selection *s) {
    Range primary = s->items[s->primary];
    isize i, last = 0;
    bool sorted = true;

    for (i = 1; i < s->len && range_apart(s->items[i - 1], s->items[i]); i++) {
    }
    if (i >= s->len) return;

    for (i = 1; i < s->len && sorted; i++) {
        if (range_less(s->items[i], s->items[i - 1])) sorted = false;
    }
    if (!sorted) sort_array(s->items, s->len, sizeof s->items[0], compare_ranges, NULL);

    for (i = 1; i < s->len; i++) {
        Range a = s->items[last], b = s->items[i];
        if (ranges_merge(a, b)) {
            isize from = range_from(a);
            isize to = range_to(a) > range_to(b) ? range_to(a) : range_to(b);
            Range direction = a;
            if (range_is_empty(a) || range_eq(b, primary)) direction = b;
            if (range_eq(a, primary)) direction = a;
            s->items[last] = range_is_forward(direction) ? range_new(from, to) : range_new(to, from);
            s->items[last].goal = direction.goal;
            // The merged range now stands for the primary if either part did.
            if (range_eq(a, primary) || range_eq(b, primary)) primary = s->items[last];
        } else {
            s->items[++last] = b;
        }
    }
    s->len = last + 1;

    s->primary = 0;
    for (i = 0; i < s->len; i++) {
        if (range_eq(s->items[i], primary)) {
            s->primary = i;
            break;
        }
    }
}

Status selection_from_ranges(Arena *a, const Range *ranges, isize count, isize primary,
                             Selection *out) {
    isize i;
    *out = (Selection){0};
    if (count < 1 || primary < 0 || primary >= count) return CX_ERR_INVALID_ARG;
    for (i = 0; i < count; i++) {
        if (ranges[i].anchor < 0 || ranges[i].head < 0) return CX_ERR_INVALID_ARG;
    }
    TRY(ARRAY_RESERVE(a, out, count));
    memcpy(out->items, ranges, (usize)count * sizeof ranges[0]);
    out->len = count;
    out->primary = primary;
    selection_normalize(out);
    return CX_OK;
}

Status selection_point(Arena *a, isize at, Selection *out) {
    Range r = range_point(at);
    return selection_from_ranges(a, &r, 1, 0, out);
}

Status selection_copy(Arena *a, const Selection *s, Selection *out) {
    *out = (Selection){0};
    TRY(ARRAY_RESERVE(a, out, s->len));
    memcpy(out->items, s->items, (usize)s->len * sizeof s->items[0]);
    out->len = s->len;
    out->primary = s->primary;
    return CX_OK;
}

bool selection_eq(const Selection *a, const Selection *b) {
    isize i;
    if (a->len != b->len || a->primary != b->primary) return false;
    for (i = 0; i < a->len; i++) {
        if (!range_eq(a->items[i], b->items[i])) return false;
    }
    return true;
}

bool selection_is_valid(const Selection *s, isize doc_len) {
    isize i;
    if (s->len < 1 || s->primary < 0 || s->primary >= s->len) return false;
    for (i = 0; i < s->len; i++) {
        if (range_from(s->items[i]) < 0 || range_to(s->items[i]) > doc_len) return false;
        if (i > 0 && !range_apart(s->items[i - 1], s->items[i])) return false;
    }
    return true;
}

isize selection_first_ending_at_or_after(const Selection *s, isize pos) {
    isize lo = 0, hi = s->len;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (range_to(s->items[mid]) < pos) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}
