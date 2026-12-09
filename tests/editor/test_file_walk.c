// Listing directories, and walking a project's files past its ignore rules.
#include "editor/file_walk.h"

#include "platform/file.h"

#include "test.h"

#define ROOT "celix_test_walk"

// The tree, as "path" for a directory (ending in '/') or "path=content"
// for a file, in an order that creates parents first.
static const char *const TREE[] = {
    ROOT "/",
    ROOT "/main.c=x",
    ROOT "/README.md=x",
    ROOT "/notes.log=x",
    ROOT "/keep.log=x",
    ROOT "/.hidden=x",
    ROOT "/.gitignore=*.log\n!keep.log\nbuild/\n/top-only.txt\n",
    ROOT "/top-only.txt=x",
    ROOT "/.git/",
    ROOT "/.git/config=x",
    ROOT "/.git/info/",
    ROOT "/.git/info/exclude=*.tmp\n",
    ROOT "/build/",
    ROOT "/build/out.o=x",
    ROOT "/src/",
    ROOT "/src/a.c=x",
    ROOT "/src/b.c=x",
    ROOT "/src/.gitignore=/deep/skip.txt\n",
    ROOT "/src/deep/",
    ROOT "/src/deep/keep.txt=x",
    ROOT "/src/deep/skip.txt=x",
    ROOT "/src/deep/scratch.tmp=x",
    ROOT "/src/top-only.txt=x", // the rule is tied to the top
    ROOT "/src/debug.log=x",
    ROOT "/src/gen/",
    ROOT "/src/gen/.ignore=*.c\n!hand.c\n",
    ROOT "/src/gen/made.c=x",
    ROOT "/src/gen/hand.c=x",
    ROOT "/src/gen/made.h=x",
    ROOT "/src/build/", // "build/" matches at any depth
    ROOT "/src/build/x.c=x",
    ROOT "/empty/",
    ROOT "/\xC3\xA9t\xC3\xA9/",
    ROOT "/\xC3\xA9t\xC3\xA9/\xE6\x97\xA5.txt=x",
};

static Str cs(const char *text, isize len) {
    return (Str){(const u8 *)text, len};
}

static bool has_entry(const DirList *list, const char *name, bool is_dir) {
    isize i;
    for (i = 0; i < list->len; i++) {
        if (str_eq(list->items[i].name, cs(name, (isize)strlen(name)))) {
            return list->items[i].is_dir == is_dir && !list->items[i].is_link;
        }
    }
    return false;
}

static void test_dir_read(Arena *a) {
    DirList list;
    Err err = {0};

    CHECK(dir_read(a, S(ROOT), &list, &err) == CX_OK);
    CHECK(list.len == 12); // everything in it, hidden or not; not "." or ".."
    CHECK(has_entry(&list, "main.c", false) && has_entry(&list, "src", true));
    CHECK(has_entry(&list, ".git", true) && has_entry(&list, ".gitignore", false));
    CHECK(has_entry(&list, "\xC3\xA9t\xC3\xA9", true)); // names are UTF-8
    CHECK(dir_read(a, S(ROOT "/empty"), &list, &err) == CX_OK && list.len == 0);
    // A trailing separator makes no difference.
    CHECK(dir_read(a, S(ROOT "/src/"), &list, &err) == CX_OK && list.len == 8);

    CHECK(dir_read(a, S(ROOT "/nowhere"), &list, &err) == CX_ERR_NOT_FOUND);
    CHECK(list.len == 0 && strstr(err.msg, "nowhere") != NULL);
    CHECK(dir_read(a, S(ROOT "/main.c"), &list, NULL) != CX_OK); // a file is not a directory
    CHECK(dir_read(a, S(""), &list, NULL) != CX_OK);

    CHECK(dir_create(a, S(ROOT "/src")) == CX_ERR_EXISTS);
    CHECK(dir_create(a, S(ROOT "/no/such/parent")) == CX_ERR_NOT_FOUND);
    CHECK(dir_remove(a, S(ROOT "/src")) != CX_OK); // not empty
    CHECK(dir_remove(a, S(ROOT "/nowhere")) == CX_ERR_NOT_FOUND);
}

