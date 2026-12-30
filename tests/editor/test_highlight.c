// Syntax highlighting as the editor does it: which documents get it, when,
// and what ends up in the frame.
#include "platform/file.h"

#include "core/str.h"
#include "platform/job.h"
#include "syntax/scope.h"

#include "editor_fixture.h"

#define PROBE "celix_highlight_probe.c"
#define PROBE_TXT "celix_highlight_probe.txt"
#define PROBE_C2 "celix_highlight_probe_2.c"
#define PROBE_SCRIPT "celix_highlight_script"
#define PROBE_UPPER "celix_highlight_upper.C"
#define PROBE_INDENTED "celix_highlight_indented.py"
#define PROBE_JSON "celix_highlight_tabs.json"
#define BAD_RUNTIME "celix_highlight_runtime"

static const char SOURCE[] = "// note\n"
                             "int main(void) {\n"
                             "    return 42;\n"
                             "}\n";

// The text starts after a gutter of a diagnostic's mark, three digits and
// a space.
#define TEXT_X 5

// True if the `len` cells from (x, y) are all drawn in the colour the
// theme gives `scope` (the text's own colour for SCOPE_NONE).
static bool cells_are(const Fixture *f, const Grid *g, i32 x, i32 y, i32 len, Scope scope) {
    const Theme *theme = &f->ed.theme;
    Color want = theme->scopes[theme_scope_for(theme, str_from_cstr(scope_name(scope)))].style.fg;
    i32 i;
    if (want == COLOR_DEFAULT) want = f->ed.theme.text.fg;
    for (i = 0; i < len; i++) {
        if (grid_cell_const(g, x + i, y)->style.fg != want) {
            fprintf(stderr, "  cell (%d, %d) has colour %08x, wanted %08x\n", (int)(x + i), (int)y,
                    (unsigned)grid_cell_const(g, x + i, y)->style.fg, (unsigned)want);
            return false;
        }
    }
    return true;
}

static void remove_file(Fixture *f, const char *name) {
    Status st = file_remove(&f->check, str_from_cstr(name));
    CHECK(st == CX_OK || st == CX_ERR_NOT_FOUND);
}

