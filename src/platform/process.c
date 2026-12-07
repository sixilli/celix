#include "platform/process.h"

#include <uv.h>

#include "core/path.h"
#include "core/str.h"
#include "platform/loop_internal.h"
#include "platform/os.h"
#include "platform/process_internal.h"
#include "platform/uv_status.h"

#define PROCESS_READ_BYTES KB(32)

// One of the child's two output streams.
typedef struct ProcessPipe {
    uv_pipe_t pipe; // must be first: libuv hands this back and we cast
    Process *process;
    ProcessOutputFn on_output;
    bool closing;
    u8 buffer[PROCESS_READ_BYTES];
} ProcessPipe;

// The child's standard input, if it was given one. What is to be written
// waits in an arena: the part the system has been handed is left where it
// is until the system says it is done with it.
typedef struct ProcessInput {
    uv_pipe_t pipe; // must be first, likewise
    Process *process;
    uv_write_t request;
    Arena pending;
    usize sent;      // bytes of `pending` the system has taken
    usize in_flight; // bytes handed to it since, not yet confirmed
    bool open;
    bool closing;
    bool close_when_drained;
} ProcessInput;

struct Process {
    uv_process_t proc; // must be first, likewise
    Loop *loop;
    ProcessTree tree; // the child and whatever it has started
    ProcessPipe out;
    ProcessPipe err;
    ProcessInput in;
    ProcessExitFn on_exit;
    void *user;
    i64 exit_code;
    // The handles above that libuv has not finished with. The process is
    // over, and its memory can go, when there are none.
    i32 open_handles;
    bool exited;
    bool tree_killed;
    bool killed;
    bool silent; // make no more calls to the owner
};

void process_pool_init(Loop *l, Arena *perm) {
    pool_init(&l->processes, perm, sizeof(Process), _Alignof(Process));
}

// A handle has finished closing. After the last, the owner hears that the
// program has ended, which is therefore after all of its output.
static void finish_if_done(Process *p) {
    ProcessExitFn on_exit = p->on_exit;
    void *user = p->user;
    i64 code = p->exit_code;
    bool killed = p->killed, silent = p->silent;
    if (--p->open_handles > 0) return;
    process_tree_release(&p->tree);
    if (p->in.pending.base) arena_destroy(&p->in.pending);
    // Freed first: `on_exit` may start another process, or end the world.
    pool_free(&p->loop->processes, p);
    if (on_exit && !silent) on_exit(user, code, killed);
}

static void pipe_closed_cb(uv_handle_t *handle) {
    finish_if_done(((ProcessPipe *)handle)->process);
}

static void proc_closed_cb(uv_handle_t *handle) {
    finish_if_done((Process *)handle);
}

static void close_pipe(ProcessPipe *pp) {
    if (pp->closing) return;
    pp->closing = true;
    uv_close((uv_handle_t *)&pp->pipe, pipe_closed_cb);
}

// --- Input ---------------------------------------------------------------------

static void input_closed_cb(uv_handle_t *handle) {
    finish_if_done(((ProcessInput *)handle)->process);
}

static void close_input(Process *p) {
    if (!p->in.open || p->in.closing) return;
    p->in.closing = true;
    uv_close((uv_handle_t *)&p->in.pipe, input_closed_cb);
}

static void write_done_cb(uv_write_t *request, int status);

// Hands the system whatever is waiting, unless it is still busy with what
// it was handed before. One piece at a time keeps the order.
static void write_more(Process *p) {
    ProcessInput *in = &p->in;
    usize waiting = in->pending.used - in->sent;
    uv_buf_t buf;
    if (in->closing || in->in_flight > 0) return;
    if (waiting == 0) {
        // Everything has gone: the memory can be used again from the start.
        arena_reset(&in->pending);
        in->sent = 0;
        if (in->close_when_drained) close_input(p);
        return;
    }
    if (waiting > 0x40000000U) waiting = 0x40000000U; // the system counts in 32 bits
    buf = uv_buf_init((char *)in->pending.base + in->sent, (unsigned)waiting);
    in->in_flight = waiting;
    if (uv_write(&in->request, (uv_stream_t *)&in->pipe, &buf, 1, write_done_cb) < 0) {
        in->in_flight = 0;
        close_input(p);
    }
}

