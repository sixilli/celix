// The list of languages: the file celix comes with, files of the user's
// laid over it, what is wrong with a faulty one, and the editor saying
// that a grammar can be installed.
#include "editor/languages_file.h"

#include "core/str.h"
#include "core/path.h"
#include "platform/file.h"

#include "editor_fixture.h"

#define USER_RUNTIME "celix_languages_runtime"

static bool apply(Languages *l, Arena *scratch, const char *toml, LanguagesFileReport *report) {
    *report = (LanguagesFileReport){0};
    return languages_file_apply(l, scratch, S("test.toml"), str_from_cstr(toml),
                                report) == CX_OK;
}

static void test_languages_file_shipped(void) {
    static Languages l;
    Arena scratch;
    LanguagesFileReport report = {0};
    Language *cpp, *ts, *py, *ocaml, *ocaml_iface;
    isize i;

    CHECK(arena_init(&scratch, MB(8)) == CX_OK);
    languages_init(&l);
    // With nowhere to look there is no list, and that is said.
    CHECK(languages_file_load(&l, &scratch, &report) == CX_OK);
    CHECK(l.count == 0 && report.problems == 1 && strstr(report.first, "no languages.toml") != NULL);

    // The file celix comes with: free of mistakes, and every language in
    // it says where its grammar is to be had, by exact commit. Each but
    // markdown_inline, which is only ever inside Markdown, has files of its
    // own and the language server usually used for them.
    report = (LanguagesFileReport){0};
    CHECK(languages_add_runtime_dir(&l, S("celix_no_such_runtime")) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    CHECK(languages_file_load(&l, &scratch, &report) == CX_OK);
    CHECK(report.problems == 0);
    if (report.problems) fprintf(stderr, "  %s\n", report.first);
    CHECK(l.count >= 15);
    for (i = 0; i < l.count; i++) {
        const Language *lang = &l.items[i];
        bool inside = strcmp(lang->name, "markdown_inline") == 0;
        CHECK(lang->name[0] && (lang->file_types[0] || inside));
        CHECK(inside || (lang->server_count == 1 && lang->servers[0].args[0].len > 0));
        CHECK(strncmp(lang->source, "https://", 8) == 0);
        CHECK(strlen(lang->rev) == 40);
        CHECK(lang->state == LANGUAGE_UNLOADED);
    }
    CHECK(languages_for_path(&l, S("a/b/main.c"), (Str){0}) == languages_by_name(&l, S("c")));
    CHECK(languages_for_path(&l, S("lib.rs"), (Str){0}) == languages_by_name(&l, S("rust")));
    CHECK(languages_for_path(&l, S("x.py"), (Str){0}) == languages_by_name(&l, S("python")));
    cpp = languages_by_name(&l, S("cpp"));
    ts = languages_by_name(&l, S("typescript"));
    CHECK(cpp && languages_for_path(&l, S("x.hpp"), (Str){0}) == cpp);
    CHECK(ts && strcmp(ts->path, "typescript") == 0);
    CHECK(cpp && cpp->servers[0].count == 1 && str_eq(cpp->servers[0].args[0], S("clangd")));
    CHECK(ts && ts->servers[0].count == 2 && str_eq(ts->servers[0].args[1], S("--stdio")));
    // And its comment tokens, where it has them.
    CHECK(cpp && str_eq(cpp->comment_token, S("//")));
    CHECK(cpp && str_eq(cpp->block_comment_start, S("/*")) &&
          str_eq(cpp->block_comment_end, S("*/")));
    py = languages_by_name(&l, S("python"));
    CHECK(py && str_eq(py->comment_token, S("#")) && py->block_comment_start.len == 0);
    ocaml = languages_by_name(&l, S("ocaml"));
    ocaml_iface = languages_by_name(&l, S("ocaml_interface"));
    CHECK(ocaml && languages_for_path(&l, S("lib.ml"), (Str){0}) == ocaml);
    CHECK(ocaml && languages_for_path(&l, S(".ocamlinit"), (Str){0}) == ocaml);
    CHECK(ocaml && languages_for_path(&l, S("script"), S("#!/usr/bin/env ocaml")) == ocaml);
    CHECK(ocaml && str_eq(ocaml->id, S("ocaml")) && strcmp(ocaml->path, "grammars/ocaml") == 0);
    CHECK(ocaml && ocaml->comment_token.len == 0 && str_eq(ocaml->block_comment_start, S("(*")) &&
          str_eq(ocaml->block_comment_end, S("*)")));
    CHECK(ocaml && ocaml->auto_pairs_set && str_eq(ocaml->auto_pairs, S("()[]{}\"\"")));
    CHECK(ocaml && ocaml->servers[0].count == 1 && str_eq(ocaml->servers[0].args[0], S("ocamllsp")));
    CHECK(ocaml_iface && languages_for_path(&l, S("lib.mli"), (Str){0}) == ocaml_iface);
    CHECK(ocaml_iface && str_eq(ocaml_iface->id, S("ocaml.interface")) &&
          strcmp(ocaml_iface->path, "grammars/interface") == 0);
    CHECK(ocaml_iface && str_eq(ocaml_iface->block_comment_start, S("(*")) &&
          str_eq(ocaml_iface->block_comment_end, S("*)")));
    CHECK(ocaml_iface && ocaml_iface->servers[0].count == 1 &&
          str_eq(ocaml_iface->servers[0].args[0], S("ocamllsp")));
    // Reading it again changes nothing.
    i = l.count;
    CHECK(languages_file_load(&l, &scratch, &report) == CX_OK && l.count == i);
    CHECK(scratch.used == 0);
    languages_destroy(&l);
    arena_destroy(&scratch);
}

static void test_languages_file_problems(void) {
    static Languages l;
    Arena scratch;
    LanguagesFileReport report;
    Language *good;

    CHECK(arena_init(&scratch, MB(8)) == CX_OK);
    languages_init(&l);
    CHECK(apply(&l, &scratch,
                "[good]\n"                             // 1
                "file-types = [\"gd\", \"good\"]\n"
                "source = \"https://example.invalid/good\"\n"
                "rev = \"0123\"\n"
                "\n"
                "[wrong-types]\n"                      // 6
                "file-types = \"wt\"\n"                // 7: not a list
                "\n"
                "[wrong-key]\n"
                "file-types = [\"wk\"]\n"
                "colour = \"red\"\n"                   // 11: nothing called that
                "\n"
                "[wrong-source]\n"
                "file-types = [\"ws\"]\n"
                "source = 7\n"                         // 15: not a string
                "\n"
                "[Wrong_Name]\n"                       // 17: capitals
                "file-types = [\"wn\"]\n"
                "\n"
                "[spaced]\n"
                "file-types = [\"a b\", 3]\n"          // 21: twice
                "\n"
                "[bare]\n",                            // 23: fine: a name and nothing more
                &report));
    CHECK(report.problems == 6);
    CHECK(strstr(report.first, "test.toml line 7") && strstr(report.first, "file-types must be a list"));
    // A long path is cut at a separator, and says so.
    {
        static const char LONG[] = "C:/Users/someone/projects/a-project/build/debug/runtime/"
                                   "deeper/still/languages.toml";
        LanguagesFileReport cut = {0};
        CHECK(languages_file_apply(&l, &scratch, str_from_cstr(LONG), S("x = 3\n"), &cut) == CX_OK);
        CHECK(strncmp(cut.first, ".../", 4) == 0 && strstr(cut.first, "/languages.toml line 1: ") != NULL);
        if (strncmp(cut.first, ".../", 4) != 0) fprintf(stderr, "  %s\n", cut.first);
    }
    // What was right is there; what was wrong is not, in any part.
    good = languages_by_name(&l, S("good"));
    CHECK(l.count == 2 && good && languages_by_name(&l, S("bare")));
    CHECK(good && strcmp(good->file_types, "gd good") == 0 && strcmp(good->rev, "0123") == 0);
    CHECK(languages_for_path(&l, S("x.good"), (Str){0}) == good && languages_for_path(&l, S("x.wk"), (Str){0}) == NULL);
    CHECK(strcmp(languages_by_name(&l, S("bare"))->source, "") == 0);

    // Not TOML at all; not a table.
    CHECK(apply(&l, &scratch, "[good\n", &report) && report.problems == 1 && l.count == 2);
    CHECK(apply(&l, &scratch, "good = 3\n", &report) && report.problems == 1);
    CHECK(strstr(report.first, "must be a table") != NULL);
    CHECK(apply(&l, &scratch, "", &report) && report.problems == 0 && l.count == 2);

    // Language servers: a program and its arguments, as strings.
    CHECK(apply(&l, &scratch,
                "[served]\n"
                "language-server = [\"srv\", \"--stdio\", \"\"]\n"
                "[unserved-a]\n"
                "language-server = \"srv\"\n" // not a list
                "[unserved-b]\n"
                "language-server = [\"srv\", 3]\n" // not all strings
                "[unserved-c]\n"
                "language-server = [\"\"]\n", // no program
                &report));
    CHECK(report.problems == 3 && strstr(report.first, "line 4") && strstr(report.first, "must be a list"));
    good = languages_by_name(&l, S("served"));
    CHECK(good && good->server_count == 1 && good->servers[0].count == 3);
    CHECK(good && str_eq(good->servers[0].args[0], S("srv")));
    CHECK(good && str_eq(good->servers[0].args[1], S("--stdio")) &&
          good->servers[0].args[2].len == 0);
    CHECK(!languages_by_name(&l, S("unserved-a")) && !languages_by_name(&l, S("unserved-c")));
    // Several: a list of those, in order, as many as there is room for.
    CHECK(apply(&l, &scratch,
                "[served]\n"
                "language-servers = [[\"one\"], [\"two\", \"--x\"]]\n"
                "[unserved-d]\n"
                "language-servers = [\"one\"]\n" // not a list of lists
                "[unserved-e]\n"
                "language-servers = [[\"a\"], [\"b\"], [\"c\"], [\"d\"], [\"e\"]]\n", // too many
                &report));
    CHECK(report.problems == 2 && strstr(report.first, "line 4") &&
          strstr(report.first, "language-servers is a list"));
    CHECK(good && good->server_count == 2 && str_eq(good->servers[0].args[0], S("one")));
    CHECK(good && good->servers[1].count == 2 && str_eq(good->servers[1].args[1], S("--x")));
    CHECK(!languages_by_name(&l, S("unserved-d")) && !languages_by_name(&l, S("unserved-e")));
    // Said again without them, it keeps them; an empty list takes them away.
    CHECK(apply(&l, &scratch, "[served]\nfile-types = [\"sv\"]\n", &report) && report.problems == 0);
    CHECK(good && good->server_count == 2);
    CHECK(apply(&l, &scratch, "[served]\nlanguage-servers = []\n", &report) &&
          report.problems == 0);
    CHECK(good && good->server_count == 0 && good->servers == NULL);

    // Comment tokens: a string that is not empty, and a table of two.
    CHECK(apply(&l, &scratch,
                "[commented]\n"
                "comment-token = \"--\"\n"
                "block-comment-tokens = { start = \"{-\", end = \"-}\" }\n"
                "[uncommented-a]\n"
                "comment-token = \"\"\n" // 5: empty
                "[uncommented-b]\n"
                "block-comment-tokens = { start = \"/*\" }\n" // no end
                "[uncommented-c]\n"
                "block-comment-tokens = { start = \"/*\", end = \"*/\", middle = \"*\" }\n"
                "[uncommented-d]\n"
                "block-comment-tokens = [\"/*\", \"*/\"]\n",
                &report));
    CHECK(report.problems == 4 && strstr(report.first, "line 5") &&
          strstr(report.first, "comment-token must not be empty"));
    good = languages_by_name(&l, S("commented"));
    CHECK(good && str_eq(good->comment_token, S("--")));
    CHECK(good && str_eq(good->block_comment_start, S("{-")) &&
          str_eq(good->block_comment_end, S("-}")));
    CHECK(!languages_by_name(&l, S("uncommented-a")) && !languages_by_name(&l, S("uncommented-b")));
    CHECK(!languages_by_name(&l, S("uncommented-c")) && !languages_by_name(&l, S("uncommented-d")));

    // Queries kept elsewhere: a source and a commit, and the directory if
    // it is not "queries".
    CHECK(apply(&l, &scratch,
                "[queried]\n"
                "queries = { source = \"https://example.invalid/q\", rev = \"abc\", path = \"q/x\" }\n"
                "[queried-b]\n"
                "queries = { source = \"https://example.invalid/q\", rev = \"abc\" }\n"
                "[unqueried-a]\n"
                "queries = { source = \"https://example.invalid/q\" }\n" // 6: no rev
                "[unqueried-b]\n"
                "queries = \"https://example.invalid/q\"\n"
                "[unqueried-c]\n"
                "queries = { source = \"s\", rev = \"r\", branch = \"main\" }\n",
                &report));
    CHECK(report.problems == 3 && strstr(report.first, "line 6") &&
          strstr(report.first, "queries must be"));
    good = languages_by_name(&l, S("queried"));
    CHECK(good && strcmp(good->queries_source, "https://example.invalid/q") == 0 &&
          strcmp(good->queries_rev, "abc") == 0 && strcmp(good->queries_path, "q/x") == 0);
    good = languages_by_name(&l, S("queried-b"));
    CHECK(good && strcmp(good->queries_path, "") == 0);
    CHECK(!languages_by_name(&l, S("unqueried-a")) && !languages_by_name(&l, S("unqueried-b")) &&
          !languages_by_name(&l, S("unqueried-c")));

    // Auto-pairs: a list of strings of an opener and a closer.
    CHECK(apply(&l, &scratch,
                "[paired]\n"
                "auto-pairs = [\"<>\", \"\\\"\\\"\"]\n"
                "[unpaired]\n"
                "auto-pairs = []\n"
                "[pairs-a]\n"
                "auto-pairs = [\"(\"]\n" // 6: one character
                "[pairs-b]\n"
                "auto-pairs = [\"(()\"]\n"
                "[pairs-c]\n"
                "auto-pairs = \"()\"\n",
                &report));
    CHECK(report.problems == 3 && strstr(report.first, "line 6") &&
          strstr(report.first, "auto-pairs is a list"));
    good = languages_by_name(&l, S("paired"));
    CHECK(good && good->auto_pairs_set && str_eq(good->auto_pairs, S("<>\"\"")));
    good = languages_by_name(&l, S("unpaired"));
    CHECK(good && good->auto_pairs_set && good->auto_pairs.len == 0);
    CHECK(!languages_by_name(&l, S("pairs-a")) && !languages_by_name(&l, S("pairs-c")));

    // How files are told: names, interpreters, the id a server is given,
    // the indentation.
    CHECK(apply(&l, &scratch,
                "[told]\n"
                "file-names = [\"Tellfile\"]\n"
                "shebangs = [\"tell\"]\n"
                "language-id = \"tell-script\"\n"
                "indent = { tab-width = 8, unit = \"\\t\" }\n"
                "[plain]\n"
                "indent = { unit = \"  \" }\n"
                "[bad-names]\n"
                "file-names = [\"a b\"]\n" // 9
                "[bad-id]\n"
                "language-id = \"\"\n"
                "[bad-unit-a]\n"
                "indent = { unit = \" \\t\" }\n"
                "[bad-unit-b]\n"
                "indent = { unit = \"                 \" }\n"
                "[bad-width]\n"
                "indent = { tab-width = 0 }\n"
                "[bad-key]\n"
                "indent = { width = 2 }\n",
                &report));
    CHECK(report.problems == 6 && strstr(report.first, "line 9") &&
          strstr(report.first, "file-names holds"));
    good = languages_by_name(&l, S("told"));
    CHECK(good && languages_for_path(&l, S("a/Tellfile"), (Str){0}) == good);
    CHECK(languages_for_path(&l, S("x"), S("#!/usr/bin/env tell")) == good);
    CHECK(good && str_eq(good->id, S("tell-script")) && good->indent.tab_width == 8 &&
          good->indent.unit == 0 && good->indent.unit_known);
    good = languages_by_name(&l, S("plain"));
    CHECK(good && str_eq(good->id, S("plain")) && good->indent.tab_width == 0 &&
          good->indent.unit == 2 && good->indent.unit_known);
    CHECK(!languages_by_name(&l, S("bad-names")) && !languages_by_name(&l, S("bad-id")));
    CHECK(!languages_by_name(&l, S("bad-unit-a")) && !languages_by_name(&l, S("bad-unit-b")));
    CHECK(!languages_by_name(&l, S("bad-width")) && !languages_by_name(&l, S("bad-key")));

    // What a save does for a language: each a yes or no, or left unsaid.
    CHECK(apply(&l, &scratch,
                "[tidy]\n"
                "insert-final-newline = true\n"
                "trim-trailing-whitespace = false\n"
                "[tidy-bad]\n"
                "trim-trailing-whitespace = 1\n",
                &report));
    CHECK(report.problems == 1 && strstr(report.first, "trim-trailing-whitespace must be true"));
    good = languages_by_name(&l, S("tidy"));
    CHECK(good && good->insert_final_newline == LANGUAGE_SWITCH_ON &&
          good->trim_trailing_whitespace == LANGUAGE_SWITCH_OFF &&
          good->format_on_save == LANGUAGE_SWITCH_UNSET);
    CHECK(!languages_by_name(&l, S("tidy-bad")));

    // Settings for the language's server, kept as JSON.
    CHECK(apply(&l, &scratch,
                "[configured]\n"
                "[configured.config]\n"
                "level = 3\n"
                "[configured.config.inner]\n"
                "on = true\n"
                "names = [\"a\", \"b\"]\n"
                "[no-config]\n"
                "[bad-config]\n"
                "config = 3\n"
                "[date-config]\n"
                "[date-config.config]\n"
                "when = 2024-01-02\n",
                &report));
    CHECK(report.problems == 2 && strstr(report.first, "bad-config.config"));
    good = languages_by_name(&l, S("configured"));
    CHECK(good && str_eq(good->config, S("{\"level\":3,\"inner\":{\"on\":true,\"names\":[\"a\",\"b\"]}}")));
    good = languages_by_name(&l, S("no-config"));
    CHECK(good && good->config.len == 0);
    CHECK(!languages_by_name(&l, S("bad-config")) && !languages_by_name(&l, S("date-config")));

    // How long the language's server has to answer, in seconds.
    CHECK(apply(&l, &scratch,
                "[patient]\n"
                "timeout = 90\n"
                "[unsaid]\n"
                "[bad-timeout-a]\n"
                "timeout = 0\n"
                "[bad-timeout-b]\n"
                "timeout = \"soon\"\n"
                "[bad-timeout-c]\n"
                "timeout = 100000\n",
                &report));
    CHECK(report.problems == 3 && strstr(report.first, "timeout"));
    good = languages_by_name(&l, S("patient"));
    CHECK(good && good->server_timeout_s == 90);
    good = languages_by_name(&l, S("unsaid"));
    CHECK(good && good->server_timeout_s == 0);
    CHECK(!languages_by_name(&l, S("bad-timeout-a")) && !languages_by_name(&l, S("bad-timeout-b")));
    languages_destroy(&l);
    arena_destroy(&scratch);
}

// A language named again, as a user's file names one that came with celix,
// changes the fields it gives and keeps the others; a table changes the
// keys it gives; an empty list empties a list.
static void test_languages_file_merge(void) {
    static Languages l;
    Arena scratch;
    LanguagesFileReport report;
    Language *c, *fresh;

    CHECK(arena_init(&scratch, MB(8)) == CX_OK);
    languages_init(&l);
    CHECK(apply(&l, &scratch,
                "[c]\n"
                "file-types = [\"c\", \"h\"]\n"
                "shebangs = [\"tcc\"]\n"
                "source = \"https://example.invalid/c\"\n"
                "rev = \"0123\"\n"
                "language-server = [\"clangd\"]\n"
                "comment-token = \"//\"\n"
                "block-comment-tokens = { start = \"/*\", end = \"*/\" }\n"
                "indent = { tab-width = 4, unit = \"    \" }\n"
                "queries = { source = \"https://q.invalid\", rev = \"abc\", path = \"q\" }\n"
                "auto-pairs = [\"()\"]\n"
                "timeout = 30\n"
                "[c.config]\n"
                "a = 1\n"
                "b = { x = 1 }\n",
                &report) &&
          report.problems == 0);

    // The trap: one field given, and the language still has its files.
    CHECK(apply(&l, &scratch, "[c]\nlanguage-server = [\"ccls\"]\n", &report) &&
          report.problems == 0);
    c = languages_by_name(&l, S("c"));
    CHECK(c && languages_for_path(&l, S("x.c"), (Str){0}) == c);
    CHECK(c && c->server_count == 1 && str_eq(c->servers[0].args[0], S("ccls")));
    CHECK(c && strcmp(c->source, "https://example.invalid/c") == 0 && strcmp(c->rev, "0123") == 0);
    CHECK(c && str_eq(c->comment_token, S("//")) && c->server_timeout_s == 30);

    // Each kind of field: a string, a list, a switch, a number; the tables
    // key by key.
    CHECK(apply(&l, &scratch,
                "[c]\n"
                "rev = \"4567\"\n"
                "file-types = [\"c\"]\n"
                "format-on-save = true\n"
                "timeout = 5\n"
                "block-comment-tokens = { end = \"-}\" }\n"
                "indent = { unit = \"\\t\" }\n"
                "queries = { rev = \"def\" }\n"
                "[c.config]\n"
                "b = { y = 2 }\n"
                "c = 3\n",
                &report) &&
          report.problems == 0);
    CHECK(c && strcmp(c->rev, "4567") == 0 && strcmp(c->source, "https://example.invalid/c") == 0);
    CHECK(c && strcmp(c->file_types, "c") == 0 && str_eq(c->shebangs, S("tcc")));
    CHECK(c && c->format_on_save == LANGUAGE_SWITCH_ON && c->server_timeout_s == 5);
    CHECK(c && str_eq(c->block_comment_start, S("/*")) && str_eq(c->block_comment_end, S("-}")));
    CHECK(c && c->indent.tab_width == 4 && c->indent.unit == 0 && c->indent.unit_known);
    CHECK(c && strcmp(c->queries_source, "https://q.invalid") == 0 &&
          strcmp(c->queries_rev, "def") == 0 && strcmp(c->queries_path, "q") == 0);
    CHECK(c && str_eq(c->config, S("{\"a\":1,\"b\":{\"x\":1,\"y\":2},\"c\":3}")));
    CHECK(c && str_eq(c->auto_pairs, S("()")) && c->server_count == 1);

    // Taken away: a list by an empty one.
    CHECK(apply(&l, &scratch,
                "[c]\nshebangs = []\nlanguage-server = []\nauto-pairs = []\n", &report) &&
          report.problems == 0);
    CHECK(c && c->shebangs.len == 0 && c->server_count == 0);
    CHECK(c && c->auto_pairs_set && c->auto_pairs.len == 0 && strcmp(c->file_types, "c") == 0);
    // A mistake in a field leaves the entry as it was, whole.
    CHECK(apply(&l, &scratch, "[c]\nrev = \"89ab\"\ntimeout = 0\n", &report) &&
          report.problems == 1);
    CHECK(c && strcmp(c->rev, "4567") == 0 && c->server_timeout_s == 5);

    // A language that is new has what it gives and nothing else.
    CHECK(apply(&l, &scratch, "[fresh]\nfile-types = [\"fr\"]\n", &report) && report.problems == 0);
    fresh = languages_by_name(&l, S("fresh"));
    CHECK(fresh && strcmp(fresh->file_types, "fr") == 0 && fresh->source[0] == 0 &&
          fresh->server_count == 0 && fresh->comment_token.len == 0 && fresh->config.len == 0);
    languages_destroy(&l);
    arena_destroy(&scratch);
}

static const char *const HINT_FILES[] = {
    USER_RUNTIME "/",
    USER_RUNTIME "/languages.toml=",
    "celix_hint_probe.c=",
    "celix_hint_probe.rs=",
};

// A file of the user's own adds languages and changes those that came
// with celix; and the editor says, once, that a grammar can be had.
static void test_languages_file_in_editor(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Language *rust, *mine;
    Status st;

    if (!fixture_start(&f)) return;
    st = dir_create(&f.check, S(USER_RUNTIME));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    CHECK(test_write_file(&f.check, S(USER_RUNTIME "/languages.toml"),
                          S("[mine]\nfile-types = [\"mine\"]\n\n"
                            "[rust]\nfile-types = [\"rs\", \"rust-src\"]\n")));
    // The user's directory first, as the editor has it.
    CHECK(editor_add_runtime_dir(&f.ed, S(USER_RUNTIME)) == CX_OK);
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    CHECK(f.ed.languages_report.problems == 0);
    rust = languages_by_name(&f.ed.languages, S("rust"));
    mine = languages_by_name(&f.ed.languages, S("mine"));
    CHECK(rust && mine && languages_by_name(&f.ed.languages, S("c")));
    CHECK(rust && strcmp(rust->file_types, "rs rust-src") == 0); // the user's word is the last
    CHECK(rust && strncmp(rust->source, "https://", 8) == 0);    // on what the user's file gives

    // A file in a language with no grammar: plain, and a line to say how
    // to get one. Once: not at every frame, and not again for the next file.
    CHECK(test_write_file(&f.check, S("celix_hint_probe.rs"), S("fn main() {}\n")));
    command(&f, "o celix_hint_probe.rs");
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor));
    CHECK(!f.ed.message_is_error && message_text(&f, "No grammar for rust is installed"));
    CHECK(message_text(&f, ":grammar-install rust"));
    press(&f, "l");
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    command(&f, "o celix_hint_probe.rust-src");
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    // A language that has its grammar says nothing; nor does a file in none.
    CHECK(test_write_file(&f.check, S("celix_hint_probe.c"), S("int x;\n")));
    command(&f, "o celix_hint_probe.c");
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    command(&f, "o celix_hint_probe.txt");
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    // Nor does one that names nowhere to get a grammar from: there is no
    // install to offer.
    command(&f, "o celix_hint_probe.mine");
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    CHECK(mine && mine->state == LANGUAGE_MISSING);
    // Told to look again (as after an install), it says so again if
    // there is still none.
    language_retry(rust);
    command(&f, "b celix_hint_probe.rs");
    command(&f, "o celix_hint_probe.rs");
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && message_text(&f, "No grammar for rust"));

    CHECK(test_remove_tree(&f.check, HINT_FILES, ARRAY_COUNT(HINT_FILES)));
    fixture_end(&f);
}

