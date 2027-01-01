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
#define SHIPPED ROOT "/shipped"

static const char PARSER[] = "_Static_assert(1, \"c11\");\n"
                             "#ifdef _WIN32\n"
                             "__declspec(dllexport)\n"
                             "#endif\n"
                             "const void *tree_sitter_tiny(void) { return 0; }\n";
static const char QUERY[] = "(comment) @comment\n";
static const char CPP_SCANNER[] =
    "struct Scanner { int value; Scanner() : value(7) {} };\n"
    "#ifdef _WIN32\n"
    "#define EXPORT __declspec(dllexport)\n"
    "#else\n"
    "#define EXPORT\n"
    "#endif\n"
    "extern \"C\" EXPORT int tiny_cpp_value(void) { Scanner s; return s.value; }\n";

#define OLD_REV "0123456789abcdef0123456789abcdef01234567"
#define OLD_TAG "0123456789ab"
#define MINE ROOT "/mine"
#define LISTS ROOT "/lists"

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
static const char *const SHIPPED_DIRS[] = {SHIPPED "/", SHIPPED "/queries/",
                                           SHIPPED "/queries/tiny/"};
static const char *const ORIGIN_DIRS[] = {ORIGIN "/", ORIGIN "/inner/", ORIGIN "/inner/src/",
                                          ORIGIN "/queries/"};
static const char *const OLD_DIRS[] = {SOURCES "/old/", SOURCES "/old/.git/", SOURCES "/old/src/"};
static const char *const MINE_DIRS[] = {MINE "/", MINE "/src/", MINE "/queries/"};
static const char *const LISTS_DIRS[] = {LISTS "/", LISTS "/lua/", LISTS "/lua/nvim-treesitter/",
                                         LISTS "/runtime/", LISTS "/runtime/queries/",
                                         LISTS "/runtime/queries/listed/"};

static bool write_file(Arena *a, const char *path, const char *text) {
    return test_write_file(a, str_from_cstr(path),
                           str_from_cstr(text));
}

static bool exists(Arena *a, const char *path) {
    return file_exists(a, str_from_cstr(path));
}

