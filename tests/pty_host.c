// Runs a program in a pseudo-terminal of its own, for tests/app/test_pty.c:
// a pseudo-terminal pair on POSIX systems, with the program in a session
// of its own and the terminal its controlling one; a pseudo-console
// (ConPTY) on Windows, whose output is the console's re-rendering of what
// the program drew, not the program's own bytes.
//
//   pty_host [--no-ctty] HOME COLUMNS ROWS PROGRAM [ARGUMENT...]
//
// HOME is a directory the test made: the program's home, and the base of
// its configuration, data, cache and state directories (HOME, USERPROFILE,
// APPDATA, LOCALAPPDATA and the XDG variables all point to it), so that
// nothing of the user's is read or written. TERM is xterm-256color and the
// variables that name a particular terminal are unset. --no-ctty (POSIX)
// gives the program the terminal as its standard input and output without
// making it its controlling terminal: closing the terminal then ends its
// input without a hangup signal, and it is told of no resize.
//
// What the program writes to the terminal is copied to standard output as
// it comes. Standard input takes commands, each a line:
//
//   keys N     followed by N bytes, which are typed into the terminal
//   size C R   the terminal becomes C columns by R rows
//   hangup     the terminal is closed: POSIX closes the master side, which
//              ends the program's input (and with a controlling terminal
//              sends it SIGHUP); Windows closes the pseudo-console, which
//              sends the program CTRL_CLOSE_EVENT
//   term       the program is sent SIGTERM (POSIX)
//
// The end of standard input, with the program still running, kills it.
// When the program has ended and its output has been copied, standard error
// gets "exit N" or "signal N", and, on POSIX where the terminal was not
// closed, "modes kept" if its settings are as they were before the program
// started, "modes changed" otherwise. Ends with 0 then, with 77 having said
// "no pseudo-terminal: WHY" where the system has none, and with 2 having
// said why on any other failure.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <shellapi.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#endif
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PTY_HOST_NO_PTY 77

// The variables the program finds its directories by, and those that would
// make it take the terminal for a particular one.
#define PTY_HOST_DIRS                                                                    \
    X(HOME) X(USERPROFILE) X(APPDATA) X(LOCALAPPDATA) X(XDG_CONFIG_HOME) X(XDG_DATA_HOME) \
    X(XDG_CACHE_HOME) X(XDG_STATE_HOME)
#define PTY_HOST_UNSET X(COLORTERM) X(WT_SESSION) X(TERM_PROGRAM) X(TMUX) X(CELIX_RUNTIME)

// Commands read from standard input and not yet acted on.
typedef struct Commands {
    char bytes[65536];
    size_t len;
} Commands;

// Fails the program, saying why.
static int give_up(const char *what) {
    fprintf(stderr, "pty_host: %s\n", what);
    return 2;
}

#ifndef _WIN32

typedef struct Host {
    int master;
    int slave;
    pid_t pid;
    pid_t session;
    bool hung_up;
    struct termios before;
} Host;

static bool read_all(int fd, void *buf, size_t len) {
    char *p = buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static bool write_all(int fd, const char *bytes, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, bytes, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        bytes += n;
        len -= (size_t)n;
    }
    return true;
}

static bool host_type(Host *h, const char *bytes, size_t len) {
    return h->hung_up || write_all(h->master, bytes, len);
}

static bool host_resize(Host *h, int columns, int rows) {
    struct winsize ws = {0};
    ws.ws_col = (unsigned short)columns;
    ws.ws_row = (unsigned short)rows;
    return h->hung_up || ioctl(h->master, TIOCSWINSZ, &ws) == 0;
}

static bool host_hang_up(Host *h) {
    if (h->master >= 0) {
        close(h->master);
        h->master = -1;
    }
    h->hung_up = true;
    return true;
}

static bool host_terminate(Host *h) {
    return kill(h->pid, SIGTERM) == 0;
}

#else

// The pseudo-console's functions are looked up when run, and declared here,
// since MinGW's headers may predate them.
#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif
typedef void *PseudoConsole;
typedef HRESULT(WINAPI *CreatePseudoConsoleFn)(COORD, HANDLE, HANDLE, DWORD, PseudoConsole *);
typedef HRESULT(WINAPI *ResizePseudoConsoleFn)(PseudoConsole, COORD);
typedef void(WINAPI *ClosePseudoConsoleFn)(PseudoConsole);

