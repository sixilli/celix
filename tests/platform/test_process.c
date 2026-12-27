// Child processes: starting one, reading what it prints, how it ended.
// The child is tests/child.c, built alongside.
#include "platform/process.h"

#include "core/str.h"
#include "core/strbuf.h"
#include "platform/file.h"

#include "test.h"

#define CHILD S(TEST_CHILD_PATH)

typedef struct Run {
    Arena *a;
    StrBuf out;
    StrBuf err;
    Loop *loop;
    Process *process;
    i64 exit_code;
    int exits;
    int pieces;
    bool killed;
    bool kill_on_output; // for the test that kills from inside a callback
    bool failed;
} Run;

static void on_out(void *user, Str bytes) {
    Run *r = user;
    r->pieces++;
    if (strbuf_append(&r->out, bytes) != CX_OK) r->failed = true;
    if (r->kill_on_output && r->process) {
        process_kill(r->process);
        r->process = NULL;
    }
}

static void on_err(void *user, Str bytes) {
    Run *r = user;
    if (strbuf_append(&r->err, bytes) != CX_OK) r->failed = true;
}

static void on_exit(void *user, i64 exit_code, bool killed) {
    Run *r = user;
    r->exits++;
    r->exit_code = exit_code;
    r->killed = killed;
}

// Starts the child with the arguments given (after its own name).
static Status start(Run *r, Loop *loop, Arena *a, Str cwd, const Str *args, isize count, Err *err) {
    Str all[8];
    ProcessOptions o = {0};
    isize i;
    *r = (Run){0};
    r->a = a;
    r->loop = loop;
    strbuf_init(&r->out, a);
    strbuf_init(&r->err, a);
    all[0] = CHILD;
    for (i = 0; i < count && i < 7; i++) all[i + 1] = args[i];
    o.args = all;
    o.arg_count = count + 1;
    o.cwd = cwd;
    o.on_stdout = on_out;
    o.on_stderr = on_err;
    o.on_exit = on_exit;
    o.user = r;
    return process_spawn(loop, a, &o, &r->process, err);
}

// Runs the child to its end. True if it started and ended once.
static bool run(Run *r, Loop *loop, Arena *a, const Str *args, isize count) {
    Err err = {0};
    if (start(r, loop, a, (Str){0}, args, count, &err) != CX_OK) {
        fprintf(stderr, "  %s\n", err.msg);
        return false;
    }
    return loop_run(loop) == CX_OK && r->exits == 1 && !r->failed;
}

// Lets the loop run for about `ms`, whatever else it is waiting for.
static void wait_ms(Loop *loop, u64 ms) {
    TestTimeout limit;
    CHECK(test_timeout_start(&limit, loop, ms));
    CHECK(loop_run(loop) == CX_OK);
    test_timeout_cancel(&limit);
}

// What it printed, with line endings as "\n" whatever the system's are.
static bool printed(const StrBuf *buf, const char *want) {
    char clean[512];
    usize n = 0;
    isize i;
    for (i = 0; i < buf->len && n + 1 < sizeof clean; i++) {
        if (buf->ptr[i] != '\r') clean[n++] = (char)buf->ptr[i];
    }
    clean[n] = 0;
    if (strcmp(clean, want) != 0) fprintf(stderr, "  printed \"%s\"\n", clean);
    return strcmp(clean, want) == 0;
}