static void test_highlight_frames(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(test_write_file(&f.check, S(PROBE), str_from_cstr(SOURCE)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    f.ed.syntax_held = true;
    command(&f, "o " PROBE);

    // Held, as for the application's first frame: the document has its
    // language, nothing is loaded, and the text is plain.
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "return 42;"));
    CHECK(cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_NONE));
    CHECK(f.ed.doc->syntax.language != NULL &&
          f.ed.doc->syntax.language->state == LANGUAGE_UNLOADED);

    // Let go, the next frame has colour.
    f.ed.syntax_held = false;
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    CHECK(f.ed.doc->syntax.language != NULL && syntax_is_current(&f.ed.doc->syntax));
    CHECK(cells_are(&f, &g, TEXT_X + 1, 0, 6, SCOPE_COMMENT)); // "/ note": the first is the cursor
    CHECK(cells_are(&f, &g, TEXT_X, 1, 3, SCOPE_TYPE));        // int
    CHECK(cells_are(&f, &g, TEXT_X + 4, 1, 4, SCOPE_FUNCTION)); // main
    CHECK(cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_KEYWORD)); // return
    CHECK(cells_are(&f, &g, TEXT_X + 11, 2, 2, SCOPE_NUMBER)); // 42
    CHECK(cells_are(&f, &g, TEXT_X + 13, 2, 1, SCOPE_NONE));   // ;
    CHECK(cells_are(&f, &g, TEXT_X, 3, 1, SCOPE_NONE));        // }
    // The cursor's cell keeps the cursor's look, and nothing outside the
    // text is coloured.
    CHECK(style_eq(grid_cell_const(&g, TEXT_X, 0)->style, f.ed.theme.cursor));
    CHECK(style_eq(grid_cell_const(&g, 3, 2)->style, f.ed.theme.line_number)); // the "3"
    CHECK(style_eq(grid_cell_const(&g, 0, 5)->style, f.ed.theme.past_end));

    // Typing moves the colours with the text, frame by frame.
    press(&f, "i");
    type(&f, "int x;\n");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "int x;") && row_has(&g, 3, "return 42;"));
    CHECK(cells_are(&f, &g, TEXT_X, 0, 3, SCOPE_TYPE));
    CHECK(cells_are(&f, &g, TEXT_X, 1, 7, SCOPE_COMMENT));
    CHECK(cells_are(&f, &g, TEXT_X + 4, 3, 6, SCOPE_KEYWORD));
    type(&f, "/* ");
    CHECK(draw(&f, &g, &cursor)); // half a comment: whatever it is taken for, nothing breaks
    type(&f, "*/");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "/* */// note"));
    CHECK(cells_are(&f, &g, TEXT_X, 1, 5, SCOPE_COMMENT));
    CHECK(cells_are(&f, &g, TEXT_X + 4, 3, 6, SCOPE_KEYWORD));
    // And undo takes them back.
    press(&f, "esc u");
    CHECK(text_is(&f, SOURCE));
    CHECK(draw(&f, &g, &cursor));
    CHECK(cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_KEYWORD));
    CHECK(cells_are(&f, &g, TEXT_X + 1, 0, 6, SCOPE_COMMENT));
    press(&f, "U");
    CHECK(draw(&f, &g, &cursor) && cells_are(&f, &g, TEXT_X + 4, 3, 6, SCOPE_KEYWORD));
    press(&f, "u");

    // Selected text keeps its colour over the selection's background.
    press(&f, "g g j j x");
    CHECK(draw(&f, &g, &cursor));
    CHECK(cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_KEYWORD));
    CHECK(grid_cell_const(&g, TEXT_X + 4, 2)->style.bg == f.ed.theme.selection.bg);
    CHECK(grid_cell_const(&g, TEXT_X + 4, 1)->style.bg == f.ed.theme.text.bg);
    press(&f, "esc g g");

    // A theme that styles what the default leaves plain (";" is captured
    // as "delimiter", another name for punctuation), and one finer than the
    // query's: the next frame draws in it, with nothing loaded again.
    CHECK(load_config(&f, "[theme]\npunctuation = \"#010203\"\n"
                          "\"keyword.control\" = \"#040506\"\n") &&
          f.ed.config.total == 0);
    CHECK(draw(&f, &g, &cursor));
    CHECK(grid_cell_const(&g, TEXT_X + 13, 2)->style.fg == color_rgb(1, 2, 3));
    CHECK(cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_KEYWORD)); // "return" is @keyword alone
    CHECK(load_config(&f, "theme = \"paper\"\n") && f.ed.config.total == 0);
    CHECK(draw(&f, &g, &cursor) && cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_KEYWORD));
    CHECK(cells_are(&f, &g, TEXT_X + 13, 2, 1, SCOPE_PUNCTUATION));
    CHECK(grid_cell_const(&g, TEXT_X + 13, 2)->style.fg != f.ed.theme.text.fg);
    CHECK(load_config(&f, ""));
    CHECK(draw(&f, &g, &cursor) && cells_are(&f, &g, TEXT_X + 13, 2, 1, SCOPE_NONE));

    // A buffer with no file, or a file that is not source, is plain; and a
    // document follows its name. With two buffers open the text starts
    // below the buffer line.
    command(&f, "new");
    press(&f, "i");
    type(&f, "return 42;");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && cells_are(&f, &g, TEXT_X, 1, 6, SCOPE_NONE));
    CHECK(f.ed.doc->syntax.language == NULL);
    command(&f, "w " PROBE_TXT);
    CHECK(draw(&f, &g, &cursor) && cells_are(&f, &g, TEXT_X, 1, 6, SCOPE_NONE));
    command(&f, "w " PROBE_C2);
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    CHECK(cells_are(&f, &g, TEXT_X, 1, 5, SCOPE_KEYWORD) || !row_has(&g, 1, "return 42;"));
    CHECK(f.ed.doc->syntax.language != NULL);
    command(&f, "w! " PROBE_TXT);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language == NULL);
    CHECK(cells_are(&f, &g, TEXT_X, 1, 6, SCOPE_NONE));

    remove_file(&f, PROBE);
    remove_file(&f, PROBE_TXT);
    remove_file(&f, PROBE_C2);
    fixture_end(&f);
}

