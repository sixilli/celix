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
#include "editor/popup.h"
#include "editor/recovery.h"
#include "platform/job.h"
#include "platform/os.h"
#include "port/clock.h"
#include "port/std_dir.h"
#include "port/thread.h"

// What a log's arena may hold: its paths and an offset for each revision,
// of which a log of UNDO_LOG_MAX bytes has a few million at most.
#define UNDO_LOG_ARENA MB(64)
// Room for "seen" records past UNDO_LOG_MAX, which take no more revisions
// but still note each save; a file larger than both is not read.
#define UNDO_LOG_SEEN_ROOM MB(1)

#define UNDO_LOG_DAY_MS ((i64)24 * 60 * 60 * 1000)

// A log's file being put on the disk by a job. It lives in an arena of its
// own and belongs to nobody: the log that asked for it may be gone before
// the job ends. `owner` and `loop` are the main thread's. `file`, `whole`,
// `st` and, once the job is started, `arena` are for whoever holds `lock`,
// which is held for as long as the flush takes: that is how the main thread
// waits for one (settle).
struct UndoLogSync {
    Arena arena;    // holds this, and is the scratch of the log's first write
    UndoLog *owner; // NULL once the log has gone, or has settled this
    Loop *loop;
    Mutex lock;
    File file; // open until it has been flushed and closed
    // The log's first write: what to write as the whole of the file `path`,
    // empty once written (or when the job is a flush of `file`).
    Str whole;
    Str path;
    Status st; // how the flush went
};

// Flushes and closes the file of the flush `user`, or writes its log
// whole, if nobody has yet. On a worker thread as the job's work; on the
// main thread to wait for that, or to do it in its place.
static void sync_work(Job *job, void *user) {
    UndoLogSync *s = user;
    (void)job;
    mutex_lock(&s->lock);
    if (s->file.open) {
        s->st = file_flush(&s->file);
        file_close(&s->file);
    } else if (s->whole.len > 0) {
        s->st = file_write_replacing(&s->arena, s->path, s->whole, NULL);
        s->whole = (Str){0};
    }
    mutex_unlock(&s->lock);
}

static void sync_done(void *user, bool cancelled);

// Starts the job of `loop` that puts the log on the disk: one that flushes
// and closes `*f`, a handle that has written to it, or, with `whole` not
// empty, one that writes `whole` as the whole log. False if it cannot be
// had, and then nothing has been done and `*f` is as it was.
static bool sync_start(UndoLog *l, Loop *loop, File *f, Str whole) {
    Arena arena = {0};
    UndoLogSync *s = NULL;
    Str bytes = {0}, path = {0};
    // The record, the bytes, and the few copies of the path that writing a
    // file in one step makes (platform/file_util.c).
    if (arena_init(&arena, sizeof *s + (usize)whole.len + (usize)l->path.len * 16 + KB(64)) ==
        CX_OK) {
        s = ARENA_NEW(&arena, UndoLogSync);
    }
    if (s && str_copy(&arena, whole, &bytes) == CX_OK &&
        str_copy(&arena, l->path, &path) == CX_OK) {
        s->arena = arena;
        s->owner = l;
        s->loop = loop;
        s->file = *f;
        s->whole = bytes;
        s->path = path;
        mutex_init(&s->lock);
        if (job_start(loop, sync_work, sync_done, s, NULL, NULL) == CX_OK) {
            l->sync = s;
            l->replacing = whole.len > 0;
            *f = (File){0};
            return true;
        }
        mutex_destroy(&s->lock);
    }
    if (arena.base) arena_destroy(&arena);
    return false;
}

// Leaves no handle on the log's file open and no flush of it in flight:
// waits for the one there is, or makes it if no worker has begun it, and
// flushes what was written since. The job's result, when it comes, finds
// no owner. A flush that failed is kept as undo_log_flush keeps one, and a
// log whose first write failed is one not started.
static void settle(UndoLog *l) {
    Status st = CX_OK;
    if (l->sync) {
        sync_work(NULL, l->sync);
        st = l->sync->st;
        l->sync->owner = NULL;
        l->sync = NULL;
    }
    if (l->unsynced.open) {
        if (st == CX_OK) st = file_flush(&l->unsynced);
        file_close(&l->unsynced);
    }
    if (st != CX_OK) {
        Err err = {0};
        err.code = ERR(&err, st, "cannot write '%.*s': %s", (int)l->path.len,
                       (const char *)l->path.ptr, status_name(st));
        l->problems++;
        l->problem = err;
        l->frozen = true;
        if (l->replacing) l->started = false;
    }
    l->replacing = false;
}

