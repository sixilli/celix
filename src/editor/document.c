#include "editor/document.h"

#include "core/num.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/utf8.h"
#include "editor/cursor.h"
#include "lsp/uri.h"
#include "platform/file.h"
#include "platform/os.h"

#define DOCUMENT_READ_CHUNK KB(64)
// The most of a first line that is looked at for a "#!".
#define DOCUMENT_SHEBANG_MAX 256

Status document_init(Document *d, RopePool *ropes, usize history_size, i64 now_ms) {
    Status st;
    *d = (Document){0};
    d->ropes = ropes;
    d->text = rope_empty(ropes);
    d->pending_base = rope_empty(ropes);
    d->untold_base = rope_empty(ropes);
    d->line_ending = TEXT_LINE_ENDING_NATIVE;
    syntax_init(&d->syntax, NULL);

    st = arena_init(&d->meta, KB(64));
    if (st == CX_OK) st = arena_init(&d->history_arena, history_size);
    if (st == CX_OK) st = arena_init(&d->selection_arena[0], MB(64));
    if (st == CX_OK) st = arena_init(&d->selection_arena[1], MB(64));
    if (st == CX_OK) st = arena_init(&d->pending_arena[0], MB(256));
    if (st == CX_OK) st = arena_init(&d->pending_arena[1], MB(256));
    if (st == CX_OK) st = arena_init(&d->pending_before_arena, MB(64));
    if (st == CX_OK) st = history_init(&d->history, &d->history_arena, 0, now_ms);
    if (st == CX_OK) st = selection_point(&d->selection_arena[0], 0, &d->selection);
    if (st != CX_OK) document_destroy(d);
    return st;
}

void document_destroy(Document *d) {
    syntax_destroy(&d->syntax);
    if (d->ropes) {
        rope_release(&d->text);
        rope_release(&d->pending_base);
        rope_release(&d->untold_base);
    }
    diagnostics_destroy(&d->diagnostics);
    if (d->untold_arena[0].base) arena_destroy(&d->untold_arena[0]);
    if (d->untold_arena[1].base) arena_destroy(&d->untold_arena[1]);
    arena_destroy(&d->meta);
    arena_destroy(&d->history_arena);
    arena_destroy(&d->selection_arena[0]);
    arena_destroy(&d->selection_arena[1]);
    arena_destroy(&d->pending_arena[0]);
    arena_destroy(&d->pending_arena[1]);
    arena_destroy(&d->pending_before_arena);
    *d = (Document){0};
}

// Records a change to the text that began at `from` (document_unchanged_before).
static void count_change(Document *d, isize from) {
    d->change_from[d->changes % DOCUMENT_CHANGES_KEPT] = from;
    d->changes++;
}

isize document_unchanged_before(const Document *d, u64 since) {
    isize from = d->text.len;
    u64 n;
    if (d->changes - since > DOCUMENT_CHANGES_KEPT) return 0;
    for (n = since; n < d->changes; n++) {
        from = num_min(from, d->change_from[n % DOCUMENT_CHANGES_KEPT]);
    }
    return from;
}