// Only what is on screen is asked about, wherever the view is.
static void test_highlight_scrolled(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    StrBuf text;
    int i;
    bool ok = true;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    strbuf_init(&text, &f.perm);
    for (i = 0; i < 500 && ok; i++) {
        ok = strbuf_appendf(&text, "int value_%03d = %d; // line\n", i, i) == CX_OK;
    }
    CHECK(ok && test_write_file(&f.check, S(PROBE), strbuf_str(&text)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    command(&f, "o " PROBE);

    f.ed.scrolloff = 0; // rows are counted from the cursor's below
    press(&f, "g e"); // the last line
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line > 400);
    CHECK(row_has(&g, 0, "int value_4"));
    CHECK(cells_are(&f, &g, TEXT_X, 0, 3, SCOPE_TYPE));
    CHECK(row_has(&g, 0, "; // line") && cells_are(&f, &g, TEXT_X + 21, 0, 7, SCOPE_COMMENT));
    press(&f, "2 5 0 g g"); // line 250, which is not on screen
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "int value_249"));
    CHECK(cells_are(&f, &g, TEXT_X + 1, 0, 2, SCOPE_TYPE)); // "nt": the cursor is on the "i"
    // A long line scrolled sideways: colours go with the characters.
    press(&f, "g l");
    editor_resize(&f.ed, 20, 10);
    CHECK(draw(&f, &g, &cursor) && f.ed.view->left_column > 0);
    {
        char row[512];
        const char *at;
        CHECK(row_text(&g, 0, row));
        at = strstr(row, "//");
        CHECK(at != NULL);
        if (at) CHECK(cells_are(&f, &g, (i32)(at - row), 0, 2, SCOPE_COMMENT));
    }

    remove_file(&f, PROBE);
    fixture_end(&f);
}

// The column of the first cell of row `y` from which the cells spell
// `part`, ASCII; -1 if none does.
static i32 cells_spell(const Grid *g, i32 y, const char *part) {
    i32 x, k, len = (i32)strlen(part);
    for (x = 0; x + len <= g->width; x++) {
        for (k = 0; k < len; k++) {
            Str t = grid_cell_text(g, grid_cell_const(g, x + k, y));
            if (t.len != 1 || t.ptr[0] != (u8)part[k]) break;
        }
        if (k == len) return x;
    }
    return -1;
}

