// The hints for a half-typed key sequence, and the info box they are
// drawn in.
#include "editor/which_key.h"

#include "core/str.h"

#include "editor_fixture.h"

// True if some row of the drawn frame contains `part`.
static bool frame_has(const Fixture *f, const Grid *g, const char *part) {
    i32 y;
    for (y = 0; y < f->ed.height; y++) {
        char row[512];
        if (row_text(g, y, row) && strstr(row, part)) return true;
    }
    return false;
}

void test_which_key(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!start_with(&f, "some text\n")) return;
    editor_resize(&f.ed, 100, 30);

    // Nothing half typed: no box.
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "Go to file start"));
    // "g": at once, a box titled with the key, each key that can follow
    // and what it does, against the bottom right above the status line.
    press(&f, "g");
    CHECK(f.ed.which_key.shown);
    CHECK(draw(&f, &g, &cursor));
    CHECK(frame_has(&f, &g, "g  Go to file start"));
    CHECK(frame_has(&f, &g, "d  Go to definition") && frame_has(&f, &g, "g: Goto"));
    CHECK(frame_has(&f, &g, "e  "));
    // Keys kept for features still to come are left out.
    CHECK(!frame_has(&f, &g, "not implemented"));
    {
        char row[512];
        // The bottom of the box is the last row above the status line, and
        // it reaches the right edge.
        CHECK(row_text(&g, editor_view_height(&f.ed) - 1, row) && strstr(row, "\xE2\x94\x98"));
        CHECK(str_eq(
            grid_cell_text(&g, grid_cell_const(&g, f.ed.width - 1, editor_view_height(&f.ed) - 1)),
            S("\xE2\x94\x98")));
        CHECK(style_eq(grid_cell_const(&g, f.ed.width - 1, editor_view_height(&f.ed) - 1)->style,
                       f.ed.theme.info));
    }
    // The sequence ends: the box goes.
    press(&f, "g");
    CHECK(!f.ed.which_key.shown);
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "Go to file start"));
    // Escape out of a sequence: gone too.
    press(&f, "space");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "space") && frame_has(&f, &g, "f  "));
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && !f.ed.which_key.shown);

    // A key that leads to more keys says how many; going on shows those.
    CHECK(load_config(&f, "[keys.normal]\n"
                   "\"C-k\" = { a = \"move_left\", b = { c = \"move_right\", d = [\"move_up\", "
                   "\":w\"] } }\n"));
    press(&f, "C-k");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "b  +2 keys"));
    CHECK(frame_has(&f, &g, "a  Move left"));
    press(&f, "b");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "C-k b")); // the keys so far
    CHECK(frame_has(&f, &g, "d  move_up, :w"));                 // several steps
    press(&f, "esc");

    // A key that leads to a group of the default bindings names it, and keys
    // that run one command share a line.
    press(&f, "space");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "  +Window"));
    press(&f, "w");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "space w: Window"));
    CHECK(frame_has(&f, &g, "h, C-h, left  ") && frame_has(&f, &g, "  Window left"));
    press(&f, "esc");

    press(&f, "space b");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "w  Save buffer") &&
          frame_has(&f, &g, "d  Close current buffer") && frame_has(&f, &g, "o  Close other buffers"));
    press(&f, "esc space s");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "r  Registers"));
    press(&f, "esc space f");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "c  Open configuration"));
    press(&f, "esc");

    // A group of the user's is named by "+name"; a default group can be
    // renamed; a name that cannot go anywhere is a problem on its line.
    CHECK(load_config(&f, "[keys.normal]\n"
                          "\"C-k\" = { \"+name\" = \"Mine\", a = \"move_left\" }\n"
                          "space = { \"+name\" = \"Leader\" }\n"
                          "\"C-j\" = { \"+name\" = \"Nothing\" }\n"
                          "\"C-l\" = { \"+name\" = 3, a = \"move_left\" }\n"));
    CHECK(f.ed.config.total == 2);
    press(&f, "C-k");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "C-k: Mine"));
    press(&f, "esc space");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "space: Leader"));
    press(&f, "esc");
    CHECK(load_config(&f, ""));

    // :bind names a group in the same notation, once there are keys under it.
    command(&f, "bind normal C-o a -> move_left");
    command(&f, "bind normal C-o +name -> Mine too");
    CHECK(f.ed.message[0] == 0);
    press(&f, "C-o");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "C-o: Mine too"));
    press(&f, "esc");
    command(&f, "bind normal C-j +name -> Nothing");
    CHECK(f.ed.message_is_error && message_text(&f, "no keys are bound under it"));
    command(&f, "bind normal +name -> Nothing");
    CHECK(f.ed.message_is_error && message_text(&f, "names the keys of a table"));
    CHECK(load_config(&f, ""));

    // A binding written as a table of "+run" and "+desc" is shown by its
    // description, on a line of its own; the box ends above the status line,
    // so its last two rows are these. What is wrong with such a table is a
    // problem on its line, and the description of a binding that was not
    // made is not set.
    CHECK(load_config(&f, "[keys.normal]\n"
                          "\"C-k\" = { \"+name\" = \"Mine\", "
                          "a = { \"+run\" = \"move_left\", \"+desc\" = \"Back one\" }, "
                          "b = \"move_left\" }\n"
                          "\"C-j\" = { \"+desc\" = \"Nothing\" }\n"
                          "\"C-l\" = { \"+run\" = \"move_left\", x = \"move_right\" }\n"
                          "\"C-n\" = { \"+run\" = { x = \"move_right\" } }\n"
                          "g = { g = { \"+run\" = [], \"+desc\" = \"Top\" } }\n"
                          "Q = { \"+run\" = [\"move_left\", \"move_left\"], \"+desc\" = 3 }\n"));
    CHECK(f.ed.config.total == 5);
    press(&f, "C-k");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, editor_view_height(&f.ed) - 3, "a  Back one"));
    CHECK(row_has(&g, editor_view_height(&f.ed) - 2, "b  Move left"));
    press(&f, "esc g");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "g  Go to file start"));
    press(&f, "esc");
    // :bind describes a binding in the same notation, and binding the keys
    // again drops the description.
    command(&f, "bind normal C-k b +desc -> Back too");
    CHECK(f.ed.message[0] == 0);
    press(&f, "C-k");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, editor_view_height(&f.ed) - 2, "b  Back too"));
    press(&f, "esc");
    command(&f, "bind normal C-k a -> move_left");
    press(&f, "C-k");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, editor_view_height(&f.ed) - 3, "a  Move left"));
    press(&f, "esc");
    command(&f, "bind normal C-k +desc -> Nothing");
    CHECK(f.ed.message_is_error && message_text(&f, "those run no command"));
    CHECK(load_config(&f, ""));

    // More keys than fit in the height go on in a second column.
    editor_resize(&f.ed, 100, 16);
    press(&f, "g");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "e  ") && !frame_has(&f, &g, "... and "));
    press(&f, "esc");

    // More keys than fit: as many as do, and how many more.
    editor_resize(&f.ed, 100, 8);
    press(&f, "g");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "... and "));
    press(&f, "esc");
    editor_resize(&f.ed, 100, 30);

    // Turned off: never.
    CHECK(load_config(&f, "[editor]\nwhich-key = false\n"));
    press(&f, "g");
    CHECK(!f.ed.which_key.shown);
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "Go to file start"));
    press(&f, "esc");

    // Put off: not at once, but once the delay is up, with a frame asked for.
    CHECK(load_config(&f, "[editor]\nwhich-key-delay = 30\n"));
    CHECK(f.ed.which_key.enabled && f.ed.which_key.delay_ms == 30);
    if (fixture_attach_loop(&f, NULL, NULL)) {
        press(&f, "g");
        CHECK(!f.ed.which_key.shown && f.ed.which_key.timer != NULL);
        CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "Go to file start"));
        CHECK(loop_run(f.loop) == CX_OK && f.ed.which_key.shown && f.ed.which_key.timer == NULL);
        CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "Go to file start"));
        press(&f, "esc");
        // Typed through before the delay is up: never shown.
        press(&f, "g");
        CHECK(f.ed.which_key.timer != NULL);
        press(&f, "g");
        CHECK(f.ed.which_key.timer == NULL && !f.ed.which_key.shown);
        CHECK(loop_run(f.loop) == CX_OK && !f.ed.which_key.shown);
        // Reloading the configuration puts it back as it ships, and drops
        // any wait under way.
        press(&f, "g");
        CHECK(f.ed.which_key.timer != NULL);
        CHECK(load_config(&f, ""));
        CHECK(f.ed.which_key.timer == NULL && f.ed.which_key.delay_ms == 0);
        CHECK(loop_run(f.loop) == CX_OK && loop_live_timers(f.loop) == 0);
    }

    // What is wrong with the settings is said, and the rest still applies.
    CHECK(load_config(&f, "[editor]\nwhich-key = 1\nwhich-key-delay = 99999\ntab-width = 8\n"));
    CHECK(f.ed.config.total == 2 && f.ed.tab_width == 8 && f.ed.which_key.enabled);
    CHECK(f.ed.config.len >= 1 &&
          str_starts_with(f.ed.config.items[0].text, S("which-key must be true or false")));

    fixture_end(&f);
}
