// key_probe: shows what the terminal sends for each key, and what celix
// makes of it.
//
// Run it in a real terminal and press keys. Each line shows the raw bytes
// received and the event they were parsed into, in the notation used in
// config.toml. It also asks the terminal what it supports and prints the
// answers. Press q three times in a row to quit.
//
// This is the hands-on check for the input path (raw mode, the event loop,
// the parser), which the automated tests cannot exercise without a
// terminal. Things worth trying, especially on Windows:
//
//   - plain letters, Shift, Ctrl and Alt combinations
//   - Escape alone (should appear after a short pause, as "esc")
//   - arrows, Home/End, PageUp/PageDown, Insert/Delete, F1 to F12, with and
//     without modifiers
//   - Ctrl-C, Ctrl-Z, Ctrl-S (must arrive as keys, not act on the program)
//   - pasting text (should arrive as "paste", not as typing)
//   - mouse clicks, drags and the wheel
//   - switching to another window and back (focus events)
//   - resizing the window
//   - non-ASCII typing: accented letters, an IME, emoji
#include <stdio.h>

#include "base/base.h"
#include "core/input.h"
#include "core/key.h"
#include "core/strbuf.h"
#include "mem/arena.h"
#include "platform/loop.h"
#include "platform/tty.h"
#include "term/encode.h"

// How long a lone ESC waits for the rest of a sequence before it is taken
// to be the Escape key.
#define ESCAPE_WAIT_MS 25

typedef struct Probe {
    Arena perm;
    Arena scratch;
    Loop *loop;
    TtyInput *input;
    InputParser parser;
    u64 last_input_ms;
    int quit_presses;
    bool kitty_keyboard; // pushed on entry, so popped on exit
    Status failure;
} Probe;

// In raw mode the terminal does not turn "\n" into a new line.
#define EOL "\r\n"

static void put(Probe *p, StrBuf *line) {
    Status st = tty_write(strbuf_str(line));
    if (st != CX_OK && p->failure == CX_OK) p->failure = st;
}

static Status describe(const InputEvent *e, StrBuf *out) {
    static const char *const BUTTONS[] = {"none", "left", "middle", "right",
                                          "wheel-up", "wheel-down", "wheel-left", "wheel-right"};
    static const char *const ACTIONS[] = {"press", "release", "drag", "move"};
    isize i;
    switch (e->kind) {
    case INPUT_KEY:
        TRY(strbuf_append(out, S("key    ")));
        return key_format(e->key, out);
    case INPUT_PASTE:
        if (e->paste_end) return strbuf_append(out, S("paste  (end)"));
        return strbuf_appendf(out, "paste  %d bytes", (int)e->text.len);
    case INPUT_MOUSE:
        return strbuf_appendf(out, "mouse  %s %s at column %d, row %d%s%s%s", BUTTONS[e->button],
                              ACTIONS[e->action], (int)e->column, (int)e->row,
                              (e->mods & KEY_MOD_CTRL) ? " +ctrl" : "",
                              (e->mods & KEY_MOD_ALT) ? " +alt" : "",
                              (e->mods & KEY_MOD_SHIFT) ? " +shift" : "");
    case INPUT_FOCUS_IN: return strbuf_append(out, S("focus  in"));
    case INPUT_FOCUS_OUT: return strbuf_append(out, S("focus  out"));
    case INPUT_REPLY:
        TRY(strbuf_appendf(out, "reply  %s%c  ", e->reply_private ? "?" : "", e->reply_final));
        for (i = 1; i < e->text.len; i++) TRY(strbuf_append_byte(out, e->text.ptr[i]));
        return CX_OK;
    case INPUT_UNKNOWN: return strbuf_append(out, S("unknown sequence"));
    }
    return CX_OK;
}

// Appends `bytes` in a form that shows exactly what arrived.
static Status hex(Str bytes, StrBuf *out) {
    isize i;
    for (i = 0; i < bytes.len && i < 24; i++) {
        u8 b = bytes.ptr[i];
        if (b == 0x1B) {
            TRY(strbuf_append(out, S("ESC ")));
        } else if (b > 0x20 && b < 0x7F) {
            TRY(strbuf_appendf(out, "%c ", b));
        } else {
            TRY(strbuf_appendf(out, "%02X ", b));
        }
    }
    if (bytes.len > 24) TRY(strbuf_append(out, S("...")));
    return CX_OK;
}

static void report(Probe *p, const InputEvent *e) {
    StrBuf line;
    Status st;
    arena_reset(&p->scratch);
    strbuf_init(&line, &p->scratch);
    st = strbuf_append(&line, S("    -> "));
    if (st == CX_OK) st = describe(e, &line);
    if (st == CX_OK) st = strbuf_append(&line, S(EOL));
    if (st == CX_OK) put(p, &line);

    if (e->kind == INPUT_KEY && key_eq(e->key, key_new('q', 0))) {
        if (++p->quit_presses == 3) loop_stop(p->loop);
    } else {
        p->quit_presses = 0;
    }
}