Status document_load(Document *d, Arena *scratch, Str path, i64 now_ms, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    RopeBuilder builder;
    File file = {0};
    Rope text = rope_empty(d->ropes);
    FileStat disk;
    Status found;
    u8 *chunk;
    Status st;

    // The path first, so that a missing file can still be created on save.
    d->disk_known = false;
    arena_reset(&d->meta);
    d->uri = (Str){0};
    st = str_copy(&d->meta, path, &d->path);
    if (st != CX_OK) return ERR(err, st, "cannot remember the path");

    // Looked at before reading: if another program writes the file in
    // between, what is recorded is older than what is read, and the next
    // save stops to ask rather than overwriting.
    found = file_stat(scratch, path, &disk);
    st = file_open(scratch, path, FILE_READ, &file, err);
    if (st == CX_ERR_NOT_FOUND) {
        d->disk_known = true;
        d->disk_exists = false;
    }
    if (st != CX_OK) return st;

    rope_builder_init(&builder, d->ropes);
    chunk = arena_push(scratch, DOCUMENT_READ_CHUNK, 1);
    if (!chunk) st = CX_ERR_OOM;
    while (st == CX_OK) {
        isize n = 0;
        st = file_read(&file, chunk, DOCUMENT_READ_CHUNK, &n);
        if (st != CX_OK || n == 0) break;
        st = rope_builder_append(&builder, (Str){chunk, n});
    }
    file_close(&file);
    {
        // Always finish: it hands over the rope, or frees a partial one.
        Status finish = rope_builder_finish(&builder, &text);
        if (st == CX_OK) st = finish;
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        rope_release(&text);
        return ERR(err, st, "cannot read '%.*s': %s", (int)path.len, (const char *)path.ptr,
                   status_name(st));
    }

    // The loaded text is the document's starting point: a fresh history
    // whose root is this text, and the cursor at the top.
    arena_reset(&d->history_arena);
    st = history_init(&d->history, &d->history_arena, text.len, now_ms);
    if (st != CX_OK) {
        rope_release(&text);
        return ERR(err, st, "cannot start a history for '%.*s'", (int)path.len,
                   (const char *)path.ptr);
    }
    rope_release(&d->text);
    d->text = text;
    count_change(d, 0);
    d->language_detected_known = false;
    d->indent_known = text_detect_indent(text, &d->indent);
    d->line_ending = text_detect_line_ending(text, TEXT_LINE_ENDING_NATIVE);
    syntax_reset(&d->syntax); // nothing of the old tree holds for this text
    diagnostics_clear(&d->diagnostics); // nor of what was wrong with it
    if (d->untold_tracking) {
        // No change leads from the old text to this one: the whole of it.
        d->has_untold = true;
        d->untold_lost = true;
    }
    d->saved_revision = 0;
    d->disk_known = found == CX_OK || found == CX_ERR_NOT_FOUND;
    d->disk_exists = found == CX_OK;
    d->disk = disk;
    d->selection_slot = 0;
    arena_reset(&d->selection_arena[0]);
    return selection_point(&d->selection_arena[0], 0, &d->selection);
}

void document_set_language(Document *d, Language *language) {
    if (d->syntax.language == language) return;
    syntax_destroy(&d->syntax);
    syntax_init(&d->syntax, language);
}

Language *document_detect_language(Document *d, Languages *l) {
    if (!d->language_detected_known) {
        u8 line[DOCUMENT_SHEBANG_MAX];
        isize len = rope_line_to_byte(d->text, 1);
        if (len > DOCUMENT_SHEBANG_MAX) len = DOCUMENT_SHEBANG_MAX;
        rope_copy(d->text, 0, len, line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) len--;
        d->language_detected = languages_for_path(l, d->path, (Str){line, len});
        d->language_detected_known = true;
    }
    return d->language_detected;
}

Status document_set_path(Document *d, Str path) {
    Str copy;
    d->language_detected_known = false;
    // Copy before resetting: `path` may be the document's own.
    {
        Arena *idle = &d->selection_arena[1 - d->selection_slot];
        arena_reset(idle);
        TRY(str_copy(idle, path, &copy));
        arena_reset(&d->meta);
        d->uri = (Str){0};
        TRY(str_copy(&d->meta, copy, &d->path));
        arena_reset(idle);
    }
    d->saved_revision = -1; // no revision is known to match the new file
    d->disk_known = false;
    return CX_OK;
}

Status document_uri(Document *d, Arena *scratch, Str *out) {
    ArenaMark mark = arena_mark(scratch);
    Str full = {0}, uri = {0};
    Status st = CX_OK;
    if (d->uri.len == 0) {
        st = os_full_path(scratch, d->path, &full);
        if (st == CX_OK) st = lsp_uri_from_path(scratch, full, &uri);
        if (st == CX_OK) st = str_copy(&d->meta, uri, &d->uri);
        if (st != CX_OK) d->uri = (Str){0};
    }
    *out = d->uri;
    arena_rewind(mark);
    return st;
}

