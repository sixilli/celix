// Version control: the branch in the status line and the changed-files
// picker, over real git repositories made in the build directory. Needs git;
// without it nothing is tested but the message that says so.
#include "editor/vcs.h"

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define REPO "celix_vcs_repo"
#define LINKED "celix_vcs_linked"
#define BAD "celix_vcs_bad"

static const char *const REPO_TREE[] = {
    REPO "/",
    REPO "/sub/",
    REPO "/keep.txt=keep\n",
    REPO "/edit.txt=one\n",
    REPO "/gone.txt=bye\n",
    REPO "/sub/deep.txt=deep\n",
};

static const char *const BAD_TREE[] = {
    BAD "/",
    BAD "/.git=gitdir: nowhere\n",
};

typedef struct GitRun {
    bool ended;
    i64 code;
} GitRun;

static void git_exited(void *user, i64 code, bool killed) {
    GitRun *run = user;
    run->ended = true;
    run->code = killed ? -1 : code;
}

// The build directory the test started in: every directory it works in is
// named from here, so that git is never run anywhere else.
static Str start_dir;

// Runs git with the words after "git" in `words`, which a NULL ends, in the
// directory `cwd` below the build directory, and waits for it. True if it
// ended with 0.
// Anything but `init` is refused in a directory that is not itself the top of
// a repository: git would otherwise find the one the build directory is in,
// and act on that.
static bool git_in(Fixture *f, const char *cwd, const char *const *words) {
    Str args[16], where, dot_git;
    ProcessOptions o = {0};
    GitRun run = {false, 0};
    Err err = {0};
    isize i;

    if (path_join(&f->check, start_dir, str_from_cstr(cwd), &where) != CX_OK ||
        path_join(&f->check, where, S(".git"), &dot_git) != CX_OK) {
        return false;
    }
    if (strcmp(words[0], "init") != 0 && !dir_exists(&f->check, dot_git) &&
        !file_exists(&f->check, dot_git)) {
        return false;
    }
    args[0] = S("git");
    for (i = 0; words[i]; i++) args[i + 1] = str_from_cstr(words[i]);
    o.args = args;
    o.arg_count = i + 1;
    o.cwd = where;
    o.on_exit = git_exited;
    o.user = &run;
    if (process_spawn(f->loop, &f->check, &o, NULL, &err) != CX_OK) return false;
    return loop_run(f->loop) == CX_OK && run.ended && run.code == 0;
}

#define GIT(f, cwd, ...) git_in(f, cwd, (const char *const[]){__VA_ARGS__, NULL})

static bool has_item(const Fixture *f, const char *want) {
    Str text = str_from_cstr(want);
    isize i;
    for (i = 0; i < f->ed.picker.count; i++) {
        if (str_eq(f->ed.picker.items[i].text, text)) return true;
    }
    return false;
}

static bool branch_is(const Fixture *f, const char *want) {
    return str_eq((Str){f->ed.vcs.branch, f->ed.vcs.branch_len}, str_from_cstr(want));
}

// True if any row of the frame holds `part`.
static bool screen_has(Fixture *f, const char *part) {
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char row[512];
    i32 y;
    if (!draw(f, &g, &cursor)) return false;
    for (y = 0; y < g.height; y++) {
        if (row_text(&g, y, row) && strstr(row, part)) return true;
    }
    return false;
}

// Makes `dir` the current directory, as `:cd` does: below the build
// directory, or with NULL the build directory itself.
static bool enter(Fixture *f, const char *dir) {
    Err err = {0};
    Str where = start_dir;
    return (!dir || path_join(&f->check, start_dir, str_from_cstr(dir), &where) == CX_OK) &&
           os_chdir(&f->check, where, &err) == CX_OK && editor_refresh_cwd(&f->ed) == CX_OK;
}

