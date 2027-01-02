#include "editor/document.h"

#include "core/hash.h"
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
// Files up to this size are hashed on load/reload/save so a sub-tick rewrite
// of the same length is still caught by document_check_disk.
#define DOCUMENT_DISK_HASH_MAX MB(4)
// The most of a first line that is looked at for a "#!".
#define DOCUMENT_SHEBANG_MAX 256

// Hashes up to `max_bytes` of the file at `path`. CX_ERR_OVERFLOW if the file
// is longer than `max_bytes`.
static Status hash_file(Arena *scratch, Str path, isize max_bytes, u64 *out) {
    ArenaMark mark = arena_mark(scratch);
    File file = {0};
    Hash h = hash_start();
    u8 *chunk;
    isize total = 0;
    Status st;

    *out = 0;
    st = file_open(scratch, path, FILE_READ, &file, NULL);
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }
    chunk = arena_push(scratch, DOCUMENT_READ_CHUNK, 1);
    if (!chunk) st = CX_ERR_OOM;
    while (st == CX_OK) {
        isize n = 0;
        st = file_read(&file, chunk, DOCUMENT_READ_CHUNK, &n);
        if (st != CX_OK || n == 0) break;
        if (n > max_bytes - total) {
            st = CX_ERR_OVERFLOW;
            break;
        }
        hash_add(&h, (Str){chunk, n});
        total += n;
    }
    file_close(&file);
    arena_rewind(mark);
    if (st == CX_OK) *out = hash_end(&h);
    return st;
}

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
    if (st == CX_OK) st = arena_init(&d->pending_step_arena, MB(256));
    if (st == CX_OK) st = arena_init(&d->columns_arena, sizeof(DocumentColumns));
    if (st == CX_OK) {
        d->columns = ARENA_NEW(&d->columns_arena, DocumentColumns);
        if (!d->columns) st = CX_ERR_OOM;
    }
    if (st == CX_OK) st = diagnostic_text_create(&d->diagnostic_text);
    if (st == CX_OK) st = history_init(&d->history, &d->history_arena, 0, now_ms);
    if (st == CX_OK) st = selection_point(&d->selection_arena[0], 0, &d->selection);
    if (st != CX_OK) document_destroy(d);
    return st;
}

