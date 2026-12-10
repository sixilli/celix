// Installing a grammar: building one from source that is already there,
// and fetching one from a git repository. Nothing here touches the
// network: the repository is one made on the spot. What is built is a
// stand-in for a grammar, a library with the one function a grammar has,
// which is all the installer can know about.
//
// Needs a C compiler for the building and git for the fetching; without
// one or the other, that part says so and is passed over.
#include "editor/grammar_install.h"

#include "core/str.h"
#include "core/path.h"
#include "core/strbuf.h"
#include "platform/dylib.h"
#include "platform/file.h"
#include "platform/os.h"

#include "test.h"

#define ROOT "celix_grammar_test"
#define RUNTIME ROOT "/runtime"
#define SOURCES ROOT "/sources"
#define ORIGIN ROOT "/origin"

static const char PARSER[] = "#ifdef _WIN32\n"
                             "__declspec(dllexport)\n"
                             "#endif\n"
                             "const void *tree_sitter_tiny(void) { return 0; }\n";
static const char QUERY[] = "(comment) @comment\n";

typedef struct Outcome {
    int calls;
    Status st;
    char message[400];
} Outcome;

static void on_done(void *user, Language *language, Status st, const char *message) {
    Outcome *o = user;
    (void)language;
    o->calls++;
    o->st = st;
    snprintf(o->message, sizeof o->message, "%s", message);
}

static const char *const ROOT_DIRS[] = {ROOT "/"};
static const char *const SOURCE_DIRS[] = {SOURCES "/", SOURCES "/tiny/", SOURCES "/tiny/src/",
                                          SOURCES "/tiny/queries/"};
static const char *const ORIGIN_DIRS[] = {ORIGIN "/", ORIGIN "/inner/", ORIGIN "/inner/src/",
                                          ORIGIN "/queries/"};

static bool write_file(Arena *a, const char *path, const char *text) {
    return test_write_file(a, str_from_cstr(path),
                           str_from_cstr(text));
}

static bool exists(Arena *a, const char *path) {
    return file_exists(a, str_from_cstr(path));
}

// Removes everything below `path`, and it. For the test's own directory
// only: what a compiler and git leave behind is not known file by file.
static void remove_tree(Arena *a, Str path) {
    ArenaMark mark = arena_mark(a);
    DirList list;
    isize i;
    Status st;
    if (dir_read(a, path, &list, NULL) == CX_OK) {
        for (i = 0; i < list.len; i++) {
            Str child;
            if (path_join(a, path, list.items[i].name, &child) != CX_OK) break;
            if (list.items[i].is_dir) {
                remove_tree(a, child);
            } else {
                st = file_remove(a, child);
                if (st != CX_OK) fprintf(stderr, "  could not remove %.*s\n", (int)child.len, (const char *)child.ptr);
            }
        }
    }
    st = dir_remove(a, path);
    (void)st; // reported, if it matters, by the checks that follow
    arena_rewind(mark);
}

// Runs a program to its end; true if it ended with 0.
typedef struct Ran {
    bool ended;
    i64 code;
} Ran;

static void ran_exit(void *user, i64 code, bool killed) {
    Ran *r = user;
    r->ended = true;
    r->code = killed ? -1 : code;
}

static bool run_in(Loop *loop, Arena *a, const char *cwd, const Str *args, isize count) {
    ProcessOptions o = {0};
    Ran ran = {false, 0};
    Err err = {0};
    o.args = args;
    o.arg_count = count;
    o.cwd = str_from_cstr(cwd);
    o.on_exit = ran_exit;
    o.user = &ran;
    if (process_spawn(loop, a, &o, NULL, &err) != CX_OK) return false;
    return loop_run(loop) == CX_OK && ran.ended && ran.code == 0;
}

