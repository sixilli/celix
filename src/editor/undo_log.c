#include "editor/undo_log.h"

#include <stdio.h>

#include "core/hash.h"
#include "core/history_log.h"
#include "core/num.h"
#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "editor/document.h"
#include "editor/editor.h"
#include "platform/os.h"
#include "port/clock.h"
#include "port/std_dir.h"

// What a log's arena may hold: its two paths and an offset for each
// revision, of which a log of UNDO_LOG_MAX bytes has a few million at most.
#define UNDO_LOG_ARENA MB(64)
// Room for "seen" records past UNDO_LOG_MAX, which take no more revisions
// but still note each save; a file larger than both is not read.
#define UNDO_LOG_SEEN_ROOM MB(1)

#define UNDO_LOG_DAY_MS ((i64)24 * 60 * 60 * 1000)

void undo_log_destroy(UndoLog *l) {
    if (l->arena.base) arena_destroy(&l->arena);
    *l = (UndoLog){0};
}

void undo_log_saw(UndoLog *l, isize revision, isize drops, const FileStat *disk, u64 hash) {
    l->seen_due = true;
    l->seen_revision = revision;
    l->seen_drops = drops;
    l->seen_size = disk->size;
    l->seen_mtime_ns = disk->mtime_ns;
    l->seen_hash = hash;
}

isize undo_log_stored(const UndoLog *l, isize drops) {
    return l->started && l->drops == drops ? l->offsets.len : 0;
}

void undo_log_freeze(UndoLog *l, bool frozen) {
    l->frozen = frozen;
}

// What undo_log_open keeps of each revision it reads, until it knows
// whether the log may be trusted.
typedef struct UndoLogRead {
    isize parent;
    isize doc_len;
    i64 time_ms;
    i64 offset;
} UndoLogRead;

typedef ARRAY_OF(UndoLogRead) UndoLogReads;

// Reads the revisions of a log, `bytes`, that is of the file `full`, into
// `*out` (the root first), in `a`, with the last "seen" record that names one
// of them in `*out_seen` (its kind 0 if none). `*out_valid` is how many of the
// bytes hold whole records; 0 if the log is not of this version or this
// file. `temp` holds each record while it is decoded.
static Status read_log(Arena *a, Arena *temp, Str bytes, Str full, UndoLogReads *out,
                       HistoryLogRecord *out_seen, isize *out_valid) {
    HistoryLogRecord rec;
    isize at = HISTORY_LOG_HEADER_LEN, len = 0;
    Status st;

    *out = (UndoLogReads){0};
    *out_seen = (HistoryLogRecord){0};
    *out_valid = 0;
    if (!history_log_has_header(bytes)) return CX_OK;
    st = history_log_decode(temp, (Str){bytes.ptr + at, bytes.len - at}, &rec, &len);
    if (st == CX_ERR_INVALID_ARG || (st == CX_OK && (rec.kind != HISTORY_LOG_ROOT ||
                                                     !str_eq(rec.path, full)))) {
        return CX_OK;
    }
    TRY(st);
    {
        UndoLogRead root = {-1, rec.doc_len, rec.time_ms, at};
        TRY(ARRAY_PUSH(a, out, &root));
    }
    at += len;
    arena_reset(temp);
    while (at < bytes.len) {
        st = history_log_decode(temp, (Str){bytes.ptr + at, bytes.len - at}, &rec, &len);
        if (st == CX_ERR_INVALID_ARG) break;
        TRY(st);
        if (rec.kind == HISTORY_LOG_REVISION) {
            UndoLogRead r = {rec.parent, rec.doc_len, rec.time_ms, at};
            if (rec.index != out->len || out->items[rec.parent].doc_len != rec.forward.len_before) {
                break;
            }
            TRY(ARRAY_PUSH(a, out, &r));
        } else if (rec.kind == HISTORY_LOG_SEEN) {
            if (rec.index < out->len) *out_seen = rec;
        } else {
            break;
        }
        at += len;
        arena_reset(temp);
    }
    *out_valid = at;
    return CX_OK;
}

