// Registers: the store, and the commands that read and write them.
#include "editor/registers.h"

#include "core/str.h"

#include "editor_fixture.h"

static bool holds(const Registers *r, u32 name, const char *first, isize count) {
    const Str *values;
    isize got = 0;
    bool some = registers_get(r, name, &values, &got);
    if (count == 0) return !some && got == 0;
    return some && got == count && str_eq(values[0], str_from_cstr(first));
}

static void test_registers_store(void) {
    static Registers r; // large: not for the stack
    Arena a;
    Str two[2] = {S_INIT("one"), S_INIT("")};
    const Str *values;
    isize count, i;
    u8 *big;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    CHECK(registers_init(&r) == CX_OK);
    CHECK(holds(&r, 'a', "", 0) && registers_first(&r, 'a').len == 0);

    CHECK(registers_set(&r, 'a', two, 2) == CX_OK);
    CHECK(holds(&r, 'a', "one", 2));
    CHECK(registers_get(&r, 'a', &values, &count) && values[1].len == 0);
    CHECK(values[0].ptr != two[0].ptr); // a copy
    CHECK(str_eq(registers_first(&r, 'a'), S("one")));
    // Names are code points, and distinct.
    CHECK(registers_set(&r, 0x65E5, two, 1) == CX_OK);
    CHECK(holds(&r, 0x65E5, "one", 1) && holds(&r, 'A', "", 0));

    // Overwriting, from another register and from itself.
    CHECK(registers_set(&r, 'b', values, count) == CX_OK && holds(&r, 'b', "one", 2));
    CHECK(registers_get(&r, 'b', &values, &count));
    CHECK(registers_set(&r, 'b', values, 1) == CX_OK && holds(&r, 'b', "one", 1));
    // Emptying.
    CHECK(registers_set(&r, 'b', NULL, 0) == CX_OK && holds(&r, 'b', "", 0));
    CHECK(holds(&r, 'a', "one", 2));

    // Rewriting a large register over and over does not pile up memory,
    // and the others come through the tidying intact.
    big = arena_push(&a, MB(1), 1);
    CHECK(big != NULL);
    if (big) {
        Str value = {big, (isize)MB(1)};
        memset(big, 'x', MB(1));
        for (i = 0; i < 200; i++) {
            big[0] = (u8)('a' + i % 26);
            CHECK(registers_set(&r, 'c', &value, 1) == CX_OK);
        }
        CHECK(r.arena[r.live].used < MB(4) && r.arena[1 - r.live].used == 0);
        CHECK(registers_get(&r, 'c', &values, &count) && count == 1);
        CHECK(values[0].len == (isize)MB(1) && values[0].ptr[0] == (u8)('a' + 199 % 26));
        CHECK(holds(&r, 'a', "one", 2) && holds(&r, 0x65E5, "one", 1));
    }

    // Only so many names.
    for (i = 0; i < REGISTERS_MAX + 8; i++) {
        Status st = registers_set(&r, (u32)(1000 + i), two, 1);
        CHECK(st == (r.len < REGISTERS_MAX || i < REGISTERS_MAX - 4 ? CX_OK : CX_ERR_OVERFLOW));
    }
    CHECK(r.len == REGISTERS_MAX);
    CHECK(registers_set(&r, 'a', two, 1) == CX_OK); // one that exists can still be written
    registers_destroy(&r);
    arena_destroy(&a);
}