// The line is mostly one comment, so that parsing it is quick on any build.
// A line far longer than VIEW_HIGHLIGHT_MAX_BYTES has its colour wherever
// the view shows it, with soft wrap or without, and the colour asked for is
// that of what is drawn, not of the line from its start.
static void test_highlight_long_line(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    StrBuf text;
    i32 at;
    int i;
    bool ok = true;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    strbuf_init(&text, &f.perm);
    ok = strbuf_append(&text, S("/*")) == CX_OK;
    for (i = 0; i < 150000 && ok; i++) ok = strbuf_append(&text, S("x ")) == CX_OK;
    if (ok) ok = strbuf_append(&text, S("*/ ")) == CX_OK;
    for (i = 0; i < 200 && ok; i++) ok = strbuf_append(&text, S("int a; ")) == CX_OK;
    CHECK(ok && test_write_file(&f.check, S(PROBE), strbuf_str(&text)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    command(&f, "o " PROBE);
    press(&f, "g l");
    CHECK(draw(&f, &g, &cursor) && syntax_is_current(&f.ed.doc->syntax));
    at = cells_spell(&g, 0, "int");
    CHECK(at > 0 && cells_are(&f, &g, at, 0, 3, SCOPE_TYPE));
    CHECK(f.ed.doc->syntax.cache_to - f.ed.doc->syntax.cache_from < 100);
    command(&f, "set soft-wrap true");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_offset > (isize)VIEW_HIGHLIGHT_MAX_BYTES);
    at = cells_spell(&g, 0, "int");
    CHECK(at > 0 && cells_are(&f, &g, at, 0, 3, SCOPE_TYPE));
    at = cells_spell(&g, 7, "int");
    CHECK(at > 0 && cells_are(&f, &g, at, 7, 3, SCOPE_TYPE));
    CHECK(f.ed.doc->syntax.cache_to - f.ed.doc->syntax.cache_from < 1000);

    remove_file(&f, PROBE);
    fixture_end(&f);
}

// A language's `indent.tab-width` sets the tab stops of its files: a tab is
// drawn to them, from the first frame on, grammar or none, and the cursor's
// column and the column a move down keeps are counted by them.
static void test_highlight_language_tab_width(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(test_write_file(&f.check, S(PROBE_JSON), S("\tab\n  xy\n")));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    f.ed.syntax_held = true;
    command(&f, "o " PROBE_JSON);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1   ab"));
    f.ed.syntax_held = false;
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language);
    CHECK(f.ed.tab_width == 4 && editor_tab_width(&f.ed) == 2); // json's
    CHECK(row_is(&g, 0, "   1   ab"));
    press(&f, "l");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 8, "1:3/"));
    press(&f, "j");
    CHECK(sel_is(&f, "6-7"));

    remove_file(&f, PROBE_JSON);
    fixture_end(&f);
}

static const char *const BAD_RUNTIME_TREE[] = {
    BAD_RUNTIME "/",
    BAD_RUNTIME "/queries/",
    BAD_RUNTIME "/queries/c/",
    BAD_RUNTIME "/queries/c/highlights.scm=(no_such_thing) @keyword\n",
};

// A language whose files are broken says so once and the text stays plain.
static void test_highlight_broken(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(test_write_file(&f.check, S(PROBE), str_from_cstr(SOURCE)));
    // A runtime directory, ahead of the real one, whose C query is wrong.
    CHECK(test_make_tree(&f.check, BAD_RUNTIME_TREE, ARRAY_COUNT(BAD_RUNTIME_TREE)));
    CHECK(editor_add_runtime_dir(&f.ed, S(BAD_RUNTIME)) == CX_OK);
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);

    command(&f, "o " PROBE);
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && message_text(&f, "highlights.scm"));
    CHECK(cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_NONE));
    // The next key clears the message, and it does not come back.
    press(&f, "j");
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    CHECK(cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_NONE));
    // Editing such a document works as ever.
    press(&f, "i");
    type(&f, "x");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);

    remove_file(&f, PROBE);
    CHECK(test_remove_tree(&f.check, BAD_RUNTIME_TREE, ARRAY_COUNT(BAD_RUNTIME_TREE)));
    fixture_end(&f);
}

// A frame whose colours cannot be worked out is drawn plain, and says why.
static void test_highlight_out_of_memory(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Arena small = {0};
    StrBuf text;
    int i;
    bool ok = true;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    // Three long lines: the colours of a screen of them run from the first
    // line's start into the third, and take more memory than `small` holds.
    strbuf_init(&text, &f.perm);
    for (i = 0; i < 6000 && ok; i++) {
        ok = strbuf_append(&text, i % 2000 == 1999 ? S("int a;\n") : S("int a; ")) == CX_OK;
    }
    CHECK(ok && test_write_file(&f.check, S(PROBE), strbuf_str(&text)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    command(&f, "o " PROBE);
    CHECK(draw(&f, &g, &cursor) && cells_are(&f, &g, TEXT_X + 1, 0, 2, SCOPE_TYPE));

    // An edit, so that the colours of the last frame cannot be given again.
    press(&f, "i");
    type(&f, "x");
    press(&f, "esc");
    CHECK(arena_init(&small, KB(64)) == CX_OK);
    f.ed.scratch = &small;
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "int a; int a;"));
    CHECK(cells_are(&f, &g, TEXT_X + 3, 0, 2, SCOPE_NONE) && message_text(&f, "colour"));
    f.ed.scratch = &f.scratch;
    arena_destroy(&small);

    remove_file(&f, PROBE);
    fixture_end(&f);
}