static void test_grammar_build(Loop *loop, Arena *a, Languages *languages) {
    static GrammarInstall g;
    Outcome o = {0};
    Language *tiny = languages_by_name(languages, S("tiny"));
    Dylib lib = {0};
    Err err = {0};
    Str text;
    int pass;

    // Source that is there already (as after a fetch): built, and its
    // query put in place.
    CHECK(test_make_tree(a, SOURCE_DIRS, ARRAY_COUNT(SOURCE_DIRS)));
    CHECK(write_file(a, SOURCES "/tiny/src/parser.c", PARSER));
    CHECK(write_file(a, SOURCES "/tiny/queries/highlights.scm", QUERY));
    CHECK(write_file(a, SOURCES "/tiny/queries/highlights-extra.scm", "(string) @string\n"));
    CHECK(write_file(a, SOURCES "/tiny/queries/textobjects.scm", "(comment) @comment.around\n"));
    CHECK(grammar_install_start(&g, loop, languages, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD,
                                on_done, &o) == CX_OK);
    if (o.calls == 1 && o.st == CX_ERR_NOT_FOUND && strstr(o.message, "C compiler")) {
        fprintf(stderr, "  (no C compiler found: building a grammar not tested)\n");
        grammar_install_destroy(&g);
        return;
    }
    // Another may not start while one runs.
    CHECK(g.running && o.calls == 0);
    CHECK(grammar_install_start(&g, loop, languages, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD,
                                on_done, &o) == CX_ERR_BUSY);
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
    CHECK(grammar_install_start(&g, loop, languages, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD,
                                on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
    CHECK(test_file_is(a, S(RUNTIME "/queries/tiny/highlights.scm"), S("(number) @number\n\n(string) @string\n")));

    // Another runtime directory comes to have a text-object query for the
    // language. The one installed here would hide it: being as it was
    // installed, it is taken away, and it is not written again. The
    // highlight query, which only this directory has, stays.
    CHECK(test_make_tree(a, SHIPPED_DIRS, ARRAY_COUNT(SHIPPED_DIRS)));
    CHECK(write_file(a, SHIPPED "/queries/tiny/textobjects.scm", "; shipped\n"));
    CHECK(languages_add_runtime_dir(languages, S(RUNTIME)) == CX_OK &&
          languages_add_runtime_dir(languages, S(SHIPPED)) == CX_OK);
    for (pass = 0; pass < 2; pass++) {
        o = (Outcome){0};
        CHECK(grammar_install_start(&g, loop, languages, tiny, S(RUNTIME), S(SOURCES),
                                    GRAMMAR_BUILD, on_done, &o) == CX_OK);
        CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
        CHECK(!exists(a, RUNTIME "/queries/tiny/textobjects.scm") &&
              !exists(a, RUNTIME "/queries/tiny/textobjects.scm.installed"));
        CHECK(exists(a, RUNTIME "/queries/tiny/highlights.scm"));
    }

    // Built again: the query that is there is the user's to keep.
    CHECK(write_file(a, RUNTIME "/queries/tiny/highlights.scm", "; mine\n"));
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD,
                                on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
    CHECK(test_read_file(a, S(RUNTIME "/queries/tiny/highlights.scm"), &text));
    CHECK(str_eq(text, S("; mine\n")));

    // Source that will not compile: the compiler's error diagnostic is passed on.
    CHECK(write_file(a, SOURCES "/tiny/src/parser.c", "this is not C at all;\n"));
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD,
                                on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st != CX_OK);
    CHECK(strstr(o.message, "tiny: the compiler failed: ") != NULL);
    CHECK(strlen(o.message) > strlen("tiny: the compiler failed: "));
    CHECK(strstr(o.message, "Generating Code") == NULL);
    CHECK(write_file(a, SOURCES "/tiny/src/parser.c", PARSER));

    // A grammar with a part in C++, and no C++ compiler to be found: said
    // plainly, and nothing is built.
    CHECK(write_file(a, SOURCES "/tiny/src/scanner.cc", CPP_SCANNER));
    {
        Str path = {0}, cxx = {0}, cxx_env = {0};
        Err env_err = {0};
        bool had_path = os_env_get(a, S("PATH"), &path) == CX_OK;
        bool had_cxx = os_env_get(a, S("CXX"), &cxx_env) == CX_OK;
        bool found = grammar_install_find_cxx_compiler(a, &cxx);
        CHECK(os_env_set(a, S("PATH"), S(ROOT), &env_err) == CX_OK);
        CHECK(os_env_set(a, S("CXX"), S(""), &env_err) == CX_OK);
        o = (Outcome){0};
        CHECK(grammar_install_start(&g, loop, languages, tiny, S(RUNTIME), S(SOURCES),
                                    GRAMMAR_BUILD, on_done, &o) == CX_OK);
        CHECK(os_env_set(a, S("PATH"), had_path ? path : S(""), &env_err) == CX_OK);
        CHECK(os_env_set(a, S("CXX"), had_cxx ? cxx_env : S(""), &env_err) == CX_OK);
        CHECK(o.calls == 1 && o.st == CX_ERR_NOT_FOUND && strstr(o.message, "no C++ compiler"));

        // With one, it is built, the scanner as C++ and the parser as C.
        if (found) {
            o = (Outcome){0};
            CHECK(grammar_install_start(&g, loop, languages, tiny, S(RUNTIME), S(SOURCES),
                                        GRAMMAR_BUILD, on_done, &o) == CX_OK);
            CHECK(loop_run(loop) == CX_OK && o.calls == 1);
            if (o.st != CX_OK) fprintf(stderr, "  %s\n", o.message);
            CHECK(o.st == CX_OK && strstr(o.message, "tiny: built") != NULL);
        } else {
            fprintf(stderr, "  (no C++ compiler found: building a C++ scanner not tested)\n");
        }
    }
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, languages_by_name(languages, S("absent")),
                                S(RUNTIME), S(SOURCES), GRAMMAR_BUILD, on_done, &o) == CX_OK);
    CHECK(o.calls == 1 && o.st == CX_ERR_NOT_FOUND && strstr(o.message, "absent: its source is not there"));

    // An install made before commits were in names: its source is at the
    // commit the list gives, so it is the one built, and kept as it is.
    CHECK(test_make_tree(a, OLD_DIRS, ARRAY_COUNT(OLD_DIRS)));
    CHECK(write_file(a, SOURCES "/old/.git/HEAD", OLD_REV "\n"));
    CHECK(write_file(a, SOURCES "/old/src/parser.c", PARSER));
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, languages_by_name(languages, S("old")),
                                S(RUNTIME), S(SOURCES), GRAMMAR_FETCH | GRAMMAR_BUILD, on_done,
                                &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK &&
          strstr(o.message, "old: built") != NULL);
    CHECK(exists(a, RUNTIME "/grammars/old@" OLD_TAG CX_DYLIB_SUFFIX) &&
          exists(a, RUNTIME "/grammars/old" CX_DYLIB_SUFFIX));
    CHECK(!dir_exists(a, S(SOURCES "/old@" OLD_TAG)));

    // A grammar on this machine, named by a full path and with no source,
    // is built where it is, with its queries; there is nothing to fetch.
    {
        Str cwd = {0}, mine = {0};
        LanguageInfo info = {S_INIT("mine"), S_INIT("mine"), {0}, {0}, {0}, NULL, 0,
                             {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0,
                             {0}, {0}, {0}};
        CHECK(test_make_tree(a, MINE_DIRS, ARRAY_COUNT(MINE_DIRS)));
        CHECK(write_file(a, MINE "/src/parser.c", PARSER));
        CHECK(write_file(a, MINE "/queries/highlights.scm", "(mine) @mine\n"));
        CHECK(os_cwd(a, &cwd) == CX_OK && path_join(a, cwd, S(MINE), &mine) == CX_OK);
        info.path = mine;
        CHECK(languages_add(languages, &info) == CX_OK);
        o = (Outcome){0};
        CHECK(grammar_install_start(&g, loop, languages, languages_by_name(languages, S("mine")),
                                    S(RUNTIME), S(SOURCES), GRAMMAR_FETCH, on_done, &o) == CX_OK);
        CHECK(o.calls == 1 && o.st == CX_OK && strstr(o.message, "nothing to fetch") != NULL);
        o = (Outcome){0};
        CHECK(grammar_install_start(&g, loop, languages, languages_by_name(languages, S("mine")),
                                    S(RUNTIME), S(SOURCES), GRAMMAR_FETCH | GRAMMAR_BUILD,
                                    on_done, &o) == CX_OK);
        CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
        CHECK(strstr(o.message, "mine: built") != NULL);
        CHECK(exists(a, RUNTIME "/grammars/mine" CX_DYLIB_SUFFIX));
        CHECK(test_file_is(a, S(RUNTIME "/queries/mine/highlights.scm"), S("(mine) @mine\n")));
        // With a path that is not a full one, it has no meaning.
        info.name = S("relative");
        info.path = S("relative/dir");
        CHECK(languages_add(languages, &info) == CX_OK);
        o = (Outcome){0};
        CHECK(grammar_install_start(&g, loop, languages,
                                    languages_by_name(languages, S("relative")), S(RUNTIME),
                                    S(SOURCES), GRAMMAR_BUILD, on_done, &o) == CX_OK);
        CHECK(o.calls == 1 && o.st == CX_ERR_INVALID_ARG && strstr(o.message, "full path"));
    }

    // Stopped while the compiler runs: nothing more is heard of it.
    {
        Status removed = file_remove(a, S(SOURCES "/tiny/src/scanner.cc"));
        CHECK(removed == CX_OK);
    }
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, tiny, S(RUNTIME), S(SOURCES), GRAMMAR_BUILD,
                                on_done, &o) == CX_OK);
    CHECK(g.running);
    grammar_install_stop(&g);
    CHECK(!g.running && loop_run(loop) == CX_OK && o.calls == 0);
    grammar_install_destroy(&g);
    grammar_install_destroy(&g); // harmless twice
}

