#include "platform/file_watch.h"

#include <uv.h>

#include "core/str.h"
#include "platform/loop_internal.h"
#include "platform/uv_status.h"

struct FileWatch {
    uv_fs_event_t uv; // must be first: libuv hands this back and we cast
    Loop *loop;
    FileWatchFn fn;
    void *user;
    bool stopped;
};

void file_watch_pool_init(Loop *l, Arena *perm) {
    pool_init(&l->watches, perm, sizeof(FileWatch), _Alignof(FileWatch));
}

static void watch_closed_cb(uv_handle_t *handle) {
    FileWatch *w = (FileWatch *)handle;
    pool_free(&w->loop->watches, w);
}

void file_watch_stop(FileWatch *w) {
    if (w->stopped) return;
    w->stopped = true;
    uv_close((uv_handle_t *)&w->uv, watch_closed_cb);
}

// Where the OS's report says which entry changed, it is not passed on: see
// the header.
static void watch_event_cb(uv_fs_event_t *handle, const char *name, int events, int status) {
    FileWatch *w = (FileWatch *)handle;
    (void)name;
    (void)events;
    if (w->stopped) return;
    w->fn(w->user, status_from_uv(status));
}

Status file_watch_start(Loop *l, Arena *scratch, Str dir, FileWatchFn fn, void *user,
                        FileWatch **out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    FileWatch *w;
    char *path;
    Status st;
    int rc;
    *out = NULL;
    st = str_to_cstr(scratch, dir, &path);
    if (st != CX_OK) return ERR(err, st, "cannot watch %.*s", (int)dir.len, (const char *)dir.ptr);
    w = pool_alloc_zero(&l->watches);
    if (!w) {
        arena_rewind(mark);
        return ERR(err, CX_ERR_OOM, "cannot allocate a watch");
    }
    w->loop = l;
    w->fn = fn;
    w->user = user;
    rc = uv_fs_event_init(&l->uv, &w->uv);
    if (rc < 0) {
        pool_free(&l->watches, w);
        arena_rewind(mark);
        return uv_fail(err, rc, "cannot create a watch");
    }
    // libuv keeps its own copy of the path.
    rc = uv_fs_event_start(&w->uv, watch_event_cb, path, 0);
    arena_rewind(mark);
    if (rc < 0) {
        file_watch_stop(w);
        return uv_fail(err, rc, "cannot watch the directory");
    }
    uv_unref((uv_handle_t *)&w->uv);
    *out = w;
    return CX_OK;
}

isize file_watch_live_count(const Loop *l) {
    return l->watches.live;
}
