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
    ROOT "/build/",
    ROOT "/build/out.o=x",
    ROOT "/src/",
    ROOT "/src/a.c=x",
    ROOT "/src/b.c=x",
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

static void build_tree(Arena *a) {
    usize i;
    for (i = 0; i < ARRAY_COUNT(TREE); i++) {
        const char *entry = TREE[i], *eq = strchr(entry, '=');
        if (eq) {
            CHECK(test_write_file(a, cs(entry, eq - entry), cs(eq + 1, (isize)strlen(eq + 1))));
        } else {
            Status st = dir_create(a, cs(entry, (isize)strlen(entry) - 1));
            CHECK(st == CX_OK || st == CX_ERR_EXISTS);
        }
    }
}

// Children before parents.
static void remove_tree(Arena *a) {
    isize i;
    for (i = (isize)ARRAY_COUNT(TREE) - 1; i >= 0; i--) {
        const char *entry = TREE[i], *eq = strchr(entry, '=');
        Status st = eq ? file_remove(a, cs(entry, eq - entry))
                       : dir_remove(a, cs(entry, (isize)strlen(entry) - 1));
        (void)st;
    }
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
    CHECK(dir_read(a, S(ROOT "/src/"), &list, &err) == CX_OK && list.len == 6);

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

static void test_walk(Arena *a, Arena *scratch) {
    // What is left once hidden entries and ignored ones are gone, each
    // directory in name order.
    static const char *const WANT[] = {
        "README.md",
        "keep.log", // taken back by "!keep.log"
        "main.c",
        "src/a.c",
        "src/b.c",
        "src/gen/hand.c", // taken back by the .ignore in its own directory
        "src/gen/made.h",
        "src/top-only.txt",
        "\xC3\xA9t\xC3\xA9/\xE6\x97\xA5.txt",
    };
    FileWalk walk;
    Err err = {0};
    usize scratch_before = scratch->used;

    CHECK(file_walk(a, scratch, S(ROOT), 1000, NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk_is(&walk, WANT, (isize)ARRAY_COUNT(WANT)) && !walk.truncated);
    CHECK(scratch->used == scratch_before);

    // From further down, the rules of the directories above are not seen:
    // a walk knows only what is at or below its root.
    CHECK(file_walk(a, scratch, S(ROOT "/src/gen"), 1000, NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk.count == 2 && str_eq(walk.paths[0], S("hand.c")) && str_eq(walk.paths[1], S("made.h")));

    // The limit.
    CHECK(file_walk(a, scratch, S(ROOT), 4, NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk_is(&walk, WANT, 4) && walk.truncated);
    CHECK(file_walk(a, scratch, S(ROOT), (isize)ARRAY_COUNT(WANT), NULL, NULL, &walk, &err) == CX_OK);
    CHECK(walk.count == (isize)ARRAY_COUNT(WANT) && !walk.truncated); // exactly enough is not too many

    CHECK(file_walk(a, scratch, S(ROOT "/empty"), 1000, NULL, NULL, &walk, &err) == CX_OK && walk.count == 0);
    err = (Err){0};
    CHECK(file_walk(a, scratch, S(ROOT "/nowhere"), 1000, NULL, NULL, &walk, &err) == CX_ERR_NOT_FOUND);
    CHECK(walk.count == 0 && err.msg[0] != 0 && scratch->used == scratch_before);
}

void test_file_walk(void) {
    Arena a, scratch;
    CHECK(arena_init(&a, MB(16)) == CX_OK && arena_init(&scratch, MB(16)) == CX_OK);
    remove_tree(&scratch); // whatever an earlier run left
    build_tree(&scratch);
    arena_reset(&scratch);
    test_dir_read(&a);
    arena_reset(&a);
    test_walk(&a, &scratch);
    remove_tree(&scratch);
    {
        DirList gone;
        CHECK(dir_read(&a, S(ROOT), &gone, NULL) == CX_ERR_NOT_FOUND); // the tests tidy up after themselves
    }
    arena_destroy(&a);
    arena_destroy(&scratch);
}