typedef struct Host {
    PseudoConsole console;
    HANDLE input;  // what is typed into the console
    HANDLE output; // what the console draws
    PROCESS_INFORMATION process;
    ResizePseudoConsoleFn resize;
    ClosePseudoConsoleFn close;
    bool hung_up;
} Host;

static bool write_all(HANDLE h, const char *bytes, size_t len) {
    while (len > 0) {
        DWORD n = 0;
        if (!WriteFile(h, bytes, (DWORD)len, &n, NULL) || n == 0) return false;
        bytes += n;
        len -= n;
    }
    return true;
}

static bool host_type(Host *h, const char *bytes, size_t len) {
    return h->hung_up || write_all(h->input, bytes, len);
}

static bool host_resize(Host *h, int columns, int rows) {
    COORD size;
    size.X = (SHORT)columns;
    size.Y = (SHORT)rows;
    return h->hung_up || SUCCEEDED(h->resize(h->console, size));
}

// ClosePseudoConsole may wait for the console to finish drawing, which takes
// this program reading: it is called on a thread of its own.
static DWORD WINAPI close_console(void *user) {
    Host *h = user;
    h->close(h->console);
    return 0;
}

static bool host_hang_up(Host *h) {
    HANDLE t;
    if (h->hung_up) return true;
    h->hung_up = true;
    t = CreateThread(NULL, 0, close_console, h, 0, NULL);
    if (!t) return false;
    CloseHandle(t);
    return true;
}

static bool host_terminate(Host *h) {
    (void)h;
    return false;
}

#endif

// The whole number from 0 to `max` that `text` begins with, and where it
// ends in `*out_end`. False if `text` begins with no such number.
static bool read_number(char *text, long max, long *out, char **out_end) {
    *out = 0;
    *out_end = text;
    if (text[0] < '0' || text[0] > '9') return false;
    *out = strtol(text, out_end, 10);
    return *out <= max;
}

// Acts on the complete commands at the start of `c`, removing them. False
// on a command that cannot be read or carried out.
static bool run_commands(Host *h, Commands *c) {
    for (;;) {
        char *eol = memchr(c->bytes, '\n', c->len), *end;
        size_t used;
        long columns, rows, count;
        bool ok;
        if (!eol) return true;
        *eol = 0;
        used = (size_t)(eol - c->bytes) + 1;
        if (strncmp(c->bytes, "keys ", 5) == 0) {
            if (!read_number(c->bytes + 5, (long)(sizeof c->bytes - used), &count, &end) ||
                *end != 0) {
                return false;
            }
            if (c->len < used + (size_t)count) {
                *eol = '\n';
                return true;
            }
            ok = host_type(h, eol + 1, (size_t)count);
            used += (size_t)count;
        } else if (strncmp(c->bytes, "size ", 5) == 0) {
            ok = read_number(c->bytes + 5, 10000, &columns, &end) && *end == ' ' &&
                 read_number(end + 1, 10000, &rows, &end) && *end == 0 && columns > 0 &&
                 rows > 0 && host_resize(h, (int)columns, (int)rows);
        } else if (strcmp(c->bytes, "hangup") == 0) {
            ok = host_hang_up(h);
        } else if (strcmp(c->bytes, "term") == 0) {
            ok = host_terminate(h);
        } else {
            ok = false;
        }
        if (!ok) return false;
        memmove(c->bytes, c->bytes + used, c->len - used);
        c->len -= used;
    }
}

#ifndef _WIN32

// Copies what is waiting on the master side to standard output. False when
// the master side has nothing more to give.
static bool copy_output(Host *h) {
    char buf[16384];
    ssize_t n = read(h->master, buf, sizeof buf);
    if (n < 0 && errno == EINTR) return true;
    return n > 0 && write_all(STDOUT_FILENO, buf, (size_t)n);
}

// In the grandchild: becomes the program, on the terminal. Never returns.
static void become_program(const Host *h, char **argv) {
    // No core file, as tests/crash_child.c explains (one byte, for WSL).
    struct rlimit core = {1, 1};
    if (dup2(h->slave, STDIN_FILENO) < 0 || dup2(h->slave, STDOUT_FILENO) < 0 ||
        dup2(h->slave, STDERR_FILENO) < 0 || setrlimit(RLIMIT_CORE, &core) != 0) {
        _exit(126);
    }
    close(h->master);
    close(h->slave);
    execv(argv[0], argv);
    _exit(127);
}

