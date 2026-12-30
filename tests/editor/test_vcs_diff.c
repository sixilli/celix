// The diff from git's HEAD: the gutter and the commands that go from change
// to change, against a repository made here, under the build directory.
// Without git, said and passed over.
#include "editor_fixture.h"

#include "platform/file.h"
#include "platform/os.h"

#define ROOT "celix_vcs_diff_test"

// A repository in ROOT with one commit: a.txt holding BASE, and a
// .gitignore that ignores ignored.txt; then untracked.txt and ignored.txt
// beside them. False if any of it fails. Every git command after `init`
// names the repository as the `.git` here, so that none can act on the one
// the build directory is in.
static bool make_repository(Loop *loop, Arena *a) {
    static const char *const FILES[] = {ROOT "/", ROOT "/.gitignore=ignored.txt\n",
                                        ROOT "/a.txt=one\ntwo\nthree\nfour\nfive\nsix\nseven\n"};
    static const char *const LATER[] = {ROOT "/untracked.txt=one\n", ROOT "/ignored.txt=one\n"};
    Str init[] = {S_INIT("git"), S_INIT("init"), S_INIT("--quiet")};
    Str add[] = {S_INIT("git"), S_INIT("--git-dir=.git"), S_INIT("add"), S_INIT("a.txt"),
                 S_INIT(".gitignore")};
    Str commit[] = {S_INIT("git"),
                    S_INIT("--git-dir=.git"),
                    S_INIT("-c"),
                    S_INIT("user.name=celix test"),
                    S_INIT("-c"),
                    S_INIT("user.email=test@example.invalid"),
                    S_INIT("-c"),
                    S_INIT("commit.gpgsign=false"),
                    S_INIT("commit"),
                    S_INIT("--quiet"),
                    S_INIT("-m"),
                    S_INIT("base")};
    return test_make_tree(a, FILES, ARRAY_COUNT(FILES)) && test_run_in(loop, a, ROOT, init, 3) &&
           test_run_in(loop, a, ROOT, add, 5) && test_run_in(loop, a, ROOT, commit, 12) &&
           test_make_tree(a, LATER, ARRAY_COUNT(LATER));
}

// Commits a.txt as it is on disk.
static bool commit_file(Loop *loop, Arena *a) {
    Str commit[] = {S_INIT("git"),
                    S_INIT("--git-dir=.git"),
                    S_INIT("-c"),
                    S_INIT("user.name=celix test"),
                    S_INIT("-c"),
                    S_INIT("user.email=test@example.invalid"),
                    S_INIT("-c"),
                    S_INIT("commit.gpgsign=false"),
                    S_INIT("commit"),
                    S_INIT("--quiet"),
                    S_INIT("-m"),
                    S_INIT("next"),
                    S_INIT("a.txt")};
    return test_run_in(loop, a, ROOT, commit, 13);
}

// An editor 40 by 12 with an event loop, showing `path`, a file in the
// repository whose first line is "one"; its base is asked for at the first
// frame and has come back when this returns.
static bool open_shown(Fixture *f, const char *path) {
    Grid g;
    ViewCursor cursor;
    Err err = {0};
    if (!fixture_start(f) || !fixture_attach_loop(f, NULL, NULL)) return false;
    f->ed.use_version_control = true;
    editor_resize(&f->ed, 40, 12);
    CHECK(editor_open(&f->ed, str_from_cstr(path), &err) == CX_OK);
    // The first frame does not wait for git, and has the column already:
    // the text is where it will stay when git has answered.
    CHECK(draw(f, &g, &cursor) && f->ed.doc->diff.fetch && !f->ed.doc->diff.has_base);
    CHECK(row_is(&g, 0, "    1 one"));
    CHECK(loop_run(f->loop) == CX_OK);
    return true;
}

// Draws a frame, once whatever the last one set going has finished.
static bool settle_and_draw(Fixture *f, Grid *g) {
    ViewCursor cursor;
    return draw(f, g, &cursor) && loop_run(f->loop) == CX_OK && draw(f, g, &cursor);
}

