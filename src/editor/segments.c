#include "editor/segments.h"

#include "core/grapheme.h"
#include "core/str.h"
#include "core/utf8.h"
#include "editor/editor.h"

#include <string.h>

void segments_init(Segments *s, Arena *a) {
    memset(s, 0, sizeof *s);
    pool_init(&s->texts, a, sizeof(SegmentsText), _Alignof(SegmentsText));
}

// The slot that holds `name`; -1 if none does. An empty name finds a free
// slot, where nothing is registered.
static i32 slot_of(const Segments *s, Str name) {
    i32 i;
    for (i = 0; i < SEGMENTS_MAX; i++) {
        if (str_eq(name, (Str){s->items[i].name, s->items[i].name_len})) return i;
    }
    return -1;
}

Status segments_place(Editor *ed, Str name, i64 *out, Err *err) {
    Segments *s = &ed->segments;
    bool ok = name.len >= 1 && name.len <= SEGMENTS_NAME_MAX && name.ptr[0] >= 'a' &&
              name.ptr[0] <= 'z';
    isize at;
    i32 slot, i;
    *out = 0;
    for (at = 0; ok && at < name.len; at++) {
        u8 c = name.ptr[at];
        ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    }
    if (!ok) {
        return ERR(err, CX_ERR_INVALID_ARG,
                   "'%.*s' is not a segment's name: 1 to %d of a-z, 0-9, '.', '-' and '_', the "
                   "first a letter",
                   (int)name.len, (const char *)name.ptr, SEGMENTS_NAME_MAX);
    }
    slot = slot_of(s, name);
    for (i = 0; slot < 0 && i < SEGMENTS_MAX; i++) {
        if (s->items[i].name_len == 0) slot = i;
    }
    if (slot < 0) {
        return ERR(err, CX_ERR_OVERFLOW, "no room for the segment '%.*s': there are %d already",
                   (int)name.len, (const char *)name.ptr, SEGMENTS_MAX);
    }
    memcpy(s->items[slot].name, name.ptr, (usize)name.len);
    s->items[slot].name_len = (u8)name.len;
    *out = EDITOR_STATUS_CUSTOM + slot;
    return CX_OK;
}

Str segments_placed_name(const Editor *ed, i64 value) {
    const SegmentsItem *item;
    if (value < EDITOR_STATUS_CUSTOM) return (Str){0};
    item = &ed->segments.items[value - EDITOR_STATUS_CUSTOM];
    return (Str){item->name, item->name_len};
}

bool segments_is_placed(const Editor *ed, i32 slot) {
    const EditorStatusList *lists[3] = {&ed->status_left, &ed->status_center, &ed->status_right};
    i32 side, i;
    for (side = 0; side < 3; side++) {
        for (i = 0; i < lists[side]->count; i++) {
            if ((i32)lists[side]->items[i] == EDITOR_STATUS_CUSTOM + slot) return true;
        }
    }
    return false;
}

void segments_sweep(Editor *ed) {
    i32 i;
    for (i = 0; i < SEGMENTS_MAX; i++) {
        SegmentsItem *item = &ed->segments.items[i];
        if (!item->registered && !segments_is_placed(ed, i)) item->name_len = 0;
    }
}

Status segments_register(Editor *ed, Str name, bool per_buffer) {
    SegmentsItem *item;
    i64 value;
    TRY(segments_place(ed, name, &value, NULL));
    item = &ed->segments.items[value - EDITOR_STATUS_CUSTOM];
    if (item->registered) return CX_ERR_EXISTS;
    item->registered = true;
    item->per_buffer = per_buffer;
    return CX_OK;
}

Status segments_set(Editor *ed, Str name, const Buffer *buffer, Str text, Str style) {
    Segments *s = &ed->segments;
    i32 slot = slot_of(s, name), id = buffer ? buffer->id : 0;
    SegmentsItem *item;
    SegmentsText **link, *t;
    u8 kept[SEGMENTS_TEXT_MAX] = {0};
    isize len = 0, at;
    if (slot < 0 || !s->items[slot].registered) return CX_ERR_NOT_FOUND;
    item = &s->items[slot];
    if ((buffer != NULL) != item->per_buffer || style.len > SEGMENTS_STYLE_MAX) {
        return CX_ERR_INVALID_ARG;
    }
    if (!utf8_is_valid(text)) return CX_ERR_ENCODING;
    while (len < text.len && (at = grapheme_next(text, len)) <= SEGMENTS_TEXT_MAX) len = at;
    for (at = 0; at < len; at++) {
        kept[at] = text.ptr[at] < 0x20 || text.ptr[at] == 0x7F ? ' ' : text.ptr[at];
    }

    link = &item->texts;
    while (*link && (*link)->buffer_id != id) link = &(*link)->next;
    t = *link;
    if (len == 0) {
        if (!t) return CX_OK;
        *link = t->next;
        pool_free(&s->texts, t);
        editor_wake(ed);
        return CX_OK;
    }
    if (!t) {
        t = pool_alloc_zero(&s->texts);
        if (!t) return CX_ERR_OOM;
        t->buffer_id = id;
        *link = t;
    } else if (str_eq((Str){t->text, t->len}, (Str){kept, len}) &&
               str_eq((Str){t->style, t->style_len}, style)) {
        return CX_OK;
    }
    memcpy(t->text, kept, (usize)len);
    t->len = (u8)len;
    if (style.len > 0) memcpy(t->style, style.ptr, (usize)style.len);
    t->style_len = (u8)style.len;
    editor_wake(ed);
    return CX_OK;
}

Status segments_remove(Editor *ed, Str name) {
    Segments *s = &ed->segments;
    i32 slot = slot_of(s, name);
    SegmentsItem *item;
    if (slot < 0 || !s->items[slot].registered) return CX_ERR_NOT_FOUND;
    item = &s->items[slot];
    if (item->texts) editor_wake(ed);
    while (item->texts) {
        SegmentsText *t = item->texts;
        item->texts = t->next;
        pool_free(&s->texts, t);
    }
    item->registered = false;
    if (!segments_is_placed(ed, slot)) item->name_len = 0;
    return CX_OK;
}

void segments_forget_buffer(Segments *s, i32 buffer_id) {
    i32 i;
    for (i = 0; i < SEGMENTS_MAX; i++) {
        SegmentsText **link = &s->items[i].texts;
        while (*link && (*link)->buffer_id != buffer_id) link = &(*link)->next;
        if (*link) {
            SegmentsText *t = *link;
            *link = t->next;
            pool_free(&s->texts, t);
        }
    }
}

const SegmentsText *segments_text(const Segments *s, i32 slot, i32 buffer_id) {
    const SegmentsItem *item = &s->items[slot];
    const SegmentsText *t;
    for (t = item->texts; t; t = t->next) {
        if (t->buffer_id == (item->per_buffer ? buffer_id : 0)) return t;
    }
    return NULL;
}
