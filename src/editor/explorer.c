#include "editor/explorer.h"

#include "core/array.h"
#include "core/input.h"
#include "core/num.h"
#include "core/path.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "editor/file_walk.h"
#include "editor/panel.h"
#include "platform/file.h"
#include "platform/file_watch.h"
#include "platform/job.h"
#include "platform/loop.h"

static void sync_watches(Editor *ed);

// The rows of the tree as drawn, by node, top to bottom.
typedef ARRAY_OF(i32) Rows;

// A directory of the tree before it was read again, and the same one after.
typedef struct Pair {
    i32 before;
    i32 after;
} Pair;

// What a job listing one directory has: arenas of its own and copies of what
// it needs, so that the worker touches nothing the main thread does. `list`,
// `status` and `err` are the worker's until `done` has run.
struct ExplorerListing {
    Editor *ed;
    ExplorerListing *next;
    Job *job;
    u64 generation; // of the tree the directory is in
    i32 node;
    bool show_hidden;
    Arena arena;   // the listing
    Arena scratch; // working memory, and the paths below
    Str root, rel, dir;
    DirList list;
    Status status;
    Err err;
};

// The working memory of a job's listing.
#define EXPLORER_JOB_SCRATCH_BYTES MB(16)

// What a job deleting a directory has: the path and an arena of its own to
// work in, so that the worker touches nothing the main thread does. `status`
// and `err` are the worker's until `done` has run; `status` is
// CX_ERR_CANCELLED for as long as the work has not run.
struct ExplorerDelete {
    Editor *ed;
    ExplorerDelete *next;
    Arena arena; // the worker's working memory, and the two paths
    Str path;    // in full
    Str shown;   // as the messages name it
    Status status;
    Err err;
};

// The working memory of a job deleting a directory: about a directory's
// listing for each level of the tree (dir_remove_all).
#define EXPLORER_DELETE_BYTES MB(64)

void explorer_destroy(Explorer *x) {
    ExplorerListing *l;
    isize i;
    x->ending = true;
    if (x->settle) loop_timer_cancel(x->settle);
    for (i = 0; i < EXPLORER_WATCH_MAX; i++) {
        if (x->watches[i].watch) file_watch_stop(x->watches[i].watch);
    }
    for (l = x->listings; l; l = l->next) job_cancel(l->job);
    while (x->loop && x->jobs_running > 0) loop_turn(x->loop);
    arena_destroy(&x->watch_names[0]);
    arena_destroy(&x->watch_names[1]);
    arena_destroy(&x->arenas[0]);
    arena_destroy(&x->arenas[1]);
    arena_destroy(&x->listing);
    *x = (Explorer){0};
}

bool explorer_focused(const Editor *ed) {
    LayoutRect panel;
    if (!ed->panel.focused || ed->mode != MODE_NORMAL) return false;
    panel_place(ed, &panel);
    return panel.width > 0;
}

// Says what `err` holds when `st` is a failure; returns `st`.
static Status said(Editor *ed, Status st, const Err *err) {
    if (st != CX_OK && err->msg[0]) editor_message(ed, true, "%s", err->msg);
    return st;
}

// The path of `node`, in `a`: if `full`, the root's with the names below it
// joined as the system joins them; otherwise the names from the root down,
// with '/' between them, as file_walk_dir takes it ("" for the root).
static Status node_path(const Explorer *x, Arena *a, i32 node, bool full, Str *out) {
    i32 chain[EXPLORER_DEPTH_MAX + 1];
    i32 n = 0, i;
    Str path = full ? x->root : (Str){0};
    *out = (Str){0};
    for (; node > 0; node = x->nodes.items[node].parent) chain[n++] = node;
    for (i = n - 1; i >= 0; i--) {
        Str name = x->nodes.items[chain[i]].name;
        if (full) {
            TRY(path_join(a, path, name, &path));
        } else if (path.len > 0) {
            Str parts[2] = {path, name};
            TRY(str_join(a, parts, 2, S("/"), &path));
        } else {
            path = name;
        }
    }
    *out = path;
    return CX_OK;
}

static int by_kind_and_name(const void *a, const void *b, void *ctx) {
    const DirEntry *x = a, *y = b;
    (void)ctx;
    if (x->is_dir != y->is_dir) return x->is_dir ? -1 : 1;
    return str_compare(x->name, y->name);
}

// The entries of directory `dir`, which is `rel` below `root`, as the explorer
// shows them: file_walk_dir's, a link to a directory made a directory, and
// sorted. The list is in `a`; `scratch` is left as found. CX_ERR_OOM if `a`
// has no room for them all.
static Status list_dir(Arena *a, Arena *scratch, Str root, Str rel, Str dir, bool show_hidden,
                       DirList *out, Err *err) {
    isize i;
    Status st = file_walk_dir(a, scratch, root, rel, show_hidden, out, err);
    for (i = 0; st == CX_OK && i < out->len; i++) {
        DirEntry *e = &out->items[i];
        ArenaMark mark = arena_mark(scratch);
        FileStat stat;
        Str path;
        if (!e->is_link) continue;
        st = path_join(scratch, dir, e->name, &path);
        if (st == CX_OK) e->is_dir = file_stat(scratch, path, &stat) == CX_OK && stat.is_dir;
        arena_rewind(mark);
    }
    if (st != CX_OK) {
        *out = (DirList){0};
        return st;
    }
    sort_array(out->items, out->len, sizeof out->items[0], by_kind_and_name, NULL);
    return CX_OK;
}

// Puts the entries of `list` into the tree as those of directory `node`, at
// the end of `nodes`. On failure the tree is as it was and `err` says why;
// `shown` is the directory's name for the message.
static Status attach_listing(Explorer *x, i32 node, const DirList *list, Str shown, Err *err) {
    Arena *a = &x->arenas[x->slot];
    isize first = x->nodes.len, i;
    Status st = ARRAY_RESERVE(a, &x->nodes, first + list->len);

    for (i = 0; st == CX_OK && i < list->len; i++) {
        ExplorerNode n = {0};
        n.parent = node;
        n.depth = x->nodes.items[node].depth + 1;
        n.is_dir = list->items[i].is_dir;
        st = str_copy(a, list->items[i].name, &n.name);
        if (st == CX_OK) x->nodes.items[x->nodes.len++] = n;
    }
    if (st != CX_OK) {
        x->nodes.len = first;
        return ERR(err, st, "cannot list '%.*s': %s", (int)shown.len, (const char *)shown.ptr,
                   status_name(st));
    }
    x->nodes.items[node].first = (i32)first;
    x->nodes.items[node].count = (i32)list->len;
    x->nodes.items[node].read = true;
    return CX_OK;
}

