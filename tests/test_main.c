// The unit tests' runner.
//
//   celix_tests                 runs every test function, one after another
//   celix_tests rope history    runs those whose names contain "rope" or "history"
//   celix_tests =editor         runs the one named exactly "editor"
//   celix_tests --list          prints the names, one a line, and runs nothing
//   celix_tests --times         also prints what each function took, slowest first
//   celix_tests --jobs 8        runs each function in a process of its own, eight
//                               at a time (what CTest's `unit` does)
//
// A name is the test function's without "test_". CELIX_TEST_TIMES=1 in the
// environment does what --times does, for a run started by CTest.
//
// With --jobs every function runs in a directory of its own,
// celix_tests_work/<name> under the current one, so that two of them never
// meet in a file; what each printed is shown when it ends, and the totals
// are the same as without. The directory is removed after a run with no
// failure. A function that brings its process down fails alone.
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "core/number.h"
#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "mem/arena.h"
#include "platform/file.h"
#include "platform/os.h"
#include "platform/process.h"
#include "port/clock.h"

int g_test_checks;
int g_test_failures;

#define WORK_DIR "celix_tests_work"

typedef struct TestCase {
    const char *name;
    void (*run)(void);
    bool wanted;
    u64 ns; // how long it took
    int checks;
    // With --jobs: the process it runs in, and what that has printed.
    StrBuf out, err;
    u64 start;
    i64 code;
    bool started, ended, killed, lost, counted;
} TestCase;

#define T(test) {.name = #test, .run = test_##test}

static int slowest_first(const void *a, const void *b) {
    const TestCase *x = a, *y = b;
    return x->ns < y->ns ? 1 : x->ns > y->ns ? -1 : strcmp(x->name, y->name);
}

static void child_out(void *user, Str bytes) {
    TestCase *t = user;
    if (strbuf_append(&t->out, bytes) != CX_OK) t->lost = true;
}

static void child_err(void *user, Str bytes) {
    TestCase *t = user;
    if (strbuf_append(&t->err, bytes) != CX_OK) t->lost = true;
}

static void child_ended(void *user, i64 code, bool killed) {
    TestCase *t = user;
    t->ended = true;
    t->code = code;
    t->killed = killed;
    t->ns = clock_now_ns() - t->start;
}

// Writes what a child printed, without the carriage returns that its C
// library put before each line break on Windows: ours puts them back.
static void show(FILE *to, Str text) {
    isize from = 0, i;
    for (i = 0; i <= text.len; i++) {
        if (i < text.len && text.ptr[i] != '\r') continue;
        if (i > from && fwrite(text.ptr + from, 1, (usize)(i - from), to) != (usize)(i - from)) {
            return;
        }
        from = i + 1;
    }
}

