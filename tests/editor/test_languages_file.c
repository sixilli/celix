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
    Language *cpp, *ts, *py;
    isize i;

    CHECK(arena_init(&scratch, MB(8)) == CX_OK);
    languages_init(&l);
    // With nowhere to look there is no list, and that is said.
    CHECK(languages_file_load(&l, &scratch, &report) == CX_OK);
    CHECK(l.count == 0 && report.problems == 1 && strstr(report.first, "no languages.toml") != NULL);

    // The file celix comes with: free of mistakes, and every language in
    // it says where its grammar is to be had, by exact commit.
    report = (LanguagesFileReport){0};
    CHECK(languages_add_runtime_dir(&l, S("celix_no_such_runtime")) == CX_OK);
    CHECK(languages_add_runtime_dir(&l, S(TEST_RUNTIME_DIR)) == CX_OK);
    CHECK(languages_file_load(&l, &scratch, &report) == CX_OK);
    CHECK(report.problems == 0);
    if (report.problems) fprintf(stderr, "  %s\n", report.first);
    CHECK(l.count >= 15);
    for (i = 0; i < l.count; i++) {
        const Language *lang = &l.items[i];
        CHECK(lang->name[0] && lang->file_types[0]);
        CHECK(strncmp(lang->source, "https://", 8) == 0);
        CHECK(strlen(lang->rev) == 40);
        CHECK(lang->state == LANGUAGE_UNLOADED);
        if (lang->inherits[0]) {
            CHECK(languages_by_name(&l, str_from_cstr(lang->inherits)));
        }
    }
    CHECK(languages_for_path(&l, S("a/b/main.c"), (Str){0}) == languages_by_name(&l, S("c")));
    CHECK(languages_for_path(&l, S("lib.rs"), (Str){0}) == languages_by_name(&l, S("rust")));
    CHECK(languages_for_path(&l, S("x.py"), (Str){0}) == languages_by_name(&l, S("python")));
    cpp = languages_by_name(&l, S("cpp"));
    ts = languages_by_name(&l, S("typescript"));
    CHECK(cpp && strcmp(cpp->inherits, "c") == 0 && languages_for_path(&l, S("x.hpp"), (Str){0}) == cpp);
    CHECK(ts && strcmp(ts->path, "typescript") == 0 && strcmp(ts->inherits, "javascript") == 0);
    // Each comes with the language server usually used for it.
    for (i = 0; i < l.count; i++) CHECK(l.items[i].server_count >= 1 && l.items[i].server[0].len > 0);
    CHECK(cpp && cpp->server_count == 1 && str_eq(cpp->server[0], S("clangd")));
    CHECK(ts && ts->server_count == 2 && str_eq(ts->server[1], S("--stdio")));
    // And its comment tokens, where it has them.
    CHECK(cpp && str_eq(cpp->comment_token, S("//")));
    CHECK(cpp && str_eq(cpp->block_comment_start, S("/*")) &&
          str_eq(cpp->block_comment_end, S("*/")));
    py = languages_by_name(&l, S("python"));
    CHECK(py && str_eq(py->comment_token, S("#")) && py->block_comment_start.len == 0);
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
    CHECK(good && good->server_count == 3 && str_eq(good->server[0], S("srv")));
    CHECK(good && str_eq(good->server[1], S("--stdio")) && good->server[2].len == 0);
    CHECK(!languages_by_name(&l, S("unserved-a")) && !languages_by_name(&l, S("unserved-c")));
    // Said again without one, it has none.
    CHECK(apply(&l, &scratch, "[served]\nfile-types = [\"sv\"]\n", &report) && report.problems == 0);
    CHECK(good && good->server_count == 0 && good->server == NULL);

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

static const char *const HINT_FILES[] = {
    USER_RUNTIME "/",
    USER_RUNTIME "/languages.toml=",
    "celix_hint_probe.c=",
    "celix_hint_probe.rs=",
};

static const char *const INSTALL_FILES[] = {
    USER_RUNTIME "/",
    USER_RUNTIME "/languages.toml=",
    USER_RUNTIME "/grammars/",
    USER_RUNTIME "/grammars/sources/",
    USER_RUNTIME "/grammars/sources/nosource/",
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
    CHECK(rust && rust->source[0] == 0);                         // an entry given again is given whole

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
// itself is tests/editor/test_grammar_install.c's.)
static void test_grammar_install_command(void) {
    static Fixture f; // too big for the stack
    Status st;

    if (!fixture_start(&f)) return;
    // No runtime directory, no event loop: nothing to install into or with.
    command(&f, "grammar-install rust");
    CHECK(f.ed.message_is_error && message_text(&f, "no language called 'rust'"));
    st = dir_create(&f.check, S(USER_RUNTIME));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    CHECK(test_write_file(&f.check, S(USER_RUNTIME "/languages.toml"),
                          S("[nosource]\nfile-types = [\"nsrc\"]\n")));
    CHECK(editor_add_runtime_dir(&f.ed, S(USER_RUNTIME)) == CX_OK);
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    command(&f, "grammar-install rust");
    CHECK(f.ed.message_is_error && message_text(&f, "not available here"));

    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    // Names that are not languages, and a file that is in none.
    command(&f, "grammar-install cobol");
    CHECK(f.ed.message_is_error && message_text(&f, "no language called 'cobol'"));
    command(&f, "grammar-install");
    CHECK(f.ed.message_is_error && message_text(&f, "in no language celix knows"));
    // One that is installed already.
    command(&f, "o celix_install_probe.c");
    {
        Grid g;
        ViewCursor cursor = {0, 0, false};
        CHECK(draw(&f, &g, &cursor)); // loads the C grammar
    }
    command(&f, "grammar-install");
    CHECK(!f.ed.message_is_error && message_text(&f, "c: its grammar is installed already"));
    // One the list gives no source for: the install ends at once, badly,
    // and the message line has why. It goes into the first runtime
    // directory, the user's.
    CHECK(str_eq(editor_install_dir(&f.ed), S(USER_RUNTIME)));
    command(&f, "grammar-install nosource");
    CHECK(f.ed.message_is_error && message_text(&f, "nosource: languages.toml does not say where"));
    CHECK(!f.ed.grammar_install.running && f.wakes >= 1);
    CHECK(loop_run(f.loop) == CX_OK);

    CHECK(test_remove_tree(&f.check, INSTALL_FILES, ARRAY_COUNT(INSTALL_FILES)));
    fixture_end(&f);
}

void test_languages_file(void) {
    test_grammar_install_command();
    test_languages_file_shipped();
    test_languages_file_problems();
    test_languages_file_in_editor();
}