// Frees a listing record and what it holds.
static void listing_free(Explorer *x, ExplorerListing *l) {
    arena_destroy(&l->arena);
    arena_destroy(&l->scratch);
    pool_free(&x->listing_pool, l);
}

// On a worker thread: lists the directory into the record's arenas.
static void listing_work(Job *job, void *user) {
    ExplorerListing *l = user;
    if (job_is_cancelled(job)) {
        l->status = CX_ERR_CANCELLED;
        return;
    }
    l->status = list_dir(&l->arena, &l->scratch, l->root, l->rel, l->dir, l->show_hidden, &l->list,
                         &l->err);
}

// Back on the main thread: the entries go into the tree if it is the one the
// directory was asked in, else they are dropped. What the worker left in the
// record is read here, after which the record is let go. A root that had no
// rows to choose from until now has its first chosen.
static void listing_done(void *user, bool cancelled) {
    ExplorerListing *l = user;
    Editor *ed = l->ed;
    Explorer *x = &ed->explorer;
    ExplorerListing **link;
    Status st = l->status;
    Err err = l->err;

    for (link = &x->listings; *link != l; link = &(*link)->next) {
    }
    *link = l->next;
    x->jobs_running--;
    if (!cancelled && l->generation == x->generation) {
        ArenaMark mark = arena_mark(ed->scratch);
        Str shown = editor_display_path(ed, l->dir);
        ExplorerNode *n = &x->nodes.items[l->node];
        if (st == CX_OK) {
            st = attach_listing(x, l->node, &l->list, shown, &err);
        } else if (st == CX_ERR_OOM) {
            st = ERR(&err, CX_ERR_OVERFLOW, "%.*s has more entries than the explorer lists",
                     (int)shown.len, (const char *)shown.ptr);
        }
        n->loading = false;
        if (st != CX_OK) {
            n->open = false;
            editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        } else {
            if (x->selected == 0 && x->nodes.items[0].count > 0) {
                x->selected = x->nodes.items[0].first;
            }
            sync_watches(ed);
        }
        arena_rewind(mark);
    }
    editor_wake(ed);
    listing_free(x, l);
}

// Lists directory `node` (`rel` below the root, `dir` in full, `shown` for a
// message) on a job, and marks it as being read. The tree is not changed until
// the job's answer is taken in.
static Status start_listing(Editor *ed, i32 node, Str rel, Str dir, Str shown, Err *err) {
    Explorer *x = &ed->explorer;
    ExplorerListing *l;
    Status st;

    if (!ed->loop) {
        return ERR(err, CX_ERR_OVERFLOW, "%.*s has more entries than the explorer lists",
                   (int)shown.len, (const char *)shown.ptr);
    }
    if (!x->listing_pool_ready) {
        pool_init(&x->listing_pool, ed->perm, sizeof *l, _Alignof(ExplorerListing));
        x->listing_pool_ready = true;
    }
    l = pool_alloc_zero(&x->listing_pool);
    if (!l) {
        return ERR(err, CX_ERR_OOM, "cannot list '%.*s': %s", (int)shown.len,
                   (const char *)shown.ptr, status_name(CX_ERR_OOM));
    }
    l->ed = ed;
    l->generation = x->generation;
    l->node = node;
    l->show_hidden = x->show_hidden;
    st = arena_init(&l->arena, (usize)x->job_bytes);
    if (st == CX_OK) st = arena_init(&l->scratch, EXPLORER_JOB_SCRATCH_BYTES);
    if (st == CX_OK) st = str_copy(&l->scratch, x->root, &l->root);
    if (st == CX_OK) st = str_copy(&l->scratch, rel, &l->rel);
    if (st == CX_OK) st = str_copy(&l->scratch, dir, &l->dir);
    if (st != CX_OK) {
        listing_free(x, l);
        return ERR(err, st, "cannot list '%.*s': %s", (int)shown.len, (const char *)shown.ptr,
                   status_name(st));
    }
    st = job_start(ed->loop, listing_work, listing_done, l, &l->job, err);
    if (st != CX_OK) {
        listing_free(x, l);
        return st;
    }
    x->loop = ed->loop;
    l->next = x->listings;
    x->listings = l;
    x->jobs_running++;
    x->nodes.items[node].loading = true;
    return CX_OK;
}

// Reads directory `node` into the tree, its entries going at the end of
// `nodes`; or, where it has more entries than fit the room the main thread
// lists in, starts a job for it (the node is then `loading`, and `read` once
// the job has answered). On failure the tree is as it was and `err` says why.
static Status read_dir(Editor *ed, i32 node, Err *err) {
    Explorer *x = &ed->explorer;
    Str rel, dir, shown;
    DirList list = {0};
    Err listing = {0};
    Status st;

    TRY(node_path(x, ed->scratch, node, false, &rel));
    TRY(node_path(x, ed->scratch, node, true, &dir));
    shown = editor_display_path(ed, dir);
    arena_reset(&x->listing);
    st = list_dir(&x->listing, ed->scratch, x->root, rel, dir, x->show_hidden, &list, &listing);
    if (st == CX_ERR_OOM) return start_listing(ed, node, rel, dir, shown, err);
    if (st != CX_OK) {
        if (err) *err = listing;
        return st;
    }
    st = attach_listing(x, node, &list, shown, err);
    arena_reset(&x->listing);
    return st;
}

// The entry of directory `dir` called `name`, or -1.
static i32 find_child(const Explorer *x, i32 dir, Str name) {
    const ExplorerNode *d = &x->nodes.items[dir];
    i32 i;
    for (i = d->first; i < d->first + d->count; i++) {
        if (str_eq(x->nodes.items[i].name, name)) return i;
    }
    return -1;
}

// Opens directory `node`, reading it the first time.
static Status open_dir(Editor *ed, i32 node, Err *err) {
    Explorer *x = &ed->explorer;
    if (x->nodes.items[node].depth >= EXPLORER_DEPTH_MAX) {
        return ERR(err, CX_ERR_OVERFLOW, "directories more than %d deep are not opened",
                   EXPLORER_DEPTH_MAX);
    }
    if (!x->nodes.items[node].read && !x->nodes.items[node].loading) TRY(read_dir(ed, node, err));
    x->nodes.items[node].open = true;
    return CX_OK;
}

