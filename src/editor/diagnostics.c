#include "editor/diagnostics.h"

#include "core/num.h"
#include "core/str.h"

// Room for every list a document is sent, in each of its two arenas: the list
// it has, and the one being made from it and a new report.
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

// Counts the items by severity again, and finds the longest.
static void recount(Diagnostics *d) {
    isize i;
    d->longest = 0;
    for (i = 0; i < DIAGNOSTIC_SEVERITY_COUNT; i++) d->by_severity[i] = 0;
    for (i = 0; i < d->count; i++) {
        const Diagnostic *item = &d->items[i];
        d->longest = num_max(d->longest, num_max(item->to - item->from, 1));
        d->by_severity[item->severity]++;
    }
}

// Takes the items of `owner` out of the list, where it is: their text stays
// in the arena until the next list is made.
static void drop_owner(Diagnostics *d, i32 owner) {
    isize i, n = 0;
    for (i = 0; i < d->count; i++) {
        if (d->items[i].owner != owner) d->items[n++] = d->items[i];
    }
    d->count = n;
    d->generation++;
    recount(d);
}

Status diagnostics_set(Diagnostics *d, i32 owner, const Diagnostic *items, isize count,
                       isize text_len) {
    Arena *next = &d->arenas[1 - d->current];
    Diagnostic *list = NULL;
    isize kept, i;
    Status st = CX_OK;
    drop_owner(d, owner);
    if (count == 0) return CX_OK;
    kept = d->count;
    if (!next->base) st = arena_init(next, DIAGNOSTICS_RESERVE);
    if (st == CX_OK) {
        arena_reset(next);
        list = ARENA_ARRAY(next, Diagnostic, kept + count);
        if (!list) st = CX_ERR_OOM;
    }
    for (i = 0; st == CX_OK && i < kept + count; i++) {
        const Diagnostic *from = i < kept ? &d->items[i] : &items[i - kept];
        Diagnostic *to = &list[i];
        *to = *from;
        if (i >= kept) {
            to->owner = owner;
            to->from = num_clamp(from->from, 0, text_len);
            to->to = num_clamp(from->to, 0, text_len);
            if (to->to < to->from) to->to = to->from;
            if ((u32)to->severity >= DIAGNOSTIC_SEVERITY_COUNT) to->severity = DIAGNOSTIC_ERROR;
        }
        st = str_copy(next, from->message, &to->message);
        if (st == CX_OK) st = str_copy(next, from->source, &to->source);
        if (st == CX_OK) st = str_copy(next, from->said, &to->said);
        if (st == CX_OK) st = str_copy(next, from->code, &to->code);
        if (st == CX_OK) st = str_copy(next, from->data, &to->data);
        if (st == CX_OK && from->related_count > 0) {
            LspRelated *related = ARENA_ARRAY(next, LspRelated, from->related_count);
            isize k;
            if (!related) st = CX_ERR_OOM;
            for (k = 0; st == CX_OK && k < from->related_count; k++) {
                related[k] = from->related[k];
                st = str_copy(next, related[k].location.uri, &related[k].location.uri);
                if (st == CX_OK) st = str_copy(next, related[k].message, &related[k].message);
            }
            to->related = related;
        }
    }
    if (st != CX_OK) return st;
    if (d->arenas[d->current].base) arena_reset(&d->arenas[d->current]);
    d->current = 1 - d->current;
    d->items = list;
    d->count = kept + count;
    sort_by_start(d->items, d->count);
    recount(d);
    return CX_OK;
}

const char *diagnostics_severity_name(DiagnosticSeverity severity) {
    static const char *const NAMES[DIAGNOSTIC_SEVERITY_COUNT] = {"error", "warning", "info",
                                                                 "hint"};
    ASSERT((u32)severity < DIAGNOSTIC_SEVERITY_COUNT);
    return NAMES[severity];
}

void diagnostics_clear(Diagnostics *d) {
    isize s;
    for (s = 0; s < 2; s++) {
        if (d->arenas[s].base) arena_reset(&d->arenas[s]);
    }
    if (d->count > 0) d->generation++;
    d->items = NULL;
    d->count = 0;
    d->longest = 0;
    for (s = 0; s < DIAGNOSTIC_SEVERITY_COUNT; s++) d->by_severity[s] = 0;
}

void diagnostics_destroy(Diagnostics *d) {
    isize s;
    for (s = 0; s < 2; s++) {
        if (d->arenas[s].base) arena_destroy(&d->arenas[s]);
    }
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
