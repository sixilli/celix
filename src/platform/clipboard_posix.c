// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/clipboard.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "core/str.h"
#include "platform/os.h"
#include "port/clock.h"

extern char **environ;

// A helper program and how to call it.
#define TOOL_MAX_ARGS 5
typedef struct Tool {
    const char *exe;
    const char *needs_env; // only usable when this variable is set; NULL if always
    const char *args[TOOL_MAX_ARGS + 1];
    // For a "set" tool that does nothing when given no text: the arguments
    // that empty the clipboard instead. All NULL if `args` serves.
    const char *clear_args[TOOL_MAX_ARGS + 1];
    // How long the tool may take, in milliseconds; 0 for CLIPBOARD_TIMEOUT_MS.
    u32 timeout_ms;
} Tool;

// In order of preference. The text goes to a "set" tool on its standard
// input and comes from a "get" tool on its standard output.
#ifdef __APPLE__
static const Tool SET_SYSTEM[] = {{"pbcopy", NULL, {NULL}, {NULL}, 0}};
static const Tool GET_SYSTEM[] = {{"pbpaste", NULL, {NULL}, {NULL}, 0}};
// macOS has no primary selection. An array cannot be empty, so each of
// these holds one entry that can never be chosen.
static const Tool SET_PRIMARY[] = {{NULL, NULL, {NULL}, {NULL}, 0}};
static const Tool GET_PRIMARY[] = {{NULL, NULL, {NULL}, {NULL}, 0}};
#define INSTALL_HINT "pbcopy and pbpaste are missing"
#else
// Under WSL (WSL_DISTRO_NAME is set) the Windows clipboard is reached last,
// through the Windows programs that WSL runs from the PATH: win32yank.exe if
// it is installed, else PowerShell, which starts slowly and so is given
// longer. PowerShell is told to speak UTF-8 without a byte order mark, which
// clip.exe cannot be. Without a display, or without the tools above, these
// are what a copy and a paste use.
#define WSL_ENV "WSL_DISTRO_NAME"
#define WSL_POWERSHELL_MS 8000
static const char WSL_SET_SCRIPT[] =
    "[Console]::InputEncoding = New-Object Text.UTF8Encoding $false; "
    "Set-Clipboard -Value ([Console]::In.ReadToEnd())";
static const char WSL_GET_SCRIPT[] =
    "[Console]::OutputEncoding = New-Object Text.UTF8Encoding $false; "
    "[Console]::Out.Write((Get-Clipboard -Raw))";
static const Tool SET_SYSTEM[] = {
    {"wl-copy", "WAYLAND_DISPLAY", {"--type", "text/plain", NULL}, {"--clear", NULL}, 0},
    {"xclip", "DISPLAY", {"-selection", "clipboard", "-in", NULL}, {NULL}, 0},
    {"xsel", "DISPLAY", {"--clipboard", "--input", NULL}, {"--clipboard", "--clear", NULL}, 0},
    {"win32yank.exe", WSL_ENV, {"-i", NULL}, {NULL}, 0},
    {"powershell.exe",
     WSL_ENV,
     {"-NoProfile", "-NonInteractive", "-Command", WSL_SET_SCRIPT, NULL},
     {"-NoProfile", "-NonInteractive", "-Command", "Set-Clipboard -Value $null", NULL},
     WSL_POWERSHELL_MS},
};
static const Tool GET_SYSTEM[] = {
    {"wl-paste", "WAYLAND_DISPLAY", {"--no-newline", NULL}, {NULL}, 0},
    {"xclip", "DISPLAY", {"-selection", "clipboard", "-out", NULL}, {NULL}, 0},
    {"xsel", "DISPLAY", {"--clipboard", "--output", NULL}, {NULL}, 0},
    {"win32yank.exe", WSL_ENV, {"-o", "--lf", NULL}, {NULL}, 0},
    {"powershell.exe",
     WSL_ENV,
     {"-NoProfile", "-NonInteractive", "-Command", WSL_GET_SCRIPT, NULL},
     {NULL},
     WSL_POWERSHELL_MS},
};
static const Tool SET_PRIMARY[] = {
    {"wl-copy", "WAYLAND_DISPLAY", {"--primary", "--type", "text/plain", NULL},
     {"--primary", "--clear", NULL}, 0},
    {"xclip", "DISPLAY", {"-selection", "primary", "-in", NULL}, {NULL}, 0},
    {"xsel", "DISPLAY", {"--primary", "--input", NULL}, {"--primary", "--clear", NULL}, 0},
};
static const Tool GET_PRIMARY[] = {
    {"wl-paste", "WAYLAND_DISPLAY", {"--primary", "--no-newline", NULL}, {NULL}, 0},
    {"xclip", "DISPLAY", {"-selection", "primary", "-out", NULL}, {NULL}, 0},
    {"xsel", "DISPLAY", {"--primary", "--output", NULL}, {NULL}, 0},
};
#define INSTALL_HINT "install wl-clipboard (Wayland), or xclip or xsel (X11), or win32yank.exe (WSL)"
#endif