// With an event loop, a large file is drawn plain at once and gets its
// colour when the parse, on another thread, is done.
static void test_highlight_background(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    StrBuf text;
    // Twelve thousand lines: the gutter is a mark, five digits and a space.
    const i32 x0 = 7;
    int i;
    bool ok = true;

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 60, 10);
    strbuf_init(&text, &f.perm);
    for (i = 0; i < 12000 && ok; i++) {
        ok = strbuf_appendf(&text, "int value_%05d = %d; // line\n", i, i) == CX_OK;
    }
    CHECK(ok && text.len >= (isize)SYNTAX_BACKGROUND_BYTES);
    CHECK(test_write_file(&f.check, S(PROBE), strbuf_str(&text)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    f.ed.parse_budget_ms = 0;
    command(&f, "o " PROBE);

    // The language is loaded synchronously, while the parse goes straight to
    // the background when the budget is zero and the status line says so.
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "int value_00001"));
    CHECK(f.ed.doc->syntax.language->state == LANGUAGE_READY);
    CHECK(row_has(&g, 8, "parsing..."));
    CHECK(syntax_is_parsing(&f.ed.doc->syntax) && f.wakes == 0);
    CHECK(cells_are(&f, &g, x0 + 1, 1, 2, SCOPE_NONE));
    // Editing meanwhile is as ever, and still plain.
    press(&f, "i");
    type(&f, "/* new */ ");
    press(&f, "esc j"); // and the cursor out of the first line's way
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "/* new */ int value_00000"));
    CHECK(syntax_is_parsing(&f.ed.doc->syntax));
    CHECK(cells_are(&f, &g, x0 + 1, 1, 2, SCOPE_NONE));
    // The parse ends, the editor asks for a frame, and that frame has
    // colour, with the edit made meanwhile taken in.
    CHECK(loop_run(f.loop) == CX_OK && f.wakes == 1);
    f.ed.parse_budget_ms = 50;
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    // (On a very slow machine, taking in the edit may itself go to the
    // background: wait for that too.)
    while (syntax_is_parsing(&f.ed.doc->syntax)) {
        CHECK(loop_run(f.loop) == CX_OK);
        CHECK(draw(&f, &g, &cursor));
    }
    {
        char row[512];
        CHECK(row_text(&g, 8, row) && strstr(row, "parsing") == NULL);
    }
    CHECK(syntax_is_current(&f.ed.doc->syntax) && !syntax_is_parsing(&f.ed.doc->syntax));
    CHECK(cells_are(&f, &g, x0 + 1, 1, 2, SCOPE_TYPE));    // "nt" of the second line
    CHECK(cells_are(&f, &g, x0, 0, 9, SCOPE_COMMENT));     // the comment typed meanwhile
    CHECK(cells_are(&f, &g, x0 + 10, 0, 3, SCOPE_TYPE));   // "int", ten columns along

    // Closing the editor while a parse runs waits for the parse to stop.
    f.ed.parse_budget_ms = 0;
    command(&f, "bc!"); // the file's buffer, changes and all
    command(&f, "o " PROBE);
    CHECK(draw(&f, &g, &cursor) && syntax_is_parsing(&f.ed.doc->syntax));
    CHECK(f.ed.languages.parses_running == 1);
    remove_file(&f, PROBE);
    fixture_end(&f);
}

