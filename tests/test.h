// Minimal test support. CHECK records a failure and keeps going.
// Each tests/<package>/test_<module>.c defines one test_<module>() function,
// declared here and called from tests/test_main.c.
#ifndef CELIX_TESTS_TEST_H
#define CELIX_TESTS_TEST_H

#include <stdint.h>
#include <stdio.h>

#include "base/base.h"
#include "core/rope.h"
#include "mem/arena.h"
#include "platform/loop.h"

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

// A directory for a test of file watching, made if it is not there:
// `name` under the build directory, or under $CELIX_TEST_WATCH_DIR when that
// is set. linux_check.sh sets it to a directory on the Linux file system,
// since inotify does not report every change on a Windows drive mounted in
// WSL. `out` is in `a`. False if it cannot be made.
bool test_watch_dir(Arena *a, const char *name, Str *out);
// Lets a newly started FileWatch finish attaching before the test writes: on
// macOS libuv schedules FSEventStream asynchronously on a background thread
// with kFSEventStreamEventIdSinceNow, so a write straight after
// file_watch_start can land before FSEventStreamStart and be missed.
void test_watch_settle(Loop *loop);

// Reads or writes a whole file (up to 1 MiB when reading), for tests that
// need to check what is on disk. False on any failure. What is written is
// there for whoever reads the file next and is not flushed to the drive: no
// test outlives a power cut, and thousands of flushes were a fifth of a run.
// A file that was there already is written again and again until its
// modification time is later than it was (see test_write_file_after), so
// that whoever knew the old file can tell that this is another.
bool test_read_file(Arena *a, Str path, Str *out);
bool test_write_file(Arena *a, Str path, Str content);
// Writes `content` to `path` again and again until the file's modification
// time is later than that of the file `after` (file systems keep time in
// coarse ticks, so a file written straight after another can have the same
// one). False if `after` is not there, a write fails, or five seconds pass.
bool test_write_file_after(Arena *a, Str path, Str content, Str after);
// Removes a file a test made, or one left behind by an earlier run: one
// that is not there, or cannot be removed, is no matter to a test that is
// only tidying up.
void test_remove_file(Arena *a, Str path);
// Takes away (or gives back) the right to write to the file at `path`: the
// read-only attribute on Windows, the write bits on POSIX. On POSIX it can
// be a directory too, to make one that takes no new files. False if that
// cannot be done (a directory on Windows).
bool test_set_writable(Arena *a, Str path, bool writable);
// Windows only (NULL elsewhere, and if it cannot be done): opens the file so
// that other programs may read and write it but not replace or delete it,
// until released.
void *test_hold_file(Arena *a, Str path);
void test_release_file(void *held);
// True if the rope holds exactly `expected`. `scratch` is left as found.
bool test_rope_is(Arena *scratch, Rope r, Str expected);
// True if the file at `path` holds exactly `want`. `scratch` is left as found.
bool test_file_is(Arena *scratch, Str path, Str want);
// A limit on waiting for a child process that may never answer: after `ms`
// the loop is stopped and `expired` is set. Cancel it when the wait is over.
typedef struct TestTimeout {
    Loop *loop;
    LoopTimer *timer;
    bool expired;
} TestTimeout;
// Starts the timeout on `loop`. False if the timer cannot be made.
bool test_timeout_start(TestTimeout *t, Loop *loop, u64 ms);
void test_timeout_cancel(TestTimeout *t);

// A tree of directories and files, given as `n` entries in an order that
// creates parents first: "path/" is a directory, "path=content" a file.
// `test_make_tree` makes it, directories that already exist being fine.
// `test_remove_tree` removes it, children first, and treats what is
// already gone as removed; it is false if anything else fails, such as a
// directory that still holds a file the entries do not list.
bool test_make_tree(Arena *a, const char *const *entries, usize n);
bool test_remove_tree(Arena *a, const char *const *entries, usize n);
// Removes the directory at `path` and everything below it, making read-only
// files writable first (git's objects are, and Windows will not delete
// those). A directory that is not there is removed. False if anything else
// fails. `a` is left as found.
bool test_remove_all(Arena *a, Str path);

