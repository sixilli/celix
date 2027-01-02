// The built editor in a real terminal: celix run by tests/pty_host.c in a
// pseudo-terminal, typed at, resized and closed, with what it wrote read
// back. What only a terminal can show: the terminal's settings put back,
// the modes switched on and off, a resize taken up, a paste taken as one
// edit, and the ways a session ends from outside (SIGTERM, the terminal
// going away) leaving recovery files.
//
// On Windows the terminal is a pseudo-console, whose output is its own
// rendering of the screen, sent as differences from what it last sent:
// there the text drawn, the exit status and the files left behind are
// checked, not the bytes, and text is waited for only where nothing like it
// was on screen before. The terminal's settings, the bytes of the first and
// last frames, where a resize draws, SIGTERM and input ending without a
// hangup are POSIX's alone; on Windows the terminal going away is the
// console closed, which the editor hears as SIGHUP.
//
// Each session runs in a directory of its own under the build directory,
// which is also its home, configuration, data and state directory. Every
// wait has a time limit generous enough for ThreadSanitizer; a session that
// misses one is killed and the rest of it skipped.
#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/file_load.h"
#include "editor/recovery.h"
#include "platform/file.h"
#include "platform/os.h"
#include "platform/process.h"

#include "test.h"

#define CSI "\x1b["

// A wait for the editor to draw something, or to end.
#define PTY_WAIT_MS 60000
// What the host ends with where the system has no pseudo-terminal.
#define PTY_NONE 77

typedef struct Pty {
    Loop *loop;
    Arena *a;
    Process *process;
    StrBuf out;    // what the editor wrote to the terminal
    StrBuf report; // what the host said on its standard error
    isize since;   // where in `out` the next wait looks from
    Str want;      // what the wait under way looks for
    Str dir;
    bool ended;
    bool killed;
    bool lost; // some of what was written could not be kept
    i64 exit_code;
} Pty;

static void on_out(void *user, Str bytes) {
    Pty *p = user;
    if (strbuf_append(&p->out, bytes) != CX_OK) p->lost = true;
    if (p->want.len > 0 &&
        str_find((Str){p->out.ptr + p->since, p->out.len - p->since}, p->want) >= 0) {
        loop_stop(p->loop);
    }
}

static void on_err(void *user, Str bytes) {
    Pty *p = user;
    if (strbuf_append(&p->report, bytes) != CX_OK) p->lost = true;
}

static void on_exit(void *user, i64 exit_code, bool killed) {
    Pty *p = user;
    p->ended = true;
    p->killed = killed;
    p->exit_code = exit_code;
    loop_stop(p->loop);
}

// Runs the loop until `want` has been written since the last wait, the host
// has ended, or PTY_WAIT_MS has gone; true in the first case, and the next
// wait looks from after it. An empty `want` waits for the end.
static bool pty_wait(Pty *p, Str want) {
    TestTimeout limit;
    isize at = -1;
    p->want = want;
    CHECK(test_timeout_start(&limit, p->loop, PTY_WAIT_MS));
    for (;;) {
        Str seen = {p->out.ptr + p->since, p->out.len - p->since};
        at = want.len > 0 ? str_find(seen, want) : -1;
        if (at >= 0 || p->ended || limit.expired) break;
        loop_turn(p->loop);
    }
    test_timeout_cancel(&limit);
    p->want = (Str){0};
    if (at >= 0) {
        p->since += at + want.len;
        return true;
    }
    if (want.len > 0) {
        fprintf(stderr, "test_pty: %.*s: waited for \"%.*s\"%s\n", (int)p->dir.len, p->dir.ptr,
                (int)want.len, want.ptr, p->ended ? ", but the host ended" : " in vain");
    }
    return want.len == 0 && p->ended;
}