void document_destroy(Document *d) {
    if (d->load) file_load_cancel(d->load);
    syntax_destroy(&d->syntax);
    if (d->ropes) {
        rope_release(&d->text);
        rope_release(&d->pending_base);
        rope_release(&d->untold_base);
    }
    diagnostics_destroy(&d->diagnostics);
    inlay_hints_destroy(&d->inlay_hints);
    semantic_tokens_destroy(&d->semantic_tokens);
    code_lens_destroy(&d->code_lenses);
    decoration_destroy(&d->decorations);
    diagnostic_text_destroy(&d->diagnostic_text);
    vcs_diff_destroy(&d->diff);
    if (d->untold_arena[0].base) arena_destroy(&d->untold_arena[0]);
    if (d->untold_arena[1].base) arena_destroy(&d->untold_arena[1]);
    if (d->untold_text_arena.base) arena_destroy(&d->untold_text_arena);
    undo_log_destroy(&d->undo_log);
    arena_destroy(&d->meta);
    arena_destroy(&d->history_arena);
    arena_destroy(&d->selection_arena[0]);
    arena_destroy(&d->selection_arena[1]);
    arena_destroy(&d->pending_arena[0]);
    arena_destroy(&d->pending_arena[1]);
    arena_destroy(&d->pending_step_arena);
    arena_destroy(&d->columns_arena);
    if (d->grown_arena.base) arena_destroy(&d->grown_arena);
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

isize document_column(const Document *d, isize pos, TextColumns cols) {
    DocumentColumns *c = d->columns;
    if (!c) return text_column_at(d->text, pos, cols);
    column_index_forget(&c->index, document_unchanged_before(d, c->changes));
    c->changes = d->changes;
    return column_index_column(&c->index, d->text, pos, cols);
}

VirtualTexts document_virtual(const Document *d) {
    return diagnostic_text_merge(d->diagnostic_text, d->text, d->changes, &d->diagnostics,
                                 &d->inlay_hints, &d->code_lenses, d->inline_diagnostics);
}

Status document_load(Document *d, Arena *scratch, Str path, i64 now_ms, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    RopeBuilder builder;
    File file = {0};
    Rope text = rope_empty(d->ropes);
    FileStat disk = {0};
    FileId id = {0};
    bool id_known = false;
    Hash raw_hash = hash_start();
    isize raw_bytes = 0;
    bool raw_hash_ok = true;
    Status found;
    Encoding encoding = ENCODING_UTF8;
    bool has_bom = false;
    u8 *chunk;
    Status st;

    // The path first, so that a missing file can still be created on save.
    d->disk_known = false;
    d->disk_id_known = false;
    d->disk_hash_known = false;
    arena_reset(&d->meta);
    d->uri = (Str){0};
    st = str_copy(&d->meta, path, &d->path);
    if (st != CX_OK) return ERR(err, st, "cannot remember the path");

    // Looked at before reading: if another program writes the file in
    // between, what is recorded is older than what is read, and the next
    // save stops to ask rather than overwriting.
    found = file_stat(scratch, path, &disk);
    if (found == CX_OK) id_known = file_id(scratch, path, &id) == CX_OK;
    st = file_open(scratch, path, FILE_READ, &file, err);
    if (st == CX_ERR_NOT_FOUND) {
        d->disk_known = true;
        d->disk_exists = false;
        d->disk_id = (FileId){0};
        d->disk_id_known = false;
        d->disk_hash = 0;
        d->disk_hash_known = false;
        d->disk_alert = DOCUMENT_DISK_SAME;
        d->disk_alert_seen_hash = 0;
        d->disk_alert_seen_hash_known = false;
    }
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }

    rope_builder_init(&builder, d->ropes);
    chunk = arena_push(scratch, DOCUMENT_READ_CHUNK, 1);
    if (!chunk) st = CX_ERR_OOM;
    while (st == CX_OK) {
        isize n = 0;
        st = file_read(&file, chunk, DOCUMENT_READ_CHUNK, &n);
        if (st != CX_OK || n == 0) break;
        if (raw_hash_ok) {
            if (n <= (isize)DOCUMENT_DISK_HASH_MAX - raw_bytes) {
                hash_add(&raw_hash, (Str){chunk, n});
                raw_bytes += n;
            } else {
                raw_hash_ok = false;
            }
        }
        st = rope_builder_append(&builder, (Str){chunk, n});
    }
    file_close(&file);
    {
        // Always finish: it hands over the rope, or frees a partial one.
        Status finish = rope_builder_finish(&builder, &text);
        if (st == CX_OK) st = finish;
    }
    arena_rewind(mark);
    if (st == CX_OK) {
        // UTF-8, the usual case, is taken as it was read; anything else is
        // converted in one piece.
        u8 head[ENCODING_SNIFF_BYTES];
        isize head_len = num_min(text.len, ENCODING_SNIFF_BYTES), bom_len, bad;
        rope_copy(text, 0, head_len, head);
        encoding = encoding_sniff((Str){head, head_len}, &bom_len);
        if (encoding == ENCODING_UTF8 && (bom_len > 0 || text_is_utf8(text))) {
            if (bom_len > 0) {
                Rope without = rope_empty(d->ropes);
                st = rope_delete(text, 0, bom_len, &without);
                rope_release(&text);
                text = without;
            }
        } else {
            Str raw = {0}, decoded = {0};
            Rope converted = rope_empty(d->ropes);
            st = rope_to_str(scratch, text, &raw);
            if (st == CX_OK) {
                encoding = encoding_detect(raw, &bom_len);
                st = encoding_decode(scratch, encoding,
                                     (Str){raw.ptr + bom_len, raw.len - bom_len}, &decoded, &bad);
            }
            if (st == CX_OK) st = rope_from_str(d->ropes, decoded, &converted);
            if (st == CX_OK) {
                rope_release(&text);
                text = converted;
            }
            arena_rewind(mark);
        }
        has_bom = bom_len > 0;
    }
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
    d->loaded_changes = d->changes;
    d->dirty_for_events = false;
    d->dirty_from = 0;
    d->dirty_to = 0;
    d->language_detected_known = false;
    d->indent_known = text_detect_indent(text, &d->indent);
    d->line_ending = text_detect_line_ending(text, TEXT_LINE_ENDING_NATIVE);
    d->bom = has_bom;
    d->encoding = encoding;
    d->encoding_chosen = false;
    syntax_reset(&d->syntax); // nothing of the old tree holds for this text
    diagnostics_clear(&d->diagnostics); // nor of what was wrong with it
    inlay_hints_clear(&d->inlay_hints);
    semantic_tokens_clear(&d->semantic_tokens);
    code_lens_clear(&d->code_lenses);
    decoration_clear_all(&d->decorations);
    if (d->untold_tracking) {
        // No change leads from the old text to this one: the whole of it.
        d->has_untold = true;
        d->untold_lost = true;
    }
    d->saved_revision = 0;
    d->disk_known = found == CX_OK || found == CX_ERR_NOT_FOUND;
    d->disk_exists = found == CX_OK;
    d->disk = disk;
    d->disk_id = id_known ? id : (FileId){0};
    d->disk_id_known = id_known;
    d->disk_hash = found == CX_OK && raw_hash_ok ? hash_end(&raw_hash) : 0;
    d->disk_hash_known = found == CX_OK && raw_hash_ok;
    d->disk_alert = DOCUMENT_DISK_SAME;
    d->disk_alert_seen_hash = 0;
    d->disk_alert_seen_hash_known = false;
    {
        // No change leads from the old text to this one, so a parked span
        // can only be kept inside it.
        DocumentSpans *spans;
        isize i;
        for (spans = d->spans; spans; spans = spans->next_parked) {
            for (i = 0; i < spans->count; i++) {
                spans->items[i].from = num_min(spans->items[i].from, text.len);
                spans->items[i].to = num_min(spans->items[i].to, text.len);
            }
        }
    }
    vcs_diff_refetch(&d->diff);
    d->selection_slot = 0;
    d->selection_changes++;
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
    d->disk_id_known = false;
    d->disk_hash_known = false;
    d->disk_alert = DOCUMENT_DISK_SAME;
    d->disk_alert_seen_hash = 0;
    d->disk_alert_seen_hash_known = false;
    vcs_diff_refetch(&d->diff);
    return CX_OK;
}