// Runs the wanted tests, each as `celix_tests =<name>` in its own directory,
// `jobs` at a time, and adds what each counted to the totals. A child that
// did not end as a test does (it crashed, was ended by a sanitizer, or its
// last line is not the totals) is a failure. False, with the reason
// printed, if nothing could be run.
static bool run_in_processes(TestCase *tests, usize count, isize jobs) {
    Arena perm, scratch;
    Loop *loop = NULL;
    Err err = {0};
    Str exe = {0};
    usize next = 0, i;
    isize running = 0;

    if (arena_init(&perm, MB(512)) != CX_OK) return false;
    if (arena_init(&scratch, MB(4)) != CX_OK) {
        arena_destroy(&perm);
        return false;
    }
    if (!test_remove_all(&scratch, S(WORK_DIR)) || os_exe_path(&perm, &exe) != CX_OK ||
        loop_create(&perm, &loop, &err) != CX_OK) {
        fprintf(stderr, "celix_tests: cannot start (is something left in " WORK_DIR "?) %s\n",
                err.msg);
        arena_destroy(&scratch);
        arena_destroy(&perm);
        return false;
    }
    for (;;) {
        while (running < jobs && next < count) {
            TestCase *t = &tests[next++];
            ProcessOptions o = {0};
            StrBuf only;
            Str args[2], dir = {0};
            if (!t->wanted) continue;
            strbuf_init(&t->out, &perm);
            strbuf_init(&t->err, &perm);
            strbuf_init(&only, &perm);
            args[0] = exe;
            o.args = args;
            o.arg_count = 2;
            o.on_stdout = child_out;
            o.on_stderr = child_err;
            o.on_exit = child_ended;
            o.user = t;
            t->start = clock_now_ns();
            if (strbuf_appendf(&only, "=%s", t->name) != CX_OK ||
                path_join(&perm, S(WORK_DIR), str_from_cstr(t->name), &dir) != CX_OK ||
                dir_create_all(&scratch, dir) != CX_OK) {
                fprintf(stderr, "celix_tests: no directory for %s\n", t->name);
                g_test_failures++;
                continue;
            }
            args[1] = strbuf_str(&only);
            o.cwd = dir;
            if (process_spawn(loop, &scratch, &o, NULL, &err) != CX_OK) {
                fprintf(stderr, "celix_tests: cannot run %s: %s\n", t->name, err.msg);
                g_test_failures++;
                continue;
            }
            t->started = true;
            running++;
        }
        if (running == 0) break;
        loop_turn(loop);
        for (i = 0; i < next; i++) {
            TestCase *t = &tests[i];
            Str out = strbuf_str(&t->out), line = {0}, number;
            isize totals = out.len, cut, failed = -1, checks = 0;
            if (!t->ended || t->counted) continue;
            t->counted = true;
            running--;
            // The last line it printed: "<n> checks, <m> failures".
            if (out.len > 0) {
                totals--;
                while (totals > 0 && out.ptr[totals - 1] != '\n') totals--;
                line = str_trim((Str){out.ptr + totals, out.len - totals});
            }
            cut = str_find(line, S(" checks, "));
            if (line.ptr && cut > 0 && str_ends_with(line, S(" failures"))) {
                number = (Str){line.ptr + cut + 9, line.len - cut - 9 - 9};
                if (number_parse_count((Str){line.ptr, cut}, &checks) != CX_OK ||
                    number_parse_count(number, &failed) != CX_OK) {
                    failed = -1;
                }
            }
            show(stderr, strbuf_str(&t->err));
            out.len = failed < 0 ? out.len : totals;
            show(stdout, out);
            if (failed < 0 || t->killed || t->lost || t->code != (failed > 0 ? 1 : 0)) {
                fprintf(stderr, "celix_tests: %s did not end as a test does: %s %lld\n", t->name,
                        t->killed ? "a signal ended it, code" : "it ended with",
                        (long long)t->code);
                if (failed <= 0) failed = 1;
            }
            t->checks = (int)checks;
            g_test_checks += (int)checks;
            g_test_failures += (int)failed;
        }
    }
    loop_destroy(loop);
    if (g_test_failures == 0 && !test_remove_all(&scratch, S(WORK_DIR))) {
        fprintf(stderr, "celix_tests: a test left something in " WORK_DIR " that will not go\n");
        g_test_failures++;
    }
    arena_destroy(&scratch);
    arena_destroy(&perm);
    return true;
}