// Builds the tree of `root` afresh in the other arena. If `root` is the root
// already, each directory that was open is read again and opened, and the row
// chosen stays chosen, or failing that the nearest directory above it that is
// still there; one that cannot be read now is left closed. Reserves the arenas
// the first time. If the root cannot be read, the tree is left as it was.
static Status rebuild(Editor *ed, Str root, Err *err) {
    Explorer *x = &ed->explorer;
    ExplorerNodes before = x->nodes;
    Str root_before = x->root;
    i32 slot_before = x->slot, chosen = x->selected, way[EXPLORER_DEPTH_MAX + 1], way_len = 0, i;
    bool same = x->root.len > 0 && str_eq(root, x->root);
    ExplorerNode top = {0};
    ARRAY_OF(Pair) pairs = {0};
    ExplorerListing *listing;
    Pair pair = {0, 0};
    isize q;
    Status st = CX_OK;

    if (!x->arenas[0].base) {
        st = arena_init(&x->arenas[0], EXPLORER_TREE_BYTES);
        if (st == CX_OK) st = arena_init(&x->arenas[1], EXPLORER_TREE_BYTES);
        if (st == CX_OK) st = arena_init(&x->listing, EXPLORER_SYNC_BYTES);
        if (st != CX_OK) {
            arena_destroy(&x->arenas[0]);
            arena_destroy(&x->arenas[1]);
            arena_destroy(&x->listing);
            return ERR(err, st, "cannot reserve memory for the explorer");
        }
        x->job_bytes = EXPLORER_LIST_BYTES;
        x->clicked = -1;
    }
    for (i = same ? chosen : 0; i > 0; i = before.items[i].parent) way[way_len++] = i;

    x->slot = 1 - x->slot;
    x->generation++;
    arena_reset(&x->arenas[x->slot]);
    x->nodes = (ExplorerNodes){0};
    x->selected = 0;
    top.parent = -1;
    top.is_dir = true;
    top.open = true;
    st = str_copy(&x->arenas[x->slot], root, &x->root);
    if (st == CX_OK) st = ARRAY_PUSH(&x->arenas[x->slot], &x->nodes, &top);
    if (st == CX_OK) st = read_dir(ed, 0, err);
    if (st != CX_OK) {
        x->slot = slot_before;
        x->generation--;
        x->nodes = before;
        x->root = root_before;
        x->selected = chosen;
        return err && err->msg[0] == 0 ? ERR(err, st, "cannot list the files: %s", status_name(st))
                                       : st;
    }

    if (same) st = ARRAY_PUSH(ed->scratch, &pairs, &pair);
    for (q = 0; st == CX_OK && q < pairs.len; q++) {
        const ExplorerNode *dir = &before.items[pairs.items[q].before];
        i32 k;
        for (k = dir->first; st == CX_OK && k < dir->first + dir->count; k++) {
            i32 now;
            if (!before.items[k].open && k != chosen) continue;
            now = find_child(x, pairs.items[q].after, before.items[k].name);
            if (now < 0) continue;
            for (i = 0; i < way_len; i++) {
                if (way[i] == k) x->selected = now;
            }
            if (!before.items[k].open || !x->nodes.items[now].is_dir ||
                read_dir(ed, now, NULL) != CX_OK) {
                continue;
            }
            x->nodes.items[now].open = true;
            pair = (Pair){k, now};
            st = ARRAY_PUSH(ed->scratch, &pairs, &pair);
        }
    }
    if (x->selected == 0 && x->nodes.items[0].count > 0) x->selected = x->nodes.items[0].first;
    arena_reset(&x->arenas[slot_before]);
    x->clicked = x->clicked == chosen && same ? x->selected : -1;
    for (listing = x->listings; listing; listing = listing->next) {
        if (listing->generation != x->generation) job_cancel(listing->job);
    }
    if (ed->panel.shown) sync_watches(ed);
    return st;
}

// The rows of the tree, top to bottom: the entries of the root, each open
// directory's below it.
static Status list_rows(const Explorer *x, Arena *a, Rows *out) {
    i32 dirs[EXPLORER_DEPTH_MAX + 1], at[EXPLORER_DEPTH_MAX + 1], top = 0;
    *out = (Rows){0};
    if (x->nodes.len == 0) return CX_OK;
    dirs[0] = 0;
    at[0] = 0;
    while (top >= 0) {
        const ExplorerNode *dir = &x->nodes.items[dirs[top]];
        i32 child;
        if (at[top] >= dir->count) {
            top--;
            continue;
        }
        child = dir->first + at[top]++;
        TRY(ARRAY_PUSH(a, out, &child));
        if (x->nodes.items[child].open) {
            top++;
            dirs[top] = child;
            at[top] = 0;
        }
    }
    return CX_OK;
}

// Where the row chosen is among `rows`, or -1.
static isize chosen_row(const Explorer *x, const Rows *rows) {
    isize i;
    for (i = 0; i < rows->len; i++) {
        if (rows->items[i] == x->selected) return i;
    }
    return -1;
}

// Chooses the entry at `path` (a full path, or one from the working
// directory), opening the directories on the way.
static Status choose_path(Editor *ed, Str path, Err *err) {
    Explorer *x = &ed->explorer;
    Str full = path, rel, shown;
    isize at = 0;
    i32 node = 0;

    if (!path_is_absolute(full)) TRY(path_join(ed->scratch, ed->cwd, full, &full));
    TRY(path_normalize(ed->scratch, full, &full));
    shown = editor_display_path(ed, full);
    if (!path_relative(full, x->root, &rel)) {
        return ERR(err, CX_ERR_NOT_FOUND, "'%.*s' is not below the explorer's root",
                   (int)shown.len, (const char *)shown.ptr);
    }
    while (at < rel.len) {
        isize end = at;
        Str step;
        while (end < rel.len && !path_is_sep(rel.ptr[end])) end++;
        step = (Str){rel.ptr + at, end - at};
        at = end + 1;
        if (step.len == 0 || str_eq(step, S("."))) continue;
        if (x->nodes.items[node].is_dir) TRY(open_dir(ed, node, err));
        node = x->nodes.items[node].is_dir ? find_child(x, node, step) : -1;
        if (node < 0) {
            return ERR(err, CX_ERR_NOT_FOUND, "%.*s is hidden or ignored in the explorer",
                       (int)shown.len, (const char *)shown.ptr);
        }
    }
    if (node > 0) x->selected = node;
    return CX_OK;
}