// ":grammar-install" in the editor: what it says when it cannot start, and
// that how an install ended reaches the message line. (The installing
// itself is tests/editor/test_grammar_install.c's.) The runtime directory is
// cleared before and after, whatever happened in between, so that a failed run
// leaves nothing to fail the next; and the command that installs every
// language of the open files is given only when the C grammar has loaded,
// because for a C file that failed to load it would start a real install.
static void test_grammar_install_command(void) {
    static Fixture f; // too big for the stack
    Language *c;
    Status st;

    if (!fixture_start(&f)) return;
    CHECK(test_remove_all(&f.check, S(USER_RUNTIME)));
    // No runtime directory, no event loop: nothing to install into or with.
    command(&f, "grammar-install rust");
    CHECK(f.ed.message_is_error && message_text(&f, "no language called 'rust'"));
    st = dir_create(&f.check, S(USER_RUNTIME));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    CHECK(test_write_file(&f.check, S(USER_RUNTIME "/languages.toml"),
                          S("[nosource]\nfile-types = [\"nsrc\"]\npath = \"not/full\"\n")));
    CHECK(editor_add_runtime_dir(&f.ed, S(USER_RUNTIME)) == CX_OK);
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    command(&f, "grammar-install rust");
    CHECK(f.ed.message_is_error && message_text(&f, "not available here"));

    if (!fixture_attach_loop(&f, NULL, NULL)) goto done;
    // Names that are not languages, and a file that is in none.
    command(&f, "grammar-install cobol");
    CHECK(f.ed.message_is_error && message_text(&f, "no language called 'cobol'"));
    command(&f, "grammar-install");
    CHECK(f.ed.message_is_error && message_text(&f, "in no language celix knows"));
    // One that is being loaded, and then installed already.
    c = languages_by_name(&f.ed.languages, S("c"));
    CHECK(c != NULL);
    if (!c) goto done;
    {
        Err err = {0};
        CHECK(language_load_soon(&f.ed.languages, c, &(LanguageBackground){f.loop, NULL, NULL},
                                 &f.scratch, &err) == CX_OK);
    }
    command(&f, "o celix_install_probe.c");
    CHECK(c->state == LANGUAGE_LOADING);
    if (c->state != LANGUAGE_LOADING) goto done;
    command(&f, "grammar-install");
    CHECK(!f.ed.message_is_error && message_text(&f, "c: its grammar is being loaded"));
    CHECK(!f.ed.grammar_install.running && loop_run(f.loop) == CX_OK);
    CHECK(c->state == LANGUAGE_READY);
    if (c->state != LANGUAGE_READY) goto done;
    command(&f, "grammar-install");
    CHECK(!f.ed.message_is_error && message_text(&f, "c: its grammar is installed already"));
    // One the list gives no source for: the install ends at once, badly,
    // and the message line has why. It goes into the first runtime
    // directory, the user's.
    CHECK(str_eq(editor_install_dir(&f.ed), S(USER_RUNTIME)));
    command(&f, "grammar-install nosource");
    CHECK(f.ed.message_is_error && message_text(&f, "nosource: languages.toml gives a path with no source"));
    CHECK(!f.ed.grammar_install.running && f.wakes >= 1);
    CHECK(loop_run(f.loop) == CX_OK);

done:
    CHECK(test_remove_all(&f.check, S(USER_RUNTIME)));
    fixture_end(&f);
}