static bool style_at(const Grid *g, i32 x, i32 y, Style want) {
    return style_eq(grid_cell_const(g, x, y)->style, want);
}

// The marks of lines changed, removed before, and added, and how the
// commands go from one to the next.
static void test_marks_and_moves(void) {
    static Fixture f;
    const Theme *t = &f.ed.theme;
    Grid g;
    if (!open_shown(&f, ROOT "/a.txt")) return;

    // The base is there and nothing differs: a column for marks, and none.
    CHECK(settle_and_draw(&f, &g));
    CHECK(row_is(&g, 0, "    1 one"));
    CHECK(f.ed.doc->diff.has_base && f.ed.doc->diff.hunk_count == 0);
    press(&f, "] g");
    CHECK(message_text(&f, "No changes"));

    // "two" changed, "four" taken out, "new" put in after "six".
    press(&f, "g g 3 j x d");
    press(&f, "g g j x c");
    type(&f, "TWO\n");
    press(&f, "esc g g 4 j o");
    type(&f, "new");
    press(&f, "esc");
    CHECK(text_is(&f, "one\nTWO\nthree\nfive\nsix\nnew\nseven\n"));
    CHECK(settle_and_draw(&f, &g));
    CHECK(row_is(&g, 0, "    5 one"));
    CHECK(row_is(&g, 1, " \xE2\x96\x8D  4 TWO") && style_at(&g, 1, 1, t->diff[DIFF_MARK_CHANGED]));
    CHECK(row_is(&g, 2, "    3 three"));
    CHECK(row_is(&g, 3, " \xE2\x96\x94  2 five") && style_at(&g, 1, 3, t->diff[DIFF_MARK_REMOVED]));
    CHECK(row_is(&g, 5, " \xE2\x96\x8D  6 new") && style_at(&g, 1, 5, t->diff[DIFF_MARK_ADDED]));
    CHECK(row_is(&g, 6, "    1 seven"));

    // Next and previous select a hunk's lines, or the line after lines
    // taken out; at the last there is no next.
    press(&f, "g g ] g");
    CHECK(sel_is(&f, "4-8"));
    press(&f, "] g");
    CHECK(sel_is(&f, "14-15"));
    press(&f, "] g");
    CHECK(sel_is(&f, "23-27"));
    press(&f, "] g");
    CHECK(sel_is(&f, "23-27"));
    press(&f, "[ g");
    CHECK(sel_is(&f, "14-15"));
    press(&f, "[ G");
    CHECK(sel_is(&f, "8-4"));
    press(&f, "] G");
    CHECK(sel_is(&f, "23-27"));
    // With a count, that many on; a jump back returns.
    press(&f, "g g 2 ] g");
    CHECK(sel_is(&f, "14-15"));
    press(&f, "C-o");
    CHECK(sel_is(&f, "0-1"));
    // In select mode, the selection reaches to the hunk's end.
    press(&f, "v ] g");
    CHECK(sel_is(&f, "0-8"));
    press(&f, "esc");

    // Saved, the base is as it was; committed and read again, there are
    // no changes, and so no marks.
    command(&f, "w");
    CHECK(settle_and_draw(&f, &g));
    CHECK(row_is(&g, 1, " \xE2\x96\x8D  2 TWO"));
    CHECK(commit_file(f.loop, &f.check));
    command(&f, "reload");
    CHECK(settle_and_draw(&f, &g));
    CHECK(f.ed.doc->diff.has_base && f.ed.doc->diff.hunk_count == 0);
    CHECK(row_is(&g, 1, "    2 TWO"));

    // A diff of a text that has changed since it began is dropped; the
    // next is of the text as it is.
    press(&f, "g g i");
    type(&f, "x");
    press(&f, "esc");
    CHECK(draw(&f, &g, &(ViewCursor){0}));
    {
        int turns = 0;
        while (!f.ed.doc->diff.job && turns++ < 1000) loop_turn(f.loop);
    }
    CHECK(f.ed.doc->diff.job != NULL);
    press(&f, "i");
    type(&f, "y");
    press(&f, "esc");
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.doc->diff.hunks_changes != f.ed.doc->changes && f.ed.doc->diff.hunk_count == 0);
    CHECK(settle_and_draw(&f, &g));
    CHECK(row_has(&g, 0, "\xE2\x96\x8D  1 ") && f.ed.doc->diff.hunk_count == 1);

    // Without the setting, no column; the commands still go.
    command(&f, "set diff-gutter false");
    CHECK(settle_and_draw(&f, &g));
    CHECK(row_is(&g, 1, "   1 TWO"));
    fixture_end(&f);
}

