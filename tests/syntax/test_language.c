// Finding a language by file name, and loading its grammar and queries
// from runtime directories. The C grammar built with celix is the one
// that is really there; the broken ones are made here.
#include "syntax/language.h"

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "syntax/scope.h"
#include "syntax/syntax.h"

#include "test.h"

#define BAD_RUNTIME "celix_test_runtime"

static void test_language_lookup(void) {
    static Languages l;
    Language *c;

    languages_init(&l);
    CHECK(l.count == 0 && l.arena.base == NULL); // nothing reserved, nothing known
    CHECK(languages_for_path(&l, S("rope.c"), (Str){0}) == NULL && languages_by_name(&l, S("c")) == NULL);
    CHECK(test_languages_add(&l) && l.count == 2);
    // Said again of a language that is known, it is the same language
    // with new things said of it.
    {
        LanguageInfo more = {S_INIT("c"), S_INIT("c h inc"), S_INIT("https://example.invalid/c"),
                             S_INIT("abc123"), S_INIT("sub"), S_INIT(""), NULL, 0,
                             {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0};
        Language *before = languages_by_name(&l, S("c"));
        CHECK(languages_add(&l, &more) == CX_OK && l.count == 2);
        CHECK(languages_by_name(&l, S("c")) == before && languages_for_path(&l, S("x.inc"), (Str){0}) == before);
        CHECK(strcmp(before->source, "https://example.invalid/c") == 0);
        CHECK(strcmp(before->rev, "abc123") == 0 && strcmp(before->path, "sub") == 0);
        more.name = (Str){0};
        CHECK(languages_add(&l, &more) == CX_ERR_INVALID_ARG);
    }
    c = languages_for_path(&l, S("src/core/rope.c"), (Str){0});
    CHECK(c && strcmp(c->name, "c") == 0 && c->state == LANGUAGE_UNLOADED);
    CHECK(languages_for_path(&l, S("rope.h"), (Str){0}) == c);
    CHECK(languages_for_path(&l, S("C:/x.y/main.rs"), (Str){0}) == languages_by_name(&l, S("rust")));
    CHECK(languages_for_path(&l, S("README"), (Str){0}) == NULL);
    CHECK(languages_for_path(&l, S("notes.unknown"), (Str){0}) == NULL);
    CHECK(languages_for_path(&l, S("c"), (Str){0}) == NULL);     // a name, not an extension
    CHECK(languages_for_path(&l, S("dir.c/"), (Str){0}) == NULL); // a directory
    CHECK(languages_for_path(&l, S(".c"), (Str){0}) == NULL);    // a hidden file called "c"
    CHECK(languages_for_path(&l, (Str){0}, (Str){0}) == NULL);
    CHECK(languages_by_name(&l, S("c")) == c && languages_by_name(&l, S("cobol")) == NULL);

    // The case of an extension does not matter, unless a language says
    // which case is its own.
    CHECK(languages_for_path(&l, S("FOO.C"), (Str){0}) == c);
    CHECK(languages_for_path(&l, S("Main.Rs"), (Str){0}) == languages_by_name(&l, S("rust")));
    {
        LanguageInfo cxx = {S_INIT("cxx"), S_INIT("C cc"), {0}, {0}, {0}, {0}, NULL, 0,
                            {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0};
        Language *cxx_language;
        CHECK(languages_add(&l, &cxx) == CX_OK);
        cxx_language = languages_by_name(&l, S("cxx"));
        CHECK(languages_for_path(&l, S("FOO.C"), (Str){0}) == cxx_language);
        CHECK(languages_for_path(&l, S("foo.c"), (Str){0}) == c);
    }

    // Whole names, and the interpreter of a first line, for files whose
    // extension says nothing.
    {
        LanguageInfo sh = {S_INIT("sh"), S_INIT("sh"), {0}, {0}, {0}, {0}, NULL, 0,
                           {0}, {0}, {0}, S_INIT("Makefile .shrc"), S_INIT("sh bash"),
                           S_INIT("shellscript"), {0}, 0, {4, 2, true}, 0};
        Language *shell;
        CHECK(languages_add(&l, &sh) == CX_OK);
        shell = languages_by_name(&l, S("sh"));
        CHECK(str_eq(shell->id, S("shellscript")));
        CHECK(str_eq(c->id, S("c")));
        CHECK(shell->indent.tab_width == 4 && shell->indent.unit == 2 && shell->indent.unit_known);
        CHECK(languages_for_path(&l, S("src/Makefile"), (Str){0}) == shell);
        CHECK(languages_for_path(&l, S("makefile"), (Str){0}) == NULL);
        CHECK(languages_for_path(&l, S("run"), S("#!/bin/sh")) == shell);
        CHECK(languages_for_path(&l, S("run"), S("#!/usr/bin/env bash -e")) == shell);
        CHECK(languages_for_path(&l, S("run"), S("#!/bin/zsh")) == NULL);
        CHECK(languages_for_path(&l, S("run"), S("sh")) == NULL);
        CHECK(languages_for_path(&l, S("run.c"), S("#!/bin/sh")) == c);
    }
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

static const char *const RUNTIME_FILES[] = {
    BAD_RUNTIME "/",
    BAD_RUNTIME "/queries/",
    BAD_RUNTIME "/queries/c/",
    BAD_RUNTIME "/queries/c/highlights.scm=",
    BAD_RUNTIME "/queries/mid/",
    BAD_RUNTIME "/queries/mid/highlights.scm=",
    BAD_RUNTIME "/queries/base/",
    BAD_RUNTIME "/queries/base/highlights.scm=",
    BAD_RUNTIME "/queries/base/textobjects.scm=",
    BAD_RUNTIME "/grammars/",
    BAD_RUNTIME "/grammars/rust" CX_DYLIB_SUFFIX "=",
};

// A runtime directory ahead of the real one may replace a single file.
// Here it replaces the C highlight query, with one that `query` gives. The
// load is not an error whatever the query: the language is READY, its text
// objects are there, and `problem` is a part of what it says was left out
// (NULL if nothing). `patterns` is how many patterns of the query were
// kept; 0 means there is no highlight query. The first pattern's first
// condition is then of kind `kind` (-1 to skip that check).
static void load_with_query(Arena *a, Str query, const char *problem, u32 patterns, int kind) {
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
    CHECK(st == CX_OK && c->state == LANGUAGE_READY);
    CHECK(c->textobjects != NULL);
    CHECK((c->highlights != NULL) == (patterns > 0));
    CHECK(c->highlights == NULL || c->pattern_count == patterns);
    if (problem) {
        CHECK(c->problems != NULL && strstr(c->problems, problem) != NULL);
        if (!c->problems || !strstr(c->problems, problem)) {
            fprintf(stderr, "  problems are \"%s\"\n", c->problems ? c->problems : "(none)");
        }
        CHECK(language_note_problems(c) == c->problems && language_note_problems(c) == NULL);
    } else {
        CHECK(c->problems == NULL && language_note_problems(c) == NULL);
    }
    if (kind >= 0 && patterns > 0) {
        CHECK(c->predicates[0].len > 0 && (int)c->predicates[0].items[0].kind == kind);
    }
    languages_destroy(&l);
}

// The text of `source` is highlighted with the C grammar and the highlight
// query `query`, which replaces the real one. `*out_scopes` is in `a`.
static void highlight_with_query(Arena *a, Str query, const char *source, u8 **out_scopes) {
    static Languages l;
    Arena nodes;
    RopePool pool;
    Rope text;
    Syntax s;
    Err err = {0};
    Language *c;

    *out_scopes = NULL;
    CHECK(write_runtime_file(a, S("queries"), S("c"), S("highlights.scm"), query));
    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add_runtime_dir(&l, S(BAD_RUNTIME)) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    CHECK(arena_init(&nodes, MB(8)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    CHECK(rope_from_str(&pool, str_from_cstr(source), &text) == CX_OK);
    c = languages_by_name(&l, S("c"));
    syntax_init(&s, c);
    CHECK(syntax_update(&s, &l, a, text, 120000, NULL, &err) == CX_OK);
    CHECK(syntax_highlight(&s, a, text, 0, text.len, out_scopes) == CX_OK);
    syntax_destroy(&s);
    rope_release(&text);
    languages_destroy(&l);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
}

// Conditions the editor checks, one it does not know, and a capture that
// has no colour of its own.
static void test_language_conditions(Arena *a) {
    static const char SOURCE[] = "int f(void) { return LIMIT + count; }\n"
                                 "char *s = \"a\\nb\";\n";
    u8 *scopes;
    isize limit, count, string;

    highlight_with_query(a,
                         S("((identifier) @constant (#lua-match? @constant \"^[A-Z]\"))\n"
                           "((identifier) @variable (#bogus? @variable))\n"
                           "(string_literal) @string\n"
                           "(escape_sequence) @embedded\n"),
                         SOURCE, &scopes);
    limit = strstr(SOURCE, "LIMIT") - SOURCE;
    count = strstr(SOURCE, "count") - SOURCE;
    string = strstr(SOURCE, "\"a") - SOURCE;
    CHECK(scopes != NULL);
    if (!scopes) return;
    CHECK(scopes[limit] == SCOPE_CONSTANT && scopes[limit + 4] == SCOPE_CONSTANT);
    CHECK(scopes[count] == SCOPE_NONE && scopes[count + 4] == SCOPE_NONE);
    CHECK(scopes[string] == SCOPE_STRING && scopes[string + 2] == SCOPE_STRING &&
          scopes[string + 3] == SCOPE_STRING && scopes[string + 5] == SCOPE_STRING);
    arena_reset(a);
}

// A language that adds to another's queries gets all of them, and so on up.
// Only the language loaded needs a grammar: the others lend their files.
static void test_language_inheritance(Arena *a) {
    static Languages l;
    LanguageInfo c_info = {.name = S_INIT("c"), .file_types = S_INIT("c h"), .inherits = S_INIT("mid")};
    LanguageInfo mid = {.name = S_INIT("mid"), .inherits = S_INIT("base")};
    LanguageInfo base = {.name = S_INIT("base")};
    Err err = {0};
    Language *c;
    u32 plain_objects;

    CHECK(write_runtime_file(a, S("queries"), S("base"), S("highlights.scm"), S("(comment) @comment\n")));
    CHECK(write_runtime_file(a, S("queries"), S("mid"), S("highlights.scm"), S("(string_literal) @string\n")));
    CHECK(write_runtime_file(a, S("queries"), S("c"), S("highlights.scm"), S("(number_literal) @number\n")));
    CHECK(write_runtime_file(a, S("queries"), S("base"), S("textobjects.scm"),
                             S("(comment) @test.around\n(string_literal) @test.inside\n")));

    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    c = languages_by_name(&l, S("c"));
    CHECK(language_load(&l, c, a, &err) == CX_OK);
    plain_objects = c->object_capture_count;
    languages_destroy(&l);

    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add(&l, &c_info) == CX_OK && languages_add(&l, &mid) == CX_OK &&
          languages_add(&l, &base) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(BAD_RUNTIME)) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    c = languages_by_name(&l, S("c"));
    CHECK(language_load(&l, c, a, &err) == CX_OK && c->state == LANGUAGE_READY);
    // The one query of each of the three, the farthest first; and the text
    // objects of the language that has none of its own, and of the one that has.
    CHECK(c->problems == NULL && c->highlights != NULL && c->pattern_count == 3);
    CHECK(c->textobjects != NULL && c->object_capture_count > plain_objects);
    languages_destroy(&l);

    // A language that adds to one that is not known, and a circle: said, not fatal.
    languages_init(&l);
    CHECK(test_languages_add(&l));
    c_info.inherits = S("nowhere");
    CHECK(languages_add(&l, &c_info) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    c = languages_by_name(&l, S("c"));
    CHECK(language_load(&l, c, a, &err) == CX_OK && c->state == LANGUAGE_READY);
    CHECK(c->highlights == NULL && c->problems && strstr(c->problems, "nowhere") != NULL);
    languages_destroy(&l);

    languages_init(&l);
    CHECK(test_languages_add(&l));
    c_info.inherits = S("c");
    CHECK(languages_add(&l, &c_info) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    c = languages_by_name(&l, S("c"));
    CHECK(language_load(&l, c, a, &err) == CX_OK && c->state == LANGUAGE_READY);
    CHECK(c->highlights == NULL && c->problems && strstr(c->problems, "circle") != NULL);
    languages_destroy(&l);
}

static void test_language_overrides(void) {
    static Languages l;
    Arena a;
    Err err = {0};
    Language *c, *rust;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    test_remove_tree(&a, RUNTIME_FILES, ARRAY_COUNT(RUNTIME_FILES)); // whatever an earlier run left

    // The user's query is the one used: it has a single pattern.
    load_with_query(&a, S("(comment) @comment\n"), NULL, 1, -1);
    // Conditions of every kind the editor knows; "lua-match?" is "match?".
    load_with_query(&a,
                    S("((identifier) @a (#eq? @a \"x\"))\n"
                      "((identifier) @a (#not-eq? @a \"x\"))\n"
                      "((identifier) @a (#any-of? @a \"x\" \"y\" \"z\"))\n"
                      "((identifier) @a (#not-match? @a \"^x\"))\n"
                      "((identifier) @a (#set! priority 3))\n"),
                    NULL, 5, LANGUAGE_PREDICATE_ANY_OF);
    load_with_query(&a, S("((identifier) @a (#lua-match? @a \"^x\"))\n"), NULL, 1,
                    LANGUAGE_PREDICATE_MATCH);
    // One it does not know is named, and its pattern matches nothing.
    load_with_query(&a, S("((identifier) @a (#has-ancestor? @a x))\n(comment) @comment\n"),
                    "#has-ancestor?", 2, LANGUAGE_PREDICATE_NEVER);
    // A pattern the grammar will not take is left out, with its line; the
    // rest is kept.
    load_with_query(&a, S("(comment) @comment\n(no_such_node) @keyword\n"), "line 2", 1, -1);
    load_with_query(&a,
                    S("(no_a) @a\n(comment) @comment\n((no_b) @b (#eq? @b \"x\"))\n"
                      "[\"no_such_token\" (string_literal)] @c\n"),
                    "3 patterns left out", 1, -1);
    // Text that is not a query at all leaves the language without one,
    // and with its text objects.
    load_with_query(&a, S("(comment @comment\n"), "highlights.scm", 0, -1);
    // A condition written wrongly makes its pattern match nothing.
    load_with_query(&a, S("((identifier) @a (#match? @a \"(\"))\n"), "highlights.scm", 1,
                    LANGUAGE_PREDICATE_NEVER);
    load_with_query(&a, S("((identifier) @a (#eq? @a))\n"), "eq?", 1, LANGUAGE_PREDICATE_NEVER);
    load_with_query(&a, S("((identifier) @a (#match? @a \"x\" \"y\"))\n"), "match?", 1,
                    LANGUAGE_PREDICATE_NEVER);
    test_language_conditions(&a);
    test_language_inheritance(&a);
    CHECK(test_remove_tree(&a, RUNTIME_FILES, ARRAY_COUNT(RUNTIME_FILES)));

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
    CHECK(test_remove_tree(&a, RUNTIME_FILES, ARRAY_COUNT(RUNTIME_FILES)));
    arena_destroy(&a);
}

void test_language(void) {
    test_language_lookup();
    test_language_loading();
    test_language_overrides();
}