// In the session leader: owns the session and controlling terminal so the
// program runs as a non-leader child (as it would under a shell). On macOS,
// a session leader exiting revokes the controlling tty's slave vnode, which
// would make tcgetattr fail before the parent can inspect restored modes.
static void run_session(const Host *h, bool controlling, char **argv, int report_fd, int hold_fd) {
    pid_t child;
    int status = 0;
    char done;

    if (setsid() < 0 || (controlling && ioctl(h->slave, TIOCSCTTY, 0) != 0)) _exit(126);
    child = fork();
    if (child < 0) _exit(126);
    if (child == 0) {
        close(report_fd);
        close(hold_fd);
        become_program(h, argv);
    }

    (void)signal(SIGHUP, SIG_IGN);
    (void)signal(SIGTERM, SIG_IGN);
    (void)signal(SIGINT, SIG_IGN);
    (void)signal(SIGWINCH, SIG_IGN);
    (void)signal(SIGTSTP, SIG_IGN);
    (void)signal(SIGTTIN, SIG_IGN);
    (void)signal(SIGTTOU, SIG_IGN);

    close(h->master);
    if (!write_all(report_fd, (const char *)&child, sizeof child)) {
        kill(child, SIGKILL);
        _exit(126);
    }
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) _exit(126);
    }
    (void)write_all(report_fd, (const char *)&status, sizeof status);
    close(report_fd);
    while (read(hold_fd, &done, 1) < 0 && errno == EINTR) continue;
    close(hold_fd);
    close(h->slave);
    _exit(0);
}

static void reap_session(pid_t session) {
    while (waitpid(session, NULL, 0) < 0 && errno == EINTR) continue;
}