// Back on the main thread. What was written while the flush was in flight
// is flushed next, by the same record. With the loop closing the work may
// not have run, and no other job can: settle makes the flushes in place.
static void sync_done(void *user, bool cancelled) {
    UndoLogSync *s = user;
    UndoLog *l = s->owner;
    Arena arena = s->arena;
    if (l && !cancelled && s->st == CX_OK && l->unsynced.open) {
        s->file = l->unsynced;
        l->unsynced = (File){0};
        if (job_start(s->loop, sync_work, sync_done, s, NULL, NULL) == CX_OK) return;
    }
    if (l) settle(l);
    mutex_destroy(&s->lock);
    arena_destroy(&arena);
}

void undo_log_destroy(UndoLog *l) {
    settle(l);
    if (l->lock.open) file_lock_release(&l->arena, l->lock_path, &l->lock);
    if (l->arena.base) arena_destroy(&l->arena);
    *l = (UndoLog){0};
}

void undo_log_saw(UndoLog *l, isize revision, isize made, isize drops, const FileStat *disk,
                  u64 hash) {
    l->seen_due = true;
    l->seen_revision = revision;
    l->seen_made = made;
    l->seen_drops = drops;
    l->seen_size = disk->size;
    l->seen_mtime_ns = disk->mtime_ns;
    l->seen_hash = hash;
}

isize undo_log_stored(const UndoLog *l, isize drops) {
    return l->started && !l->replacing && l->drops == drops ? l->offsets.len : 0;
}

// Gives `l`, zeroed, its arena, the names of the log of the file `full` (a
// full path) in `dir`, which is made if missing, and the log's lock;
// `*out_left` as file_lock_take sets it. CX_ERR_BUSY if another session
// holds the lock. On failure, with `err` filled, `l` is zeroed again.
static Status begin(UndoLog *l, Arena *scratch, Str dir, Str full, bool *out_left, Err *err) {
    char name[17];
    Status st = arena_init(&l->arena, UNDO_LOG_ARENA);
    *out_left = false;
    if (st == CX_OK) st = str_copy(&l->arena, full, &l->file);
    if (st == CX_OK) {
        snprintf(name, sizeof name, "%016llx", (unsigned long long)hash_bytes(full));
        st = path_join(&l->arena, dir, str_from_cstr(name), &l->path);
    }
    if (st == CX_OK) st = str_concat(&l->arena, l->path, S(UNDO_LOG_LOCK), &l->lock_path);
    if (st == CX_OK) st = dir_create_all(scratch, dir);
    if (st != CX_OK) {
        st = ERR(err, st, "cannot name the undo log of '%.*s': %s", (int)full.len,
                 (const char *)full.ptr, status_name(st));
    } else {
        st = file_lock_take(scratch, l->lock_path, &l->lock, out_left, err);
    }
    if (st != CX_OK) {
        undo_log_destroy(l);
        return st;
    }
    l->after_paths = arena_mark(&l->arena);
    return CX_OK;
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
// of them in `*out_seen` (its kind 0 if none) and the revision its records
// say the history stood at in `*out_stood`. `*out_valid` is how many of the
// bytes hold whole records, and `*out_version` the log's version; both 0 if
// the log is not of a version read here or not of this file. A version-1
// log ends at a "current" record, as it does for the readers of its day.
// `temp` holds each record while it is decoded.
static Status read_log(Arena *a, Arena *temp, Str bytes, Str full, UndoLogReads *out,
                       HistoryLogRecord *out_seen, isize *out_stood, isize *out_valid,
                       i32 *out_version) {
    HistoryLogRecord rec;
    isize at = HISTORY_LOG_HEADER_LEN, len = 0;
    i32 version = history_log_version(bytes);
    Status st;

    *out = (UndoLogReads){0};
    *out_seen = (HistoryLogRecord){0};
    *out_stood = 0;
    *out_valid = 0;
    *out_version = 0;
    if (version == 0) return CX_OK;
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
            *out_stood = rec.index;
        } else if (rec.kind == HISTORY_LOG_SEEN) {
            if (rec.index < out->len) {
                *out_seen = rec;
                *out_stood = rec.index;
            }
        } else if (rec.kind == HISTORY_LOG_CURRENT && version > 1) {
            if (rec.index < out->len) *out_stood = rec.index;
        } else {
            break;
        }
        at += len;
        arena_reset(temp);
    }
    *out_valid = at;
    *out_version = version;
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