static const Tool *tools_for(ClipboardKind kind, bool is_set, isize *out_count) {
    if (kind == CLIPBOARD_SYSTEM) {
        if (is_set) {
            *out_count = (isize)ARRAY_COUNT(SET_SYSTEM);
            return SET_SYSTEM;
        }
        *out_count = (isize)ARRAY_COUNT(GET_SYSTEM);
        return GET_SYSTEM;
    }
    if (is_set) {
        *out_count = (isize)ARRAY_COUNT(SET_PRIMARY);
        return SET_PRIMARY;
    }
    *out_count = (isize)ARRAY_COUNT(GET_PRIMARY);
    return GET_PRIMARY;
}

enum {
    CLIPBOARD_MAX_CANDIDATES = ARRAY_COUNT(SET_SYSTEM) + ARRAY_COUNT(GET_SYSTEM) +
                               ARRAY_COUNT(SET_PRIMARY) + ARRAY_COUNT(GET_PRIMARY)
};

Status clipboard_probe(Clipboard *cb, Arena *perm, Arena *scratch) {
    Str names[CLIPBOARD_MAX_CANDIDATES];
    Str paths[CLIPBOARD_MAX_CANDIDATES];
    i32 slot_kind[CLIPBOARD_MAX_CANDIDATES];
    bool slot_set[CLIPBOARD_MAX_CANDIDATES];
    i32 slot_idx[CLIPBOARD_MAX_CANDIDATES];
    isize total = 0, n;
    int k, s;
    ArenaMark mark;

    ASSERT(perm != scratch);
    if (cb->probed) return CX_OK;
    *cb = (Clipboard){
        .set_tool = {-1, -1},
        .get_tool = {-1, -1},
    };
    mark = arena_mark(scratch);
    for (k = 0; k < CLIPBOARD_KIND_COUNT; k++) {
        for (s = 0; s < 2; s++) {
            bool is_set = s == 0;
            isize count, i;
            const Tool *table = tools_for((ClipboardKind)k, is_set, &count);
            for (i = 0; i < count; i++) {
                Str ignored;
                if (!table[i].exe) continue;
                if (table[i].needs_env &&
                    os_env_get(scratch, str_from_cstr(table[i].needs_env), &ignored) != CX_OK) {
                    continue;
                }
                names[total] = str_from_cstr(table[i].exe);
                slot_kind[total] = k;
                slot_set[total] = is_set;
                slot_idx[total] = (i32)i;
                total++;
            }
        }
    }
    if (total > 0) {
        Status st = os_find_commands(perm, scratch, names, total, paths);
        arena_rewind(mark);
        if (st != CX_OK) return st;
        for (n = 0; n < total; n++) {
            i32 *chosen;
            Str *chosen_path;
            if (paths[n].len == 0) continue;
            chosen = slot_set[n] ? &cb->set_tool[slot_kind[n]] : &cb->get_tool[slot_kind[n]];
            chosen_path = slot_set[n] ? &cb->set_path[slot_kind[n]] : &cb->get_path[slot_kind[n]];
            if (*chosen < 0) {
                *chosen = slot_idx[n];
                *chosen_path = paths[n];
            }
        }
    } else {
        arena_rewind(mark);
    }
    cb->probed = true;
    return CX_OK;
}

