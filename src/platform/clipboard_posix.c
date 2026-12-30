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

// The first tool of `tools` that can be used here, and where it is.
// CX_ERR_UNSUPPORTED if none can.
static Status choose(Arena *a, const Tool *tools, isize count, const Tool **out_tool,
                     Str *out_path) {
    isize i;
    *out_tool = NULL;
    *out_path = (Str){0};
    for (i = 0; i < count; i++) {
        Str ignored;
        Status st;
        if (!tools[i].exe) continue;
        if (tools[i].needs_env &&
            os_env_get(a, str_from_cstr(tools[i].needs_env), &ignored) != CX_OK) {
            continue;
        }
        st = os_find_program(a, str_from_cstr(tools[i].exe), out_path);
        if (st == CX_OK) {
            *out_tool = &tools[i];
            return CX_OK;
        }
        if (st != CX_ERR_NOT_FOUND) return st;
    }
    return CX_ERR_UNSUPPORTED;
}

static void close_fd(int *fd) {
    if (*fd >= 0) close(*fd);
    *fd = -1;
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
        close_fd(&to_child[0]);
        close_fd(&to_child[1]);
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
    close_fd(&to_child[0]);
    close_fd(&from_child[1]);
    if (st == CX_OK) {
        // Never block on a full pipe: the deadline has to hold.
        int flags = fcntl(to_child[1], F_GETFL);
        if (flags >= 0) fcntl(to_child[1], F_SETFL, flags | O_NONBLOCK);
        st = feed(to_child[1], input, deadline_ns);
        close_fd(&to_child[1]); // end of input: the tool can finish
        if (st == CX_OK && out) st = drain(a, from_child[0], deadline_ns, out);
        close_fd(&from_child[0]);
        reap(pid, deadline_ns, out_code);
    }
    close_fd(&to_child[1]);
    close_fd(&from_child[0]);
    return st;
}

Status clipboard_set(Arena *scratch, ClipboardKind kind, Str text, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    const Tool *tool;
    Str path;
    int code = 0;
    Status st = kind == CLIPBOARD_SYSTEM
                    ? choose(scratch, SET_SYSTEM, (isize)ARRAY_COUNT(SET_SYSTEM), &tool, &path)
                    : choose(scratch, SET_PRIMARY, (isize)ARRAY_COUNT(SET_PRIMARY), &tool, &path);
    if (st == CX_ERR_UNSUPPORTED) {
        arena_rewind(mark);
        return ERR(err, st, "no clipboard here: " INSTALL_HINT);
    }
    if (st == CX_OK) st = run(scratch, tool, path, text, NULL, &code);
    if (st == CX_OK && code != 0) st = CX_ERR_IO;
    arena_rewind(mark);
    if (st != CX_OK) {
        return ERR(err, st, "%s could not copy to the clipboard: %s", tool ? tool->exe : "a helper",
                   st == CX_ERR_BUSY ? "it did not answer" : status_name(st));
    }
    return CX_OK;
}

Status clipboard_get(Arena *a, ClipboardKind kind, Str *out, Err *err) {
    const Tool *tool;
    Str path;
    int code = 0;
    Status st = kind == CLIPBOARD_SYSTEM
                    ? choose(a, GET_SYSTEM, (isize)ARRAY_COUNT(GET_SYSTEM), &tool, &path)
                    : choose(a, GET_PRIMARY, (isize)ARRAY_COUNT(GET_PRIMARY), &tool, &path);
    *out = (Str){0};
    if (st == CX_ERR_UNSUPPORTED) return ERR(err, st, "no clipboard here: " INSTALL_HINT);
    if (st == CX_OK) st = run(a, tool, path, (Str){0}, out, &code);
    if (st != CX_OK) {
        *out = (Str){0};
        return ERR(err, st, "%s could not read the clipboard: %s", tool ? tool->exe : "a helper",
                   st == CX_ERR_BUSY ? "it did not answer" : status_name(st));
    }
    // These tools report an empty clipboard as a failure; it is not one.
    if (code != 0) *out = (Str){0};
    return CX_OK;
}

void clipboard_describe(Arena *scratch, char *buf, isize cap) {
    Arena perm;
    const Tool *set_tool = NULL, *get_tool = NULL;
    Str names[ARRAY_COUNT(SET_SYSTEM) + ARRAY_COUNT(GET_SYSTEM)];
    Str paths[ARRAY_COUNT(SET_SYSTEM) + ARRAY_COUNT(GET_SYSTEM)];
    const Tool *candidates[ARRAY_COUNT(SET_SYSTEM) + ARRAY_COUNT(GET_SYSTEM)];
    isize set_n = 0, total = 0, i;
    bool batched = false;

    // Look up every eligible helper in one PATH walk instead of walking PATH
    // once per missing helper (which is noticeable on WSL over /mnt/c).
    if (arena_init(&perm, KB(256)) == CX_OK) {
        ArenaMark mark = arena_mark(scratch);
        for (i = 0; i < (isize)ARRAY_COUNT(SET_SYSTEM); i++) {
            Str ignored;
            if (!SET_SYSTEM[i].exe) continue;
            if (SET_SYSTEM[i].needs_env &&
                os_env_get(scratch, str_from_cstr(SET_SYSTEM[i].needs_env), &ignored) != CX_OK) {
                continue;
            }
            names[total] = str_from_cstr(SET_SYSTEM[i].exe);
            candidates[total++] = &SET_SYSTEM[i];
        }
        set_n = total;
        for (i = 0; i < (isize)ARRAY_COUNT(GET_SYSTEM); i++) {
            Str ignored;
            if (!GET_SYSTEM[i].exe) continue;
            if (GET_SYSTEM[i].needs_env &&
                os_env_get(scratch, str_from_cstr(GET_SYSTEM[i].needs_env), &ignored) != CX_OK) {
                continue;
            }
            names[total] = str_from_cstr(GET_SYSTEM[i].exe);
            candidates[total++] = &GET_SYSTEM[i];
        }
        if (os_find_commands(&perm, scratch, names, total, paths) == CX_OK) {
            for (i = 0; i < set_n && !set_tool; i++) {
                if (paths[i].len > 0) set_tool = candidates[i];
            }
            for (i = set_n; i < total && !get_tool; i++) {
                if (paths[i].len > 0) get_tool = candidates[i];
            }
            batched = true;
        }
        arena_rewind(mark);
        arena_destroy(&perm);
    }
    if (!batched) {
        ArenaMark mark = arena_mark(scratch);
        Str set_path, get_path;
        if (choose(scratch, SET_SYSTEM, (isize)ARRAY_COUNT(SET_SYSTEM), &set_tool, &set_path) !=
                CX_OK ||
            choose(scratch, GET_SYSTEM, (isize)ARRAY_COUNT(GET_SYSTEM), &get_tool, &get_path) !=
                CX_OK) {
            set_tool = get_tool = NULL;
        }
        arena_rewind(mark);
    }
    if (set_tool && get_tool) {
        if (strcmp(set_tool->exe, get_tool->exe) == 0) {
            snprintf(buf, (usize)cap, "%s", set_tool->exe);
        } else {
            snprintf(buf, (usize)cap, "%s and %s", set_tool->exe, get_tool->exe);
        }
    } else {
        snprintf(buf, (usize)cap, "MISSING  %s", INSTALL_HINT);
    }
}
