#include "editor/disk_watch.h"

#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/document.h"
#include "editor/editor.h"
#include "editor/popup.h"
#include "platform/file.h"
#include "platform/file_watch.h"
#include "platform/loop.h"

bool disk_watch_check_buffer(Editor *ed, Buffer *b) {
    static const PopupAnswer CHANGED[] = {{S_INIT("Reload from disk"), S_INIT("reload!")},
                                          {S_INIT("Keep mine, write over it"), S_INIT("write!")}};
    StrBuf question;
    Document *d = &b->doc;
    Str name = editor_display_path(ed, editor_buffer_name(b));
    DocumentDiskState told, state;
    ArenaMark mark;
    FileStat now = {0};
    bool changed = false;
    u64 now_hash = 0;
    bool hash_known = false;
    Err err = {0};
    Status st;

    strbuf_init(&question, ed->scratch);
    if (!ed->disk_watch_on || d->path.len == 0 || !d->disk_known) return false;
    told = document_disk_state(d);
    mark = arena_mark(ed->scratch);
    st = file_stat(ed->scratch, d->path, &now);
    arena_rewind(mark);
    if (st != CX_OK && st != CX_ERR_NOT_FOUND) {
        if (d->disk_stat_failed) return false;
        d->disk_stat_failed = true;
        editor_message(ed, true, "Cannot look at '%.*s': %s", (int)name.len, (const char *)name.ptr,
                       status_name(st));
        return true;
    }
    if (st == CX_ERR_NOT_FOUND) {
        d->disk_stat_failed = false;
        if (!d->disk_exists || told == DOCUMENT_DISK_GONE) return false;
        state = DOCUMENT_DISK_GONE;
        now = (FileStat){0};
    } else {
        mark = arena_mark(ed->scratch);
        st = document_check_disk(d, ed->scratch, &now, &changed, &now_hash, &hash_known);
        arena_rewind(mark);
        if (st == CX_ERR_NOT_FOUND) {
            d->disk_stat_failed = false;
            if (!d->disk_exists || told == DOCUMENT_DISK_GONE) return false;
            state = DOCUMENT_DISK_GONE;
            now = (FileStat){0};
        } else if (st == CX_ERR_BUSY) {
            ed->disk_unsettled = true;
            return false;
        } else if (st != CX_OK) {
            if (d->disk_stat_failed) return false;
            d->disk_stat_failed = true;
            editor_message(ed, true, "Cannot look at '%.*s': %s", (int)name.len,
                           (const char *)name.ptr, status_name(st));
            return true;
        } else {
            d->disk_stat_failed = false;
            if (!changed) {
                d->disk_alert = DOCUMENT_DISK_SAME;
                d->disk_alert_seen_hash = 0;
                d->disk_alert_seen_hash_known = false;
                return told != DOCUMENT_DISK_SAME;
            }
            if (told == DOCUMENT_DISK_CHANGED && now.size == d->disk_alert_seen.size &&
                now.mtime_ns == d->disk_alert_seen.mtime_ns &&
                (!hash_known ||
                 (d->disk_alert_seen_hash_known && now_hash == d->disk_alert_seen_hash))) {
                return false;
            }
            state = DOCUMENT_DISK_CHANGED;
            if (ed->auto_reload && !document_is_modified(d)) {
                st = document_reload(d, ed->scratch, ed->now_ms, &err);
                if (st == CX_OK) {
                    editor_message(ed, false, "Reloaded '%.*s': changed on disk", (int)name.len,
                                   (const char *)name.ptr);
                    return true;
                }
                if (st == CX_ERR_BUSY) {
                    ed->disk_unsettled = true;
                    return false;
                }
            }
        }
    }

    d->disk_alert = state;
    d->disk_alert_seen = now;
    d->disk_alert_seen_hash = now_hash;
    d->disk_alert_seen_hash_known = hash_known;
    d->disk_alert_base = d->disk;
    d->disk_alert_base_exists = d->disk_exists;
    if (err.code != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
    } else if (state == DOCUMENT_DISK_GONE) {
        editor_message(ed, false, "'%.*s' is gone from disk; :w writes it again", (int)name.len,
                       (const char *)name.ptr);
    } else if (b == ed->buffer && ed->mode == MODE_NORMAL && !ed->dialog.box.shown &&
               strbuf_appendf(&question, "'%.*s' changed on disk.", (int)name.len,
                              (const char *)name.ptr) == CX_OK &&
               popup_ask(ed, strbuf_str(&question), CHANGED, (i32)ARRAY_COUNT(CHANGED)) == CX_OK) {
        return true;
    } else {
        editor_message(ed, false, "'%.*s' changed on disk; :reload! to take it, :w! to keep yours",
                       (int)name.len, (const char *)name.ptr);
    }
    return true;
}