// Reads the tree again, if it is shown; says what failed itself. The work of
// explorer_refresh, also done by the watch timer and on focus, where there is
// no command.
static Status refresh(Editor *ed) {
    Err err = {0};
    if (!ed->panel.shown) return CX_OK;
    return said(ed, rebuild(ed, ed->explorer.root, &err), &err);
}

// --- Watching the disk ---------------------------------------------------------

// The settling time after the first change in a watched directory is over:
// reads the tree again. A failure is said by refresh itself.
static void watch_settled(void *user) {
    Editor *ed = user;
    Explorer *x = &ed->explorer;
    ArenaMark mark = arena_mark(ed->scratch);
    Status refreshed;
    if (x->settle) {
        loop_timer_cancel(x->settle);
        x->settle = NULL;
    }
    ed->now_ms = (i64)loop_now_ms(ed->loop);
    refreshed = refresh(ed);
    (void)refreshed;
    arena_rewind(mark);
    editor_wake(ed);
}

// A watched directory reports a change, or that its watch has failed: then
// the watch is stopped and the tree is left to be read again on focus. Either
// way the tree is read again EXPLORER_SETTLE_MS after the first change, or at
// once if the timer cannot be had.
static void watch_changed(void *user, Status st) {
    ExplorerWatch *w = user;
    Editor *ed = w->ed;
    Explorer *x = &ed->explorer;
    if (st != CX_OK) {
        log_write(&ed->log, LOG_WARN, "watching %.*s failed: %s", (int)w->dir.len,
                  (const char *)w->dir.ptr, status_name(st));
        file_watch_stop(w->watch);
        w->watch = NULL;
    }
    if (x->settle) return;
    if (loop_timer_start(ed->loop, EXPLORER_SETTLE_MS, 0, watch_settled, ed, &x->settle, NULL) !=
        CX_OK) {
        watch_settled(ed);
    }
}

// Brings the watches into line with the tree: one on each open directory that
// is shown (all the way up from it to the root), and none while the panel is
// hidden. A watch already there is kept, so that no change is missed meanwhile.
// One that cannot be made is logged and left to the refresh on focus, as is any
// directory past EXPLORER_WATCH_MAX. Does nothing before the editor has a loop.
static void sync_watches(Editor *ed) {
    Explorer *x = &ed->explorer;
    ArenaMark mark = arena_mark(ed->scratch);
    bool changed = false;
    isize n, i;

    if (!ed->loop) return;
    for (i = 0; i < EXPLORER_WATCH_MAX; i++) x->watches[i].used = false;
    for (n = 0; ed->panel.shown && n < x->nodes.len; n++) {
        const ExplorerNode *d = &x->nodes.items[n];
        ExplorerWatch *slot = NULL, *free_slot = NULL;
        Str dir = {0};
        Err err = {0};
        i32 up;
        if (!d->is_dir || !d->read || !d->open) continue;
        for (up = d->parent; up >= 0 && x->nodes.items[up].open; up = x->nodes.items[up].parent) {
        }
        if (up >= 0 || node_path(x, ed->scratch, (i32)n, true, &dir) != CX_OK) continue;
        for (i = 0; i < EXPLORER_WATCH_MAX; i++) {
            ExplorerWatch *w = &x->watches[i];
            if (w->dir.len > 0 && str_eq(w->dir, dir)) slot = w;
            if (w->dir.len == 0 && !free_slot) free_slot = w;
        }
        if (slot) {
            slot->used = true;
            continue;
        }
        if (!free_slot) continue;
        if (!x->watch_names[0].base) {
            if (arena_init(&x->watch_names[0], MB(1)) != CX_OK) continue;
            if (arena_init(&x->watch_names[1], MB(1)) != CX_OK) {
                arena_destroy(&x->watch_names[0]);
                continue;
            }
        }
        if (str_copy(&x->watch_names[x->watch_names_slot], dir, &free_slot->dir) != CX_OK) continue;
        free_slot->ed = ed;
        free_slot->used = true;
        changed = true;
        x->loop = ed->loop;
        if (file_watch_start(ed->loop, ed->scratch, dir, watch_changed, free_slot, &free_slot->watch,
                             &err) != CX_OK) {
            log_write(&ed->log, LOG_INFO, "%.*s: %s; reading it again on focus instead", (int)dir.len,
                      (const char *)dir.ptr, err.msg);
        }
    }
    for (i = 0; i < EXPLORER_WATCH_MAX; i++) {
        ExplorerWatch *w = &x->watches[i];
        if (w->dir.len == 0 || w->used) continue;
        if (w->watch) file_watch_stop(w->watch);
        *w = (ExplorerWatch){0};
        changed = true;
    }
    if (changed && x->watch_names[0].base) {
        Arena *to = &x->watch_names[1 - x->watch_names_slot];
        Str moved[EXPLORER_WATCH_MAX];
        Status st = CX_OK;
        for (i = 0; i < EXPLORER_WATCH_MAX && st == CX_OK; i++) {
            moved[i] = (Str){0};
            if (x->watches[i].dir.len > 0) st = str_copy(to, x->watches[i].dir, &moved[i]);
        }
        if (st == CX_OK) {
            for (i = 0; i < EXPLORER_WATCH_MAX; i++) x->watches[i].dir = moved[i];
            arena_reset(&x->watch_names[x->watch_names_slot]);
            x->watch_names_slot = 1 - x->watch_names_slot;
        } else {
            arena_reset(to);
        }
    }
    arena_rewind(mark);
}

// Shows the explorer, reading its tree: from the working directory if that
// is not its root, else again from its root.
static Status show(Editor *ed, Err *err) {
    if (ed->cwd.len == 0) return ERR(err, CX_ERR_NOT_FOUND, "the working directory is not known");
    TRY(rebuild(ed, ed->cwd, err));
    ed->panel.shown = true;
    sync_watches(ed);
    return CX_OK;
}

