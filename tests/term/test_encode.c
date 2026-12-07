#include "term/encode.h"

#include "core/grapheme.h"
#include "term/screen.h"

#include "test.h"

#define ESC_BYTE 0x1B
#define CJK "\xE6\x97\xA5"
#define E_ACUTE "e\xCC\x81"
#define FLAG "\xF0\x9F\x87\xAB\xF0\x9F\x87\xB7"
#define MAN "\xF0\x9F\x91\xA8"
#define ZWJ "\xE2\x80\x8D"
#define FAMILY4 MAN ZWJ MAN ZWJ MAN ZWJ MAN // 25 bytes: does not fit in a cell

// ---------------------------------------------------------------------------
// A terminal emulator, just large enough to interpret what the encoder
// emits. It keeps a grid, a cursor and the current style. Anything it does
// not expect to see sets `bad`, so the encoder cannot quietly start emitting
// something untested.
// ---------------------------------------------------------------------------

typedef struct Emu {
    Grid grid;
    i32 x, y;
    Style style;
    bool cursor_known;
    int bad;
    int sync_depth;
    int sync_frames;
} Emu;

// Applies SGR parameters to the emulator's style.
static void emu_sgr(Emu *e, const i32 *p, i32 n) {
    i32 i;
    if (n == 0) e->style = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
    for (i = 0; i < n; i++) {
        i32 v = p[i];
        if (v == 0) {
            e->style = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
        } else if (v == 1) {
            e->style.attrs |= ATTR_BOLD;
        } else if (v == 2) {
            e->style.attrs |= ATTR_DIM;
        } else if (v == 3) {
            e->style.attrs |= ATTR_ITALIC;
        } else if (v == 4) {
            e->style.attrs |= ATTR_UNDERLINE;
        } else if (v == 7) {
            e->style.attrs |= ATTR_REVERSE;
        } else if (v == 9) {
            e->style.attrs |= ATTR_STRIKE;
        } else if (v >= 30 && v <= 37) {
            e->style.fg = color_indexed((u8)(v - 30));
        } else if (v >= 90 && v <= 97) {
            e->style.fg = color_indexed((u8)(v - 90 + 8));
        } else if (v >= 40 && v <= 47) {
            e->style.bg = color_indexed((u8)(v - 40));
        } else if (v >= 100 && v <= 107) {
            e->style.bg = color_indexed((u8)(v - 100 + 8));
        } else if (v == 39) {
            e->style.fg = COLOR_DEFAULT;
        } else if (v == 49) {
            e->style.bg = COLOR_DEFAULT;
        } else if ((v == 38 || v == 48) && i + 2 < n && p[i + 1] == 5) {
            Color c = color_indexed((u8)p[i + 2]);
            if (v == 38) e->style.fg = c; else e->style.bg = c;
            i += 2;
        } else if ((v == 38 || v == 48) && i + 4 < n && p[i + 1] == 2) {
            Color c = color_rgb((u8)p[i + 2], (u8)p[i + 3], (u8)p[i + 4]);
            if (v == 38) e->style.fg = c; else e->style.bg = c;
            i += 4;
        } else {
            e->bad = 1; // an SGR code the encoder is not supposed to use
        }
    }
}

