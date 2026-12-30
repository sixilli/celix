#include "term/screen.h"

#include "core/color.h"
#include "core/input.h"
#include "core/str.h"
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
    static const char *const TRUE_COLOR_NAMES[] = {"kitty",  "alacritty", "foot", "wezterm",
                                                   "ghostty", "rio",       "contour"};
    TermCaps caps = {COLOR_LEVEL_256, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
    usize i;
    bool named_true = false;
    for (i = 0; i < ARRAY_COUNT(TRUE_COLOR_NAMES); i++) {
        if (contains(term, str_from_cstr(TRUE_COLOR_NAMES[i]))) named_true = true;
    }
    // The terminals named draw styled and coloured underlines and support
    // synchronised output (mode 2026) too, and so does Windows Terminal
    // (from 1.19).
    caps.styled_underline = named_true || windows_terminal;
    caps.sync_output = named_true || windows_terminal;
    // COLORTERM is the convention terminals use to announce 24-bit colour.
    // Windows Terminal does not set it but has always supported it. The
    // named terminals are the ones that draw 24-bit colour but, over SSH,
    // arrive without COLORTERM.
    if (windows_terminal || named_true || contains(colorterm, S("truecolor")) ||
        contains(colorterm, S("24bit")) || contains(term, S("direct"))) {
        caps.colors = COLOR_LEVEL_TRUE;
    } else if (str_eq(term, S("dumb"))) {
        caps.colors = COLOR_LEVEL_NONE;
    } else if (str_eq(term, S("linux")) || str_eq(term, S("vt100")) || str_eq(term, S("ansi"))) {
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
    s->cursor_shown_valid = false;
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
    s->caps.base_background = background;
}

void screen_set_color_level(Screen *s, ColorLevel level) {
    if (s->caps.colors == level) return;
    s->caps.colors = level;
    s->shown_valid = false;
}

Status screen_set_mouse(Screen *s, bool on) {
    StrBuf out;
    if (s->modes.mouse == on) return CX_OK;
    s->modes.mouse = on;
    if (!s->entered) return CX_OK;
    TRY(register_exit(s));
    arena_reset(&s->out);
    strbuf_init(&out, &s->out);
    TRY(term_encode_mouse(on, &out));
    return send(s, &out);
}

Status screen_enter(Screen *s) {
    StrBuf out;
    arena_reset(&s->out);
    strbuf_init(&out, &s->out);
    TRY(term_encode_enter(&s->caps, &s->modes, &out));
    if (s->caps.colors != COLOR_LEVEL_NONE) TRY(term_encode_query_background(&out));
    TRY(send(s, &out));
    s->entered = true;
    s->shown_valid = false;
    s->cursor_shown_valid = false;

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

Status screen_query(Screen *s) {
    StrBuf out;
    arena_reset(&s->out);
    strbuf_init(&out, &s->out);
    TRY(term_encode_query(&out));
    return send(s, &out);
}

Status screen_take_reply(Screen *s, const InputEvent *reply, bool *out_stale) {
    StrBuf out;
    Color reported;
    *out_stale = false;
    if (reply->reply_final == ']') {
        if (reply->reply_param[0] == 11 && color_parse_xterm(reply->text, &reported) == CX_OK) {
            s->caps.reported_background = reported;
        }
        return CX_OK;
    }
    if (!reply->reply_private) return CX_OK;
    switch (reply->reply_final) {
    case 'y':
        // A mode report (DECRPM): 1 set, 2 reset, 3 always set; 0 is a mode
        // the terminal does not know, 4 one it can never set.
        if (reply->reply_param[0] != 2026) return CX_OK;
        if (reply->reply_param[1] >= 1 && reply->reply_param[1] <= 3) {
            if (s->caps.sync_output) return CX_OK;
            s->caps.sync_output = true;
            return s->entered ? register_exit(s) : CX_OK;
        }
        if ((reply->reply_param[1] == 0 || reply->reply_param[1] == 4) && s->caps.sync_output) {
            s->caps.sync_output = false;
            return s->entered ? register_exit(s) : CX_OK;
        }
        return CX_OK;
    case 'u':
        if (s->caps.kitty_keyboard) return CX_OK;
        s->caps.kitty_keyboard = true;
        // Every terminal known to have the kitty keyboard protocol draws
        // styled underlines; what is on screen was sent without them.
        if (!s->caps.styled_underline) {
            *out_stale = s->shown_valid;
            s->shown_valid = false;
        }
        s->caps.styled_underline = true;
        if (!s->entered) return CX_OK;
        // What undoes it is in place before it is done: popping flags that
        // were never pushed does nothing.
        TRY(register_exit(s));
        arena_reset(&s->out);
        strbuf_init(&out, &s->out);
        TRY(term_encode_kitty_keyboard(true, &out));
        return send(s, &out);
    default: return CX_OK;
    }
}

Grid *screen_grid(Screen *s) {
    return &s->frames[s->drawing];
}

Status screen_present(Screen *s, i32 cursor_x, i32 cursor_y, CursorShape shape,
                      bool cursor_visible) {
    const Grid *next = &s->frames[s->drawing];
    bool entering = !s->entered;
    const Grid *shown = !entering && s->shown_valid ? &s->frames[1 - s->drawing] : NULL;
    TermCaps frame_caps = s->caps;
    StrBuf out;
    bool background_changed = false, was_touched = s->background_touched, frame_drawn;
    isize hide_start = 0, frame_start;
    Status st;

    if (entering) {
        s->shown_valid = false;
        s->cursor_shown_valid = false;
    }

    // A change of the terminal's own background goes out with the frame
    // that needs it. A terminal with no colour is left alone. The first
    // time, or when entering the screen, what a crash must undo is put in
    // place before anything is written.
    if (s->background != s->background_sent && s->caps.colors != COLOR_LEVEL_NONE) {
        s->background_touched = true;
        background_changed = true;
    }
    if (entering || (background_changed && !was_touched)) {
        s->entered = true;
        st = register_exit(s);
        if (st != CX_OK) {
            if (entering) s->entered = false;
            s->background_touched = was_touched;
            return st;
        }
    }

    arena_reset(&s->out);
    strbuf_init(&out, &s->out);
    if (entering && s->caps.sync_output) TRY(strbuf_append(&out, S("\x1B[?2026h")));
    if (entering) {
        TRY(term_encode_enter(&s->caps, &s->modes, &out));
        // Asked before setting the theme's background so the terminal
        // reports its own colour.
        if (s->caps.colors != COLOR_LEVEL_NONE) TRY(term_encode_query_background(&out));
    }
    if (background_changed) {
        TRY(term_encode_background(s->background, &out));
        s->background_sent = s->background;
    }
    // Hide the cursor while the frame is drawn, so that it is not seen
    // jumping about, then put it where it belongs. Entering already hid it.
    // A frame that draws nothing leaves the cursor alone, and so does a
    // cursor that is where it was.
    if (!entering) {
        hide_start = out.len;
        TRY(strbuf_append(&out, S("\x1B[?25l")));
    }
    if (entering) frame_caps.sync_output = false;
    frame_start = out.len;
    TRY(term_encode_frame(shown, next, &frame_caps, &out));
    frame_drawn = out.len > frame_start;
    if (!frame_drawn && !entering) out.len = hide_start;
    if (entering || frame_drawn || !s->cursor_shown_valid || cursor_x != s->cursor_shown_x ||
        cursor_y != s->cursor_shown_y || shape != s->cursor_shown_shape ||
        cursor_visible != s->cursor_shown_visible) {
        TRY(term_encode_cursor(cursor_x, cursor_y, shape, cursor_visible, &out));
    }
    if (entering && s->caps.sync_output) TRY(strbuf_append(&out, S("\x1B[?2026l")));
    TRY(send(s, &out));
    s->cursor_shown_valid = true;
    s->cursor_shown_x = cursor_x;
    s->cursor_shown_y = cursor_y;
    s->cursor_shown_shape = shape;
    s->cursor_shown_visible = cursor_visible;

    // What was drawn is now what is shown. The other grid becomes the one
    // to draw into; its overflow text is from two frames ago and is
    // discarded when the caller clears or fills it.
    s->drawing = 1 - s->drawing;
    s->shown_valid = true;
    return CX_OK;
}