// Makes `dir` a repository holding one commit of everything in it, and
// leaves it detached at that commit, whose name is put in `head`.
static bool commit_all(Loop *loop, Arena *a, const char *dir, Str git, Str *head) {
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
    char file[200];
    bool made = test_run_in(loop, a, dir, init, 3) && test_run_in(loop, a, dir, add, 3) &&
                test_run_in(loop, a, dir, commit, 11) && test_run_in(loop, a, dir, detach, 4);
    snprintf(file, sizeof file, "%s/.git/HEAD", dir);
    // Detached, the repository's HEAD file is the commit's name.
    if (!made || !test_read_file(a, str_from_cstr(file), head)) return false;
    while (head->len > 0 && head->ptr[head->len - 1] <= ' ') head->len--;
    return head->len == 40;
}

// Repositories made here, with commits holding the stand-in grammar; the
// list of languages is told of them by those commits' names.
static void test_grammar_fetch(Loop *loop, Arena *a, Languages *languages) {
    static GrammarInstall g;
    static const char INNER[] = "#ifdef _WIN32\n"
                                "__declspec(dllexport)\n"
                                "#endif\n"
                                "const void *tree_sitter_fetched(void) { return 0; }\n";
    static const char INNER_SECOND[] = "#ifdef _WIN32\n__declspec(dllexport)\n#endif\n"
                                       "const void *tree_sitter_fetched(void) { return 0; }\n"
                                       "// second\n";
    Outcome o = {0};
    Str git, head = {0}, second = {0}, lists_head = {0}, cwd = {0}, origin = {0}, lists = {0};
    Str cc, text;
    char tag[13], path[300];
    LanguageInfo info = {S_INIT("fetched"), S_INIT("ftd"), {0}, {0}, S_INIT("inner"), NULL, 0,
                         {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0, {0}, {0}, {0}};
    Language *fetched;
    bool have_cc = grammar_install_find_compiler(a, &cc);

    if (os_find_program(a, S("git" CX_EXE_SUFFIX), &git) != CX_OK) {
        fprintf(stderr, "  (git is not installed: fetching a grammar not tested)\n");
        return;
    }
    // The grammar is in a directory of the repository, and the queries at
    // its top, as in a repository of several grammars.
    CHECK(test_make_tree(a, ORIGIN_DIRS, ARRAY_COUNT(ORIGIN_DIRS)));
    CHECK(write_file(a, ORIGIN "/inner/src/parser.c", INNER));
    CHECK(write_file(a, ORIGIN "/queries/highlights.scm", QUERY));
    CHECK(commit_all(loop, a, ORIGIN, git, &head));
    CHECK(os_cwd(a, &cwd) == CX_OK && path_join(a, cwd, S(ORIGIN), &origin) == CX_OK);
    info.source = origin;
    info.rev = head;
    CHECK(languages_add(languages, &info) == CX_OK);
    fetched = languages_by_name(languages, S("fetched"));
    snprintf(tag, sizeof tag, "%.12s", (const char *)head.ptr);

    // Fetched: the files of that commit are there, in a directory of the
    // language's name and the start of the commit's.
    CHECK(grammar_install_start(&g, loop, languages, fetched, S(RUNTIME), (Str){0}, GRAMMAR_FETCH,
                                on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(o.calls == 1 && o.st == CX_OK && strstr(o.message, "fetched: fetched") != NULL);
    if (o.st != CX_OK) fprintf(stderr, "  %s\n", o.message);
    snprintf(path, sizeof path, RUNTIME "/grammars/sources/fetched@%s/inner/src/parser.c", tag);
    CHECK(exists(a, path));
    // Again: it is seen to be there, and git is not run.
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, fetched, S(RUNTIME), (Str){0}, GRAMMAR_FETCH,
                                on_done, &o) == CX_OK);
    CHECK(o.calls == 1 && o.st == CX_OK && strstr(o.message, "already fetched") != NULL);

    // Both steps at once, for a language whose grammar is in a directory
    // of its repository: built from there, with the query from the top.
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, fetched, S(RUNTIME), (Str){0},
                                GRAMMAR_FETCH | GRAMMAR_BUILD, on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1);
    if (!have_cc) {
        CHECK(o.st == CX_ERR_NOT_FOUND && strstr(o.message, "C compiler") != NULL);
        fprintf(stderr, "  (no C compiler found: building what was fetched not tested)\n");
    } else {
        CHECK(o.st == CX_OK && strstr(o.message, "fetched: built") != NULL);
        snprintf(path, sizeof path, RUNTIME "/grammars/fetched@%s" CX_DYLIB_SUFFIX, tag);
        CHECK(exists(a, path));
        CHECK(exists(a, RUNTIME "/grammars/fetched" CX_DYLIB_SUFFIX));
        CHECK(exists(a, RUNTIME "/queries/fetched/highlights.scm"));
    }

    // Another commit of it, installed beside: both sources and both
    // libraries are there. Back to the first, with its source gone, is no
    // more than a copy: nothing is compiled.
    CHECK(write_file(a, ORIGIN "/inner/src/parser.c", INNER_SECOND));
    CHECK(commit_all(loop, a, ORIGIN, git, &second));
    CHECK(!str_eq(second, head));
    info.rev = second;
    CHECK(languages_add(languages, &info) == CX_OK);
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, fetched, S(RUNTIME), (Str){0},
                                GRAMMAR_FETCH, on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
    snprintf(path, sizeof path, RUNTIME "/grammars/sources/fetched@%.12s/inner/src/parser.c",
             (const char *)second.ptr);
    CHECK(exists(a, path));
    snprintf(path, sizeof path, RUNTIME "/grammars/sources/fetched@%s/inner/src/parser.c", tag);
    CHECK(exists(a, path));
    if (have_cc) {
        char first_source[200];
        snprintf(first_source, sizeof first_source, RUNTIME "/grammars/sources/fetched@%s", tag);
        o = (Outcome){0};
        CHECK(grammar_install_start(&g, loop, languages, fetched, S(RUNTIME), (Str){0},
                                    GRAMMAR_BUILD, on_done, &o) == CX_OK);
        CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
        snprintf(path, sizeof path, RUNTIME "/grammars/fetched@%s" CX_DYLIB_SUFFIX, tag);
        CHECK(exists(a, path));
        snprintf(path, sizeof path, RUNTIME "/grammars/fetched@%.12s" CX_DYLIB_SUFFIX,
                 (const char *)second.ptr);
        CHECK(exists(a, path));
        CHECK(test_remove_all(a, str_from_cstr(first_source)));
        info.rev = head;
        CHECK(languages_add(languages, &info) == CX_OK);
        o = (Outcome){0};
        CHECK(grammar_install_start(&g, loop, languages, fetched, S(RUNTIME), (Str){0},
                                    GRAMMAR_BUILD, on_done, &o) == CX_OK);
        CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
        if (o.st != CX_OK) fprintf(stderr, "  %s\n", o.message);
    }

    // A language that gives no source, for which nvim-treesitter's list does:
    // the list and the queries are fetched from the repository named in
    // `lists_source`, then the grammar the list names, at its commit.
    CHECK(test_make_tree(a, LISTS_DIRS, ARRAY_COUNT(LISTS_DIRS)));
    {
        Str entry = S("    },\n  },\n");
        Str parts[] = {S("return {\n  generated = {\n    install_info = {\n      generate = true,\n"
                         "      revision = '"),
                       head, S("',\n      url = '"), origin, S("',\n"), entry,
                       S("  listed = {\n    install_info = {\n      location = 'inner',\n"
                         "      revision = '"),
                       head, S("',\n      url = '"), origin, S("',\n"), entry, S("}\n")};
        Str lua;
        CHECK(str_join(a, parts, ARRAY_COUNT(parts), S(""), &lua) == CX_OK);
        CHECK(test_write_file(a, S(LISTS "/lua/nvim-treesitter/parsers.lua"), lua));
    }
    CHECK(write_file(a, LISTS "/runtime/queries/listed/highlights.scm", "(listed) @listed\n"));
    CHECK(commit_all(loop, a, LISTS, git, &lists_head));
    CHECK(path_join(a, cwd, S(LISTS), &lists) == CX_OK);
    g.lists_source = lists;
    g.lists_rev = lists_head;
    {
        LanguageInfo listed = {S_INIT("listed"), S_INIT("lst"), {0}, {0}, {0}, NULL, 0,
                               {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0,
                               {0}, {0}, {0}};
        CHECK(languages_add(languages, &listed) == CX_OK);
        listed.name = S("generated");
        CHECK(languages_add(languages, &listed) == CX_OK);
    }
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, languages_by_name(languages, S("listed")),
                                S(RUNTIME), (Str){0}, GRAMMAR_FETCH | GRAMMAR_BUILD, on_done,
                                &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1);
    if (!have_cc) {
        CHECK(o.st == CX_ERR_NOT_FOUND && strstr(o.message, "C compiler") != NULL);
    } else {
        CHECK(o.st == CX_OK && strstr(o.message, "listed: fetched and built") != NULL);
        snprintf(path, sizeof path, RUNTIME "/grammars/listed@%s" CX_DYLIB_SUFFIX, tag);
        CHECK(exists(a, path) && exists(a, RUNTIME "/grammars/listed" CX_DYLIB_SUFFIX));
        CHECK(test_read_file(a, S(RUNTIME "/queries/listed/highlights.scm"), &text) &&
              str_find(text, S("(listed) @listed")) >= 0);
    }
    if (o.st != CX_OK) fprintf(stderr, "  %s\n", o.message);
    // One whose entry has no parser.c in its repository; and one that the
    // list does not have, which asks for no more than the list's own fetch.
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, languages_by_name(languages, S("generated")),
                                S(RUNTIME), (Str){0}, GRAMMAR_FETCH | GRAMMAR_BUILD, on_done,
                                &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_ERR_UNSUPPORTED);
    CHECK(strstr(o.message, "tree-sitter generate") != NULL);
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, languages_by_name(languages, S("absent")),
                                S(RUNTIME), (Str){0}, GRAMMAR_FETCH, on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_ERR_NOT_FOUND);
    CHECK(strstr(o.message, "nvim-treesitter has no grammar of that name") != NULL);

    // Queries kept apart from the grammar, in a directory of another
    // repository, win over those beside the grammar.
    if (have_cc) {
        LanguageInfo split = {S_INIT("split"), S_INIT("spl"), {0}, {0}, S_INIT("inner"), NULL, 0,
                              {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0,
                              {0}, {0}, {0}};
        split.source = origin;
        split.rev = head;
        split.queries_source = lists;
        split.queries_rev = lists_head;
        split.queries_path = S("runtime/queries/listed");
        CHECK(languages_add(languages, &split) == CX_OK);
        o = (Outcome){0};
        CHECK(grammar_install_start(&g, loop, languages, languages_by_name(languages, S("split")),
                                    S(RUNTIME), (Str){0}, GRAMMAR_FETCH | GRAMMAR_BUILD, on_done,
                                    &o) == CX_OK);
        CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st == CX_OK);
        CHECK(test_read_file(a, S(RUNTIME "/queries/split/highlights.scm"), &text) &&
              str_find(text, S("(listed) @listed")) >= 0);
    }

    // A commit the repository does not have: git's own words for it.
    info.rev = S("0123456789012345678901234567890123456789");
    info.name = S("nowhere");
    CHECK(languages_add(languages, &info) == CX_OK);
    o = (Outcome){0};
    CHECK(grammar_install_start(&g, loop, languages, languages_by_name(languages, S("nowhere")),
                                S(RUNTIME), (Str){0}, GRAMMAR_FETCH, on_done, &o) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && o.calls == 1 && o.st != CX_OK);
    CHECK(strstr(o.message, "nowhere: git fetch failed: ") != NULL);
    grammar_install_destroy(&g);
}