static void test_vcs_repository(Fixture *f) {
    CHECK(test_make_tree(&f->check, REPO_TREE, ARRAY_COUNT(REPO_TREE)));
    CHECK(GIT(f, REPO, "init", "-q"));
    CHECK(GIT(f, REPO, "symbolic-ref", "HEAD", "refs/heads/trunk"));
    CHECK(GIT(f, REPO, "add", "-A"));
    CHECK(GIT(f, REPO, "-c", "commit.gpgsign=false", "-c", "user.name=t", "-c",
              "user.email=t@example.invalid", "commit", "-q", "-m", "first"));

    // One of each kind of change, and names that are not plain.
    CHECK(test_write_file(&f->check, S(REPO "/edit.txt"), S("two\n")));
    CHECK(file_remove(&f->check, S(REPO "/gone.txt")) == CX_OK);
    CHECK(test_write_file(&f->check, S(REPO "/added.txt"), S("new\n")));
    CHECK(test_write_file(&f->check, S(REPO "/new file.txt"), S("untracked\n")));
    CHECK(test_write_file(&f->check, S(REPO "/sub/caf\xc3\xa9.txt"), S("untracked\n")));
    CHECK(GIT(f, REPO, "add", "added.txt"));
    CHECK(GIT(f, REPO, "mv", "keep.txt", "moved.txt"));

    CHECK(enter(f, REPO));
    editor_resize(&f->ed, 70, 14);

    // The branch is read without a process, and shown while there is room.
    CHECK(vcs_refresh_branch(&f->ed) == CX_OK && branch_is(f, "trunk"));
    CHECK(screen_has(f, "trunk"));
    editor_resize(&f->ed, 26, 14);
    CHECK(!screen_has(f, "trunk"));
    editor_resize(&f->ed, 70, 14);

    // The picker opens empty and fills when git has answered.
    press(f, "space g g");
    CHECK(f->ed.mode == MODE_PICKER && f->ed.picker.count == 0 && f->ed.vcs.run);
    CHECK(strcmp(f->ed.picker.title, "Changed files") == 0);
    CHECK(loop_run(f->loop) == CX_OK && f->ed.vcs.run == NULL);
    CHECK(f->ed.mode == MODE_PICKER && f->ed.picker.count == 6);
    CHECK(has_item(f, "M edit.txt") && has_item(f, "D gone.txt") && has_item(f, "R moved.txt"));
    CHECK(has_item(f, "A added.txt") && has_item(f, "? new file.txt"));
    CHECK(has_item(f, "? sub/caf\xc3\xa9.txt"));
    type(f, "edit");
    press(f, "enter");
    CHECK(f->ed.mode == MODE_NORMAL && f->ed.doc->path.len >= 8);
    CHECK(memcmp(f->ed.doc->path.ptr + f->ed.doc->path.len - 8, "edit.txt", 8) == 0);
    CHECK(text_is(f, "two\n"));

    // A deleted file cannot be opened, and says so.
    press(f, "space g g");
    CHECK(loop_run(f->loop) == CX_OK);
    type(f, "gone");
    press(f, "enter");
    CHECK(f->ed.mode == MODE_NORMAL && f->ed.message_is_error);
    CHECK(message_text(f, "'gone.txt' is deleted"));
    CHECK(f->ed.buffer_count == 2);

    // Leaving the picker while git runs ends the run.
    press(f, "space g g");
    press(f, "esc");
    CHECK(f->ed.mode == MODE_NORMAL && f->ed.vcs.run == NULL);
    CHECK(loop_run(f->loop) == CX_OK && process_live_count(f->loop) == 0);

    // Paths are from the current directory where they are below it.
    CHECK(enter(f, REPO "/sub"));
    press(f, "space g g");
    CHECK(loop_run(f->loop) == CX_OK && f->ed.picker.count == 6);
    CHECK(has_item(f, "? caf\xc3\xa9.txt"));
    press(f, "esc");
    CHECK(vcs_refresh_branch(&f->ed) == CX_OK && branch_is(f, "trunk"));

    // A detached head shows a short commit id; a linked work tree has a
    // `.git` file that points at its own.
    CHECK(enter(f, REPO));
    CHECK(GIT(f, REPO, "checkout", "-q", "--detach"));
    CHECK(vcs_refresh_branch(&f->ed) == CX_OK && f->ed.vcs.branch_len == 7);
    CHECK(GIT(f, REPO, "worktree", "add", "-q", "-b", "linked", ("../" LINKED)));
    CHECK(enter(f, LINKED));
    CHECK(vcs_refresh_branch(&f->ed) == CX_OK && branch_is(f, "linked"));
    // Its new branch is at the commit the detached head is at, the ref kept
    // in the git directory both share.
    {
        VcsHead detached, linked;
        Str repo, here;
        CHECK(path_join(&f->check, start_dir, S(REPO), &repo) == CX_OK);
        CHECK(path_join(&f->check, start_dir, S(LINKED), &here) == CX_OK);
        CHECK(vcs_head(&f->check, repo, &detached) == CX_OK);
        CHECK(vcs_head(&f->check, here, &linked) == CX_OK);
        CHECK(detached.len >= 40 && linked.len == detached.len);
        CHECK(memcmp(linked.bytes, detached.bytes, (usize)linked.len) == 0);
    }

    // Nowhere to look from: no branch, and the picker says why.
    f->ed.cwd = (Str){0};
    CHECK(vcs_refresh_branch(&f->ed) == CX_OK && f->ed.vcs.branch_len == 0);
    CHECK(!screen_has(f, "linked"));
    f->ed.message[0] = 0;
    press(f, "space g g");
    CHECK(f->ed.mode == MODE_NORMAL && f->ed.message_is_error && message_text(f, "not in a git"));

    CHECK(enter(f, NULL));
}