// Makes `h` anew in its arena from what read_log read, with the times made
// this session's (`clock` is the wall clock less the history's) and never
// later than `now_ms` nor earlier than the revision before, and its current
// revision `current`.
static Status restore_history(History *h, const UndoLogReads *reads, i64 clock, i64 now_ms,
                              isize current) {
    i64 time = num_min(reads->items[0].time_ms - clock, now_ms);
    isize i;
    arena_reset(h->arena);
    TRY(history_init(h, h->arena, reads->items[0].doc_len, time));
    for (i = 1; i < reads->len; i++) {
        time = num_max(time, num_min(reads->items[i].time_ms - clock, now_ms));
        TRY(history_add_spilled(h, reads->items[i].parent, reads->items[i].doc_len, time));
    }
    history_move_to(h, current);
    return CX_OK;
}

Status undo_log_open(UndoLog *l, Arena *scratch, Str dir, Str file, History *h, Rope text,
                     const FileStat *disk, isize drops, i64 now_ms, bool *out_restored,
                     bool *out_aside, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    Arena temp = {0};
    UndoLogReads reads = {0};
    HistoryLogRecord seen = {0};
    Str full = {0}, bytes = {0}, aside = {0};
    char name[17];
    u64 hash = text_hash(text);
    isize valid = 0, i;
    bool trusted = false, found;
    Status st;

    *out_restored = false;
    *out_aside = false;
    undo_log_destroy(l);
    st = arena_init(&l->arena, UNDO_LOG_ARENA);
    if (st == CX_OK) st = os_full_path(scratch, file, &full);
    if (st == CX_OK) st = str_copy(&l->arena, full, &l->file);
    if (st == CX_OK) {
        snprintf(name, sizeof name, "%016llx", (unsigned long long)hash_bytes(full));
        st = path_join(&l->arena, dir, str_from_cstr(name), &l->path);
    }
    if (st != CX_OK) {
        undo_log_destroy(l);
        arena_rewind(mark);
        return ERR(err, st, "cannot name the undo log of '%.*s': %s", (int)file.len,
                   (const char *)file.ptr, status_name(st));
    }
    l->after_paths = arena_mark(&l->arena);
    l->drops = drops;

    // A log too large to be one of ours is put aside like one not trusted.
    st = file_read_all(scratch, l->path, (isize)(UNDO_LOG_MAX + UNDO_LOG_SEEN_ROOM), &bytes, err);
    found = st != CX_ERR_NOT_FOUND;
    if (st == CX_ERR_NOT_FOUND || st == CX_ERR_OVERFLOW) {
        st = CX_OK;
        if (err) *err = (Err){0};
    }
    if (st == CX_OK && bytes.len > 0) {
        st = arena_init(&temp, (usize)bytes.len * 4 + MB(1));
        if (st == CX_OK) st = read_log(scratch, &temp, bytes, full, &reads, &seen, &valid);
        if (temp.base) arena_destroy(&temp);
        if (st != CX_OK) {
            st = ERR(err, st, "cannot read the undo log '%.*s': %s", (int)l->path.len,
                     (const char *)l->path.ptr, status_name(st));
        }
        trusted = st == CX_OK && seen.kind == HISTORY_LOG_SEEN && seen.size == disk->size &&
                  seen.mtime_ns == disk->mtime_ns && seen.hash == hash &&
                  reads.items[seen.index].doc_len == text.len;
    }
    if (trusted && valid < bytes.len) {
        // The tail is damaged: what follows the whole records goes, so that
        // what is appended next can be read again.
        st = file_write_replacing(scratch, l->path, (Str){bytes.ptr, valid}, err);
        trusted = st == CX_OK;
    }
    if (trusted) {
        Status made = restore_history(h, &reads, clock_unix_ms() - now_ms, now_ms, seen.index);
        for (i = 0; made == CX_OK && i < reads.len; i++) {
            made = ARRAY_PUSH(&l->arena, &l->offsets, &reads.items[i].offset);
        }
        if (made != CX_OK) {
            // No room for so long a history: the document gets a fresh one,
            // which fits where the root of the other did, and the log is
            // put aside below.
            arena_reset(h->arena);
            st = history_init(h, h->arena, text.len, now_ms);
            arena_rewind(l->after_paths);
            l->offsets.len = 0;
            l->offsets.cap = 0;
            trusted = false;
        }
        l->started = trusted;
        l->size = valid;
        *out_restored = trusted;
    }
    if (st == CX_OK && !trusted && found) {
        st = str_concat(scratch, l->path, S(UNDO_LOG_ASIDE), &aside);
        if (st == CX_OK) st = file_replace(scratch, l->path, aside, err);
        if (st == CX_OK) *out_aside = true;
    }
    // What the file is now, kept for a drop of the history (document_commit)
    // to note again; a log just trusted says so already.
    undo_log_saw(l, h->current, drops, disk, hash);
    l->seen_due = !trusted;
    if (st != CX_OK) undo_log_destroy(l);
    arena_rewind(mark);
    return st;
}