Status document_respell_path(Document *d, Str path) {
    isize saved = d->saved_revision;
    bool known = d->disk_known;
    TRY(document_set_path(d, path));
    d->saved_revision = saved;
    d->disk_known = known;
    return CX_OK;
}

Status document_track_changes(Document *d) {
    if (!d->untold_arena[0].base) TRY(arena_init(&d->untold_arena[0], MB(256)));
    if (!d->untold_arena[1].base) TRY(arena_init(&d->untold_arena[1], MB(256)));
    arena_reset(&d->untold_arena[0]);
    arena_reset(&d->untold_arena[1]);
    document_untrack_changes(d);
    d->untold_base = rope_retain(d->text);
    d->untold_tracking = true;
    return CX_OK;
}

void document_untrack_changes(Document *d) {
    rope_release(&d->untold_base);
    d->untold = (ChangeSet){0};
    d->has_untold = false;
    d->untold_lost = false;
    d->untold_tracking = false;
}

// Everything else a change to the text must reach, besides the text, the
// selection and the history: the syntax tree, the diagnostics, and the
// changes a language server is still to be told of. `d->text` is still
// the text from before the change. Nothing here can fail the edit.
static void note_change(Document *d, const ChangeSet *changes) {
    count_change(d, changeset_first_change(changes));
    syntax_edit(&d->syntax, d->text, changes);
    diagnostics_map(&d->diagnostics, changes);
    if (d->untold_tracking && !d->untold_lost) {
        Arena *idle = &d->untold_arena[1 - d->untold_slot];
        ChangeSet merged;
        Status st;
        arena_reset(idle);
        st = d->has_untold ? changeset_compose(idle, &d->untold, changes, &merged)
                           : changeset_copy(idle, changes, &merged);
        if (st == CX_OK) {
            d->untold = merged;
            d->untold_slot = 1 - d->untold_slot;
        } else {
            // Out of memory for it: the server gets the whole text instead.
            d->untold = (ChangeSet){0};
            d->untold_lost = true;
        }
        d->has_untold = true;
    }
}

// Makes `selection` (built in the idle selection arena) the current one.
static void adopt_selection(Document *d, Selection selection) {
    d->selection_slot = 1 - d->selection_slot;
    d->selection = selection;
    arena_reset(&d->selection_arena[1 - d->selection_slot]);
}

static Arena *idle_selection_arena(Document *d) {
    Arena *a = &d->selection_arena[1 - d->selection_slot];
    arena_reset(a);
    return a;
}

// Carries each parked selection through `changes` into its `mapped`, in its
// idle arena. Nothing is adopted: a failure here leaves every one as it was.
static Status map_parked(Document *d, const ChangeSet *changes) {
    DocumentSelection *s;
    for (s = d->parked; s; s = s->next_parked) {
        Arena *idle = &s->arena[1 - s->slot];
        arena_reset(idle);
        TRY(changeset_map_selection(idle, changes, &s->selection, &s->mapped));
    }
    return CX_OK;
}

// Makes each parked selection's `mapped` (map_parked) its selection, and
// carries the parked spans through `changes`, which cannot fail.
static void adopt_parked(Document *d, const ChangeSet *changes) {
    DocumentSelection *s;
    DocumentSpans *spans;
    isize i;
    for (s = d->parked; s; s = s->next_parked) {
        s->slot = 1 - s->slot;
        s->selection = s->mapped;
        s->mapped = (Selection){0};
    }
    for (spans = d->spans; spans; spans = spans->next_parked) {
        for (i = 0; i < spans->count; i++) {
            DocumentSpan *span = &spans->items[i];
            span->from =
                changeset_map_pos(changes, span->from, span->grows ? ASSOC_BEFORE : ASSOC_AFTER);
            span->to =
                changeset_map_pos(changes, span->to, span->grows ? ASSOC_AFTER : ASSOC_BEFORE);
            if (span->to < span->from) span->to = span->from;
        }
    }
}

