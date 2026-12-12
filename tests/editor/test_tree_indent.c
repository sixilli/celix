// Indentation from the syntax tree: new lines (Enter, o, O) and the reindent
// command, on small C files, by the C indent query the build puts in the
// runtime directory.
#include "platform/file.h"

#include "core/str.h"

#include "editor_fixture.h"

#define PROBE "celix_indent_probe.c"

// Writes `text` to PROBE and opens it, indented by four spaces, in an editor
// that can load grammars.
static bool open_probe(Fixture *f, const char *text) {
    if (!fixture_start(f)) return false;
    if (!test_write_file(&f->check, S(PROBE), str_from_cstr(text))) return false;
    if (editor_add_runtime_dir(&f->ed, S(TEST_RUNTIME_DIR)) != CX_OK) return false;
    command(f, "o " PROBE);
    command(f, "indent-style 4");
    f->ed.message[0] = 0;
    return true;
}

static void close_probe(Fixture *f) {
    Status st = file_remove(&f->check, S(PROBE));
    CHECK(st == CX_OK);
    fixture_end(f);
}

// Enter between a bracket and its partner puts the partner on a line of its
// own, and the cursor on an empty line between, a level deeper.
static void test_tree_indent_between_braces(void) {
    static Fixture f; // too big for the stack
    CHECK(open_probe(&f, "int f(void) {}\n"));
    if (!f.ready) return;
    cursor_at(&f, 13);
    press(&f, "i");
    type(&f, "\n");
    CHECK(text_is(&f, "int f(void) {\n    \n}\n") && sel_is(&f, "18-18"));
    type(&f, "x;");
    CHECK(text_is(&f, "int f(void) {\n    x;\n}\n"));
    close_probe(&f);
}

// Enter in a call's arguments lines the rest up after the "(", the blanks
// before it dropped.
static void test_tree_indent_aligned(void) {
    static Fixture f;
    CHECK(open_probe(&f, "int f(void) {\n    g(a, b);\n}\n"));
    if (!f.ready) return;
    cursor_at(&f, 22);
    press(&f, "i");
    type(&f, "\n");
    CHECK(text_is(&f, "int f(void) {\n    g(a,\n      b);\n}\n") && sel_is(&f, "29-29"));
    close_probe(&f);
}

// A line opened below the statement of an if without braces goes back to
// the if's level; one opened above the closing brace is inside the block.
static void test_tree_indent_open_lines(void) {
    static Fixture f;
    CHECK(open_probe(&f, "int f(int x) {\n    if (x)\n        y();\n}\n"));
    if (!f.ready) return;
    press(&f, "j j o");
    type(&f, "z();");
    press(&f, "esc j O");
    type(&f, "w;");
    CHECK(text_is(&f, "int f(int x) {\n    if (x)\n        y();\n    z();\n    w;\n}\n"));
    close_probe(&f);
}

// Reindenting changes only the blanks lines start with, as one step; a line
// aligned after a "(" moves with the line the "(" is on.
static void test_tree_indent_reindent(void) {
    static Fixture f;
    CHECK(open_probe(&f, "int f(void) {\nx;\n      if (a) {\ny(b,\n  c);\n}\n}\n"));
    if (!f.ready) return;
    press(&f, "% space c i");
    CHECK(text_is(&f, "int f(void) {\n    x;\n    if (a) {\n        y(b,\n          c);\n"
                      "    }\n}\n"));
    press(&f, "u");
    CHECK(text_is(&f, "int f(void) {\nx;\n      if (a) {\ny(b,\n  c);\n}\n}\n"));
    command(&f, "indent-style tabs");
    press(&f, "% space c i");
    CHECK(text_is(&f, "int f(void) {\n\tx;\n\tif (a) {\n\t\ty(b,\n\t\t  c);\n\t}\n}\n"));
    close_probe(&f);
}

void test_tree_indent(void) {
    test_tree_indent_between_braces();
    test_tree_indent_aligned();
    test_tree_indent_open_lines();
    test_tree_indent_reindent();
}