static void test_grammar_build(Loop *loop, Arena *a, Languages *languages) {
    static GrammarInstall g;
    Outcome o = {0};
    Language *tiny = languages_by_name(languages, S("tiny"));
    Dylib lib = {0};
    Err err = {0};
    Str text;

    // Source that is there already (as after a fetch): built, and its
    // query put in place.
    CHECK(test_make_tree(a, SOURCE_DIRS, ARRAY_COUNT(SOURCE_DIRS)));
    CHECK(write_file(a, SOURCES "/tiny/src/parser.c", PARSER));
    CHECK(write_file(a, SOURCES "/tiny/queries/highlights.scm", QUERY));
    CHECK(write_file(a, SOURCES "/tiny/queries/highlights-extra.scm", "(string) @string\n"));
    CHECK(write_file(a, SOURCES "/tiny/queries/textobjects.scm", "(comment) @comment.around\n"));
    CHECK(grammar_install_start(&g, loop, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD, on_done, &o) ==
          CX_OK);
    if (o.calls == 1 && o.st == CX_ERR_NOT_FOUND && strstr(o.message, "C compiler")) {
        fprintf(stderr, "  (no C compiler found: building a grammar not tested)\n");
        grammar_install_destroy(&g);
        return;
    }
    // Another may not start while one runs.
    CHECK(g.running && o.calls == 0);
    CHECK(grammar_install_start(&g, loop, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD, on_done, &o) ==
          CX_ERR_BUSY);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(o.calls == 1 && o.st == CX_OK && !g.running && strstr(o.message, "tiny: built") != NULL);
    if (o.st != CX_OK) fprintf(stderr, "  %s\n", o.message);
    // What was built is a library with the grammar's function in it.
    CHECK(dylib_open(a, S(RUNTIME "/grammars/tiny" CX_DYLIB_SUFFIX), &lib, &err) == CX_OK);
    CHECK(dylib_function(lib, "tree_sitter_tiny") != NULL);
    dylib_close(&lib);
    // Every query file of the repository is put in place; the extra
    // highlight queries are part of the highlight query.
    CHECK(test_read_file(a, S(RUNTIME "/queries/tiny/highlights.scm"), &text));
    CHECK(str_eq(text, S("(comment) @comment\n\n(string) @string\n")));
    CHECK(test_file_is(a, S(RUNTIME "/queries/tiny/textobjects.scm"), S("(comment) @comment.around\n")));
    CHECK(!exists(a, RUNTIME "/queries/tiny/highlights-extra.scm"));

    // Built again from a newer grammar: the query is replaced, being as
    // it was installed.
    CHECK(write_file(a, SOURCES "/tiny/queries/highlights.scm", "(number) @number\n"));
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD, on_done, &o) ==
          CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
    CHECK(test_file_is(a, S(RUNTIME "/queries/tiny/highlights.scm"), S("(number) @number\n\n(string) @string\n")));

    // Built again: the query that is there is the user's to keep.
    CHECK(write_file(a, RUNTIME "/queries/tiny/highlights.scm", "; mine\n"));
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD, on_done, &o) ==
          CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
    CHECK(test_read_file(a, S(RUNTIME "/queries/tiny/highlights.scm"), &text));
    CHECK(str_eq(text, S("; mine\n")));

    // Source that will not compile: the compiler's last word is passed on.
    CHECK(write_file(a, SOURCES "/tiny/src/parser.c", "this is not C at all;\n"));
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD, on_done, &o) ==
          CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st != CX_OK);
    CHECK(strstr(o.message, "tiny: the compiler failed: ") != NULL);
    CHECK(strlen(o.message) > strlen("tiny: the compiler failed: "));
    CHECK(write_file(a, SOURCES "/tiny/src/parser.c", PARSER));

    // A grammar with a part in C++ is refused, and one with no source
    // says that it has to be fetched.
    CHECK(write_file(a, SOURCES "/tiny/src/scanner.cc", "// C++\n"));
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD, on_done, &o) ==
          CX_OK);
    CHECK(o.calls == 1 && o.st == CX_ERR_UNSUPPORTED && strstr(o.message, "C++") != NULL);
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages_by_name(languages, S("absent")), S(RUNTIME),
                                S(SOURCES), GRAMMAR_BUILD, on_done, &o) == CX_OK);
    CHECK(o.calls == 1 && o.st == CX_ERR_NOT_FOUND && strstr(o.message, "absent: its source is not there"));
    // Nor is there anywhere to fetch one from, if the list does not say.
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages_by_name(languages, S("absent")), S(RUNTIME),
                                S(SOURCES), GRAMMAR_FETCH, on_done, &o) == CX_OK);
    CHECK(o.calls == 1 && o.st == CX_ERR_NOT_FOUND && strstr(o.message, "does not say where"));

    // Stopped while the compiler runs: nothing more is heard of it.
    {
        Status removed = file_remove(a, S(SOURCES "/tiny/src/scanner.cc"));
        CHECK(removed == CX_OK);
    }
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD, on_done, &o) ==
          CX_OK);
    CHECK(g.running);
    grammar_install_stop(&g);
    CHECK(!g.running && loop_run(loop) == CX_OK && o.calls == 0);
    grammar_install_destroy(&g);
    grammar_install_destroy(&g); // harmless twice
}

