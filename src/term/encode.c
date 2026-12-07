#include "term/encode.h"

#define CSI "\x1B["

// ---------------------------------------------------------------------------
// Colour
// ---------------------------------------------------------------------------

// The 16 basic colours as xterm draws them by default. Terminals differ, and
// users retheme them; this is only for finding a nearest match.
static const u8 BASIC_RGB[16][3] = {
    {0, 0, 0},       {205, 0, 0},   {0, 205, 0},   {205, 205, 0},
    {0, 0, 238},     {205, 0, 205}, {0, 205, 205}, {229, 229, 229},
    {127, 127, 127}, {255, 0, 0},   {0, 255, 0},   {255, 255, 0},
    {92, 92, 255},   {255, 0, 255}, {0, 255, 255}, {255, 255, 255},
};

static const u8 CUBE_STEPS[6] = {0, 95, 135, 175, 215, 255};

static void indexed_to_rgb(u8 index, u8 rgb[3]) {
    if (index < 16) {
        memcpy(rgb, BASIC_RGB[index], 3);
    } else if (index < 232) {
        u8 n = (u8)(index - 16);
        rgb[0] = CUBE_STEPS[n / 36];
        rgb[1] = CUBE_STEPS[(n / 6) % 6];
        rgb[2] = CUBE_STEPS[n % 6];
    } else {
        u8 grey = (u8)(8 + (index - 232) * 10);
        rgb[0] = rgb[1] = rgb[2] = grey;
    }
}

static i32 distance(const u8 a[3], const u8 b[3]) {
    i32 dr = a[0] - b[0], dg = a[1] - b[1], db = a[2] - b[2];
    return dr * dr + dg * dg + db * db;
}

// The nearest of palette entries [first, last].
static u8 nearest_indexed(const u8 rgb[3], i32 first, i32 last) {
    i32 best = first, best_distance = INT32_MAX, i;
    for (i = first; i <= last; i++) {
        u8 candidate[3];
        i32 d;
        indexed_to_rgb((u8)i, candidate);
        d = distance(rgb, candidate);
        if (d < best_distance) {
            best_distance = d;
            best = i;
        }
    }
    return (u8)best;
}

Color term_color_downgrade(Color c, ColorLevel level) {
    u8 rgb[3];
    if (color_is_default(c) || level == COLOR_LEVEL_TRUE) return c;
    if (level == COLOR_LEVEL_NONE) return COLOR_DEFAULT;

    if (color_is_indexed(c)) {
        u8 index = (u8)(c & 0xFF);
        if (level == COLOR_LEVEL_256 || index < 16) return c;
        indexed_to_rgb(index, rgb);
    } else {
        rgb[0] = (u8)(c >> 16);
        rgb[1] = (u8)(c >> 8);
        rgb[2] = (u8)c;
    }
    // The basic 16 are left out of the 256-colour search: their actual
    // appearance is up to the user's theme, the rest of the palette is fixed.
    if (level == COLOR_LEVEL_256) return color_indexed(nearest_indexed(rgb, 16, 255));
    return color_indexed(nearest_indexed(rgb, 0, 15));
}

// ---------------------------------------------------------------------------
// Style
// ---------------------------------------------------------------------------

// Appends the SGR parameters selecting `c` as foreground or background.
static Status append_color(StrBuf *out, Color c, bool background) {
    if (color_is_default(c)) return strbuf_append(out, background ? S(";49") : S(";39"));
    if (color_is_indexed(c)) {
        unsigned index = c & 0xFF;
        if (index < 8) return strbuf_appendf(out, ";%u", (background ? 40U : 30U) + index);
        if (index < 16) return strbuf_appendf(out, ";%u", (background ? 100U : 90U) + index - 8);
        return strbuf_appendf(out, ";%u;5;%u", background ? 48U : 38U, index);
    }
    return strbuf_appendf(out, ";%u;2;%u;%u;%u", background ? 48U : 38U, (c >> 16) & 0xFF,
                          (c >> 8) & 0xFF, c & 0xFF);
}

