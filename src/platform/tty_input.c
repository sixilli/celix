// The half of platform/tty.h that needs the event loop.
#include "platform/tty.h"

#include <signal.h>
#include <uv.h>

#include "platform/loop_internal.h"
#include "platform/uv_status.h"

#ifndef SIGWINCH
#define SIGWINCH 28 // Windows has no such signal; libuv raises this number on a console resize
#endif

struct TtyInput {
    uv_tty_t tty;
    uv_signal_t resize;
    TtyInputFn on_input;
    TtyResizeFn on_resize;
    void *user;
    bool resize_started;
    u8 buffer[4096];
};

static void alloc_cb(uv_handle_t *handle, size_t suggested, uv_buf_t *buf) {
    TtyInput *t = handle->data;
    (void)suggested;
    *buf = uv_buf_init((char *)t->buffer, (unsigned)sizeof t->buffer);
}

static void read_cb(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
    TtyInput *t = stream->data;
    if (nread > 0) {
        t->on_input(t->user, (Str){(const u8 *)buf->base, (isize)nread});
    } else if (nread < 0) {
        // End of input or a read error: the terminal has gone away. Stop
        // reading; with nothing left to wait for, the loop will end.
        (void)uv_read_stop(stream);
    }
}

static void resize_cb(uv_signal_t *handle, int signum) {
    TtyInput *t = handle->data;
    (void)signum;
    if (t->on_resize) t->on_resize(t->user);
}

Status tty_input_start(Loop *l, Arena *perm, TtyInputFn on_input, TtyResizeFn on_resize,
                       void *user, TtyInput **out, Err *err) {
    uv_loop_t *uv = loop_uv(l);
    TtyInput *t;
    int rc;

    *out = NULL;
    t = ARENA_NEW(perm, TtyInput);
    if (!t) return ERR(err, CX_ERR_OOM, "cannot allocate terminal input");
    t->on_input = on_input;
    t->on_resize = on_resize;
    t->user = user;

    rc = uv_tty_init(uv, &t->tty, 0, 0); // file descriptor 0: standard input
    if (rc < 0) return uv_fail(err, rc, "cannot open the terminal for input");
    t->tty.data = t;
    // Raw mode with escape-sequence input. The terminal is already raw;
    // this tells the library to read it that way too.
    rc = uv_tty_set_mode(&t->tty, UV_TTY_MODE_RAW_VT);
    if (rc >= 0) rc = uv_read_start((uv_stream_t *)&t->tty, alloc_cb, read_cb);
    if (rc < 0) {
        uv_close((uv_handle_t *)&t->tty, NULL);
        return uv_fail(err, rc, "cannot read from the terminal");
    }

    rc = uv_signal_init(uv, &t->resize);
    if (rc >= 0) {
        t->resize.data = t;
        rc = uv_signal_start(&t->resize, resize_cb, SIGWINCH);
        if (rc < 0) {
            uv_close((uv_handle_t *)&t->resize, NULL);
        } else {
            t->resize_started = true;
            // A resize watcher alone should not keep the loop running.
            uv_unref((uv_handle_t *)&t->resize);
        }
    }
    // Resize notices are a convenience: carry on without them if need be.

    *out = t;
    return CX_OK;
}

void tty_input_stop(TtyInput *t) {
    // The memory is in an arena and outlives the close callbacks, so there
    // is nothing for them to do.
    if (!uv_is_closing((uv_handle_t *)&t->tty)) {
        (void)uv_read_stop((uv_stream_t *)&t->tty);
        uv_close((uv_handle_t *)&t->tty, NULL);
    }
    if (t->resize_started && !uv_is_closing((uv_handle_t *)&t->resize)) {
        uv_close((uv_handle_t *)&t->resize, NULL);
        t->resize_started = false;
    }
}
