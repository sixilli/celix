#include "core/ignore.h"

#include "test.h"

static bool ignored(const IgnoreSet *set, const char *path, bool is_dir) {
    return ignore_matches(set, (Str){(const u8 *)path, (isize)strlen(path)}, is_dir);
}

void test_ignore(void) {
    Arena a;
    IgnoreSet set = {0};
    isize top_rules;

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    CHECK(!ignored(&set, "anything", false)); // no rules, nothing ignored

    CHECK(ignore_add(&a, &set, S(""),
                     S("# build output\n"
                       "\n"
                       "*.o\n"
                       "build/\n"
                       "/TODO\n"
                       "docs/*.pdf\n"
                       "logs/**/debug.log\n"
                       "*.log\r\n"        // a file with Windows line endings
                       "!keep.log\n"
                       "trailing   \n"    // spaces at the end do not count
                       "\\#literal\n"     // an escaped '#' is not a comment
                       "\\!bang\n"
                       "   \n"
                       "last")) == CX_OK); // no line break at the end
    CHECK(set.len == 11);

    // A name with no slash: anywhere.
    CHECK(ignored(&set, "a.o", false) && ignored(&set, "src/core/a.o", false));
    CHECK(!ignored(&set, "a.c", false) && !ignored(&set, "a.o.c", false));
    // A trailing slash: directories only, anywhere.
    CHECK(ignored(&set, "build", true) && ignored(&set, "sub/build", true));
    CHECK(!ignored(&set, "build", false) && !ignored(&set, "builder", true));
    // A leading slash: here only.
    CHECK(ignored(&set, "TODO", false) && !ignored(&set, "sub/TODO", false));
    // A slash in the middle: relative to here.
    CHECK(ignored(&set, "docs/a.pdf", false) && !ignored(&set, "x/docs/a.pdf", false));
    CHECK(!ignored(&set, "docs/sub/a.pdf", false));
    CHECK(ignored(&set, "logs/debug.log", false) && ignored(&set, "logs/a/b/debug.log", false));
    // The last rule that matches decides.
    CHECK(ignored(&set, "x.log", false) && !ignored(&set, "keep.log", false));
    CHECK(!ignored(&set, "sub/keep.log", false));
    CHECK(ignored(&set, "trailing", false) && ignored(&set, "#literal", false));
    CHECK(ignored(&set, "!bang", false) && ignored(&set, "last", false));

    // An ignore file further down: its rules hold below it and not beside
    // it, and can take back what the top one said.
    top_rules = set.len;
    CHECK(ignore_add(&a, &set, S("src/gen"), S("*.c\n/only-here\n!special.o\nsub/x\n")) == CX_OK);
    CHECK(ignored(&set, "src/gen/a.c", false) && ignored(&set, "src/gen/deep/a.c", false));
    CHECK(!ignored(&set, "src/a.c", false) && !ignored(&set, "src/generic/a.c", false));
    CHECK(!ignored(&set, "src/gen", true)); // the directory itself is not "below"
    CHECK(ignored(&set, "src/gen/only-here", false) && !ignored(&set, "src/gen/x/only-here", false));
    CHECK(!ignored(&set, "only-here", false));
    CHECK(!ignored(&set, "src/gen/special.o", false) && ignored(&set, "src/special.o", false));
    CHECK(ignored(&set, "src/gen/sub/x", false) && !ignored(&set, "src/gen/a/sub/x", false));

    // Leaving that directory: its rules go.
    set.len = top_rules;
    CHECK(!ignored(&set, "src/gen/a.c", false) && ignored(&set, "src/gen/special.o", false));

    arena_destroy(&a);
}