// Appends a sequence that sets exactly `style`, whatever was set before.
static Status append_style(StrBuf *out, Style style, ColorLevel level) {
    static const struct {
        u32 attr;
        const char *code;
    } ATTRS[] = {
        {ATTR_BOLD, ";1"},      {ATTR_DIM, ";2"},     {ATTR_ITALIC, ";3"},
        {ATTR_UNDERLINE, ";4"}, {ATTR_REVERSE, ";7"}, {ATTR_STRIKE, ";9"},
    };
    Color fg = term_color_downgrade(style.fg, level);
    Color bg = term_color_downgrade(style.bg, level);
    usize i;

    // Reset, then add what is wanted. Simpler than tracking which
    // attributes to turn off, and a few bytes at most.
    TRY(strbuf_append(out, S(CSI "0")));
    for (i = 0; i < ARRAY_COUNT(ATTRS); i++) {
        if (style.attrs & ATTRS[i].attr) TRY(strbuf_appendf(out, "%s", ATTRS[i].code));
    }
    if (!color_is_default(fg)) TRY(append_color(out, fg, false));
    if (!color_is_default(bg)) TRY(append_color(out, bg, true));
    return strbuf_append_byte(out, 'm');
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

Status term_encode_frame(const Grid *prev, const Grid *next, const TermCaps *caps, StrBuf *out) {
    const Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0};
    bool diff = prev && prev->width == next->width && prev->height == next->height;
    isize start_len = out->len;
    // Where the terminal's cursor is, and the style it is writing in. The
    // cursor starts out unknown.
    i32 cursor_x = -1, cursor_y = -1, x, y;
    Style current = plain;
    bool changed = false;

    if (caps->sync_output) TRY(strbuf_append(out, S(CSI "?2026h")));
    TRY(strbuf_append(out, S(CSI "0m")));

    for (y = 0; y < next->height; y++) {
        for (x = 0; x < next->width; x++) {
            const Cell *cell = grid_cell_const(next, x, y);
            if (cell->width == 0) continue; // drawn by the wide character to its left
            if (diff && grid_cell_eq(prev, grid_cell_const(prev, x, y), next, cell)) continue;

            if (cursor_y != y || cursor_x != x) {
                if (cursor_y == y && cursor_x >= 0 && cursor_x < x) {
                    TRY(strbuf_appendf(out, CSI "%dC", (int)(x - cursor_x)));
                } else {
                    TRY(strbuf_appendf(out, CSI "%d;%dH", (int)y + 1, (int)x + 1));
                }
            }
            if (!style_eq(cell->style, current)) {
                TRY(append_style(out, cell->style, caps->colors));
                current = cell->style;
            }
            TRY(strbuf_append(out, grid_cell_text(next, cell)));
            changed = true;

            cursor_y = y;
            cursor_x = x + cell->width;
            // After writing in the last column terminals disagree about
            // where the cursor is; treat it as unknown.
            if (cursor_x >= next->width) cursor_x = -1;
        }
    }

    if (!changed) {
        out->len = start_len;
        return CX_OK;
    }
    if (!style_eq(current, plain)) TRY(strbuf_append(out, S(CSI "0m")));
    if (caps->sync_output) TRY(strbuf_append(out, S(CSI "?2026l")));
    return CX_OK;
}

Status term_encode_cursor(i32 x, i32 y, CursorShape shape, bool visible, StrBuf *out) {
    int code = 2; // steady block
    if (!visible) return strbuf_append(out, S(CSI "?25l"));
    switch (shape) {
    case CURSOR_BLOCK: code = 2; break;
    case CURSOR_UNDERLINE: code = 4; break;
    case CURSOR_BAR: code = 6; break;
    }
    return strbuf_appendf(out, CSI "%d;%dH" CSI "%d q" CSI "?25h", (int)y + 1, (int)x + 1, code);
}

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

Status term_encode_background(Color background, StrBuf *out) {
    // OSC 11 sets the colour the terminal itself uses for its background;
    // OSC 111 puts back the one it was configured with. Each ends with ST.
    if (color_is_rgb(background)) {
        return strbuf_appendf(out, "\x1B]11;rgb:%02x/%02x/%02x\x1B\\",
                              (unsigned)((background >> 16) & 0xFF),
                              (unsigned)((background >> 8) & 0xFF), (unsigned)(background & 0xFF));
    }
    return strbuf_append(out, S("\x1B]111\x1B\\"));
}

Status term_encode_enter(const TermCaps *caps, const TermModes *modes, StrBuf *out) {
    TRY(strbuf_append(out, S(CSI "?1049h"  // alternate screen
                             CSI "?25l"    // hide the cursor until the first frame
                             CSI "?7l"     // no automatic wrapping at the right edge
                             CSI "0m" CSI "2J")));
    if (modes->bracketed_paste) TRY(strbuf_append(out, S(CSI "?2004h")));
    if (modes->focus) TRY(strbuf_append(out, S(CSI "?1004h")));
    // Buttons, drags while a button is held, and coordinates in the SGR
    // form, which has no limit on screen size.
    if (modes->mouse) TRY(strbuf_append(out, S(CSI "?1000h" CSI "?1002h" CSI "?1006h")));
    // Push keyboard flags: 1 = tell keys apart that otherwise send the same
    // bytes, 4 = also report the shifted character.
    if (caps->kitty_keyboard) TRY(strbuf_append(out, S(CSI ">5u")));
    return CX_OK;
}

Status term_encode_leave(const TermCaps *caps, const TermModes *modes, StrBuf *out) {
    if (caps->kitty_keyboard) TRY(strbuf_append(out, S(CSI "<u")));
    if (modes->mouse) TRY(strbuf_append(out, S(CSI "?1006l" CSI "?1002l" CSI "?1000l")));
    if (modes->focus) TRY(strbuf_append(out, S(CSI "?1004l")));
    if (modes->bracketed_paste) TRY(strbuf_append(out, S(CSI "?2004l")));
    return strbuf_append(out, S(CSI "0m"
                                CSI "0 q"     // the user's own cursor shape
                                CSI "?7h"
                                CSI "?25h"
                                CSI "?1049l"));
}

Status term_encode_queries(StrBuf *out) {
    return strbuf_append(out, S(CSI "?u"        // kitty keyboard flags
                                CSI "?2026$p"   // is synchronised output supported?
                                CSI "c"));      // device attributes: always answered
}
