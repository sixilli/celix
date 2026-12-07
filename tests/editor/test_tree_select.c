// Selecting by the syntax tree: out to the node around, in to the first
// node inside, across to the nodes beside. On a small C file.
#include "platform/file.h"

#include "core/str.h"
#include "editor/cursor.h"

#include "editor_fixture.h"

#define PROBE "celix_tree_probe.c"

//                            0         1         2         3         4
//                            01234567890123456789012345678901234567890123456789
static const char SOURCE[] = "int add(int a, int b) {\n"   //  0..23
                             "    return a + b * 2;\n"     // 24..45
                             "}\n"                         // 46..47
                             "int z;\n";                   // 48..54

// Opens the probe file in an editor that can load grammars.
static bool open_probe(Fixture *f) {
    fixture_start(f);
    if (!f->ready) return false;
    if (!test_write_file(&f->check, S(PROBE), str_from_cstr(SOURCE))) return false;
    if (editor_add_runtime_dir(&f->ed, S(TEST_RUNTIME_DIR)) != CX_OK) return false;
    command(f, "o " PROBE);
    f->ed.message[0] = 0;
    return true;
}

static void close_probe(Fixture *f) {
    Status st = file_remove(&f->check, S(PROBE));
    CHECK(st == CX_OK);
    fixture_end(f);
}

// Puts the cursor on the character at `pos`.
static void cursor_at(Fixture *f, isize pos) {
    Selection sel;
    Range r = range_new(pos, pos + 1);
    CHECK(selection_from_ranges(&f->check, &r, 1, 0, &sel) == CX_OK);
    CHECK(document_set_selection(f->ed.doc, &sel) == CX_OK);
}

static void test_tree_expand_shrink(void) {
    static Fixture f; // too big for the stack
    CHECK(open_probe(&f));
    if (!f.ready) return;

    // From the "b" of "a + b * 2": the name, the product, the sum, the
    // statement, the block, the function, the file; and no further.
    cursor_at(&f, 39);
    press(&f, "A-o");
    CHECK(sel_is(&f, "39-44")); // b * 2 (the name is the cursor already)
    press(&f, "A-o");
    CHECK(sel_is(&f, "35-44")); // a + b * 2
    press(&f, "A-o");
    CHECK(sel_is(&f, "28-45")); // return a + b * 2;
    press(&f, "A-o");
    CHECK(sel_is(&f, "22-47")); // { ... }
    press(&f, "A-o");
    CHECK(sel_is(&f, "0-47")); // the function
    press(&f, "A-o");
    CHECK(sel_is(&f, "0-55")); // the file
    press(&f, "A-o");
    CHECK(sel_is(&f, "0-55") && f.ed.message[0] == 0); // nothing above: it stays
    // And back in: each time to the first thing inside.
    press(&f, "A-i");
    CHECK(sel_is(&f, "0-47")); // the function
    press(&f, "A-i");
    CHECK(sel_is(&f, "0-3")); // int
    press(&f, "A-i");
    CHECK(sel_is(&f, "0-3")); // nothing inside a word
    // A count takes several steps; the arrow keys do the same.
    cursor_at(&f, 39);
    press(&f, "3 A-o");
    CHECK(sel_is(&f, "28-45"));
    cursor_at(&f, 39);
    press(&f, "A-up A-up A-down");
    CHECK(sel_is(&f, "35-36")); // into the sum: its first part, the "a"

    // A selection that is not a node grows to the node it lies in.
    cursor_at(&f, 37);
    press(&f, "v l l"); // "+ b"
    CHECK(sel_is(&f, "37-40"));
    press(&f, "A-o");
    CHECK(sel_is(&f, "35-44"));
    press(&f, "esc");
    // A backward selection stays backward.
    cursor_at(&f, 39);
    press(&f, "A-o A-;");
    CHECK(sel_is(&f, "44-39"));
    press(&f, "A-o");
    CHECK(sel_is(&f, "44-35"));

    // Every selection takes the step.
    cursor_at(&f, 39);
    press(&f, "C j"); // a second cursor on the line below, if it has that column
    cursor_at(&f, 8); // (back to one, wherever that left things)
    press(&f, "A-o");
    CHECK(sel_is(&f, "8-11")); // from inside a word, the word: int
    press(&f, "A-o");
    CHECK(sel_is(&f, "8-13")); // int a
    close_probe(&f);
}