Status clipboard_copy(Clipboard *dst, const Clipboard *src, Arena *perm) {
    Clipboard copy = *src;
    int k;
    for (k = 0; k < CLIPBOARD_KIND_COUNT; k++) {
        copy.set_path[k] = (Str){0};
        copy.get_path[k] = (Str){0};
    }
    for (k = 0; k < CLIPBOARD_KIND_COUNT; k++) {
        if (src->set_path[k].len > 0) TRY(str_copy(perm, src->set_path[k], &copy.set_path[k]));
        if (src->get_path[k].len > 0) TRY(str_copy(perm, src->get_path[k], &copy.get_path[k]));
    }
    *dst = copy;
    return CX_OK;
}

// Waits until `fd` is ready for `events` or `deadline_ns` passes.
static bool wait_ready(int fd, short events, u64 deadline_ns) {
    for (;;) {
        struct pollfd p = {fd, events, 0};
        u64 now = clock_now_ns();
        int rc;
        if (now >= deadline_ns) return false;
        rc = poll(&p, 1, (int)((deadline_ns - now) / 1000000U) + 1);
        if (rc > 0) return true;
        if (rc < 0 && errno != EINTR) return false;
    }
}

// Writes all of `text` to the child's standard input. A child that exits
// early must not take us with it: SIGPIPE is ignored for the duration.
static Status feed(int fd, Str text, u64 deadline_ns) {
    struct sigaction ignore, before;
    Status st = CX_OK;
    isize done = 0;
    memset(&ignore, 0, sizeof ignore);
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    sigaction(SIGPIPE, &ignore, &before);
    while (st == CX_OK && done < text.len) {
        ssize_t n;
        if (!wait_ready(fd, POLLOUT, deadline_ns)) {
            st = CX_ERR_BUSY;
            break;
        }
        n = write(fd, text.ptr + done, (usize)(text.len - done));
        if (n > 0) done += (isize)n;
        else if (n < 0 && errno != EINTR && errno != EAGAIN) st = CX_ERR_IO;
    }
    sigaction(SIGPIPE, &before, NULL);
    return st;
}

// Reads the child's standard output to its end, into `a`.
static Status drain(Arena *a, int fd, u64 deadline_ns, Str *out) {
    isize cap = (isize)KB(16), total = 0;
    u8 *buf = arena_push(a, (usize)cap, 1);
    *out = (Str){0};
    if (!buf) return CX_ERR_OOM;
    for (;;) {
        ssize_t n;
        if (total == cap) {
            // Nothing else is allocated from `a` while this runs, so the
            // buffer can grow where it is.
            if (!arena_try_extend(a, buf, (usize)cap, (usize)cap * 2)) return CX_ERR_OOM;
            cap *= 2;
        }
        if (!wait_ready(fd, POLLIN, deadline_ns)) return CX_ERR_BUSY;
        n = read(fd, buf + total, (usize)(cap - total));
        if (n == 0) break;
        if (n > 0) total += (isize)n;
        else if (errno != EINTR && errno != EAGAIN) return CX_ERR_IO;
    }
    *out = (Str){buf, total};
    return CX_OK;
}

// Waits for the child to end; one that outstays the deadline is killed.
// `*out_code` is its exit code, or -1 if it did not exit by itself.
static void reap(pid_t pid, u64 deadline_ns, int *out_code) {
    int status = 0;
    *out_code = -1;
    for (;;) {
        pid_t rc = waitpid(pid, &status, WNOHANG);
        if (rc == pid) break;
        if (rc < 0 && errno != EINTR) return;
        if (clock_now_ns() >= deadline_ns) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            return;
        }
        poll(NULL, 0, 2);
    }
    if (WIFEXITED(status)) *out_code = WEXITSTATUS(status);
}

