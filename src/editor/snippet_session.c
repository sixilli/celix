#include "editor/snippet_session.h"

#include "core/changeset.h"
#include "core/selection.h"
#include "editor/command.h"
#include "editor/editor.h"

// The selection of stop `k`: each of its places, the primary the first of
// those in the place the primary cursor was put in at. A placeholder's text is
// selected, with the head at its end.
static Status stop_selection(Editor *ed, const SnippetSession *s, isize k, Selection *out) {
    Range *ranges = ARENA_ARRAY(ed->scratch, Range, s->spans.count);
    isize i, count = 0, primary = -1;
    *out = (Selection){0};
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < s->spans.count; i++) {
        const DocumentSpan *span = &s->spans.items[i];
        if (s->stop_of[i] != k) continue;
        if (primary < 0 && i / s->per == s->primary) primary = count;
        ranges[count++] = range_new(span->from, span->to);
    }
    return selection_from_ranges(ed->scratch, ranges, count, primary, out);
}

// Moves the cursors to stop `k`, which from now on grows with what is typed
// at it; reaching the last ends the session.
static Status move_to(Editor *ed, isize k) {
    SnippetSession *s = &ed->snippet;
    Selection selection;
    isize i;
    TRY(stop_selection(ed, s, k, &selection));
    TRY(document_set_selection(ed->doc, &selection));
    s->current = k;
    for (i = 0; i < s->spans.count; i++) {
        s->spans.items[i].grows = s->stop_of[i] == k || s->stop_of[i] < 0;
    }
    if (k == s->stops - 1) snippet_session_end(ed);
    return CX_OK;
}

Status snippet_session_begin(Editor *ed, const Snippet *snippet, const isize *at, isize count,
                             isize primary) {
    SnippetSession *s = &ed->snippet;
    isize i, j, k = 0;
    snippet_session_end(ed);
    if (!s->arena.base) TRY(arena_init(&s->arena, MB(16)));
    arena_reset(&s->arena);
    s->per = snippet->count + 1;
    s->spans.count = 0;
    s->spans.items = ARENA_ARRAY(&s->arena, DocumentSpan, s->per * count);
    s->stop_of = ARENA_ARRAY(&s->arena, isize, s->per * count);
    if (!s->spans.items || !s->stop_of) return CX_ERR_OOM;
    for (j = 0; j < count; j++) {
        for (i = 0, k = 0; i < snippet->count; i++) {
            const SnippetStop *stop = &snippet->stops[i];
            if (i > 0 && stop->number != snippet->stops[i - 1].number) k++;
            s->stop_of[s->spans.count] = k;
            s->spans.items[s->spans.count++] =
                (DocumentSpan){at[j] + stop->from, at[j] + stop->to, false};
        }
        s->stop_of[s->spans.count] = -1;
        s->spans.items[s->spans.count++] = (DocumentSpan){at[j], at[j] + snippet->text.len, true};
    }
    s->stops = k + 1;
    s->primary = primary;
    s->current = 0;
    s->window = ed->window->id;
    s->buffer = ed->buffer->id;
    s->key_state = 0;
    document_park_spans(ed->doc, &s->spans);
    s->active = true;
    return move_to(ed, 0);
}

// The spans are forgotten by the document they are parked in, unless its
// buffer has been closed, which took the document with it.
void snippet_session_end(Editor *ed) {
    SnippetSession *s = &ed->snippet;
    Buffer *b;
    if (!s->active) return;
    b = editor_buffer_by_id(ed, s->buffer);
    if (b) document_forget_spans(&b->doc, &s->spans);
    s->active = false;
}

void snippet_session_destroy(SnippetSession *s) {
    if (s->arena.base) arena_destroy(&s->arena);
    *s = (SnippetSession){0};
}

void snippet_session_follow(Editor *ed) {
    const SnippetSession *s = &ed->snippet;
    const DocumentSpan *whole;
    isize head;
    if (!s->active) return;
    if (ed->mode != MODE_INSERT || ed->window->id != s->window || ed->buffer->id != s->buffer) {
        snippet_session_end(ed);
        return;
    }
    whole = &s->spans.items[s->primary * s->per + s->per - 1];
    head = selection_primary(&ed->doc->selection).head;
    if (head < whole->from || head > whole->to) snippet_session_end(ed);
}

Status snippet_session_replace(Editor *ed) {
    const SnippetSession *s = &ed->snippet;
    const Selection *selection = &ed->doc->selection;
    Selection placed;
    Transaction t = {0};
    TextEdit *edits;
    isize i, count = 0;
    if (!s->active) return CX_OK;
    TRY(stop_selection(ed, s, s->current, &placed));
    if (!selection_eq(selection, &placed)) return CX_OK;
    edits = ARENA_ARRAY(ed->scratch, TextEdit, selection->len);
    if (!edits) return CX_ERR_OOM;
    for (i = 0; i < selection->len; i++) {
        Range r = selection->items[i];
        if (!range_is_empty(r)) edits[count++] = (TextEdit){range_from(r), range_to(r), {0}};
    }
    if (count == 0) return CX_OK;
    TRY(changeset_from_edits(ed->scratch, ed->doc->text.len, edits, count, &t.changes));
    return document_apply(ed->doc, &t);
}

Status snippet_session_next(const CommandContext *cc) {
    if (!cc->ed->snippet.active) {
        editor_message(cc->ed, false, "No snippet is being filled in");
        return CX_OK;
    }
    return move_to(cc->ed, cc->ed->snippet.current + 1);
}

Status snippet_session_previous(const CommandContext *cc) {
    const SnippetSession *s = &cc->ed->snippet;
    if (!s->active) {
        editor_message(cc->ed, false, "No snippet is being filled in");
        return CX_OK;
    }
    return move_to(cc->ed, s->current > 0 ? s->current - 1 : 0);
}