Status document_open_undo_log(Document *d, Arena *scratch, i64 now_ms, UndoLogFound *out,
                              Err *err) {
    Range cursor = selection_primary(&d->selection);
    *out = UNDO_LOG_FOUND_NONE;
    if (d->undo_dir.len == 0 || d->path.len == 0 || d->partial || d->read_only ||
        !d->disk_known || !d->disk_exists || d->has_pending || d->history.len > 1 ||
        d->saved_revision != 0) {
        return CX_OK;
    }
    TRY(undo_log_open(&d->undo_log, scratch, d->undo_dir, d->path, &d->history, d->text,
                      &d->disk, d->history_drops, now_ms, out, err));
    if (*out != UNDO_LOG_FOUND_RESTORED) return CX_OK;
    d->saved_revision = d->history.current;
    if (d->history.current > 0 && d->selection.len == 1 && range_from(cursor) == 0) {
        ArenaMark mark = arena_mark(scratch);
        isize index = d->history.current;
        Revision made = {0};
        HistoryFetch fetch = {&index, &made, 1};
        Status placed = undo_log_fetch(&d->undo_log, scratch, &fetch, NULL);
        if (placed == CX_OK && made.after.len > 0 &&
            selection_is_valid(&made.after, d->text.len)) {
            placed = document_set_selection(d, &made.after);
        }
        (void)placed; // the history is back either way; the cursor then stays where it was
        arena_rewind(mark);
    }
    return CX_OK;
}

Status document_forget_history(Document *d, i64 now_ms) {
    bool saved;
    TRY(document_commit(d, now_ms));
    saved = d->saved_revision == d->history.current;
    d->history_drops++;
    arena_reset(&d->history_arena);
    TRY(history_init(&d->history, &d->history_arena, d->text.len, now_ms));
    d->saved_revision = saved ? 0 : -1;
    if (saved && d->disk_known && d->disk_exists) {
        undo_log_saw(&d->undo_log, 0, 1, d->history_drops, &d->disk, text_hash(d->text));
    }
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
    bool id_known = d->disk_id_known;
    bool hash_known = d->disk_hash_known;
    DocumentDiskState alert = d->disk_alert;
    u64 seen_hash = d->disk_alert_seen_hash;
    bool seen_hash_known = d->disk_alert_seen_hash_known;
    TRY(document_set_path(d, path));
    d->saved_revision = saved;
    d->disk_known = known;
    d->disk_id_known = id_known;
    d->disk_hash_known = hash_known;
    d->disk_alert = alert;
    d->disk_alert_seen_hash = seen_hash;
    d->disk_alert_seen_hash_known = seen_hash_known;
    return CX_OK;
}

Status document_file_moved(Document *d, Arena *scratch, Str path) {
    TRY(document_respell_path(d, path));
    if (d->undo_log.path.len > 0) {
        Status logged = undo_log_follow(&d->undo_log, scratch, d->undo_dir, d->path,
                                        d->history_drops, true);
        (void)logged; // the move stands; a failure is kept with the log, to be told of
    }
    return CX_OK;
}

