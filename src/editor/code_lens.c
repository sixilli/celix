#include "editor/code_lens.h"

#include "core/num.h"
#include "core/sort.h"
#include "core/str.h"

// Room for the lenses of one answer and their text, and for the commands of
// as many resolved one by one.
#define CODE_LENS_RESERVE MB(64)

// A lens's place, and where it was in the answer: what lenses are sorted by.
typedef struct Placed {
    isize pos;
    isize index;
} Placed;

static int compare_placed(const void *a, const void *b, void *ctx) {
    const Placed *x = a, *y = b;
    (void)ctx;
    if (x->pos != y->pos) return x->pos < y->pos ? -1 : 1;
    return x->index < y->index ? -1 : x->index > y->index;
}

Status code_lens_set(CodeLenses *l, Arena *scratch, const CodeLens *lenses, isize count) {
    ArenaMark mark = arena_mark(scratch);
    isize i, kept = num_min(count, CODE_LENS_MAX);
    Placed *order;
    Status st = CX_OK;

    code_lens_clear(l);
    if (count == 0) return CX_OK;
    if (!l->arena.base) TRY(arena_init(&l->arena, CODE_LENS_RESERVE));
    order = ARENA_ARRAY(scratch, Placed, count);
    l->items = ARENA_ARRAY(&l->arena, CodeLens, kept);
    if (!order || !l->items) st = CX_ERR_OOM;
    for (i = 0; i < count && st == CX_OK; i++) order[i] = (Placed){lenses[i].pos, i};
    if (st == CX_OK) sort_array(order, count, sizeof *order, compare_placed, NULL);
    for (i = 0; i < kept && st == CX_OK; i++) {
        const CodeLens *from = &lenses[order[i].index];
        CodeLens *to = &l->items[i];
        *to = (CodeLens){from->pos, ++l->next_id, {0}, {0}, false, false};
        st = str_copy(&l->arena, from->title, &to->title);
        if (st == CX_OK) st = str_copy(&l->arena, from->json, &to->json);
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        code_lens_clear(l);
        return st;
    }
    l->count = kept;
    l->generation++;
    return CX_OK;
}

void code_lens_clear(CodeLenses *l) {
    if (l->arena.base) arena_reset(&l->arena);
    if (l->count > 0) l->generation++;
    l->items = NULL;
    l->count = 0;
}

void code_lens_destroy(CodeLenses *l) {
    if (l->arena.base) arena_destroy(&l->arena);
    *l = (CodeLenses){0};
}

CodeLens *code_lens_find(const CodeLenses *l, u32 id) {
    isize i;
    for (i = 0; i < l->count; i++) {
        if (l->items[i].id == id) return &l->items[i];
    }
    return NULL;
}

Status code_lens_resolved(CodeLenses *l, CodeLens *lens, Str title, Str json) {
    Str kept_title, kept_json;
    lens->resolving = false;
    TRY(str_copy(&l->arena, title, &kept_title));
    TRY(str_copy(&l->arena, json, &kept_json));
    lens->title = kept_title;
    lens->json = kept_json;
    l->generation++;
    return CX_OK;
}

void code_lens_edit(CodeLenses *l, Rope before, const ChangeSet *changes) {
    ChangeMapper mapper = {changes, 0, 0, 0};
    ChangeLines lines = changeset_lines(changes, before);
    isize i, kept = 0;
    for (i = 0; i < l->count; i++) {
        CodeLens lens = l->items[i];
        if (changeset_lines_touch(&lines, lens.pos)) continue;
        lens.pos = changeset_mapper_map(&mapper, lens.pos, ASSOC_AFTER);
        l->items[kept++] = lens;
    }
    if (kept < l->count) l->generation++;
    l->count = kept;
}
