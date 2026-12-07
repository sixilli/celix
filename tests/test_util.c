// Helpers shared by several test files. Declared in test.h.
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

bool test_languages_add(struct Languages *l) {
    LanguageInfo c = {S_INIT("c"), S_INIT("c h"), {0}, {0}, {0}, {0}, NULL, 0};
    LanguageInfo rust = {S_INIT("rust"), S_INIT("rs"), {0}, {0}, {0}, {0}, NULL, 0};
    return languages_add(l, &c) == CX_OK && languages_add(l, &rust) == CX_OK;
}