// The user's own git excludes file, themes and log are not the tests' to
// read or write: every standard directory, on every platform, is one that
// does not exist.
int main(int argc, char **argv) {
    static const Str VARIABLES[] = {S_INIT("XDG_CONFIG_HOME"), S_INIT("XDG_DATA_HOME"),
                                    S_INIT("XDG_CACHE_HOME"), S_INIT("XDG_STATE_HOME"),
                                    S_INIT("APPDATA"), S_INIT("LOCALAPPDATA")};
    static TestCase tests[] = {
        T(base), T(arena), T(pool), T(sync_pool), T(array), T(bitset), T(hashmap), T(str_id),
        T(base64), T(str), T(strbuf), T(num), T(number), T(nvim_parsers), T(path), T(args),
        T(utf8), T(grapheme), T(regex), T(substitute), T(reflow), T(markdown), T(rope), T(snippet),
        T(sort),
        T(gitconfig), T(glob), T(ignore), T(fuzzy), T(selection), T(changeset), T(transaction),
        T(hash), T(history), T(history_log), T(text), T(color), T(column_index), T(comment),
        T(editorconfig), T(encoding), T(diff), T(textobject), T(autopair), T(motion),
        T(jump_label), T(virtual_text), T(decoration), T(wrap), T(key), T(byte_ring),
        T(last_line), T(log), T(layout), T(line_edit), T(line_history), T(input), T(grid),
        T(os), T(file), T(clipboard), T(dylib), T(loop), T(file_watch), T(job), T(process),
        T(tty), T(crash), T(watchdog), T(frame), T(position), T(edit), T(uri), T(settings),
        T(tokens), T(client), T(diagnostics), T(workspace_diagnostics), T(which_key), T(popup),
        T(panel), T(explorer), T(oil), T(menu), T(snippet_session), T(language_servers), T(scope),
        T(language), T(syntax), T(locals), T(grammars), T(encode), T(config), T(document),
        T(keymap), T(key_reference), T(editor), T(buffers), T(file_load), T(file_style),
        T(file_walk), T(global_search), T(grammar_install), T(jumps), T(marks), T(recent_files),
        T(undo_log), T(auto_save), T(picker_commands), T(macros), T(picker), T(preview),
        T(registers), T(recovery), T(search), T(segments), T(disk_watch), T(shell), T(view),
        T(mouse), T(windows), T(workspace), T(git), T(date), T(vcs), T(theme), T(surround),
        T(line_ending), T(languages_file), T(tree_select), T(tree_indent), T(highlight),
        T(vcs_diff), T(health), T(inlay_hints), T(code_lens), T(semantic_tokens), T(topline),
        T(heap), T(interp), T(plugins), T(api), T(api_lsp), T(api_syntax), T(plugin_install),
        T(examples_pl5), T(fuzz_corpus), T(pty)};
    bool times = false, list = false, any = false, filtered = false, ready;
    isize jobs = 0;
    Arena env;
    Str times_env;
    usize i;
    int a;

    for (a = 1; a < argc; a++) {
        if (strcmp(argv[a], "--list") == 0) {
            list = true;
        } else if (strcmp(argv[a], "--times") == 0) {
            times = true;
        } else if (strcmp(argv[a], "--jobs") == 0 && a + 1 < argc &&
                   number_parse_count(str_from_cstr(argv[a + 1]), &jobs) == CX_OK && jobs > 0) {
            a++;
        } else if (argv[a][0] == '-') {
            fprintf(stderr, "usage: celix_tests [--list] [--times] [--jobs <how many at once>] "
                            "[<part of a name> | =<name>]...\n");
            return 2;
        } else {
            filtered = true;
            for (i = 0; i < ARRAY_COUNT(tests); i++) {
                if (argv[a][0] == '=' ? strcmp(argv[a] + 1, tests[i].name) == 0
                                      : strstr(tests[i].name, argv[a]) != NULL) {
                    tests[i].wanted = true;
                }
            }
        }
    }
    for (i = 0; i < ARRAY_COUNT(tests); i++) {
        if (!filtered) tests[i].wanted = true;
        any = any || tests[i].wanted;
        if (list) printf("%s\n", tests[i].name);
    }
    if (list) return 0;
    if (!any) {
        fprintf(stderr, "celix_tests: no test's name matches; --list prints them\n");
        return 2;
    }

    ready = arena_init(&env, KB(64)) == CX_OK;
    for (i = 0; ready && i < ARRAY_COUNT(VARIABLES); i++) {
        ready = os_env_set(&env, VARIABLES[i], S(TEST_FAKE_RG_DIR "/no-config"), NULL) == CX_OK;
    }
    // With --jobs the times are taken here, not by each child.
    if (ready && os_env_get(&env, S("CELIX_TEST_TIMES"), &times_env) == CX_OK) {
        times = true;
        ready = os_env_set(&env, S("CELIX_TEST_TIMES"), S(""), NULL) == CX_OK;
    }
    if (!ready) {
        fprintf(stderr, "celix_tests: cannot set the environment the tests run in\n");
        return 2;
    }
    arena_destroy(&env);

    if (jobs > 0) {
        if (!run_in_processes(tests, ARRAY_COUNT(tests), jobs)) return 2;
    } else {
        for (i = 0; i < ARRAY_COUNT(tests); i++) {
            int before = g_test_checks;
            u64 start = clock_now_ns();
            if (!tests[i].wanted) continue;
            tests[i].run();
            tests[i].ns = clock_now_ns() - start;
            tests[i].checks = g_test_checks - before;
        }
    }
    if (times) {
        qsort(tests, ARRAY_COUNT(tests), sizeof tests[0], slowest_first);
        for (i = 0; i < ARRAY_COUNT(tests); i++) {
            if (!tests[i].wanted) continue;
            printf("%9.3f s %8d checks  %s\n", (double)tests[i].ns / 1e9, tests[i].checks,
                   tests[i].name);
        }
    }
    printf("%d checks, %d failures\n", g_test_checks, g_test_failures);
    return g_test_failures ? 1 : 0;
}