Status undo_log_put_aside(UndoLog *l, Arena *scratch, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    Str aside = {0};
    Status st = str_concat(scratch, l->path, S(UNDO_LOG_ASIDE), &aside);
    settle(l);
    if (st == CX_OK) {
        st = file_replace(scratch, l->path, aside, err);
    } else {
        st = ERR(err, st, "cannot put '%.*s' aside: %s", (int)l->path.len,
                 (const char *)l->path.ptr, status_name(st));
    }
    arena_rewind(mark);
    TRY(st);
    arena_rewind(l->after_paths);
    l->offsets.items = NULL;
    l->offsets.len = 0;
    l->offsets.cap = 0;
    l->size = 0;
    l->started = false;
    l->full = false;
    l->left_edits = 0;
    l->left_asked = false;
    return CX_OK;
}

Status undo_log_open(UndoLog *l, Arena *scratch, Str dir, Str file, History *h, Rope text,
                     const FileStat *disk, isize drops, i64 now_ms, UndoLogFound *out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    Arena temp = {0};
    UndoLogReads reads = {0};
    HistoryLogRecord seen = {0};
    Str full = {0}, bytes = {0};
    u64 hash = text_hash(text);
    isize valid = 0, stood = 0, i;
    i32 version = 0;
    bool trusted = false, found, left = false;
    Status st;

    *out = UNDO_LOG_FOUND_NONE;
    undo_log_destroy(l);
    st = os_full_path(scratch, file, &full);
    if (st != CX_OK) {
        st = ERR(err, st, "cannot name the undo log of '%.*s': %s", (int)file.len,
                 (const char *)file.ptr, status_name(st));
    } else {
        st = begin(l, scratch, dir, full, &left, err);
    }
    if (st == CX_ERR_BUSY) {
        if (err) *err = (Err){0};
        l->busy = true;
        *out = UNDO_LOG_FOUND_BUSY;
        st = CX_OK;
    }
    if (st != CX_OK || l->busy) {
        arena_rewind(mark);
        return st;
    }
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
        if (st == CX_OK) {
            st = read_log(scratch, &temp, bytes, full, &reads, &seen, &stood, &valid, &version);
        }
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
        l->version = version;
        l->stood = stood;
    }
    if (trusted) {
        *out = UNDO_LOG_FOUND_RESTORED;
        if (left) {
            // The way between two revisions goes up from the later made of
            // them until they meet: a parent is made before its children.
            isize from = seen.index, to = stood;
            l->left_revision = stood;
            while (from != to) {
                if (from > to) {
                    from = reads.items[from].parent;
                } else {
                    to = reads.items[to].parent;
                }
                l->left_edits++;
            }
        }
    }
    if (st == CX_OK && !trusted && found) {
        st = undo_log_put_aside(l, scratch, err);
        if (st == CX_OK) *out = UNDO_LOG_FOUND_ASIDE;
    }
    // What the file is now, kept for a drop of the history (document_commit)
    // to note again; a log just trusted says so already.
    undo_log_saw(l, h->current, h->len, drops, disk, hash);
    l->seen_due = !trusted;
    if (st != CX_OK) undo_log_destroy(l);
    arena_rewind(mark);
    return st;
}