typedef enum DiskWatchWhich {
    DISK_WATCH_ALL,
    DISK_WATCH_UNWATCHED, // buffers in no directory with a working watch
    DISK_WATCH_STIRRED,   // buffers in a directory stirred since the last check
} DiskWatchWhich;

// Checks the buffers `which` names, and takes the stirs away.
static bool check_buffers(Editor *ed, DiskWatchWhich which) {
    bool changed = false;
    isize i;
    if (which != DISK_WATCH_STIRRED) ed->disk_unsettled = false;
    for (i = 0; i < ed->buffer_count; i++) {
        const DiskWatchDir *dir = ed->buffers[i]->disk_dir;
        bool watched = dir && dir->watch;
        if (which == DISK_WATCH_UNWATCHED && watched) continue;
        if (which == DISK_WATCH_STIRRED && !(dir && dir->stirred)) continue;
        if (disk_watch_check_buffer(ed, ed->buffers[i])) changed = true;
    }
    if (which != DISK_WATCH_UNWATCHED) {
        for (i = 0; i < DISK_WATCH_DIRS_MAX; i++) ed->disk_watch.dirs[i].stirred = false;
    }
    return changed;
}

bool disk_watch_check_all(Editor *ed) {
    return check_buffers(ed, DISK_WATCH_ALL);
}

bool disk_watch_poll(Editor *ed) {
    if (ed->disk_unsettled) return check_buffers(ed, DISK_WATCH_ALL);
    if (ed->focus_events_seen) return false;
    return check_buffers(ed, DISK_WATCH_UNWATCHED);
}

// The settling time after a directory's first stir is over.
static void on_settled(void *user) {
    Editor *ed = user;
    loop_timer_cancel(ed->disk_watch.settle);
    ed->disk_watch.settle = NULL;
    ed->now_ms = (i64)loop_now_ms(ed->loop);
    if (check_buffers(ed, DISK_WATCH_STIRRED)) editor_wake(ed);
}

// A watched directory reports a change, or that its watch has failed: then
// the watch is stopped, its buffers are polled from now on, and checked
// with the others in case the failure hid a change. Either way the files
// are looked at DISK_WATCH_SETTLE_MS after the first stir, or at once if
// the timer cannot be had.
static void on_dir_changed(void *user, Status st) {
    DiskWatchDir *dir = user;
    Editor *ed = dir->ed;
    Status started;
    if (st != CX_OK) {
        log_write(&ed->log, LOG_WARN, "watching %.*s failed, polling it instead: %s",
                  (int)dir->dir.len, (const char *)dir->dir.ptr, status_name(st));
        file_watch_stop(dir->watch);
        dir->watch = NULL;
    }
    dir->stirred = true;
    if (ed->disk_watch.settle) return;
    started = loop_timer_start(ed->loop, DISK_WATCH_SETTLE_MS, 0, on_settled, ed,
                               &ed->disk_watch.settle, NULL);
    if (started != CX_OK && check_buffers(ed, DISK_WATCH_STIRRED)) editor_wake(ed);
}

