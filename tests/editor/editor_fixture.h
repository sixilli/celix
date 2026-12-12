// The editor under test, with no terminal: keys go in as strings in key
// notation, and the text, the selection and the drawn screen are read back.
// Shared by the editor test files.
#ifndef CELIX_TESTS_EDITOR_FIXTURE_H
#define CELIX_TESTS_EDITOR_FIXTURE_H

#include "core/str.h"
#include "core/strbuf.h"
#include "core/utf8.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "platform/file_watch.h"
#include "platform/job.h"
#include "platform/loop.h"
#include "platform/process.h"

#include "test.h"

typedef struct Fixture {
    Arena perm;
    Arena scratch;
    Arena check; // for the test's own strings, so it never disturbs scratch
    Editor ed;
    bool ready;
    Arena loop_arena; // the loop outlives the editor, so it is not in `perm`
    Loop *loop;       // NULL until fixture_attach_loop
    int wakes;        // frames the editor asked for through the default wake
} Fixture;

// Sets up the editor, 30 by 8, and records a failed check if it cannot. The
// test returns when this is false; `fixture_end` is safe either way. The
// first buffer's lines end in "\n" on every platform.
static inline bool fixture_start(Fixture *f) {
    Err err = {0};
    memset(f, 0, sizeof *f);
    f->ready = arena_init(&f->perm, MB(64)) == CX_OK && arena_init(&f->scratch, MB(64)) == CX_OK &&
               arena_init(&f->check, MB(64)) == CX_OK &&
               editor_init(&f->ed, &f->perm, &f->scratch, &err) == CX_OK;
    if (f->ready) editor_resize(&f->ed, 30, 8);
    if (f->ready) f->ed.doc->line_ending = TEXT_LINE_ENDING_LF;
    if (f->ready) f->ed.editorconfig = false; // the tests' files are not under someone's settings
    CHECK(f->ready);
    return f->ready;
}

static inline void fixture_count_wake(void *user) {
    Fixture *f = user;
    f->wakes++;
}

// Gives the editor an event loop, kept in an arena of its own. `wake` is
// called when the editor asks for a frame; NULL counts them in `f->wakes`.
// False, with the failure recorded, if the loop cannot be made.
static inline bool fixture_attach_loop(Fixture *f, void (*wake)(void *), void *user) {
    Err err = {0};
    bool ok = arena_init(&f->loop_arena, MB(4)) == CX_OK &&
              loop_create(&f->loop_arena, &f->loop, &err) == CX_OK;
    CHECK(ok);
    if (ok) editor_attach_loop(&f->ed, f->loop, wake ? wake : fixture_count_wake, wake ? user : f);
    return ok;
}

// Ends the editor first, as a job or process may still be running, then
// lets the loop finish and checks that nothing of the editor's is left in it.
static inline void fixture_end(Fixture *f) {
    if (f->ready) editor_destroy(&f->ed);
    if (f->loop) {
        CHECK(loop_run(f->loop) == CX_OK && job_live_count(f->loop) == 0 &&
              process_live_count(f->loop) == 0 && loop_live_timers(f->loop) == 0 &&
              file_watch_live_count(f->loop) == 0);
        loop_destroy(f->loop);
        arena_destroy(&f->loop_arena);
    }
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
// top. False, with the failure recorded, if the editor cannot start. The
// text goes in as it is, not typed, so that nothing typing does (carrying
// indentation to a new line) changes it. The document's line ending is that
// of the text's first line break, as for a file; "\n" if it has none.
static inline bool start_with(Fixture *f, const char *text) {
    const char *line_feed = strchr(text, '\n');
    if (!fixture_start(f)) return false;
    if (line_feed && line_feed > text && line_feed[-1] == '\r') {
        f->ed.doc->line_ending = TEXT_LINE_ENDING_CRLF;
    }
    press(f, "i");
    CHECK(command_insert_text(&f->ed, str_from_cstr(text)) == CX_OK);
    press(f, "esc g g");
    return true;
}

static inline bool text_is(Fixture *f, const char *want) {
    Str flat;
    bool ok;
    arena_reset(&f->check);
    ok = rope_to_str(&f->check, f->ed.doc->text, &flat) == CX_OK &&
         str_eq(flat, str_from_cstr(want));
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
    ok = ok && str_eq(strbuf_str(&buf), str_from_cstr(want));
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
    i32 x, y, end = editor_view_top(&f->ed) + editor_view_height(&f->ed);
    for (y = editor_view_top(&f->ed); y < end; y++) {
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

// Puts the cursor on the character at `pos`.
static inline void cursor_at(Fixture *f, isize pos) {
    Selection sel;
    Range r = range_new(pos, pos + 1);
    CHECK(selection_from_ranges(&f->check, &r, 1, 0, &sel) == CX_OK);
    CHECK(document_set_selection(f->ed.doc, &sel) == CX_OK);
}

// Loads configuration text as if from a file called test.toml, which
// records its problems in `f->ed.config`. False if it could not be read.
static inline bool load_config(Fixture *f, const char *toml) {
    Err err = {0};
    return editor_load_config_text(&f->ed, S("test.toml"), str_from_cstr(toml), &err) == CX_OK;
}

// True if the message line contains `part`.
static inline bool message_text(Fixture *f, const char *part) {
    bool ok = strstr(f->ed.message, part) != NULL;
    if (!ok) fprintf(stderr, "  message is \"%s\"\n", f->ed.message);
    return ok;
}

// True if a question is up in the dialog and its text contains `part`.
static inline bool asking(Fixture *f, const char *part) {
    Str flat = {0};
    char *text = NULL;
    bool ok;
    arena_reset(&f->check);
    ok = f->ed.dialog.box.shown && rope_to_str(&f->check, f->ed.dialog.box.text, &flat) == CX_OK &&
         str_to_cstr(&f->check, flat, &text) == CX_OK && strstr(text, part) != NULL;
    if (!ok) fprintf(stderr, "  dialog: \"%s\"\n", text ? text : "(none)");
    return ok;
}

// Types a command line and runs it: command(&f, "w") is ":w<enter>".
static inline void command(Fixture *f, const char *line) {
    press(f, ":");
    type(f, line);
    press(f, "enter");
}

#endif