// A `.git` that names nothing: git's own complaint reaches the message line.
static void test_vcs_failure(Fixture *f) {
    CHECK(test_make_tree(&f->check, BAD_TREE, ARRAY_COUNT(BAD_TREE)));
    CHECK(enter(f, BAD));
    CHECK(vcs_refresh_branch(&f->ed) == CX_OK && f->ed.vcs.branch_len == 0);
    press(f, "space g g");
    CHECK(loop_run(f->loop) == CX_OK);
    CHECK(f->ed.mode == MODE_NORMAL && f->ed.message_is_error && message_text(f, "git: "));
    CHECK(enter(f, NULL));
    CHECK(test_remove_tree(&f->check, BAD_TREE, ARRAY_COUNT(BAD_TREE)));
}

void test_vcs(void) {
    static Fixture f; // too big for the stack
    Str git;

    if (!start_with(&f, "here\n")) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    // An editor made for a test looks at no repository unasked, not even with
    // a loop: the build directory is in one whenever celix is built from a
    // checkout, and its branch and files are not the tests' to read.
    {
        Err err = {0};
        Grid g;
        ViewCursor cursor;
        CHECK(test_write_file(&f.check, S("celix_vcs_unasked.txt"), S("x\n")));
        CHECK(editor_open(&f.ed, S("celix_vcs_unasked.txt"), &err) == CX_OK);
        CHECK(vcs_refresh_branch(&f.ed) == CX_OK && f.ed.vcs.branch_len == 0);
        CHECK(draw(&f, &g, &cursor));
        CHECK(!f.ed.doc->diff.asked && process_live_count(f.loop) == 0);
        command(&f, "buffer-close");
        CHECK(f.ed.buffer_count == 1);
        CHECK(file_remove(&f.check, S("celix_vcs_unasked.txt")) == CX_OK);
    }
    f.ed.use_version_control = true;
    if (vcs_find_git(&f.check, &git) != CX_OK) {
        fprintf(stderr, "  (git is not installed: version control not tested)\n");
        press(&f, "space g g");
        CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "git"));
        fixture_end(&f);
        return;
    }
    CHECK(os_cwd(&f.perm, &start_dir) == CX_OK);
    CHECK(test_remove_all(&f.check, S(REPO)) && test_remove_all(&f.check, S(LINKED)));
    test_vcs_repository(&f);
    test_vcs_failure(&f);
    fixture_end(&f);
    {
        Arena a;
        if (arena_init(&a, MB(1)) == CX_OK) {
            CHECK(test_remove_all(&a, S(REPO)) && test_remove_all(&a, S(LINKED)));
            arena_destroy(&a);
        }
    }
}