Status undo_log_follow(UndoLog *l, Arena *scratch, Str dir, Str file, isize drops, bool moved) {
    ArenaMark mark = arena_mark(scratch);
    UndoLog old;
    HistoryLogRecord root = {0};
    StrBuf out;
    Str full = {0}, bytes = {0};
    Err err = {0};
    isize root_len = 0, i;
    bool left = false;
    Status st;

    if (l->busy && l->path.len == 0) return CX_OK;
    st = os_full_path(scratch, file, &full);
    if (st == CX_OK && l->path.len > 0 && str_eq(l->file, full)) {
        arena_rewind(mark);
        return CX_OK;
    }
    old = *l;
    *l = (UndoLog){0};
    strbuf_init(&out, scratch);
    if (st != CX_OK) {
        st = ERR(&err, st, "cannot name the undo log of '%.*s': %s", (int)file.len,
                 (const char *)file.ptr, status_name(st));
    } else {
        st = begin(l, scratch, dir, full, &left, &err);
        if (st == CX_ERR_BUSY) {
            st = ERR(&err, st, "'%.*s' is open in another session", (int)file.len,
                     (const char *)file.ptr);
        }
    }
    if (old.replacing) settle(&old);
    if (st == CX_OK && old.started && old.drops == drops) {
        st = file_read_all(scratch, old.path, (isize)(UNDO_LOG_MAX + UNDO_LOG_SEEN_ROOM), &bytes,
                           &err);
        if (st == CX_OK) {
            st = bytes.len < old.size || history_log_version(bytes) == 0
                     ? CX_ERR_INVALID_ARG
                     : history_log_decode(scratch,
                                          (Str){bytes.ptr + HISTORY_LOG_HEADER_LEN,
                                                bytes.len - HISTORY_LOG_HEADER_LEN},
                                          &root, &root_len);
            if (st == CX_OK && root.kind != HISTORY_LOG_ROOT) st = CX_ERR_INVALID_ARG;
            if (st == CX_OK) {
                u8 header[HISTORY_LOG_HEADER_LEN];
                history_log_header(header);
                root.path = l->file;
                st = strbuf_append(&out, (Str){header, HISTORY_LOG_HEADER_LEN});
                if (st == CX_OK) st = history_log_encode(&out, &root);
            }
            if (st == CX_OK) {
                // Every record after the root moves by what the root grew.
                isize from = HISTORY_LOG_HEADER_LEN + root_len;
                i64 grew = out.len - from;
                st = strbuf_append(&out, (Str){bytes.ptr + from, (isize)old.size - from});
                for (i = 0; st == CX_OK && i < old.offsets.len; i++) {
                    i64 offset = old.offsets.items[i] + (i == 0 ? 0 : grew);
                    st = ARRAY_PUSH(&l->arena, &l->offsets, &offset);
                }
            }
            if (st != CX_OK) {
                st = ERR(&err, st, "cannot copy the undo log '%.*s': %s", (int)old.path.len,
                         (const char *)old.path.ptr,
                         st == CX_ERR_INVALID_ARG ? "it is not as it was written"
                                                  : status_name(st));
            } else {
                st = file_write_replacing(scratch, l->path, strbuf_str(&out), &err);
            }
        }
        if (st == CX_OK) {
            l->size = out.len;
            l->started = true;
            l->full = old.full;
            l->version = HISTORY_LOG_VERSION;
            l->stood = old.stood;
        }
    }
    if (st == CX_OK) {
        l->drops = drops;
        l->problems = old.problems;
        l->problems_told = old.problems_told;
        l->problem = old.problem;
        l->seen_due = old.seen_due;
        l->seen_revision = old.seen_revision;
        l->seen_made = old.seen_made;
        l->seen_drops = old.seen_drops;
        l->seen_size = old.seen_size;
        l->seen_mtime_ns = old.seen_mtime_ns;
        l->seen_hash = old.seen_hash;
        if (moved && old.path.len > 0) {
            // One that cannot be removed is as a save under another name
            // leaves it, and goes with the old logs in time.
            Status removed;
            settle(&old);
            removed = file_remove(scratch, old.path);
            (void)removed;
        }
        undo_log_destroy(&old);
    } else {
        undo_log_destroy(l);
        *l = old;
        if (l->path.len > 0) l->frozen = true;
        if (st != CX_ERR_BUSY || !l->busy) {
            l->problems++;
            l->problem = err;
        }
        if (st == CX_ERR_BUSY) l->busy = true;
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

Status undo_log_flush(UndoLog *l, Arena *scratch, const History *h, isize drops, i64 now_ms,
                      Loop *loop) {
    ArenaMark mark;
    StrBuf out;
    HistoryLogRecord rec;
    bool restart, seen_put = false, rewrite = false;
    isize first, i, offsets_before = l->offsets.len, stood;
    i64 clock, base;
    Err err = {0};
    Status st = CX_OK;

    if (l->path.len == 0) return CX_OK;
    if (l->replacing) {
        if (loop) return CX_OK;
        settle(l);
    }
    if (l->frozen) return CX_OK;
    restart = !l->started || drops != l->drops;
    // A log is made only once there is a revision to keep.
    if (restart && h->len == 1) return CX_OK;
    first = restart ? 1 : l->offsets.len;
    if (!restart && (first >= h->len || l->full) && !l->seen_due &&
        (h->current == l->stood || h->current >= l->offsets.len || l->full ||
         l->left_edits > 0)) {
        return CX_OK;
    }

    mark = arena_mark(scratch);
    strbuf_init(&out, scratch);
    clock = clock_unix_ms() - now_ms;
    base = restart ? 0 : l->size;
    stood = restart ? 0 : l->stood;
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
    // The "seen" record goes before the first revision made after the file
    // was seen so, and after everything if there is none.
    for (i = first; st == CX_OK; i++) {
        const Revision *r;
        isize at = out.len;
        i64 offset = base + at;
        bool last = i >= h->len || l->full;
        if (l->seen_due && !seen_put && (last || i >= l->seen_made) && l->seen_drops == drops &&
            l->seen_revision < l->offsets.len) {
            rec = (HistoryLogRecord){.kind = HISTORY_LOG_SEEN,
                                     .index = l->seen_revision,
                                     .size = l->seen_size,
                                     .mtime_ns = l->seen_mtime_ns,
                                     .hash = l->seen_hash};
            st = history_log_encode(&out, &rec);
            seen_put = true;
            stood = l->seen_revision;
            at = out.len;
            offset = base + at;
        }
        if (last || st != CX_OK) break;
        r = &h->items[i];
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
            stood = i;
        }
    }
    if (st == CX_OK && h->current != stood && h->current < l->offsets.len && !l->full &&
        l->left_edits == 0) {
        isize at = out.len;
        rec = (HistoryLogRecord){.kind = HISTORY_LOG_CURRENT, .index = h->current};
        st = history_log_encode(&out, &rec);
        if (st == CX_OK && base + out.len > (i64)UNDO_LOG_MAX) {
            strbuf_truncate(&out, at);
        } else if (st == CX_OK) {
            stood = h->current;
            rewrite = !restart && l->version < HISTORY_LOG_VERSION;
        }
    }
    if (st != CX_OK) {
        st = ERR(&err, st, "cannot write the undo log: %s", status_name(st));
    } else if (restart) {
        File none = {0};
        settle(l);
        if (!loop || !sync_start(l, loop, &none, strbuf_str(&out))) {
            st = file_write_replacing(scratch, l->path, strbuf_str(&out), &err);
        }
    } else if (rewrite) {
        // A version-1 log becomes one of version 2: the same records under
        // the other header, and what this flush adds.
        isize size = (isize)l->size;
        u8 *all = arena_push(scratch, (usize)(size + out.len), 1);
        File f = {0};
        settle(l);
        st = all ? file_open(scratch, l->path, FILE_READ, &f, &err)
                 : ERR(&err, CX_ERR_OOM, "cannot write the undo log: %s",
                       status_name(CX_ERR_OOM));
        if (st == CX_OK) {
            st = read_exact(&f, all, size);
            file_close(&f);
            if (st == CX_OK && history_log_version((Str){all, size}) != l->version) {
                st = CX_ERR_INVALID_ARG;
            }
            if (st != CX_OK) {
                st = ERR(&err, st, "cannot read the undo log '%.*s': %s", (int)l->path.len,
                         (const char *)l->path.ptr,
                         st == CX_ERR_INVALID_ARG ? "it is not as it was written"
                                                  : status_name(st));
            }
        }
        if (st == CX_OK) {
            history_log_header(all);
            memcpy(all + size, out.ptr, (usize)out.len);
            st = file_write_replacing(scratch, l->path, (Str){all, size + out.len}, &err);
        }
    } else if (out.len > 0) {
        File f = {0};
        st = file_open(scratch, l->path, FILE_APPEND, &f, &err);
        if (st == CX_OK) {
            st = file_write(&f, strbuf_str(&out));
            if (st == CX_OK && loop && l->sync) {
                file_close(&l->unsynced);
                l->unsynced = f;
                f = (File){0};
            }
            if (st == CX_OK && f.open && !(loop && sync_start(l, loop, &f, (Str){0}))) {
                st = file_flush(&f);
                file_close(&l->unsynced);
            }
            if (st != CX_OK) {
                st = ERR(&err, st, "cannot write '%.*s': %s", (int)l->path.len,
                         (const char *)l->path.ptr, status_name(st));
            }
            file_close(&f);
        }
    }
    if (st == CX_OK) {
        l->size = base + out.len;
        l->started = true;
        l->drops = drops;
        l->seen_due = false;
        l->stood = stood;
        if (restart || rewrite) l->version = HISTORY_LOG_VERSION;
    } else {
        if (!restart) l->offsets.len = offsets_before;
        l->frozen = true;
        l->problems++;
        l->problem = err;
    }
    arena_rewind(mark);
    return st;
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
    isize i;
    Status st = std_dir_get(ed->scratch, STD_DIR_STATE, &dir);
    if (st == CX_OK) st = path_join(ed->perm, dir, S("undo"), &ed->undo_dir);
    arena_rewind(mark);
    for (i = 0; st == CX_OK && ed->undo_file && i < ed->buffer_count; i++) {
        ed->buffers[i]->doc.undo_dir = ed->undo_dir;
    }
    return st;
}

// Asks, for the buffer being edited, whether to replay what a session that
// did not close its log left unsaved there (see the top of the header), if
// that is still to be asked and can be asked now. A recovery file beside the
// file is named in the question. True if it asked, or said the same on the
// message line because the dialog could not be had.
static bool ask_about_left(Editor *ed) {
    Document *d = ed->doc;
    UndoLog *l;
    ArenaMark mark;
    StrBuf question, replay;
    PopupAnswer answers[2] = {{S("Replay them"), {0}},
                              {S("Put them aside"), S("undo-log-aside")}};
    Str name, recovery = {0};
    Status st;

    if (!d || d->undo_log.left_edits == 0) return false;
    l = &d->undo_log;
    if (d->has_pending || d->history.current != d->saved_revision ||
        d->history.len != l->offsets.len) {
        l->left_edits = 0;
        return false;
    }
    if (l->left_asked || ed->mode != MODE_NORMAL || ed->dialog.box.shown) return false;

    mark = arena_mark(ed->scratch);
    name = editor_buffer_name(ed->buffer);
    strbuf_init(&question, ed->scratch);
    strbuf_init(&replay, ed->scratch);
    st = strbuf_appendf(&question, "%.*s: %d edit%s from a session that ended without saving.",
                        (int)name.len, (const char *)name.ptr, (int)l->left_edits,
                        l->left_edits == 1 ? "" : "s");
    if (st == CX_OK) st = recovery_path(ed->scratch, d->path, &recovery);
    if (st == CX_OK && file_exists(ed->scratch, recovery)) {
        st = strbuf_appendf(&question, " The text as that session left it is in %.*s.",
                            (int)recovery.len, (const char *)recovery.ptr);
    }
    if (st == CX_OK) st = strbuf_appendf(&replay, "revision %d", (int)l->left_revision);
    answers[0].line = strbuf_str(&replay);
    if (st == CX_OK) st = popup_ask(ed, strbuf_str(&question), answers, 2);
    if (st != CX_OK) {
        editor_message_at(ed, MESSAGE_WARNING,
                          "'%.*s': %d edits from a session that ended without saving; "
                          ":revision %d replays them",
                          (int)name.len, (const char *)name.ptr, (int)l->left_edits,
                          (int)l->left_revision);
    }
    l->left_asked = true;
    arena_rewind(mark);
    return true;
}

void undo_log_attach(Editor *ed, Document *d) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str name = d->path, recovery = {0};
    UndoLogFound found = UNDO_LOG_FOUND_NONE;
    Err err = {0};
    Status st;

    d->undo_dir = ed->undo_file ? ed->undo_dir : (Str){0};
    if (d->load) return;
    if (d->undo_dir.len > 0) {
        if (!ed->disk_watch_on) {
            d->undo_log.wanted = true;
            return;
        }
        d->undo_log.wanted = false;
        st = document_open_undo_log(d, ed->scratch, ed->now_ms, &found, &err);
        if (st != CX_OK) {
            editor_message(ed, true, "Undo history not kept: %s", err.msg);
        } else if (found == UNDO_LOG_FOUND_ASIDE) {
            editor_message_at(ed, MESSAGE_WARNING,
                              "The file changed since its undo history was kept; that history "
                              "is put aside in '%.*s" UNDO_LOG_ASIDE "'",
                              (int)d->undo_log.path.len, (const char *)d->undo_log.path.ptr);
        } else if (found == UNDO_LOG_FOUND_BUSY) {
            editor_message_at(ed, MESSAGE_WARNING,
                              "'%.*s' is open in another session: its undo history here is kept "
                              "in memory only",
                              (int)name.len, (const char *)name.ptr);
        }
    }
    // One prompt for what a session left: the log's question, which names
    // the recovery file, now or once the buffer is the one edited; failing
    // that, this line. Out of memory here only loses the notice.
    if (!(d == ed->doc && ask_about_left(ed)) && d->undo_log.left_edits == 0 &&
        recovery_path(ed->scratch, d->path, &recovery) == CX_OK &&
        file_exists(ed->scratch, recovery)) {
        editor_message_at(ed, MESSAGE_WARNING,
                          "Unsaved changes from an earlier session are in '%.*s'",
                          (int)recovery.len, (const char *)recovery.ptr);
    }
    arena_rewind(mark);
}

