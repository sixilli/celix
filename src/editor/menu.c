#include "editor/menu.h"

#include "core/grapheme.h"
#include "core/num.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/text.h"
#include "editor/command.h"
#include "editor/editor.h"

Status menu_begin(Menu *m, MenuFn accept, MenuFn selected) {
    if (!m->arena.base) TRY(arena_init(&m->arena, MB(64)));
    arena_reset(&m->arena);
    m->shown = false;
    m->accept = accept;
    m->selected = selected;
    m->user = NULL;
    m->items = NULL;
    m->count = m->cap = 0;
    m->matches = NULL;
    m->match_count = 0;
    return CX_OK;
}

Status menu_add(Menu *m, Str label, Str filter, i64 data) {
    MenuItem item = {{0}, {0}, data};
    TRY(str_copy(&m->arena, label, &item.label));
    if (filter.len == 0) {
        item.filter = item.label;
    } else {
        TRY(str_copy(&m->arena, filter, &item.filter));
    }
    return array_push_raw(&m->arena, &m->items, &m->count, &m->cap, &item, sizeof item);
}

void menu_destroy(Menu *m) {
    if (m->arena.base) arena_destroy(&m->arena);
    *m = (Menu){0};
}

Status menu_show(Editor *ed, isize from) {
    Menu *m = &ed->menu;
    m->matches = ARENA_ARRAY(&m->arena, MenuMatch, m->count > 0 ? m->count : 1);
    if (!m->matches) return CX_ERR_OOM;
    m->shown = true;
    m->window = ed->window->id;
    m->buffer = ed->buffer->id;
    m->from = from;
    m->key_state = 0;
    m->mode = (i32)ed->mode;
    m->listed = false;
    m->filtered_len = -1;
    return menu_follow(ed);
}

void menu_hide(Editor *ed) {
    Menu *m = &ed->menu;
    if (!m->shown) return;
    m->shown = false;
    m->key_state = 0;
    m->width = 0;
    // The text popup in insert mode is the one beside the menu; the signature
    // is not the menu's.
    popup_hide(ed);
}

// Better matches first; the opener's order among equals.
static int compare_matches(const void *a, const void *b, void *ctx) {
    const MenuMatch *x = a, *y = b;
    (void)ctx;
    if (x->score != y->score) return x->score > y->score ? -1 : 1;
    return x->item < y->item ? -1 : x->item > y->item;
}

// Tells the opener which item is selected now.
static Status tell_selected(Editor *ed) {
    const MenuItem *item = menu_selected_item(&ed->menu);
    return item && ed->menu.selected ? ed->menu.selected(ed, item) : CX_OK;
}

Status menu_follow(Editor *ed) {
    Menu *m = &ed->menu;
    const Document *d = ed->doc;
    isize cursor, i;
    Str typed;
    if (!m->shown) return CX_OK;
    cursor = selection_primary(&d->selection).head;
    if (ed->mode != (Mode)m->mode || ed->window->id != m->window || ed->buffer->id != m->buffer ||
        (m->listed && d->changes != m->changes)) {
        menu_hide(ed);
        return CX_OK;
    }
    if (m->listed) return CX_OK;
    if (cursor < m->from || text_word_start(d->text, cursor) > m->from ||
        cursor - m->from > FUZZY_PATTERN_MAX) {
        menu_hide(ed);
        return CX_OK;
    }
    typed = (Str){m->filtered, cursor - m->from};
    if (typed.len == m->filtered_len) {
        u8 now[FUZZY_PATTERN_MAX];
        rope_copy(d->text, m->from, cursor, now);
        if (memcmp(now, m->filtered, (usize)typed.len) == 0) return CX_OK;
    }
    rope_copy(d->text, m->from, cursor, m->filtered);
    m->filtered_len = typed.len;
    m->match_count = 0;
    for (i = 0; i < m->count; i++) {
        i32 score;
        if (fuzzy_score(typed, m->items[i].filter, &score)) {
            m->matches[m->match_count++] = (MenuMatch){(i32)i, score};
        }
    }
    if (m->match_count == 0) {
        menu_hide(ed);
        return CX_OK;
    }
    sort_array(m->matches, m->match_count, sizeof *m->matches, compare_matches, NULL);
    m->chosen = 0;
    m->top = 0;
    return tell_selected(ed);
}

