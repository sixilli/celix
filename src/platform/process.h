// Process: running another program and reading what it prints, without
// waiting for it.
//
// The program is started with an argument list, never through a shell.
// Its output arrives in pieces, as it is produced, in calls on the main
// thread; a piece ends wherever the system happened to cut it, not at a
// line break. When the program has ended and everything it printed has
// been delivered, `on_exit` is called, once, and the Process pointer is
// dead.
//
// The program gets no input, its standard input being closed, unless
// input is asked for: then what process_write is given is sent to it, in
// order, as fast as it will take it.
#ifndef CELIX_PLATFORM_PROCESS_H
#define CELIX_PLATFORM_PROCESS_H

#include "base/base.h"
#include "mem/arena.h"
#include "platform/loop.h"

typedef struct Process Process;

typedef void (*ProcessOutputFn)(void *user, Str bytes);
// `exit_code` is what the program returned; `killed` is true if it ended
// because process_kill was called, or by a signal, and the code then
// means nothing.
typedef void (*ProcessExitFn)(void *user, i64 exit_code, bool killed);

typedef struct ProcessOptions {
    // The program and its arguments. args[0] is the program: a path, or a
    // bare name to be found on PATH. On Windows a .cmd or .bat file is run
    // through the command interpreter, as it must be; an argument that
    // cannot be passed to one safely (it holds one of " % & | < > ^ or a
    // line break) makes the spawn fail rather than risk it being read as
    // a command.
    const Str *args;
    isize arg_count;
    Str cwd; // the directory to run it in; empty for the editor's own
    bool with_input; // give it a standard input that process_write feeds
    // On Windows, where a program is handed one command line and splits it
    // itself, the arguments are joined by spaces exactly as they are, with
    // no quoting: for a shell, which reads the rest of the line as its own
    // command (`cmd /C dir "C:\x y"`). No effect elsewhere, where arguments
    // arrive as a list. A batch file is always run so, as said above.
    bool verbatim;
    // Any of these may be NULL. Output nobody asks for is thrown away.
    ProcessOutputFn on_stdout;
    ProcessOutputFn on_stderr;
    ProcessExitFn on_exit;
    void *user;
} ProcessOptions;

// Starts the program. Nothing of `options` is kept but the callbacks and
// `user`, which must stay valid until `on_exit` has run. Uses `scratch`
// and leaves it as it found it. CX_ERR_NOT_FOUND if there is no such
// program; on any failure no callback is made.
MUST_CHECK Status process_spawn(Loop *l, Arena *scratch, const ProcessOptions *options,
                                Process **out, Err *err);

// Sends bytes to the program's standard input. They are copied and queued;
// the call does not wait for the program to read them. CX_ERR_IO if the
// program was not started with input, has ended, or has had its input
// closed (by process_close_input, or by closing it itself).
MUST_CHECK Status process_write(Process *p, Str bytes);

// Closes the program's standard input once everything written has been
// sent: the program then reads the end of its input. Harmless to call
// twice, or on a program started without input.
void process_close_input(Process *p);

// Ends the program now, and with it every program it has started, and
// those they started (unless one has deliberately cut itself loose, as a
// daemon does). No more output is delivered; `on_exit` still runs, with
// `killed` true. Harmless on a program that has already ended but whose
// `on_exit` has not yet run.
void process_kill(Process *p);

// Ends the program now and makes no further call of any kind: for an
// owner that is going away, or has lost interest. The Process pointer is
// dead at once.
void process_abandon(Process *p);

// Processes started whose `on_exit` has not yet run, for leak checks.
isize process_live_count(const Loop *l);

#endif
