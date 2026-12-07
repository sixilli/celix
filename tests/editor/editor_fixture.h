// The editor under test, with no terminal: keys go in as strings in key
// notation, and the text, the selection and the drawn screen are read back.
// Shared by the editor test files.
#ifndef CELIX_TESTS_EDITOR_FIXTURE_H
#define CELIX_TESTS_EDITOR_FIXTURE_H

#include "core/strbuf.h"
#include "core/utf8.h"
#include "editor/command.h"
#include "editor/editor.h"

#include "test.h"

typedef struct Fixture {
    Arena perm;
    Arena scratch;
    Arena check; // for the test's own strings, so it never disturbs scratch
    Editor ed;
    bool ready;
} Fixture;

static inline void fixture_start(Fixture *f) {
    Err err = {0};
    memset(f, 0, sizeof *f);
    f->ready = arena_init(&f->perm, MB(64)) == CX_OK && arena_init(&f->scratch, MB(64)) == CX_OK &&
               arena_init(&f->check, MB(64)) == CX_OK &&
               editor_init(&f->ed, &f->perm, &f->scratch, &err) == CX_OK;
    if (f->ready) editor_resize(&f->ed, 30, 8);
}

static inline void fixture_end(Fixture *f) {
    if (f->ready) editor_destroy(&f->ed);
    arena_destroy(&f->check);
    arena_destroy(&f->scratch);
    arena_destroy(&f->perm);
}

// Presses keys given in notation, separated by spaces: "g g 3 l C-s".
static inline void press(Fixture *f, const char *keys) {
    const char *p = keys;
    while (*p) {
        const char *start;
        Key key;
        while (*p == ' ') p++;
        start = p;
        while (*p && *p != ' ') p++;
        if (p == start) break;
        if (key_parse((Str){(const u8 *)start, p - start}, &key) != CX_OK) {
            fprintf(stderr, "test_editor: bad key in \"%s\"\n", keys);
            g_test_failures++;
            return;
        }
        f->ed.now_ms++;
        editor_handle_key(&f->ed, key);
    }
}

// Types text character by character, as the keys a user would press.
static inline void type(Fixture *f, const char *text) {
    Str s = {(const u8 *)text, (isize)strlen(text)};
    isize at = 0;
    while (at < s.len) {
        Utf8Decoded d = utf8_decode(s, at);
        Key key = key_new(d.codepoint, 0);
        if (d.codepoint == '\n') key = key_new(KEY_ENTER, 0);
        if (d.codepoint == '\t') key = key_new(KEY_TAB, 0);
        f->ed.now_ms++;
        editor_handle_key(&f->ed, key);
        at += d.len;
    }
}

// Starts an editor holding `text`, in normal mode with the cursor at the
// top.
static inline bool start_with(Fixture *f, const char *text) {
    fixture_start(f);
    if (!f->ready) return false;
    press(f, "i");
    type(f, text);
    press(f, "esc g g");
    return true;
}

static inline bool text_is(Fixture *f, const char *want) {
    Str flat;
    bool ok;
    arena_reset(&f->check);
    ok = rope_to_str(&f->check, f->ed.doc->text, &flat) == CX_OK &&
         str_eq(flat, (Str){(const u8 *)want, (isize)strlen(want)});
    if (!ok) fprintf(stderr, "  text is \"%.*s\"\n", (int)flat.len, (const char *)flat.ptr);
    return ok;
}

// The selection written as "anchor-head" for each range, in order, with a
// '*' after the primary when there is more than one: "0-1* 4-5".
static inline bool sel_is(Fixture *f, const char *want) {
    const Selection *s = &f->ed.doc->selection;
    StrBuf buf;
    isize i;
    bool ok = true;
    arena_reset(&f->check);
    strbuf_init(&buf, &f->check);
    for (i = 0; i < s->len && ok; i++) {
        ok = strbuf_appendf(&buf, "%s%d-%d%s", i ? " " : "", (int)s->items[i].anchor,
                            (int)s->items[i].head, s->len > 1 && i == s->primary ? "*" : "") == CX_OK;
    }
    ok = ok && str_eq(strbuf_str(&buf), (Str){(const u8 *)want, (isize)strlen(want)});
    if (!ok) fprintf(stderr, "  selection is \"%.*s\"\n", (int)buf.len, (const char *)buf.ptr);
    return ok;
}

// Draws a frame and returns it; the cursor placement goes to `*cursor`.
static inline bool draw(Fixture *f, Grid *g, ViewCursor *cursor) {
    arena_reset(&f->check);
    return grid_init(g, &f->check, f->ed.width, f->ed.height) == CX_OK &&
           editor_render(&f->ed, g, cursor) == CX_OK;
}

// Where the primary cursor's character was drawn, found by its style.
// False if it is not on screen.
static inline bool find_cursor(Fixture *f, const Grid *g, i32 *out_x, i32 *out_y) {
    i32 x, y;
    for (y = 0; y < editor_view_height(&f->ed); y++) {
        for (x = 0; x < g->width; x++) {
            if (style_eq(grid_cell_const(g, x, y)->style, f->ed.theme.cursor)) {
                *out_x = x;
                *out_y = y;
                return true;
            }
        }
    }
    return false;
}

// Row `y` of a drawn frame, without trailing spaces, as a C string in
// `row`. False if it does not fit.
static inline bool row_text(const Grid *g, i32 y, char row[512]) {
    isize len = 0;
    i32 x;
    row[0] = 0;
    for (x = 0; x < g->width; x++) {
        const Cell *c = grid_cell_const(g, x, y);
        Str t = grid_cell_text(g, c);
        if (c->width == 0) continue;
        if (len + t.len >= 512) return false;
        memcpy(row + len, t.ptr, (usize)t.len);
        len += t.len;
    }
    while (len > 0 && row[len - 1] == ' ') len--;
    row[len] = 0;
    return true;
}

// True if row `y` of a drawn frame contains `part`.
static inline bool row_has(const Grid *g, i32 y, const char *part) {
    char row[512];
    bool ok = row_text(g, y, row) && strstr(row, part) != NULL;
    if (!ok) fprintf(stderr, "  row %d is \"%s\"\n", (int)y, row);
    return ok;
}

static inline bool row_is(const Grid *g, i32 y, const char *want) {
    char row[512];
    if (!row_text(g, y, row)) return false;
    if (strcmp(row, want) != 0) {
        fprintf(stderr, "  row %d is \"%s\"\n", (int)y, row);
        return false;
    }
    return true;
}

// True if the message line contains `part`.
static inline bool message_text(Fixture *f, const char *part) {
    bool ok = strstr(f->ed.message, part) != NULL;
    if (!ok) fprintf(stderr, "  message is \"%s\"\n", f->ed.message);
    return ok;
}

// Types a command line and runs it: command(&f, "w") is ":w<enter>".
static inline void command(Fixture *f, const char *line) {
    press(f, ":");
    type(f, line);
    press(f, "enter");
}

#endif
