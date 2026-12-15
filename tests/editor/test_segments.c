// Segments: parts of the status line registered, set and removed by code.
#include "editor/segments.h"

#include "editor/config.h"
#include "editor_fixture.h"

#include <stdio.h>

// A segment the settings place shows its text where they put it, from when
// it is registered and set until it is cleared; a frame is asked for only
// when what it says changes.
static void test_segments_placed(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "one\ntwo\n")) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }

    // A name no one has registered is no problem, and shows nothing.
    CHECK(load_config(&f, "[editor]\nstatusline-left = [\"mode\", \"clock\"]\n"
                          "statusline-right = [\"position\"]\n") &&
          f.ed.config.total == 0);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 6, " NOR                    1:1/3"));
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("12:00"), (Str){0}) == CX_ERR_NOT_FOUND);

    CHECK(segments_register(&f.ed, S("clock"), false) == CX_OK);
    CHECK(segments_register(&f.ed, S("clock"), false) == CX_ERR_EXISTS);
    CHECK(f.wakes == 0);
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("12:00"), (Str){0}) == CX_OK && f.wakes == 1);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 6, " NOR   12:00            1:1/3"));
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("12:00"), (Str){0}) == CX_OK && f.wakes == 1);
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("12:01"), (Str){0}) == CX_OK && f.wakes == 2);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, " NOR   12:01 "));

    // A style is a name of the theme's: its colours over the status line's
    // background. Naming another is a change; one the theme has not is the
    // status line's own.
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("12:01"), S("error")) == CX_OK && f.wakes == 3);
    CHECK(draw(&f, &g, &cursor));
    CHECK(grid_cell(&g, 7, 6)->style.fg == f.ed.theme.diagnostic[DIAGNOSTIC_ERROR].fg &&
          grid_cell(&g, 7, 6)->style.bg == f.ed.theme.status.bg);
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("12:01"), S("no.such")) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && style_eq(grid_cell(&g, 7, 6)->style, f.ed.theme.status));

    // Control characters are blanks, and a text too long is cut between
    // characters.
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("a\nb"), (Str){0}) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, " NOR   a b "));
    {
        char text[SEGMENTS_TEXT_MAX + 3];
        memset(text, 'x', sizeof text);
        text[SEGMENTS_TEXT_MAX - 1] = '\xC3';
        text[SEGMENTS_TEXT_MAX] = '\xA9';
        CHECK(segments_set(&f.ed, S("clock"), NULL, (Str){(const u8 *)text, sizeof text},
                           (Str){0}) == CX_OK);
        CHECK(f.ed.segments.items[0].texts->len == SEGMENTS_TEXT_MAX - 1);
    }
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("\xFF"), (Str){0}) == CX_ERR_ENCODING);

    // No text is no segment, and its room goes back.
    f.wakes = 0;
    CHECK(segments_set(&f.ed, S("clock"), NULL, (Str){0}, (Str){0}) == CX_OK && f.wakes == 1);
    CHECK(segments_set(&f.ed, S("clock"), NULL, (Str){0}, (Str){0}) == CX_OK && f.wakes == 1);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 6, " NOR                    1:1/3"));
    CHECK(f.ed.segments.texts.live == 0);

    // A segment taken away shows nothing; the settings keep its place for
    // the next to register the name.
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("12:02"), (Str){0}) == CX_OK);
    CHECK(segments_remove(&f.ed, S("clock")) == CX_OK && f.wakes == 3);
    CHECK(segments_remove(&f.ed, S("clock")) == CX_ERR_NOT_FOUND);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 6, " NOR                    1:1/3"));
    CHECK(f.ed.segments.texts.live == 0);
    CHECK(segments_register(&f.ed, S("clock"), false) == CX_OK &&
          segments_set(&f.ed, S("clock"), NULL, S("12:03"), (Str){0}) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, " NOR   12:03 "));
    fixture_end(&f);
}