static void write_done_cb(uv_write_t *request, int status) {
    Process *p = request->data;
    p->in.sent += p->in.in_flight;
    p->in.in_flight = 0;
    // A failure means the program has closed its end, or gone.
    if (status < 0) {
        close_input(p);
        return;
    }
    write_more(p);
}

Status process_write(Process *p, Str bytes) {
    ProcessInput *in = &p->in;
    u8 *to;
    if (!in->open || in->closing || in->close_when_drained) return CX_ERR_IO;
    if (bytes.len <= 0) return CX_OK;
    to = arena_push(&in->pending, (usize)bytes.len, 1);
    if (!to) return CX_ERR_OOM;
    memcpy(to, bytes.ptr, (usize)bytes.len);
    write_more(p);
    return CX_OK;
}

void process_close_input(Process *p) {
    if (!p->in.open) return;
    p->in.close_when_drained = true;
    write_more(p);
}

// --- Output --------------------------------------------------------------------

static void alloc_cb(uv_handle_t *handle, size_t suggested, uv_buf_t *buf) {
    ProcessPipe *pp = (ProcessPipe *)handle;
    (void)suggested;
    *buf = uv_buf_init((char *)pp->buffer, (unsigned)sizeof pp->buffer);
}

static void read_cb(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
    ProcessPipe *pp = (ProcessPipe *)stream;
    Process *p = pp->process;
    if (nread > 0) {
        if (pp->on_output && !p->silent && !p->killed) {
            pp->on_output(p->user, (Str){(const u8 *)buf->base, (isize)nread});
        }
    } else if (nread < 0) {
        // The end of the stream, or an error reading it: either way there
        // is no more to come.
        close_pipe(pp);
    }
}

static void exit_cb(uv_process_t *proc, int64_t exit_status, int term_signal) {
    Process *p = (Process *)proc;
    p->exited = true;
    p->exit_code = exit_status;
    if (term_signal != 0) p->killed = true;
    close_input(p); // there is nobody left to read it
    uv_close((uv_handle_t *)proc, proc_closed_cb);
}

#ifdef _WIN32
// True for a file Windows cannot start by itself: a batch file, which the
// command interpreter has to be given.
static bool is_batch_file(Str file) {
    Str ext = path_extension(file);
    char lower[4] = {0};
    isize i;
    if (ext.len != 3) return false;
    for (i = 0; i < 3; i++) lower[i] = (char)(ext.ptr[i] | 0x20);
    return memcmp(lower, "cmd", 3) == 0 || memcmp(lower, "bat", 3) == 0;
}

// The arguments that run a batch file: the command interpreter, told to
// run one line, and the line. `*out_argv` is in `scratch`.
//
// The interpreter reads that line as a command, and the batch file, when
// it uses an argument, has the interpreter read it again. What is quoted
// on the first reading may not be on the second (a file that says
// "echo %~1" takes the quotes off), and there is no telling from here
// what the file does. So an argument holding anything the interpreter
// could act on is refused outright: a double quote, a percent sign, a line
// break, or any of & | < > ^. Nothing cleverer is attempted: escaping for
// this interpreter has a long record of being got wrong. What is left is
// put in double quotes, which keeps spaces together.
static Status batch_arguments(Arena *scratch, const ProcessOptions *o, char ***out_argv, Err *err) {
    static const char *const FIXED[] = {"/d", "/v:off", "/s", "/c"};
    Str interpreter, line = S("\"");
    char **argv = ARENA_ARRAY(scratch, char *, ARRAY_COUNT(FIXED) + 3);
    isize i, k;
    usize f;

    *out_argv = NULL;
    if (!argv) return CX_ERR_OOM;
    if (os_env_get(scratch, S("ComSpec"), &interpreter) != CX_OK) interpreter = S("cmd.exe");
    for (i = 0; i < o->arg_count; i++) {
        Str arg = o->args[i];
        isize slashes = 0;
        for (k = 0; k < arg.len; k++) {
            u8 c = arg.ptr[k];
            if (c == '"' || c == '%' || c == '\r' || c == '\n' || c == '&' || c == '|' ||
                c == '<' || c == '>' || c == '^') {
                return ERR(err, CX_ERR_INVALID_ARG,
                           "cannot run '%.*s': an argument holds one of \" %% & | < > ^ or a line "
                           "break, which cannot be given to a batch file safely",
                           (int)o->args[0].len, (const char *)o->args[0].ptr);
            }
        }
        TRY(str_concat(scratch, line, i > 0 ? S(" \"") : S("\""), &line));
        TRY(str_concat(scratch, line, arg, &line));
        // Backslashes just before the closing quote would be taken, by
        // the program the batch file goes on to run, as escaping it:
        // doubled, they are themselves again.
        for (k = arg.len; k > 0 && arg.ptr[k - 1] == '\\'; k--) slashes++;
        for (k = 0; k < slashes; k++) TRY(str_concat(scratch, line, S("\\"), &line));
        TRY(str_concat(scratch, line, S("\""), &line));
    }
    TRY(str_concat(scratch, line, S("\""), &line));

    TRY(str_to_cstr(scratch, interpreter, &argv[0]));
    for (f = 0; f < ARRAY_COUNT(FIXED); f++) {
        TRY(str_to_cstr(scratch, (Str){(const u8 *)FIXED[f], (isize)strlen(FIXED[f])},
                        &argv[f + 1]));
    }
    TRY(str_to_cstr(scratch, line, &argv[ARRAY_COUNT(FIXED) + 1]));
    argv[ARRAY_COUNT(FIXED) + 2] = NULL;
    *out_argv = argv;
    return CX_OK;
}
#endif

