// Finding a language by file name, and loading its grammar and queries
// from runtime directories. The C grammar built with celix is the one
// that is really there; the broken ones are made here.
#include "syntax/language.h"

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/job.h"
#include "platform/loop.h"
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
                             S_INIT("abc123"), S_INIT("sub"), NULL, 0,
                             {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0, {0}, {0}, {0}};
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
    // As a document or a query names one: by name or extension, in any case.
    CHECK(languages_by_alias(&l, S("C")) == c && languages_by_alias(&l, S("h")) == c);
    CHECK(languages_by_alias(&l, S("RS")) == languages_by_name(&l, S("rust")));
    CHECK(languages_by_alias(&l, S("cobol")) == NULL && languages_by_alias(&l, (Str){0}) == NULL);

    // The case of an extension does not matter, unless a language says
    // which case is its own.
    CHECK(languages_for_path(&l, S("FOO.C"), (Str){0}) == c);
    CHECK(languages_for_path(&l, S("Main.Rs"), (Str){0}) == languages_by_name(&l, S("rust")));
    {
        LanguageInfo cxx = {S_INIT("cxx"), S_INIT("C cc"), {0}, {0}, {0}, NULL, 0,
                            {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0, {0}, {0}, {0}};
        Language *cxx_language;
        CHECK(languages_add(&l, &cxx) == CX_OK);
        cxx_language = languages_by_name(&l, S("cxx"));
        CHECK(languages_for_path(&l, S("FOO.C"), (Str){0}) == cxx_language);
        CHECK(languages_for_path(&l, S("foo.c"), (Str){0}) == c);
    }

    // Whole names, and the interpreter of a first line, for files whose
    // extension says nothing.
    {
        LanguageInfo sh = {S_INIT("sh"), S_INIT("sh"), {0}, {0}, {0}, NULL, 0,
                           {0}, {0}, {0}, S_INIT("Makefile .shrc"), S_INIT("sh bash"),
                           S_INIT("shellscript"), {0}, 0, {4, 2, true}, 0, 0, 0, {0}, 0, {0}, {0}, {0}};
        Language *shell;
        CHECK(languages_add(&l, &sh) == CX_OK);
        shell = languages_by_name(&l, S("sh"));
        CHECK(str_eq(shell->id, S("shellscript")));
        CHECK(c && str_eq(c->id, S("c")));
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
    // The C query's conditions are all ones the editor knows, and nothing
    // of the query was left out.
    {
        isize conditions = 0, k;
        for (i = 0; i < c->pattern_count; i++) {
            for (k = 0; k < c->predicates[i].len; k++, conditions++) {
                CHECK(c->predicates[i].items[k].kind != LANGUAGE_PREDICATE_NEVER);
            }
        }
        CHECK(conditions > 10 && c->problems == NULL);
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
    // Its injection query names only languages the editor does not know
    // (printf, doxygen and the like), or its own by "injection.self", which
    // is not done: the query is let go.
    CHECK(c->injections == NULL);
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

    // What a node lies in, and what its text has in it. "none" is ordinary
    // text over what a larger node was given, where a name the editor has
    // no colour for leaves that as it was.
    highlight_with_query(a,
                         S("((identifier) @function (#has-parent? @function function_declarator))\n"
                           "((identifier) @constant (#has-ancestor? @constant return_statement)\n"
                           "  (#not-contains? @constant \"ou\"))\n"
                           "(string_literal) @string\n"
                           "(escape_sequence) @none\n"),
                         SOURCE, &scopes);
    CHECK(scopes != NULL);
    if (!scopes) return;
    CHECK(scopes[strstr(SOURCE, "f(") - SOURCE] == SCOPE_FUNCTION);
    CHECK(scopes[limit] == SCOPE_CONSTANT && scopes[count] == SCOPE_NONE);
    CHECK(scopes[string] == SCOPE_STRING && scopes[string + 2] == SCOPE_NONE &&
          scopes[string + 3] == SCOPE_NONE && scopes[string + 4] == SCOPE_STRING);
    arena_reset(a);

    // A pattern that ranks itself above the rest is drawn whatever the size
    // of its node and wherever it stands; one that ranks itself below gives
    // way to an earlier pattern for the same node.
    highlight_with_query(a,
                         S("((string_literal) @string (#set! priority 105))\n"
                           "(escape_sequence) @escape\n"
                           "(identifier) @variable\n"
                           "((identifier) @constant (#set! \"priority\" 95))\n"),
                         SOURCE, &scopes);
    CHECK(scopes != NULL);
    if (!scopes) return;
    CHECK(scopes[string + 2] == SCOPE_STRING && scopes[limit] == SCOPE_VARIABLE);
    arena_reset(a);
}

// Loads C with BAD_RUNTIME ahead of the real runtime directory, and checks
// what became of its highlight query: how many patterns it has (0 for no
// query at all) and what the load says was left out (`problem` is a part of
// it; NULL for nothing said).
static void load_inheriting(Arena *a, u32 patterns, const char *problem) {
    static Languages l;
    Err err = {0};
    Language *c;

    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add_runtime_dir(&l, S(BAD_RUNTIME)) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    c = languages_by_name(&l, S("c"));
    CHECK(language_load(&l, c, a, &err) == CX_OK && c->state == LANGUAGE_READY);
    CHECK((c->highlights != NULL) == (patterns > 0));
    CHECK(c->highlights == NULL || c->pattern_count == patterns);
    if (problem) {
        CHECK(c->problems != NULL && strstr(c->problems, problem) != NULL);
    } else {
        CHECK(c->problems == NULL);
    }
    languages_destroy(&l);
}

// A query file that names others in its first lines has theirs ahead of
// its own, and so on up. Those named need not be languages.
static void test_language_inheritance(Arena *a) {
    CHECK(write_runtime_file(a, S("queries"), S("base"), S("highlights.scm"), S("(comment) @comment\n")));
    CHECK(write_runtime_file(a, S("queries"), S("mid"), S("highlights.scm"),
                             S("; A comment first.\n;; inherits: base\n\n(string_literal) @string\n")));
    CHECK(write_runtime_file(a, S("queries"), S("c"), S("highlights.scm"),
                             S("; inherits: mid\n(number_literal) @number\n")));
    load_inheriting(a, 3, NULL);

    // A pattern the grammar lacks the node for, in a query it inherits, is
    // left out without a word: the file is written for the grammars it serves.
    CHECK(write_runtime_file(a, S("queries"), S("base"), S("highlights.scm"),
                             S("(comment) @comment\n(no_such_node) @keyword\n")));
    load_inheriting(a, 3, NULL);

    // Several, one of them in brackets: that one counts in the file of the
    // language loaded and not in a file that is itself added to another, and
    // nothing is said if it is not there.
    CHECK(write_runtime_file(a, S("queries"), S("mid"), S("highlights.scm"),
                             S("; inherits: (base)\n(string_literal) @string\n")));
    load_inheriting(a, 2, NULL);
    CHECK(write_runtime_file(a, S("queries"), S("c"), S("highlights.scm"),
                             S("; inherits: mid, (base),(nowhere)\n(number_literal) @number\n")));
    load_inheriting(a, 3, NULL);

    // A line after the first pattern is a comment like any other.
    CHECK(write_runtime_file(a, S("queries"), S("c"), S("highlights.scm"),
                             S("(number_literal) @number\n; inherits: mid\n")));
    load_inheriting(a, 1, NULL);

    // One that is not there is said, and the rest is kept; a circle leaves
    // the language without the query.
    CHECK(write_runtime_file(a, S("queries"), S("c"), S("highlights.scm"),
                             S("; inherits: nowhere\n(number_literal) @number\n")));
    load_inheriting(a, 1, "nowhere");
    CHECK(write_runtime_file(a, S("queries"), S("c"), S("highlights.scm"),
                             S("; inherits: c\n(number_literal) @number\n")));
    load_inheriting(a, 0, "circle");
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
    // Conditions of every kind the editor knows.
    load_with_query(&a,
                    S("((identifier) @a (#eq? @a \"x\"))\n"
                      "((identifier) @a (#not-eq? @a \"x\"))\n"
                      "((identifier) @a (#any-of? @a \"x\" \"y\" \"z\"))\n"
                      "((identifier) @a (#not-match? @a \"^x\"))\n"
                      "((identifier) @a (#set! priority 3))\n"),
                    NULL, 5, LANGUAGE_PREDICATE_ANY_OF);
    load_with_query(&a, S("((identifier) @a (#lua-match? @a \"^%u[%w_]-$\"))\n"), NULL, 1,
                    LANGUAGE_PREDICATE_MATCH);
    load_with_query(&a, S("((identifier) @a (#contains? @a \"x\" \"y\"))\n"), NULL, 1,
                    LANGUAGE_PREDICATE_CONTAINS);
    load_with_query(&a, S("((identifier) @a (#not-has-parent? @a x y))\n"), NULL, 1,
                    LANGUAGE_PREDICATE_HAS_PARENT);
    load_with_query(&a, S("((identifier) @a (#has-ancestor? @a x))\n"), NULL, 1,
                    LANGUAGE_PREDICATE_HAS_ANCESTOR);
    load_with_query(&a, S("((identifier) @a (#not-kind-eq? @a x))\n"), NULL, 1,
                    LANGUAGE_PREDICATE_KIND_EQ);
    // One it does not know is named, and its pattern matches nothing; so
    // is a Lua pattern that has no like.
    load_with_query(&a, S("((identifier) @a (#is-odd? @a x))\n(comment) @comment\n"),
                    "#is-odd?", 2, LANGUAGE_PREDICATE_NEVER);
    load_with_query(&a, S("((identifier) @a (#lua-match? @a \"%b()\"))\n"), "#lua-match?", 1,
                    LANGUAGE_PREDICATE_NEVER);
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

#define HIDDEN_RUNTIME "celix_test_hidden_runtime"

// Loads C with HIDDEN_RUNTIME ahead of the real runtime directory and checks
// what the load says of queries: that it has `expect` in it, or nothing at
// all if that is NULL.
static void load_hidden(Arena *a, const char *expect) {
    static Languages l;
    Err err = {0};
    Language *c;

    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add_runtime_dir(&l, S(HIDDEN_RUNTIME)) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    c = languages_by_name(&l, S("c"));
    CHECK(language_load(&l, c, a, &err) == CX_OK && c->state == LANGUAGE_READY);
    if (expect) {
        CHECK(c->problems != NULL && strstr(c->problems, expect) != NULL);
    } else {
        CHECK(c->problems == NULL);
    }
    languages_destroy(&l);
}

// A query file of the user's that hides the one celix comes with is said so
// when the grammar was built at another commit after the file was last
// changed: told by the library the installer keeps for each commit.
static void test_language_hidden_queries(void) {
    static const Str QUERY = S_INIT(HIDDEN_RUNTIME "/queries/c/highlights.scm");
    static const Str LIBRARY = S_INIT(HIDDEN_RUNTIME "/grammars/c" CX_DYLIB_SUFFIX);
    static const Str BUILT = S_INIT(HIDDEN_RUNTIME "/grammars/c@abc123" CX_DYLIB_SUFFIX);
    Arena a;
    Str grammar;
    Err err = {0};

    CHECK(arena_init(&a, MB(64)) == CX_OK);
    CHECK(test_remove_all(&a, S(HIDDEN_RUNTIME)));
    CHECK(dir_create_all(&a, S(HIDDEN_RUNTIME "/grammars")) == CX_OK);
    CHECK(dir_create_all(&a, S(HIDDEN_RUNTIME "/queries/c")) == CX_OK);
    CHECK(file_read_all(&a, S(TEST_RUNTIME_DIR "/grammars/c" CX_DYLIB_SUFFIX), MB(32), &grammar,
                        &err) == CX_OK);
    CHECK(test_write_file(&a, LIBRARY, grammar));
    CHECK(test_write_file(&a, QUERY, S("(comment) @comment\n")));

    // Written before the commit was built: out of date.
    CHECK(test_write_file_after(&a, BUILT, S("x"), QUERY));
    load_hidden(&a, "highlights.scm hides");
    load_hidden(&a, "built at abc123");
    // Changed since: the user has seen the grammar as it is.
    CHECK(test_write_file_after(&a, QUERY, S("(comment) @comment\n"), BUILT));
    load_hidden(&a, NULL);
    // One the installer wrote, which has its copy beside it, is not the
    // user's to be hidden.
    CHECK(test_write_file(&a, S(HIDDEN_RUNTIME "/queries/c/highlights.scm.installed"),
                          S("(comment) @comment\n")));
    CHECK(test_write_file_after(&a, BUILT, S("x"), QUERY));
    load_hidden(&a, NULL);

    CHECK(test_remove_all(&a, S(HIDDEN_RUNTIME)));
    arena_destroy(&a);
}

static void count_load_wake(void *user) {
    int *wakes = user;
    (*wakes)++;
}

// With an event loop, a language is loaded on a worker: it is LOADING until
// the loop hands the load back, which wakes whoever asked; a load that fails
// passes its error on at the next request, once.
static void test_language_in_background(void) {
    static Languages l;
    Arena a, loop_arena;
    Loop *loop = NULL;
    Err err = {0};
    LanguageBackground background;
    Language *c, *rust;
    int wakes = 0;
    u32 i;
    bool has_keyword = false;

    CHECK(arena_init(&a, MB(8)) == CX_OK && arena_init(&loop_arena, MB(4)) == CX_OK);
    if (loop_create(&loop_arena, &loop, &err) != CX_OK) {
        CHECK(false);
        return;
    }
    background = (LanguageBackground){loop, count_load_wake, &wakes};
    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    c = languages_by_name(&l, S("c"));
    CHECK(language_load_soon(&l, c, &background, &a, &err) == CX_OK);
    CHECK(c->state == LANGUAGE_LOADING && c->highlights == NULL && l.loads_running == 1);
    // Asked again meanwhile, in the background or not, it is left to the worker.
    CHECK(language_load_soon(&l, c, &background, &a, &err) == CX_OK && l.loads_running == 1);
    CHECK(language_load(&l, c, &a, &err) == CX_OK && c->state == LANGUAGE_LOADING);
    CHECK(loop_run(loop) == CX_OK && wakes == 1 && l.loads_running == 0);
    CHECK(c->state == LANGUAGE_READY && c->highlights && c->textobjects && c->locals);
    for (i = 0; i < c->capture_count; i++) has_keyword |= c->capture_scope[i] == SCOPE_KEYWORD;
    CHECK(has_keyword);
    languages_destroy(&l);

    CHECK(write_runtime_file(&a, S("grammars"), (Str){0}, S("rust" CX_DYLIB_SUFFIX),
                             S("not a library\n")));
    languages_init(&l);
    CHECK(test_languages_add(&l));
    CHECK(languages_add_runtime_dir(&l, S(BAD_RUNTIME)) == CX_OK);
    rust = languages_by_name(&l, S("rust"));
    CHECK(language_load_soon(&l, rust, &background, &a, &err) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && wakes == 2 && rust->state == LANGUAGE_BROKEN);
    err = (Err){0};
    CHECK(language_load_soon(&l, rust, &background, &a, &err) == CX_ERR_IO);
    CHECK(strstr(err.msg, "rust") != NULL);
    CHECK(language_load_soon(&l, rust, &background, &a, &err) == CX_OK && l.loads_running == 0);
    languages_destroy(&l);
    CHECK(test_remove_tree(&a, RUNTIME_FILES, ARRAY_COUNT(RUNTIME_FILES)));
    CHECK(loop_run(loop) == CX_OK && job_live_count(loop) == 0);
    loop_destroy(loop);
    arena_destroy(&loop_arena);
    arena_destroy(&a);
}

void test_language(void) {
    test_language_lookup();
    test_language_loading();
    test_language_overrides();
    test_language_hidden_queries();
    test_language_in_background();
}