// Runs the tool at `path`, feeding it `input`. With `out`, collects what it
// prints, in `a`. `*out_code` is the tool's exit code. The tool is started
// with posix_spawn, which is safe while other threads run, and waited for
// here: a paste needs the text at once.
static Status run(Arena *a, const Tool *tool, Str path, Str input, Str *out, int *out_code) {
    u64 deadline_ns = clock_now_ns() + (u64)(tool->timeout_ms ? tool->timeout_ms : CLIPBOARD_TIMEOUT_MS) *
                                           1000000U;
    int to_child[2] = {-1, -1}, from_child[2] = {-1, -1};
    // With nothing to give it, a tool that has a separate way of emptying
    // the clipboard is called that way.
    const char *const *args = input.len == 0 && tool->clear_args[0] ? tool->clear_args : tool->args;
    char *argv[TOOL_MAX_ARGS + 2];
    Status st = CX_OK;
    posix_spawn_file_actions_t actions;
    pid_t pid = 0;
    int i, argc = 0, rc;

    *out_code = -1;
    if (out) *out = (Str){0};
    TRY(str_to_cstr(a, path, &argv[argc++]));
    for (i = 0; i < TOOL_MAX_ARGS && args[i]; i++) {
        TRY(str_to_cstr(a, str_from_cstr(args[i]), &argv[argc++]));
    }
    argv[argc] = NULL;

    if (pipe(to_child) != 0) return CX_ERR_IO;
    if (out && pipe(from_child) != 0) {
        close(to_child[0]);
        close(to_child[1]);
        return CX_ERR_IO;
    }
    // Where nothing is wanted, nowhere.
    rc = posix_spawn_file_actions_init(&actions);
    if (rc == 0) {
        rc = posix_spawn_file_actions_adddup2(&actions, to_child[0], STDIN_FILENO);
        if (rc == 0 && out) {
            rc = posix_spawn_file_actions_adddup2(&actions, from_child[1], STDOUT_FILENO);
        } else if (rc == 0) {
            rc = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY,
                                                  0);
        }
        if (rc == 0) {
            rc = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY,
                                                  0);
        }
        if (rc == 0) rc = posix_spawn_file_actions_addclose(&actions, to_child[0]);
        if (rc == 0) rc = posix_spawn_file_actions_addclose(&actions, to_child[1]);
        if (rc == 0 && out) rc = posix_spawn_file_actions_addclose(&actions, from_child[0]);
        if (rc == 0 && out) rc = posix_spawn_file_actions_addclose(&actions, from_child[1]);
        if (rc == 0) rc = posix_spawn(&pid, argv[0], &actions, NULL, argv, environ);
        posix_spawn_file_actions_destroy(&actions);
    }
    if (rc != 0) st = CX_ERR_IO;
    close(to_child[0]);
    if (out) close(from_child[1]);
    if (st == CX_OK) {
        // Never block on a full pipe: the deadline has to hold.
        int flags = fcntl(to_child[1], F_GETFL);
        if (flags >= 0) fcntl(to_child[1], F_SETFL, flags | O_NONBLOCK);
        st = feed(to_child[1], input, deadline_ns);
        close(to_child[1]); // end of input: the tool can finish
        if (st == CX_OK && out) st = drain(a, from_child[0], deadline_ns, out);
        if (out) close(from_child[0]);
        reap(pid, deadline_ns, out_code);
    } else {
        close(to_child[1]);
        if (out) close(from_child[0]);
    }
    return st;
}

