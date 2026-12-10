// Helpers shared by several test files. Declared in test.h.
#include <string.h>

#include "platform/file.h"
#include "syntax/language.h"

#include "test.h"

bool test_read_file(Arena *a, Str path, Str *out) {
    Err err = {0};
    return file_read_all(a, path, (isize)MB(1), out, &err) == CX_OK;
}

bool test_write_file(Arena *a, Str path, Str content) {
    File f = {0};
    Err err = {0};
    bool ok = file_open(a, path, FILE_CREATE, &f, &err) == CX_OK && file_write(&f, content) == CX_OK &&
              file_flush(&f) == CX_OK;
    file_close(&f);
    return ok;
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

bool test_languages_add(struct Languages *l) {
    LanguageInfo c = {S_INIT("c"), S_INIT("c h"), {0}, {0}, {0}, {0}, NULL, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0};
    LanguageInfo rust = {S_INIT("rust"), S_INIT("rs"), {0}, {0}, {0}, {0}, NULL, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0};
    return languages_add(l, &c) == CX_OK && languages_add(l, &rust) == CX_OK;
}