Status document_apply(Document *d, const Transaction *t) {
    Rope next = rope_empty(d->ropes);
    Selection selection;
    ChangeSet merged = {0};
    Selection before = {0};
    bool changes_text = !changeset_is_identity(&t->changes);
    Arena *pending_idle = &d->pending_arena[1 - d->pending_slot];
    Status st;

    if (d->read_only && changes_text) return CX_ERR_READ_ONLY;
    st = transaction_apply(idle_selection_arena(d), t, d->text, &d->selection, &next, &selection);
    if (st != CX_OK) return st;

    // Fold the change into the undo step being gathered. Everything that
    // can fail happens before the document is touched.
    if (changes_text) {
        st = map_parked(d, &t->changes);
        if (st != CX_OK) {
            rope_release(&next);
            return st;
        }
        arena_reset(pending_idle);
        if (d->has_pending) {
            st = changeset_compose(pending_idle, &d->pending, &t->changes, &merged);
        } else {
            arena_reset(&d->pending_before_arena);
            st = changeset_copy(pending_idle, &t->changes, &merged);
            if (st == CX_OK) st = selection_copy(&d->pending_before_arena, &d->selection, &before);
        }
        if (st != CX_OK) {
            rope_release(&next);
            return st;
        }
        if (!d->has_pending) {
            d->pending_base = rope_retain(d->text);
            d->pending_before = before;
            d->has_pending = true;
        }
        d->pending = merged;
        d->pending_slot = 1 - d->pending_slot;
        note_change(d, &t->changes);
        adopt_parked(d, &t->changes);
    }

    rope_release(&d->text);
    d->text = next;
    adopt_selection(d, selection);
    return CX_OK;
}

Status document_set_selection(Document *d, const Selection *selection) {
    Selection copy;
    if (!selection_is_valid(selection, d->text.len)) return CX_ERR_INVALID_ARG;
    TRY(selection_copy(idle_selection_arena(d), selection, &copy));
    adopt_selection(d, copy);
    return CX_OK;
}

Status document_park_selection(Document *d, DocumentSelection *s) {
    if (!s->arena[0].base) TRY(arena_init(&s->arena[0], MB(64)));
    if (!s->arena[1].base) TRY(arena_init(&s->arena[1], MB(64)));
    arena_reset(&s->arena[0]);
    s->slot = 0;
    TRY(selection_copy(&s->arena[0], &d->selection, &s->selection));
    s->next_parked = d->parked;
    d->parked = s;
    return CX_OK;
}

Status document_unpark_selection(Document *d, DocumentSelection *s) {
    TRY(document_set_selection(d, &s->selection));
    document_forget_selection(d, s);
    return CX_OK;
}

void document_forget_selection(Document *d, DocumentSelection *s) {
    DocumentSelection **link = &d->parked;
    while (*link != s) {
        ASSERT(*link); // `s` is parked here
        link = &(*link)->next_parked;
    }
    *link = s->next_parked;
    s->next_parked = NULL;
}

void document_selection_destroy(DocumentSelection *s) {
    if (s->arena[0].base) arena_destroy(&s->arena[0]);
    if (s->arena[1].base) arena_destroy(&s->arena[1]);
    *s = (DocumentSelection){0};
}

void document_park_spans(Document *d, DocumentSpans *s) {
    isize i;
    for (i = 0; i < s->count; i++) {
        ASSERT(s->items[i].from >= 0 && s->items[i].from <= s->items[i].to &&
               s->items[i].to <= d->text.len);
    }
    s->next_parked = d->spans;
    d->spans = s;
}

void document_forget_spans(Document *d, DocumentSpans *s) {
    DocumentSpans **link = &d->spans;
    while (*link != s) {
        ASSERT(*link); // `s` is parked here
        link = &(*link)->next_parked;
    }
    *link = s->next_parked;
    s->next_parked = NULL;
}

