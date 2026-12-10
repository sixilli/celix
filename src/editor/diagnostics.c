#include "editor/diagnostics.h"

#include "core/num.h"
#include "core/str.h"

// Room for every list a document is sent; one list at a time is kept.
#define DIAGNOSTICS_RESERVE MB(256)

// Insertion sort by start: lists are short and mostly in order already.
static void sort_by_start(Diagnostic *items, isize count) {
    isize i, k;
    for (i = 1; i < count; i++) {
        Diagnostic item = items[i];
        for (k = i; k > 0 && items[k - 1].from > item.from; k--) items[k] = items[k - 1];
        items[k] = item;
    }
}

Status diagnostics_set(Diagnostics *d, const Diagnostic *items, isize count, isize text_len) {
    isize i;
    diagnostics_clear(d);
    if (count == 0) return CX_OK;
    if (!d->arena.base) TRY(arena_init(&d->arena, DIAGNOSTICS_RESERVE));
    d->items = ARENA_ARRAY(&d->arena, Diagnostic, count);
    if (!d->items) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        Diagnostic *to = &d->items[i];
        *to = items[i];
        to->from = num_clamp(items[i].from, 0, text_len);
        to->to = num_clamp(items[i].to, 0, text_len);
        if (to->to < to->from) to->to = to->from;
        d->longest = num_max(d->longest, num_max(to->to - to->from, 1));
        if ((u32)to->severity >= DIAGNOSTIC_SEVERITY_COUNT) to->severity = DIAGNOSTIC_ERROR;
        if (str_copy(&d->arena, items[i].message, &to->message) != CX_OK ||
            str_copy(&d->arena, items[i].source, &to->source) != CX_OK ||
            str_copy(&d->arena, items[i].said, &to->said) != CX_OK ||
            str_copy(&d->arena, items[i].code, &to->code) != CX_OK ||
            str_copy(&d->arena, items[i].data, &to->data) != CX_OK) {
            diagnostics_clear(d);
            return CX_ERR_OOM;
        }
        d->by_severity[to->severity]++;
    }
    d->count = count;
    sort_by_start(d->items, count);
    return CX_OK;
}

void diagnostics_clear(Diagnostics *d) {
    isize s;
    if (d->arena.base) arena_reset(&d->arena);
    d->items = NULL;
    d->count = 0;
    d->longest = 0;
    for (s = 0; s < DIAGNOSTIC_SEVERITY_COUNT; s++) d->by_severity[s] = 0;
}

void diagnostics_destroy(Diagnostics *d) {
    if (d->arena.base) arena_destroy(&d->arena);
    *d = (Diagnostics){0};
}

void diagnostics_map(Diagnostics *d, const ChangeSet *changes) {
    isize i;
    d->longest = d->count > 0 ? 1 : 0;
    for (i = 0; i < d->count; i++) {
        Diagnostic *item = &d->items[i];
        // Text typed at either end is not what was complained of: the
        // stretch does not grow to take it in.
        isize from = changeset_map_pos(changes, item->from, ASSOC_AFTER);
        isize to = changeset_map_pos(changes, item->to, ASSOC_BEFORE);
        item->from = from;
        item->to = to < from ? from : to;
        d->longest = num_max(d->longest, item->to - item->from);
    }
    // Mapping keeps the order of starts: nothing to sort.
}

const Diagnostic *diagnostics_at(const Diagnostics *d, isize pos) {
    const Diagnostic *best = NULL;
    isize i;
    for (i = 0; i < d->count && d->items[i].from <= pos; i++) {
        const Diagnostic *item = &d->items[i];
        bool touches = pos < item->to || item->from == pos;
        if (touches && (!best || item->severity < best->severity)) best = item;
    }
    return best;
}

const Diagnostic *diagnostics_next(const Diagnostics *d, isize pos, bool backward) {
    isize i;
    if (d->count == 0) return NULL;
    if (backward) {
        for (i = d->count - 1; i >= 0; i--) {
            if (d->items[i].from < pos) return &d->items[i];
        }
        return &d->items[d->count - 1];
    }
    for (i = 0; i < d->count; i++) {
        if (d->items[i].from > pos) return &d->items[i];
    }
    return &d->items[0];
}

// The index of the first item that starts at `from` or after; items are
// sorted by start.
static isize first_starting_at(const Diagnostics *d, isize from) {
    isize lo = 0, hi = d->count;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (d->items[mid].from < from) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

isize diagnostics_first_reaching(const Diagnostics *d, isize pos) {
    return first_starting_at(d, pos - d->longest + 1);
}

DiagnosticSeverity diagnostics_worst_in(const Diagnostics *d, isize from, isize to) {
    DiagnosticSeverity worst = DIAGNOSTIC_SEVERITY_COUNT;
    isize i;
    for (i = first_starting_at(d, from); i < d->count && d->items[i].from < to; i++) {
        if (d->items[i].severity < worst) worst = d->items[i].severity;
    }
    return worst;
}