Status explorer_toggle(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Err err = {0};
    if (ed->panel.shown) {
        ed->panel.shown = false;
        ed->panel.focused = false;
        sync_watches(ed);
        return CX_OK;
    }
    TRY(said(ed, show(ed, &err), &err));
    ed->panel.focused = true;
    return CX_OK;
}

Status explorer_focus(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Err err = {0};
    if (!ed->panel.shown) TRY(said(ed, show(ed, &err), &err));
    ed->panel.focused = true;
    return CX_OK;
}

Status explorer_reveal(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Err err = {0};
    Status st;
    if (cc->doc->path.len == 0) {
        editor_message(ed, true, "This buffer has no file");
        return CX_ERR_NOT_FOUND;
    }
    TRY(explorer_focus(cc));
    st = said(ed, choose_path(ed, cc->doc->path, &err), &err);
    sync_watches(ed);
    return st;
}

Status explorer_leave(const CommandContext *cc) {
    cc->ed->panel.focused = false;
    return CX_OK;
}

// Chooses the row `by` rows below the one chosen (above for a negative
// `by`), or the first or last there is.
static Status move(const CommandContext *cc, isize by) {
    Explorer *x = &cc->ed->explorer;
    Rows rows;
    isize at;
    TRY(list_rows(x, cc->scratch, &rows));
    if (rows.len == 0) return CX_OK;
    at = num_clamp(num_max(chosen_row(x, &rows), 0) + by, 0, rows.len - 1);
    x->selected = rows.items[at];
    return CX_OK;
}

Status explorer_next(const CommandContext *cc) {
    return move(cc, 1);
}

Status explorer_previous(const CommandContext *cc) {
    return move(cc, -1);
}

Status explorer_page_down(const CommandContext *cc) {
    return move(cc, num_max(cc->ed->explorer.rows_shown, 1));
}

Status explorer_page_up(const CommandContext *cc) {
    return move(cc, -num_max(cc->ed->explorer.rows_shown, 1));
}

Status explorer_first(const CommandContext *cc) {
    return move(cc, -cc->ed->explorer.nodes.len);
}

Status explorer_last(const CommandContext *cc) {
    return move(cc, cc->ed->explorer.nodes.len);
}

Status explorer_open(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Explorer *x = &ed->explorer;
    Err err = {0};
    Str path;
    Status st;
    if (x->selected <= 0) return CX_OK;
    if (x->nodes.items[x->selected].is_dir) {
        if (x->nodes.items[x->selected].open) {
            x->nodes.items[x->selected].open = false;
            sync_watches(ed);
            return CX_OK;
        }
        st = said(ed, open_dir(ed, x->selected, &err), &err);
        sync_watches(ed);
        return st;
    }
    TRY(node_path(x, cc->scratch, x->selected, true, &path));
    TRY(editor_go_to_file(ed, path));
    ed->panel.focused = false;
    return CX_OK;
}

Status explorer_close_dir(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Explorer *x = &ed->explorer;
    i32 node = x->selected;
    if (node <= 0) return CX_OK;
    if (!x->nodes.items[node].open) node = x->nodes.items[node].parent;
    if (node <= 0) return CX_OK;
    x->nodes.items[node].open = false;
    x->selected = node;
    sync_watches(ed);
    return CX_OK;
}

// Opens the command line on `command` and the path of `node` from the root,
// with a separator after it if `as_dir`; the root's is empty.
static Status prompt_for(Editor *ed, const char *command, i32 node, bool as_dir) {
    Explorer *x = &ed->explorer;
    StrBuf line;
    Str full, rel;
    strbuf_init(&line, ed->scratch);
    TRY(strbuf_appendf(&line, "%s ", command));
    if (node > 0) {
        TRY(node_path(x, ed->scratch, node, true, &full));
        if (path_relative(full, x->root, &rel)) TRY(strbuf_append(&line, rel));
        if (as_dir) TRY(strbuf_append_byte(&line, CX_DIR_SEP));
    }
    return command_open_prompt(ed, PROMPT_COMMAND, strbuf_str(&line));
}

Status explorer_new(const CommandContext *cc) {
    Explorer *x = &cc->ed->explorer;
    i32 dir = x->selected;
    if (dir > 0 && !x->nodes.items[dir].is_dir) dir = x->nodes.items[dir].parent;
    return prompt_for(cc->ed, "explorer-new", dir, true);
}

Status explorer_rename(const CommandContext *cc) {
    if (cc->ed->explorer.selected <= 0) return CX_OK;
    return prompt_for(cc->ed, "explorer-rename", cc->ed->explorer.selected, false);
}

Status explorer_delete(const CommandContext *cc) {
    return explorer_typed_delete(cc, (Str){0});
}

Status explorer_refresh(const CommandContext *cc) {
    return refresh(cc->ed);
}

Status explorer_toggle_hidden(const CommandContext *cc) {
    Editor *ed = cc->ed;
    ed->explorer.show_hidden = !ed->explorer.show_hidden;
    editor_message(ed, false, "Hidden files %s", ed->explorer.show_hidden ? "shown" : "left out");
    return refresh(ed);
}

// --- Changes to the disk -------------------------------------------------------

// `argument` as a full path: as it is if it is one (after a leading "~"),
// else below the root, or the working directory before the explorer was
// first shown.
static Status resolve(Editor *ed, Str argument, Str *out) {
    Str base = ed->explorer.root.len > 0 ? ed->explorer.root : ed->cwd;
    *out = (Str){0};
    TRY(path_expand_home(ed->scratch, argument, ed->home, &argument));
    if (!path_is_absolute(argument)) TRY(path_join(ed->scratch, base, argument, &argument));
    return path_normalize(ed->scratch, argument, out);
}

// Asks `question` in the dialog, with one answer, `label`: the typed command
// `command` with `argument`. CX_ERR_BUSY once asked.
static Status ask(Editor *ed, Str question, const char *command, Str argument, Str label) {
    PopupAnswer answer = {label, {0}};
    StrBuf line;
    strbuf_init(&line, ed->scratch);
    TRY(strbuf_appendf(&line, "%s %.*s", command, (int)argument.len, (const char *)argument.ptr));
    answer.line = strbuf_str(&line);
    TRY(popup_ask(ed, question, &answer, 1));
    return CX_ERR_BUSY;
}