int main(int argc, char **argv) {
    static Commands commands;
    Host h = {0};
    bool controlling = true, input_open = true, master_eof = false, ok = true;
    int status = 0, first = 1;
    int report_pipe[2], hold_pipe[2];
    char *slave_name;

    if (argc > 1 && strcmp(argv[1], "--no-ctty") == 0) {
        controlling = false;
        first = 2;
    }
    if (argc < first + 4) return give_up("usage: pty_host [--no-ctty] HOME COLUMNS ROWS PROGRAM");
#define X(name) ok = ok && setenv(#name, argv[first], 1) == 0;
    PTY_HOST_DIRS
#undef X
#define X(name) ok = ok && unsetenv(#name) == 0;
    PTY_HOST_UNSET
#undef X
    if (!ok || setenv("TERM", "xterm-256color", 1) != 0) {
        return give_up("cannot set the environment");
    }
    // A test that has gone away shows as the end of standard input, or as a
    // write to standard output that fails: neither is to end this program
    // before it has ended its child.
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) return give_up("cannot ignore a broken pipe");

    h.master = posix_openpt(O_RDWR | O_NOCTTY);
    h.slave = -1;
    if (h.master >= 0 && grantpt(h.master) == 0 && unlockpt(h.master) == 0) {
        slave_name = ptsname(h.master);
        if (slave_name) h.slave = open(slave_name, O_RDWR | O_NOCTTY);
    }
    if (h.slave < 0) {
        fprintf(stderr, "no pseudo-terminal: %s\n", strerror(errno));
        return PTY_HOST_NO_PTY;
    }
    if (!host_resize(&h, (int)strtol(argv[first + 1], NULL, 10),
                     (int)strtol(argv[first + 2], NULL, 10)) ||
        tcgetattr(h.slave, &h.before) != 0) {
        return give_up("cannot set the terminal up");
    }
    if (pipe(report_pipe) != 0) return give_up("cannot create pipe");
    if (pipe(hold_pipe) != 0) {
        close(report_pipe[0]);
        close(report_pipe[1]);
        return give_up("cannot create pipe");
    }
    h.session = fork();
    if (h.session < 0) {
        close(report_pipe[0]);
        close(report_pipe[1]);
        close(hold_pipe[0]);
        close(hold_pipe[1]);
        return give_up("cannot fork");
    }
    if (h.session == 0) {
        close(report_pipe[0]);
        close(hold_pipe[1]);
        run_session(&h, controlling, argv + first + 3, report_pipe[1], hold_pipe[0]);
    }
    close(report_pipe[1]);
    close(hold_pipe[0]);
    if (!read_all(report_pipe[0], &h.pid, sizeof h.pid)) {
        close(report_pipe[0]);
        close(hold_pipe[1]);
        reap_session(h.session);
        return give_up("cannot start program");
    }

    for (;;) {
        struct pollfd fds[3] = {
            {input_open ? STDIN_FILENO : -1, POLLIN, 0},
            {h.hung_up || master_eof ? -1 : h.master, POLLIN, 0},
            {report_pipe[0], POLLIN, 0},
        };
        if (poll(fds, 3, 20) < 0 && errno != EINTR) {
            kill(h.pid, SIGKILL);
            close(report_pipe[0]);
            close(hold_pipe[1]);
            reap_session(h.session);
            return give_up("poll failed");
        }
        if ((fds[1].revents & (POLLIN | POLLHUP | POLLERR)) && !copy_output(&h)) {
            master_eof = true;
        }
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = read(STDIN_FILENO, commands.bytes + commands.len,
                             sizeof commands.bytes - commands.len);
            if (n > 0) {
                commands.len += (size_t)n;
                if (!run_commands(&h, &commands)) {
                    kill(h.pid, SIGKILL);
                    close(report_pipe[0]);
                    close(hold_pipe[1]);
                    reap_session(h.session);
                    return give_up("bad command");
                }
            } else if (n == 0 || errno != EINTR) {
                input_open = false;
                kill(h.pid, SIGKILL);
            }
        }
        if (fds[2].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (!read_all(report_pipe[0], &status, sizeof status)) {
                kill(h.pid, SIGKILL);
                close(report_pipe[0]);
                close(hold_pipe[1]);
                reap_session(h.session);
                return give_up("waitpid failed");
            }
            break;
        }
    }
    // What the program wrote before it ended is in the terminal already.
    while (!h.hung_up && !master_eof && h.master >= 0) {
        struct pollfd fd = {h.master, POLLIN, 0};
        if (poll(&fd, 1, 50) <= 0 || !copy_output(&h)) break;
    }
    if (WIFEXITED(status)) {
        fprintf(stderr, "exit %d\n", WEXITSTATUS(status));
    } else {
        fprintf(stderr, "signal %d\n", WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    }
    if (!h.hung_up) {
        struct termios after;
        int rc = tcgetattr(h.slave, &after);
        int err = rc == 0 ? 0 : errno;
        bool kept = rc == 0 && after.c_iflag == h.before.c_iflag &&
                    after.c_oflag == h.before.c_oflag && after.c_cflag == h.before.c_cflag &&
                    after.c_lflag == h.before.c_lflag &&
                    memcmp(after.c_cc, h.before.c_cc, sizeof after.c_cc) == 0;
        if (kept) {
            fprintf(stderr, "modes kept\n");
        } else if (rc != 0) {
            fprintf(stderr, "modes changed (tcgetattr: %s)\n", strerror(err));
        } else {
            fprintf(stderr,
                    "modes changed (iflag %#llx->%#llx oflag %#llx->%#llx cflag %#llx->%#llx "
                    "lflag %#llx->%#llx cc=%s)\n",
                    (unsigned long long)h.before.c_iflag, (unsigned long long)after.c_iflag,
                    (unsigned long long)h.before.c_oflag, (unsigned long long)after.c_oflag,
                    (unsigned long long)h.before.c_cflag, (unsigned long long)after.c_cflag,
                    (unsigned long long)h.before.c_lflag, (unsigned long long)after.c_lflag,
                    memcmp(after.c_cc, h.before.c_cc, sizeof after.c_cc) == 0 ? "same" : "diff");
        }
    }
    close(report_pipe[0]);
    close(hold_pipe[1]);
    reap_session(h.session);
    if (h.master >= 0) close(h.master);
    close(h.slave);
    return 0;
}

#else

// Copies what the console has drawn to standard output. False if its pipe
// has broken. Only the main thread calls it, so its buffer is kept off the
// stack.
static bool copy_output(Host *h) {
    static char buf[16384];
    DWORD avail = 0, n = 0;
    if (!PeekNamedPipe(h->output, NULL, 0, NULL, &avail, NULL)) return false;
    if (avail == 0) return true;
    if (!ReadFile(h->output, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &n, NULL)) {
        return false;
    }
    return write_all(GetStdHandle(STD_OUTPUT_HANDLE), buf, n);
}