Status undo_log_flush(UndoLog *l, Arena *scratch, const History *h, isize drops, i64 now_ms) {
    ArenaMark mark;
    StrBuf out;
    HistoryLogRecord rec;
    bool restart;
    isize first, i, offsets_before = l->offsets.len;
    i64 clock, base;
    Err err = {0};
    Status st = CX_OK;

    if (l->path.len == 0 || l->frozen) return CX_OK;
    restart = !l->started || drops != l->drops;
    // A log is made only once there is a revision to keep.
    if (restart && h->len == 1) return CX_OK;
    first = restart ? 1 : l->offsets.len;
    if (!restart && (first >= h->len || l->full) && !l->seen_due) return CX_OK;

    mark = arena_mark(scratch);
    strbuf_init(&out, scratch);
    clock = clock_unix_ms() - now_ms;
    base = restart ? 0 : l->size;
    if (restart) {
        u8 header[HISTORY_LOG_HEADER_LEN];
        i64 root = HISTORY_LOG_HEADER_LEN;
        arena_rewind(l->after_paths);
        l->offsets.items = NULL;
        l->offsets.len = 0;
        l->offsets.cap = 0;
        l->full = false;
        history_log_header(header);
        rec = (HistoryLogRecord){.kind = HISTORY_LOG_ROOT,
                                 .path = l->file,
                                 .time_ms = h->items[0].time_ms + clock,
                                 .doc_len = h->items[0].doc_len};
        st = strbuf_append(&out, (Str){header, HISTORY_LOG_HEADER_LEN});
        if (st == CX_OK) st = history_log_encode(&out, &rec);
        if (st == CX_OK) st = ARRAY_PUSH(&l->arena, &l->offsets, &root);
    }
    for (i = first; st == CX_OK && i < h->len && !l->full; i++) {
        const Revision *r = &h->items[i];
        isize at = out.len;
        i64 offset = base + at;
        // Only revisions already in the log are ever spilled.
        ASSERT(!r->spilled);
        rec = (HistoryLogRecord){.kind = HISTORY_LOG_REVISION,
                                 .index = i,
                                 .parent = r->parent,
                                 .time_ms = r->time_ms + clock,
                                 .forward = r->forward,
                                 .inverse = r->inverse,
                                 .before = r->before,
                                 .after = r->after};
        st = history_log_encode(&out, &rec);
        if (st == CX_OK && base + out.len > (i64)UNDO_LOG_MAX) {
            strbuf_truncate(&out, at);
            l->full = true;
        } else if (st == CX_OK) {
            st = ARRAY_PUSH(&l->arena, &l->offsets, &offset);
        }
    }
    if (st == CX_OK && l->seen_due && l->seen_drops == drops &&
        l->seen_revision < l->offsets.len) {
        rec = (HistoryLogRecord){.kind = HISTORY_LOG_SEEN,
                                 .index = l->seen_revision,
                                 .size = l->seen_size,
                                 .mtime_ns = l->seen_mtime_ns,
                                 .hash = l->seen_hash};
        st = history_log_encode(&out, &rec);
    }
    if (st == CX_OK && restart) {
        st = dir_create_all(scratch, path_dir(l->path));
        if (st == CX_OK) {
            st = file_write_replacing(scratch, l->path, strbuf_str(&out), &err);
        } else {
            st = ERR(&err, st, "cannot make '%.*s': %s", (int)path_dir(l->path).len,
                     (const char *)path_dir(l->path).ptr, status_name(st));
        }
    } else if (st == CX_OK && out.len > 0) {
        File f = {0};
        st = file_open(scratch, l->path, FILE_APPEND, &f, &err);
        if (st == CX_OK) {
            st = file_write(&f, strbuf_str(&out));
            if (st != CX_OK) {
                st = ERR(&err, st, "cannot write '%.*s': %s", (int)l->path.len,
                         (const char *)l->path.ptr, status_name(st));
            }
            file_close(&f);
        }
    } else if (st != CX_OK) {
        st = ERR(&err, st, "cannot write the undo log: %s", status_name(st));
    }
    if (st == CX_OK) {
        l->size = base + out.len;
        l->started = true;
        l->drops = drops;
        l->seen_due = false;
    } else {
        if (!restart) l->offsets.len = offsets_before;
        l->frozen = true;
        l->problems++;
        l->problem = err;
    }
    arena_rewind(mark);
    return st;
}