// After a change to the disk, made or failed (`st`, `err`): says what went
// wrong, and reads the tree again if it is shown, choosing `chosen` if that is
// not empty. Where `chosen` is not listed (hidden or ignored), the row chosen
// is what reading the tree again left.
static Status after_change(Editor *ed, Status st, const Err *err, Str chosen) {
    Err tree = {0};
    if (st != CX_OK) editor_message(ed, true, "%s", err->msg);
    if (!ed->panel.shown) return st;
    if (rebuild(ed, ed->explorer.root, &tree) != CX_OK) {
        editor_message(ed, true, "%s", tree.msg);
    } else if (st == CX_OK && chosen.len > 0) {
        // Not listed (hidden or ignored): the row chosen stays as rebuild left it.
        Status ignored = choose_path(ed, chosen, NULL);
        (void)ignored;
        sync_watches(ed);
    }
    return st;
}

static Status create(Editor *ed, Str argument, bool force) {
    bool is_dir = argument.len > 0 && path_is_sep(argument.ptr[argument.len - 1]);
    Err err = {0};
    StrBuf question;
    Str path, shown;
    File f;
    Status st;

    if (argument.len == 0) {
        editor_message(ed, true, "explorer-new needs a name");
        return CX_ERR_INVALID_ARG;
    }
    TRY(resolve(ed, argument, &path));
    shown = editor_display_path(ed, path);
    if (file_exists(ed->scratch, path) || dir_exists(ed->scratch, path)) {
        editor_message(ed, true, "'%.*s' already exists", (int)shown.len, (const char *)shown.ptr);
        return CX_ERR_EXISTS;
    }
    if (!force) {
        strbuf_init(&question, ed->scratch);
        TRY(strbuf_appendf(&question, "Create the %s %.*s?", is_dir ? "directory" : "file",
                           (int)shown.len, (const char *)shown.ptr));
        return ask(ed, strbuf_str(&question), "explorer-new!", argument, S("Create"));
    }
    st = dir_create_all(ed->scratch, is_dir ? path : path_dir(path));
    if (st != CX_OK) {
        st = ERR(&err, st, "cannot create '%.*s': %s", (int)shown.len, (const char *)shown.ptr,
                 status_name(st));
    } else if (!is_dir) {
        st = file_open(ed->scratch, path, FILE_CREATE_NEW, &f, &err);
        file_close(&f);
    }
    if (st == CX_OK) {
        editor_message(ed, false, "Created '%.*s'", (int)shown.len, (const char *)shown.ptr);
    }
    return after_change(ed, st, &err, path);
}

Status explorer_typed_new(const CommandContext *cc, Str argument) {
    return create(cc->ed, argument, false);
}

Status explorer_typed_new_force(const CommandContext *cc, Str argument) {
    return create(cc->ed, argument, true);
}

// Renames the entry chosen to `argument`. The buffers of the files that move
// (the file itself, by identity; or those below the directory, by their full
// paths) are given the new names.
static Status rename_entry(Editor *ed, Str argument, bool force) {
    Explorer *x = &ed->explorer;
    Err err = {0};
    StrBuf question;
    Str from, to, from_shown, to_shown, *new_paths;
    Buffer **moved;
    isize count = 0, i;
    bool is_dir;
    Status st;

    if (!ed->panel.shown || x->selected <= 0) {
        editor_message(ed, true, "Nothing is chosen in the explorer");
        return CX_ERR_NOT_FOUND;
    }
    if (argument.len == 0) {
        editor_message(ed, true, "explorer-rename needs a name");
        return CX_ERR_INVALID_ARG;
    }
    is_dir = x->nodes.items[x->selected].is_dir;
    TRY(node_path(x, ed->scratch, x->selected, true, &from));
    TRY(path_normalize(ed->scratch, from, &from));
    TRY(resolve(ed, argument, &to));
    from_shown = editor_display_path(ed, from);
    to_shown = editor_display_path(ed, to);
    if ((file_exists(ed->scratch, to) || dir_exists(ed->scratch, to)) &&
        !file_same(ed->scratch, from, to)) {
        editor_message(ed, true, "'%.*s' already exists", (int)to_shown.len,
                       (const char *)to_shown.ptr);
        return CX_ERR_EXISTS;
    }
    if (!force) {
        strbuf_init(&question, ed->scratch);
        TRY(strbuf_appendf(&question, "Rename %.*s to %.*s?", (int)from_shown.len,
                           (const char *)from_shown.ptr, (int)to_shown.len,
                           (const char *)to_shown.ptr));
        return ask(ed, strbuf_str(&question), "explorer-rename!", argument, S("Rename"));
    }

    moved = ARENA_ARRAY(ed->scratch, Buffer *, ed->buffer_count);
    new_paths = ARENA_ARRAY(ed->scratch, Str, ed->buffer_count);
    if (!moved || !new_paths) return CX_ERR_OOM;
    if (!is_dir) {
        moved[0] = editor_buffer_for_path(ed, from);
        new_paths[0] = to;
        count = moved[0] ? 1 : 0;
    }
    for (i = 0; is_dir && i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        Str path = b->doc.path, below;
        if (path.len == 0) continue;
        if (!path_is_absolute(path)) TRY(path_join(ed->scratch, ed->cwd, path, &path));
        TRY(path_normalize(ed->scratch, path, &path));
        if (!path_relative(path, from, &below)) continue;
        TRY(path_join(ed->scratch, to, below, &new_paths[count]));
        moved[count++] = b;
    }
    st = file_rename(ed->scratch, from, to, &err);
    for (i = 0; st == CX_OK && i < count; i++) {
        language_servers_closing(ed, moved[i]);
        st = document_file_moved(&moved[i]->doc, ed->scratch, new_paths[i]);
        if (st != CX_OK) {
            st = ERR(&err, st, "renamed, but its buffer still has the old name: %s",
                     status_name(st));
        }
    }
    if (st == CX_OK) {
        editor_message(ed, false, "Renamed '%.*s' to '%.*s'", (int)from_shown.len,
                       (const char *)from_shown.ptr, (int)to_shown.len, (const char *)to_shown.ptr);
    }
    return after_change(ed, st, &err, to);
}

Status explorer_typed_rename(const CommandContext *cc, Str argument) {
    return rename_entry(cc->ed, argument, false);
}

Status explorer_typed_rename_force(const CommandContext *cc, Str argument) {
    return rename_entry(cc->ed, argument, true);
}