// A history with no room left for the step is dropped and started again
// from the text before the step, with the step as its one revision; if even
// that does not fit, from the text as it is now. So the step is never lost
// for want of room, and each drop is counted in `history_drops`. Starting
// again cannot fail: resetting the arena keeps its memory committed, and the
// first revision fitted before. The saved revision survives only where it
// is the new first one. On any other failure the edits stay pending, to be
// recorded by a later commit.
Status document_commit(Document *d, i64 now_ms) {
    Status st;
    if (!d->has_pending) return CX_OK;
    st = history_commit(&d->history, &d->pending, d->pending_base, &d->pending_before,
                        &d->selection, now_ms);
    if (st == CX_ERR_OOM) {
        bool saved_before = d->saved_revision == d->history.current;
        d->history_drops++;
        arena_reset(&d->history_arena);
        TRY(history_init(&d->history, &d->history_arena, d->pending_base.len, now_ms));
        d->saved_revision = saved_before ? 0 : -1;
        st = history_commit(&d->history, &d->pending, d->pending_base, &d->pending_before,
                            &d->selection, now_ms);
        if (st == CX_ERR_OOM) {
            arena_reset(&d->history_arena);
            TRY(history_init(&d->history, &d->history_arena, d->text.len, now_ms));
            d->saved_revision = -1;
            st = CX_OK;
        }
    }
    TRY(st);
    rope_release(&d->pending_base);
    d->pending = (ChangeSet){0};
    d->pending_before = (Selection){0};
    d->has_pending = false;
    return CX_OK;
}

// Moves the document to revision `target` of its history.
static Status move_to(Document *d, Arena *scratch, isize target) {
    ArenaMark mark = arena_mark(scratch);
    ChangeSet changes;
    const Selection *recorded = NULL;
    Selection selection = {0};
    Rope next = rope_empty(d->ropes);
    Status st = history_changes_to(&d->history, target, scratch, &changes, &recorded);

    if (st == CX_OK) st = changeset_apply(&changes, d->text, &next);
    if (st == CX_OK) {
        // The selection recorded with the change, or failing that the
        // current one carried through it.
        if (recorded && selection_is_valid(recorded, next.len)) {
            st = selection_copy(idle_selection_arena(d), recorded, &selection);
        } else {
            st = changeset_map_selection(idle_selection_arena(d), &changes, &d->selection,
                                         &selection);
        }
    }
    if (st == CX_OK) st = map_parked(d, &changes);
    if (st == CX_OK) {
        history_move_to(&d->history, target);
        note_change(d, &changes);
        adopt_parked(d, &changes);
        rope_release(&d->text);
        d->text = next;
        adopt_selection(d, selection);
    } else {
        rope_release(&next);
    }
    arena_rewind(mark);
    return st;
}

Status document_history_move(Document *d, Arena *scratch, i64 now_ms, HistoryMove move,
                             isize steps, bool *out_moved) {
    isize target = -1;
    *out_moved = false;
    // Edits not yet recorded become a revision first, so that they are the
    // first thing undone rather than something silently lost.
    TRY(document_commit(d, now_ms));
    switch (move) {
    case HISTORY_UNDO: target = history_undo_target(&d->history); break;
    case HISTORY_REDO: target = history_redo_target(&d->history); break;
    case HISTORY_EARLIER: target = history_earlier_target(&d->history, steps); break;
    case HISTORY_LATER: target = history_later_target(&d->history, steps); break;
    }
    if (target < 0) return CX_OK;
    TRY(move_to(d, scratch, target));
    *out_moved = true;
    return CX_OK;
}

bool document_is_modified(const Document *d) {
    return d->has_pending || d->history.current != d->saved_revision;
}

