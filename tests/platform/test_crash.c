// Dying well: a program that dies on purpose (tests/crash_child.c) through
// the editor's handlers, and what it leaves behind: the bytes that put the
// terminal back, the recovery file, the crash log, its children ended, and
// how it ended.
#include "platform/crash.h"

#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/recovery.h"
#include "platform/file.h"
#include "platform/process.h"

#include "test.h"

typedef struct Death {
    StrBuf out;
    i64 exit_code;
    bool killed;
    int exits;
    bool lost; // some of what it printed could not be kept
} Death;

static void on_out(void *user, Str bytes) {
    Death *d = user;
    if (strbuf_append(&d->out, bytes) != CX_OK) d->lost = true;
}

static void on_exit(void *user, i64 exit_code, bool killed) {
    Death *d = user;
    d->exits++;
    d->exit_code = exit_code;
    d->killed = killed;
}

// Runs the child in `mode` with a directory of its own, `*out_dir`, holding
// the notes it opens, until it dies or 20 s have gone.
static void die(Loop *loop, Arena *a, const char *mode, Death *d, Str *out_dir) {
    Str args[] = {S_INIT(TEST_CRASH_CHILD_PATH), {0}, {0}};
    ProcessOptions o = {0};
    TestTimeout limit;
    Str notes;
    Err err = {0};

    *d = (Death){0};
    strbuf_init(&d->out, a);
    args[1] = str_from_cstr(mode);
    CHECK(path_join(a, S("celix_crash_test"), args[1], out_dir) == CX_OK);
    CHECK(test_remove_all(a, *out_dir));
    CHECK(dir_create_all(a, *out_dir) == CX_OK);
    CHECK(path_join(a, *out_dir, S("notes.txt"), &notes) == CX_OK);
    CHECK(test_write_file(a, notes, S("saved text\n")));
    args[2] = *out_dir;
    o.args = args;
    o.arg_count = 3;
    o.on_stdout = on_out;
    o.on_exit = on_exit;
    o.user = d;
    CHECK(process_spawn(loop, a, &o, NULL, &err) == CX_OK);
    CHECK(test_timeout_start(&limit, loop, 20000));
    while (d->exits == 0 && !limit.expired) loop_turn(loop);
    test_timeout_cancel(&limit);
    CHECK(d->exits == 1 && !d->lost);
}

// True if the file `name` in `dir` holds `want` somewhere.
static bool file_has(Arena *a, Str dir, const char *name, const char *want) {
    Str path, text;
    if (path_join(a, dir, str_from_cstr(name), &path) != CX_OK) return false;
    if (!test_read_file(a, path, &text)) return false;
    return str_find(text, str_from_cstr(want)) >= 0;
}

// Lets the loop run for about `ms`.
static void wait_ms(Loop *loop, u64 ms) {
    TestTimeout limit;
    CHECK(test_timeout_start(&limit, loop, ms));
    CHECK(loop_run(loop) == CX_OK);
    test_timeout_cancel(&limit);
}

void test_crash(void) {
    Arena perm, a;
    Loop *loop = NULL;
    Err err = {0};
    Death d;
    Str dir, notes, recovery;

    CHECK(arena_init(&perm, MB(16)) == CX_OK && arena_init(&a, MB(64)) == CX_OK);
    CHECK(loop_create(&perm, &loop, &err) == CX_OK);

    // A failed assertion: the terminal is put back, the modified buffer is
    // written beside its file, which is left alone, and the program aborts.
    die(loop, &a, "assert", &d, &dir);
#ifdef _WIN32
    CHECK(d.exit_code == 3); // what abort() ends with
#else
    CHECK(d.killed);
#endif
    CHECK(str_eq(strbuf_str(&d.out), S("<restored>")));
    CHECK(path_join(&a, dir, S("notes.txt"), &notes) == CX_OK);
    CHECK(test_file_is(&a, notes, S("saved text\n")));
    CHECK(path_join(&a, dir, S("notes.txt" RECOVERY_SUFFIX), &recovery) == CX_OK);
    CHECK(test_file_is(&a, recovery, S("unsaved saved text\n")));
    CHECK(file_has(&a, dir, "editor.log", "assertion failed: deliberately"));
    CHECK(file_has(&a, dir, "editor.log", "the unsaved changes of"));
    CHECK(file_has(&a, dir, "crash.log", "ERROR ended by"));

    // A crash: the terminal is put back and the crash logged; no recovery
    // file is written (platform/crash.h says why); the child it had started
    // is ended with it.
    die(loop, &a, "crash", &d, &dir);
#ifdef _WIN32
    CHECK(d.exit_code == 0xC0000005);
    CHECK(file_has(&a, dir, "crash.log", "ERROR crashed: exception 0xC0000005"));
#else
    CHECK(d.killed);
    CHECK(file_has(&a, dir, "crash.log", "ERROR ended by signal 11 (SIGSEGV)"));
#endif
    CHECK(str_eq(strbuf_str(&d.out), S("<restored>")));
    CHECK(path_join(&a, dir, S("notes.txt" RECOVERY_SUFFIX), &recovery) == CX_OK);
    CHECK(!file_exists(&a, recovery));
    {
        Str beat, later = {0}, last = {0};
        CHECK(path_join(&a, dir, S("beat"), &beat) == CX_OK);
        wait_ms(loop, 300); // anything still alive would write again in this time
        CHECK(test_read_file(&a, beat, &later));
        wait_ms(loop, 300);
        CHECK(test_read_file(&a, beat, &last));
        CHECK(later.len > 0 && str_eq(later, last));
    }

#ifndef _WIN32
    // A request to end: an orderly end through the loop, with the recovery
    // file written and the status a shell gives a program SIGTERM ended.
    die(loop, &a, "term", &d, &dir);
    CHECK(!d.killed && d.exit_code == 128 + 15);
    CHECK(d.out.len == 0);
    CHECK(path_join(&a, dir, S("notes.txt" RECOVERY_SUFFIX), &recovery) == CX_OK);
    CHECK(test_file_is(&a, recovery, S("unsaved saved text\n")));
    CHECK(path_join(&a, dir, S("notes.txt"), &notes) == CX_OK);
    CHECK(test_file_is(&a, notes, S("saved text\n")));

    // The same request after the loop is gone and before the terminal has
    // been put back: the crash handler answers, and the terminal is put back.
    die(loop, &a, "gap", &d, &dir);
    CHECK(d.killed);
    CHECK(str_eq(strbuf_str(&d.out), S("<restored>")));
#endif

    CHECK(test_remove_all(&a, S("celix_crash_test")));
    loop_destroy(loop);
    arena_destroy(&a);
    arena_destroy(&perm);
}
