#include "lsp/uri.h"

#include "test.h"

static bool to_uri(Arena *a, const char *path, const char *want) {
    Str out;
    Status st = lsp_uri_from_path(a, (Str){(const u8 *)path, (isize)strlen(path)}, &out);
    bool ok = st == CX_OK && str_eq(out, (Str){(const u8 *)want, (isize)strlen(want)});
    if (!ok) fprintf(stderr, "  '%s' gave '%.*s'\n", path, (int)out.len, (const char *)out.ptr);
    return ok;
}

static bool to_path(Arena *a, const char *uri, const char *want) {
    Str out;
    Status st = lsp_uri_to_path(a, (Str){(const u8 *)uri, (isize)strlen(uri)}, &out);
    bool ok = st == CX_OK && str_eq(out, (Str){(const u8 *)want, (isize)strlen(want)});
    if (!ok) fprintf(stderr, "  '%s' gave '%.*s'\n", uri, (int)out.len, (const char *)out.ptr);
    return ok;
}

static Status path_status(Arena *a, const char *uri) {
    Str out = S("stale");
    Status st = lsp_uri_to_path(a, (Str){(const u8 *)uri, (isize)strlen(uri)}, &out);
    if (st != CX_OK && out.len != 0) return CX_OK; // out must be emptied on failure
    return st;
}

void test_uri(void) {
    Arena a;
    Str out;
    CHECK(arena_init(&a, MB(1)) == CX_OK);

    // Paths as every system has them.
    CHECK(to_uri(&a, "/home/me/main.c", "file:///home/me/main.c"));
    CHECK(to_uri(&a, "/", "file:///"));
    // What cannot stand in a name as it is: spaces, marks, bytes of
    // characters beyond ASCII, a percent sign itself.
    CHECK(to_uri(&a, "/a b/c#d?.c", "file:///a%20b/c%23d%3F.c"));
    CHECK(to_uri(&a, "/caf\xC3\xA9/100%.txt", "file:///caf%C3%A9/100%25.txt"));
    CHECK(to_uri(&a, "/x:y", "file:///x%3Ay")); // a colon that is no drive's
    // Not a full path: not something a server can be told of.
    CHECK(lsp_uri_from_path(&a, S("src/main.c"), &out) == CX_ERR_INVALID_ARG && out.len == 0);
    CHECK(lsp_uri_from_path(&a, (Str){0}, &out) == CX_ERR_INVALID_ARG);

    // And back. Escapes in either case; "localhost" is this machine.
    CHECK(path_status(&a, "untitled:Untitled-1") == CX_ERR_UNSUPPORTED);
    CHECK(path_status(&a, "http://example.invalid/x") == CX_ERR_UNSUPPORTED);
    CHECK(path_status(&a, "file://server/share/x") == CX_ERR_UNSUPPORTED); // another machine
    CHECK(path_status(&a, "file:///a%2") == CX_ERR_INVALID_ARG);
    CHECK(path_status(&a, "file:///a%zz") == CX_ERR_INVALID_ARG);
    CHECK(path_status(&a, "file:///a%00b") == CX_ERR_INVALID_ARG); // no NUL in a path
    CHECK(path_status(&a, "") == CX_ERR_UNSUPPORTED);

    if (CX_BACKSLASH_IS_SEP) {
        // Drives; either separator in; the system's own out.
        CHECK(to_uri(&a, "C:\\src\\main.c", "file:///C:/src/main.c"));
        CHECK(to_uri(&a, "c:/src/a b.c", "file:///c:/src/a%20b.c"));
        CHECK(to_path(&a, "file:///C:/src/main.c", "C:\\src\\main.c"));
        CHECK(
            to_path(&a, "file:///c%3A/src/a%20b.c", "c:\\src\\a b.c")); // as some servers write it
        CHECK(to_path(&a, "file://localhost/C:/x", "C:\\x"));
        CHECK(to_path(&a, "file:///caf%c3%a9/x", "\\caf\xC3\xA9\\x"));
    } else {
        CHECK(to_path(&a, "file:///home/me/main.c", "/home/me/main.c"));
        CHECK(to_path(&a, "file:///a%20b/c%23d%3f.c", "/a b/c#d?.c"));
        CHECK(to_path(&a, "file://localhost/tmp/x", "/tmp/x"));
        CHECK(to_path(&a, "file:///caf%C3%A9/100%25.txt", "/caf\xC3\xA9/100%.txt"));
        // A backslash is an ordinary character in a name here.
        CHECK(to_uri(&a, "/a\\b", "file:///a%5Cb") && to_path(&a, "file:///a%5Cb", "/a\\b"));
    }

    // There and back is where it started, for whatever a path may hold.
    {
        static const char *const PATHS[] = {"/plain/path.c", "/with space/and%percent",
                                            "/uni\xE6\x97\xA5\xE6\x9C\xAC/x.rs", "/a/b/c/d/e/f"};
        usize i;
        for (i = 0; i < ARRAY_COUNT(PATHS); i++) {
            Str path = {(const u8 *)PATHS[i], (isize)strlen(PATHS[i])}, uri, back;
            u8 native[64];
            isize k;
            // The same path with the system's separators, which is how it comes back.
            for (k = 0; k < path.len; k++)
                native[k] = path.ptr[k] == '/' ? (u8)CX_DIR_SEP : path.ptr[k];
            CHECK(lsp_uri_from_path(&a, path, &uri) == CX_OK);
            CHECK(lsp_uri_to_path(&a, uri, &back) == CX_OK);
            CHECK(str_eq(back, (Str){native, path.len}));
        }
    }
    arena_destroy(&a);
}
