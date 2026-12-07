#include "term/screen.h"

#include "platform/tty.h"

// True if `haystack` contains `needle`.
static bool contains(Str haystack, Str needle) {
    isize i;
    if (needle.len == 0) return true;
    for (i = 0; i + needle.len <= haystack.len; i++) {
        if (memcmp(haystack.ptr + i, needle.ptr, (usize)needle.len) == 0) return true;
    }
    return false;
}

TermCaps term_caps_from_environment(Str colorterm, Str term, bool windows_terminal) {
    TermCaps caps = {COLOR_LEVEL_256, false, false};
    // COLORTERM is the convention terminals use to announce 24-bit colour.
    // Windows Terminal does not set it but has always supported it.
    if (windows_terminal || contains(colorterm, S("truecolor")) || contains(colorterm, S("24bit")) ||
        contains(term, S("direct"))) {
        caps.colors = COLOR_LEVEL_TRUE;
    } else if (str_eq(term, S("dumb"))) {
        caps.colors = COLOR_LEVEL_NONE;
    } else if (term.len > 0 && !contains(term, S("256"))) {
        // A named terminal type that does not claim 256 colours.
        caps.colors = COLOR_LEVEL_16;
    }
    return caps;
}

Status screen_init(Screen *s, TermCaps caps, TermModes modes, bool dry_run) {
    Status st;
    *s = (Screen){0};
    s->caps = caps;
    s->modes = modes;
    s->dry_run = dry_run;
    st = arena_init(&s->grids, MB(256));
    if (st == CX_OK) st = arena_init(&s->out, MB(64));
    if (st != CX_OK) screen_destroy(s);
    return st;
}

void screen_destroy(Screen *s) {
    arena_destroy(&s->grids);
    arena_destroy(&s->out);
    *s = (Screen){0};
}

Status screen_resize(Screen *s, i32 width, i32 height) {
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    arena_reset(&s->grids);
    s->shown_valid = false;
    s->width = 0;
    s->height = 0;
    TRY(grid_init(&s->frames[0], &s->grids, width, height));
    TRY(grid_init(&s->frames[1], &s->grids, width, height));
    s->width = width;
    s->height = height;
    s->drawing = 0;
    return CX_OK;
}

static Status send(Screen *s, const StrBuf *bytes) {
    s->bytes_last_frame = bytes->len;
    if (s->dry_run || bytes->len == 0) return CX_OK;
    return tty_write(strbuf_str(bytes));
}

// Everything that undoes what has been done to the terminal so far.
static Status encode_leave(const Screen *s, StrBuf *out) {
    if (s->background_touched) TRY(term_encode_background(COLOR_DEFAULT, out));
    return term_encode_leave(&s->caps, &s->modes, out);
}

// Leaves that with the platform, to be sent if the program dies.
static Status register_exit(Screen *s) {
    StrBuf out;
    if (s->dry_run) return CX_OK;
    arena_reset(&s->out);
    strbuf_init(&out, &s->out);
    TRY(encode_leave(s, &out));
    return tty_set_exit_sequence(strbuf_str(&out));
}

void screen_set_background(Screen *s, Color background) {
    s->background = color_is_rgb(background) ? background : COLOR_DEFAULT;
}

Status screen_enter(Screen *s) {
    StrBuf out;
    arena_reset(&s->out);
    strbuf_init(&out, &s->out);
    TRY(term_encode_enter(&s->caps, &s->modes, &out));
    TRY(send(s, &out));
    s->entered = true;
    s->shown_valid = false;

    // Should the program die from here on, the terminal is to be sent the
    // matching leave sequence before its settings are put back.
    return register_exit(s);
}

void screen_leave(Screen *s) {
    StrBuf out;
    Status st;
    if (!s->entered) return;
    s->entered = false;
    arena_reset(&s->out);
    strbuf_init(&out, &s->out);
    // On the way out there is nobody to report a failure to, and the
    // terminal's settings are restored separately.
    st = encode_leave(s, &out);
    if (st == CX_OK) st = send(s, &out);
    s->background_touched = false;
    s->background_sent = COLOR_DEFAULT;
    // Left in the ordinary way: there is nothing for a crash to undo now.
    if (st == CX_OK && !s->dry_run) st = tty_set_exit_sequence((Str){0});
    (void)st;
}

Grid *screen_grid(Screen *s) {
    return &s->frames[s->drawing];
}

Status screen_present(Screen *s, i32 cursor_x, i32 cursor_y, CursorShape shape,
                      bool cursor_visible) {
    const Grid *next = &s->frames[s->drawing];
    const Grid *shown = s->shown_valid ? &s->frames[1 - s->drawing] : NULL;
    StrBuf out;
    bool background_changed = false;

    // A change of the terminal's own background goes out with the frame
    // that needs it. A terminal with no colour is left alone. The first
    // time, what a crash must undo grows by one thing.
    if (s->background != s->background_sent && s->caps.colors != COLOR_LEVEL_NONE && s->entered) {
        if (!s->background_touched) {
            s->background_touched = true;
            TRY(register_exit(s));
        }
        background_changed = true;
    }

    arena_reset(&s->out);
    strbuf_init(&out, &s->out);
    if (background_changed) {
        TRY(term_encode_background(s->background, &out));
        s->background_sent = s->background;
    }
    // Hide the cursor while the frame is drawn, so that it is not seen
    // jumping about, then put it where it belongs.
    TRY(strbuf_append(&out, S("\x1B[?25l")));
    TRY(term_encode_frame(shown, next, &s->caps, &out));
    TRY(term_encode_cursor(cursor_x, cursor_y, shape, cursor_visible, &out));
    TRY(send(s, &out));

    // What was drawn is now what is shown. The other grid becomes the one
    // to draw into; its overflow text is from two frames ago and is
    // discarded when the caller clears or fills it.
    s->drawing = 1 - s->drawing;
    s->shown_valid = true;
    return CX_OK;
}