// On a worker thread: deletes the record's directory, with the record's arena.
static void delete_work(Job *job, void *user) {
    ExplorerDelete *d = user;
    (void)job;
    d->status = dir_remove_all(&d->arena, d->path, &d->err);
}

// Back on the main thread: says how the deleting went, as the record has it
// and not as `cancelled` has it (platform/job.h), and reads the tree again if
// it is shown, as after any change to the disk. While the explorer is being
// destroyed nothing is said and nothing read: the editor is going. The record
// is let go either way.
static void delete_done(void *user, bool cancelled) {
    ExplorerDelete *d = user;
    Editor *ed = d->ed;
    Explorer *x = &ed->explorer;
    ExplorerDelete **link;

    (void)cancelled;
    for (link = &x->deletes; *link != d; link = &(*link)->next) {
    }
    *link = d->next;
    x->jobs_running--;
    if (!x->ending) {
        ArenaMark mark = arena_mark(ed->scratch);
        Status st = d->status;
        if (st == CX_OK) {
            editor_message(ed, false, "Deleted '%.*s'", (int)d->shown.len,
                           (const char *)d->shown.ptr);
        } else if (d->err.msg[0] == 0) {
            st = ERR(&d->err, st, "cannot delete '%.*s': %s", (int)d->shown.len,
                     (const char *)d->shown.ptr, status_name(st));
        }
        // A callback has nobody to hand the failure to: after_change has said it.
        st = after_change(ed, st, &d->err, (Str){0});
        (void)st;
        arena_rewind(mark);
        editor_wake(ed);
    }
    arena_destroy(&d->arena);
    pool_free(&x->delete_pool, d);
}

// Deletes `argument`, or the entry chosen. A directory goes with everything in
// it (dir_remove_all), and the dialog says how many entries that is; the
// working directory and the root, and those above them, are refused. A link is
// deleted, not what it leads to; one to a directory that the system will not
// delete as a file (Windows) is deleted as a directory. With an event loop a
// directory is deleted on a job, and this returns once it is started: the
// outcome is said by delete_done. What is being deleted already, or lies in
// a directory that is, is refused with CX_ERR_BUSY.
static Status delete_entry(Editor *ed, Str argument, bool force) {
    Explorer *x = &ed->explorer;
    Err err = {0};
    StrBuf question;
    Str path, shown, rel = {0}, within;
    const ExplorerDelete *going;
    isize inside = 0;
    bool is_dir, is_link, capped = false;
    Status st;

    if (argument.len > 0) {
        TRY(resolve(ed, argument, &path));
    } else if (ed->panel.shown && x->selected > 0) {
        TRY(node_path(x, ed->scratch, x->selected, true, &path));
    } else {
        editor_message(ed, true, "Nothing is chosen in the explorer");
        return CX_ERR_NOT_FOUND;
    }
    shown = editor_display_path(ed, path);
    for (going = x->deletes; going; going = going->next) {
        if (!path_relative(path, going->path, &within)) continue;
        editor_message(ed, true, "'%.*s' is being deleted", (int)shown.len,
                       (const char *)shown.ptr);
        return CX_ERR_BUSY;
    }
    is_dir = dir_exists(ed->scratch, path);
    is_link = file_is_link(ed->scratch, path);
    if (!is_dir && !is_link && !file_exists(ed->scratch, path)) {
        editor_message(ed, true, "'%.*s' does not exist", (int)shown.len, (const char *)shown.ptr);
        return CX_ERR_NOT_FOUND;
    }
    if (is_dir && !is_link && (path_relative(ed->cwd, path, &within) ||
                               (x->root.len > 0 && path_relative(x->root, path, &within)))) {
        editor_message(ed, true, "'%.*s' holds the working directory or the explorer's root",
                       (int)shown.len, (const char *)shown.ptr);
        return CX_ERR_UNSUPPORTED;
    }
    if (!force) {
        if (is_dir && !is_link) {
            st = dir_count_all(ed->scratch, path, EXPLORER_DELETE_COUNT_MAX, &inside, &capped, &err);
            if (st != CX_OK) return said(ed, st, &err);
        }
        if (argument.len == 0 && !path_relative(path, x->root, &rel)) rel = path;
        strbuf_init(&question, ed->scratch);
        TRY(strbuf_appendf(&question, "Delete the %s %.*s", is_dir && !is_link ? "directory" : "file",
                           (int)shown.len, (const char *)shown.ptr));
        if (inside > 0 && capped) {
            TRY(strbuf_appendf(&question, " and more than %d entries in it", EXPLORER_DELETE_COUNT_MAX));
        } else if (inside > 0) {
            TRY(strbuf_appendf(&question, " and the %d %s in it", (int)inside,
                               inside == 1 ? "entry" : "entries"));
        }
        TRY(strbuf_append_byte(&question, '?'));
        return ask(ed, strbuf_str(&question), "explorer-delete!", argument.len > 0 ? argument : rel,
                   S("Delete"));
    }
    if (is_dir && !is_link && ed->loop) {
        ExplorerDelete *d;
        if (!x->delete_pool_ready) {
            pool_init(&x->delete_pool, ed->perm, sizeof *d, _Alignof(ExplorerDelete));
            x->delete_pool_ready = true;
        }
        d = pool_alloc_zero(&x->delete_pool);
        st = d ? arena_init(&d->arena, EXPLORER_DELETE_BYTES) : CX_ERR_OOM;
        if (st == CX_OK) st = str_copy(&d->arena, path, &d->path);
        if (st == CX_OK) st = str_copy(&d->arena, shown, &d->shown);
        if (st == CX_OK) {
            d->ed = ed;
            d->status = CX_ERR_CANCELLED;
            st = job_start(ed->loop, delete_work, delete_done, d, NULL, &err);
        }
        if (st != CX_OK) {
            if (d) {
                arena_destroy(&d->arena);
                pool_free(&x->delete_pool, d);
            }
            if (err.msg[0] == 0) {
                st = ERR(&err, st, "cannot delete '%.*s': %s", (int)shown.len,
                         (const char *)shown.ptr, status_name(st));
            }
            return said(ed, st, &err);
        }
        x->loop = ed->loop;
        d->next = x->deletes;
        x->deletes = d;
        x->jobs_running++;
        editor_message(ed, false, "Deleting '%.*s'...", (int)shown.len, (const char *)shown.ptr);
        return CX_OK;
    }
    if (is_dir && !is_link) {
        st = dir_remove_all(ed->scratch, path, &err);
    } else {
        st = file_remove(ed->scratch, path);
        if (st != CX_OK && is_dir && is_link) st = dir_remove(ed->scratch, path);
        if (st != CX_OK) {
            st = ERR(&err, st, "cannot delete '%.*s': %s", (int)shown.len,
                     (const char *)shown.ptr, status_name(st));
        }
    }
    if (st == CX_OK) {
        editor_message(ed, false, "Deleted '%.*s'", (int)shown.len, (const char *)shown.ptr);
    }
    return after_change(ed, st, &err, (Str){0});
}