// A segment the settings do not place goes first in the right part. When the
// file name would be left fewer than twenty columns, segments set by code
// are left out, the last first, before the branch is.
static void test_segments_unplaced(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "one\ntwo\n")) return;

    editor_resize(&f.ed, 60, 8);
    CHECK(segments_register(&f.ed, S("clock"), false) == CX_OK &&
          segments_register(&f.ed, S("weather"), false) == CX_OK);
    CHECK(segments_set(&f.ed, S("clock"), NULL, S("12:00"), (Str){0}) == CX_OK &&
          segments_set(&f.ed, S("weather"), NULL, S("rain"), (Str){0}) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, " 12:00  rain  1:1/3"));

    // 5 for the mode, 20 for the name, and 19 for the right part with both.
    editor_resize(&f.ed, 44, 8);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, " 12:00  rain  1:1/3"));
    editor_resize(&f.ed, 43, 8);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, " 12:00  1:1/3") && !row_has(&g, 6, "rain"));
    editor_resize(&f.ed, 30, 8);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 6, " NOR  [scratch] [+]     1:1/3"));

    // With no file name on the left to keep room for, they stay while they
    // fit.
    CHECK(load_config(&f, "[editor]\nstatusline-left = [\"mode\"]\n"));
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 6, " NOR       12:00  rain  1:1/3"));
    editor_resize(&f.ed, 23, 8);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 6, " NOR      12:00  1:1/3"));

    // Placed by a setting, a segment is where that says and nowhere else.
    editor_resize(&f.ed, 60, 8);
    command(&f, "set statusline-center weather");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, " 12:00  1:1/3") && row_has(&g, 6, "  rain  "));
    fixture_end(&f);
}

// A segment for one buffer says, in each window, what was set for the buffer
// shown there; closing the buffer gives up what was set for it.
static void test_segments_per_buffer(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Buffer *first, *second;
    if (!start_with(&f, "one\ntwo\n")) return;

    editor_resize(&f.ed, 60, 8);
    first = f.ed.buffer;
    CHECK(segments_register(&f.ed, S("lint"), true) == CX_OK);
    CHECK(segments_set(&f.ed, S("lint"), NULL, S("3 warn"), (Str){0}) == CX_ERR_INVALID_ARG);
    CHECK(segments_set(&f.ed, S("lint"), first, S("3 warn"), (Str){0}) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, "3 warn  1:1/3"));

    CHECK(editor_new_buffer(&f.ed) == CX_OK);
    second = f.ed.buffer;
    CHECK(draw(&f, &g, &cursor) && !row_has(&g, 6, "warn"));
    CHECK(segments_set(&f.ed, S("lint"), second, S("clean"), (Str){0}) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, "  clean  "));
    CHECK(editor_show_buffer(&f.ed, first) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, "3 warn  1:1/3") && !row_has(&g, 6, "clean"));

    CHECK(f.ed.segments.texts.live == 2);
    CHECK(editor_close_buffer(&f.ed, second) == CX_OK && f.ed.segments.texts.live == 1);
    fixture_end(&f);
}

// The settings take a segment's name where they take a built-in one's, give
// it back as it was written, and refuse what cannot be a name.
static void test_segments_settings(void) {
    static Fixture f; // too big for the stack
    Err err = {0};
    Str value;
    char name[16];
    int i;
    if (!start_with(&f, "one\n")) return;

    CHECK(load_config(&f, "[editor]\nstatusline-right = [\"git.blame\", \"position\"]\n"
                          "statusline-center = [\"Not A Name\"]\n") &&
          f.ed.config.total == 1);
    CHECK(f.ed.config.len == 1 && f.ed.config.items[0].line == 3 &&
          str_find(f.ed.config.items[0].text, S("'Not A Name' is not a segment's name")) >= 0);
    CHECK(config_get(&f.ed, &f.check, S("statusline-right"), &value, &err) == CX_OK &&
          str_eq(value, S("[\"git.blame\", \"position\"]")));

    // A name the settings no longer hold, and no one registered, takes no
    // room: more names than there are places can be tried one after another.
    for (i = 0; i < SEGMENTS_MAX + 2; i++) {
        snprintf(name, sizeof name, "n%d", i);
        CHECK(config_set(&f.ed, S("statusline-center"), str_from_cstr(name), &err) == CX_OK);
    }
    CHECK(config_set(&f.ed, S("statusline-center"), S("9lives"), &err) == CX_ERR_INVALID_ARG);

    // There is room for SEGMENTS_MAX names, placed or registered.
    for (i = 0; i < SEGMENTS_MAX - 2; i++) {
        snprintf(name, sizeof name, "r%d", i);
        CHECK(segments_register(&f.ed, str_from_cstr(name), false) == CX_OK);
    }
    CHECK(segments_register(&f.ed, S("one-more"), false) == CX_ERR_OVERFLOW);
    CHECK(segments_register(&f.ed, S("Bad"), false) == CX_ERR_INVALID_ARG);
    fixture_end(&f);
}

void test_segments(void) {
    test_segments_placed();
    test_segments_unplaced();
    test_segments_per_buffer();
    test_segments_settings();
}
