#include "core/path.h"

#include "test.h"

void test_path(void) {
    Arena a;
    Str out, entry;
    isize cursor;
    const u8 sep = CX_DIR_SEP;
    const u8 list_sep = CX_PATH_LIST_SEP;
    u8 list_buf[] = {'a', 'a', 0, 0, 'b', 0, 'c', 'c', 'c', 0};
    Str list = {list_buf, (isize)sizeof list_buf};

    CHECK(arena_init(&a, MB(1)) == CX_OK);

    CHECK(path_join(&a, S("dir"), S("file"), &out) == CX_OK);
    CHECK(out.len == 8 && out.ptr[3] == sep);
    CHECK(memcmp(out.ptr, "dir", 3) == 0 && memcmp(out.ptr + 4, "file", 4) == 0);

    CHECK(path_is_absolute(S("/usr/lib")) && path_is_absolute(S("/")));
    CHECK(!path_is_absolute(S("usr/lib")) && !path_is_absolute(S("./x")) &&
          !path_is_absolute(S("")));
    CHECK(!path_is_absolute(S("..")) && !path_is_absolute((Str){0}) && !path_is_absolute(S(":")));
    CHECK(path_is_absolute(S("C:/x")) == (CX_BACKSLASH_IS_SEP != 0));
    CHECK(path_is_absolute(S("c:")) == (CX_BACKSLASH_IS_SEP != 0));
    CHECK(!path_is_absolute(S("1:/x")));

    // The parts of a path.
    CHECK(str_eq(path_dir(S("src/core/rope.c")), S("src/core")));
    CHECK(str_eq(path_base(S("src/core/rope.c")), S("rope.c")));
    CHECK(str_eq(path_extension(S("src/core/rope.c")), S("c")));
    CHECK(path_dir(S("rope.c")).len == 0 && str_eq(path_base(S("rope.c")), S("rope.c")));
    CHECK(str_eq(path_dir(S("/rope.tar.gz")), S("/")));
    CHECK(str_eq(path_extension(S("/rope.tar.gz")), S("gz")));
    CHECK(str_eq(path_dir(S("src/")), S("src")) && path_base(S("src/")).len == 0);
    CHECK(path_extension(S("src/")).len == 0 && path_extension(S("Makefile")).len == 0);
    CHECK(path_extension(S(".gitignore")).len == 0 && path_extension(S("a/.b")).len == 0);
    CHECK(str_eq(path_extension(S(".config.toml")), S("toml")));
    CHECK(path_extension(S("v1.2/readme")).len == 0); // the dot is in a directory's name
    CHECK(path_extension(S("name.")).len == 0);
    CHECK(path_dir((Str){0}).len == 0 && path_base((Str){0}).len == 0);
    CHECK(path_extension((Str){0}).len == 0);
    if (CX_BACKSLASH_IS_SEP) {
        CHECK(str_eq(path_dir(S("C:\\src\\rope.c")), S("C:\\src")));
        CHECK(str_eq(path_base(S("C:\\src\\rope.c")), S("rope.c")));
    } else {
        CHECK(str_eq(path_base(S("src\\rope.c")), S("src\\rope.c"))); // an ordinary character
    }

    // The last steps of a path.
    CHECK(str_eq(path_tail(S("src/core/rope.c"), 1), S("rope.c")));
    CHECK(str_eq(path_tail(S("src/core/rope.c"), 2), S("core/rope.c")));
    CHECK(str_eq(path_tail(S("src/core/rope.c"), 3), S("src/core/rope.c")));
    CHECK(str_eq(path_tail(S("src/core/rope.c"), 9), S("src/core/rope.c")));
    CHECK(str_eq(path_tail(S("/a/b.c"), 2), S("a/b.c")));
    CHECK(str_eq(path_tail(S("/a/b.c"), 3), S("/a/b.c")));
    CHECK(str_eq(path_tail(S("rope.c"), 1), S("rope.c")) && path_tail(S("src/"), 1).len == 0);
    CHECK(path_tail((Str){0}, 1).len == 0);
    if (CX_BACKSLASH_IS_SEP) CHECK(str_eq(path_tail(S("C:\\src\\rope.c"), 2), S("src\\rope.c")));

    // No doubled separator, and '/' counts as one on every platform.
    CHECK(path_join(&a, S("dir/"), S("file"), &out) == CX_OK);
    CHECK(str_eq(out, S("dir/file")));
    CHECK(path_join(&a, S(""), S("file"), &out) == CX_OK);
    CHECK(str_eq(out, S("file")));
    CHECK(path_join(&a, S(""), S(""), &out) == CX_OK);
    CHECK(out.len == 0);

    // "aa", "", "b", "ccc", "" -> empty entries are skipped.
    list_buf[2] = list_buf[3] = list_buf[5] = list_buf[9] = list_sep;
    cursor = 0;
    CHECK(path_list_next(list, &cursor, &entry) && str_eq(entry, S("aa")));
    CHECK(path_list_next(list, &cursor, &entry) && str_eq(entry, S("b")));
    CHECK(path_list_next(list, &cursor, &entry) && str_eq(entry, S("ccc")));
    CHECK(!path_list_next(list, &cursor, &entry));
    CHECK(!path_list_next(list, &cursor, &entry)); // stays exhausted

    cursor = 0;
    CHECK(!path_list_next((Str){0}, &cursor, &entry));

    // Written plainly. (Wanted with "/", which is the system's separator
    // in what comes out.)
    {
        static const char *const CASES[][2] = {
            {"a/./b//../c", "a/c"},
            {"a/b/c", "a/b/c"},
            {"./a/", "a"},
            {".", "."},
            {"", "."},
            {"a/..", "."},
            {"../a", "../a"},
            {"a/../../b", "../b"},
            {"../../x/..", "../.."},
            {"/a/../..", "/"},
            {"/../a", "/a"},
            {"//a///b/", "/a/b"},
            {"/", "/"},
            {"/a/b/./../c/", "/a/c"},
        };
        usize i;
        for (i = 0; i < ARRAY_COUNT(CASES); i++) {
            Str in = {(const u8 *)CASES[i][0], (isize)strlen(CASES[i][0])};
            const char *want = CASES[i][1];
            u8 native[32];
            isize k, n = (isize)strlen(want);
            // "//a" is a network path where there are drives; here it is not
            // the case being tested.
            if (CX_BACKSLASH_IS_SEP && memcmp(CASES[i][0], "//", 2) == 0) continue;
            for (k = 0; k < n; k++) native[k] = want[k] == '/' ? (u8)CX_DIR_SEP : (u8)want[k];
            CHECK(path_normalize(&a, in, &out) == CX_OK && str_eq(out, (Str){native, n}));
            if (!str_eq(out, (Str){native, n})) {
                fprintf(stderr, "  '%s' gave '%.*s'\n", CASES[i][0], (int)out.len,
                        (const char *)out.ptr);
            }
        }
    }
    if (CX_BACKSLASH_IS_SEP) {
        // Drives, either separator, and the network's double start.
        CHECK(path_normalize(&a, S("C:\\a\\..\\..\\b"), &out) == CX_OK && str_eq(out, S("C:\\b")));
        CHECK(path_normalize(&a, S("c:/x/./y"), &out) == CX_OK && str_eq(out, S("c:\\x\\y")));
        CHECK(path_normalize(&a, S("C:a\\..\\..\\b"), &out) == CX_OK && str_eq(out, S("C:..\\b")));
        CHECK(path_normalize(&a, S("\\\\server\\share\\.\\x"), &out) == CX_OK &&
              str_eq(out, S("\\\\server\\share\\x")));
    } else {
        // A backslash is part of a name.
        CHECK(path_normalize(&a, S("a\\b/./c"), &out) == CX_OK && str_eq(out, S("a\\b/c")));
    }

    arena_destroy(&a);
}