static void test_register_commands(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "one two\n")) return;

    // `"a` chooses a register for the next command, and shows in the
    // status line until then.
    press(&f, "e \"");
    CHECK(f.ed.register_name == 0);
    press(&f, "a");
    CHECK(f.ed.register_name == 'a');
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, "reg=a"));
    press(&f, "y");
    CHECK(message_text(&f, "Yanked 1 selection to register a") && f.ed.register_name == 0);
    CHECK(draw(&f, &g, &cursor) && !strstr(f.ed.message, "reg="));
    // The default register was not touched.
    press(&f, "p");
    CHECK(message_text(&f, "Nothing has been yanked") && text_is(&f, "one two\n"));
    press(&f, "\" a p");
    CHECK(text_is(&f, "oneone two\n") && sel_is(&f, "3-6"));
    press(&f, "u");
    // A count given before the register name is kept for the command.
    press(&f, "3 \" a p");
    CHECK(text_is(&f, "oneoneoneone two\n"));
    press(&f, "u");

    // The choice is for one command only, whatever that command is.
    press(&f, "\" a l p");
    CHECK(message_text(&f, "Nothing has been yanked"));
    // A count may come after it.
    press(&f, "g g \" a 2 l");
    CHECK(sel_is(&f, "2-3") && f.ed.register_name == 0);
    // Escape instead of a name chooses nothing.
    press(&f, "\" esc p");
    CHECK(message_text(&f, "Nothing has been yanked"));
    press(&f, "\" z p");
    CHECK(f.ed.message_is_error && message_text(&f, "Nothing in register z"));

    // Deleting yanks, into the chosen register too; "_" keeps nothing.
    press(&f, "g g e d");
    CHECK(text_is(&f, " two\n"));
    press(&f, "g g l e \" b d");
    CHECK(text_is(&f, " \n"));
    press(&f, "g g \" _ d");
    CHECK(text_is(&f, "\n"));
    press(&f, "P");
    CHECK(text_is(&f, "one\n"));
    press(&f, "\" b P");
    CHECK(text_is(&f, "twoone\n"));
    press(&f, "\" _ y \" _ p");
    CHECK(message_text(&f, "Nothing in register _"));
    // "c" yanks as "d" does.
    press(&f, "% \" c c");
    type(&f, "x y");
    press(&f, "esc \" c p");
    CHECK(text_is(&f, "x y\ntwoone")); // text that is whole lines goes on the line below
    fixture_end(&f);
}

static void test_special_registers(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "ab cd\n")) return;

    // "%": the file name. "#": a number per selection. ".": the selections.
    press(&f, "\" % P");
    CHECK(text_is(&f, "[scratch]ab cd\n"));
    press(&f, "u % s");
    type(&f, "\\w+");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-2* 3-5"));
    press(&f, "\" # P");
    CHECK(text_is(&f, "1ab 2cd\n"));
    press(&f, "u \" . p");
    CHECK(text_is(&f, "abab cdcd\n"));
    press(&f, "u");

    // They cannot be written, and a command that would has no effect.
    press(&f, "\" % y");
    CHECK(f.ed.message_is_error && message_text(&f, "register % cannot be written to"));
    press(&f, "\" # d");
    CHECK(message_text(&f, "cannot be written to") && text_is(&f, "ab cd\n"));

    // "/": the search pattern, both ways.
    press(&f, "g g /");
    type(&f, "c.");
    press(&f, "enter \" / P");
    CHECK(text_is(&f, "ab c.cd\n"));
    press(&f, "u g g e \" / y g g n");
    CHECK(sel_is(&f, "0-2") && message_text(&f, "Wrapped")); // now searching for "ab"
    fixture_end(&f);
}

static void test_insert_register(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "ab cd\n")) return;
    press(&f, "e y A C-r");
    CHECK(f.ed.mode == MODE_INSERT);
    press(&f, "\"");
    CHECK(text_is(&f, "ab cdab\n") && f.ed.mode == MODE_INSERT);
    type(&f, "!");
    CHECK(text_is(&f, "ab cdab!\n")); // the cursor is after what was inserted
    // Escape for the name: nothing, and still inserting.
    press(&f, "C-r esc");
    CHECK(f.ed.mode == MODE_INSERT && text_is(&f, "ab cdab!\n"));
    press(&f, "C-r q");
    CHECK(message_text(&f, "Nothing in register q") && f.ed.mode == MODE_INSERT);
    press(&f, "esc u");
    CHECK(text_is(&f, "ab cd\n")); // the whole stay in insert mode is one step

    // A value per cursor.
    press(&f, "% s");
    type(&f, "\\w+");
    press(&f, "enter y i C-r \" esc");
    CHECK(text_is(&f, "abab cdcd\n"));
    fixture_end(&f);
}

