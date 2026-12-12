#include "editor/semantic_tokens.h"

#include <string.h>

// Room for the tokens of one answer, and for its numbers: a 10 MB file of
// code has a few million tokens.
#define SEMANTIC_TOKENS_RESERVE MB(256)

Status semantic_tokens_set(SemanticTokens *t, const SemanticSpan *spans, isize count) {
    isize i, kept = 0, end = 0;
    semantic_tokens_clear(t);
    if (count == 0) return CX_OK;
    if (!t->arena.base) TRY(arena_init(&t->arena, SEMANTIC_TOKENS_RESERVE));
    t->items = ARENA_ARRAY(&t->arena, SemanticSpan, count);
    if (!t->items) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        SemanticSpan s = spans[i];
        if (s.from < end) s.from = end;
        if (s.to <= s.from || s.scope == 0) continue;
        t->items[kept++] = s;
        end = s.to;
    }
    t->count = kept;
    return CX_OK;
}

void semantic_tokens_clear(SemanticTokens *t) {
    if (t->arena.base) arena_reset(&t->arena);
    t->items = NULL;
    t->count = 0;
}

Status semantic_tokens_keep(SemanticTokens *t, Str id, const u32 *answer, isize count) {
    u32 *copy;
    if (t->answer_arena.base) arena_reset(&t->answer_arena);
    t->answer = NULL;
    t->answer_count = 0;
    t->answer_id_len = 0;
    t->answer_stamp++;
    if (!t->answer_arena.base) TRY(arena_init(&t->answer_arena, SEMANTIC_TOKENS_RESERVE));
    copy = ARENA_ARRAY(&t->answer_arena, u32, count > 0 ? count : 1);
    if (!copy) return CX_ERR_OOM;
    if (count > 0) memcpy(copy, answer, (usize)count * sizeof *copy);
    t->answer = copy;
    t->answer_count = count;
    if (id.len <= SEMANTIC_TOKENS_ID_MAX) {
        if (id.len > 0) memcpy(t->answer_id, id.ptr, (usize)id.len);
        t->answer_id_len = id.len;
    }
    return CX_OK;
}

void semantic_tokens_forget(SemanticTokens *t) {
    semantic_tokens_clear(t);
    if (t->answer_arena.base) arena_reset(&t->answer_arena);
    t->answer = NULL;
    t->answer_count = 0;
    t->answer_id_len = 0;
    t->answer_stamp++;
}

void semantic_tokens_destroy(SemanticTokens *t) {
    if (t->arena.base) arena_destroy(&t->arena);
    if (t->answer_arena.base) arena_destroy(&t->answer_arena);
    *t = (SemanticTokens){0};
}

void semantic_tokens_edit(SemanticTokens *t, const ChangeSet *changes) {
    ChangeMapper mapper = {changes, 0, 0, 0};
    isize i, kept = 0, op = 0, at = 0, from = -1, to = -1;
    for (i = 0; i < t->count; i++) {
        SemanticSpan s = t->items[i];
        // The next stretch of the old text that changes and does not end
        // before the token: what it deletes, or the place it inserts at.
        while (to < s.from && op < changes->len) {
            if (changes->items[op].kind == CHANGE_RETAIN) {
                at += changes->items[op++].len;
                continue;
            }
            from = at;
            for (; op < changes->len && changes->items[op].kind != CHANGE_RETAIN; op++) {
                if (changes->items[op].kind == CHANGE_DELETE) at += changes->items[op].len;
            }
            to = at;
        }
        if (from >= 0 && from <= s.to && to >= s.from) continue;
        s.from = changeset_mapper_map(&mapper, s.from, ASSOC_AFTER);
        s.to = changeset_mapper_map(&mapper, s.to, ASSOC_BEFORE);
        t->items[kept++] = s;
    }
    t->count = kept;
}

void semantic_tokens_paint(const SemanticTokens *t, u8 *scopes, isize from, isize to) {
    isize low = 0, high = t->count;
    // The first token that ends after `from`.
    while (low < high) {
        isize mid = low + (high - low) / 2;
        if (t->items[mid].to <= from) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    for (; low < t->count && t->items[low].from < to; low++) {
        const SemanticSpan *s = &t->items[low];
        isize a = s->from > from ? s->from : from, b = s->to < to ? s->to : to;
        memset(scopes + (a - from), s->scope, (usize)(b - a));
    }
}
