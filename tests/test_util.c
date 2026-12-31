// Helpers shared by several test files. Declared in test.h.
#include <string.h>

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"
#include "platform/process.h"
#include "port/clock.h"
#include "syntax/language.h"

#include "test.h"

bool test_watch_dir(Arena *a, const char *name, Str *out) {
    ArenaMark mark = arena_mark(a);
    Str base;
    *out = str_from_cstr(name);
    if (os_env_get(a, S("CELIX_TEST_WATCH_DIR"), &base) != CX_OK || base.len == 0) {
        arena_rewind(mark);
        return dir_create_all(a, *out) == CX_OK;
    }
    return path_join(a, base, *out, out) == CX_OK && dir_create_all(a, *out) == CX_OK;
}

void test_watch_settle(Loop *loop) {
    TestTimeout timeout;
    if (!test_timeout_start(&timeout, loop, 250)) return;
    while (!timeout.expired) loop_turn(loop);
    test_timeout_cancel(&timeout);
}

bool test_read_file(Arena *a, Str path, Str *out) {
    Err err = {0};
    return file_read_all(a, path, (isize)MB(1), out, &err) == CX_OK;
}

// Writes `content` to `path` until the file's modification time is later
// than `than`, or once if `than` is NULL. False if a write fails or five
// seconds pass.
static bool write_later(Arena *a, Str path, Str content, const FileStat *than) {
    u64 start = clock_now_ns();
    while (clock_now_ns() - start < 5000000000ULL) {
        File f = {0};
        FileStat now;
        Err err = {0};
        bool ok = file_open(a, path, FILE_CREATE, &f, &err) == CX_OK &&
                  file_write(&f, content) == CX_OK;
        file_close(&f);
        if (!ok) return false;
        if (!than) return true;
        if (file_stat(a, path, &now) != CX_OK) return false;
        if (now.mtime_ns > than->mtime_ns) return true;
    }
    return false;
}

bool test_write_file(Arena *a, Str path, Str content) {
    FileStat before;
    return write_later(a, path, content, file_stat(a, path, &before) == CX_OK ? &before : NULL);
}

bool test_write_file_after(Arena *a, Str path, Str content, Str after) {
    FileStat before;
    return file_stat(a, after, &before) == CX_OK && write_later(a, path, content, &before);
}

void test_remove_file(Arena *a, Str path) {
    if (file_remove(a, path) != CX_OK) return; // see test.h: no matter
}

static void timeout_fired(void *user) {
    TestTimeout *t = user;
    t->expired = true;
    loop_stop(t->loop);
}

bool test_timeout_start(TestTimeout *t, Loop *loop, u64 ms) {
    Err err = {0};
    *t = (TestTimeout){.loop = loop};
    return loop_timer_start(loop, ms, 0, timeout_fired, t, &t->timer, &err) == CX_OK;
}

void test_timeout_cancel(TestTimeout *t) {
    if (t->timer) loop_timer_cancel(t->timer);
}

bool test_rope_is(Arena *scratch, Rope r, Str expected) {
    ArenaMark mark = arena_mark(scratch);
    Str flat;
    bool ok = rope_to_str(scratch, r, &flat) == CX_OK && str_eq(flat, expected);
    arena_rewind(mark);
    return ok;
}

bool test_file_is(Arena *scratch, Str path, Str want) {
    ArenaMark mark = arena_mark(scratch);
    Str content;
    bool ok = test_read_file(scratch, path, &content) && str_eq(content, want);
    arena_rewind(mark);
    return ok;
}

bool test_make_tree(Arena *a, const char *const *entries, usize n) {
    usize i;
    for (i = 0; i < n; i++) {
        const char *eq = strchr(entries[i], '=');
        isize len = (isize)strlen(entries[i]);
        if (eq) {
            Str content = {(const u8 *)eq + 1, len - (eq - entries[i]) - 1};
            if (!test_write_file(a, (Str){(const u8 *)entries[i], eq - entries[i]}, content)) {
                return false;
            }
        } else {
            Status st = dir_create(a, (Str){(const u8 *)entries[i], len - 1});
            if (st != CX_OK && st != CX_ERR_EXISTS) return false;
        }
    }
    return true;
}

bool test_remove_tree(Arena *a, const char *const *entries, usize n) {
    bool ok = true;
    usize i = n;
    while (i-- > 0) {
        const char *eq = strchr(entries[i], '=');
        Status st;
        if (eq) {
            st = file_remove(a, (Str){(const u8 *)entries[i], eq - entries[i]});
        } else {
            st = dir_remove(a, (Str){(const u8 *)entries[i], (isize)strlen(entries[i]) - 1});
        }
        if (st != CX_OK && st != CX_ERR_NOT_FOUND) ok = false;
    }
    return ok;
}

bool test_remove_all(Arena *a, Str path) {
    ArenaMark mark = arena_mark(a);
    DirList list;
    bool ok = true;
    isize i;
    Err err = {0};
    Status st = dir_read(a, path, &list, &err);

    if (st == CX_ERR_NOT_FOUND) {
        arena_rewind(mark);
        return true;
    }
    ok = st == CX_OK;
    for (i = 0; ok && i < list.len; i++) {
        Str child;
        ok = path_join(a, path, list.items[i].name, &child) == CX_OK;
        if (ok && list.items[i].is_dir) {
            ok = test_remove_all(a, child);
        } else if (ok) {
            test_set_writable(a, child, true);
            ok = file_remove(a, child) == CX_OK;
        }
    }
    ok = ok && dir_remove(a, path) == CX_OK;
    arena_rewind(mark);
    return ok;
}

typedef struct Ran {
    bool ended;
    i64 code;
} Ran;

static void ran_exit(void *user, i64 code, bool killed) {
    Ran *r = user;
    r->ended = true;
    r->code = killed ? -1 : code;
}

bool test_run_in(Loop *loop, Arena *a, const char *cwd, const Str *args, isize count) {
    ProcessOptions o = {0};
    Ran ran = {false, 0};
    Err err = {0};
    o.args = args;
    o.arg_count = count;
    o.cwd = str_from_cstr(cwd);
    o.on_exit = ran_exit;
    o.user = &ran;
    if (process_spawn(loop, a, &o, NULL, &err) != CX_OK) return false;
    return loop_run(loop) == CX_OK && ran.ended && ran.code == 0;
}

bool test_languages_add(struct Languages *l) {
    LanguageInfo c = {S_INIT("c"), S_INIT("c h"), {0}, {0}, {0}, NULL, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0, {0}, {0}, {0}};
    LanguageInfo rust = {S_INIT("rust"), S_INIT("rs"), {0}, {0}, {0}, NULL, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0, {0}, {0}, {0}};
    return languages_add(l, &c) == CX_OK && languages_add(l, &rust) == CX_OK;
}
