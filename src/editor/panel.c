#include "editor/panel.h"

#include "core/num.h"
#include "editor/editor.h"

#define PANEL_MIN_HEIGHT 3
#define PANEL_WINDOWS_MIN_HEIGHT 4

static LayoutRect place_all(const Editor *ed, LayoutRect *out_panel, LayoutRect sides[3]) {
    LayoutRect area = {0, editor_view_top(ed), ed->width,
                       editor_view_height(ed) + (ed->height > 2 ? 1 : 0)};
    i32 width = ed->panel.shown ? (i32)num_min(ed->panel.width, area.width - PANEL_WINDOWS_MIN_WIDTH)
                                : 0;
    i32 ext_left = 0, ext_right = 0, ext_bottom = 0;

    if (width < PANEL_MIN_WIDTH) width = 0;
    if (out_panel) {
        *out_panel = width > 0 ? (LayoutRect){0, area.y, width, area.height}
                               : (LayoutRect){0, 0, 0, 0};
    }
    area.x += width;
    area.width -= width;

    if (ed->ext_margins.left > 0) {
        ext_left = (i32)num_min(ed->ext_margins.left, area.width - PANEL_WINDOWS_MIN_WIDTH);
        if (ext_left < PANEL_MIN_WIDTH) ext_left = 0;
    }
    if (sides) {
        sides[PANEL_SIDE_LEFT] = ext_left > 0 ? (LayoutRect){area.x, area.y, ext_left, area.height}
                                              : (LayoutRect){0, 0, 0, 0};
    }
    area.x += ext_left;
    area.width -= ext_left;

    if (ed->ext_margins.right > 0) {
        ext_right = (i32)num_min(ed->ext_margins.right, area.width - PANEL_WINDOWS_MIN_WIDTH);
        if (ext_right < PANEL_MIN_WIDTH) ext_right = 0;
    }
    if (sides) {
        sides[PANEL_SIDE_RIGHT] =
            ext_right > 0 ? (LayoutRect){area.x + area.width - ext_right, area.y, ext_right,
                                         area.height}
                          : (LayoutRect){0, 0, 0, 0};
    }
    area.width -= ext_right;

    if (ed->ext_margins.bottom > 0) {
        ext_bottom = (i32)num_min(ed->ext_margins.bottom, area.height - PANEL_WINDOWS_MIN_HEIGHT);
        if (ext_bottom < PANEL_MIN_HEIGHT) ext_bottom = 0;
    }
    if (sides) {
        sides[PANEL_SIDE_BOTTOM] =
            ext_bottom > 0 ? (LayoutRect){area.x, area.y + area.height - ext_bottom, area.width,
                                          ext_bottom}
                           : (LayoutRect){0, 0, 0, 0};
    }
    area.height -= ext_bottom;
    return area;
}

LayoutRect panel_place(const Editor *ed, LayoutRect *out_panel) {
    return place_all(ed, out_panel, NULL);
}

LayoutRect panel_side_rect(const Editor *ed, PanelSide side) {
    LayoutRect sides[3] = {{0}};
    (void)place_all(ed, NULL, sides);
    return sides[side];
}

Status panel_draw_edge(Grid *g, LayoutRect panel, Style style, LayoutRect *out_inside) {
    i32 y;
    *out_inside = (LayoutRect){panel.x, panel.y, panel.width - 1, panel.height};
    for (y = panel.y; y < panel.y + panel.height; y++) {
        TRY(grid_put_cluster(g, panel.x + panel.width - 1, y, grid_line(g, GRID_LINE_VERTICAL), 1,
                             style));
    }
    return CX_OK;
}
