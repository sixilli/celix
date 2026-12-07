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

static bool load(Fixture *f, const char *toml) {
    Err err = {0};
    return editor_load_config_text(&f->ed, S("test.toml"),
                                   (Str){(const u8 *)toml, (isize)strlen(toml)}, &err) == CX_OK;
}

static void stop_loop(void *user) {
    loop_stop(user);
}

void test_which_key(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Arena loop_arena;
    Loop *loop = NULL;
    Err err = {0};

    CHECK(start_with(&f, "some text\n"));
    if (!f.ready) return;
    editor_resize(&f.ed, 100, 30);

    // Nothing half typed: no box.
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "Go to the first line"));
    // "g": at once, a box titled with the key, each key that can follow
    // and what it does, against the bottom right above the status line.
    press(&f, "g");
    CHECK(f.ed.which_key.shown && draw(&f, &g, &cursor));
    CHECK(frame_has(&f, &g, "g  Go to the first line, or to the line given as a count"));
    CHECK(frame_has(&f, &g, "d  Go to where the thing under the cursor is defined"));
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
    CHECK(!f.ed.which_key.shown && draw(&f, &g, &cursor) && !frame_has(&f, &g, "Go to the first"));
    // Escape out of a sequence: gone too.
    press(&f, "space");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "space") && frame_has(&f, &g, "f  "));
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && !f.ed.which_key.shown);

    // A key that leads to more keys says how many; going on shows those.
    CHECK(load(&f, "[keys.normal]\n"
                   "\"C-k\" = { a = \"move_left\", b = { c = \"move_right\", d = [\"move_up\", "
                   "\":w\"] } }\n"));
    press(&f, "C-k");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "b  +2 more keys"));
    CHECK(frame_has(&f, &g, "a  Move left"));
    press(&f, "b");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "C-k b")); // the keys so far
    CHECK(frame_has(&f, &g, "d  move_up, :w"));                 // several steps
    press(&f, "esc");

    // More keys than fit: as many as do, and how many more.
    editor_resize(&f.ed, 100, 8);
    press(&f, "g");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "... and "));
    press(&f, "esc");
    editor_resize(&f.ed, 100, 30);

    // Turned off: never.
    CHECK(load(&f, "[editor]\nwhich-key = false\n"));
    press(&f, "g");
    CHECK(!f.ed.which_key.shown && draw(&f, &g, &cursor) && !frame_has(&f, &g, "Go to the first"));
    press(&f, "esc");

    // Put off: not at once, but once the delay is up, with a frame asked for.
    CHECK(load(&f, "[editor]\nwhich-key-delay = 30\n"));
    CHECK(f.ed.which_key.enabled && f.ed.which_key.delay_ms == 30);
    CHECK(arena_init(&loop_arena, MB(4)) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (loop) {
        editor_attach_loop(&f.ed, loop, stop_loop, loop);
        press(&f, "g");
        CHECK(!f.ed.which_key.shown && f.ed.which_key.timer != NULL);
        CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "Go to the first"));
        CHECK(loop_run(loop) == CX_OK && f.ed.which_key.shown && f.ed.which_key.timer == NULL);
        CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "Go to the first"));
        press(&f, "esc");
        // Typed through before the delay is up: never shown.
        press(&f, "g");
        CHECK(f.ed.which_key.timer != NULL);
        press(&f, "g");
        CHECK(f.ed.which_key.timer == NULL && !f.ed.which_key.shown);
        CHECK(loop_run(loop) == CX_OK && !f.ed.which_key.shown);
        // Reloading the configuration puts it back as it ships, and drops
        // any wait under way.
        press(&f, "g");
        CHECK(f.ed.which_key.timer != NULL);
        CHECK(load(&f, ""));
        CHECK(f.ed.which_key.timer == NULL && f.ed.which_key.delay_ms == 0);
        CHECK(loop_run(loop) == CX_OK && loop_live_timers(loop) == 0);
    }

    // What is wrong with the settings is said, and the rest still applies.
    CHECK(load(&f, "[editor]\nwhich-key = 1\nwhich-key-delay = 99999\ntab-width = 8\n"));
    CHECK(f.ed.config.total == 2 && f.ed.tab_width == 8 && f.ed.which_key.enabled);
    CHECK(f.ed.config.len >= 1 &&
          str_starts_with(f.ed.config.items[0].text, S("which-key must be true or false")));

    fixture_end(&f);
    if (loop) {
        CHECK(loop_run(loop) == CX_OK);
        loop_destroy(loop);
    }
    arena_destroy(&loop_arena);
}
