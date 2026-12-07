#include "platform/os.h"

#include "core/path.h"

#include "test.h"

// A program every system of its kind has.
#ifdef _WIN32
#define KNOWN_PROGRAM "cmd.exe"
#else
#define KNOWN_PROGRAM "sh"
#endif

void test_os(void) {
    Arena a;
    Str known = S(KNOWN_PROGRAM);
    Str found = S("stale");

    CHECK(arena_init(&a, MB(4)) == CX_OK);

    CHECK(os_find_program(&a, known, &found) == CX_OK);
    CHECK(found.len > known.len && os_is_executable_file(&a, found));
    // The answer is a full path ending in the name asked for.
    CHECK(path_is_sep(found.ptr[found.len - known.len - 1]));
    CHECK(memcmp(found.ptr + found.len - known.len, known.ptr, (usize)known.len) == 0);

    found = S("stale");
    CHECK(os_find_program(&a, S("celix-no-such-program-anywhere"), &found) == CX_ERR_NOT_FOUND);
    CHECK(found.len == 0);

    // A command, found as a shell would find it: by the name as given,
    // and on Windows without the ending a program's file has.
    {
        Str full = found, by_command = S("stale"), bare = S("sh");
        CHECK(os_find_program(&a, known, &full) == CX_OK);
        CHECK(os_find_command(&a, known, &by_command) == CX_OK && str_eq(by_command, full));
        if (CX_BACKSLASH_IS_SEP) bare = S("cmd"); // cmd.exe, by way of PATHEXT
        CHECK(os_find_command(&a, bare, &by_command) == CX_OK);
        CHECK(by_command.len >= full.len - 4 && os_is_executable_file(&a, by_command));
        // A path is taken where it stands, and not looked for on PATH.
        CHECK(os_find_command(&a, full, &by_command) == CX_OK && str_eq(by_command, full));
        CHECK(os_find_command(&a, S("./celix-no-such-program"), &by_command) == CX_ERR_NOT_FOUND);
        CHECK(by_command.len == 0);
        CHECK(os_find_command(&a, S("celix-no-such-program-anywhere"), &by_command) ==
              CX_ERR_NOT_FOUND);
        CHECK(os_find_command(&a, (Str){0}, &by_command) == CX_ERR_NOT_FOUND);
    }

    // Full paths: a relative one is taken from where the process works,
    // and both come out written plainly.
    {
        Str cwd, full, want;
        CHECK(os_cwd(&a, &cwd) == CX_OK);
        CHECK(os_full_path(&a, S("x/./y/../z.c"), &full) == CX_OK && path_is_absolute(full));
        CHECK(path_join(&a, cwd, S("x"), &want) == CX_OK && path_join(&a, want, S("z.c"), &want) == CX_OK);
        CHECK(path_normalize(&a, want, &want) == CX_OK && str_eq(full, want));
        CHECK(os_full_path(&a, S("."), &full) == CX_OK && path_normalize(&a, cwd, &want) == CX_OK &&
              str_eq(full, want));
        CHECK(os_full_path(&a, cwd, &full) == CX_OK && str_eq(full, want)); // full already
    }

    arena_destroy(&a);
}
