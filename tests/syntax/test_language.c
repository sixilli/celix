// Finding a language by file name, and loading its grammar and queries
// from runtime directories. The C grammar built with celix is the one
// that is really there; the broken ones are made here.
#include "syntax/language.h"

#include "core/path.h"
#include "platform/file.h"
#include "syntax/scope.h"

#include "test.h"

#define BAD_RUNTIME "celix_test_runtime"

static void test_language_lookup(void) {
    static Languages l;
    Language *c;

    languages_init(&l);
    CHECK(l.count == 0 && l.arena.base == NULL); // nothing reserved, nothing known
    CHECK(languages_for_path(&l, S("rope.c")) == NULL && languages_by_name(&l, S("c")) == NULL);
    CHECK(test_languages_add(&l) && l.count == 2);
    // Said again of a language that is known, it is the same language
    // with new things said of it.
    {
        LanguageInfo more = {S_INIT("c"), S_INIT("c h inc"), S_INIT("https://example.invalid/c"),
                             S_INIT("abc123"), S_INIT("sub"), S_INIT(""), NULL, 0};
        Language *before = languages_by_name(&l, S("c"));
        CHECK(languages_add(&l, &more) == CX_OK && l.count == 2);
        CHECK(languages_by_name(&l, S("c")) == before && languages_for_path(&l, S("x.inc")) == before);
        CHECK(strcmp(before->source, "https://example.invalid/c") == 0);
        CHECK(strcmp(before->rev, "abc123") == 0 && strcmp(before->path, "sub") == 0);
        more.name = (Str){0};
        CHECK(languages_add(&l, &more) == CX_ERR_INVALID_ARG);
    }
    c = languages_for_path(&l, S("src/core/rope.c"));
    CHECK(c && strcmp(c->name, "c") == 0 && c->state == LANGUAGE_UNLOADED);
    CHECK(languages_for_path(&l, S("rope.h")) == c);
    CHECK(languages_for_path(&l, S("C:/x.y/main.rs")) == languages_by_name(&l, S("rust")));
    CHECK(languages_for_path(&l, S("README")) == NULL);
    CHECK(languages_for_path(&l, S("notes.unknown")) == NULL);
    CHECK(languages_for_path(&l, S("c")) == NULL);     // a name, not an extension
    CHECK(languages_for_path(&l, S("dir.c/")) == NULL); // a directory
    CHECK(languages_for_path(&l, S(".c")) == NULL);    // a hidden file called "c"
    CHECK(languages_for_path(&l, (Str){0}) == NULL);
    CHECK(languages_by_name(&l, S("c")) == c && languages_by_name(&l, S("cobol")) == NULL);
    languages_destroy(&l);
    languages_destroy(&l); // harmless twice
}

static void test_language_loading(void) {
    static Languages l;
    Arena a;
    Err err = {0};
    Language *c, *rust;
    usize used;
    u32 i;
    bool has_keyword = false;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    used = a.used;

    // With nowhere to look, a language is missing, and that is not an error.
    languages_init(&l);
    CHECK(test_languages_add(&l));
    c = languages_by_name(&l, S("c"));
    CHECK(language_load(&l, c, &a, &err) == CX_OK && c->state == LANGUAGE_MISSING);
    CHECK(c->grammar == NULL && a.used == used);
    languages_destroy(&l);

    // From the runtime directory of the build. A directory that does not
    // exist, added first, is passed over.
    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add_runtime_dir(&l, S("celix_no_such_runtime")) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    c = languages_by_name(&l, S("c"));
    rust = languages_by_name(&l, S("rust"));
    CHECK(language_load(&l, c, &a, &err) == CX_OK && c->state == LANGUAGE_READY);
    CHECK(a.used == used);
    CHECK(c->grammar != NULL && c->highlights != NULL);
    CHECK(c->capture_count > 5 && c->pattern_count > 20);
    for (i = 0; i < c->capture_count; i++) has_keyword |= c->capture_scope[i] == SCOPE_KEYWORD;
    CHECK(has_keyword);
    // The C query's one condition: "(#match? @constant ...)".
    {
        isize conditions = 0;
        for (i = 0; i < c->pattern_count; i++) {
            if (c->predicates[i].len == 0) continue;
            conditions += c->predicates[i].len;
            CHECK(c->predicates[i].items[0].kind == LANGUAGE_PREDICATE_MATCH);
            CHECK(!c->predicates[i].items[0].negated);
        }
        CHECK(conditions == 1);
    }
    // Its text objects are loaded with it: each form of each object the
    // query marks has a capture that says so, and no capture says anything
    // out of range.
    {
        u32 n = c->object_capture_count;
        bool function_around = false, function_inside = false, comment_around = false;
        CHECK(c->textobjects != NULL && c->object_capture != NULL && n >= 6);
        for (i = 0; i < n; i++) {
            u8 code = c->object_capture[i];
            CHECK(code <= 2 * LANGUAGE_OBJECT_COUNT);
            function_around |= code == 1 + 2 * LANGUAGE_OBJECT_FUNCTION;
            function_inside |= code == 2 + 2 * LANGUAGE_OBJECT_FUNCTION;
            comment_around |= code == 1 + 2 * LANGUAGE_OBJECT_COMMENT;
        }
        CHECK(function_around && function_inside && comment_around);
    }
    // Again does nothing; a language with no grammar there is missing.
    CHECK(language_load(&l, c, &a, &err) == CX_OK && c->state == LANGUAGE_READY);
    CHECK(language_load(&l, rust, &a, &err) == CX_OK && rust->state == LANGUAGE_MISSING);
    // Only so many places to look.
    CHECK(languages_add_runtime_dir(&l, S("three")) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S("four")) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S("five")) == CX_ERR_OVERFLOW);
    languages_destroy(&l);
    arena_destroy(&a);
}