// The directory `dir` (in scratch), watched: one already watched, or a free
// slot with a new watch, which may have failed to start. NULL when every
// slot is taken, or its name cannot be kept.
static DiskWatchDir *watch_dir(Editor *ed, Str dir) {
    DiskWatch *w = &ed->disk_watch;
    DiskWatchDir *slot = NULL;
    Err err = {0};
    Status st;
    isize i;
    for (i = 0; i < DISK_WATCH_DIRS_MAX; i++) {
        DiskWatchDir *d = &w->dirs[i];
        if (d->dir.len == 0 && !slot) slot = d;
        if (d->dir.len > 0 && str_eq(d->dir, dir)) return d;
    }
    if (!slot) return NULL;
    if (!w->names[0].base) {
        if (arena_init(&w->names[0], MB(4)) != CX_OK) return NULL;
        if (arena_init(&w->names[1], MB(4)) != CX_OK) {
            arena_destroy(&w->names[0]);
            return NULL;
        }
    }
    if (str_copy(&w->names[w->names_slot], dir, &slot->dir) != CX_OK) return NULL;
    slot->ed = ed;
    slot->stirred = false;
    st = file_watch_start(ed->loop, ed->scratch, dir, on_dir_changed, slot, &slot->watch, &err);
    if (st != CX_OK) {
        log_write(&ed->log, LOG_INFO, "%.*s: %s; polling it instead", (int)dir.len,
                  (const char *)dir.ptr, err.msg);
    }
    return slot;
}

// After a directory is let go, the names still in use move to the other
// arena. Should one not fit, they all stay where they are, with the let-go
// names among them, until the next time.
void disk_watch_sync(Editor *ed) {
    DiskWatch *w = &ed->disk_watch;
    bool let_go = false;
    isize i;
    if (!ed->loop || !ed->disk_watch_on) return;
    for (i = 0; i < DISK_WATCH_DIRS_MAX; i++) w->dirs[i].used = false;
    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        const Document *d = &b->doc;
        ArenaMark mark = arena_mark(ed->scratch);
        Str full = d->path, dir;
        if (d->path.len > 0 && !path_is_absolute(full) &&
            path_join(ed->scratch, ed->cwd, d->path, &full) != CX_OK) {
            full = (Str){0};
        }
        dir = path_dir(full);
        if (dir.len == 0 || !d->disk_known) {
            b->disk_dir = NULL;
        } else if (!b->disk_dir || !str_eq(b->disk_dir->dir, dir)) {
            b->disk_dir = watch_dir(ed, dir);
        }
        if (b->disk_dir) b->disk_dir->used = true;
        arena_rewind(mark);
    }
    for (i = 0; i < DISK_WATCH_DIRS_MAX; i++) {
        DiskWatchDir *d = &w->dirs[i];
        if (d->dir.len == 0 || d->used) continue;
        if (d->watch) file_watch_stop(d->watch);
        *d = (DiskWatchDir){0};
        let_go = true;
    }
    if (!let_go) return;
    {
        Arena *to = &w->names[1 - w->names_slot];
        Str moved[DISK_WATCH_DIRS_MAX];
        Status st = CX_OK;
        for (i = 0; i < DISK_WATCH_DIRS_MAX && st == CX_OK; i++) {
            moved[i] = (Str){0};
            if (w->dirs[i].dir.len > 0) st = str_copy(to, w->dirs[i].dir, &moved[i]);
        }
        if (st != CX_OK) {
            arena_reset(to);
            return;
        }
        for (i = 0; i < DISK_WATCH_DIRS_MAX; i++) w->dirs[i].dir = moved[i];
        arena_reset(&w->names[w->names_slot]);
        w->names_slot = 1 - w->names_slot;
    }
}

void disk_watch_destroy(Editor *ed) {
    DiskWatch *w = &ed->disk_watch;
    isize i;
    if (w->settle) loop_timer_cancel(w->settle);
    for (i = 0; i < DISK_WATCH_DIRS_MAX; i++) {
        if (w->dirs[i].watch) file_watch_stop(w->dirs[i].watch);
    }
    if (w->names[0].base) {
        arena_destroy(&w->names[0]);
        arena_destroy(&w->names[1]);
    }
    *w = (DiskWatch){0};
}
