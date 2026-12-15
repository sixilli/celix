// The side panel's room beside the windows.
#include "editor/panel.h"

#include "editor_fixture.h"

// Shown, the panel takes the columns the setting asks for off the left of
// the windows' room, fewer where the windows would be left too narrow, and
// none where that leaves the panel itself too narrow.
static void test_panel_place(void) {
    static Fixture f; // too big for the stack
    LayoutRect panel, rest;
    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 8);
    rest = panel_place(&f.ed, &panel);
    CHECK(panel.width == 0 && rest.x == 0 && rest.y == 0 && rest.width == 60 && rest.height == 7);
    f.ed.panel.shown = true;
    rest = panel_place(&f.ed, &panel);
    CHECK(panel.x == 0 && panel.y == 0 && panel.width == PANEL_WIDTH_DEFAULT && panel.height == 7);
    CHECK(rest.x == PANEL_WIDTH_DEFAULT && rest.width == 60 - PANEL_WIDTH_DEFAULT);
    CHECK(editor_window_area(&f.ed, f.ed.window).x == PANEL_WIDTH_DEFAULT);
    editor_resize(&f.ed, 30, 8);
    rest = panel_place(&f.ed, &panel);
    CHECK(panel.width == 30 - PANEL_WINDOWS_MIN_WIDTH && rest.x == panel.width &&
          rest.width == PANEL_WINDOWS_MIN_WIDTH);
    editor_resize(&f.ed, PANEL_WINDOWS_MIN_WIDTH + PANEL_MIN_WIDTH - 1, 8);
    rest = panel_place(&f.ed, &panel);
    CHECK(panel.width == 0 && rest.x == 0 && rest.width == f.ed.width);
    fixture_end(&f);
}

void test_panel(void) {
    test_panel_place();
}