// Writes `content` to BAD_RUNTIME/<dir>/<sub>/<name>, making the directories.
static bool write_runtime_file(Arena *a, Str dir, Str sub, Str name, Str content) {
    Str path;
    Status st = dir_create(a, S(BAD_RUNTIME));
    if (st != CX_OK && st != CX_ERR_EXISTS) return false;
    if (path_join(a, S(BAD_RUNTIME), dir, &path) != CX_OK) return false;
    st = dir_create(a, path);
    if (st != CX_OK && st != CX_ERR_EXISTS) return false;
    if (sub.len > 0) {
        if (path_join(a, path, sub, &path) != CX_OK) return false;
        st = dir_create(a, path);
        if (st != CX_OK && st != CX_ERR_EXISTS) return false;
    }
    return path_join(a, path, name, &path) == CX_OK && test_write_file(a, path, content);
}

static void remove_runtime(Arena *a) {
    static const char *const FILES[] = {
        BAD_RUNTIME "/queries/c/highlights.scm",
        BAD_RUNTIME "/grammars/rust" CX_DYLIB_SUFFIX,
    };
    static const char *const DIRS[] = {
        BAD_RUNTIME "/queries/c",
        BAD_RUNTIME "/queries",
        BAD_RUNTIME "/grammars",
        BAD_RUNTIME,
    };
    usize i;
    for (i = 0; i < ARRAY_COUNT(FILES); i++) {
        Status st = file_remove(a, (Str){(const u8 *)FILES[i], (isize)strlen(FILES[i])});
        CHECK(st == CX_OK || st == CX_ERR_NOT_FOUND);
    }
    for (i = 0; i < ARRAY_COUNT(DIRS); i++) {
        Status st = dir_remove(a, (Str){(const u8 *)DIRS[i], (isize)strlen(DIRS[i])});
        CHECK(st == CX_OK || st == CX_ERR_NOT_FOUND);
    }
}

// A runtime directory ahead of the real one may replace a single file.
// Here it replaces the C highlight query, with one that `query` gives, and
// the load is expected to end in `want`.
static void load_with_query(Arena *a, Str query, LanguageState want, const char *message) {
    static Languages l;
    Err err = {0};
    Language *c;
    Status st;

    CHECK(write_runtime_file(a, S("queries"), S("c"), S("highlights.scm"), query));
    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add_runtime_dir(&l, S(BAD_RUNTIME)) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    c = languages_by_name(&l, S("c"));
    st = language_load(&l, c, a, &err);
    CHECK(c->state == want);
    CHECK((st == CX_OK) == (want == LANGUAGE_READY));
    if (message) {
        CHECK(strstr(err.msg, message) != NULL);
        if (!strstr(err.msg, message)) fprintf(stderr, "  message is \"%s\"\n", err.msg);
        // Broken stays broken, quietly, and holds on to nothing.
        CHECK(language_load(&l, c, a, &err) == CX_OK && c->state == LANGUAGE_BROKEN);
        CHECK(c->grammar == NULL && c->highlights == NULL && c->lib.handle == NULL);
    }
    languages_destroy(&l);
}

static void test_language_overrides(void) {
    static Languages l;
    Arena a;
    Err err = {0};
    Language *c, *rust;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    remove_runtime(&a); // whatever an earlier run left

    // The user's query is the one used: it has a single pattern.
    load_with_query(&a, S("(comment) @comment\n"), LANGUAGE_READY, NULL);
    // Conditions of every kind the editor knows, and one it does not.
    load_with_query(&a,
                    S("((identifier) @a (#eq? @a \"x\"))\n"
                      "((identifier) @a (#not-eq? @a \"x\"))\n"
                      "((identifier) @a (#any-of? @a \"x\" \"y\" \"z\"))\n"
                      "((identifier) @a (#not-match? @a \"^x\"))\n"
                      "((identifier) @a (#set! priority 3))\n"),
                    LANGUAGE_READY, NULL);
    // Mistakes are reported with the file and the line.
    load_with_query(&a, S("(comment) @comment\n(no_such_node) @keyword\n"), LANGUAGE_BROKEN,
                    "line 2");
    load_with_query(&a, S("(comment @comment\n"), LANGUAGE_BROKEN, "highlights.scm");
    load_with_query(&a, S("((identifier) @a (#match? @a \"(\"))\n"), LANGUAGE_BROKEN,
                    "highlights.scm");
    load_with_query(&a, S("((identifier) @a (#eq? @a))\n"), LANGUAGE_BROKEN, "eq?");
    load_with_query(&a, S("((identifier) @a (#match? @a \"x\" \"y\"))\n"), LANGUAGE_BROKEN,
                    "match?");
    remove_runtime(&a);

    // A grammar file that is not a library.
    CHECK(write_runtime_file(&a, S("grammars"), (Str){0}, S("rust" CX_DYLIB_SUFFIX),
                             S("not a library\n")));
    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add_runtime_dir(&l, S(BAD_RUNTIME)) == CX_OK);
    rust = languages_by_name(&l, S("rust"));
    CHECK(language_load(&l, rust, &a, &err) == CX_ERR_IO && rust->state == LANGUAGE_BROKEN);
    CHECK(strstr(err.msg, "rust") != NULL);
    // And one that is a library, of another language: it lacks the function.
    c = languages_by_name(&l, S("c"));
    CHECK(language_load(&l, c, &a, &err) == CX_OK && c->state == LANGUAGE_MISSING);
    languages_destroy(&l);
    remove_runtime(&a);
    arena_destroy(&a);
}

void test_language(void) {
    test_language_lookup();
    test_language_loading();
    test_language_overrides();
}