// Hands the host a command, or with `keys` given, types them.
static bool pty_send(Pty *p, const char *command, Str keys) {
    ArenaMark mark = arena_mark(p->a);
    StrBuf b;
    bool ok;
    strbuf_init(&b, p->a);
    ok = (keys.len > 0 ? strbuf_appendf(&b, "keys %lld\n", (long long)keys.len)
                       : strbuf_appendf(&b, "%s\n", command)) == CX_OK &&
         strbuf_append(&b, keys) == CX_OK && process_write(p->process, strbuf_str(&b)) == CX_OK;
    arena_rewind(mark);
    CHECK(ok);
    return ok;
}

// Waits for the session to end, if `ok`; otherwise, or if it does not end
// in time, kills it. True if it ended by itself with the host's report
// holding `want`.
static bool pty_end(Pty *p, bool ok, const char *want) {
    if (ok) ok = pty_wait(p, (Str){0});
    if (!p->ended) {
        process_kill(p->process);
        while (!p->ended) loop_turn(p->loop);
    }
    ok = ok && !p->killed && !p->lost && p->exit_code == 0 &&
         str_find(strbuf_str(&p->report), str_from_cstr(want)) >= 0;
    if (!ok) {
        fprintf(stderr, "test_pty: %.*s: the host said \"%.*s\", wanted \"%s\"\n",
                (int)p->dir.len, p->dir.ptr, (int)p->report.len, p->report.ptr, want);
    }
    return ok;
}

// Starts the editor on `notes.txt`, which holds "saved text\n", in a
// directory `name` of its own, on a terminal of 80 by 24 (`controlling`:
// see pty_host.c's --no-ctty), and waits for that text to be drawn. False
// if it is not; where the system has no pseudo-terminal the host has then
// ended with PTY_NONE. With `plugin` given, the session's configuration
// directory has a plugins directory, holding that as its one entry file.
static bool pty_start(Pty *p, Loop *loop, Arena *a, const char *name, bool controlling,
                      const char *plugin) {
    Str args[7];
    isize n = 0;
    ProcessOptions o = {0};
    Str rel, notes;
    Err err = {0};
    bool ok;

    *p = (Pty){.loop = loop, .a = a};
    strbuf_init(&p->out, a);
    strbuf_init(&p->report, a);
    CHECK(path_join(a, S("celix_pty_test"), str_from_cstr(name), &rel) == CX_OK);
    CHECK(os_full_path(a, rel, &p->dir) == CX_OK);
    CHECK(test_remove_all(a, p->dir));
    CHECK(dir_create_all(a, p->dir) == CX_OK);
    CHECK(path_join(a, p->dir, S("notes.txt"), &notes) == CX_OK);
    CHECK(test_write_file(a, notes, S("saved text\n")));
    if (plugin) {
        Str plugins, file;
        CHECK(path_join(a, p->dir, S("celix/plugins"), &plugins) == CX_OK);
        CHECK(dir_create_all(a, plugins) == CX_OK);
        CHECK(path_join(a, plugins, S("pty.lua"), &file) == CX_OK);
        CHECK(test_write_file(a, file, str_from_cstr(plugin)));
    }
    args[n++] = S(TEST_PTY_HOST_PATH);
    if (!controlling) args[n++] = S("--no-ctty");
    args[n++] = p->dir;
    args[n++] = S("80");
    args[n++] = S("24");
    args[n++] = S(TEST_CELIX_PATH);
    args[n++] = S("notes.txt");
    o.args = args;
    o.arg_count = n;
    o.cwd = p->dir;
    o.with_input = true;
    o.on_stdout = on_out;
    o.on_stderr = on_err;
    o.on_exit = on_exit;
    o.user = p;
    if (process_spawn(loop, a, &o, &p->process, &err) != CX_OK) {
        fprintf(stderr, "test_pty: cannot start the host: %s\n", err.msg);
        CHECK(false);
        p->ended = true;
        return false;
    }
    ok = pty_wait(p, S("aved text")); // the cursor's cell, the first, is drawn apart
    CHECK(ok || (p->ended && p->exit_code == PTY_NONE));
    return ok;
}

