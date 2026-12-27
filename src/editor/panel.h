// Panel: a region at the left of the screen that stays up beside the windows,
// such as the file explorer (editor/explorer.h), and whether keys go to it.
//
// It is not part of the windows' split tree (core/layout): it takes its
// columns off the left of the room the windows have, the rows from the top
// of the windows to the last status line, before the tree shares out the
// rest. So splitting, closing and resizing windows never touch it, and the
// windows' rectangles are worked out by layout_place as before, in a smaller
// area. Its last column is the edge between it and the windows.
//
// What it shows, and the keys it takes while it has the focus, belong to
// whatever fills it; the panel only gives the room and holds the focus.
#ifndef CELIX_EDITOR_PANEL_H
#define CELIX_EDITOR_PANEL_H

#include "base/base.h"
#include "core/grid.h"
#include "core/layout.h"

typedef struct Editor Editor;

// The `panel-width` setting's default.
#define PANEL_WIDTH_DEFAULT 30
// The fewest columns a panel is drawn with, its edge included; and the
// fewest the windows keep beside it.
#define PANEL_MIN_WIDTH 8
#define PANEL_WINDOWS_MIN_WIDTH 20

typedef enum PanelSide {
    PANEL_SIDE_LEFT,
    PANEL_SIDE_RIGHT,
    PANEL_SIDE_BOTTOM
} PanelSide;

typedef struct PanelMargins {
    i32 left;   // extra columns at left (beside any built-in explorer panel)
    i32 right;  // columns at right
    i32 bottom; // rows at bottom (above the command/message line)
} PanelMargins;

typedef struct Panel {
    bool shown;
    // Keys go to what fills the panel, ahead of the mode's (in normal mode
    // only); the window being edited stays `Editor.window`, the last one
    // focused, for the panel to give the focus back to.
    bool focused;
    i32 width; // the `panel-width` setting: columns, its edge included
} Panel;

// The room the windows have, the columns the panel takes while it is shown
// left out (and any extra margins requested by ext_margins): `width` of them,
// or fewer where that would leave the windows less than
// PANEL_WINDOWS_MIN_WIDTH; none if that would leave the panel fewer than
// PANEL_MIN_WIDTH. `*out_panel`, if not NULL, is the built-in panel's room;
// all zero where it is not drawn.
LayoutRect panel_place(const Editor *ed, LayoutRect *out_panel);

// The rectangle carved out for an extra docked panel on `side` (from
// `ed->ext_margins`), or all zero if none is requested or it does not fit.
LayoutRect panel_side_rect(const Editor *ed, PanelSide side);

// Draws the panel's edge, its last column, in `style`, and gives the room
// left inside it in `*out_inside`.
MUST_CHECK Status panel_draw_edge(Grid *g, LayoutRect panel, Style style, LayoutRect *out_inside);

#endif