// Each hunk a range touches is put back to HEAD's lines as one undo step,
// whether the diff has caught up with the text or not; a removal at the end
// is touched from the last line.
static void test_reset_change(void) {
    static Fixture f;
    Grid g;
    if (!open_shown(&f, ROOT "/a.txt")) return;
    CHECK(settle_and_draw(&f, &g));
    CHECK(text_is(&f, "one\nTWO\nthree\nfive\nsix\nnew\nseven\n"));

    // Before the diff has run: a line added at the end goes again.
    press(&f, "g g j x c");
    type(&f, "2\n");
    press(&f, "esc g g 3 j x d g g 5 j o");
    type(&f, "end");
    press(&f, "esc space g r");
    CHECK(text_is(&f, "one\n2\nthree\nsix\nnew\nseven\n"));
    press(&f, "space g r");
    CHECK(message_text(&f, "No change under the cursor"));

    // A range over a changed line and the line after a removal: both back,
    // and one undo takes both away again.
    CHECK(settle_and_draw(&f, &g) && f.ed.doc->diff.hunk_count == 2);
    press(&f, "g g j x x x space g r");
    CHECK(text_is(&f, "one\nTWO\nthree\nfive\nsix\nnew\nseven\n"));
    press(&f, "u");
    CHECK(text_is(&f, "one\n2\nthree\nsix\nnew\nseven\n"));

    // From the changed line alone, only its hunk; the last line taken out
    // comes back from the line before, and the removal above stays.
    CHECK(settle_and_draw(&f, &g));
    press(&f, "g g j space g r");
    CHECK(text_is(&f, "one\nTWO\nthree\nsix\nnew\nseven\n"));
    press(&f, "g g 5 j x d g g 4 j space g r");
    CHECK(text_is(&f, "one\nTWO\nthree\nsix\nnew\nseven\n"));

    // A file checked out with CRLF over a base with LF gets its lines back
    // with CRLF.
    CHECK(test_write_file(&f.check, S(ROOT "/a.txt"),
                          S("one\r\nTWO\r\nthree\r\nfive\r\nsix\r\nnew\r\nseven\r\n")));
    fixture_end(&f);
    if (!open_shown(&f, ROOT "/a.txt")) return;
    press(&f, "g g j x x d space g r");
    CHECK(text_is(&f, "one\r\nTWO\r\nthree\r\nfive\r\nsix\r\nnew\r\nseven\r\n"));
    CHECK(test_write_file(&f.check, S(ROOT "/a.txt"),
                          S("one\nTWO\nthree\nfive\nsix\nnew\nseven\n")));
    fixture_end(&f);
}

// The commit that last changed the line under the cursor, found at HEAD
// through the diff; a line that is not there is said without git.
static void test_blame(void) {
    static Fixture f;
    Grid g;
    if (!open_shown(&f, ROOT "/a.txt")) return;
    CHECK(settle_and_draw(&f, &g));
    press(&f, "g g space g b");
    CHECK(f.ed.vcs.blame != NULL && loop_run(f.loop) == CX_OK);
    CHECK(!f.ed.message_is_error && message_text(&f, " celix test ") && message_text(&f, " base"));
    press(&f, "g g o");
    type(&f, "x");
    press(&f, "esc space g b");
    CHECK(f.ed.vcs.blame == NULL && message_text(&f, "Not committed yet"));
    press(&f, "g g 2 j space g b");
    CHECK(loop_run(f.loop) == CX_OK && message_text(&f, " celix test "));
    CHECK(message_text(&f, " next"));
    fixture_end(&f);
}