#define PROMPT_STATE "celix_prompt_state"

static const char *const PROMPT_FILES[] = {
    USER_RUNTIME "/",
    USER_RUNTIME "/languages.toml=",
    PROMPT_STATE "/",
    PROMPT_STATE "/no-grammar-prompt=",
    "celix_prompt_probe.rs=",
    "celix_prompt_probe.go=",
    "celix_prompt_probe.py=",
    "celix_prompt_probe.nsrc=",
};

// Opening a file whose language has no installed grammar prompts with
// [Yes] [No] [No (don't ask again)]: Yes runs grammar-install, No dismisses
// for that language for this session, and No (don't ask again) persists
// across sessions until re-enabled with `:set grammar-prompt true`.
static void test_grammar_prompt(void) {
    static Fixture f;
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Status st;

    if (!fixture_start(&f)) return;
    CHECK(test_remove_tree(&f.check, PROMPT_FILES, ARRAY_COUNT(PROMPT_FILES)));
    st = dir_create(&f.check, S(USER_RUNTIME));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    CHECK(test_write_file(&f.check, S(USER_RUNTIME "/languages.toml"),
                          S("[nosource]\nfile-types = [\"nsrc\"]\npath = \"not/full\"\n")));
    CHECK(editor_add_runtime_dir(&f.ed, S(USER_RUNTIME)) == CX_OK);
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    f.ed.grammar_prompt_dir = S(PROMPT_STATE);
    if (!fixture_attach_loop(&f, NULL, NULL)) goto done;

    // Missing grammar opens the 3-button dialog; `n` chooses No without
    // disabling future prompts for other languages.
    CHECK(test_write_file(&f.check, S("celix_prompt_probe.rs"), S("fn main() {}\n")));
    command(&f, "o celix_prompt_probe.rs");
    CHECK(draw(&f, &g, &cursor));
    CHECK(f.ed.dialog.box.shown && f.ed.dialog.count == 3 && f.ed.dialog.cancel == 1);
    CHECK(strcmp(f.ed.dialog.choices[0].label, "Yes") == 0);
    CHECK(strcmp(f.ed.dialog.choices[1].label, "No") == 0);
    CHECK(strcmp(f.ed.dialog.choices[2].label, "No (don't ask again)") == 0);
    press(&f, "n");
    CHECK(!f.ed.dialog.box.shown && f.ed.grammar_prompt);
    CHECK(draw(&f, &g, &cursor) && !f.ed.dialog.box.shown);

    // Another missing language prompts again; choosing "No (don't ask again)"
    // turns prompts off and saves the marker file.
    CHECK(test_write_file(&f.check, S("celix_prompt_probe.go"), S("package main\n")));
    command(&f, "o celix_prompt_probe.go");
    CHECK(draw(&f, &g, &cursor) && f.ed.dialog.box.shown);
    press(&f, "right");
    press(&f, "right");
    press(&f, "enter");
    CHECK(!f.ed.dialog.box.shown && !f.ed.grammar_prompt);
    CHECK(file_exists(&f.check, S(PROMPT_STATE "/no-grammar-prompt")));

    // A third missing language no longer pops up the dialog.
    CHECK(test_write_file(&f.check, S("celix_prompt_probe.py"), S("x = 1\n")));
    command(&f, "o celix_prompt_probe.py");
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && !f.ed.dialog.box.shown);
    CHECK(message_text(&f, "No grammar for python is installed"));

    fixture_end(&f);

    // A fresh session with the same state dir respects the saved dismissal,
    // and `:set grammar-prompt true` removes the marker and re-enables it.
    if (!fixture_start(&f)) return;
    CHECK(editor_add_runtime_dir(&f.ed, S(USER_RUNTIME)) == CX_OK);
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    f.ed.grammar_prompt_dir = S(PROMPT_STATE);
    if (!fixture_attach_loop(&f, NULL, NULL)) goto done;

    command(&f, "o celix_prompt_probe.rs");
    CHECK(draw(&f, &g, &cursor) && !f.ed.dialog.box.shown && !f.ed.grammar_prompt);

    command(&f, "set grammar-prompt true");
    CHECK(f.ed.grammar_prompt && !file_exists(&f.check, S(PROMPT_STATE "/no-grammar-prompt")));

    // Choosing Yes starts grammar-install for the language.
    CHECK(test_write_file(&f.check, S("celix_prompt_probe.nsrc"), S("hello\n")));
    command(&f, "o celix_prompt_probe.nsrc");
    CHECK(draw(&f, &g, &cursor) && f.ed.dialog.box.shown);
    press(&f, "y");
    CHECK(!f.ed.dialog.box.shown);
    CHECK(f.ed.message_is_error &&
          message_text(&f, "nosource: languages.toml gives a path with no source"));
    CHECK(loop_run(f.loop) == CX_OK);

done:
    CHECK(test_remove_tree(&f.check, PROMPT_FILES, ARRAY_COUNT(PROMPT_FILES)));
    fixture_end(&f);
}

void test_languages_file(void) {
    test_grammar_install_command();
    test_grammar_prompt();
    test_languages_file_shipped();
    test_languages_file_problems();
    test_languages_file_merge();
    test_languages_file_in_editor();
}