// Reads exactly `n` bytes of `f` into `buf`: CX_ERR_INVALID_ARG if the file
// ends first.
static Status read_exact(File *f, u8 *buf, isize n) {
    while (n > 0) {
        isize got = 0;
        TRY(file_read(f, buf, n, &got));
        if (got == 0) return CX_ERR_INVALID_ARG;
        buf += got;
        n -= got;
    }
    return CX_OK;
}

Status undo_log_fetch(UndoLog *l, Arena *a, HistoryFetch *fetch, Err *err) {
    File f = {0};
    isize k, index = 0;
    Status st = file_open(a, l->path, FILE_READ, &f, err);
    if (st != CX_OK) return st;
    for (k = 0; st == CX_OK && k < fetch->count; k++) {
        HistoryLogRecord rec = {0};
        Revision *out = &fetch->revisions[k];
        u8 head[4];
        u8 *bytes = NULL;
        isize used = 0;
        i64 at, len = 0;
        index = fetch->indexes[k];
        ASSERT(index < l->offsets.len);
        at = l->offsets.items[index];
        st = file_seek(&f, at);
        if (st == CX_OK) st = read_exact(&f, head, 4);
        if (st == CX_OK) {
            len = history_log_record_len(head);
            if (len > l->size - at) st = CX_ERR_INVALID_ARG;
        }
        if (st == CX_OK) {
            bytes = arena_push(a, (usize)len, 1);
            if (!bytes) st = CX_ERR_OOM;
        }
        if (st == CX_OK) {
            memcpy(bytes, head, 4);
            st = read_exact(&f, bytes + 4, (isize)len - 4);
        }
        if (st == CX_OK) st = history_log_decode(a, (Str){bytes, (isize)len}, &rec, &used);
        if (st == CX_OK && (rec.kind != HISTORY_LOG_REVISION || rec.index != index)) {
            st = CX_ERR_INVALID_ARG;
        }
        if (st == CX_OK) {
            out->forward = rec.forward;
            out->inverse = rec.inverse;
            out->before = rec.before;
            out->after = rec.after;
        }
    }
    file_close(&f);
    if (st != CX_OK) {
        return ERR(err, st, "cannot read undo step %d back from '%.*s': %s", (int)index,
                   (int)l->path.len, (const char *)l->path.ptr,
                   st == CX_ERR_INVALID_ARG ? "it is not as it was written" : status_name(st));
    }
    return CX_OK;
}

// --- The editor's logs ---------------------------------------------------------

Status undo_log_keep(Editor *ed) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str dir;
    Status st = std_dir_get(ed->scratch, STD_DIR_STATE, &dir);
    if (st == CX_OK) st = path_join(ed->perm, dir, S("undo"), &ed->undo_dir);
    arena_rewind(mark);
    return st;
}

