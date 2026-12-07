// Syntax highlighting as the editor does it: which documents get it, when,
// and what ends up in the frame.
#include "platform/file.h"

#include "core/str.h"
#include "platform/job.h"

#include "editor_fixture.h"

#define PROBE "celix_highlight_probe.c"
#define PROBE_TXT "celix_highlight_probe.txt"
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
    Color want = f->ed.theme.syntax[scope].fg;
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
    Status st = file_remove(&f->check, (Str){(const u8 *)name, (isize)strlen(name)});
    CHECK(st == CX_OK || st == CX_ERR_NOT_FOUND);
}

static void test_highlight_frames(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(test_write_file(&f.check, S(PROBE), str_from_cstr(SOURCE)));
    command(&f, "o " PROBE);

    // With no runtime directory nothing is loaded and the text is plain:
    // this is the editor's state for its first frame.
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "return 42;"));
    CHECK(cells_are(&f, &g, TEXT_X + 4, 2, 6, SCOPE_NONE));
    CHECK(f.ed.doc->syntax.language == NULL && f.ed.languages.arena.base == NULL);

    // Given one, the next frame has colour.
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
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
    CHECK(text_is(&f, SOURCE) && draw(&f, &g, &cursor));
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

    // A buffer with no file, or a file that is not source, is plain; and a
    // document follows its name.
    command(&f, "new");
    press(&f, "i");
    type(&f, "return 42;");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && cells_are(&f, &g, TEXT_X, 0, 6, SCOPE_NONE));
    CHECK(f.ed.doc->syntax.language == NULL);
    command(&f, "w " PROBE_TXT);
    CHECK(draw(&f, &g, &cursor) && cells_are(&f, &g, TEXT_X, 0, 6, SCOPE_NONE));
    command(&f, "w " PROBE);
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    CHECK(cells_are(&f, &g, TEXT_X, 0, 5, SCOPE_KEYWORD) || !row_has(&g, 0, "return 42;"));
    CHECK(f.ed.doc->syntax.language != NULL);
    command(&f, "w " PROBE_TXT);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->syntax.language == NULL);
    CHECK(cells_are(&f, &g, TEXT_X, 0, 6, SCOPE_NONE));

    remove_file(&f, PROBE);
    remove_file(&f, PROBE_TXT);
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

    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    editor_resize(&f.ed, 60, 10);
    strbuf_init(&text, &f.perm);
    for (i = 0; i < 500 && ok; i++) {
        ok = strbuf_appendf(&text, "int value_%03d = %d; // line\n", i, i) == CX_OK;
    }
    CHECK(ok && test_write_file(&f.check, S(PROBE), strbuf_str(&text)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    command(&f, "o " PROBE);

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

// A language whose files are broken says so once and the text stays plain.
static void test_highlight_broken(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Status st;

    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(test_write_file(&f.check, S(PROBE), str_from_cstr(SOURCE)));
    // A runtime directory, ahead of the real one, whose C query is wrong.
    st = dir_create(&f.check, S(BAD_RUNTIME));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    st = dir_create(&f.check, S(BAD_RUNTIME "/queries"));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    st = dir_create(&f.check, S(BAD_RUNTIME "/queries/c"));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    CHECK(test_write_file(&f.check, S(BAD_RUNTIME "/queries/c/highlights.scm"),
                          S("(no_such_thing) @keyword\n")));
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
    remove_file(&f, BAD_RUNTIME "/queries/c/highlights.scm");
    st = dir_remove(&f.check, S(BAD_RUNTIME "/queries/c"));
    CHECK(st == CX_OK);
    st = dir_remove(&f.check, S(BAD_RUNTIME "/queries"));
    CHECK(st == CX_OK);
    st = dir_remove(&f.check, S(BAD_RUNTIME));
    CHECK(st == CX_OK);
    fixture_end(&f);
}

static void count_wake(void *user) {
    int *wakes = user;
    (*wakes)++;
}

// With an event loop, a large file is drawn plain at once and gets its
// colour when the parse, on another thread, is done.
static void test_highlight_background(void) {
    static Fixture f; // too big for the stack
    Arena loop_arena; // the loop outlives the editor, so it is not in the fixture's
    Loop *loop = NULL;
    Err err = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    StrBuf text;
    // Twelve thousand lines: the gutter is a mark, five digits and a space.
    const i32 x0 = 7;
    int wakes = 0, i;
    bool ok = true;

    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    CHECK(arena_init(&loop_arena, MB(4)) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (!loop) return;
    editor_attach_loop(&f.ed, loop, count_wake, &wakes);
    editor_resize(&f.ed, 60, 10);
    strbuf_init(&text, &f.perm);
    for (i = 0; i < 12000 && ok; i++) {
        ok = strbuf_appendf(&text, "int value_%05d = %d; // line\n", i, i) == CX_OK;
    }
    CHECK(ok && text.len >= (isize)SYNTAX_BACKGROUND_BYTES);
    CHECK(test_write_file(&f.check, S(PROBE), strbuf_str(&text)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    command(&f, "o " PROBE);

    // The frame does not wait, and says what it is waiting for.
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "int value_00001"));
    CHECK(row_has(&g, 8, "parsing..."));
    CHECK(syntax_is_parsing(&f.ed.doc->syntax) && wakes == 0);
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
    CHECK(loop_run(loop) == CX_OK && wakes == 1);
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0);
    // (On a very slow machine, taking in the edit may itself go to the
    // background: wait for that too.)
    while (syntax_is_parsing(&f.ed.doc->syntax)) {
        CHECK(loop_run(loop) == CX_OK && draw(&f, &g, &cursor));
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
    command(&f, "bc!"); // the file's buffer, changes and all
    command(&f, "o " PROBE);
    CHECK(draw(&f, &g, &cursor) && syntax_is_parsing(&f.ed.doc->syntax));
    CHECK(f.ed.languages.parses_running == 1);
    remove_file(&f, PROBE);
    fixture_end(&f);
    CHECK(job_live_count(loop) == 0);
    loop_destroy(loop);
    arena_destroy(&loop_arena);
}

void test_highlight(void) {
    test_highlight_background();
    test_highlight_frames();
    test_highlight_scrolled();
    test_highlight_broken();
}