Status document_track_changes(Document *d) {
    if (!d->untold_arena[0].base) TRY(arena_init(&d->untold_arena[0], MB(256)));
    if (!d->untold_arena[1].base) TRY(arena_init(&d->untold_arena[1], MB(256)));
    if (!d->untold_text_arena.base) TRY(arena_init(&d->untold_text_arena, MB(256)));
    arena_reset(&d->untold_arena[0]);
    arena_reset(&d->untold_arena[1]);
    arena_reset(&d->untold_text_arena);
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
// selection and the history: the syntax tree, the diagnostics, the inlay
// hints, the code lenses, the semantic tokens, the decorations, and the changes a language server is still to be told of. `d->text`
// is still the text from before the change. Nothing here can fail the edit.
static void note_change(Document *d, const ChangeSet *changes) {
    isize dropped = inlay_hints_edit(&d->inlay_hints, d->text, changes);
    isize touched_from = changeset_first_change(changes);
    isize last_from = 0, last_to = 0;
    code_lens_edit(&d->code_lenses, d->text, changes);
    count_change(d, num_min(touched_from, dropped));
    if (changeset_last_change(changes, &last_from, &last_to)) {
        if (!d->dirty_for_events) {
            d->dirty_for_events = true;
            d->dirty_from = touched_from;
            d->dirty_to = last_to;
        } else {
            isize mf = changeset_map_pos(changes, d->dirty_from, ASSOC_BEFORE);
            isize mt = changeset_map_pos(changes, d->dirty_to, ASSOC_AFTER);
            d->dirty_from = num_min(mf, touched_from);
            d->dirty_to = num_max(mt, last_to);
        }
    }
    syntax_edit(&d->syntax, d->text, changes);
    diagnostics_map(&d->diagnostics, changes);
    semantic_tokens_edit(&d->semantic_tokens, changes);
    decoration_edit(&d->decorations, changes);
    if (d->untold_tracking && !d->untold_lost) {
        Arena *idle = &d->untold_arena[1 - d->untold_slot];
        ChangeSet first = d->untold, merged = {0};
        Status st = CX_OK;
        arena_reset(idle);
        if (!d->has_untold) st = changeset_identity(idle, d->text.len, &first);
        if (st == CX_OK) {
            st = changeset_compose(idle, &d->untold_text_arena, &first, changes, &merged);
        }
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
    d->selection_changes++;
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

// A change at one place, joining an undo step already being gathered, is
// made in the text's own leaf when rope_can_replace_in_place allows it:
// typing at one cursor then allocates nothing. It is decided first and made
// last, once nothing can fail and note_change has read the text as it was.
// Nothing in between takes a reference to the text (`pending_base` is
// already held, which is why the first change of a step is not made so), so
// what was decided still holds; rope_replace_in_place asserts it. The nodes
// it changes are the ones the copying path would free at the end.
Status document_apply(Document *d, const Transaction *t) {
    Rope next = rope_empty(d->ropes);
    Selection selection;
    ChangeSet first = d->pending, merged = {0};
    Selection before = {0};
    TextEdit edit = {0};
    bool changes_text = !changeset_is_identity(&t->changes);
    bool in_place = changes_text && d->has_pending && t->changes.len_before == d->text.len &&
                    changeset_single_edit(&t->changes, &edit) &&
                    rope_can_replace_in_place(d->text, edit.from, edit.to, edit.text.len);
    Arena *pending_idle = &d->pending_arena[1 - d->pending_slot];
    Status st;

    if (d->partial && changes_text) return CX_ERR_BUSY;
    if (d->read_only && changes_text) return CX_ERR_READ_ONLY;
    if (in_place) {
        st = transaction_selection(idle_selection_arena(d), t, &d->selection, &selection);
    } else {
        st = transaction_apply(idle_selection_arena(d), t, d->text, &d->selection, &next,
                               &selection);
    }
    if (st != CX_OK) return st;

    // Fold the change into the undo step being gathered. Everything that
    // can fail happens before the document is touched.
    if (changes_text) {
        st = map_parked(d, &t->changes);
        if (st != CX_OK) {
            rope_release(&next);
            return st;
        }
        // The step's first change is composed onto nothing, so that its
        // text is kept as every later change's is.
        arena_reset(pending_idle);
        if (!d->has_pending) {
            arena_reset(&d->pending_step_arena);
            st = selection_copy(&d->pending_step_arena, &d->selection, &before);
            if (st == CX_OK) st = changeset_identity(pending_idle, d->text.len, &first);
        }
        if (st == CX_OK) {
            st = changeset_compose(pending_idle, &d->pending_step_arena, &first, &t->changes,
                                   &merged);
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

    if (in_place) {
        rope_replace_in_place(&d->text, edit.from, edit.to, edit.text);
    } else {
        rope_release(&d->text);
        d->text = next;
    }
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

Status document_grow_selection(Document *d, const Selection *grown) {
    DocumentGrown *kept;
    ArenaMark mark;
    Status st;
    if (selection_eq(grown, &d->selection)) return CX_OK;
    if (!d->grown_arena.base) TRY(arena_init(&d->grown_arena, MB(64)));
    if (d->grown_at != d->selection_changes) {
        arena_reset(&d->grown_arena);
        d->grown = NULL;
    }
    mark = arena_mark(&d->grown_arena);
    kept = ARENA_NEW(&d->grown_arena, DocumentGrown);
    st = kept ? selection_copy(&d->grown_arena, &d->selection, &kept->from) : CX_ERR_OOM;
    if (st == CX_OK) st = document_set_selection(d, grown);
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }
    kept->mark = mark;
    kept->before = d->grown;
    d->grown = kept;
    d->grown_at = d->selection_changes;
    return CX_OK;
}

Status document_retrace_selection(Document *d, bool *out_done) {
    DocumentGrown *kept = d->grown;
    *out_done = false;
    if (!kept || d->grown_at != d->selection_changes) return CX_OK;
    TRY(document_set_selection(d, &kept->from));
    d->grown = kept->before;
    d->grown_at = d->selection_changes;
    arena_rewind(kept->mark);
    *out_done = true;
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

// A history with no room left for the step first spills what the undo log
// holds of it (history_spill, into a new arena that then takes the place of
// the old, which is given back); failing that, it is dropped and started
// again from the text before the step, with the step as its one revision;
// if even that does not fit, from the text as it is now. So the step is
// never lost for want of room, and each drop is counted in `history_drops`.
// Starting again cannot fail: resetting the arena keeps its memory
// committed, and the first revision fitted before. The saved revision
// survives only where it is the new first one, and the undo log is told so.
// On any other failure the edits stay pending, to be recorded by a later
// commit.
Status document_commit(Document *d, i64 now_ms) {
    isize stored = undo_log_stored(&d->undo_log, d->history_drops), spilled = 0;
    Status st;
    if (!d->has_pending) return CX_OK;
    st = history_commit(&d->history, &d->pending, d->pending_base, &d->pending_before,
                        &d->selection, now_ms);
    if (st == CX_ERR_OOM && stored > 1) {
        Arena temp;
        if (arena_init(&temp, d->history_arena.reserved) == CX_OK) {
            if (history_spill(&d->history, &temp, stored, &spilled) != CX_OK) spilled = 0;
            arena_destroy(&temp);
        }
        if (spilled > 0) {
            st = history_commit(&d->history, &d->pending, d->pending_base, &d->pending_before,
                                &d->selection, now_ms);
        }
    }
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
        if (st == CX_OK && d->saved_revision == 0) {
            undo_log_saw(&d->undo_log, 0, 1, d->history_drops, &d->disk, d->undo_log.seen_hash);
        }
    }
    TRY(st);
    rope_release(&d->pending_base);
    d->pending = (ChangeSet){0};
    d->pending_before = (Selection){0};
    d->has_pending = false;
    return CX_OK;
}

// Moves the document to revision `target` of its history, reading what it
// passes of the spilled revisions back from the undo log.
static Status move_to(Document *d, Arena *scratch, isize target) {
    ArenaMark mark = arena_mark(scratch);
    HistoryFetch fetch;
    ChangeSet changes = {0};
    const Selection *recorded = NULL;
    Selection selection = {0};
    Rope next = rope_empty(d->ropes);
    Status st = history_fetch_wanted(&d->history, target, scratch, &fetch);

    if (st == CX_OK && fetch.count > 0) st = undo_log_fetch(&d->undo_log, scratch, &fetch, NULL);
    if (st == CX_OK) {
        st = history_changes_to(&d->history, target, &fetch, scratch, &changes, &recorded);
    }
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
    case HISTORY_REVISION:
        target = steps < d->history.len && steps != d->history.current ? steps : -1;
        break;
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
    FileStat disk = {0}, after = {0};
    FileId id = {0};
    bool id_known = false;
    u64 raw_hash = 0;
    bool raw_hash_ok = false;
    Str bytes;
    RopeIter it;
    Str chunk;
    isize chunk_start, bom_len, bad;
    Encoding encoding;
    bool unchanged;
    Status found, st;

    if (d->path.len == 0) return ERR(err, CX_ERR_INVALID_ARG, "the document has no file name");
    if (d->load) {
        return ERR(err, CX_ERR_BUSY, "'%.*s' is still being read", (int)d->path.len,
                   (const char *)d->path.ptr);
    }
    // Looked at before reading, as document_load does.
    found = file_stat(scratch, d->path, &disk);
    if (found == CX_OK) id_known = file_id(scratch, d->path, &id) == CX_OK;
    st = file_read_all(scratch, d->path, GB(1), &bytes, err);
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }
    st = found == CX_OK ? file_stat(scratch, d->path, &after) : CX_OK;
    if (found == CX_OK &&
        (st != CX_OK || after.size != disk.size || after.mtime_ns != disk.mtime_ns)) {
        arena_rewind(mark);
        return ERR(err, CX_ERR_BUSY, "'%.*s' is being written; reload it again in a moment",
                   (int)d->path.len, (const char *)d->path.ptr);
    }
    if (found == CX_OK && bytes.len <= (isize)DOCUMENT_DISK_HASH_MAX) {
        raw_hash = hash_bytes(bytes);
        raw_hash_ok = true;
    }
    if (d->encoding_chosen) {
        Str bom = encoding_bom(d->encoding);
        encoding = d->encoding;
        bom_len = bom.len > 0 && str_starts_with(bytes, bom) ? bom.len : 0;
    } else {
        encoding = encoding_detect(bytes, &bom_len);
    }
    if (bom_len > 0) bytes = (Str){bytes.ptr + bom_len, bytes.len - bom_len};
    st = encoding_decode(scratch, encoding, bytes, &bytes, &bad);
    if (st != CX_OK) {
        Str name = encoding_name(encoding);
        arena_rewind(mark);
        if (st != CX_ERR_ENCODING) {
            return ERR(err, st, "cannot reload '%.*s': %s", (int)d->path.len,
                       (const char *)d->path.ptr, status_name(st));
        }
        return ERR(err, st, "'%.*s' is not in %.*s: see byte %d", (int)d->path.len,
                   (const char *)d->path.ptr, (int)name.len, (const char *)name.ptr,
                   (int)(bad + bom_len));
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
        bool partial = d->partial;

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
        d->partial = false;
        if (st == CX_OK) st = document_apply(d, &t);
        if (st == CX_OK) st = document_commit(d, now_ms);
        if (st != CX_OK) {
            d->partial = partial;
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
    d->partial = false;
    d->bom = bom_len > 0;
    d->encoding = encoding;
    d->saved_revision = d->history.current;
    d->disk_known = found == CX_OK;
    d->disk_exists = found == CX_OK;
    d->disk = disk;
    d->disk_id = id_known ? id : (FileId){0};
    d->disk_id_known = id_known;
    d->disk_hash = raw_hash;
    d->disk_hash_known = raw_hash_ok;
    d->disk_alert = DOCUMENT_DISK_SAME;
    d->disk_alert_seen_hash = 0;
    d->disk_alert_seen_hash_known = false;
    vcs_diff_refetch(&d->diff);
    if (d->undo_log.path.len > 0 && found == CX_OK) {
        undo_log_saw(&d->undo_log, d->history.current, d->history.len, d->history_drops, &disk,
                     text_hash(d->text));
    }
    return CX_OK;
}

Status document_load_begin(Document *d, Str path, FileLoad *load, Err *err) {
    Status st = str_copy(&d->meta, path, &d->path);
    if (st != CX_OK) return ERR(err, st, "cannot remember the path");
    d->disk_known = false;
    d->disk_id_known = false;
    d->disk_hash_known = false;
    d->language_detected_known = false;
    d->partial = true;
    d->load = load;
    return CX_OK;
}

Status document_load_piece(Document *d, Rope *piece, bool again) {
    Rope next;
    Status st = rope_concat(again ? rope_empty(d->ropes) : d->text, *piece, &next);
    rope_release(piece);
    TRY(st);
    if (again) {
        // What the selections were in is gone, and no change leads from it.
        Selection at_start = {0};
        DocumentSelection *s;
        DocumentSpans *spans;
        isize i;
        st = selection_point(idle_selection_arena(d), 0, &at_start);
        for (s = d->parked; s && st == CX_OK; s = s->next_parked) {
            arena_reset(&s->arena[1 - s->slot]);
            st = selection_point(&s->arena[1 - s->slot], 0, &s->mapped);
        }
        if (st != CX_OK) {
            rope_release(&next);
            return st;
        }
        for (s = d->parked; s; s = s->next_parked) {
            s->slot = 1 - s->slot;
            s->selection = s->mapped;
            s->mapped = (Selection){0};
        }
        for (spans = d->spans; spans; spans = spans->next_parked) {
            for (i = 0; i < spans->count; i++) spans->items[i] = (DocumentSpan){0, 0, false};
        }
        decoration_clear_all(&d->decorations);
        adopt_selection(d, at_start);
    }
    count_change(d, again ? 0 : d->text.len);
    if (again) {
        syntax_reset(&d->syntax);
        d->language_detected_known = false;
    }
    if (d->text.len == 0 && next.len > 0) d->language_detected_known = false;
    rope_release(&d->text);
    d->text = next;
    d->line_ending = text_detect_line_ending(next, TEXT_LINE_ENDING_NATIVE);
    return CX_OK;
}

Status document_load_end(Document *d, bool whole, Encoding encoding, bool bom,
                         const FileStat *disk, i64 now_ms) {
    d->load = NULL;
    arena_reset(&d->history_arena);
    TRY(history_init(&d->history, &d->history_arena, d->text.len, now_ms));
    d->saved_revision = 0;
    d->loaded_changes = d->changes;
    d->dirty_for_events = false;
    d->dirty_from = 0;
    d->dirty_to = 0;
    d->language_detected_known = false;
    d->bom = bom;
    d->encoding = encoding;
    if (!whole) return CX_OK;
    d->partial = false;
    d->indent_known = text_detect_indent(d->text, &d->indent);
    d->line_ending = text_detect_line_ending(d->text, TEXT_LINE_ENDING_NATIVE);
    d->disk_known = true;
    d->disk_exists = true;
    d->disk = *disk;
    d->disk_id = (FileId){0};
    d->disk_id_known = false;
    d->disk_hash = 0;
    d->disk_hash_known = false;
    d->disk_alert = DOCUMENT_DISK_SAME;
    d->disk_alert_seen_hash = 0;
    d->disk_alert_seen_hash_known = false;
    vcs_diff_refetch(&d->diff);
    return CX_OK;
}

DocumentDiskState document_disk_state(const Document *d) {
    bool same = d->disk_alert_base_exists == d->disk_exists &&
                d->disk_alert_base.size == d->disk.size &&
                d->disk_alert_base.mtime_ns == d->disk.mtime_ns;
    return same ? d->disk_alert : DOCUMENT_DISK_SAME;
}

Status document_check_disk(const Document *d, Arena *scratch, const FileStat *now,
                           bool *out_changed, u64 *out_hash, bool *out_hash_known) {
    *out_changed = false;
    *out_hash = 0;
    *out_hash_known = false;
    if (!d->disk_exists || now->size != d->disk.size || now->mtime_ns != d->disk.mtime_ns) {
        *out_changed = true;
        return CX_OK;
    }
    if (d->disk_id_known) {
        FileId now_id = {0};
        if (file_id(scratch, d->path, &now_id) == CX_OK &&
            (now_id.volume != d->disk_id.volume || now_id.index != d->disk_id.index)) {
            *out_changed = true;
        }
    }
    if (now->size <= (i64)DOCUMENT_DISK_HASH_MAX && (*out_changed || d->disk_hash_known)) {
        u64 now_hash = 0;
        Status st = hash_file(scratch, d->path, (isize)DOCUMENT_DISK_HASH_MAX, &now_hash);
        if (st == CX_OK) {
            *out_hash = now_hash;
            *out_hash_known = true;
            if (d->disk_hash_known && now_hash != d->disk_hash) *out_changed = true;
        } else if (!*out_changed) {
            if (st == CX_ERR_OVERFLOW) {
                *out_changed = true;
                return CX_OK;
            }
            return st;
        }
    }
    return CX_OK;
}

Status document_tidy(Document *d, Arena *scratch, i64 now_ms, bool trim, bool final_newline) {
    ArenaMark mark = arena_mark(scratch);
    Transaction t = {0};
    Status st;
    if (d->read_only || d->partial || (!trim && !final_newline)) return CX_OK;
    st = document_commit(d, now_ms);
    if (st == CX_OK) {
        st = text_tidy_changes(scratch, d->text, trim, final_newline,
                               text_line_ending_str(d->line_ending), &t.changes);
    }
    if (st == CX_OK && !changeset_is_identity(&t.changes)) {
        st = document_apply(d, &t);
        if (st == CX_OK) st = document_commit(d, now_ms);
    }
    arena_rewind(mark);
    return st;
}

// The text of `d` in its encoding, in `scratch`, for write_text; empty for
// UTF-8, which is written from the rope as it is. CX_ERR_ENCODING, with the
// line in `err`, if the encoding cannot hold a character of it.
static Status encode_text(const Document *d, Arena *scratch, Str *out, Err *err) {
    Str text = {0}, name = encoding_name(d->encoding);
    isize bad = 0;
    Status st;
    *out = (Str){0};
    if (d->encoding == ENCODING_UTF8) return CX_OK;
    st = rope_to_str(scratch, d->text, &text);
    if (st == CX_OK) st = encoding_encode(scratch, d->encoding, text, out, &bad);
    if (st == CX_ERR_ENCODING) {
        return ERR(err, st, "cannot write '%.*s' in %.*s: line %d has a character it cannot hold",
                   (int)d->path.len, (const char *)d->path.ptr, (int)name.len,
                   (const char *)name.ptr, (int)rope_byte_to_line(d->text, bad) + 1);
    }
    if (st != CX_OK) {
        return ERR(err, st, "cannot write '%.*s' in %.*s: %s", (int)d->path.len,
                   (const char *)d->path.ptr, (int)name.len, (const char *)name.ptr,
                   status_name(st));
    }
    return CX_OK;
}

// Writes the text of `d` to the open `file`, after the byte order mark if
// `bom`, and asks for it to be put on the disk: from the rope for UTF-8,
// else `encoded`, what encode_text made of it. Hashes the raw bytes written
// when their total does not exceed DOCUMENT_DISK_HASH_MAX.
static Status write_text(File *file, const Document *d, Str encoded, u64 *out_hash,
                         bool *out_hash_known) {
    Hash h = hash_start();
    isize total = 0;
    bool hash_ok = true;
    RopeIter it;
    Str chunk;
    isize chunk_start;
    Status st = CX_OK;

    *out_hash = 0;
    *out_hash_known = false;
    if (d->bom) {
        Str bom = encoding_bom(d->encoding);
        st = file_write(file, bom);
        if (st == CX_OK && hash_ok) {
            if (bom.len <= (isize)DOCUMENT_DISK_HASH_MAX - total) {
                hash_add(&h, bom);
                total += bom.len;
            } else {
                hash_ok = false;
            }
        }
    }
    if (d->encoding != ENCODING_UTF8) {
        if (st == CX_OK) st = file_write(file, encoded);
        if (st == CX_OK && hash_ok) {
            if (encoded.len <= (isize)DOCUMENT_DISK_HASH_MAX - total) {
                hash_add(&h, encoded);
            } else {
                hash_ok = false;
            }
        }
    } else {
        rope_iter_init(&it, d->text, 0);
        while (st == CX_OK && rope_iter_next(&it, &chunk, &chunk_start)) {
            st = file_write(file, chunk);
            if (st == CX_OK && hash_ok) {
                if (chunk.len <= (isize)DOCUMENT_DISK_HASH_MAX - total) {
                    hash_add(&h, chunk);
                    total += chunk.len;
                } else {
                    hash_ok = false;
                }
            }
        }
    }
    if (st == CX_OK) st = file_flush(file);
    if (st == CX_OK && hash_ok) {
        *out_hash = hash_end(&h);
        *out_hash_known = true;
    }
    return st;
}

// The temporary file is named after the file, this process and an attempt
// number, and is created only where nothing is: whatever has the name
// already belongs to someone, perhaps another celix saving the same file.
#define DOCUMENT_SAVE_ATTEMPTS 100

// Writes a new file beside `target`, the file the document's path leads to,
// then swaps it in. Until the swap the old file is untouched, so a failure
// here loses nothing, and no temporary file is left behind. `encoded` is
// what write_text takes. `*out_disk` is the new file's state.
// `*out_in_place_may_work` is set when the failure was one that writing into
// the old file could survive: no new file could be made or swapped in.
static Status save_by_replacing(Document *d, Arena *scratch, Str target, Str encoded,
                                FileStat *out_disk, u64 *out_hash, bool *out_hash_known,
                                bool *out_in_place_may_work, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    File file = {0};
    StrBuf temp_name;
    Str temp_path = {0};
    i32 attempt;
    Status st = CX_ERR_EXISTS;

    *out_hash = 0;
    *out_hash_known = false;
    *out_in_place_may_work = false;
    strbuf_init(&temp_name, scratch);
    for (attempt = 0; st == CX_ERR_EXISTS && attempt < DOCUMENT_SAVE_ATTEMPTS; attempt++) {
        strbuf_clear(&temp_name);
        st = strbuf_appendf(&temp_name, "%.*s.celix-%u-%d.tmp", (int)target.len,
                            (const char *)target.ptr, (u32)os_process_id(), (int)attempt);
        if (st != CX_OK) break;
        temp_path = strbuf_str(&temp_name);
        st = file_open(scratch, temp_path, FILE_CREATE_NEW, &file, NULL);
    }
    if (st != CX_OK) {
        *out_in_place_may_work = st == CX_ERR_ACCESS;
    } else {
        // The permissions first, so that a private file's text is never in
        // a file others may read. A new file has the system's defaults.
        st = file_copy_permissions(scratch, target, &file, NULL);
        if (st == CX_ERR_NOT_FOUND) st = CX_OK;
        if (st == CX_OK) st = write_text(&file, d, encoded, out_hash, out_hash_known);
        file_close(&file);
        // Asked once the file is closed, and before the swap, which
        // keeps the time: then it is this file's, whoever writes next.
        if (st == CX_OK) st = file_stat(scratch, temp_path, out_disk);
        if (st == CX_OK) {
            st = file_replace(scratch, temp_path, target, NULL);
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

Status document_save_check(const Document *d, Arena *scratch, bool force, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    FileStat disk = {0};
    Str encoded;
    Status st = CX_OK;

    if (d->partial) {
        return ERR(err, CX_ERR_BUSY, "'%.*s' %s: what is shown is not all of it", (int)d->path.len,
                   (const char *)d->path.ptr,
                   d->load ? "is still being read" : "could not be read whole");
    }
    if (d->path.len == 0) return ERR(err, CX_ERR_INVALID_ARG, "the document has no file name");
    st = encode_text(d, scratch, &encoded, err);
    arena_rewind(mark);
    if (st != CX_OK || force) return st;
    st = file_stat(scratch, d->path, &disk);
    if (st == CX_OK && d->disk_known) {
        bool changed = false;
        u64 hash = 0;
        bool hash_known = false;
        Status check = document_check_disk(d, scratch, &disk, &changed, &hash, &hash_known);
        (void)hash;
        (void)hash_known;
        arena_rewind(mark);
        if (check != CX_OK && check != CX_ERR_NOT_FOUND) {
            return ERR(err, check, "cannot look at '%.*s': %s", (int)d->path.len,
                       (const char *)d->path.ptr, status_name(check));
        }
        if (check == CX_OK && changed) {
            return ERR(err, CX_ERR_CHANGED,
                       "'%.*s' has changed on disk since it was last read or written",
                       (int)d->path.len, (const char *)d->path.ptr);
        }
        if (check == CX_ERR_NOT_FOUND) st = CX_ERR_NOT_FOUND;
    } else {
        arena_rewind(mark);
    }
    if (st == CX_OK && !disk.writable) {
        return ERR(err, CX_ERR_READ_ONLY, "%.*s is read-only", (int)d->path.len,
                   (const char *)d->path.ptr);
    }
    if (d->disk_known && st != CX_OK && st != CX_ERR_NOT_FOUND) {
        return ERR(err, st, "cannot look at '%.*s': %s", (int)d->path.len,
                   (const char *)d->path.ptr, status_name(st));
    }
    return CX_OK;
}

Status document_save(Document *d, Arena *scratch, i64 now_ms, bool force, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    FileStat disk = {0}, now;
    FileId id = {0};
    bool id_known = false;
    u64 written_hash = 0;
    bool written_hash_known = false;
    Str target = {0}, encoded = {0};
    bool in_place_may_work;
    Status st;

    d->saved_in_place = false;
    TRY(document_save_check(d, scratch, force, err));
    st = document_commit(d, now_ms);
    if (st != CX_OK) return ERR(err, st, "cannot record pending edits before saving");

    st = file_follow_links(scratch, d->path, &target);
    if (st == CX_ERR_NOT_FOUND) {
        target = d->path;
        st = CX_OK;
    }
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot follow the links of '%.*s': %s", (int)d->path.len,
                   (const char *)d->path.ptr, status_name(st));
    }
    st = encode_text(d, scratch, &encoded, err);
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }
    st = save_by_replacing(d, scratch, target, encoded, &disk, &written_hash, &written_hash_known,
                           &in_place_may_work, err);
    if (st != CX_OK && in_place_may_work && file_stat(scratch, d->path, &now) == CX_OK &&
        now.writable) {
        File file = {0};
        st = file_open(scratch, d->path, FILE_CREATE, &file, NULL);
        if (st == CX_OK) st = write_text(&file, d, encoded, &written_hash, &written_hash_known);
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
    id_known = file_id(scratch, d->path, &id) == CX_OK;
    arena_rewind(mark);
    d->saved_revision = d->history.current;
    d->disk_known = true;
    d->disk_exists = true;
    d->disk = disk;
    d->disk_id = id_known ? id : (FileId){0};
    d->disk_id_known = id_known;
    d->disk_hash = written_hash;
    d->disk_hash_known = written_hash_known;
    d->disk_alert = DOCUMENT_DISK_SAME;
    d->disk_alert_seen_hash = 0;
    d->disk_alert_seen_hash_known = false;
    vcs_diff_refetch(&d->diff);
    if (d->undo_dir.len > 0) {
        Status logged = undo_log_follow(&d->undo_log, scratch, d->undo_dir, d->path,
                                        d->history_drops, false);
        if (logged == CX_OK && d->undo_log.path.len > 0) {
            undo_log_saw(&d->undo_log, d->history.current, d->history.len, d->history_drops,
                         &disk, text_hash(d->text));
            logged = undo_log_flush(&d->undo_log, scratch, &d->history, d->history_drops, now_ms,
                                    NULL);
        }
        (void)logged; // the save stands; a failure is kept with the log, which the editor tells of
    }
    return CX_OK;
}