int main(void) {
    static Commands commands;
    Host h = {0};
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    CreatePseudoConsoleFn create;
    HANDLE console_in = NULL, console_out = NULL, stdin_handle = GetStdHandle(STD_INPUT_HANDLE);
    STARTUPINFOEXW si = {0};
    SIZE_T list_size = 0, line_len = 1;
    wchar_t **argv, *line;
    int argc, i;
    bool input_open = true, ok = true;
    DWORD code = 0;
    COORD size;

    // The report's lines end in "\n" alone.
    if (_setmode(_fileno(stderr), _O_BINARY) < 0) return give_up("cannot set up standard error");
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 5) return give_up("usage: pty_host HOME COLUMNS ROWS PROGRAM...");
#define X(name) ok = ok && SetEnvironmentVariableW(L## #name, argv[1]);
    PTY_HOST_DIRS
#undef X
#define X(name) SetEnvironmentVariableW(L## #name, NULL);
    PTY_HOST_UNSET
#undef X
    if (!ok || !SetEnvironmentVariableW(L"TERM", L"xterm-256color")) {
        return give_up("cannot set the environment");
    }

    create = (CreatePseudoConsoleFn)(void (*)(void))GetProcAddress(kernel, "CreatePseudoConsole");
    h.resize = (ResizePseudoConsoleFn)(void (*)(void))GetProcAddress(kernel, "ResizePseudoConsole");
    h.close = (ClosePseudoConsoleFn)(void (*)(void))GetProcAddress(kernel, "ClosePseudoConsole");
    if (!create || !h.resize || !h.close) {
        fprintf(stderr, "no pseudo-terminal: this Windows has no pseudo-console\n");
        return PTY_HOST_NO_PTY;
    }
    size.X = (SHORT)wcstol(argv[2], NULL, 10);
    size.Y = (SHORT)wcstol(argv[3], NULL, 10);
    if (!CreatePipe(&console_in, &h.input, NULL, 0) ||
        !CreatePipe(&h.output, &console_out, NULL, 65536) ||
        FAILED(create(size, console_in, console_out, 0, &h.console))) {
        fprintf(stderr, "no pseudo-terminal: cannot create a pseudo-console\n");
        return PTY_HOST_NO_PTY;
    }
    CloseHandle(console_in);
    CloseHandle(console_out);

    // The program's command line, each argument quoted: those a test passes
    // hold no quotes.
    for (i = 4; i < argc; i++) line_len += wcslen(argv[i]) + 3;
    line = calloc(line_len, sizeof *line);
    InitializeProcThreadAttributeList(NULL, 1, 0, &list_size);
    si.lpAttributeList = calloc(1, list_size);
    if (!line || !si.lpAttributeList) return give_up("out of memory");
    for (i = 4; i < argc; i++) {
        if (i > 4) wcscat(line, L" ");
        wcscat(line, L"\"");
        wcscat(line, argv[i]);
        wcscat(line, L"\"");
    }
    si.StartupInfo.cb = sizeof si;
    // Without handles of its own the program would take this one's, which
    // are pipes to the test, rather than the console's.
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &list_size) ||
        !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   h.console, sizeof h.console, NULL, NULL) ||
        !CreateProcessW(NULL, line, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT, NULL, NULL,
                        &si.StartupInfo, &h.process)) {
        return give_up("cannot start the program");
    }
    CloseHandle(h.process.hThread);

    for (;;) {
        DWORD avail = 0;
        if (!copy_output(&h) && !h.hung_up) {
            TerminateProcess(h.process.hProcess, 1);
            return give_up("the console's output broke");
        }
        if (input_open && !PeekNamedPipe(stdin_handle, NULL, 0, NULL, &avail, NULL)) {
            input_open = false;
            TerminateProcess(h.process.hProcess, 1);
        }
        if (avail > 0) {
            DWORD n = 0, room = (DWORD)(sizeof commands.bytes - commands.len);
            if (!ReadFile(stdin_handle, commands.bytes + commands.len, avail < room ? avail : room,
                          &n, NULL)) {
                input_open = false;
                TerminateProcess(h.process.hProcess, 1);
            }
            commands.len += n;
            if (!run_commands(&h, &commands)) {
                TerminateProcess(h.process.hProcess, 1);
                return give_up("bad command");
            }
        }
        if (WaitForSingleObject(h.process.hProcess, 10) == WAIT_OBJECT_0) break;
    }
    // The console may still be drawing what the program wrote last.
    for (i = 0; i < 10; i++) {
        Sleep(20);
        if (!copy_output(&h)) break;
    }
    GetExitCodeProcess(h.process.hProcess, &code);
    fprintf(stderr, "exit %lu\n", (unsigned long)code);
    fflush(stderr);
    // The console is not closed: ending this program breaks its pipes, which
    // ends it without the wait ClosePseudoConsole can make.
    ExitProcess(0);
}

#endif