static void test_tree_siblings(void) {
    static Fixture f; // too big for the stack
    CHECK(open_probe(&f));
    if (!f.ready) return;

    // Parameters, one after the other; punctuation is passed over.
    cursor_at(&f, 12); // the "a", a node by itself
    press(&f, "A-o");
    CHECK(sel_is(&f, "8-13")); // int a
    press(&f, "A-n");
    CHECK(sel_is(&f, "15-20")); // int b
    press(&f, "A-p");
    CHECK(sel_is(&f, "8-13"));
    press(&f, "A-right A-left");
    CHECK(sel_is(&f, "8-13"));
    // With nothing beside it, the node above is asked: from the last
    // parameter on to the function's body.
    press(&f, "A-n A-n");
    CHECK(sel_is(&f, "22-47"));
    // From the function to the declaration after it, and no further.
    press(&f, "A-n");
    CHECK(sel_is(&f, "48-54"));
    press(&f, "A-n");
    CHECK(sel_is(&f, "48-54"));
    press(&f, "A-p");
    CHECK(sel_is(&f, "0-47"));

    // All the parameters at once, and everything inside the parentheses.
    cursor_at(&f, 19); // the "b"
    press(&f, "A-o A-a");
    CHECK(sel_is(&f, "8-13 15-20*"));
    press(&f, "A-I"); // each parameter's parts: its type and its name
    CHECK(sel_is(&f, "8-11 12-13 15-18* 19-20"));
    press(&f, ",");
    // A word has no children: asking for them leaves it as it is.
    cursor_at(&f, 39);
    press(&f, "A-I");
    CHECK(sel_is(&f, "39-40"));

    // To the ends of the node around the cursor.
    cursor_at(&f, 39);
    press(&f, "A-e");
    CHECK(sel_is(&f, "43-44")); // the "2" that ends "b * 2"
    press(&f, "A-b");
    CHECK(sel_is(&f, "39-40")); // and back to the "b" that starts it
    cursor_at(&f, 39);
    press(&f, "v A-e");
    CHECK(sel_is(&f, "39-44")); // extending, in select mode
    press(&f, "esc");

    // The tree follows edits: the same keys after typing.
    cursor_at(&f, 35);
    press(&f, "i");
    type(&f, "(x) - ");
    press(&f, "esc");
    cursor_at(&f, 45); // the "b", six along
    press(&f, "A-o A-o");
    CHECK(sel_is(&f, "35-50")); // (x) - a + b * 2
    close_probe(&f);
}

static void test_tree_without(void) {
    static Fixture f; // too big for the stack
    static const char *const KEYS[] = {"A-o", "A-i", "A-n", "A-p", "A-a", "A-I", "A-e", "A-b"};
    usize i;
    // A file with no language, or no grammars to be had: each key says
    // so and changes nothing.
    CHECK(start_with(&f, "some words here\n"));
    if (!f.ready) return;
    for (i = 0; i < ARRAY_COUNT(KEYS); i++) {
        f.ed.message[0] = 0;
        press(&f, KEYS[i]);
        CHECK(f.ed.message_is_error && message_text(&f, "no syntax tree"));
        CHECK(sel_is(&f, "0-1") && f.ed.mode == MODE_NORMAL);
    }
    fixture_end(&f);
}

// --- Text objects ---------------------------------------------------------------

#define OBJECTS "celix_objects_probe.c"

static const char OBJECT_SOURCE[] = "/* one */\n"
                                    "// two\n"
                                    "struct P { int x; int y; };\n"
                                    "\n"
                                    "static int sum(int a, int b) {\n"
                                    "    return mul(a, b + 1);\n"
                                    "}\n"
                                    "\n"
                                    "int twice(int n) { return sum(n, n); }\n";

// Where `part` first is in the source.
static isize where(const char *part) {
    const char *at = strstr(OBJECT_SOURCE, part);
    return at ? at - OBJECT_SOURCE : -1;
}

