#include "core/git.h"

#include "core/str.h"
#include "test.h"

static void test_git_status(void) {
    Str data = S(" M src/a.c\0"
                 "A  new file.txt\0"
                 " D gone.c\0"
                 "R  new/name.c\0old/name.c\0"
                 "?? caf\xc3\xa9 \xe2\x82\xac.txt\0"
                 "UU both.c\0"
                 "AA both_added.c\0"
                 "MM staged_and_edited.c\0"
                 "AD added_then_removed.c\0"
                 " T mode_changed.c\0");
    static const GitChangeKind KINDS[] = {
        GIT_CHANGE_MODIFIED, GIT_CHANGE_ADDED,      GIT_CHANGE_DELETED,  GIT_CHANGE_RENAMED,
        GIT_CHANGE_UNTRACKED, GIT_CHANGE_CONFLICTED, GIT_CHANGE_CONFLICTED, GIT_CHANGE_MODIFIED,
        GIT_CHANGE_DELETED,  GIT_CHANGE_MODIFIED,
    };
    static const Str PATHS[] = {
        S_INIT("src/a.c"),         S_INIT("new file.txt"),
        S_INIT("gone.c"),          S_INIT("new/name.c"),
        S_INIT("caf\xc3\xa9 \xe2\x82\xac.txt"), S_INIT("both.c"),
        S_INIT("both_added.c"),    S_INIT("staged_and_edited.c"),
        S_INIT("added_then_removed.c"), S_INIT("mode_changed.c"),
    };
    GitChange c;
    isize at = 0, i;

    for (i = 0; i < (isize)ARRAY_COUNT(KINDS); i++) {
        CHECK(git_status_next(data, &at, &c) == CX_OK);
        CHECK(c.kind == KINDS[i] && str_eq(c.path, PATHS[i]));
    }
    CHECK(git_status_next(data, &at, &c) == CX_OK && c.path.len == 0 && at == data.len);

    at = 0;
    CHECK(git_status_next(S(" M a.c"), &at, &c) == CX_ERR_INVALID_ARG);
    CHECK(at == 0 && c.path.len == 0);
    CHECK(git_status_next(S("M"), &at, &c) == CX_ERR_INVALID_ARG);
    CHECK(git_status_next(S("M  \0"), &at, &c) == CX_ERR_INVALID_ARG);
    CHECK(git_status_next(S("MMa.c\0"), &at, &c) == CX_ERR_INVALID_ARG);
    CHECK(git_status_next(S("R  new.c\0"), &at, &c) == CX_ERR_INVALID_ARG && at == 0);
}

static void test_git_head(void) {
    Str name, dir;
    bool detached;

    CHECK(git_head_parse(S("ref: refs/heads/main\n"), &name, &detached) == CX_OK);
    CHECK(str_eq(name, S("main")) && !detached);
    CHECK(git_head_parse(S("ref: refs/heads/feature/x y\n"), &name, &detached) == CX_OK);
    CHECK(str_eq(name, S("feature/x y")));
    CHECK(git_head_parse(S("ref: refs/remotes/origin/main\n"), &name, &detached) == CX_OK);
    CHECK(str_eq(name, S("remotes/origin/main")));
    CHECK(git_head_parse(S("0123456789abcdef0123456789ABCDEF01234567\n"), &name, &detached) ==
          CX_OK);
    CHECK(str_eq(name, S("0123456")) && detached);
    CHECK(git_head_parse(S("ref: \n"), &name, &detached) == CX_ERR_INVALID_ARG);
    CHECK(name.len == 0 && !detached);
    CHECK(git_head_parse(S("not a head"), &name, &detached) == CX_ERR_INVALID_ARG);
    CHECK(git_head_parse(S("0123456789abcdef0123456789ABCDEF0123456g"), &name, &detached) ==
          CX_ERR_INVALID_ARG);

    CHECK(git_dir_pointer(S("gitdir: ../.git/modules/sub\n"), &dir) == CX_OK);
    CHECK(str_eq(dir, S("../.git/modules/sub")));
    CHECK(git_dir_pointer(S("gitdir: /r/.git/worktrees/w x\r\n"), &dir) == CX_OK);
    CHECK(str_eq(dir, S("/r/.git/worktrees/w x")));
    CHECK(git_dir_pointer(S("gitdir:\n"), &dir) == CX_ERR_INVALID_ARG && dir.len == 0);
    CHECK(git_dir_pointer(S("something else"), &dir) == CX_ERR_INVALID_ARG);
}

// The ref a HEAD points to, or the commit it holds; a ref found in
// packed-refs past its comment and peeled lines.
static void test_git_refs(void) {
    static const char ID[] = "0123456789abcdef0123456789abcdef01234567";
    Str packed = S("# pack-refs with: peeled fully-peeled sorted \n"
                   "1111111111111111111111111111111111111111 refs/heads/mainline\n"
                   "0123456789abcdef0123456789abcdef01234567 refs/heads/main\r\n"
                   "^2222222222222222222222222222222222222222\n");
    Str ref, id;

    CHECK(git_ref_read(S("ref: refs/heads/main\n"), &ref, &id) == CX_OK);
    CHECK(str_eq(ref, S("refs/heads/main")) && id.len == 0);
    CHECK(git_ref_read(str_from_cstr(ID), &ref, &id) == CX_OK);
    CHECK(ref.len == 0 && str_eq(id, str_from_cstr(ID)));
    CHECK(git_ref_read(S("0123"), &ref, &id) == CX_ERR_INVALID_ARG && ref.len == 0 && id.len == 0);

    CHECK(git_packed_ref(packed, S("refs/heads/main"), &id) == CX_OK);
    CHECK(str_eq(id, str_from_cstr(ID)));
    CHECK(git_packed_ref(packed, S("refs/heads/mai"), &id) == CX_ERR_NOT_FOUND && id.len == 0);
    CHECK(git_packed_ref(S("xyz refs/heads/main\n"), S("refs/heads/main"), &id) ==
          CX_ERR_INVALID_ARG);
}

// The header of the first line of `git blame --porcelain`, not the line's
// own text even when it looks like a key.
static void test_git_blame(void) {
    Str data = S("0123456789abcdef0123456789abcdef01234567 3 3 1\n"
                 "author Ann Example\n"
                 "author-mail <ann@example.invalid>\n"
                 "author-time 1700000000\n"
                 "author-tz -0130\n"
                 "committer Bob\n"
                 "summary Fix the thing\n"
                 "previous 1111111111111111111111111111111111111111 a.c\n"
                 "filename a.c\n"
                 "\tsummary of the line\n");
    GitBlame b;

    CHECK(git_blame_parse(data, &b) == CX_OK);
    CHECK(str_eq(b.id, S("0123456789abcdef0123456789abcdef01234567")));
    CHECK(str_eq(b.author, S("Ann Example")) && str_eq(b.summary, S("Fix the thing")));
    CHECK(b.time == 1700000000 && b.offset == -(3600 + 30 * 60));

    CHECK(git_blame_parse(S("0123 3 3 1\nauthor A\n"), &b) == CX_ERR_INVALID_ARG && b.id.len == 0);
    CHECK(git_blame_parse(S("0123456789abcdef0123456789abcdef01234567 3 3 1\n"
                            "author A\nauthor-time 17x\nauthor-tz +0000\nsummary s\n"),
                          &b) == CX_ERR_INVALID_ARG);
}

void test_git(void) {
    test_git_status();
    test_git_head();
    test_git_refs();
    test_git_blame();
}