Status menu_show_list(Editor *ed) {
    Menu *m = &ed->menu;
    isize i;
    if (m->count == 0) return CX_OK;
    m->matches = ARENA_ARRAY(&m->arena, MenuMatch, m->count);
    if (!m->matches) return CX_ERR_OOM;
    for (i = 0; i < m->count; i++) m->matches[i] = (MenuMatch){(i32)i, 0};
    m->match_count = m->count;
    m->chosen = 0;
    m->top = 0;
    m->shown = true;
    m->window = ed->window->id;
    m->buffer = ed->buffer->id;
    m->from = selection_primary(&ed->doc->selection).head;
    m->key_state = 0;
    m->mode = (i32)ed->mode;
    m->listed = true;
    m->changes = ed->doc->changes;
    m->filtered_len = 0;
    return tell_selected(ed);
}

const MenuItem *menu_selected_item(const Menu *m) {
    if (!m->shown || m->match_count == 0) return NULL;
    return &m->items[m->matches[m->chosen].item];
}

Status menu_render(Editor *ed, Grid *g, LayerFrame *f) {
    ViewCursor at = f->primary;
    Menu *m = &ed->menu;
    const Theme *theme = &ed->theme;
    i32 top = editor_view_top(ed), bottom = top + editor_view_height(ed);
    i32 width, height, wanted, below, above, x, y, k;
    isize widest = 0, i;

    m->width = 0;
    if (!m->shown || !at.visible || ed->mode != (Mode)m->mode) return CX_OK;
    for (i = 0; i < m->match_count; i++) {
        widest = num_max(widest,
                         grapheme_str_width(m->items[m->matches[i].item].label, g->ambiguous_wide));
    }
    // A column of room on each side of the labels.
    width = (i32)num_min(widest + 2, num_min(MENU_WIDTH_MAX, ed->width));
    wanted = (i32)num_min(m->match_count, MENU_ROWS_MAX);
    below = bottom - at.y - 1;
    above = at.y - top;
    if (below >= wanted || below >= above) {
        height = (i32)num_min(wanted, below);
        y = at.y + 1;
    } else {
        height = (i32)num_min(wanted, above);
        y = at.y - height;
    }
    if (height < 1 || width < 3) return CX_OK;
    // Scrolled so that the selection shows.
    if (m->chosen < m->top) m->top = m->chosen;
    if (m->chosen >= m->top + height) m->top = m->chosen - height + 1;
    // The labels under the word's start, where that is on screen.
    x = at.x - (i32)grapheme_str_width((Str){m->filtered, m->filtered_len}, g->ambiguous_wide) - 1;
    x = (i32)num_max(0, num_min(x, ed->width - width));
    for (k = 0; k < height; k++) {
        isize match = m->top + k;
        Style style = match == m->chosen ? theme->menu_selected : theme->menu;
        grid_fill(g, x, y + k, width, 1, style);
        TRY(grid_put_text_within(g, x + 1, y + k, width - 2,
                                 m->items[m->matches[match].item].label, style, NULL));
    }
    m->x = x;
    m->y = y;
    m->width = width;
    m->height = height;
    return CX_OK;
}

Status menu_next(const CommandContext *cc) {
    Menu *m = &cc->ed->menu;
    if (!m->shown) return CX_OK;
    m->chosen = (m->chosen + 1) % m->match_count;
    return tell_selected(cc->ed);
}

Status menu_previous(const CommandContext *cc) {
    Menu *m = &cc->ed->menu;
    if (!m->shown) return CX_OK;
    m->chosen = (m->chosen + m->match_count - 1) % m->match_count;
    return tell_selected(cc->ed);
}

Status menu_accept(const CommandContext *cc) {
    Editor *ed = cc->ed;
    const MenuItem *selected = menu_selected_item(&ed->menu);
    MenuItem item;
    if (!selected) return CX_OK;
    item = *selected;
    menu_hide(ed);
    return ed->menu.accept(ed, &item);
}

Status menu_close(const CommandContext *cc) {
    menu_hide(cc->ed);
    return CX_OK;
}