// True if the selection is the one range that covers `part` where it is
// inside `context`, forward: for a part that is in the source more than
// once.
static bool selects_in(Fixture *f, const char *context, const char *part) {
    const char *in = strstr(context, part);
    isize from = where(context) + (in ? in - context : 0);
    char want[64];
    snprintf(want, sizeof want, "%d-%d", (int)from, (int)(from + (isize)strlen(part)));
    return sel_is(f, want);
}

// True if the selection is the one range that covers `part`, forward.
static bool selects(Fixture *f, const char *part) {
    char want[64];
    snprintf(want, sizeof want, "%d-%d", (int)where(part), (int)(where(part) + (isize)strlen(part)));
    return sel_is(f, want);
}

static bool open_objects(Fixture *f) {
    fixture_start(f);
    if (!f->ready) return false;
    if (!test_write_file(&f->check, S(OBJECTS), str_from_cstr(OBJECT_SOURCE))) return false;
    if (editor_add_runtime_dir(&f->ed, S(TEST_RUNTIME_DIR)) != CX_OK) return false;
    command(f, "o " OBJECTS);
    f->ed.message[0] = 0;
    return true;
}

static void test_text_objects_select(void) {
    static Fixture f; // too big for the stack
    Status st;
    CHECK(open_objects(&f));
    if (!f.ready) return;

    // A function, from anywhere in it: all of it, or its body.
    cursor_at(&f, where("return mul"));
    press(&f, "m a f");
    CHECK(selects(&f, "static int sum(int a, int b) {\n    return mul(a, b + 1);\n}"));
    cursor_at(&f, where("sum(int a"));
    press(&f, "m i f");
    CHECK(selects(&f, "{\n    return mul(a, b + 1);\n}"));
    // The smallest that holds the cursor: here the one-line function.
    cursor_at(&f, where("sum(n, n)"));
    press(&f, "m a f");
    CHECK(selects(&f, "int twice(int n) { return sum(n, n); }"));

    // A type: all of it (the semicolon is the declaration's, not its), or
    // what is in the braces.
    cursor_at(&f, where("int y"));
    press(&f, "m a t");
    CHECK(selects(&f, "struct P { int x; int y; }"));
    cursor_at(&f, where("int y"));
    press(&f, "m i t");
    CHECK(selects(&f, "{ int x; int y; }"));

    // A parameter: itself, or with the comma that follows it. The last
    // has none to take.
    cursor_at(&f, where("a, int b"));
    press(&f, "m i a");
    CHECK(selects(&f, "int a"));
    cursor_at(&f, where("a, int b"));
    press(&f, "m a a");
    CHECK(selects(&f, "int a,"));
    cursor_at(&f, where("b) {"));
    press(&f, "m a a");
    CHECK(selects(&f, "int b"));
    // An argument of a call is the same kind of thing.
    cursor_at(&f, where("1);"));
    press(&f, "m i a");
    CHECK(selects(&f, "b + 1"));
    cursor_at(&f, where("a, b + 1"));
    press(&f, "m a a");
    CHECK(selects_in(&f, "mul(a, b + 1)", "a,"));

    // A comment; around, the comments that follow one another.
    cursor_at(&f, where("one"));
    press(&f, "m i c");
    CHECK(selects(&f, "/* one */"));
    cursor_at(&f, where("one"));
    press(&f, "m a c");
    CHECK(selects(&f, "/* one */\n// two"));

    // Where there is no such thing around the cursor, nothing changes:
    // no function at the struct, no test anywhere in C.
    cursor_at(&f, where("int y"));
    press(&f, "m a f");
    CHECK(selects_in(&f, "int y", "i") && f.ed.message[0] == 0);
    press(&f, "m a T");
    CHECK(selects_in(&f, "int y", "i") && f.ed.message[0] == 0);
    // A key that is no object says so; escape just leaves.
    press(&f, "m a q");
    CHECK(f.ed.message_is_error && message_text(&f, "No text object goes by that key"));
    f.ed.message[0] = 0;
    press(&f, "m i esc");
    CHECK(f.ed.message[0] == 0 && f.ed.mode == MODE_NORMAL && f.ed.next_key == NULL);
    // The key after is the object, not a command: "f" here does not start
    // a search for a character.
    cursor_at(&f, where("return mul"));
    press(&f, "m i f x");
    CHECK(f.ed.next_key == NULL);

    // Every selection gets its own.
    cursor_at(&f, where("return mul"));
    press(&f, "esc");
    {
        Selection sel;
        Range two[2];
        two[0] = range_new(where("return mul"), where("return mul") + 1);
        two[1] = range_new(where("sum(n, n)"), where("sum(n, n)") + 1);
        CHECK(selection_from_ranges(&f.check, two, 2, 0, &sel) == CX_OK);
        CHECK(document_set_selection(f.ed.doc, &sel) == CX_OK);
        press(&f, "m i f");
        CHECK(f.ed.doc->selection.len == 2);
        CHECK(f.ed.doc->selection.items[0].anchor == where("{\n    return"));
        CHECK(f.ed.doc->selection.items[1].anchor == where("{ return sum"));
    }

    st = file_remove(&f.check, S(OBJECTS));
    CHECK(st == CX_OK);
    fixture_end(&f);
}

