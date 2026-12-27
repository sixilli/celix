// Keys kept and pressed again: macros, and repeating the last insertion.
#include "editor/registers.h"

#include "core/str.h"

#include "editor_fixture.h"

static bool register_is(Fixture *f, u32 name, const char *want) {
    Str got = registers_first(&f->ed.registers, name);
    bool ok = str_eq(got, str_from_cstr(want));
    if (!ok) fprintf(stderr, "  register holds \"%.*s\"\n", (int)got.len, (const char *)got.ptr);
    return ok;
}

static bool set_register(Fixture *f, u32 name, const char *text) {
    Str value = {(const u8 *)text, (isize)strlen(text)};
    return registers_set(&f->ed.registers, name, &value, 1) == CX_OK;
}

static void test_macro_record_and_replay(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "a\nb\nc\nd\n")) return;

    press(&f, "q");
    CHECK(f.ed.message_is_error && message_text(&f, "Nothing in register @"));

    // Record: everything pressed between the two presses of Q, and not Q.
    press(&f, "Q");
    CHECK(f.ed.macro_recording && message_text(&f, "Recording to register @"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, "REC @"));
    press(&f, "A ! esc j");
    press(&f, "Q");
    CHECK(!f.ed.macro_recording && message_text(&f, "Recorded 4 keys to register @"));
    {
        char row[512];
        CHECK(draw(&f, &g, &cursor) && row_text(&g, 6, row) && strstr(row, "REC") == NULL);
    }
    f.ed.message[0] = 0;
    CHECK(text_is(&f, "a!\nb\nc\nd\n"));
    // It is kept as text, in key notation.
    CHECK(register_is(&f, '@', "A ! esc j"));

    // Replay, once and with a count.
    press(&f, "q");
    CHECK(text_is(&f, "a!\nb!\nc\nd\n") && f.ed.mode == MODE_NORMAL);
    press(&f, "2 q");
    CHECK(text_is(&f, "a!\nb!\nc!\nd!\n"));
    // Each replayed command is its own undo step, as if typed.
    press(&f, "u");
    CHECK(text_is(&f, "a!\nb!\nc!\nd\n"));

    // A named register, chosen as for any other command.
    press(&f, "g g \" m Q");
    CHECK(message_text(&f, "Recording to register m"));
    press(&f, "x d");
    press(&f, "Q");
    CHECK(message_text(&f, "Recorded 2 keys to register m") && register_is(&f, 'm', "x d"));
    CHECK(text_is(&f, "b!\nc!\nd\n"));
    press(&f, "\" m q");
    CHECK(text_is(&f, "c!\nd\n"));
    CHECK(register_is(&f, '@', "A ! esc j")); // the default one is as it was

    // Replaying the register that is being recorded into is refused.
    // and its keys are not recorded: a macro that held them would replay
    // itself.
    press(&f, "Q x q");
    CHECK(f.ed.message_is_error && message_text(&f, "Still recording to register @"));
    press(&f, "\" @ q Q");
    CHECK(register_is(&f, '@', "x"));
    fixture_end(&f);
}

static void test_macro_as_text(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "foo bar foo\n")) return;

    // A macro can be written by hand: it is only text. Modifiers, named
    // keys, the command line and searches all go through.
    CHECK(set_register(&f, 'k', "/ b a r enter c B A R esc : n e w enter i n e w space b u f esc"));
    press(&f, "\" k q");
    CHECK(f.ed.buffer_count == 2 && text_is(&f, "new buf"));
    press(&f, "g a");
    CHECK(text_is(&f, "foo BAR foo\n"));
    // Line breaks between keys are as good as spaces.
    CHECK(set_register(&f, 'k', "g g\nx\n d"));
    press(&f, "\" k q");
    CHECK(text_is(&f, ""));
    press(&f, "u");

    // Text that is not keys says which part is not.
    CHECK(set_register(&f, 'k', "x C- d"));
    press(&f, "\" k q");
    CHECK(f.ed.message_is_error && message_text(&f, "register k does not hold keys: 'C-'"));
    CHECK(text_is(&f, "foo BAR foo\n")); // none of it ran

    // A macro may replay another, and the replayed one is a whole macro.
    CHECK(set_register(&f, 'j', "A ! esc"));
    CHECK(set_register(&f, 'k', "\" j q \" j q"));
    press(&f, "\" k q");
    CHECK(text_is(&f, "foo BAR foo!!\n"));

    // One that replays itself stops, with a message, at the eighth replay
    // inside replays; what it did before asking ran, and the rest did not.
    CHECK(set_register(&f, 'k', "A ! esc \" k q A ? esc"));
    press(&f, "\" k q");
    CHECK(f.ed.message_is_error && message_text(&f, "Macros replay each other more than 8 deep"));
    CHECK(text_is(&f, "foo BAR foo!!!!!!!!!!\n"));

    // Through others, too: two that replay each other.
    CHECK(set_register(&f, 'j', "A ? esc \" k q"));
    CHECK(set_register(&f, 'k', "\" j q"));
    press(&f, "\" k q");
    CHECK(f.ed.message_is_error && message_text(&f, "Macros replay each other"));
    CHECK(text_is(&f, "foo BAR foo!!!!!!!!!!????\n"));

    press(&f, "% c");
    type(&f, "foo BAR foo\n");
    press(&f, "esc g g");
    // But "." inside a macro is fine, and has its count.
    press(&f, "A ! esc");
    CHECK(set_register(&f, 'k', "2 . g h"));
    press(&f, "\" k q");
    CHECK(text_is(&f, "foo BAR foo!!!\n") && sel_is(&f, "0-1"));

    // A macro that quits stops there.
    CHECK(set_register(&f, 'k', ": q ! enter x d"));
    press(&f, "\" k q");
    CHECK(f.ed.quit && text_is(&f, "foo BAR foo!!!\n"));
    f.ed.quit = false;

    // Stopping drops exactly the keys that ran the command, however many
    // the user has bound it to.
    CHECK(editor_load_config_text(&f.ed, S("t"),
                                  S("[keys.normal]\nspace = { m = \"record_macro\" }\n"),
                                  &(Err){0}) == CX_OK);
    press(&f, "space m l l space m");
    CHECK(message_text(&f, "Recorded 2 keys") && register_is(&f, '@', "l l"));
    fixture_end(&f);
}