// True if the file `name` in `p`'s directory holds exactly `want`.
static bool pty_file_is(const Pty *p, const char *name, Str want) {
    Str path;
    return path_join(p->a, p->dir, str_from_cstr(name), &path) == CX_OK &&
           test_file_is(p->a, path, want);
}

void test_pty(void) {
    Arena perm, a;
    Loop *loop = NULL;
    Err err = {0};
    Pty p;
    bool ok;

    CHECK(arena_init(&perm, MB(16)) == CX_OK && arena_init(&a, MB(64)) == CX_OK);
    CHECK(loop_create(&perm, &loop, &err) == CX_OK);

    // Start-up, a resize, and quitting. The first frame begins by switching
    // to the alternate screen and on the modes the editor uses; quitting
    // switches them off again and leaves the terminal's settings as they
    // were found.
    ok = pty_start(&p, loop, &a, "quit", true, NULL);
    if (!ok && p.ended && p.exit_code == PTY_NONE) {
        printf("pty tests skipped: %.*s", (int)p.report.len, p.report.ptr);
        goto done;
    }
#ifndef _WIN32
    CHECK(str_starts_with(strbuf_str(&p.out),
                          S(CSI "?1049h" CSI "?25l" CSI "?7l" CSI "0m" CSI "2J" CSI "?2004h" CSI
                                "?1004h")));
#endif
    // The status line, at the foot of the screen, moves to the new foot. The
    // pseudo-console repaints the screen itself on a resize, with line
    // breaks rather than places: there it is only seen not to upset the
    // session.
    ok = ok && pty_send(&p, "size 100 30", (Str){0});
#ifndef _WIN32
    ok = ok && pty_wait(&p, S(CSI "29;"));
#endif
    ok = ok && pty_send(&p, NULL, S(":q\r"));
    CHECK(pty_end(&p, ok, "exit 0\n"));
#ifndef _WIN32
    CHECK(str_find(strbuf_str(&p.report), S("modes kept\n")) >= 0);
    CHECK(str_ends_with(strbuf_str(&p.out), S(CSI "?1004l" CSI "?2004l" CSI "0m" CSI "0 q" CSI
                                                  "?7h" CSI "?25h" CSI "?1049l")));
#endif

    // A bracketed paste is text, not keys, and one edit: one undo takes all
    // of it away.
    ok = pty_start(&p, loop, &a, "paste", true, NULL);
    ok = ok && pty_send(&p, NULL, S(CSI "200~dd\nxx" CSI "201~:w\r")) &&
         pty_wait(&p, S("Wrote 16 bytes"));
    if (ok) {
        Str path, text = {0};
        CHECK(path_join(&a, p.dir, S("notes.txt"), &path) == CX_OK);
        CHECK(test_read_file(&a, path, &text) && str_find(text, S("dd\nxx")) >= 0);
    }
    ok = ok && pty_send(&p, NULL, S("u:w\r:q\r"));
    CHECK(pty_end(&p, ok, "exit 0\n"));
    CHECK(pty_file_is(&p, "notes.txt", S("saved text\n")));

#ifndef _WIN32
    // SIGTERM: the unsaved text goes to a recovery file, the file is left
    // alone, the terminal is put back, and the status is a shell's for a
    // program SIGTERM ended.
    ok = pty_start(&p, loop, &a, "term", true, NULL);
    ok = ok && pty_send(&p, NULL, S("iunsaved ")) && pty_wait(&p, S("unsaved")) &&
         pty_send(&p, "term", (Str){0});
    CHECK(pty_end(&p, ok, "exit 143\nmodes kept\n"));
    CHECK(pty_file_is(&p, "notes.txt" RECOVERY_SUFFIX, S("unsaved saved text\n")));
    CHECK(pty_file_is(&p, "notes.txt", S("saved text\n")));
#endif

    // The terminal goes away. On POSIX it is not the controlling terminal,
    // so no SIGHUP comes: its input ends, and that alone ends the session
    // as a hangup would. On Windows the console is closed.
#ifdef _WIN32
    ok = pty_start(&p, loop, &a, "hangup", true, NULL);
#else
    ok = pty_start(&p, loop, &a, "hangup", false, NULL);
#endif
    ok = ok && pty_send(&p, NULL, S("iunsaved ")) && pty_wait(&p, S("unsaved")) &&
         pty_send(&p, "hangup", (Str){0});
    CHECK(pty_end(&p, ok, "exit 129\n"));
    CHECK(pty_file_is(&p, "notes.txt" RECOVERY_SUFFIX, S("unsaved saved text\n")));
    CHECK(pty_file_is(&p, "notes.txt", S("saved text\n")));
    {
        Str log = {0};
#ifdef _WIN32
        CHECK(path_join(&a, p.dir, S("celix/log/celix.log"), &log) == CX_OK);
        CHECK(test_read_file(&a, log, &log));
        CHECK(str_find(log, S("ended by SIGHUP")) >= 0);
#else
        CHECK(path_join(&a, p.dir, S("celix/celix.log"), &log) == CX_OK);
        CHECK(test_read_file(&a, log, &log));
        CHECK(str_find(log, S("ended by the end of terminal input")) >= 0);
#endif
    }

    // A plugins directory beside the configuration: its entry file is read
    // once the session is up, and the plugin's key, which loads it, is
    // bound for keys typed before then.
    ok = pty_start(&p, loop, &a, "plugins", true,
                   "return { name = 'pty',\n"
                   "    keys = { { 'normal', 'space z z', 'pty_greet' } },\n"
                   "    setup = function()\n"
                   "        local cx = require('celix')\n"
                   "        cx.command('pty_greet', function() cx.notify('greeted by a plugin') end)\n"
                   "    end }\n");
    ok = ok && pty_send(&p, NULL, S(" zz")) && pty_wait(&p, S("greeted by a plugin")) &&
         pty_send(&p, NULL, S(":q\r"));
    CHECK(pty_end(&p, ok, "exit 0\n"));

    // --edit-config opens the default configuration file directly, even when
    // neither the file nor its directory exists yet, so saving creates it.
    {
        Str args[6], rel, cfg;
        ProcessOptions o = {0};
        p = (Pty){.loop = loop, .a = &a};
        strbuf_init(&p.out, &a);
        strbuf_init(&p.report, &a);
        CHECK(path_join(&a, S("celix_pty_test"), S("edit_config"), &rel) == CX_OK);
        CHECK(os_full_path(&a, rel, &p.dir) == CX_OK);
        CHECK(test_remove_all(&a, p.dir));
        CHECK(dir_create_all(&a, p.dir) == CX_OK);
        args[0] = S(TEST_PTY_HOST_PATH);
        args[1] = p.dir;
        args[2] = S("80");
        args[3] = S("24");
        args[4] = S(TEST_CELIX_PATH);
        args[5] = S("--edit-config");
        o.args = args;
        o.arg_count = 6;
        o.with_input = true;
        o.on_stdout = on_out;
        o.on_stderr = on_err;
        o.on_exit = on_exit;
        o.user = &p;
        CHECK(process_spawn(loop, &a, &o, &p.process, &err) == CX_OK);
        ok = pty_wait(&p, S("config.toml")) && pty_wait(&p, S("Install it now?")) &&
             pty_send(&p, NULL, S("n"));
        ok = ok && pty_send(&p, NULL, S("i[editor]\rscrolloff = 5")) &&
             pty_wait(&p, S("scrolloff = 5"));
        ok = ok && pty_send(&p, NULL, S("\x1b")) && pty_wait(&p, S("NOR"));
        ok = ok && pty_send(&p, NULL, S(":w!\r")) && pty_wait(&p, S("Wrote "));
        ok = ok && pty_send(&p, NULL, S(":q\r"));
        CHECK(pty_end(&p, ok, "exit 0\n"));
        CHECK(path_join(&a, p.dir, S("celix/config.toml"), &cfg) == CX_OK);
        {
            Str text = {0};
            CHECK(test_read_file(&a, cfg, &text));
            CHECK(str_find(text, S("scrolloff = 5")) >= 0);
        }
    }

    // A file large enough to load in the background: celix primes its head
    // synchronously before drawing the first screen, so the top of the file is
    // visible at once and no empty "loading 0%" placeholder frame is drawn first.
    {
        ArenaMark mark = arena_mark(&a);
        isize big_len = FILE_LOAD_BACKGROUND_BYTES + KB(64);
        u8 *big_buf = arena_push(&a, (usize)big_len, 1);
        Str args[6], rel, big_path;
        ProcessOptions o = {0};
        CHECK(big_buf != NULL);
        if (big_buf) {
            Str head = S("loaded_large_head\n");
            isize k;
            memset(big_buf, 'x', (usize)big_len);
            for (k = 79; k < big_len; k += 80) big_buf[k] = '\n';
            memcpy(big_buf, head.ptr, (usize)head.len);
            p = (Pty){.loop = loop, .a = &a};
            strbuf_init(&p.out, &a);
            strbuf_init(&p.report, &a);
            CHECK(path_join(&a, S("celix_pty_test"), S("large_file"), &rel) == CX_OK);
            CHECK(os_full_path(&a, rel, &p.dir) == CX_OK);
            CHECK(test_remove_all(&a, p.dir));
            CHECK(dir_create_all(&a, p.dir) == CX_OK);
            CHECK(path_join(&a, p.dir, S("large.txt"), &big_path) == CX_OK);
            CHECK(test_write_file(&a, big_path, (Str){big_buf, big_len}));
            args[0] = S(TEST_PTY_HOST_PATH);
            args[1] = p.dir;
            args[2] = S("80");
            args[3] = S("24");
            args[4] = S(TEST_CELIX_PATH);
            args[5] = S("large.txt");
            o.args = args;
            o.arg_count = 6;
            o.cwd = p.dir;
            o.with_input = true;
            o.on_stdout = on_out;
            o.on_stderr = on_err;
            o.on_exit = on_exit;
            o.user = &p;
            CHECK(process_spawn(loop, &a, &o, &p.process, &err) == CX_OK);
            ok = pty_wait(&p, S("oaded_large_head"));
            CHECK(ok);
            CHECK(str_find(strbuf_str(&p.out), S("loading 0%")) < 0);
#ifndef _WIN32
            CHECK(str_starts_with(strbuf_str(&p.out),
                                  S(CSI "?1049h" CSI "?25l" CSI "?7l" CSI "0m" CSI "2J" CSI
                                        "?2004h" CSI "?1004h")));
#endif
            ok = ok && pty_send(&p, NULL, S(":q\r"));
            CHECK(pty_end(&p, ok, "exit 0\n"));
        }
        arena_rewind(mark);
    }

    // On Windows ConPTY, conhost.exe can hold the last child's working
    // directory for a few milliseconds after pty_host exits.
    {
        bool removed = false;
        int attempt;
        for (attempt = 0; attempt < 20 && !removed; attempt++) {
            removed = test_remove_all(&a, S("celix_pty_test"));
            if (!removed) {
                TestTimeout pause;
                if (test_timeout_start(&pause, loop, 50)) {
                    while (!pause.expired) loop_turn(loop);
                    test_timeout_cancel(&pause);
                }
            }
        }
        CHECK(removed);
    }
done:
    loop_destroy(loop);
    arena_destroy(&a);
    arena_destroy(&perm);
}
