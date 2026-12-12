// A program that dies on purpose, for tests/platform/test_crash.c, through
// the editor's own handlers. Its first argument says how, its second is a
// directory the test made under the build directory:
//
//   assert DIR   an assertion fails on the main thread
//   crash DIR    a memory-access crash, with a child process running that
//                writes a growing number to DIR/beat
//   term DIR     it is sent SIGTERM, which the loop watches for (POSIX only)
//   gap DIR      it is sent SIGTERM after the loop has been destroyed and
//                before the terminal is put back (POSIX only)
//
// Before that it sets up what a session would: an editor whose buffer of
// DIR/notes.txt (which the test wrote) has "unsaved " typed at its start, its
// log in DIR/editor.log; the crash log DIR/crash.log; recovery files armed
// for a failed assertion. The terminal guard is armed as tty_raw_enter arms
// it, with a stand-in for the terminal's settings and the exit sequence
// "<restored>", so that the restore shows on standard output: there is no
// terminal, and putting the stand-in settings back on a standard input that
// is not one does nothing.
#include <signal.h>
#include <stdio.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif

#include "core/changeset.h"
#include "core/path.h"
#include "core/str.h"
#include "editor/editor.h"
#include "editor/recovery.h"
#include "platform/crash.h"
#include "platform/file.h"
#include "platform/loop.h"
#include "platform/os.h"
#include "platform/process.h"
#include "platform/shutdown.h"
#include "platform/tty_internal.h"

typedef struct Child {
    Arena perm;
    Arena scratch;
    Editor ed;
    Recovery recovery;
    Str dir;
    Loop *loop;
} Child;

// Fails the program, saying where: a set-up that cannot be done is no test.
static int give_up(const char *what) {
    fprintf(stderr, "crash_child: %s\n", what);
    return 2;
}

#ifndef _WIN32
static void on_shutdown(void *user, i32 signal, const char *name) {
    Child *c = user;
    isize written = 0;
    Status st = recovery_write_all(&c->ed, c->dir, &written);
    (void)name;
    c->ed.exit_code = st == CX_OK && written == 1 ? 128 + signal : 2;
    editor_log_flush(&c->ed);
    loop_stop(c->loop);
}

// The signal has not come in time: the exit status stays 0, which the test
// does not take for success.
static void on_too_long(void *user) {
    Child *c = user;
    loop_stop(c->loop);
}
#endif

static void on_beat_check(void *user) {
    Child *c = user;
    Str beat;
    if (path_join(&c->scratch, c->dir, S("beat"), &beat) == CX_OK &&
        file_exists(&c->scratch, beat)) {
        loop_stop(c->loop);
    }
}

int main(int argc, char **argv) {
    static Child c;
    TtyState stand_in = {0};
    Transaction t = {0};
    Err err = {0};
    Str mode, notes, crash_log;

    if (argc < 3) return give_up("usage: crash_child assert|crash|term DIR");
#ifndef _WIN32
    {
        // No core file: it would be of no use, may go where the system's
        // settings put it rather than under the build directory, and under
        // ThreadSanitizer, whose address space is vast, takes minutes. The
        // limit is one byte, not none: where the system pipes core files
        // to a program (WSL does), Linux ignores a limit of zero and takes
        // one to mean no core file; too small for a file anywhere else.
        struct rlimit none = {1, 1};
        if (setrlimit(RLIMIT_CORE, &none) != 0) return give_up("cannot turn off core files");
    }
#endif
    mode = str_from_cstr(argv[1]);
    c.dir = str_from_cstr(argv[2]);
    if (arena_init(&c.perm, MB(64)) != CX_OK || arena_init(&c.scratch, MB(64)) != CX_OK ||
        editor_init(&c.ed, &c.perm, &c.scratch, &err) != CX_OK) {
        return give_up("no editor");
    }
    c.ed.editorconfig = false;
    if (path_join(&c.perm, c.dir, S("editor.log"), &c.ed.log_path) != CX_OK ||
        path_join(&c.perm, c.dir, S("notes.txt"), &notes) != CX_OK ||
        path_join(&c.perm, c.dir, S("crash.log"), &crash_log) != CX_OK ||
        editor_open(&c.ed, notes, &err) != CX_OK) {
        return give_up("cannot open the notes");
    }
    if (changeset_insert(&c.scratch, &t.changes, S("unsaved ")) != CX_OK ||
        changeset_retain(&c.scratch, &t.changes, c.ed.doc->text.len) != CX_OK ||
        document_apply(c.ed.doc, &t) != CX_OK) {
        return give_up("cannot change the notes");
    }

    stand_in.saved = true;
    tty_guard_arm(&stand_in);
    if (tty_set_exit_sequence(S("<restored>")) != CX_OK ||
        crash_set_log(&c.perm, crash_log) != CX_OK) {
        return give_up("cannot arm the guard");
    }
    recovery_arm(&c.recovery, &c.ed, c.dir);

    if (str_eq(mode, S("assert"))) assert_fail_("deliberately", __FILE__, __LINE__);
    if (loop_create(&c.perm, &c.loop, &err) != CX_OK) return give_up("no loop");
    if (str_eq(mode, S("crash"))) {
        Str args[] = {S_INIT(TEST_CHILD_PATH), S_INIT("beat"), {0}};
        ProcessOptions o = {0};
        LoopTimer *check;
        if (path_join(&c.perm, c.dir, S("beat"), &args[2]) != CX_OK) return give_up("no beat path");
        o.args = args;
        o.arg_count = 3;
        if (process_spawn(c.loop, &c.scratch, &o, NULL, &err) != CX_OK ||
            loop_timer_start(c.loop, 20, 20, on_beat_check, &c, &check, &err) != CX_OK) {
            return give_up(err.msg);
        }
        // Until the child is seen writing; the test gives up after a while.
        if (loop_run(c.loop) != CX_OK) return give_up("the loop failed");
        os_crash_for_testing();
        return give_up("still alive after crashing");
    }
#ifndef _WIN32
    if (str_eq(mode, S("term"))) {
        ShutdownWatch *watch;
        LoopTimer *limit;
        // The watch does not keep the loop going: the time limit does.
        if (shutdown_watch_start(c.loop, &c.perm, on_shutdown, &c, &watch, &err) != CX_OK ||
            loop_timer_start(c.loop, 10000, 0, on_too_long, &c, &limit, &err) != CX_OK) {
            return give_up(err.msg);
        }
        if (raise(SIGTERM) != 0) return give_up("cannot raise SIGTERM");
        if (loop_run(c.loop) != CX_OK) return give_up("the loop failed");
        shutdown_watch_stop(watch);
        loop_destroy(c.loop);
        recovery_disarm(&c.recovery);
        tty_raw_leave(&stand_in);
        return c.ed.exit_code;
    }
    if (str_eq(mode, S("gap"))) {
        ShutdownWatch *watch;
        // The signal comes after the watch has gone and the loop with it,
        // before the terminal is put back: the crash handler's to answer.
        if (shutdown_watch_start(c.loop, &c.perm, on_shutdown, &c, &watch, &err) != CX_OK) {
            return give_up(err.msg);
        }
        shutdown_watch_stop(watch);
        loop_destroy(c.loop);
        if (raise(SIGTERM) != 0) return give_up("cannot raise SIGTERM");
        return give_up("still alive after SIGTERM");
    }
#endif
    return give_up("unknown mode");
}