void undo_log_attach_waiting(Editor *ed) {
    bool any = false;
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        if (!ed->buffers[i]->doc.undo_log.wanted) continue;
        undo_log_attach(ed, &ed->buffers[i]->doc);
        any = true;
    }
    if (any) editor_wake(ed);
}

bool undo_log_flush_all(Editor *ed) {
    bool said = false;
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        UndoLog *l = &d->undo_log;
        Status st = undo_log_flush(l, ed->scratch, &d->history, d->history_drops, ed->now_ms,
                                   ed->loop);
        (void)st; // a failure is kept in the log's problems, told of below
        if (l->started) ed->undo_logs_written = true;
        if (l->problems != l->problems_told) {
            editor_message(ed, true, "Undo history no longer kept: %s", l->problem.msg);
            l->problems_told = l->problems;
            said = true;
        }
    }
    if (ask_about_left(ed)) said = true;
    return said;
}

Status undo_log_set_aside(Editor *ed, Document *d) {
    UndoLog *l = &d->undo_log;
    Err err = {0};
    bool renamed = l->started && !l->frozen;
    Status st;

    if (l->path.len == 0) {
        editor_message(ed, true, "This buffer's undo history is not kept in a file");
        return CX_ERR_INVALID_ARG;
    }
    st = document_forget_history(d, ed->now_ms);
    if (st != CX_OK) {
        editor_message(ed, true, "cannot start the undo history again: %s", status_name(st));
        return st;
    }
    if (renamed) st = undo_log_put_aside(l, ed->scratch, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
        return st;
    }
    if (renamed) {
        editor_message(ed, false,
                       "Undo history started again; the old one is in '%.*s" UNDO_LOG_ASIDE "'",
                       (int)l->path.len, (const char *)l->path.ptr);
    } else {
        editor_message(ed, false, "Undo history started again");
    }
    return CX_OK;
}