// HEAD moved outside the editor, with the file on disk as it was: found on
// focus, and the base fetched again; with nothing moved, git is not run.
static void test_head_moved(void) {
    Str pack[] = {S_INIT("git"), S_INIT("--git-dir=.git"), S_INIT("pack-refs"), S_INIT("--all")};
    Str back[] = {S_INIT("git"), S_INIT("--git-dir=.git"), S_INIT("reset"), S_INIT("--soft"),
                  S_INIT("HEAD~1")};
    static Fixture f;
    Grid g;
    if (!open_shown(&f, ROOT "/a.txt")) return;
    CHECK(settle_and_draw(&f, &g) && f.ed.doc->diff.hunk_count == 0);

    editor_focus_gained(&f.ed);
    CHECK(f.ed.doc->diff.asked && !f.ed.doc->diff.fetch);
    // The branch's ref moved into packed-refs: still the same commit.
    CHECK(test_run_in(f.loop, &f.check, ROOT, pack, 4));
    editor_focus_gained(&f.ed);
    CHECK(f.ed.doc->diff.asked && !f.ed.doc->diff.fetch);

    CHECK(test_run_in(f.loop, &f.check, ROOT, back, 5));
    editor_focus_gained(&f.ed);
    CHECK(!f.ed.doc->diff.asked);
    CHECK(settle_and_draw(&f, &g) && settle_and_draw(&f, &g));
    CHECK(f.ed.doc->diff.has_base && f.ed.doc->diff.hunk_count > 0);
    fixture_end(&f);
}

// A file git does not track, and one it ignores: no base, an empty column
// kept where the first frame put it, and nothing said. A scratch buffer: no
// column at all.
static void test_no_base(void) {
    static const char *const PATHS[] = {ROOT "/untracked.txt", ROOT "/ignored.txt"};
    static Fixture f;
    Grid g;
    usize i;
    for (i = 0; i < ARRAY_COUNT(PATHS); i++) {
        if (!open_shown(&f, PATHS[i])) return;
        CHECK(settle_and_draw(&f, &g));
        CHECK(!f.ed.doc->diff.has_base && row_is(&g, 0, "    1 one"));
        CHECK(f.ed.message[0] == 0);
        fixture_end(&f);
    }
    if (!fixture_start(&f) || !fixture_attach_loop(&f, NULL, NULL)) return;
    f.ed.use_version_control = true;
    CHECK(settle_and_draw(&f, &g));
    CHECK(!f.ed.doc->diff.has_base && !f.ed.doc->diff.column);
    press(&f, "] g");
    CHECK(message_text(&f, "No changes"));
    press(&f, "space g r");
    CHECK(message_text(&f, "No version at HEAD"));
    fixture_end(&f);
}

void test_vcs_diff(void) {
    Arena a, loop_arena;
    Loop *loop = NULL;
    Err err = {0};
    Str git;
    bool made;

    CHECK(arena_init(&a, MB(64)) == CX_OK && arena_init(&loop_arena, MB(4)) == CX_OK);
    if (os_find_program(&a, S("git" CX_EXE_SUFFIX), &git) != CX_OK) {
        fprintf(stderr, "  (git is not installed: the diff gutter not tested)\n");
        arena_destroy(&loop_arena);
        arena_destroy(&a);
        return;
    }
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    test_remove_all(&a, S(ROOT)); // whatever an earlier run left
    made = loop && make_repository(loop, &a);
    CHECK(made);
    if (loop) loop_destroy(loop);
    if (made) {
        test_marks_and_moves();
        test_reset_change();
        test_no_base();
        test_blame();
        test_head_moved();
    }
    test_remove_all(&a, S(ROOT));
    CHECK(!dir_exists(&a, S(ROOT)));
    arena_destroy(&loop_arena);
    arena_destroy(&a);
}