Status explorer_typed_delete(const CommandContext *cc, Str argument) {
    return delete_entry(cc->ed, argument, false);
}

Status explorer_typed_delete_force(const CommandContext *cc, Str argument) {
    return delete_entry(cc->ed, argument, true);
}

// --- Mouse and focus -----------------------------------------------------------

void explorer_focus_gained(Editor *ed) {
    ArenaMark mark = arena_mark(ed->scratch);
    Status refreshed = refresh(ed); // says what failed itself
    (void)refreshed;
    arena_rewind(mark);
}

bool explorer_mouse(Editor *ed, const InputEvent *e) {
    Explorer *x = &ed->explorer;
    bool wheel = e->button == MOUSE_WHEEL_UP || e->button == MOUSE_WHEEL_DOWN;
    LayoutRect panel;
    Rows rows;
    isize row;
    i32 node;
    bool again;
    Status st;

    if (!ed->panel.shown || (!wheel && (e->button != MOUSE_LEFT || e->action != MOUSE_PRESS))) {
        return false;
    }
    panel_place(ed, &panel);
    if (panel.width == 0 || e->column < panel.x || e->column >= panel.x + panel.width ||
        e->row < panel.y || e->row >= panel.y + panel.height) {
        return false;
    }
    ed->message[0] = 0;
    st = list_rows(x, ed->scratch, &rows);
    if (st != CX_OK) {
        editor_message(ed, true, "explorer: %s", status_name(st));
        return true;
    }
    if (wheel) {
        isize by = e->button == MOUSE_WHEEL_UP ? -EXPLORER_WHEEL_ROWS : EXPLORER_WHEEL_ROWS;
        x->scroll = (i32)num_clamp(x->scroll + by, 0, num_max(rows.len - x->rows_shown, 0));
        x->wheeled = true;
        return true;
    }
    ed->panel.focused = true;
    row = x->scroll + (e->row - panel.y - 1);
    if (e->row == panel.y || row >= rows.len) return true;
    node = rows.items[row];
    again = node == x->selected && node == x->clicked;
    x->selected = node;
    x->clicked = node;
    if (again) {
        CommandContext cc = command_context(ed);
        st = explorer_open(&cc);
    } else {
        st = CX_OK;
    }
    if (st != CX_OK && ed->message[0] == 0) editor_message(ed, true, "explorer: %s", status_name(st));
    return true;
}

// --- Drawing -------------------------------------------------------------------

Status explorer_render(Editor *ed, Grid *g, LayerFrame *f) {
    static const u8 SEPARATOR[1] = {CX_DIR_SEP};
    Explorer *x = &ed->explorer;
    bool focused = explorer_focused(ed);
    LayoutRect panel, in;
    Str title = path_base(x->root);
    Rows rows;
    isize at, i;
    i32 height;

    panel_place(ed, &panel);
    if (panel.width == 0) return CX_OK;
    if (x->deletes) {
        Str name = path_base(x->deletes->path);
        StrBuf doing;
        strbuf_init(&doing, ed->scratch);
        TRY(strbuf_appendf(&doing, "Deleting %.*s...", (int)name.len, (const char *)name.ptr));
        title = strbuf_str(&doing);
    }
    grid_fill(g, panel.x, panel.y, panel.width, panel.height, ed->theme.text);
    TRY(panel_draw_edge(g, panel, ed->theme.status, &in));
    grid_fill(g, in.x, in.y, in.width, 1, ed->theme.status);
    TRY(grid_put_text_within(g, in.x + 1, in.y, in.width - 1, title.len > 0 ? title : x->root,
                             ed->theme.status, NULL));
    if (focused) f->cursor =(ViewCursor){0, 0, false};
    height = in.height - 1;
    x->rows_shown = height;
    TRY(list_rows(x, ed->scratch, &rows));
    at = chosen_row(x, &rows);
    if (x->selected != x->followed) x->wheeled = false;
    if (at >= 0 && !x->wheeled) {
        if (at < x->scroll) x->scroll = (i32)at;
        if (at >= x->scroll + height) x->scroll = (i32)(at - height + 1);
    }
    x->followed = x->selected;
    x->scroll = (i32)num_clamp(x->scroll, 0, num_max(rows.len - height, 0));
    if (x->nodes.len > 0 && x->nodes.items[0].loading && height > 0) {
        TRY(grid_put_text_within(g, in.x + 1, in.y + 1, in.width - 1, S("Listing..."),
                                 ed->theme.text, NULL));
    }
    for (i = 0; i < height && x->scroll + i < rows.len; i++) {
        i32 node = rows.items[x->scroll + i], y = in.y + 1 + (i32)i;
        const ExplorerNode *n = &x->nodes.items[node];
        i32 indent = (i32)num_min((isize)(n->depth - 1) * 2, in.width / 2);
        Style style = node != x->selected ? ed->theme.text
                      : focused           ? ed->theme.picker_selected
                                          : ed->theme.selection;
        Str marker = !n->is_dir             ? S(" ")
                     : n->loading           ? S("~")
                     : g->ambiguous_wide    ? (n->open ? S("-") : S("+"))
                     : n->open              ? S("\xE2\x96\xBE")
                                            : S("\xE2\x96\xB8");
        Str name = n->name;
        if (n->is_dir) TRY(str_concat(ed->scratch, name, (Str){SEPARATOR, 1}, &name));
        if (node == x->selected) grid_fill(g, in.x, y, in.width, 1, style);
        TRY(grid_put_text_within(g, in.x + indent, y, in.width - indent, marker, style, NULL));
        TRY(grid_put_text_within(g, in.x + indent + 2, y, in.width - indent - 2, name, style, NULL));
    }
    return CX_OK;
}
