#include "core/decoration.h"

#include <string.h>

#include "core/num.h"
#include "core/sort.h"
#include "core/strbuf.h"
#include "core/virtual_text.h"

// Room for the decorations of one namespace in one document, and as much
// again for their texts.
#define DECORATION_RESERVE MB(64)
#define DECORATION_SPACE_MAX ((isize)(DECORATION_RESERVE / sizeof(Decoration)))
#define DECORATION_BLOCKS (DECORATION_SPACE_MAX / DECORATION_BLOCK + 1)
// Room for the namespaces of one document.
#define DECORATION_SPACES_RESERVE MB(1)

// How far item `i` of `sp` is from where its `from` and `to` say.
static isize shift_of(const DecorationSpace *sp, isize i) {
    return i >= sp->shifted ? sp->shift : 0;
}

// The index of the first item of `sp` that starts at `pos` or after it; the
// count if none does. Binary search.
static isize first_starting_at(const DecorationSpace *sp, isize pos) {
    isize lo = 0, hi = sp->count;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (sp->items[mid].from + shift_of(sp, mid) < pos) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

// The first item of `sp` from index `i` on and before index `end` that ends
// after `pos`; `end` if there is none. A block none of whose items can is
// passed in one step: they are in order of start, so none ends later than the
// last of them starts plus the block's longest.
static isize next_reaching(const DecorationSpace *sp, isize i, isize end, isize pos) {
    while (i < end) {
        isize block_end = num_min((i / DECORATION_BLOCK + 1) * DECORATION_BLOCK, end);
        isize last = block_end - 1;
        if (sp->items[last].from + shift_of(sp, last) + sp->longest[i / DECORATION_BLOCK] <= pos) {
            i = block_end;
            continue;
        }
        for (; i < block_end; i++) {
            if (sp->items[i].to + shift_of(sp, i) > pos) return i;
        }
    }
    return end;
}

// Finds `longest` again for the block item `at` is in and every one after it.
static void measure_from(DecorationSpace *sp, isize at) {
    isize i;
    for (i = at / DECORATION_BLOCK * DECORATION_BLOCK; i < sp->count; i++) {
        isize *longest = &sp->longest[i / DECORATION_BLOCK];
        if (i % DECORATION_BLOCK == 0) *longest = 0;
        *longest = num_max(*longest, sp->items[i].to - sp->items[i].from);
    }
}

Status decoration_add(Decorations *s, const Decoration *d, isize text_len) {
    DecorationSpace *sp = NULL;
    Decoration item = *d, *items = NULL;
    ArenaMark text_mark;
    isize i, at;
    Status st = CX_OK;

    ASSERT(d->kind < DECORATION_KIND_COUNT && d->ns >= 0);
    if (d->from < 0 || d->to < d->from || d->to > text_len) return CX_ERR_INVALID_ARG;
    for (i = 0; i < s->space_count; i++) {
        DecorationSpace *have = &s->spaces[i];
        if (have->count > 0 && have->id == d->ns) {
            sp = have;
            break;
        }
        if (have->count == 0 && !sp) sp = have;
    }
    if (!sp) {
        usize size = (usize)s->space_count * sizeof *sp;
        if (!s->arena.base) TRY(arena_init(&s->arena, DECORATION_SPACES_RESERVE));
        if (!s->spaces) {
            s->spaces = arena_push(&s->arena, sizeof *sp, _Alignof(DecorationSpace));
            if (!s->spaces) return CX_ERR_OOM;
        } else if (!arena_try_extend(&s->arena, s->spaces, size, size + sizeof *sp)) {
            return CX_ERR_OOM;
        }
        sp = &s->spaces[s->space_count++];
        *sp = (DecorationSpace){0};
    }
    if (sp->count == 0) {
        if (!sp->items_arena.base) TRY(arena_init(&sp->items_arena, DECORATION_RESERVE));
        if (!sp->text_arena.base) TRY(arena_init(&sp->text_arena, DECORATION_RESERVE));
        arena_reset(&sp->items_arena);
        arena_reset(&sp->text_arena);
        sp->id = d->ns;
        sp->items = NULL;
        sp->shifted = 0;
        sp->shift = 0;
        sp->longest = ARENA_ARRAY(&sp->text_arena, isize, DECORATION_BLOCKS);
        if (!sp->longest) return CX_ERR_OOM;
    }
    if (sp->count == DECORATION_SPACE_MAX) return CX_ERR_OOM;

    text_mark = arena_mark(&sp->text_arena);
    item.text = (Str){0};
    if (d->kind != DECORATION_STYLE) {
        bool sign = d->kind == DECORATION_SIGN;
        StrBuf text;
        i32 columns = 0;
        strbuf_init(&text, &sp->text_arena);
        st = virtual_text_append_label(&text, d->text, sign ? 1 : DECORATION_TEXT_COLUMNS_MAX,
                                       !sign, &columns);
        if (st == CX_OK && columns == 0) st = CX_ERR_INVALID_ARG;
        item.text = strbuf_str(&text);
    }
    if (st == CX_OK) {
        usize size = (usize)sp->count * sizeof item;
        if (!sp->items) {
            items = arena_push(&sp->items_arena, sizeof item, _Alignof(Decoration));
        } else if (arena_try_extend(&sp->items_arena, sp->items, size, size + sizeof item)) {
            items = sp->items;
        }
        if (!items) st = CX_ERR_OOM;
    }
    if (st != CX_OK) {
        arena_rewind(text_mark);
        return st;
    }

    // After those that start where it does: the order they were added in.
    sp->items = items;
    at = first_starting_at(sp, d->from + 1);
    memmove(&items[at + 1], &items[at], (usize)(sp->count - at) * sizeof item);
    if (at <= sp->shifted) {
        sp->shifted++;
    } else {
        item.from -= sp->shift;
        item.to -= sp->shift;
    }
    items[at] = item;
    sp->count++;
    if (d->kind == DECORATION_SIGN) {
        sp->signs++;
        s->signs++;
    }
    if (at == sp->count - 1 && at % DECORATION_BLOCK != 0) {
        isize *longest = &sp->longest[at / DECORATION_BLOCK];
        *longest = num_max(*longest, d->to - d->from);
    } else {
        measure_from(sp, at);
    }
    return CX_OK;
}

void decoration_clear(Decorations *s, i32 ns) {
    isize i;
    for (i = 0; i < s->space_count; i++) {
        DecorationSpace *sp = &s->spaces[i];
        if (sp->count == 0 || sp->id != ns) continue;
        s->signs -= sp->signs;
        sp->signs = 0;
        sp->count = 0;
    }
}

void decoration_clear_all(Decorations *s) {
    isize i;
    for (i = 0; i < s->space_count; i++) {
        s->spaces[i].signs = 0;
        s->spaces[i].count = 0;
    }
    s->signs = 0;
}

void decoration_destroy(Decorations *s) {
    isize i;
    for (i = 0; i < s->space_count; i++) {
        if (s->spaces[i].items_arena.base) arena_destroy(&s->spaces[i].items_arena);
        if (s->spaces[i].text_arena.base) arena_destroy(&s->spaces[i].text_arena);
    }
    if (s->arena.base) arena_destroy(&s->arena);
    *s = (Decorations){0};
}

// In each namespace the items fall into three stretches. Those that start
// after the last place changed only move, all by as much: the border of the
// shifted items is brought to the first of them, and the shift takes the
// change in the text's length. Those that start from the first place changed
// to the last have both ends mapped, in one walk of the changes for the
// starts and one for the ends (begun again where an end comes before the end
// before it, as with one decoration inside another). Of those that start
// before the first place changed, only the ones that reach past it are
// looked at (next_reaching), and only their ends move. The last place changed
// is looked for at the first namespace that holds anything, so that a
// document with no decorations costs no walk of the changes.
void decoration_edit(Decorations *s, const ChangeSet *changes) {
    isize first = changeset_first_change(changes), last = -1, at = 0, k, i;
    if (changeset_is_identity(changes)) return;
    for (k = 0; k < s->space_count; k++) {
        DecorationSpace *sp = &s->spaces[k];
        ChangeMapper starts = {changes, 0, 0, 0}, ends = starts;
        isize end, begin, before = 0, dropped = 0, lowest = 0, kept;
        if (sp->count == 0) continue;
        for (i = last < 0 ? 0 : changes->len; i < changes->len; i++) {
            const ChangeOp *op = &changes->items[i];
            if (op->kind != CHANGE_INSERT) at += op->len;
            if (op->kind != CHANGE_RETAIN) last = at;
        }
        end = first_starting_at(sp, last + 1);
        for (i = end; i < sp->shifted; i++) {
            sp->items[i].from -= sp->shift;
            sp->items[i].to -= sp->shift;
        }
        for (i = sp->shifted; i < end; i++) {
            sp->items[i].from += sp->shift;
            sp->items[i].to += sp->shift;
        }
        sp->shifted = end;

        begin = first_starting_at(sp, first);
        i = next_reaching(sp, 0, begin, first);
        while (i < end) {
            Decoration *item = &sp->items[i];
            isize length = item->to - item->from;
            if (i >= begin) item->from = changeset_mapper_map(&starts, item->from, ASSOC_AFTER);
            if (item->to < before) ends = (ChangeMapper){changes, 0, 0, 0};
            before = item->to;
            item->to = num_max(changeset_mapper_map(&ends, item->to, ASSOC_BEFORE), item->from);
            if (item->drop_deleted && length > 0 && item->to == item->from) {
                if (dropped == 0) lowest = i;
                dropped++;
                if (item->kind == DECORATION_SIGN) {
                    sp->signs--;
                    s->signs--;
                }
                item->kind = DECORATION_KIND_COUNT;
            } else {
                isize *longest = &sp->longest[i / DECORATION_BLOCK];
                *longest = num_max(*longest, item->to - item->from);
            }
            i = i + 1 < begin ? next_reaching(sp, i + 1, begin, first) : i + 1;
        }
        sp->shift += changes->len_after - changes->len_before;
        if (dropped == 0) continue;
        kept = lowest;
        for (i = lowest; i < sp->count; i++) {
            if (sp->items[i].kind != DECORATION_KIND_COUNT) sp->items[kept++] = sp->items[i];
        }
        sp->count = kept;
        sp->shifted -= dropped;
        measure_from(sp, lowest);
    }
}

// The order decorations are drawn over each other in.
static int compare_drawn(const void *a, const void *b, void *ctx) {
    const Decoration *x = a, *y = b;
    (void)ctx;
    if (x->priority != y->priority) return x->priority < y->priority ? -1 : 1;
    if (x->ns != y->ns) return x->ns < y->ns ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

Status decoration_collect(const Decorations *s, Arena *a, DecorationKind kind, isize from,
                          isize to, DecorationList *out) {
    Decoration *list = NULL;
    isize count = 0, k, i;
    *out = (DecorationList){0};
    for (k = 0; k < s->space_count; k++) {
        const DecorationSpace *sp = &s->spaces[k];
        bool reaching = kind == DECORATION_STYLE;
        isize first, end;
        if (sp->count == 0) continue;
        first = first_starting_at(sp, from);
        end = first_starting_at(sp, to + 1);
        i = reaching ? next_reaching(sp, 0, first, from) : first;
        while (i < end) {
            const Decoration *item = &sp->items[i];
            usize size = (usize)count * sizeof *list;
            if (item->kind == kind && (!reaching || item->to > item->from)) {
                if (!list) {
                    list = arena_push(a, sizeof *list, _Alignof(Decoration));
                } else if (!arena_try_extend(a, list, size, size + sizeof *list)) {
                    list = NULL;
                }
                if (!list) return CX_ERR_OOM;
                list[count] = *item;
                list[count].from += shift_of(sp, i);
                list[count].to += shift_of(sp, i);
                list[count].ns = sp->id;
                list[count].seq = (i32)i;
                count++;
            }
            i = reaching && i + 1 < first ? next_reaching(sp, i + 1, first, from) : i + 1;
        }
    }
    if (count > 1) sort_array(list, count, sizeof *list, compare_drawn, NULL);
    out->items = list;
    out->count = count;
    return CX_OK;
}