static Status init_pipe(Process *p, ProcessPipe *pp, ProcessOutputFn on_output) {
    int rc = uv_pipe_init(&p->loop->uv, &pp->pipe, 0);
    if (rc < 0) return status_from_uv(rc);
    pp->process = p;
    pp->on_output = on_output;
    pp->pipe.data = p; // marks it as a process's pipe: see loop_destroy
    p->open_handles++;
    return CX_OK;
}

// The argument list as libuv takes it, in `scratch`. On Windows a batch
// file's arguments are given to the command interpreter written out in
// full (`*out_verbatim`), and one that cannot be is refused: then the
// status is CX_ERR_INVALID_ARG and `err` says why. Any other failure is
// memory, and is left for the caller to put into words.
static Status spawn_arguments(Arena *scratch, const ProcessOptions *o, char ***out_argv,
                              bool *out_verbatim, Err *err) {
    char **argv;
    isize i;
    *out_argv = NULL;
    *out_verbatim = false;
#ifdef _WIN32
    if (is_batch_file(o->args[0])) {
        TRY(batch_arguments(scratch, o, out_argv, err));
        *out_verbatim = true;
        return CX_OK;
    }
#else
    (void)err;
#endif
    argv = ARENA_ARRAY(scratch, char *, o->arg_count + 1);
    if (!argv) return CX_ERR_OOM;
    for (i = 0; i < o->arg_count; i++) TRY(str_to_cstr(scratch, o->args[i], &argv[i]));
    argv[o->arg_count] = NULL;
    *out_argv = argv;
    return CX_OK;
}