// With an event loop, opening a file loads its language synchronously so
// the very first frame has colour and text objects; and an explicit
// background load via language_load_soon is waited for on shutdown.
static void test_highlight_language_loading(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!fixture_start(&f) || !fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(test_write_file(&f.check, S(PROBE), str_from_cstr(SOURCE)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    command(&f, "o " PROBE);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "return 42;"));
    CHECK(f.ed.doc->syntax.language != NULL &&
          f.ed.doc->syntax.language->state == LANGUAGE_READY);
    CHECK(f.wakes == 0 && cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_KEYWORD));
    f.ed.message[0] = 0;
    press(&f, "j m a f");
    CHECK(f.ed.message[0] == 0 && sel_is(&f, "8-41"));
    remove_file(&f, PROBE);
    fixture_end(&f);

    if (!fixture_start(&f) || !fixture_attach_loop(&f, NULL, NULL)) return;
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    {
        Language *c = languages_by_name(&f.ed.languages, S("c"));
        Err err = {0};
        CHECK(c != NULL);
        if (c) {
            CHECK(language_load_soon(&f.ed.languages, c, &(LanguageBackground){f.loop, NULL, NULL},
                                     &f.scratch, &err) == CX_OK);
            CHECK(c->state == LANGUAGE_LOADING && f.ed.languages.loads_running == 1);
        }
    }
    fixture_end(&f);
}

// :set-language gives a buffer a language its file name does not, and it
// stays when the file is saved under another name.
static void test_highlight_chosen_language(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(test_write_file(&f.check, S(PROBE_TXT), str_from_cstr(SOURCE)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    command(&f, "o " PROBE_TXT);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language == NULL);
    command(&f, "lang");
    CHECK(message_text(&f, "Language: none"));
    command(&f, "set-language nonesuch");
    CHECK(f.ed.message_is_error && message_text(&f, "no language called 'nonesuch'"));

    command(&f, "set-language c");
    CHECK(message_text(&f, "Language: c") && f.ed.doc->syntax.language != NULL);
    CHECK(draw(&f, &g, &cursor) && cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_KEYWORD));
    command(&f, "set-language auto");
    CHECK(message_text(&f, "Language: none") && f.ed.doc->language_chosen == NULL);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language == NULL);
    command(&f, "set-language c");
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language != NULL);
    command(&f, "set-language");
    CHECK(message_text(&f, "Language: none") && f.ed.doc->language_chosen == NULL);
    command(&f, "set-language c");
    CHECK(draw(&f, &g, &cursor));
    command(&f, "w! " PROBE_C2);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language != NULL);
    command(&f, "set-language");
    CHECK(message_text(&f, "Language: c"));

    remove_file(&f, PROBE_TXT);
    remove_file(&f, PROBE_C2);
    fixture_end(&f);
}

// A file with no extension is in the language its first line names, a
// capital extension is still the language's, and the language's indentation
// is the one in force unless the file has its own.
static void test_highlight_detected_language(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(test_write_file(&f.check, S(PROBE_SCRIPT), S("#!/usr/bin/env python3\nx = 1\n")));
    CHECK(test_write_file(&f.check, S(PROBE_UPPER), str_from_cstr(SOURCE)));
    CHECK(test_write_file(&f.check, S(PROBE_INDENTED), S("def f():\n  return 1\n")));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);

    command(&f, "o " PROBE_SCRIPT);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language);
    CHECK(f.ed.doc->syntax.language && strcmp(f.ed.doc->syntax.language->name, "python") == 0);
    CHECK(f.ed.doc->language_detected_known && editor_indent(&f.ed) == 4);
    CHECK(editor_indent_width(&f.ed) == 4);

    // The first line is not looked at again until the file or its name changes.
    f.ed.doc->language_detected = NULL;
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language == NULL);
    CHECK(document_set_path(f.ed.doc, S(PROBE_UPPER)) == CX_OK && !f.ed.doc->language_detected_known);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language &&
          strcmp(f.ed.doc->syntax.language->name, "c") == 0);

    command(&f, "o " PROBE_INDENTED);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->indent_known && editor_indent(&f.ed) == 2);

    remove_file(&f, PROBE_SCRIPT);
    remove_file(&f, PROBE_UPPER);
    remove_file(&f, PROBE_INDENTED);
    fixture_end(&f);
}

void test_highlight(void) {
    test_highlight_detected_language();
    test_highlight_chosen_language();
    test_highlight_background();
    test_highlight_language_loading();
    test_highlight_frames();
    test_highlight_scrolled();
    test_highlight_long_line();
    test_highlight_language_tab_width();
    test_highlight_broken();
    test_highlight_out_of_memory();
}