static void on_input(void *user, Str bytes) {
    Probe *p = user;
    InputEvent e;
    StrBuf line;
    Str rest = bytes;

    arena_reset(&p->scratch);
    strbuf_init(&line, &p->scratch);
    if (strbuf_appendf(&line, "%3d bytes: ", (int)bytes.len) == CX_OK && hex(bytes, &line) == CX_OK &&
        strbuf_append(&line, S(EOL)) == CX_OK) {
        put(p, &line);
    }
    while (input_parser_next(&p->parser, &rest, &e)) report(p, &e);
    p->last_input_ms = loop_now_ms(p->loop);
}

// Runs every few milliseconds: a lone ESC that has waited long enough is
// the Escape key.
static void on_tick(void *user) {
    Probe *p = user;
    InputEvent e;
    if (!input_parser_has_pending(&p->parser)) return;
    if (loop_now_ms(p->loop) - p->last_input_ms < ESCAPE_WAIT_MS) return;
    while (input_parser_flush(&p->parser, &e)) report(p, &e);
}

static void on_end(void *user) {
    Probe *p = user;
    loop_stop(p->loop);
}

static void on_resize(void *user) {
    Probe *p = user;
    TtySize size;
    StrBuf line;
    arena_reset(&p->scratch);
    strbuf_init(&line, &p->scratch);
    if (tty_size(&size) == CX_OK &&
        strbuf_appendf(&line, "resize to %d columns, %d rows" EOL, (int)size.columns,
                       (int)size.rows) == CX_OK) {
        put(p, &line);
    }
}

// Reporting modes on, queries out. Not the alternate screen: the output
// should stay in the scroll-back to be read and copied.
static Status start_reporting(Probe *p, bool on) {
    StrBuf seq;
    arena_reset(&p->scratch);
    strbuf_init(&seq, &p->scratch);
    if (on) {
        TRY(strbuf_append(&seq, S("\x1B[?2004h"      // bracketed paste
                                  "\x1B[?1004h"      // focus
                                  "\x1B[?1000h\x1B[?1002h\x1B[?1006h" // mouse
                                  "\x1B[>5u")));     // kitty keyboard, where understood
        TRY(strbuf_append(&seq, S("\x1B[?u"          // kitty keyboard flags
                                  "\x1B[?2026$p"     // is synchronised output supported?
                                  "\x1B[c")));       // device attributes: always answered
    } else {
        TRY(strbuf_append(&seq, S("\x1B[<u"
                                  "\x1B[?1006l\x1B[?1002l\x1B[?1000l"
                                  "\x1B[?1004l"
                                  "\x1B[?2004l")));
    }
    return tty_write(strbuf_str(&seq));
}

int main(void) {
    static Probe probe;
    Probe *p = &probe;
    TtyState tty = {0};
    LoopTimer *tick = NULL;
    TtySize size = {0};
    Err err = {0};
    Status st;

    if (arena_init(&p->perm, MB(16)) != CX_OK || arena_init(&p->scratch, MB(16)) != CX_OK) {
        fprintf(stderr, "key_probe: out of memory\n");
        return 1;
    }
    input_parser_init(&p->parser);

    st = tty_raw_enter(&tty, &err);
    if (st != CX_OK) {
        fprintf(stderr, "key_probe: %s\n", err.msg);
        return 1;
    }
    // From here on, every way out must go through `done` to put the
    // terminal back.
    st = loop_create(&p->perm, &p->loop, &err);
    if (st == CX_OK) {
        st = tty_input_start(p->loop, &p->perm, on_input, on_resize, on_end, p, &p->input, &err);
    }
    if (st == CX_OK) st = loop_timer_start(p->loop, 5, 5, on_tick, p, &tick, &err);
    if (st == CX_OK) {
        StrBuf line;
        strbuf_init(&line, &p->scratch);
        if (tty_size(&size) != CX_OK) size = (TtySize){0}; // shown if known; not needed otherwise
        st = strbuf_appendf(&line,
                            "key_probe: press keys to see what arrives. Press q three times to quit." EOL
                            "terminal size: %d columns, %d rows" EOL,
                            (int)size.columns, (int)size.rows);
        if (st == CX_OK) st = tty_write(strbuf_str(&line));
    }
    if (st == CX_OK) st = start_reporting(p, true);
    if (st == CX_OK) st = loop_run(p->loop);

    // Turn reporting off whether or not it was fully turned on; the
    // sequences are harmless if it was not.
    {
        Status off = start_reporting(p, false);
        if (st == CX_OK) st = off;
    }
    if (p->input) tty_input_stop(p->input);
    if (p->loop) loop_destroy(p->loop);
    tty_raw_leave(&tty);

    if (st == CX_OK) st = p->failure;
    if (st != CX_OK) {
        fprintf(stderr, "key_probe: %s%s%s\n", err.msg, err.msg[0] ? ": " : "", status_name(st));
        return 1;
    }
    return 0;
}
