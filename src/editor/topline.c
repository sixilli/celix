#include "editor/topline.h"

#include <string.h>

#include "core/grapheme.h"
#include "core/grid.h"
#include "core/utf8.h"
#include "editor/editor.h"
#include "editor/theme.h"

static bool valid_owner(Str owner) {
    isize i;
    if (owner.len < 1 || owner.len > TOPLINE_NAME_MAX || owner.ptr[0] == '.') return false;
    for (i = 0; i < owner.len; i++) {
        u8 c = owner.ptr[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static i32 find_owner(const Topline *t, Str owner) {
    i32 i;
    for (i = 0; i < TOPLINE_OWNERS_MAX; i++) {
        if (t->items[i].active &&
            str_eq(owner, (Str){t->items[i].name, t->items[i].name_len})) {
            return i;
        }
    }
    return -1;
}

static bool spans_equal(const ToplineOwner *owner, const ToplineSpan *next, isize count) {
    isize i;
    if (!owner->active || owner->span_count != count) return false;
    for (i = 0; i < count; i++) {
        const ToplineSpan *a = &owner->spans[i];
        const ToplineSpan *b = &next[i];
        if (a->len != b->len || a->style_len != b->style_len || a->right != b->right ||
            a->buffer_id != b->buffer_id) {
            return false;
        }
        if (a->len > 0 && memcmp(a->text, b->text, a->len) != 0) return false;
        if (a->style_len > 0 && memcmp(a->style, b->style, a->style_len) != 0) return false;
    }
    return true;
}

Status topline_set(Editor *ed, Str owner, const ToplineItem *items, isize count) {
    Topline *t = &ed->topline;
    ToplineSpan next[TOPLINE_SPANS_MAX];
    i32 slot, i;
    isize idx;

    if (!valid_owner(owner)) return CX_ERR_INVALID_ARG;
    if (count == 0) {
        topline_remove(ed, owner);
        return CX_OK;
    }
    if (count < 0 || !items) return CX_ERR_INVALID_ARG;
    if (count > TOPLINE_SPANS_MAX) return CX_ERR_OVERFLOW;

    slot = find_owner(t, owner);
    for (i = 0; slot < 0 && i < TOPLINE_OWNERS_MAX; i++) {
        if (!t->items[i].active) slot = i;
    }
    if (slot < 0) return CX_ERR_OVERFLOW;

    memset(next, 0, sizeof next);
    for (idx = 0; idx < count; idx++) {
        const ToplineItem *in = &items[idx];
        ToplineSpan *out = &next[idx];
        isize len = 0, at;
        if (in->text.len < 0 || in->style.len < 0 || in->style.len > TOPLINE_STYLE_MAX) {
            return CX_ERR_INVALID_ARG;
        }
        if (!utf8_is_valid(in->text)) return CX_ERR_ENCODING;
        while (len < in->text.len && (at = grapheme_next(in->text, len)) <= TOPLINE_TEXT_MAX) {
            len = at;
        }
        for (at = 0; at < len; at++) {
            u8 c = in->text.ptr[at];
            out->text[at] = (u8)(c < 0x20 || c == 0x7F ? ' ' : c);
        }
        out->len = (u8)len;
        if (in->style.len > 0) memcpy(out->style, in->style.ptr, (usize)in->style.len);
        out->style_len = (u8)in->style.len;
        out->right = in->right;
        out->buffer_id = in->buffer_id;
    }

    if (spans_equal(&t->items[slot], next, count)) return CX_OK;
    memcpy(t->items[slot].name, owner.ptr, (usize)owner.len);
    t->items[slot].name_len = (u8)owner.len;
    t->items[slot].active = true;
    memcpy(t->items[slot].spans, next, sizeof(ToplineSpan) * (usize)count);
    t->items[slot].span_count = count;
    editor_wake(ed);
    return CX_OK;
}

void topline_remove(Editor *ed, Str owner) {
    Topline *t = &ed->topline;
    i32 slot = find_owner(t, owner);
    if (slot < 0) return;
    memset(&t->items[slot], 0, sizeof t->items[slot]);
    editor_wake(ed);
}

bool topline_active(const Topline *t) {
    i32 i;
    for (i = 0; i < TOPLINE_OWNERS_MAX; i++) {
        if (t->items[i].active && t->items[i].span_count > 0) return true;
    }
    return false;
}

static Style resolve_span_style(const Theme *theme, const ToplineSpan *span) {
    Style style = theme->bufferline;
    Style named;
    if (span->style_len > 0 &&
        theme_style(theme, (Str){span->style, span->style_len}, &named)) {
        if (named.bg == theme->text.bg) named.bg = theme->bufferline.bg;
        style = named;
    }
    return style;
}

static i32 right_total_width(const Topline *t, bool ambiguous_wide) {
    i32 total = 0, i;
    isize j;
    for (i = 0; i < TOPLINE_OWNERS_MAX; i++) {
        const ToplineOwner *owner = &t->items[i];
        if (!owner->active) continue;
        for (j = 0; j < owner->span_count; j++) {
            const ToplineSpan *s = &owner->spans[j];
            if (!s->right) continue;
            total += (i32)grapheme_str_width((Str){s->text, s->len}, ambiguous_wide);
        }
    }
    return total;
}

Status topline_render(const Topline *t, const Theme *theme, bool ambiguous_wide, Grid *g,
                      i32 width) {
    i32 left_x = 0, right_x, i;
    isize j;

    if (width <= 0) return CX_OK;
    if (width > g->width) width = g->width;
    grid_fill(g, 0, 0, width, 1, theme->bufferline);

    for (i = 0; i < TOPLINE_OWNERS_MAX && left_x < width; i++) {
        const ToplineOwner *owner = &t->items[i];
        if (!owner->active) continue;
        for (j = 0; j < owner->span_count && left_x < width; j++) {
            const ToplineSpan *s = &owner->spans[j];
            i32 shown = 0;
            if (s->right) continue;
            TRY(grid_put_text_within(g, left_x, 0, width - left_x, (Str){s->text, s->len},
                                     resolve_span_style(theme, s), &shown));
            left_x += shown;
        }
    }

    right_x = width - right_total_width(t, ambiguous_wide);
    if (right_x < left_x) right_x = left_x;
    for (i = 0; i < TOPLINE_OWNERS_MAX && right_x < width; i++) {
        const ToplineOwner *owner = &t->items[i];
        if (!owner->active) continue;
        for (j = 0; j < owner->span_count && right_x < width; j++) {
            const ToplineSpan *s = &owner->spans[j];
            i32 shown = 0;
            if (!s->right) continue;
            TRY(grid_put_text_within(g, right_x, 0, width - right_x, (Str){s->text, s->len},
                                     resolve_span_style(theme, s), &shown));
            right_x += shown;
        }
    }
    return CX_OK;
}

i32 topline_buffer_at(const Topline *t, bool ambiguous_wide, i32 width, i32 column) {
    i32 left_x = 0, right_x, i;
    isize j;

    if (width <= 0 || column < 0 || column >= width) return 0;

    for (i = 0; i < TOPLINE_OWNERS_MAX && left_x < width; i++) {
        const ToplineOwner *owner = &t->items[i];
        if (!owner->active) continue;
        for (j = 0; j < owner->span_count && left_x < width; j++) {
            const ToplineSpan *s = &owner->spans[j];
            i32 span_w, shown;
            if (s->right) continue;
            span_w = (i32)grapheme_str_width((Str){s->text, s->len}, ambiguous_wide);
            shown = span_w < width - left_x ? span_w : width - left_x;
            if (column >= left_x && column < left_x + shown) {
                return s->buffer_id > 0 ? s->buffer_id : 0;
            }
            left_x += shown;
        }
    }

    right_x = width - right_total_width(t, ambiguous_wide);
    if (right_x < left_x) right_x = left_x;
    for (i = 0; i < TOPLINE_OWNERS_MAX && right_x < width; i++) {
        const ToplineOwner *owner = &t->items[i];
        if (!owner->active) continue;
        for (j = 0; j < owner->span_count && right_x < width; j++) {
            const ToplineSpan *s = &owner->spans[j];
            i32 span_w, shown;
            if (!s->right) continue;
            span_w = (i32)grapheme_str_width((Str){s->text, s->len}, ambiguous_wide);
            shown = span_w < width - right_x ? span_w : width - right_x;
            if (column >= right_x && column < right_x + shown) {
                return s->buffer_id > 0 ? s->buffer_id : 0;
            }
            right_x += shown;
        }
    }
    return 0;
}