Status clipboard_set(Clipboard *cb, Arena *perm, Arena *scratch, ClipboardKind kind, Str text,
                     Err *err) {
    bool was_cached = cb->probed;
    isize count;
    const Tool *table = tools_for(kind, true, &count);
    const Tool *tool = NULL;
    int code = 0;
    Status st = clipboard_probe(cb, perm, scratch);
    (void)count;
    if (st != CX_OK) return ERR(err, st, "out of memory looking for a clipboard helper");
    if (cb->set_tool[kind] < 0) {
        return ERR(err, CX_ERR_UNSUPPORTED, "no clipboard here: " INSTALL_HINT);
    }

    for (;;) {
        ArenaMark mark = arena_mark(scratch);
        Str path = cb->set_path[kind];
        tool = &table[cb->set_tool[kind]];
        st = run(scratch, tool, path, text, NULL, &code);
        arena_rewind(mark);
        if (was_cached && (st == CX_ERR_IO || (st == CX_OK && code == 127)) &&
            !os_is_executable_file(scratch, path)) {
            was_cached = false;
            cb->probed = false;
            st = clipboard_probe(cb, perm, scratch);
            if (st != CX_OK) return ERR(err, st, "out of memory looking for a clipboard helper");
            if (cb->set_tool[kind] < 0) {
                return ERR(err, CX_ERR_UNSUPPORTED, "no clipboard here: " INSTALL_HINT);
            }
            continue;
        }
        break;
    }
    if (st == CX_OK && code != 0) st = CX_ERR_IO;
    if (st != CX_OK) {
        return ERR(err, st, "%s could not copy to the clipboard: %s", tool->exe,
                   st == CX_ERR_BUSY ? "it did not answer" : status_name(st));
    }
    return CX_OK;
}

Status clipboard_get(Clipboard *cb, Arena *perm, Arena *a, ClipboardKind kind, Str *out, Err *err) {
    bool was_cached = cb->probed;
    isize count;
    const Tool *table = tools_for(kind, false, &count);
    const Tool *tool = NULL;
    int code = 0;
    Status st;

    (void)count;
    *out = (Str){0};
    st = clipboard_probe(cb, perm, a);
    if (st != CX_OK) return ERR(err, st, "out of memory looking for a clipboard helper");
    if (cb->get_tool[kind] < 0) {
        return ERR(err, CX_ERR_UNSUPPORTED, "no clipboard here: " INSTALL_HINT);
    }

    for (;;) {
        ArenaMark mark = arena_mark(a);
        Str path = cb->get_path[kind];
        tool = &table[cb->get_tool[kind]];
        st = run(a, tool, path, (Str){0}, out, &code);
        if (was_cached && (st == CX_ERR_IO || (st == CX_OK && code == 127)) &&
            !os_is_executable_file(a, path)) {
            arena_rewind(mark);
            *out = (Str){0};
            was_cached = false;
            cb->probed = false;
            st = clipboard_probe(cb, perm, a);
            if (st != CX_OK) return ERR(err, st, "out of memory looking for a clipboard helper");
            if (cb->get_tool[kind] < 0) {
                return ERR(err, CX_ERR_UNSUPPORTED, "no clipboard here: " INSTALL_HINT);
            }
            continue;
        }
        break;
    }
    if (st != CX_OK) {
        *out = (Str){0};
        return ERR(err, st, "%s could not read the clipboard: %s", tool->exe,
                   st == CX_ERR_BUSY ? "it did not answer" : status_name(st));
    }
    // These tools report an empty clipboard as a failure; it is not one.
    if (code != 0) *out = (Str){0};
    return CX_OK;
}

void clipboard_describe(Clipboard *cb, Arena *perm, Arena *scratch, char *buf, isize cap) {
    if (!cb->probed && clipboard_probe(cb, perm, scratch) != CX_OK) {
        snprintf(buf, (usize)cap, "MISSING  %s", INSTALL_HINT);
        return;
    }
    if (cb->set_tool[CLIPBOARD_SYSTEM] >= 0 && cb->get_tool[CLIPBOARD_SYSTEM] >= 0) {
        const char *set_exe = SET_SYSTEM[cb->set_tool[CLIPBOARD_SYSTEM]].exe;
        const char *get_exe = GET_SYSTEM[cb->get_tool[CLIPBOARD_SYSTEM]].exe;
        if (strcmp(set_exe, get_exe) == 0) {
            snprintf(buf, (usize)cap, "%s", set_exe);
        } else {
            snprintf(buf, (usize)cap, "%s and %s", set_exe, get_exe);
        }
    } else {
        snprintf(buf, (usize)cap, "MISSING  %s", INSTALL_HINT);
    }
}
