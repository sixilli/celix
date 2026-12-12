#include "term/encode.h"

#include "core/base64.h"
#include "core/str.h"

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

// Which colour of a style an SGR parameter sets: the number its codes are
// counted from (30 to 39 for the foreground, 40 to 49 for the background).
// The underline's are 58 and 59.
enum { SGR_FG = 30, SGR_BG = 40, SGR_UNDERLINE = 50 };

// Appends the SGR parameters selecting `c` as the colour `base` stands for.
// The underline's colour is written in the form with colons, which a
// terminal that does not know it skips as one parameter.
static Status append_color(StrBuf *out, Color c, unsigned base) {
    if (color_is_default(c)) return strbuf_appendf(out, ";%u", base + 9);
    if (base == SGR_UNDERLINE && color_is_indexed(c)) {
        return strbuf_appendf(out, ";58:5:%u", c & 0xFF);
    }
    if (base == SGR_UNDERLINE) {
        return strbuf_appendf(out, ";58:2::%u:%u:%u", (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
    }
    if (color_is_indexed(c)) {
        unsigned index = c & 0xFF;
        if (index < 8) return strbuf_appendf(out, ";%u", base + index);
        if (index < 16) return strbuf_appendf(out, ";%u", base + 60 + index - 8);
        return strbuf_appendf(out, ";%u;5;%u", base + 8, index);
    }
    return strbuf_appendf(out, ";%u;2;%u;%u;%u", base + 8, (c >> 16) & 0xFF, (c >> 8) & 0xFF,
                          c & 0xFF);
}

// What the terminal is to be showing for `style`: colours the palette of
// `caps` can draw, and a background that the palette cannot tell from the
// base background replaced by reverse video, unless that is already asked
// for. Of several underlines one is kept, the first of curl, double, dashed,
// dotted and line; a terminal without styled underlines gets a plain line
// in the text's colour. An underline's colour goes only with an underline.
static Style effective_style(Style style, const TermCaps *caps) {
    static const u32 UNDERLINE_ORDER[] = {ATTR_UNDERCURL, ATTR_UNDERDOUBLE, ATTR_UNDERDASHED,
                                          ATTR_UNDERDOTTED, ATTR_UNDERLINE};
    const ColorLevel level = caps->colors;
    const u32 underlines = style.attrs & ATTR_UNDERLINES;
    Style out = {term_color_downgrade(style.fg, level), term_color_downgrade(style.bg, level),
                 style.attrs & ~(u32)ATTR_UNDERLINES, COLOR_DEFAULT};
    usize i;
    if (underlines != 0 && !caps->styled_underline) {
        out.attrs |= ATTR_UNDERLINE;
    } else if (underlines != 0) {
        for (i = 0; !(underlines & UNDERLINE_ORDER[i]); i++) continue;
        out.attrs |= UNDERLINE_ORDER[i];
        out.underline = term_color_downgrade(style.underline, level);
    }
    if (level <= COLOR_LEVEL_16 && style.bg != caps->base_background &&
        !color_is_default(style.bg) && out.bg == term_color_downgrade(caps->base_background, level)) {
        out.attrs |= ATTR_REVERSE;
    }
    return out;
}

// Appends the shortest sequence that turns a terminal showing `from` into
// one showing `to`, both as effective_style gives them and different from
// each other. An attribute can only be taken away by a reset, which then
// puts back everything that `to` wants; otherwise only what differs is sent.
static Status append_style_change(StrBuf *out, Style from, Style to) {
    static const struct {
        u32 attr;
        const char *code;
    } ATTRS[] = {
        {ATTR_BOLD, ";1"},          {ATTR_DIM, ";2"},           {ATTR_ITALIC, ";3"},
        {ATTR_UNDERLINE, ";4"},     {ATTR_REVERSE, ";7"},       {ATTR_STRIKE, ";9"},
        {ATTR_UNDERDOUBLE, ";4:2"}, {ATTR_UNDERCURL, ";4:3"},   {ATTR_UNDERDOTTED, ";4:4"},
        {ATTR_UNDERDASHED, ";4:5"},
    };
    const bool reset = (from.attrs & ~to.attrs) != 0;
    const u32 attrs = reset ? to.attrs : to.attrs & ~from.attrs;
    isize first;
    usize i;

    TRY(strbuf_append(out, S(CSI)));
    if (reset) TRY(strbuf_append_byte(out, '0'));
    first = out->len;
    for (i = 0; i < ARRAY_COUNT(ATTRS); i++) {
        if (attrs & ATTRS[i].attr) TRY(strbuf_append(out, str_from_cstr(ATTRS[i].code)));
    }
    if (reset ? !color_is_default(to.fg) : to.fg != from.fg) TRY(append_color(out, to.fg, SGR_FG));
    if (reset ? !color_is_default(to.bg) : to.bg != from.bg) TRY(append_color(out, to.bg, SGR_BG));
    if (reset ? !color_is_default(to.underline) : to.underline != from.underline) {
        TRY(append_color(out, to.underline, SGR_UNDERLINE));
    }
    if (!reset) {
        memmove(out->ptr + first, out->ptr + first + 1, (usize)(out->len - first - 1));
        out->len--;
    }
    return strbuf_append_byte(out, 'm');
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

// True for a cell holding one printable ASCII byte: the only kind whose
// width every terminal agrees on.
static bool cell_is_plain_ascii(const Cell *cell) {
    return cell->width == 1 && cell->len == 1 && cell->text[0] >= 0x20 && cell->text[0] < 0x7F;
}

// Makes the terminal show `raw` (a cell's style), if it does not already.
// `*raw` and `*shown` are the style asked for last and what it came to.
static Status switch_style(StrBuf *out, Style *raw, Style *shown, Style want, const TermCaps *caps) {
    if (!style_eq(want, *raw)) {
        Style effective = effective_style(want, caps);
        if (!style_eq(effective, *shown)) TRY(append_style_change(out, *shown, effective));
        *raw = want;
        *shown = effective;
    }
    return CX_OK;
}

Status term_encode_frame(const Grid *prev, const Grid *next, const TermCaps *caps, StrBuf *out) {
    enum { MAX_REWRITTEN_GAP = 3, MIN_ERASED_CELLS = 4 };
    const Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    bool diff = prev && prev->width == next->width && prev->height == next->height;
    isize start_len = out->len;
    // Where the terminal's cursor is, and the style it is writing in: the
    // style last asked for, and what that came to on this terminal. The
    // cursor starts out unknown.
    i32 cursor_x = -1, cursor_y = -1, x, y;
    Style raw = plain, shown = plain;
    bool changed = false;

    if (caps->sync_output) TRY(strbuf_append(out, S(CSI "?2026h")));
    TRY(strbuf_append(out, S(CSI "0m")));

    for (y = 0; y < next->height; y++) {
        // The blank tail of the row: from `tail_from` on, every cell is a
        // space in one style that a terminal erases to the right of the
        // cursor as it draws it. `tail_last` is the last cell of the tail
        // that differs from what is shown, found when first needed.
        i32 tail_from = next->width, tail_last = -1;
        Style tail_style = plain;

        if (next->width >= MIN_ERASED_CELLS) {
            const Cell *end = grid_cell_const(next, next->width - 1, y);
            tail_style = end->style;
            while (tail_from > 0) {
                const Cell *c = grid_cell_const(next, tail_from - 1, y);
                if (!cell_is_plain_ascii(c) || c->text[0] != ' ' || !style_eq(c->style, tail_style)) break;
                tail_from--;
            }
            tail_style = effective_style(tail_style, caps);
            if (next->width - tail_from < MIN_ERASED_CELLS ||
                (tail_style.attrs & (ATTR_REVERSE | ATTR_UNDERLINES | ATTR_STRIKE))) {
                tail_from = next->width;
            }
        }

        for (x = 0; x < next->width; x++) {
            const Cell *cell = grid_cell_const(next, x, y);
            bool erase = false;
            if (cell->width == 0) continue; // drawn by the wide character to its left
            if (diff && grid_cell_eq(prev, grid_cell_const(prev, x, y), next, cell)) continue;

            if (x >= tail_from) {
                if (tail_last < 0) {
                    tail_last = next->width - 1;
                    while (diff && tail_last > x &&
                           grid_cell_eq(prev, grid_cell_const(prev, tail_last, y), next,
                                        grid_cell_const(next, tail_last, y))) {
                        tail_last--;
                    }
                }
                erase = tail_last - x + 1 >= MIN_ERASED_CELLS;
            }

            if (cursor_y != y || cursor_x != x) {
                const bool same_row = cursor_y == y && cursor_x >= 0;
                const i32 gap_len = same_row ? x - cursor_x : 0;
                bool rewrite = same_row && gap_len <= MAX_REWRITTEN_GAP;
                u8 gap[MAX_REWRITTEN_GAP];
                i32 i;
                for (i = 0; rewrite && i < gap_len; i++) {
                    const Cell *skipped = grid_cell_const(next, cursor_x + i, y);
                    rewrite = cell_is_plain_ascii(skipped) && style_eq(skipped->style, raw);
                    gap[i] = skipped->text[0];
                }
                if (rewrite) {
                    TRY(strbuf_append(out, (Str){gap, gap_len}));
                } else if (same_row) {
                    TRY(strbuf_appendf(out, CSI "%dC", (int)gap_len));
                } else {
                    TRY(strbuf_appendf(out, CSI "%d;%dH", (int)y + 1, (int)x + 1));
                }
            }

            if (erase) {
                TRY(switch_style(out, &raw, &shown, cell->style, caps));
                TRY(strbuf_append(out, S(CSI "K")));
                cursor_y = y;
                cursor_x = x;
                changed = true;
                break;
            }
            TRY(switch_style(out, &raw, &shown, cell->style, caps));
            TRY(strbuf_append(out, grid_cell_text(next, cell)));
            changed = true;

            // Terminals disagree about where the cursor is after writing in
            // the last column, and about the width of anything but plain
            // ASCII; after those the next cell is positioned absolutely.
            cursor_y = y;
            cursor_x = x + cell->width;
            if (cursor_x >= next->width || !cell_is_plain_ascii(cell)) cursor_x = -1;
        }
    }

    if (!changed) {
        out->len = start_len;
        return CX_OK;
    }
    if (!style_eq(shown, plain)) TRY(strbuf_append(out, S(CSI "0m")));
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

Status term_encode_clipboard(bool primary, Str text, StrBuf *out) {
    TRY(strbuf_append(out, primary ? S("\x1B]52;p;") : S("\x1B]52;c;")));
    TRY(base64_encode(text, out));
    return strbuf_append(out, S("\x1B\\"));
}

Status term_encode_enter(const TermCaps *caps, const TermModes *modes, StrBuf *out) {
    TRY(strbuf_append(out, S(CSI "?1049h"  // alternate screen
                             CSI "?25l"    // hide the cursor until the first frame
                             CSI "?7l"     // no automatic wrapping at the right edge
                             CSI "0m" CSI "2J")));
    if (modes->bracketed_paste) TRY(strbuf_append(out, S(CSI "?2004h")));
    if (modes->focus) TRY(strbuf_append(out, S(CSI "?1004h")));
    if (modes->mouse) TRY(term_encode_mouse(true, out));
    if (caps->kitty_keyboard) TRY(term_encode_kitty_keyboard(true, out));
    return CX_OK;
}

Status term_encode_mouse(bool on, StrBuf *out) {
    // Buttons, drags while a button is held, and coordinates in the SGR
    // form, which has no limit on screen size.
    return strbuf_append(out, on ? S(CSI "?1000h" CSI "?1002h" CSI "?1006h")
                                 : S(CSI "?1006l" CSI "?1002l" CSI "?1000l"));
}

Status term_encode_kitty_keyboard(bool on, StrBuf *out) {
    // Push keyboard flags: 1 = tell keys apart that otherwise send the same
    // bytes, 4 = also report the shifted character. Pop them again.
    return strbuf_append(out, on ? S(CSI ">5u") : S(CSI "<u"));
}

Status term_encode_query(StrBuf *out) {
    // DECRQM for synchronised output (mode 2026), the kitty keyboard flags,
    // and primary device attributes.
    return strbuf_append(out, S(CSI "?2026$p" CSI "?u" CSI "c"));
}

Status term_encode_query_background(StrBuf *out) {
    return strbuf_append(out, S("\x1B]11;?\x1B\\"));
}

Status term_encode_leave(const TermCaps *caps, const TermModes *modes, StrBuf *out) {
    if (caps->sync_output) TRY(strbuf_append(out, S(CSI "?2026l")));
    if (caps->kitty_keyboard) TRY(term_encode_kitty_keyboard(false, out));
    if (modes->mouse) TRY(term_encode_mouse(false, out));
    if (modes->focus) TRY(strbuf_append(out, S(CSI "?1004l")));
    if (modes->bracketed_paste) TRY(strbuf_append(out, S(CSI "?2004l")));
    return strbuf_append(out, S(CSI "0m"
                                CSI "0 q"     // the user's own cursor shape
                                CSI "?7h"
                                CSI "?25h"
                                CSI "?1049l"));
}