static bool frame_has(const Fixture *f, const Grid *g, const char *part) {
    i32 y;
    for (y = 0; y < f->ed.height; y++) {
        char row[512];
        if (row_text(g, y, row) && strstr(row, part)) return true;
    }
    return false;
}

static void test_register_list(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "ab\tcd\n")) return;
    editor_resize(&f.ed, 100, 30);

    command(&f, "reg");
    CHECK(message_text(&f, "No registers hold anything") && !f.ed.which_key.registers_listed);
    press(&f, "% y \" b d");
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "registers"));

    // The list stays up until the next key.
    command(&f, "registers");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "registers"));
    CHECK(frame_has(&f, &g, "\"  ab\\tcd\\n") && frame_has(&f, &g, "b  ab\\tcd\\n"));
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "registers"));

    // While a name is awaited: after `"` and after insert mode's `C-r`.
    press(&f, "\"");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "register") && frame_has(&f, &g, "b  ab"));
    press(&f, "esc i C-r");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "b  ab"));
    press(&f, "b");
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "b  ab\\t"));
    fixture_end(&f);
}

// With no system clipboard attached (as in every test), "+" is a register
// like any other, and the clipboard commands use it.
static void test_clipboard_commands(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "ab cd\n")) return;
    CHECK(!f.ed.use_system_clipboard);

    press(&f, "space p");
    CHECK(f.ed.message_is_error && message_text(&f, "The clipboard is empty"));
    press(&f, "e space y");
    CHECK(message_text(&f, "Yanked 1 selection to the clipboard") && !f.ed.message_is_error);
    press(&f, "p");
    CHECK(message_text(&f, "Nothing has been yanked")); // the default register is separate
    press(&f, "space p");
    CHECK(text_is(&f, "abab cd\n"));
    press(&f, "u space P");
    CHECK(text_is(&f, "abab cd\n") && sel_is(&f, "0-2"));
    press(&f, "u \" + p");
    CHECK(text_is(&f, "abab cd\n"));
    press(&f, "u g g 3 l e");
    CHECK(sel_is(&f, "3-5"));
    press(&f, "space R");
    CHECK(text_is(&f, "ab ab\n"));
    press(&f, "u");

    // Several selections go and come back as several...
    press(&f, "% s");
    type(&f, "\\w+");
    press(&f, "enter space y");
    CHECK(message_text(&f, "Yanked 2 selections to the clipboard"));
    press(&f, "space p");
    CHECK(text_is(&f, "abab cdcd\n"));
    // ...unless only the primary one was asked for.
    press(&f, "u ) space Y");
    CHECK(message_text(&f, "Yanked 1 selection to the clipboard"));
    press(&f, "space p");
    CHECK(text_is(&f, "abcd cdcd\n"));
    fixture_end(&f);
}

// With no clipboard program to reach (as in every test) but a terminal to
// ask, a yank to "+" or "*" queues the OSC 52 sequence for the application
// to write; one to the default register queues nothing.
static void test_terminal_clipboard(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "ab cd\n")) return;
    f.ed.terminal_clipboard = true;

    press(&f, "e y");
    CHECK(f.ed.terminal_out.len == 0);
    press(&f, "space y");
    CHECK(str_eq(strbuf_str(&f.ed.terminal_out), S("\x1B]52;c;YWI=\x1B\\")));
    press(&f, "\" * y");
    CHECK(str_eq(strbuf_str(&f.ed.terminal_out), S("\x1B]52;c;YWI=\x1B\\\x1B]52;p;YWI=\x1B\\")));
    fixture_end(&f);
}

void test_registers(void) {
    test_terminal_clipboard();
    test_registers_store();
    test_register_commands();
    test_special_registers();
    test_insert_register();
    test_register_list();
    test_clipboard_commands();
}