void test_grammar_install(void) {
    static Languages languages;
    Arena a, loop_arena;
    Loop *loop = NULL;
    Err err = {0};
    LanguageInfo tiny = {S_INIT("tiny"), S_INIT("tiny"), {0}, {0}, {0}, NULL, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0, {0}, {0}, {0}};
    LanguageInfo absent = {S_INIT("absent"), S_INIT("abs"), {0}, {0}, {0}, NULL, 0,
                           {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0, {0}, {0}, {0}};
    LanguageInfo old = {S_INIT("old"), S_INIT("old"), S_INIT("https://example.invalid/old"),
                        S_INIT(OLD_REV), {0}, NULL, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0,
                        0, 0, {0}, 0, {0}, {0}, {0}};

    CHECK(arena_init(&a, MB(64)) == CX_OK && arena_init(&loop_arena, MB(4)) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (!loop) return;
    languages_init(&languages);
    CHECK(languages_add(&languages, &tiny) == CX_OK && languages_add(&languages, &absent) == CX_OK);
    CHECK(languages_add(&languages, &old) == CX_OK);
    test_remove_all(&a, S(ROOT)); // whatever an earlier run left
    CHECK(test_make_tree(&a, ROOT_DIRS, ARRAY_COUNT(ROOT_DIRS)));

    test_grammar_build(loop, &a, &languages);
    test_grammar_fetch(loop, &a, &languages);

    test_remove_all(&a, S(ROOT));
    CHECK(!dir_exists(&a, S(ROOT)));
    CHECK(process_live_count(loop) == 0);
    languages_destroy(&languages);
    loop_destroy(loop);
    arena_destroy(&loop_arena);
    arena_destroy(&a);
}
