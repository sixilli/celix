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

// Writes `text` to the file `path` and opens it in an editor that can load
// grammars.
static bool open_source(Fixture *f, const char *path, const char *text) {
    char line[128];
    if (!fixture_start(f)) return false;
    if (!test_write_file(&f->check, str_from_cstr(path), str_from_cstr(text))) return false;
    if (editor_add_runtime_dir(&f->ed, S(TEST_RUNTIME_DIR)) != CX_OK) return false;
    snprintf(line, sizeof line, "o %s", path);
    command(f, line);
    f->ed.message[0] = 0;
    return true;
}

static void close_probe(Fixture *f) {
    Status st = file_remove(&f->check, S(PROBE));
    CHECK(st == CX_OK);
    fixture_end(f);
}

// True if the selection is the one range that covers where `part` first is
// in `source`, forward.
static bool selects_in_text(Fixture *f, const char *source, const char *part) {
    const char *at = strstr(source, part);
    isize from = at ? at - source : -1;
    char want[64];
    snprintf(want, sizeof want, "%d-%d", (int)from, (int)(from + (isize)strlen(part)));
    return sel_is(f, want);
}

static void test_tree_expand_shrink(void) {
    static Fixture f; // too big for the stack
    CHECK(open_source(&f, PROBE, SOURCE));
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
    // And back in, through the selections it grew from, to where it began.
    press(&f, "A-i");
    CHECK(sel_is(&f, "0-47")); // the function
    press(&f, "A-i A-i A-i");
    CHECK(sel_is(&f, "35-44"));
    press(&f, "A-i");
    CHECK(sel_is(&f, "39-44"));
    press(&f, "A-i");
    CHECK(sel_is(&f, "39-40"));
    press(&f, "A-i");
    CHECK(sel_is(&f, "39-40")); // nothing to go back to, and nothing inside a name
    // A count takes several steps; the arrow keys do the same.
    cursor_at(&f, 39);
    press(&f, "3 A-o");
    CHECK(sel_is(&f, "28-45"));
    cursor_at(&f, 39);
    press(&f, "A-up A-up A-down");
    CHECK(sel_is(&f, "39-44"));
    // Once the selection has changed any other way, even to what it was, in
    // is the first node inside.
    press(&f, "A-up A-; A-; A-down");
    CHECK(sel_is(&f, "35-36")); // into the sum: its first part, the "a"
    cursor_at(&f, 39);
    press(&f, "A-o A-o 2 A-i"); // a count goes back that many
    CHECK(sel_is(&f, "39-40"));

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
    CHECK(open_source(&f, PROBE, SOURCE));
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
    if (!start_with(&f, "some words here\n")) return;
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
    return selects_in_text(f, OBJECT_SOURCE, part);
}

// From where `at` is in the source, the keys select `want`.
typedef struct SelectCase {
    const char *at;
    const char *keys;
    const char *want;
} SelectCase;

