// Minimal test support. CHECK records a failure and keeps going.
// Each tests/<package>/test_<module>.c defines one test_<module>() function,
// declared here and called from tests/test_main.c.
#ifndef CELIX_TESTS_TEST_H
#define CELIX_TESTS_TEST_H

#include <stdint.h>
#include <stdio.h>

#include "base/base.h"
#include "mem/arena.h"

// Deterministic pseudo-random numbers, so a failing test fails the same way
// every time. Advances `*state`; seed it with any value.
static inline uint64_t test_rand(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

extern int g_test_checks;
extern int g_test_failures;

#define CHECK(c)                                                               \
    do {                                                                       \
        g_test_checks++;                                                       \
        if (!(c)) {                                                            \
            g_test_failures++;                                                 \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
        }                                                                      \
    } while (0)

// Reads or writes a whole file (up to 1 MiB when reading), for tests that
// need to check what is on disk. False on any failure.
bool test_read_file(Arena *a, Str path, Str *out);
bool test_write_file(Arena *a, Str path, Str content);
// Removes a file a test made, or one left behind by an earlier run: one
// that is not there, or cannot be removed, is no matter to a test that is
// only tidying up.
void test_remove_file(Arena *a, Str path);

// The languages most tests want: C, whose grammar is built with celix, and
// Rust, which is known and has no grammar. False if memory runs out.
struct Languages;
bool test_languages_add(struct Languages *l);

void test_base(void);
void test_arena(void);
void test_picker(void);
void test_pool(void);
void test_sync_pool(void);
void test_array(void);
void test_str(void);
void test_strbuf(void);
void test_num(void);
void test_path(void);
void test_utf8(void);
void test_grapheme(void);
void test_regex(void);
void test_rope(void);
void test_sort(void);
void test_glob(void);
void test_ignore(void);
void test_fuzzy(void);
void test_selection(void);
void test_changeset(void);
void test_transaction(void);
void test_history(void);
void test_text(void);
void test_textobject(void);
void test_macros(void);
void test_motion(void);
void test_key(void);
void test_input(void);
void test_grid(void);
void test_clipboard(void);
void test_dylib(void);
void test_file(void);
void test_job(void);
void test_process(void);
void test_os(void);
void test_loop(void);
void test_tty(void);
void test_client(void);
void test_diagnostics(void);
void test_which_key(void);
void test_language_servers(void);
void test_frame(void);
void test_position(void);
void test_uri(void);
void test_scope(void);
void test_language(void);
void test_syntax(void);
void test_highlight(void);
void test_encode(void);
void test_buffers(void);
void test_config(void);
void test_document(void);
void test_jumps(void);
void test_file_walk(void);
void test_global_search(void);
void test_grammar_install(void);
void test_keymap(void);
void test_editor(void);
void test_editor_commands(void);
void test_registers(void);
void test_search(void);
void test_workspace(void);
void test_theme(void);
void test_surround(void);
void test_languages_file(void);
void test_tree_select(void);
void test_health(void);

#endif
