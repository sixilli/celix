#include "platform/os.h"

#include "core/path.h"
#include "core/str.h"
#include "port/std_dir.h"
#ifdef _WIN32
#include "platform/win32_internal.h"
#endif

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

    {
        Str value = S("stale");
        Err err = {0};
        CHECK(os_env_get(&a, S("CELIX_TEST_ENV_SET"), &value) == CX_ERR_NOT_FOUND);
        CHECK(os_env_set(&a, S("CELIX_TEST_ENV_SET"), S("na\xC3\xAFve value"), &err) == CX_OK);
        CHECK(os_env_get(&a, S("CELIX_TEST_ENV_SET"), &value) == CX_OK &&
              str_eq(value, S("na\xC3\xAFve value")));
        CHECK(os_env_set(&a, S(""), S("x"), &err) != CX_OK && err.msg[0] != 0);
    }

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

        // Batch lookup matches os_find_command for bare names, names with
        // extensions, full paths, duplicates, missing names and empty names.
        {
            Arena scratch;
            Str names[6] = {bare, known, full, bare, S("celix-no-such-program-anywhere"), {0}};
            Str batch[6];
            usize scratch_before;
            CHECK(arena_init(&scratch, MB(4)) == CX_OK);
            scratch_before = scratch.used;
            CHECK(os_find_commands(&a, &scratch, names, 6, batch) == CX_OK);
            CHECK(scratch.used == scratch_before);
            CHECK(os_is_executable_file(&a, batch[0]) && str_eq_ascii_case(batch[0], full));
            CHECK(os_is_executable_file(&a, batch[1]) && str_eq_ascii_case(batch[1], full));
            CHECK(str_eq(batch[2], full));
            CHECK(str_eq(batch[3], batch[0]));
            CHECK(batch[4].len == 0 && batch[5].len == 0);
            arena_destroy(&scratch);
        }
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

    {
        Str home;
        CHECK(os_home_dir(&a, &home) == CX_OK && path_is_absolute(home));
    }

    // The standard directories, from the environment test_main points away
    // from the user's own.
    {
        Str base = S(TEST_FAKE_RG_DIR "/no-config"), dir, want;
        CHECK(std_dir_get(&a, STD_DIR_CONFIG, &dir) == CX_OK);
        CHECK(path_join(&a, base, S("celix"), &want) == CX_OK && str_eq(dir, want));
#ifdef _WIN32
        CHECK(std_dir_get(&a, STD_DIR_CACHE, &dir) == CX_OK);
        CHECK(path_join(&a, want, S("cache"), &want) == CX_OK && str_eq(dir, want));
#else
        {
            // A variable that is not a full path is passed over.
            Str home;
            CHECK(os_env_set(&a, S("XDG_CACHE_HOME"), S("relative"), NULL) == CX_OK);
            CHECK(os_home_dir(&a, &home) == CX_OK);
            CHECK(std_dir_get(&a, STD_DIR_CACHE, &dir) == CX_OK);
            CHECK(path_join(&a, home, S(".cache/celix"), &want) == CX_OK && str_eq(dir, want));
            CHECK(os_env_set(&a, S("XDG_CACHE_HOME"), base, NULL) == CX_OK);
        }
#endif
    }

    // Changing directory, and back to where the test began.
    {
        Str before, after;
        Err err = {0};
        CHECK(os_cwd(&a, &before) == CX_OK);
        CHECK(os_chdir(&a, S(".."), &err) == CX_OK);
        CHECK(os_cwd(&a, &after) == CX_OK && !str_eq(after, before));
        CHECK(os_chdir(&a, before, &err) == CX_OK);
        CHECK(os_cwd(&a, &after) == CX_OK && str_eq(after, before));
        CHECK(os_chdir(&a, S("celix-no-such-directory"), &err) == CX_ERR_NOT_FOUND);
        CHECK(err.msg[0] != 0);
        CHECK(os_cwd(&a, &after) == CX_OK && str_eq(after, before));
    }

    // Arguments are the command line's words as UTF-8, split as the C
    // runtime does; elsewhere there is nothing to convert.
#ifdef _WIN32
    {
        static const char *const WANT[] = {"C:\\Program Files\\c.exe",
                                           "na\xC3\xAFve.txt",
                                           "a b",
                                           "c\"d",
                                           "e\\",
                                           "fg",
                                           "h \"i\" j",
                                           "",
                                           "\\\\x",
                                           "\xF0\x9F\x99\x82"};
        const wchar_t *line = L"\"C:\\Program Files\\c.exe\" na\u00EFve.txt \"a b\" c\\\"d "
                              L"\"e\\\\\" f\"\"g \"h \"\"i\"\" j\" \"\" \\\\x \U0001F642  ";
        char **argv = NULL;
        Err err = {0};
        int argc = 0, i;
        CHECK(win32_split_command_line(&a, line, &argc, &argv, &err) == CX_OK);
        CHECK(argc == (int)ARRAY_COUNT(WANT));
        for (i = 0; i < argc && i < (int)ARRAY_COUNT(WANT); i++) CHECK(strcmp(argv[i], WANT[i]) == 0);
        CHECK(argv[argc] == NULL);
        CHECK(win32_split_command_line(&a, L"   ", &argc, &argv, &err) == CX_OK && argc == 0);
    }
#else
    {
        char program[] = "celix";
        char *words[] = {program, NULL};
        char **argv = words;
        int argc = 1;
        Err err = {0};
        CHECK(os_args(&a, &argc, &argv, &err) == CX_OK && argc == 1 && argv == words);
    }
#endif
    arena_destroy(&a);
}