// Runs a program in `cwd` and waits for it, running `loop` until nothing is
// left to wait for. True if it ended with 0.
bool test_run_in(Loop *loop, Arena *a, const char *cwd, const Str *args, isize count);

// The languages most tests want: C, whose grammar is built with celix, and
// Rust, which is known and has no grammar. False if memory runs out.
struct Languages;
bool test_languages_add(struct Languages *l);

void test_base(void);
void test_arena(void);
void test_picker(void);
void test_preview(void);
void test_pool(void);
void test_heap(void);
void test_sync_pool(void);
void test_array(void);
void test_bitset(void);
void test_hashmap(void);
void test_str_id(void);
void test_base64(void);
void test_str(void);
void test_strbuf(void);
void test_num(void);
void test_number(void);
void test_nvim_parsers(void);
void test_path(void);
void test_args(void);
void test_utf8(void);
void test_grapheme(void);
void test_reflow(void);
void test_markdown(void);
void test_regex(void);
void test_substitute(void);
void test_rope(void);
void test_snippet(void);
void test_sort(void);
void test_gitconfig(void);
void test_glob(void);
void test_ignore(void);
void test_fuzzy(void);
void test_selection(void);
void test_changeset(void);
void test_transaction(void);
void test_hash(void);
void test_history(void);
void test_history_log(void);
void test_text(void);
void test_color(void);
void test_column_index(void);
void test_comment(void);
void test_editorconfig(void);
void test_encoding(void);
void test_diff(void);
void test_textobject(void);
void test_autopair(void);
void test_macros(void);
void test_motion(void);
void test_jump_label(void);
void test_virtual_text(void);
void test_decoration(void);
void test_wrap(void);
void test_key(void);
void test_byte_ring(void);
void test_last_line(void);
void test_log(void);
void test_layout(void);
void test_line_edit(void);
void test_line_history(void);
void test_input(void);
void test_grid(void);
void test_clipboard(void);
void test_dylib(void);
void test_file(void);
void test_job(void);
void test_process(void);
void test_os(void);
void test_loop(void);
void test_file_watch(void);
void test_tty(void);
void test_crash(void);
void test_watchdog(void);
void test_recovery(void);
void test_client(void);
void test_diagnostics(void);
void test_workspace_diagnostics(void);
void test_which_key(void);
void test_popup(void);
void test_panel(void);
void test_explorer(void);
void test_oil(void);
void test_menu(void);
void test_snippet_session(void);
void test_language_servers(void);
void test_frame(void);
void test_position(void);
void test_edit(void);
void test_uri(void);
void test_settings(void);
void test_tokens(void);
void test_scope(void);
void test_language(void);
void test_syntax(void);
void test_locals(void);
void test_grammars(void);
void test_highlight(void);
void test_encode(void);
void test_buffers(void);
void test_config(void);
void test_document(void);
void test_jumps(void);
void test_marks(void);
void test_recent_files(void);
void test_undo_log(void);
void test_auto_save(void);
void test_picker_commands(void);
void test_file_load(void);
void test_file_style(void);
void test_file_walk(void);
void test_global_search(void);
void test_grammar_install(void);
void test_keymap(void);
void test_key_reference(void);
void test_editor(void);
void test_editor_commands(void);
void test_registers(void);
void test_search(void);
void test_segments(void);
void test_disk_watch(void);
void test_shell(void);
void test_view(void);
void test_mouse(void);
void test_windows(void);
void test_workspace(void);
void test_git(void);
void test_date(void);
void test_vcs(void);
void test_theme(void);
void test_surround(void);
void test_line_ending(void);
void test_languages_file(void);
void test_tree_select(void);
void test_tree_indent(void);
void test_health(void);
void test_inlay_hints(void);
void test_code_lens(void);
void test_semantic_tokens(void);
void test_topline(void);
void test_interp(void);
void test_plugins(void);
void test_api(void);
void test_api_lsp(void);
void test_api_syntax(void);
void test_plugin_install(void);
void test_examples_pl5(void);
void test_fuzz_corpus(void);
void test_vcs_diff(void);
void test_pty(void);

#endif