void test_process(void) {
    static Run r, second;
    Arena perm, a;
    Loop *loop = NULL;
    Err err = {0};
    Status cleanup;

    CHECK(arena_init(&perm, MB(16)) == CX_OK && arena_init(&a, MB(64)) == CX_OK);
    CHECK(loop_create(&perm, &loop, &err) == CX_OK);
    if (!loop) return;

    // Output, in order, and the exit code after all of it.
    {
        Str args[] = {S_INIT("lines"), S_INIT("3")};
        CHECK(run(&r, loop, &a, args, 2));
        CHECK(printed(&r.out, "line 1 of 3\nline 2 of 3\nline 3 of 3\n"));
        CHECK(r.exit_code == 0 && !r.killed && r.err.len == 0);
        CHECK(process_live_count(loop) == 0);
    }
    // More than fits in one read: nothing lost, nothing out of order.
    {
        Str args[] = {S_INIT("lines"), S_INIT("20000")};
        isize i, lines = 0;
        CHECK(run(&r, loop, &a, args, 2));
        for (i = 0; i < r.out.len; i++) lines += r.out.ptr[i] == '\n';
        CHECK(lines == 20000 && r.pieces > 1);
        CHECK(r.out.len > 24 && memcmp(r.out.ptr, "line 1 of 20000", 15) == 0);
        CHECK(memcmp(r.out.ptr + r.out.len - 21, "line 20000 of 20000", 19) == 0 ||
              memcmp(r.out.ptr + r.out.len - 20, "line 20000 of 20000", 19) == 0);
        arena_reset(&a);
    }
    // The two streams are kept apart.
    {
        Str args[] = {S_INIT("both"), S_INIT("hello")};
        CHECK(run(&r, loop, &a, args, 2));
        CHECK(printed(&r.out, "hello") && printed(&r.err, "hello"));
    }
    // The exit code, and nothing printed.
    {
        Str args[] = {S_INIT("exit"), S_INIT("7")};
        CHECK(run(&r, loop, &a, args, 2) && r.exit_code == 7 && !r.killed && r.out.len == 0);
    }
    // Arguments arrive as given: spaces, quotes and what a shell would
    // act on are just characters.
    {
        Str args[] = {S_INIT("args"),     S_INIT("two words"), S_INIT("a\"quote"),
                      S_INIT("$HOME %PATH% *"), S_INIT(""),    S_INIT("back\\slash\\")};
        CHECK(run(&r, loop, &a, args, 6));
        CHECK(printed(&r.out,
                      "[two words]\n[a\"quote]\n[$HOME %PATH% *]\n[]\n[back\\slash\\]\n"));
    }
    // Verbatim: on Windows the line is the child's to split, so quotes in
    // it group words; elsewhere arguments are a list and quotes characters.
    {
        Str all[] = {CHILD, S_INIT("args"), S_INIT("\"two words\" x")};
        ProcessOptions o = {0};
        r = (Run){0};
        strbuf_init(&r.out, &a);
        strbuf_init(&r.err, &a);
        o.args = all;
        o.arg_count = 3;
        o.verbatim = true;
        o.on_stdout = on_out;
        o.on_exit = on_exit;
        o.user = &r;
        CHECK(process_spawn(loop, &a, &o, &r.process, &err) == CX_OK);
        CHECK(loop_run(loop) == CX_OK && r.exits == 1 && r.exit_code == 0);
#ifdef _WIN32
        CHECK(printed(&r.out, "[two words]\n[x]\n"));
#else
        CHECK(printed(&r.out, "[\"two words\" x]\n"));
#endif
    }
    // It has no input to read.
    {
        Str args[] = {S_INIT("stdin")};
        CHECK(run(&r, loop, &a, args, 1) && printed(&r.out, "closed\n"));
    }
    // It runs in the directory asked for.
    {
        Str args[] = {S_INIT("cat"), S_INIT("celix_process_probe.txt")};
        Status made = dir_create(&a, S("celix_process_dir"));
        CHECK(made == CX_OK || made == CX_ERR_EXISTS);
        CHECK(test_write_file(&a, S("celix_process_dir/celix_process_probe.txt"), S("found\n")));
        CHECK(start(&r, loop, &a, S("celix_process_dir"), args, 2, &err) == CX_OK);
        CHECK(loop_run(loop) == CX_OK && r.exits == 1 && printed(&r.out, "found\n"));
        CHECK(run(&r, loop, &a, args, 2) && r.exit_code == 3); // not found from here
        cleanup = file_remove(&a, S("celix_process_dir/celix_process_probe.txt"));
        CHECK(cleanup == CX_OK);
        cleanup = dir_remove(&a, S("celix_process_dir"));
        CHECK(cleanup == CX_OK);
    }

    // A program that is not there: an error, and no callback ever.
    {
        Str args[] = {S_INIT("celix_no_such_program_zqx")};
        ProcessOptions o = {0};
        usize used = a.used;
        r = (Run){0};
        o.args = args;
        o.arg_count = 1;
        o.on_exit = on_exit;
        o.user = &r;
        CHECK(process_spawn(loop, &a, &o, &r.process, &err) == CX_ERR_NOT_FOUND);
        CHECK(r.process == NULL && strstr(err.msg, "celix_no_such_program_zqx") != NULL);
        CHECK(a.used == used);
        CHECK(loop_run(loop) == CX_OK && r.exits == 0 && process_live_count(loop) == 0);
        o.arg_count = 0;
        CHECK(process_spawn(loop, &a, &o, NULL, &err) == CX_ERR_INVALID_ARG);
    }

    // Killing one that would run for a minute: it ends at once, and is
    // reported as killed. Two at a time, to see they are kept apart.
    {
        Str hang[] = {S_INIT("hang")};
        Str lines[] = {S_INIT("lines"), S_INIT("2")};
        CHECK(start(&r, loop, &a, (Str){0}, hang, 1, &err) == CX_OK);
        r.kill_on_output = true; // as soon as it says "started"
        CHECK(start(&second, loop, &a, (Str){0}, lines, 2, &err) == CX_OK);
        CHECK(process_live_count(loop) == 2);
        CHECK(loop_run(loop) == CX_OK);
        CHECK(r.exits == 1 && r.killed && printed(&r.out, "started\n"));
        CHECK(second.exits == 1 && !second.killed && second.exit_code == 0);
        CHECK(printed(&second.out, "line 1 of 2\nline 2 of 2\n"));
        CHECK(process_live_count(loop) == 0);
    }
    // Killed before the loop has turned at all, and killed twice.
    {
        Str hang[] = {S_INIT("hang")};
        CHECK(start(&r, loop, &a, (Str){0}, hang, 1, &err) == CX_OK);
        process_kill(r.process);
        process_kill(r.process);
        CHECK(loop_run(loop) == CX_OK && r.exits == 1 && r.killed && r.out.len == 0);
    }
    // A program that is given input: what is written reaches it, in order,
    // and closing the input is the end of it.
    {
        Str args[] = {S_INIT("copy")};
        ProcessOptions o = {0};
        Str all[2];
        u8 *big;
        isize big_len = (isize)MB(2), i;
        bool same = true;

        r = (Run){0};
        r.a = &a;
        strbuf_init(&r.out, &a);
        strbuf_init(&r.err, &a);
        all[0] = CHILD;
        all[1] = args[0];
        o.args = all;
        o.arg_count = 2;
        o.with_input = true;
        o.on_stdout = on_out;
        o.on_stderr = on_err;
        o.on_exit = on_exit;
        o.user = &r;
        CHECK(process_spawn(loop, &a, &o, &r.process, &err) == CX_OK);
        CHECK(process_write(r.process, S("hello\n")) == CX_OK);
        CHECK(process_write(r.process, S("")) == CX_OK);
        CHECK(process_write(r.process, S("world\n")) == CX_OK);
        // More than a pipe holds, so that it has to go in pieces as the
        // program reads; and bytes of every value, to see none is changed.
        big = arena_push(&a, (usize)big_len, 1);
        CHECK(big != NULL);
        for (i = 0; big && i < big_len; i++) big[i] = (u8)(i * 31 + i / 251);
        CHECK(big && process_write(r.process, (Str){big, big_len}) == CX_OK);
        CHECK(process_write(r.process, S("\nlast\n")) == CX_OK);
        process_close_input(r.process);
        process_close_input(r.process); // harmless twice
        CHECK(process_write(r.process, S("too late")) == CX_ERR_IO);
        CHECK(loop_run(loop) == CX_OK);
        CHECK(r.exits == 1 && r.exit_code == 0 && !r.failed);
        CHECK(r.out.len == 12 + big_len + 6 + 5);
        CHECK(r.out.len > 12 && memcmp(r.out.ptr, "hello\nworld\n", 12) == 0);
        for (i = 0; big && i < big_len && r.out.len >= 12 + big_len; i++) {
            same = same && r.out.ptr[12 + i] == big[i];
        }
        CHECK(same);
        CHECK(r.out.len >= 11 && memcmp(r.out.ptr + r.out.len - 11, "\nlast\n<end>", 11) == 0);
        CHECK(process_live_count(loop) == 0);
        arena_reset(&a);
    }
    // One that ends without reading its input, and one that is killed
    // with input still waiting: neither is left unfinished.
    {
        Str exit3[] = {S_INIT("exit"), S_INIT("3")};
        Str hang[] = {S_INIT("hang")};
        ProcessOptions o = {0};
        Str all[3];
        const u8 *unread;
        r = (Run){0};
        all[0] = CHILD;
        all[1] = exit3[0];
        all[2] = exit3[1];
        o.args = all;
        o.arg_count = 3;
        o.with_input = true;
        o.on_exit = on_exit;
        o.user = &r;
        CHECK(process_spawn(loop, &a, &o, &r.process, &err) == CX_OK);
        CHECK(process_write(r.process, S("nobody reads this\n")) == CX_OK);
        // And more than a pipe holds, so that some of it is still to be
        // written when the program has gone: that is a write that fails,
        // not the end of whoever was writing.
        unread = arena_push_zero(&a, MB(4), 1);
        CHECK(unread && process_write(r.process, (Str){unread, (isize)MB(4)}) == CX_OK);
        CHECK(loop_run(loop) == CX_OK && r.exits == 1 && r.exit_code == 3);
        CHECK(process_live_count(loop) == 0);

        r = (Run){0};
        all[1] = hang[0];
        o.arg_count = 2;
        CHECK(process_spawn(loop, &a, &o, &r.process, &err) == CX_OK);
        CHECK(process_write(r.process, S("nor this\n")) == CX_OK);
        process_kill(r.process);
        CHECK(process_write(r.process, S("x")) == CX_ERR_IO);
        CHECK(loop_run(loop) == CX_OK && r.exits == 1 && r.killed);
        CHECK(process_live_count(loop) == 0);
        // Started without input, there is none to write to.
        r = (Run){0};
        {
            Str lines[] = {S_INIT("lines"), S_INIT("1")};
            CHECK(start(&r, loop, &a, (Str){0}, lines, 2, &err) == CX_OK);
            CHECK(process_write(r.process, S("x")) == CX_ERR_IO);
            process_close_input(r.process);
            CHECK(loop_run(loop) == CX_OK && r.exits == 1);
        }
    }
#ifdef _WIN32
    // A batch file is run through the command interpreter. Arguments
    // reach it whole, spaces and all; one holding anything the
    // interpreter could act on is refused, since a batch file may have it
    // read again with the quotes off (this one does).
    {
        Str args[] = {S_INIT(".\\celix_process_test.cmd"), S_INIT("two words"), S_INIT("--plain=1,2;3"),
                      S_INIT("C:\\dir\\")};
        ProcessOptions o = {0};
        CHECK(test_write_file(&a, S("celix_process_test.cmd"),
                              S("@echo off\r\necho [%~1] [%~2] [%~3]\r\n")));
        r = (Run){0};
        r.a = &a;
        strbuf_init(&r.out, &a);
        strbuf_init(&r.err, &a);
        o.args = args;
        o.arg_count = 4;
        o.on_stdout = on_out;
        o.on_stderr = on_err;
        o.on_exit = on_exit;
        o.user = &r;
        CHECK(process_spawn(loop, &a, &o, &r.process, &err) == CX_OK);
        CHECK(loop_run(loop) == CX_OK && r.exits == 1 && r.exit_code == 0);
        if (r.exit_code != 0) {
            fprintf(stderr, "  exit %d: %.*s\n", (int)r.exit_code, (int)r.err.len, (const char *)r.err.ptr);
        }
        CHECK(printed(&r.out, "[two words] [--plain=1,2;3] [C:\\dir\\\\]\n"));
        // A percent sign would be read as the start of a variable, a
        // quote would end the quoting, a line break would end the line.
        {
            static const char *const BAD[] = {"%PATH%",  "say \"hi\"", "one\ntwo", "one\rtwo",
                                              "a&b",     "a|b",        "a<b",      "a>b",
                                              "a^b",     "x & calc"};
            usize b;
            for (b = 0; b < ARRAY_COUNT(BAD); b++) {
                args[1] = str_from_cstr(BAD[b]);
                r = (Run){0};
                CHECK(process_spawn(loop, &a, &o, &r.process, &err) == CX_ERR_INVALID_ARG);
                CHECK(r.process == NULL && strstr(err.msg, "batch file") != NULL);
            }
            CHECK(loop_run(loop) == CX_OK && r.exits == 0 && process_live_count(loop) == 0);
        }
        cleanup = file_remove(&a, S("celix_process_test.cmd"));
        CHECK(cleanup == CX_OK);
    }
#endif

    // Killing a program ends what it started too. Here the child starts a
    // shell, which starts a program that keeps writing a number to a
    // file: once the child is killed, the number must stop changing.
    {
        Str beat = S("celix_process_beat.txt");
        Str args[] = {S_INIT("tree"), CHILD, beat};
        Str first = {0}, later = {0}, last = {0};
        int tries;
        cleanup = file_remove(&a, beat);
        CHECK(cleanup == CX_OK || cleanup == CX_ERR_NOT_FOUND);
        CHECK(start(&r, loop, &a, (Str){0}, args, 3, &err) == CX_OK);
        // Until the program two levels down is seen to be alive.
        for (tries = 0; tries < 500 && first.len == 0; tries++) {
            TestTimeout pause;
            if (!test_timeout_start(&pause, loop, 10)) break;
            while (!pause.expired) loop_turn(loop);
            test_timeout_cancel(&pause);
            if (!test_read_file(&a, beat, &first)) first = (Str){0};
        }
        CHECK(first.len > 0 && r.exits == 0);
        process_kill(r.process);
        wait_ms(loop, 300); // anything still alive would write again in this time
        CHECK(r.exits == 1 && r.killed && process_live_count(loop) == 0);
        CHECK(test_read_file(&a, beat, &later));
        wait_ms(loop, 300);
        CHECK(test_read_file(&a, beat, &last));
        CHECK(later.len > 0 && str_eq(later, last));
        cleanup = file_remove(&a, beat);
        CHECK(cleanup == CX_OK);
        arena_reset(&a);
    }

    // Destroying the loop ends whatever is still running, and makes no
    // further calls.
    {
        Str hang[] = {S_INIT("hang")};
        CHECK(start(&r, loop, &a, (Str){0}, hang, 1, &err) == CX_OK);
        loop_destroy(loop);
        CHECK(r.exits == 0);
    }
    arena_destroy(&a);
    arena_destroy(&perm);
}