static bool walk_is(const FileWalk *w, const char *const *want, isize count) {
    isize i;
    bool ok = w->count == count;
    for (i = 0; ok && i < count; i++) {
        ok = str_eq(w->paths[i], cs(want[i], (isize)strlen(want[i])));
    }
    if (!ok) {
        fprintf(stderr, "  walk found %d files:\n", (int)w->count);
        for (i = 0; i < w->count; i++) {
            fprintf(stderr, "    %.*s\n", (int)w->paths[i].len, (const char *)w->paths[i].ptr);
        }
    }
    return ok;
}

static bool walk_has(const FileWalk *w, const char *path) {
    isize i;
    for (i = 0; i < w->count; i++) {
        if (str_eq(w->paths[i], cs(path, (isize)strlen(path)))) return true;
    }
    return false;
}

static void test_walk(Arena *a, Arena *scratch) {
    // What is left once hidden entries and ignored ones are gone, each
    // directory in name order.
    static const char *const WANT[] = {
        "README.md",
        "keep.log", // taken back by "!keep.log"
        "main.c",
        "src/a.c",
        "src/b.c",
        "src/deep/keep.txt", // "*.tmp" is in .git/info/exclude, the other in src/.gitignore
        "src/gen/hand.c", // taken back by the .ignore in its own directory
        "src/gen/made.h",
        "src/top-only.txt",
        "\xC3\xA9t\xC3\xA9/\xE6\x97\xA5.txt",
    };
    FileWalk walk;
    Err err = {0};
    usize scratch_before = scratch->used;

    CHECK(file_walk(a, scratch, S(ROOT), 1000, false, NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk_is(&walk, WANT, (isize)ARRAY_COUNT(WANT)) && !walk.truncated);
    CHECK(scratch->used == scratch_before);

    // Hidden entries on request: the ignore files are listed, .hidden too,
    // and .git never.
    CHECK(file_walk(a, scratch, S(ROOT), 1000, true, NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk.count == (isize)ARRAY_COUNT(WANT) + 4 && walk_has(&walk, ".gitignore") &&
          walk_has(&walk, "src/.gitignore") &&
          walk_has(&walk, ".hidden") && walk_has(&walk, "src/gen/.ignore") &&
          !walk_has(&walk, ".git/config"));

    // From further down, the rules of the directories above, up to the one
    // with .git, still apply, and so do those of .git/info/exclude.
    CHECK(file_walk(a, scratch, S(ROOT "/src/gen"), 1000, false, NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk.count == 2 && str_eq(walk.paths[0], S("hand.c")) && str_eq(walk.paths[1], S("made.h")));
    CHECK(file_walk(a, scratch, S(ROOT "/src/deep"), 1000, false, NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk.count == 1 && str_eq(walk.paths[0], S("keep.txt")));

    // The limit.
    CHECK(file_walk(a, scratch, S(ROOT), 4, false, NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk_is(&walk, WANT, 4) && walk.truncated);
    CHECK(file_walk(a, scratch, S(ROOT), (isize)ARRAY_COUNT(WANT), false, NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk.count == (isize)ARRAY_COUNT(WANT) && !walk.truncated); // exactly enough is not too many

    CHECK(file_walk(a, scratch, S(ROOT "/empty"), 1000, false, NULL, NULL, &walk, &err) == CX_OK && walk.count == 0);
    err = (Err){0};
    CHECK(file_walk(a, scratch, S(ROOT "/nowhere"), 1000, false, NULL, NULL, &walk, &err) == CX_ERR_NOT_FOUND);
    CHECK(walk.count == 0 && err.msg[0] != 0 && scratch->used == scratch_before);
}

void test_file_walk(void) {
    Arena a, scratch;
    CHECK(arena_init(&a, MB(16)) == CX_OK && arena_init(&scratch, MB(16)) == CX_OK);
    test_remove_tree(&scratch, TREE, ARRAY_COUNT(TREE)); // whatever an earlier run left
    CHECK(test_make_tree(&scratch, TREE, ARRAY_COUNT(TREE)));
    arena_reset(&scratch);
    test_dir_read(&a);
    arena_reset(&a);
    test_walk(&a, &scratch);
    CHECK(test_remove_tree(&scratch, TREE, ARRAY_COUNT(TREE)));
    {
        DirList gone;
        CHECK(dir_read(&a, S(ROOT), &gone, NULL) == CX_ERR_NOT_FOUND); // the tests tidy up after themselves
    }
    arena_destroy(&a);
    arena_destroy(&scratch);
}