static void test_text_objects_select(void) {
    static Fixture f; // too big for the stack
    static const SelectCase CASES[] = {
        // A function, from anywhere in it: all of it, or its body; the
        // smallest that holds the cursor is the one-line function.
        {"return mul", "m a f", "static int sum(int a, int b) {\n    return mul(a, b + 1);\n}"},
        {"sum(int a", "m i f", "{\n    return mul(a, b + 1);\n}"},
        {"sum(n, n)", "m a f", "int twice(int n) { return sum(n, n); }"},
        // A type: all of it (the semicolon is the declaration's, not its), or
        // what is in the braces.
        {"int y", "m a t", "struct P { int x; int y; }"},
        {"int y", "m i t", "{ int x; int y; }"},
        // A parameter: itself, or with the comma that follows it. The last
        // has none to take.
        {"a, int b", "m i a", "int a"},
        {"a, int b", "m a a", "int a,"},
        {"b) {", "m a a", "int b"},
        {"1);", "m i a", "b + 1"},
        // A comment; around, the comments that follow one another.
        {"one", "m i c", "/* one */"},
        {"one", "m a c", "/* one */\n// two"},
    };
    usize i;
    Status st;
    CHECK(open_source(&f, OBJECTS, OBJECT_SOURCE));
    if (!f.ready) return;

    for (i = 0; i < ARRAY_COUNT(CASES); i++) {
        bool ok;
        cursor_at(&f, where(CASES[i].at));
        press(&f, CASES[i].keys);
        ok = selects(&f, CASES[i].want);
        if (!ok) {
            fprintf(stderr, "  case %d: \"%s\" at \"%s\"\n", (int)i, CASES[i].keys, CASES[i].at);
        }
        CHECK(ok);
    }
    // The last parameter's comma is not there to take; an argument is the
    // same kind of thing, and its comma is taken where it follows.
    cursor_at(&f, where("a, b + 1"));
    press(&f, "m a a");
    CHECK(selects_in(&f, "mul(a, b + 1)", "a,"));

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
    CHECK(open_source(&f, OBJECTS, OBJECT_SOURCE));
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

// Entries: the elements of lists, selected and gone between, in C; and the
// markup keys, which C has nothing for.
static void test_text_objects_entries(void) {
    static const char ENTRIES[] = "int t[] = {10, 20, 30};\n"
                                  "struct P p = {.x = 1, .y = 2};\n"
                                  "int f(int a, int b) { return g(a, b); }\n";
    static Fixture f; // too big for the stack
    Status st;
    isize twenty = (isize)(strstr(ENTRIES, "20") - ENTRIES);
    isize thirty = (isize)(strstr(ENTRIES, "30") - ENTRIES);
    isize dot_x = (isize)(strstr(ENTRIES, ".x") - ENTRIES);
    char want[64];
    CHECK(open_source(&f, OBJECTS, ENTRIES));
    if (!f.ready) return;

    cursor_at(&f, twenty);
    press(&f, "m i e");
    snprintf(want, sizeof want, "%d-%d", (int)twenty, (int)twenty + 2);
    CHECK(sel_is(&f, want));
    cursor_at(&f, twenty);
    press(&f, "m a e");
    snprintf(want, sizeof want, "%d-%d", (int)twenty, (int)twenty + 3);
    CHECK(sel_is(&f, want));
    cursor_at(&f, thirty);
    press(&f, "m a e"); // the last has no comma to take
    snprintf(want, sizeof want, "%d-%d", (int)thirty, (int)thirty + 2);
    CHECK(sel_is(&f, want));

    cursor_at(&f, twenty - 5);
    press(&f, "] e");
    snprintf(want, sizeof want, "%d-%d", (int)twenty - 4, (int)twenty - 4 + 3);
    CHECK(sel_is(&f, want));
    press(&f, "2 ] e");
    snprintf(want, sizeof want, "%d-%d", (int)thirty, (int)thirty + 2);
    CHECK(sel_is(&f, want));
    press(&f, "] e");
    snprintf(want, sizeof want, "%d-%d", (int)dot_x, (int)dot_x + 7);
    CHECK(sel_is(&f, want));
    press(&f, "[ e");
    CHECK(f.ed.doc->selection.items[0].head == thirty);

    // A designated entry of a struct literal is one entry, designator and all.
    cursor_at(&f, dot_x + 8);
    press(&f, "m i e");
    snprintf(want, sizeof want, "%d-%d", (int)dot_x + 8, (int)dot_x + 8 + 6);
    CHECK(sel_is(&f, want));

    // C has no markup: the key goes nowhere.
    cursor_at(&f, 0);
    press(&f, "] x");
    CHECK(sel_is(&f, "0-1") && f.ed.message[0] == 0);

    st = file_remove(&f.check, S(OBJECTS));
    CHECK(st == CX_OK);
    fixture_end(&f);
}

static void test_text_objects_without(void) {
    static Fixture f; // too big for the stack
    // No tree: each says so and changes nothing.
    if (!start_with(&f, "some words here\n")) return;
    press(&f, "m a f");
    CHECK(f.ed.message_is_error && message_text(&f, "no syntax tree") && sel_is(&f, "0-1"));
    f.ed.message[0] = 0;
    press(&f, "] f");
    CHECK(f.ed.message_is_error && message_text(&f, "no syntax tree") && sel_is(&f, "0-1"));
    fixture_end(&f);
}

// With a tree, a bracket in a string or a comment is not counted; the
// cursor in a string counts the string's own. (Without a tree, every bracket
// is: see test_brackets.)
static void test_brackets_from_tree(void) {
    static const char CALL[] = "int g(void) { return f(1, \")\", /* ) */ 2); }\n";
    static Fixture f; // too big for the stack
    isize open = (isize)(strstr(CALL, "f(1") - CALL) + 1;
    isize close = (isize)(strstr(CALL, "2)") - CALL) + 1;
    char want[32];
    CHECK(open_source(&f, PROBE, CALL));
    if (!f.ready) return;
    CHECK(editor_syntax_ready(&f.ed));
    cursor_at(&f, open);
    press(&f, "m m");
    snprintf(want, sizeof want, "%d-%d", (int)close, (int)close + 1);
    CHECK(sel_is(&f, want));
    press(&f, "m m");
    snprintf(want, sizeof want, "%d-%d", (int)open, (int)open + 1);
    CHECK(sel_is(&f, want));
    close_probe(&f);
}

// With a tree, the pair text objects and the surround keys take their pairs
// from it too: brackets and quotes in strings and comments are not partners of
// those outside, and "<" as an operator has none.
static void test_pairs_from_tree(void) {
    static const char CALL[] =
        "int g(int a) { return f(a, \")\", /* ] */ a < 2, a > 1, \"x\\\"y\", \"(z)\"); }\n";
    static Fixture f; // too big for the stack
    const char *args = "a, \")\", /* ] */ a < 2, a > 1, \"x\\\"y\", \"(z)\"";
    isize two = (isize)(strstr(CALL, "2,") - CALL);
    CHECK(open_source(&f, PROBE, CALL));
    if (!f.ready) return;
    CHECK(editor_syntax_ready(&f.ed));

    cursor_at(&f, two);
    press(&f, "m i (");
    CHECK(selects_in_text(&f, CALL, args));
    cursor_at(&f, two);
    press(&f, "m a m");
    CHECK(f.ed.doc->selection.items[0].anchor == (isize)(strstr(CALL, "f(") - CALL) + 1);
    // An operator is no bracket.
    cursor_at(&f, two - 2);
    press(&f, "m m");
    CHECK(selects_in_text(&f, CALL, "<"));
    // A quote after a backslash is in the string.
    cursor_at(&f, (isize)(strstr(CALL, "y\"") - CALL));
    press(&f, "m i \"");
    CHECK(selects_in_text(&f, CALL, "x\\\"y"));
    // Inside a string, its own brackets.
    cursor_at(&f, (isize)(strstr(CALL, "z)") - CALL));
    press(&f, "m i (");
    CHECK(selects_in_text(&f, CALL, "z"));
    // And taken off the same way.
    cursor_at(&f, two);
    press(&f, "m d m");
    CHECK(text_is(&f,
                  "int g(int a) { return fa, \")\", /* ] */ a < 2, a > 1, \"x\\\"y\", \"(z)\"; }\n"));
    close_probe(&f);
}

// True if the text popup is up and holds `part`.
static bool popup_has(Fixture *f, const char *part) {
    Str flat = {0};
    arena_reset(&f->check);
    return f->ed.popup.shown && rope_to_str(&f->check, f->ed.popup.text, &flat) == CX_OK &&
           str_find(flat, str_from_cstr(part)) >= 0;
}

// The typed commands that show what the tree and the highlight query say.
static void test_tree_introspection(void) {
    static Fixture f; // too big for the stack
    CHECK(open_source(&f, PROBE, SOURCE));
    if (!f.ready) return;
    CHECK(editor_syntax_ready(&f.ed));

    cursor_at(&f, 0);
    command(&f, "tree-sitter-highlight-name");
    CHECK(!f.ed.message_is_error && message_text(&f, "type"));
    command(&f, "tree-sitter-scopes");
    CHECK(popup_has(&f, "type"));
    press(&f, "esc");

    cursor_at(&f, 39);
    press(&f, "A-o A-o");
    CHECK(sel_is(&f, "35-44"));
    command(&f, "tree-sitter-subtree");
    CHECK(popup_has(&f, "(binary_expression") && popup_has(&f, "left: (identifier)"));
    press(&f, "esc");
    close_probe(&f);
}

// With no language server, going to a definition and selecting the
// references of a name are worked out from the tree and the language's
// locals query.
static void test_locals_without_server(void) {
    static Fixture f;
    CHECK(open_source(&f, PROBE, SOURCE));
    if (!f.ready) return;

    // From the "a" of "return a + b * 2" to the parameter, and back.
    cursor_at(&f, 35);
    press(&f, "g d");
    CHECK(sel_is(&f, "12-13") && f.ed.message[0] == 0);
    press(&f, "C-o");
    CHECK(sel_is(&f, "35-36"));
    // The parameter and its use, the use primary.
    press(&f, "space c h");
    CHECK(sel_is(&f, "12-13 35-36*"));
    // Not on a name: nothing known, and the editor says why no server can
    // tell either.
    cursor_at(&f, 28);
    press(&f, "g d");
    CHECK(sel_is(&f, "28-29") && f.ed.message[0] != 0);
    f.ed.message[0] = 0;
    press(&f, "space c h");
    CHECK(sel_is(&f, "28-29") && f.ed.message[0] != 0);
    close_probe(&f);

    // Jumping to a local definition centers the view on the definition line.
    {
        static const char LONG_SRC[] =
            "int f(void) {\n"      // line 0
            "    int p = 0;\n"     // line 1
            "    int q = 1;\n"     // line 2
            "    int r = 2;\n"     // line 3
            "    int s = 3;\n"     // line 4
            "    int target = 4;\n" // line 5
            "    int t = 5;\n"     // line 6
            "    return target;\n" // line 7
            "}\n";                 // line 8
        const char *use = strstr(LONG_SRC, "return target");
        CHECK(open_source(&f, PROBE, LONG_SRC));
        if (f.ready) {
            editor_resize(&f.ed, 80, 6); // 4 rows of text: line 5 centered at top_line == 3
            cursor_at(&f, (isize)(use - LONG_SRC) + 7);
            press(&f, "g d");
            CHECK(rope_byte_to_line(f.ed.doc->text,
                                    range_from(selection_primary(&f.ed.doc->selection))) == 5);
            CHECK(f.ed.view->top_line == 3);
            close_probe(&f);
        }
    }
}

void test_tree_select(void) {
    test_locals_without_server();
    test_tree_introspection();
    test_brackets_from_tree();
    test_pairs_from_tree();
    test_tree_expand_shrink();
    test_tree_siblings();
    test_tree_without();
    test_text_objects_select();
    test_text_objects_go();
    test_text_objects_entries();
    test_text_objects_without();
}