void undo_log_attach(Editor *ed, Document *d) {
    ArenaMark mark;
    Err err = {0};
    bool aside = false;
    Status st;

    if (!ed->undo_file || ed->undo_dir.len == 0) return;
    if (!ed->disk_watch_on) {
        d->undo_log.wanted = true;
        return;
    }
    d->undo_log.wanted = false;
    mark = arena_mark(ed->scratch);
    st = document_open_undo_log(d, ed->scratch, ed->undo_dir, ed->now_ms, &aside, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "Undo history not kept: %s", err.msg);
    } else if (aside) {
        editor_message_at(ed, MESSAGE_WARNING,
                          "The file changed since its undo history was kept; that history "
                          "is put aside in %.*s" UNDO_LOG_ASIDE,
                          (int)d->undo_log.path.len, (const char *)d->undo_log.path.ptr);
    }
    arena_rewind(mark);
}

void undo_log_attach_waiting(Editor *ed) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        if (ed->buffers[i]->doc.undo_log.wanted) undo_log_attach(ed, &ed->buffers[i]->doc);
    }
}

bool undo_log_flush_all(Editor *ed) {
    bool said = false;
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        UndoLog *l = &d->undo_log;
        Status st = undo_log_flush(l, ed->scratch, &d->history, d->history_drops, ed->now_ms);
        (void)st; // a failure is kept in the log's problems, told of below
        if (l->started) ed->undo_logs_written = true;
        if (l->problems != l->problems_told) {
            editor_message(ed, true, "Undo history no longer kept: %s", l->problem.msg);
            l->problems_told = l->problems;
            said = true;
        }
    }
    return said;
}

// A log or a log put aside, found by undo_log_clean.
typedef struct UndoLogFile {
    Str path;
    i64 mtime_ns;
} UndoLogFile;

void undo_log_clean(Editor *ed) {
    ArenaMark mark = arena_mark(ed->scratch);
    ARRAY_OF(UndoLogFile) files = {0};
    DirList list = {0};
    i64 oldest = (clock_unix_ms() - UNDO_LOG_KEEP_DAYS * UNDO_LOG_DAY_MS) * 1000000;
    isize i, kept = 0;
    Status st;

    if (!ed->undo_logs_written || ed->undo_dir.len == 0) return;
    st = dir_read(ed->scratch, ed->undo_dir, &list, NULL);
    for (i = 0; st == CX_OK && i < list.len; i++) {
        UndoLogFile file = {0};
        FileStat stat;
        if (list.items[i].is_dir || list.items[i].is_link) continue;
        st = path_join(ed->scratch, ed->undo_dir, list.items[i].name, &file.path);
        if (st == CX_OK && file_stat(ed->scratch, file.path, &stat) == CX_OK) {
            file.mtime_ns = stat.mtime_ns;
            st = ARRAY_PUSH(ed->scratch, &files, &file);
        }
    }
    // The newest first, by a selection of the newest UNDO_LOG_FILES_MAX: the
    // rest, and whatever of those is too old, goes.
    for (kept = 0; st == CX_OK && kept < files.len; kept++) {
        isize newest = kept;
        UndoLogFile swap;
        if (kept >= UNDO_LOG_FILES_MAX) break;
        for (i = kept + 1; i < files.len; i++) {
            if (files.items[i].mtime_ns > files.items[newest].mtime_ns) newest = i;
        }
        swap = files.items[kept];
        files.items[kept] = files.items[newest];
        files.items[newest] = swap;
        if (files.items[kept].mtime_ns < oldest) break;
    }
    for (i = kept; st == CX_OK && i < files.len; i++) {
        Status removed = file_remove(ed->scratch, files.items[i].path);
        (void)removed; // one that cannot be removed now is tried again next time
    }
    if (st != CX_OK) {
        log_write(&ed->log, LOG_WARN, "old undo logs not cleaned up: %s", status_name(st));
    }
    arena_rewind(mark);
}