Status document_reload(Document *d, Arena *scratch, i64 now_ms, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    FileStat disk;
    Str bytes;
    RopeIter it;
    Str chunk;
    isize chunk_start;
    bool unchanged;
    Status found, st;

    if (d->path.len == 0) return ERR(err, CX_ERR_INVALID_ARG, "the document has no file name");
    // Looked at before reading, as document_load does.
    found = file_stat(scratch, d->path, &disk);
    st = file_read_all(scratch, d->path, GB(1), &bytes, err);
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }
    st = document_commit(d, now_ms);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot record pending edits before reloading");
    }

    unchanged = bytes.len == d->text.len;
    rope_iter_init(&it, d->text, 0);
    while (unchanged && rope_iter_next(&it, &chunk, &chunk_start)) {
        unchanged = str_eq(chunk, (Str){bytes.ptr + chunk_start, chunk.len});
    }
    if (!unchanged) {
        Transaction t = {0};
        isize cursor = cursor_pos(d->text, selection_primary(&d->selection));
        isize line = rope_byte_to_line(d->text, cursor);
        isize column = cursor - rope_line_to_byte(d->text, line);
        isize start = 0, end, at, i;

        // Where the new text has that line, or its last one; and that
        // column, or the end of the line; but not inside a character.
        for (i = 0; i < bytes.len && line > 0; i++) {
            if (bytes.ptr[i] != '\n') continue;
            line--;
            start = i + 1;
        }
        end = start;
        while (end < bytes.len && bytes.ptr[end] != '\n') end++;
        if (end > start && end < bytes.len && bytes.ptr[end - 1] == '\r') end--;
        at = start + (column < end - start ? column : end - start);
        while (at > start && at < bytes.len && utf8_is_continuation(bytes.ptr[at])) at--;

        if (d->text.len > 0) st = changeset_delete(scratch, &t.changes, d->text.len);
        if (st == CX_OK && bytes.len > 0) st = changeset_insert(scratch, &t.changes, bytes);
        if (st == CX_OK) st = selection_point(scratch, at, &t.selection);
        if (st == CX_OK) st = document_apply(d, &t);
        if (st == CX_OK) st = document_commit(d, now_ms);
        if (st != CX_OK) {
            arena_rewind(mark);
            return ERR(err, st, "cannot reload '%.*s': %s", (int)d->path.len,
                       (const char *)d->path.ptr, status_name(st));
        }
        diagnostics_clear(&d->diagnostics);
        d->language_detected_known = false;
        d->indent_known = text_detect_indent(d->text, &d->indent);
        d->line_ending = text_detect_line_ending(d->text, TEXT_LINE_ENDING_NATIVE);
    }
    arena_rewind(mark);
    d->saved_revision = d->history.current;
    d->disk_known = found == CX_OK;
    d->disk_exists = found == CX_OK;
    d->disk = disk;
    return CX_OK;
}

// Writes `text` to the open `file` and asks for it to be put on the disk.
static Status write_text(File *file, Rope text) {
    RopeIter it;
    Str chunk;
    isize chunk_start;
    Status st = CX_OK;
    rope_iter_init(&it, text, 0);
    while (st == CX_OK && rope_iter_next(&it, &chunk, &chunk_start)) st = file_write(file, chunk);
    return st == CX_OK ? file_flush(file) : st;
}

// The temporary file is named after the file, this process and an attempt
// number, and is created only where nothing is: whatever has the name
// already belongs to someone, perhaps another celix saving the same file.
#define DOCUMENT_SAVE_ATTEMPTS 100

