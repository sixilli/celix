#include "editor/panel.h"

#include "core/num.h"
#include "editor/editor.h"

LayoutRect panel_place(const Editor *ed, LayoutRect *out_panel) {
    LayoutRect area = {0, editor_view_top(ed), ed->width,
                       editor_view_height(ed) + (ed->height > 2 ? 1 : 0)};
    i32 width = ed->panel.shown ? (i32)num_min(ed->panel.width, area.width - PANEL_WINDOWS_MIN_WIDTH)
                                : 0;
    if (width < PANEL_MIN_WIDTH) width = 0;
    if (out_panel) *out_panel = width > 0 ? (LayoutRect){0, area.y, width, area.height}
                                          : (LayoutRect){0, 0, 0, 0};
    area.x += width;
    area.width -= width;
    return area;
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