static void emu_feed(Emu *e, Str bytes) {
    isize i = 0;
    while (i < bytes.len && !e->bad) {
        if (bytes.ptr[i] == ESC_BYTE) {
            i32 params[16] = {0};
            i32 count = 0;
            bool private_marker = false, any = false;
            u8 final;
            if (i + 1 >= bytes.len || bytes.ptr[i + 1] != '[') {
                e->bad = 2;
                return;
            }
            i += 2;
            if (i < bytes.len && bytes.ptr[i] == '?') {
                private_marker = true;
                i++;
            }
            for (; i < bytes.len; i++) {
                u8 b = bytes.ptr[i];
                if (b >= '0' && b <= '9') {
                    if (count < 16) params[count] = params[count] * 10 + (b - '0');
                    any = true;
                } else if (b == ';') {
                    if (count < 15) count++;
                    any = true;
                } else {
                    break;
                }
            }
            if (any) count++;
            if (i >= bytes.len) {
                e->bad = 3;
                return;
            }
            final = bytes.ptr[i++];
            if (private_marker) {
                // Only synchronised output is expected inside a frame.
                if (params[0] != 2026 || (final != 'h' && final != 'l')) {
                    e->bad = 4;
                } else if (final == 'h') {
                    e->sync_depth++;
                } else {
                    e->sync_depth--;
                    e->sync_frames++;
                }
            } else if (final == 'H') {
                e->y = (count > 0 ? params[0] : 1) - 1;
                e->x = (count > 1 ? params[1] : 1) - 1;
                e->cursor_known = true;
                if (e->x < 0 || e->y < 0 || e->x >= e->grid.width || e->y >= e->grid.height) e->bad = 5;
            } else if (final == 'C') {
                if (!e->cursor_known) e->bad = 6; // relative move from an unknown place
                e->x += count > 0 && params[0] > 0 ? params[0] : 1;
                if (e->x >= e->grid.width) e->bad = 7;
            } else if (final == 'm') {
                emu_sgr(e, params, count);
            } else {
                e->bad = 8;
            }
        } else {
            // A run of text up to the next escape, one cluster per cell.
            isize end = i;
            Str run;
            isize at = 0;
            while (end < bytes.len && bytes.ptr[end] != ESC_BYTE) end++;
            run = (Str){bytes.ptr + i, end - i};
            while (at < run.len && !e->bad) {
                isize next = grapheme_next(run, at);
                Str cluster = {run.ptr + at, next - at};
                i32 width = grapheme_width(cluster);
                // Writing with the cursor's position unknown, or past the
                // right edge, would depend on how the terminal wraps.
                if (!e->cursor_known || width < 1 || e->x + width > e->grid.width) {
                    e->bad = 9;
                    break;
                }
                if (grid_put_cluster(&e->grid, e->x, e->y, cluster, width, e->style) != CX_OK) e->bad = 10;
                e->x += width;
                // At the right edge terminals differ on where the cursor is.
                if (e->x >= e->grid.width) e->cursor_known = false;
                at = next;
            }
            i = end;
        }
    }
}

// ---------------------------------------------------------------------------
// Test content
// ---------------------------------------------------------------------------

static const char *const CLUSTERS[] = {"a", "b", "Z", "#", " ", " ", CJK, E_ACUTE, FLAG, FAMILY4, "0", "~"};