// Writes a new file beside the old one, then swaps it in. Until the swap
// the old file is untouched, so a failure here loses nothing, and no
// temporary file is left behind. `*out_disk` is the new file's state.
// `*out_in_place_may_work` is set when the failure was one that writing into
// the old file could survive: no new file could be made or swapped in.
static Status save_by_replacing(Document *d, Arena *scratch, FileStat *out_disk,
                                bool *out_in_place_may_work, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    File file = {0};
    StrBuf temp_name;
    Str temp_path = {0};
    i32 attempt;
    Status st = CX_ERR_EXISTS;

    *out_in_place_may_work = false;
    strbuf_init(&temp_name, scratch);
    for (attempt = 0; st == CX_ERR_EXISTS && attempt < DOCUMENT_SAVE_ATTEMPTS; attempt++) {
        strbuf_clear(&temp_name);
        st = strbuf_appendf(&temp_name, "%.*s.celix-%u-%d.tmp", (int)d->path.len,
                            (const char *)d->path.ptr, (u32)os_process_id(), (int)attempt);
        if (st != CX_OK) break;
        temp_path = strbuf_str(&temp_name);
        st = file_open(scratch, temp_path, FILE_CREATE_NEW, &file, NULL);
    }
    if (st != CX_OK) {
        *out_in_place_may_work = st == CX_ERR_ACCESS;
    } else {
        // The permissions first, so that a private file's text is never in
        // a file others may read. A new file has the system's defaults.
        st = file_copy_permissions(scratch, d->path, &file, NULL);
        if (st == CX_ERR_NOT_FOUND) st = CX_OK;
        if (st == CX_OK) st = write_text(&file, d->text);
        file_close(&file);
        // Asked once the file is closed, and before the swap, which
        // keeps the time: then it is this file's, whoever writes next.
        if (st == CX_OK) st = file_stat(scratch, temp_path, out_disk);
        if (st == CX_OK) {
            st = file_replace(scratch, temp_path, d->path, NULL);
            *out_in_place_may_work = st == CX_ERR_ACCESS || st == CX_ERR_BUSY;
        }
        if (st != CX_OK) {
            // The save has already failed; removing what is left is best effort.
            Status cleanup = file_remove(scratch, temp_path);
            (void)cleanup;
        }
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        return ERR(err, st, "cannot write '%.*s': %s", (int)d->path.len,
                   (const char *)d->path.ptr, status_name(st));
    }
    return CX_OK;
}

Status document_save(Document *d, Arena *scratch, i64 now_ms, bool force, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    FileStat disk = {0}, now;
    bool in_place_may_work;
    Status st;

    d->saved_in_place = false;
    if (d->path.len == 0) return ERR(err, CX_ERR_INVALID_ARG, "the document has no file name");
    st = document_commit(d, now_ms);
    if (st != CX_OK) return ERR(err, st, "cannot record pending edits before saving");

    if (!force) {
        st = file_stat(scratch, d->path, &disk);
        if (st == CX_OK && d->disk_known &&
            (!d->disk_exists || disk.size != d->disk.size || disk.mtime_ns != d->disk.mtime_ns)) {
            return ERR(err, CX_ERR_CHANGED,
                       "'%.*s' has changed on disk since it was last read or written",
                       (int)d->path.len, (const char *)d->path.ptr);
        }
        if (st == CX_OK && !disk.writable) {
            return ERR(err, CX_ERR_READ_ONLY, "%.*s is read-only", (int)d->path.len,
                       (const char *)d->path.ptr);
        }
        if (d->disk_known && st != CX_OK && st != CX_ERR_NOT_FOUND) {
            return ERR(err, st, "cannot look at '%.*s': %s", (int)d->path.len,
                       (const char *)d->path.ptr, status_name(st));
        }
    }

    st = save_by_replacing(d, scratch, &disk, &in_place_may_work, err);
    if (st != CX_OK && in_place_may_work && file_stat(scratch, d->path, &now) == CX_OK &&
        now.writable) {
        File file = {0};
        st = file_open(scratch, d->path, FILE_CREATE, &file, NULL);
        if (st == CX_OK) st = write_text(&file, d->text);
        file_close(&file);
        if (st == CX_OK) st = file_stat(scratch, d->path, &disk);
        if (st != CX_OK) {
            arena_rewind(mark);
            return ERR(err, st, "cannot write '%.*s': %s", (int)d->path.len,
                       (const char *)d->path.ptr, status_name(st));
        }
        d->saved_in_place = true;
    } else if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }
    arena_rewind(mark);
    d->saved_revision = d->history.current;
    d->disk_known = true;
    d->disk_exists = true;
    d->disk = disk;
    return CX_OK;
}