// A repository made here, with one commit holding the stand-in grammar;
// the list of languages is told of it by that commit's name.
static void test_grammar_fetch(Loop *loop, Arena *a, Languages *languages) {
    static GrammarInstall g;
    Outcome o = {0};
    Str git, head = {0}, cwd = {0}, origin = {0};
    LanguageInfo info = {S_INIT("fetched"), S_INIT("ftd"), {0}, {0}, S_INIT("inner"), {0}, NULL, 0,
                         {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0};
    Language *fetched;

    if (os_find_program(a, S("git" CX_EXE_SUFFIX), &git) != CX_OK) {
        fprintf(stderr, "  (git is not installed: fetching a grammar not tested)\n");
        return;
    }
    CHECK(test_make_tree(a, ORIGIN_DIRS, ARRAY_COUNT(ORIGIN_DIRS)));
    {
        // The grammar is in a directory of the repository, and the
        // queries at its top, as in a repository of several grammars.
        static const char INNER[] = "#ifdef _WIN32\n"
                                    "__declspec(dllexport)\n"
                                    "#endif\n"
                                    "const void *tree_sitter_fetched(void) { return 0; }\n";
        CHECK(write_file(a, ORIGIN "/inner/src/parser.c", INNER));
        CHECK(write_file(a, ORIGIN "/queries/highlights.scm", QUERY));
    }
    {
        Str init[] = {git, S_INIT("init"), S_INIT("--quiet")};
        Str add[] = {git, S_INIT("add"), S_INIT(".")};
        Str commit[] = {git,
                        S_INIT("-c"),
                        S_INIT("user.name=celix test"),
                        S_INIT("-c"),
                        S_INIT("user.email=test@example.invalid"),
                        S_INIT("-c"),
                        S_INIT("commit.gpgsign=false"),
                        S_INIT("commit"),
                        S_INIT("--quiet"),
                        S_INIT("-m"),
                        S_INIT("a grammar")};
        Str detach[] = {git, S_INIT("checkout"), S_INIT("--quiet"), S_INIT("--detach")};
        bool made = run_in(loop, a, ORIGIN, init, 3) && run_in(loop, a, ORIGIN, add, 3) &&
                    run_in(loop, a, ORIGIN, commit, 11) && run_in(loop, a, ORIGIN, detach, 4);
        CHECK(made);
        if (!made) return;
    }
    // Detached, the repository's HEAD file is the commit's name.
    CHECK(test_read_file(a, S(ORIGIN "/.git/HEAD"), &head));
    while (head.len > 0 && head.ptr[head.len - 1] <= ' ') head.len--;
    CHECK(head.len == 40);
    CHECK(os_cwd(a, &cwd) == CX_OK && path_join(a, cwd, S(ORIGIN), &origin) == CX_OK);
    info.source = origin;
    info.rev = head;
    CHECK(languages_add(languages, &info) == CX_OK);
    fetched = languages_by_name(languages, S("fetched"));

    // Fetched: the files of that commit are there, under the name of the language.
    CHECK(grammar_install_start(&g, loop, fetched, S(RUNTIME), (Str){0}, GRAMMAR_FETCH, on_done, &o) ==
          CX_OK);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(o.calls == 1 && o.st == CX_OK && strstr(o.message, "fetched: fetched") != NULL);
    if (o.st != CX_OK) fprintf(stderr, "  %s\n", o.message);
    CHECK(exists(a, RUNTIME "/grammars/sources/fetched/inner/src/parser.c"));
    // Again: it is seen to be there, and git is not run.
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, fetched, S(RUNTIME), (Str){0}, GRAMMAR_FETCH, on_done, &o) ==
          CX_OK);
    CHECK(o.calls == 1 && o.st == CX_OK && strstr(o.message, "already fetched") != NULL);

    // Both steps at once, for a language whose grammar is in a directory
    // of its repository: built from there, with the query from the top.
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, fetched, S(RUNTIME), (Str){0},
                                GRAMMAR_FETCH | GRAMMAR_BUILD, on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1);
    if (o.st == CX_ERR_NOT_FOUND && strstr(o.message, "C compiler")) {
        fprintf(stderr, "  (no C compiler found: building what was fetched not tested)\n");
    } else {
        CHECK(o.st == CX_OK && strstr(o.message, "fetched: built") != NULL);
        CHECK(exists(a, RUNTIME "/grammars/fetched" CX_DYLIB_SUFFIX));
        CHECK(exists(a, RUNTIME "/queries/fetched/highlights.scm"));
    }

    // A commit the repository does not have: git's own words for it.
    info.rev = S("0123456789012345678901234567890123456789");
    info.name = S("nowhere");
    CHECK(languages_add(languages, &info) == CX_OK);
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages_by_name(languages, S("nowhere")), S(RUNTIME),
                                (Str){0}, GRAMMAR_FETCH, on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st != CX_OK);
    CHECK(strstr(o.message, "nowhere: git fetch failed: ") != NULL);
    grammar_install_destroy(&g);
}

void test_grammar_install(void) {
    static Languages languages;
    Arena a, loop_arena;
    Loop *loop = NULL;
    Err err = {0};
    LanguageInfo tiny = {S_INIT("tiny"), S_INIT("tiny"), {0}, {0}, {0}, {0}, NULL, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0};
    LanguageInfo absent = {S_INIT("absent"), S_INIT("abs"), {0}, {0}, {0}, {0}, NULL, 0,
                           {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0};

    CHECK(arena_init(&a, MB(64)) == CX_OK && arena_init(&loop_arena, MB(4)) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (!loop) return;
    languages_init(&languages);
    CHECK(languages_add(&languages, &tiny) == CX_OK && languages_add(&languages, &absent) == CX_OK);
    remove_tree(&a, S(ROOT)); // whatever an earlier run left
    CHECK(test_make_tree(&a, ROOT_DIRS, ARRAY_COUNT(ROOT_DIRS)));

    test_grammar_build(loop, &a, &languages);
    test_grammar_fetch(loop, &a, &languages);

    remove_tree(&a, S(ROOT));
    CHECK(!dir_exists(&a, S(ROOT)));
    CHECK(process_live_count(loop) == 0);
    languages_destroy(&languages);
    loop_destroy(loop);
    arena_destroy(&loop_arena);
    arena_destroy(&a);
}
