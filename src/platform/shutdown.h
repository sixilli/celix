// Requests from outside to end the program, delivered on the main thread
// through the event loop, so that it can end in order: write what must not
// be lost, end its children, put the terminal back.
//
//   POSIX    SIGTERM; SIGHUP (the terminal has gone); SIGINT, which only
//            another program sends (in raw mode Ctrl-C is a key).
//   Windows  the console window closing, Ctrl-Break, and Ctrl-C sent by
//            another program, as libuv passes them on (SIGHUP, SIGBREAK,
//            SIGINT). The system ends the process about five seconds after
//            the window closes, whatever it is doing; libuv holds the
//            system's notice until then so that the loop can act. The user
//            logging off and the system shutting down are not passed on to a
//            console program's loop: the crash handler puts the terminal back
//            and the process ends (platform/crash.h).
//
// Before the watch starts and after it stops, these end the program through
// the crash handler instead. Resizing the terminal is tty.h's.
#ifndef CELIX_PLATFORM_SHUTDOWN_H
#define CELIX_PLATFORM_SHUTDOWN_H

#include "base/base.h"
#include "mem/arena.h"
#include "platform/loop.h"

// Called on the main thread with the signal's number (for an exit status
// of 128 + the number, as shells report one) and its name.
typedef void (*ShutdownFn)(void *user, i32 signal, const char *name);

typedef struct ShutdownWatch ShutdownWatch;

// Starts watching. The watch does not keep loop_run going by itself.
MUST_CHECK Status shutdown_watch_start(Loop *l, Arena *perm, ShutdownFn fn, void *user,
                                       ShutdownWatch **out, Err *err);
// Stops it. The loop must still be alive; loop_destroy stops it as well.
void shutdown_watch_stop(ShutdownWatch *w);

#endif
