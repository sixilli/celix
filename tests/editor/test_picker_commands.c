// The commands that open pickers of the editor's own state: the jump list,
// the commands, the picker last used; and "g f", which opens named files.
#include "core/str.h"
#include "platform/file.h"

#include "editor_fixture.h"

#define GOTO_FILE "celix_test_goto_file.txt"

static bool screen_has(Fixture *f, const char *part) {
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char row[512];
    i32 y;
    if (!draw(f, &g, &cursor)) return false;
    for (y = 0; y < g.height; y++) {
        if (row_text(&g, y, row) && strstr(row, part)) return true;
    }
    return false;
}

static bool picker_has(const Fixture *f, const char *prefix) {
    isize i;
    for (i = 0; i < f->ed.picker.count; i++) {
        if (str_starts_with(f->ed.picker.items[i].text, str_from_cstr(prefix))) return true;
    }
    return false;
}

static void test_jump_picker(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "one\ntwo\n  three\n")) return;
    f.ed.window->jumps.len = 0;
    f.ed.window->jumps.current = 0;
    press(&f, "space s j");
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "No jumps recorded"));

    press(&f, "3 G");
    CHECK(sel_is(&f, "8-9"));
    press(&f, "space s j");
    CHECK(f.ed.mode == MODE_PICKER && screen_has(&f, "[scratch]:1  one"));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "0-1") && f.ed.window->jumps.len == 2);
    fixture_end(&f);
}

static void test_register_picker(void) {
    static Fixture f;
    if (!start_with(&f, "one\ntwo\n")) return;
    press(&f, "space s r");
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "No registers hold anything"));

    press(&f, "x \" a y j x y");
    press(&f, "space s r");
    CHECK(f.ed.mode == MODE_PICKER && picker_has(&f, "a  one\\n") && picker_has(&f, "\"  two\\n"));
    type(&f, "one");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.register_name == 'a');
    press(&f, "p");
    CHECK(text_is(&f, "one\ntwo\none\n"));
    fixture_end(&f);
}

// A command registered at run time: counts its runs in what `user` points at.
static Status mark_run(const CommandContext *cc, void *user) {
    int *runs = user;
    (void)cc;
    (*runs)++;
    return CX_OK;
}

// What each command does and its keys; none that one key runs, or that
// belongs to another keymap.
static void test_command_palette(void) {
    static Fixture f;
    int runs = 0;
    if (!start_with(&f, "abc\ndef")) return;
    press(&f, "space ?");
    CHECK(f.ed.mode == MODE_PICKER && picker_has(&f, "Command palette\x1Fspace"));
    CHECK(!picker_has(&f, "Move left") && !picker_has(&f, "Delete char") &&
          !picker_has(&f, "Not implemented") && !picker_has(&f, "command_palette"));
    // A command's own words typed in full choose it, however many keys it
    // has and whatever longer description holds the same words.
    type(&f, "split down");
    press(&f, "enter");
    CHECK(f.ed.layout.window_count == 2);
    command(&f, "q");
    press(&f, "space ?");
    type(&f, "Go to last line");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && selection_primary(&f.ed.doc->selection).head >= 4);

    // Line wrapping can be toggled from the command palette and via z w.
    CHECK(!f.ed.soft_wrap);
    press(&f, "space ?");
    CHECK(picker_has(&f, "Toggle soft line wrap\x1F" "z w"));
    type(&f, "line wrap");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.soft_wrap && message_text(&f, "soft-wrap = true"));
    press(&f, "z w");
    CHECK(!f.ed.soft_wrap && message_text(&f, "soft-wrap = false"));

    // A command registered at run time is listed with its doc string and
    // its keys, and runs when chosen; one that was removed is not listed,
    // and a built-in command that was replaced is listed as what replaced it.
    CHECK(command_register(&f.ed, &f.perm, S("mark_line"), S("Mark this line"), mark_run, &runs) ==
          CX_OK);
    CHECK(command_register(&f.ed, &f.perm, S("gone"), S("Gone again"), mark_run, &runs) == CX_OK);
    CHECK(command_register(&f.ed, &f.perm, S("goto_last_line"), S("To the end"), mark_run, &runs) ==
          CX_OK);
    command(&f, "bind normal C-k a -> mark_line");
    command(&f, "bind normal C-k b -> gone");
    CHECK(command_unregister(&f.ed, S("gone")) == CX_OK);
    press(&f, "space ?");
    CHECK(picker_has(&f, "Mark this line\x1F" "C-k a") && picker_has(&f, "To the end") &&
          !picker_has(&f, "Go to last line") && !picker_has(&f, "Gone again"));
    type(&f, "Mark this");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && runs == 1);
    fixture_end(&f);
}

// The explorer's own commands are listed, with its keys, while its panel is
// shown, and not otherwise; the dialog's never are.
static void test_command_palette_explorer(void) {
    static Fixture f;
    if (!start_with(&f, "abc\n")) return;
    press(&f, "space ?");
    CHECK(f.ed.mode == MODE_PICKER && !picker_has(&f, "Next entry"));
    press(&f, "esc");

    f.ed.panel.shown = true;
    press(&f, "space ?");
    CHECK(f.ed.mode == MODE_PICKER && picker_has(&f, "Next entry\x1F" "down, j"));
    CHECK(picker_has(&f, "Delete entry") && !picker_has(&f, "Answer yes"));
    fixture_end(&f);
}

static void test_last_picker(void) {
    static Fixture f;
    const PickerItem *item;
    if (!fixture_start(&f)) return;
    press(&f, "space '");
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "No picker to reopen"));

    command(&f, "o celix_pc_b1.txt");
    command(&f, "o celix_pc_b2.txt");
    command(&f, "o celix_pc_b3.txt");
    press(&f, "space b b");
    type(&f, "b2");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && str_eq(f.ed.doc->path, S("celix_pc_b2.txt")));

    press(&f, "space '");
    item = picker_selected(&f.ed.picker);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 3 &&
          str_eq(line_edit_text(&f.ed.picker.query), S("b2")));
    CHECK(item && str_eq(picker_item_field(item, 1), S("celix_pc_b2.txt")) &&
          f.ed.picker.match_count == 1);
    fixture_end(&f);
}

static void test_goto_file(void) {
    static Fixture f;
    if (!start_with(&f, "see " GOTO_FILE " ok\nnope.txt\n")) return;
    test_remove_file(&f.check, S(GOTO_FILE));
    CHECK(test_write_file(&f.check, S(GOTO_FILE), S("alpha\n")));

    cursor_at(&f, 6);
    press(&f, "g f");
    CHECK(str_eq(f.ed.doc->path, S(GOTO_FILE)) && f.ed.buffer_count == 2 && text_is(&f, "alpha\n"));

    press(&f, "g a j");
    press(&f, "g f");
    CHECK(f.ed.message_is_error && message_text(&f, "No such file: 'nope.txt'") &&
          f.ed.buffer_count == 2 && f.ed.doc->path.len == 0);
    test_remove_file(&f.check, S(GOTO_FILE));
    fixture_end(&f);
}

void test_picker_commands(void) {
    test_jump_picker();
    test_register_picker();
    test_command_palette();
    test_command_palette_explorer();
    test_last_picker();
    test_goto_file();
}