Status process_spawn(Loop *l, Arena *scratch, const ProcessOptions *o, Process **out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    uv_process_options_t options = {0};
    uv_stdio_container_t stdio[3];
    Process *p = NULL;
    char **argv = NULL, *cwd = NULL;
    Status st;
    bool verbatim = false;
    int rc;

    if (out) *out = NULL;
    if (o->arg_count <= 0 || o->args[0].len <= 0) {
        return ERR(err, CX_ERR_INVALID_ARG, "no program to run");
    }
    st = spawn_arguments(scratch, o, &argv, &verbatim, err);
    if (st == CX_ERR_INVALID_ARG) {
        arena_rewind(mark);
        return st; // said already
    }
    if (st == CX_OK && o->cwd.len > 0) st = str_to_cstr(scratch, o->cwd, &cwd);
    if (st == CX_OK) {
        p = pool_alloc_zero(&l->processes);
        if (!p) st = CX_ERR_OOM;
    }
    if (st != CX_OK || !p) {
        arena_rewind(mark);
        return ERR(err, st, "cannot run '%.*s': %s", (int)o->args[0].len,
                   (const char *)o->args[0].ptr, status_name(st));
    }
    p->loop = l;
    p->on_exit = o->on_exit;
    p->user = o->user;

    st = init_pipe(p, &p->out, o->on_stdout);
    if (st == CX_OK) st = init_pipe(p, &p->err, o->on_stderr);
    if (st == CX_OK && o->with_input) st = arena_init(&p->in.pending, MB(256));
    if (st == CX_OK && o->with_input) {
        st = status_from_uv(uv_pipe_init(&l->uv, &p->in.pipe, 0));
        if (st == CX_OK) {
            p->in.process = p;
            p->in.pipe.data = p; // a process's pipe: see loop_destroy
            p->in.request.data = p;
            p->in.open = true;
            p->open_handles++;
        }
    }
    if (st != CX_OK) {
        // Whatever was made is closed; the memory goes when that is done.
        p->silent = true;
        if (p->open_handles == 0) {
            if (p->in.pending.base) arena_destroy(&p->in.pending);
            pool_free(&l->processes, p);
        } else {
            if (p->open_handles >= 1) close_pipe(&p->out);
            if (p->open_handles >= 2) close_pipe(&p->err);
        }
        arena_rewind(mark);
        return ERR(err, st, "cannot run '%.*s': no pipe to read it by", (int)o->args[0].len,
                   (const char *)o->args[0].ptr);
    }

    stdio[0].flags = UV_IGNORE;
    if (p->in.open) {
        stdio[0].flags = (uv_stdio_flags)(UV_CREATE_PIPE | UV_READABLE_PIPE);
        stdio[0].data.stream = (uv_stream_t *)&p->in.pipe;
    }
    stdio[1].flags = (uv_stdio_flags)(UV_CREATE_PIPE | UV_WRITABLE_PIPE);
    stdio[1].data.stream = (uv_stream_t *)&p->out.pipe;
    stdio[2].flags = (uv_stdio_flags)(UV_CREATE_PIPE | UV_WRITABLE_PIPE);
    stdio[2].data.stream = (uv_stream_t *)&p->err.pipe;
    options.file = argv[0];
    options.args = argv;
    options.cwd = cwd;
    options.stdio = stdio;
    options.stdio_count = 3;
    options.exit_cb = exit_cb;
    // No console window flashing up on Windows; no effect elsewhere.
    options.flags = UV_PROCESS_WINDOWS_HIDE;
    // The line for a batch file is quoted already, exactly as it must be.
    if (verbatim) options.flags |= UV_PROCESS_WINDOWS_VERBATIM_ARGUMENTS;
    process_tree_prepare(&options);

    // The process handle needs closing whether or not this works.
    p->open_handles++;
    rc = uv_spawn(&l->uv, &p->proc, &options);
    arena_rewind(mark);
    if (rc < 0) {
        p->silent = true;
        p->exited = true;
        close_pipe(&p->out);
        close_pipe(&p->err);
        close_input(p);
        uv_close((uv_handle_t *)&p->proc, proc_closed_cb);
        return ERR(err, status_from_uv(rc), "cannot run '%.*s': %s", (int)o->args[0].len,
                   (const char *)o->args[0].ptr, uv_strerror(rc));
    }
    process_tree_attach(&p->tree, &p->proc);
    // A failure to start reading is treated as the stream having ended.
    if (uv_read_start((uv_stream_t *)&p->out.pipe, alloc_cb, read_cb) < 0) close_pipe(&p->out);
    if (uv_read_start((uv_stream_t *)&p->err.pipe, alloc_cb, read_cb) < 0) close_pipe(&p->err);
    if (out) *out = p;
    return CX_OK;
}

void process_kill(Process *p) {
    p->killed = true;
    // Even if the program itself has ended: what it started may not have.
    if (!p->tree_killed) process_tree_kill(&p->tree, &p->proc);
    p->tree_killed = true;
    // Not waiting for the streams to end: something that got away may be
    // holding them open, and would keep this process from ever being
    // finished with.
    close_pipe(&p->out);
    close_pipe(&p->err);
    close_input(p);
}

void process_abandon(Process *p) {
    p->silent = true;
    process_kill(p);
}

void process_abandon_handle(uv_handle_t *handle) {
    process_abandon((Process *)handle);
}

isize process_live_count(const Loop *l) {
    return l->processes.live;
}