static void test_text_objects_go(void) {
    static Fixture f; // too big for the stack
    Status st;
    CHECK(open_objects(&f));
    if (!f.ready) return;

    // From the top: the first function, the next, and no further.
    cursor_at(&f, 0);
    press(&f, "] f");
    CHECK(selects(&f, "static int sum(int a, int b) {\n    return mul(a, b + 1);\n}"));
    press(&f, "] f");
    CHECK(selects(&f, "int twice(int n) { return sum(n, n); }"));
    press(&f, "] f");
    CHECK(selects(&f, "int twice(int n) { return sum(n, n); }"));
    // Back: the one before, selected facing backward, the cursor at its start.
    press(&f, "[ f");
    {
        char want[64];
        const char *fn = "static int sum(int a, int b) {\n    return mul(a, b + 1);\n}";
        snprintf(want, sizeof want, "%d-%d", (int)(where(fn) + (isize)strlen(fn)), (int)where(fn));
        CHECK(sel_is(&f, want));
    }
    press(&f, "[ f");
    CHECK(f.ed.doc->selection.items[0].head == where("static int sum")); // none before it
    // A count goes that many.
    cursor_at(&f, 0);
    press(&f, "2 ] f");
    CHECK(selects(&f, "int twice(int n) { return sum(n, n); }"));
    // It was a jump: back to where it was made from.
    press(&f, "C-o");
    CHECK(sel_is(&f, "0-1"));

    // Types, parameters and comments likewise.
    cursor_at(&f, 0);
    press(&f, "] t");
    CHECK(selects(&f, "struct P { int x; int y; }"));
    cursor_at(&f, 0);
    press(&f, "] a");
    CHECK(selects(&f, "int a,"));
    press(&f, "] a");
    CHECK(selects(&f, "int b"));
    press(&f, "] a");
    CHECK(selects_in(&f, "mul(a, b + 1)", "a,")); // on into the call's arguments
    cursor_at(&f, where("struct"));
    press(&f, "[ c");
    CHECK(f.ed.doc->selection.items[0].head == 0); // the run of comments, from its start
    cursor_at(&f, 0);
    press(&f, "] T");
    CHECK(sel_is(&f, "0-1")); // C has no tests to go to

    // In select mode the selection reaches to it.
    cursor_at(&f, 0);
    press(&f, "v ] f");
    CHECK(f.ed.doc->selection.items[0].anchor == 0);
    CHECK(cursor_pos(f.ed.doc->text, f.ed.doc->selection.items[0]) == where("static int sum"));
    press(&f, "esc");

    st = file_remove(&f.check, S(OBJECTS));
    CHECK(st == CX_OK);
    fixture_end(&f);
}

static void test_text_objects_without(void) {
    static Fixture f; // too big for the stack
    // No tree: each says so and changes nothing.
    CHECK(start_with(&f, "some words here\n"));
    if (!f.ready) return;
    press(&f, "m a f");
    CHECK(f.ed.message_is_error && message_text(&f, "no syntax tree") && sel_is(&f, "0-1"));
    f.ed.message[0] = 0;
    press(&f, "] f");
    CHECK(f.ed.message_is_error && message_text(&f, "no syntax tree") && sel_is(&f, "0-1"));
    fixture_end(&f);
}

void test_tree_select(void) {
    test_tree_expand_shrink();
    test_tree_siblings();
    test_tree_without();
    test_text_objects_select();
    test_text_objects_go();
    test_text_objects_without();
}
