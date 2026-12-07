// Finding the top of a project from a directory inside it.
#include "editor/workspace.h"

#include "core/path.h"
#include "platform/file.h"
#include "platform/os.h"

#include "test.h"

#define TOP "celix_workspace_test"

static void make_dir(Arena *a, const char *path) {
    Status st = dir_create(a, (Str){(const u8 *)path, (isize)strlen(path)});
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
}

static void remove_dir(Arena *a, const char *path) {
    Status st = dir_remove(a, (Str){(const u8 *)path, (isize)strlen(path)});
    CHECK(st == CX_OK || st == CX_ERR_NOT_FOUND);
}

// The full path of `relative`, which is given from the current directory.
static Str full(Arena *a, Str cwd, const char *relative) {
    Str out = {0};
    CHECK(path_join(a, cwd, (Str){(const u8 *)relative, (isize)strlen(relative)}, &out) == CX_OK);
    return out;
}

void test_workspace(void) {
    Arena a, scratch;
    Str cwd, root, deep, top, inner;
    Status st;
    usize used;

    CHECK(arena_init(&a, MB(4)) == CX_OK && arena_init(&scratch, MB(4)) == CX_OK);
    CHECK(os_cwd(&a, &cwd) == CX_OK && cwd.len > 0 && path_is_absolute(cwd));
    CHECK(dir_exists(&scratch, cwd) && !file_exists(&scratch, cwd));
    CHECK(!dir_exists(&scratch, S("celix_no_such_directory")));

    // A tree four deep, with nothing yet to mark any of it as a project.
    // (What is above the test's directory is not ours to arrange: the
    // answers are compared with each other, not with a fixed path.)
    make_dir(&a, TOP);
    make_dir(&a, TOP "/a");
    make_dir(&a, TOP "/a/b");
    make_dir(&a, TOP "/a/b/c");
    top = full(&a, cwd, TOP);
    inner = full(&a, cwd, TOP "/a/b");
    deep = full(&a, cwd, TOP "/a/b/c");
    used = scratch.used;

    // Marked at the top: found from any depth below, and from the top.
    make_dir(&a, TOP "/.celix");
    CHECK(workspace_root(&a, &scratch, deep, &root) == CX_OK && str_eq(root, top));
    CHECK(scratch.used == used);
    CHECK(workspace_root(&a, &scratch, top, &root) == CX_OK && str_eq(root, top));
    // The nearest marker wins. A marker may be a file (as .git is in a
    // worktree).
    CHECK(test_write_file(&a, full(&a, cwd, TOP "/a/b/.git"), S("gitdir: elsewhere\n")));
    CHECK(workspace_root(&a, &scratch, deep, &root) == CX_OK && str_eq(root, inner));
    CHECK(workspace_root(&a, &scratch, full(&a, cwd, TOP "/a"), &root) == CX_OK);
    CHECK(str_eq(root, top));
    st = file_remove(&a, full(&a, cwd, TOP "/a/b/.git"));
    CHECK(st == CX_OK);
    // Each kind of marker.
    remove_dir(&a, TOP "/.celix");
    make_dir(&a, TOP "/a/.hg");
    CHECK(workspace_root(&a, &scratch, deep, &root) == CX_OK);
    CHECK(str_eq(root, full(&a, cwd, TOP "/a")));
    remove_dir(&a, TOP "/a/.hg");
    make_dir(&a, TOP "/a/b/c/.jj");
    CHECK(workspace_root(&a, &scratch, deep, &root) == CX_OK && str_eq(root, deep));
    remove_dir(&a, TOP "/a/b/c/.jj");

    // With no marker in the tree the answer comes from above it, or is the
    // starting directory; either way it is not inside the tree's top, and
    // the walk up ends.
    CHECK(workspace_root(&a, &scratch, deep, &root) == CX_OK);
    CHECK(str_eq(root, deep) || root.len < top.len);
    // A directory that does not exist is its own answer.
    CHECK(workspace_root(&a, &scratch, full(&a, cwd, TOP "/none/such"), &root) == CX_OK);
    CHECK(root.len > 0);
    CHECK(workspace_root(&a, &scratch, (Str){0}, &root) == CX_OK && root.len == 0);

    remove_dir(&a, TOP "/a/b/c");
    remove_dir(&a, TOP "/a/b");
    remove_dir(&a, TOP "/a");
    remove_dir(&a, TOP);
    arena_destroy(&scratch);
    arena_destroy(&a);
}