// A log or a log put aside, found by clean_old_logs.
typedef struct UndoLogFile {
    Str path;
    i64 mtime_ns;
} UndoLogFile;

// Removes old logs and lock files, as "Clean-up" at the top of the header
// says, if this session wrote a log.
static void clean_old_logs(Editor *ed) {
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
        if (st != CX_OK || file_stat(ed->scratch, file.path, &stat) != CX_OK) continue;
        if (str_ends_with(list.items[i].name, S(UNDO_LOG_LOCK))) {
            // Taking it shows that nobody holds it; releasing it removes it.
            File lock = {0};
            bool left;
            if (stat.mtime_ns < oldest &&
                file_lock_take(ed->scratch, file.path, &lock, &left, NULL) == CX_OK) {
                file_lock_release(ed->scratch, file.path, &lock);
            }
            continue;
        }
        file.mtime_ns = stat.mtime_ns;
        st = ARRAY_PUSH(ed->scratch, &files, &file);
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

void undo_log_end(Editor *ed, bool asked) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        UndoLog *l = &d->undo_log;
        if (l->path.len == 0) continue;
        if (document_commit(d, ed->now_ms) == CX_OK) {
            Status logged = undo_log_flush(l, ed->scratch, &d->history, d->history_drops,
                                           ed->now_ms, NULL);
            (void)logged; // the session ends either way; what was not written is lost with it
        }
        if (l->started) ed->undo_logs_written = true;
        if (!asked && document_is_modified(d)) file_close(&l->lock);
        undo_log_destroy(l);
    }
    clean_old_logs(ed);
}