static void test_repeat_insert(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "aa bb cc\n")) return;
    // The text was typed in, which is itself an insertion; forget it.
    f.ed.insert.len = 0;

    press(&f, "."); // nothing to repeat yet
    CHECK(text_is(&f, "aa bb cc\n") && f.ed.message[0] == 0);

    // Change one word; "." changes the next selection the same way.
    press(&f, "e c X esc");
    CHECK(text_is(&f, "X bb cc\n"));
    press(&f, "/");
    type(&f, "bb");
    press(&f, "enter .");
    CHECK(text_is(&f, "X X cc\n") && f.ed.mode == MODE_NORMAL);
    // Repeating does not replace what is repeated.
    press(&f, "/");
    type(&f, "cc");
    press(&f, "enter .");
    CHECK(text_is(&f, "X X X\n"));
    press(&f, "u");
    CHECK(text_is(&f, "X X cc\n")); // one undo step, like the original

    // Appending, with a count.
    press(&f, "A ! esc");
    CHECK(text_is(&f, "X X cc!\n"));
    press(&f, "3 .");
    CHECK(text_is(&f, "X X cc!!!!\n"));

    // A new line, with keys handled by insert mode itself along the way.
    press(&f, "o n e w x backspace esc .");
    CHECK(text_is(&f, "X X cc!!!!\nnew\nnew\n"));

    // An insertion begun with a register or a count: both are repeated with
    // the command they were given to.
    press(&f, "g g \" a c Y esc g g l l .");
    CHECK(text_is(&f, "Y Y cc!!!!\nnew\nnew\n") && register_is(&f, '"', "cc"));
    press(&f, "g e 2 o z esc , .");
    CHECK(text_is(&f, "Y Y cc!!!!\nnew\nnew\nz\nz\nz\nz\n"));

    // In the middle of an insertion there is nothing finished to repeat
    // (only a binding of the user's could ask).
    CHECK(editor_load_config_text(&f.ed, S("t"),
                                  S("[keys.insert]\nC-y = \"repeat_last_insert\"\n"),
                                  &(Err){0}) == CX_OK);
    press(&f, "g g i Z C-y esc");
    CHECK(text_is(&f, "ZY Y cc!!!!\nnew\nnew\nz\nz\nz\nz\n"));
    fixture_end(&f);
}

// A macro may use ".", and recording goes on across buffers.
static void test_macro_with_repeat(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "a\nb\nc\n")) return;
    press(&f, "A ; esc");
    press(&f, "Q j . Q");
    CHECK(text_is(&f, "a;\nb;\nc\n") && register_is(&f, '@', "j ."));
    press(&f, "q");
    CHECK(text_is(&f, "a;\nb;\nc;\n"));
    fixture_end(&f);
}

// Text pasted into the terminal while recording is part of the macro, and a
// paste inside an insertion is repeated with it.
static void test_macro_with_paste(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "")) return;

    press(&f, "Q g g i");
    editor_handle_paste(&f.ed, S("ab c\nd"));
    press(&f, "esc Q");
    CHECK(text_is(&f, "ab c\nd") && message_text(&f, "Recorded"));
    CHECK(register_is(&f, '@', "g g i paste:ab%20c%0Ad esc"));
    press(&f, "q");
    CHECK(text_is(&f, "ab c\ndab c\nd"));
    press(&f, "2 q");
    CHECK(text_is(&f, "ab c\ndab c\ndab c\ndab c\nd"));

    // Written by hand, or carried into another register by yanking it.
    CHECK(set_register(&f, 'k', "% d i paste:x%25y%09z esc"));
    press(&f, "\" k q");
    CHECK(text_is(&f, "x%y\tz"));

    // Repeating the last insertion repeats what was pasted in it.
    press(&f, "% d i");
    editor_handle_paste(&f.ed, S("p q"));
    type(&f, "!");
    press(&f, "esc");
    CHECK(text_is(&f, "p q!"));
    press(&f, "g g .");
    CHECK(text_is(&f, "p q!p q!"));
    fixture_end(&f);
}

// Two pastes one after the other are kept apart when recorded and when
// replayed: each is one edit and one undo step.
static void test_macro_with_two_pastes(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "")) return;

    press(&f, "Q");
    editor_handle_paste(&f.ed, S("ab"));
    editor_handle_paste(&f.ed, S("cd"));
    press(&f, "Q");
    CHECK(text_is(&f, "cdab") && register_is(&f, '@', "paste:ab paste:cd"));

    CHECK(set_register(&f, 'k', "paste:x paste:y"));
    press(&f, "\" k q");
    CHECK(text_is(&f, "yxcdab"));
    press(&f, "u");
    CHECK(text_is(&f, "xcdab"));
    fixture_end(&f);
}

void test_macros(void) {
    test_macro_with_two_pastes();
    test_macro_record_and_replay();
    test_macro_as_text();
    test_repeat_insert();
    test_macro_with_repeat();
    test_macro_with_paste();
}