static Style palette(u64 n) {
    switch (n % 6) {
    case 0: return (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
    case 1: return (Style){color_rgb(255, 128, 0), COLOR_DEFAULT, ATTR_BOLD};
    case 2: return (Style){color_indexed(4), color_indexed(15), 0};
    case 3: return (Style){COLOR_DEFAULT, color_rgb(10, 20, 30), ATTR_ITALIC | ATTR_UNDERLINE};
    case 4: return (Style){color_indexed(201), color_indexed(52), ATTR_REVERSE | ATTR_DIM};
    default: return (Style){color_indexed(9), COLOR_DEFAULT, ATTR_STRIKE};
    }
}

// Draws `ops` random clusters into `g`. The same seed always draws the same
// things in the same order, so two grids can share a history.
static Status scribble(Grid *g, u64 seed, int ops) {
    int i;
    for (i = 0; i < ops; i++) {
        const char *text = CLUSTERS[test_rand(&seed) % ARRAY_COUNT(CLUSTERS)];
        Str cluster = {(const u8 *)text, (isize)strlen(text)};
        i32 x = (i32)(test_rand(&seed) % (u64)g->width);
        i32 y = (i32)(test_rand(&seed) % (u64)g->height);
        Style style = palette(test_rand(&seed));
        if (test_rand(&seed) % 9 == 0) {
            grid_fill(g, x, y, (i32)(test_rand(&seed) % 7), (i32)(test_rand(&seed) % 3), style);
        } else {
            TRY(grid_put_cluster(g, x, y, cluster, grapheme_width(cluster), style));
        }
    }
    return CX_OK;
}

static bool grids_equal(const Grid *a, const Grid *b) {
    i32 x, y;
    if (a->width != b->width || a->height != b->height) return false;
    for (y = 0; y < a->height; y++) {
        for (x = 0; x < a->width; x++) {
            const Cell *ca = grid_cell_const(a, x, y), *cb = grid_cell_const(b, x, y);
            // A continuation cell's style is never shown; compare the rest.
            if (ca->width == 0 && cb->width == 0) continue;
            if (!grid_cell_eq(a, ca, b, cb)) return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

static void test_encode_frames(Arena *a) {
    const TermCaps caps = {COLOR_LEVEL_TRUE, false, false};
    const TermCaps caps_sync = {COLOR_LEVEL_TRUE, true, false};
    u64 seed = 31337;
    int round, bad = 0;

    for (round = 0; round < 300 && !bad; round++) {
        ArenaMark mark = arena_mark(a);
        i32 width = 2 + (i32)(test_rand(&seed) % 40), height = 1 + (i32)(test_rand(&seed) % 12);
        u64 content = test_rand(&seed);
        int base_ops = (int)(test_rand(&seed) % 200), extra = (int)(test_rand(&seed) % 30);
        Grid prev, next;
        Emu emu = {0};
        StrBuf out;
        Status st;

        strbuf_init(&out, a);
        st = grid_init(&prev, a, width, height);
        if (st == CX_OK) st = grid_init(&next, a, width, height);
        if (st == CX_OK) st = grid_init(&emu.grid, a, width, height);
        if (st == CX_OK) st = scribble(&prev, content, base_ops);
        if (st == CX_OK) st = scribble(&next, content, base_ops + extra);
        if (st != CX_OK) {
            bad = 100;
            break;
        }

        // A full redraw onto a blank screen shows `prev`.
        if (term_encode_frame(NULL, &prev, &caps, &out) != CX_OK) bad = 101;
        emu_feed(&emu, strbuf_str(&out));
        if (!bad && emu.bad) bad = emu.bad;
        if (!bad && !grids_equal(&emu.grid, &prev)) bad = 102;

        // The difference then turns that screen into `next`.
        strbuf_clear(&out);
        emu.cursor_known = false;
        if (!bad && term_encode_frame(&prev, &next, &caps_sync, &out) != CX_OK) bad = 103;
        emu_feed(&emu, strbuf_str(&out));
        if (!bad && emu.bad) bad = emu.bad;
        if (!bad && !grids_equal(&emu.grid, &next)) bad = 104;
        // Every frame that sends anything is wrapped in one sync bracket.
        if (!bad && emu.sync_depth != 0) bad = 105;
        if (!bad && (out.len > 0) != (emu.sync_frames == 1)) bad = 106;
        // The style is back to plain afterwards.
        if (!bad && out.len > 0 && !style_eq(emu.style, (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0})) bad = 107;

        // A frame identical to the screen sends nothing at all.
        strbuf_clear(&out);
        if (!bad && term_encode_frame(&next, &next, &caps_sync, &out) != CX_OK) bad = 108;
        if (!bad && out.len != 0) bad = 109;

        arena_rewind(mark);
    }
    if (bad) fprintf(stderr, "encode frames: failure %d in round %d\n", bad, round);
    CHECK(!bad);
}

static void test_encode_small_change(Arena *a) {
    const TermCaps caps = {COLOR_LEVEL_TRUE, false, false};
    Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0};
    Grid prev, next, other;
    StrBuf out;

    strbuf_init(&out, a);
    CHECK(grid_init(&prev, a, 80, 24) == CX_OK);
    CHECK(grid_init(&next, a, 80, 24) == CX_OK);
    CHECK(grid_put_text(&prev, 0, 5, S("hello world"), plain, NULL) == CX_OK);
    CHECK(grid_put_text(&next, 0, 5, S("hello World"), plain, NULL) == CX_OK);

    // One changed cell costs a cursor move and a character, not a screen.
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[6;7HW")));

    // Two changes close together on a row: the second move is relative.
    strbuf_clear(&out);
    CHECK(grid_put_text(&next, 9, 5, S("L"), plain, NULL) == CX_OK);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[6;7HW\x1B[2CL")));

    // Adjacent changed cells are written as one run, with one style change.
    strbuf_clear(&out);
    CHECK(grid_put_text(&next, 0, 0, S("abc"), (Style){color_indexed(1), COLOR_DEFAULT, ATTR_BOLD},
                        NULL) == CX_OK);
    CHECK(grid_put_text(&prev, 0, 5, S("hello WorLd"), plain, NULL) == CX_OK);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[0;1;31mabc\x1B[0m")));

    // A previous frame of another size cannot be diffed against: full redraw.
    strbuf_clear(&out);
    CHECK(grid_init(&other, a, 79, 24) == CX_OK);
    CHECK(term_encode_frame(&other, &next, &caps, &out) == CX_OK);
    CHECK(out.len > (isize)80 * 24);
}

static void test_encode_colors(Arena *a) {
    Style style = {color_rgb(255, 0, 0), color_rgb(0, 0, 255), 0};
    Grid g;
    StrBuf out;
    TermCaps caps = {COLOR_LEVEL_TRUE, false, false};

    // Downgrading on its own.
    CHECK(term_color_downgrade(COLOR_DEFAULT, COLOR_LEVEL_16) == COLOR_DEFAULT);
    CHECK(term_color_downgrade(color_rgb(1, 2, 3), COLOR_LEVEL_TRUE) == color_rgb(1, 2, 3));
    CHECK(term_color_downgrade(color_rgb(1, 2, 3), COLOR_LEVEL_NONE) == COLOR_DEFAULT);
    CHECK(term_color_downgrade(color_indexed(3), COLOR_LEVEL_NONE) == COLOR_DEFAULT);
    CHECK(term_color_downgrade(color_rgb(255, 0, 0), COLOR_LEVEL_256) == color_indexed(196));
    CHECK(term_color_downgrade(color_rgb(0, 0, 0), COLOR_LEVEL_256) == color_indexed(16));
    CHECK(term_color_downgrade(color_rgb(255, 255, 255), COLOR_LEVEL_256) == color_indexed(231));
    CHECK(term_color_downgrade(color_rgb(128, 128, 128), COLOR_LEVEL_256) == color_indexed(244));
    CHECK(term_color_downgrade(color_rgb(255, 0, 0), COLOR_LEVEL_16) == color_indexed(9));
    CHECK(term_color_downgrade(color_rgb(0, 0, 0), COLOR_LEVEL_16) == color_indexed(0));
    CHECK(term_color_downgrade(color_indexed(196), COLOR_LEVEL_16) == color_indexed(9));
    CHECK(term_color_downgrade(color_indexed(196), COLOR_LEVEL_256) == color_indexed(196));
    CHECK(term_color_downgrade(color_indexed(5), COLOR_LEVEL_16) == color_indexed(5));

    // And as emitted, at each level.
    strbuf_init(&out, a);
    CHECK(grid_init(&g, a, 1, 1) == CX_OK);
    CHECK(grid_put_cluster(&g, 0, 0, S("x"), 1, style) == CX_OK);

    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[0;38;2;255;0;0;48;2;0;0;255mx\x1B[0m")));
    strbuf_clear(&out);
    caps.colors = COLOR_LEVEL_256;
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[0;38;5;196;48;5;21mx\x1B[0m")));
    strbuf_clear(&out);
    caps.colors = COLOR_LEVEL_16;
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[0;91;44mx\x1B[0m")));
    strbuf_clear(&out);
    caps.colors = COLOR_LEVEL_NONE;
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[0mx\x1B[0m")));
}

static void test_encode_session(Arena *a) {
    const TermCaps plain_caps = {COLOR_LEVEL_TRUE, false, false};
    const TermCaps kitty_caps = {COLOR_LEVEL_TRUE, true, true};
    const TermModes none = {false, false, false};
    const TermModes all = {true, true, true};
    StrBuf out;
    strbuf_init(&out, a);

    CHECK(term_encode_cursor(4, 2, CURSOR_BAR, true, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[3;5H\x1B[6 q\x1B[?25h")));
    strbuf_clear(&out);
    CHECK(term_encode_cursor(0, 0, CURSOR_BLOCK, true, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[1;1H\x1B[2 q\x1B[?25h")));
    strbuf_clear(&out);
    CHECK(term_encode_cursor(9, 9, CURSOR_UNDERLINE, false, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[?25l")));

    // With nothing optional: the alternate screen and back.
    strbuf_clear(&out);
    CHECK(term_encode_enter(&plain_caps, &none, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[?1049h\x1B[?25l\x1B[?7l\x1B[0m\x1B[2J")));
    strbuf_clear(&out);
    CHECK(term_encode_leave(&plain_caps, &none, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[0 q\x1B[?7h\x1B[?25h\x1B[?1049l")));

    // With everything: each thing turned on is turned off again.
    strbuf_clear(&out);
    CHECK(term_encode_enter(&kitty_caps, &all, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out),
                 S("\x1B[?1049h\x1B[?25l\x1B[?7l\x1B[0m\x1B[2J"
                   "\x1B[?2004h\x1B[?1004h\x1B[?1000h\x1B[?1002h\x1B[?1006h\x1B[>5u")));
    strbuf_clear(&out);
    CHECK(term_encode_leave(&kitty_caps, &all, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out),
                 S("\x1B[<u\x1B[?1006l\x1B[?1002l\x1B[?1000l\x1B[?1004l\x1B[?2004l"
                   "\x1B[0m\x1B[0 q\x1B[?7h\x1B[?25h\x1B[?1049l")));

    strbuf_clear(&out);
    CHECK(term_encode_queries(&out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[?u\x1B[?2026$p\x1B[c")));
}

// The terminal's own background: what lies behind and around the cells.
static void test_encode_background(Arena *a) {
    StrBuf out;
    Screen s;
    isize plain_frame, with_background;

    strbuf_init(&out, a);
    CHECK(term_encode_background(color_rgb(0x28, 0x2c, 0x34), &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B]11;rgb:28/2c/34\x1B\\")));
    strbuf_clear(&out);
    CHECK(term_encode_background(color_rgb(0, 0xff, 0x0a), &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B]11;rgb:00/ff/0a\x1B\\")));
    // Anything that is not a colour of its own puts the terminal's back.
    strbuf_clear(&out);
    CHECK(term_encode_background(COLOR_DEFAULT, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B]111\x1B\\")));
    strbuf_clear(&out);
    CHECK(term_encode_background(color_indexed(4), &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B]111\x1B\\")));

    // A screen sends it with the frame that first needs it, once, and
    // remembers that leaving has it to undo. (A screen that sends nothing,
    // so that this can run with no terminal: what it would have sent is
    // told by how long each frame was.)
    {
        TermCaps caps = {COLOR_LEVEL_TRUE, false, false};
        TermModes modes = {false, false, false};
        CHECK(screen_init(&s, caps, modes, true) == CX_OK);
        CHECK(screen_resize(&s, 10, 3) == CX_OK && screen_enter(&s) == CX_OK);
        grid_clear(screen_grid(&s), (Style){0});
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        CHECK(!s.background_touched);
        grid_clear(screen_grid(&s), (Style){0});
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        plain_frame = s.bytes_last_frame; // nothing changed: the cursor alone

        screen_set_background(&s, color_rgb(0x28, 0x2c, 0x34));
        grid_clear(screen_grid(&s), (Style){0});
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        with_background = s.bytes_last_frame;
        CHECK(with_background == plain_frame + 19); // the 19 bytes of the request
        CHECK(s.background_touched && s.background_sent == color_rgb(0x28, 0x2c, 0x34));
        // The same colour again is not sent again.
        screen_set_background(&s, color_rgb(0x28, 0x2c, 0x34));
        grid_clear(screen_grid(&s), (Style){0});
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        CHECK(s.bytes_last_frame == plain_frame);
        // A theme with no colour of its own gives the terminal's back.
        screen_set_background(&s, COLOR_DEFAULT);
        grid_clear(screen_grid(&s), (Style){0});
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        CHECK(s.bytes_last_frame == plain_frame + 7 && s.background_sent == COLOR_DEFAULT);
        CHECK(s.background_touched); // it was changed once: leaving still undoes
        screen_leave(&s);
        CHECK(!s.background_touched);
        screen_destroy(&s);

        // A terminal with no colours at all is never asked.
        caps.colors = COLOR_LEVEL_NONE;
        CHECK(screen_init(&s, caps, modes, true) == CX_OK);
        CHECK(screen_resize(&s, 10, 3) == CX_OK && screen_enter(&s) == CX_OK);
        screen_set_background(&s, color_rgb(1, 2, 3));
        grid_clear(screen_grid(&s), (Style){0});
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        CHECK(!s.background_touched && s.background_sent == COLOR_DEFAULT);
        screen_leave(&s);
        screen_destroy(&s);
    }
}

void test_encode(void) {
    Arena a;
    CHECK(arena_init(&a, MB(32)) == CX_OK);
    test_encode_background(&a);
    test_encode_frames(&a);
    test_encode_small_change(&a);
    test_encode_colors(&a);
    test_encode_session(&a);
    arena_destroy(&a);
}
