#include "term/encode.h"

#include "core/grapheme.h"
#include "core/input.h"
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

// Applies SGR parameters to the emulator's style. `sub[i]` is true if
// parameter i followed a colon: it belongs to the one before.
static void emu_sgr(Emu *e, const i32 *p, const bool *sub, i32 n) {
    static const u32 UNDERLINES[] = {0, ATTR_UNDERLINE, ATTR_UNDERDOUBLE, ATTR_UNDERCURL,
                                     ATTR_UNDERDOTTED, ATTR_UNDERDASHED};
    i32 i;
    if (n == 0) e->style = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    for (i = 0; i < n; i++) {
        i32 v = p[i];
        i32 subs = 0;
        while (i + 1 + subs < n && sub[i + 1 + subs]) subs++;
        if (sub[i]) {
            e->bad = 13; // a part of a parameter, alone
        } else if (v == 4 && subs == 1 && p[i + 1] >= 1 && p[i + 1] <= 5) {
            e->style.attrs = (e->style.attrs & ~(u32)ATTR_UNDERLINES) | UNDERLINES[p[i + 1]];
            i++;
        } else if (v == 58 && subs == 2 && p[i + 1] == 5) {
            e->style.underline = color_indexed((u8)p[i + 2]);
            i += 2;
        } else if (v == 58 && subs == 5 && p[i + 1] == 2 && p[i + 2] == 0) {
            e->style.underline = color_rgb((u8)p[i + 3], (u8)p[i + 4], (u8)p[i + 5]);
            i += 5;
        } else if (v == 59 && subs == 0) {
            e->style.underline = COLOR_DEFAULT;
        } else if (subs > 0) {
            e->bad = 14; // parts the encoder is not supposed to send
        } else if (v == 0) {
            e->style = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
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
            bool sub[16] = {false};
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
                } else if (b == ';' || b == ':') {
                    if (count < 15) count++;
                    sub[count] = b == ':';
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
            } else if (final == 'K') {
                // Erase to the end of the row, in the current style.
                i32 cx;
                if (!e->cursor_known || count > 0) e->bad = 11;
                for (cx = e->x; cx < e->grid.width && !e->bad; cx++) {
                    if (grid_put_cluster(&e->grid, cx, e->y, S(" "), 1, e->style) != CX_OK) e->bad = 12;
                }
            } else if (final == 'm') {
                emu_sgr(e, params, sub, count);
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
                i32 width = grapheme_width(cluster, false);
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
    switch (n % 8) {
    case 0: return (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    case 1: return (Style){color_rgb(255, 128, 0), COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    case 2: return (Style){color_indexed(4), color_indexed(15), 0, COLOR_DEFAULT};
    case 3:
        return (Style){COLOR_DEFAULT, color_rgb(10, 20, 30), ATTR_ITALIC | ATTR_UNDERLINE,
                       COLOR_DEFAULT};
    case 4:
        return (Style){color_indexed(201), color_indexed(52), ATTR_REVERSE | ATTR_DIM,
                       COLOR_DEFAULT};
    case 5: return (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERCURL, color_rgb(200, 30, 40)};
    case 6: return (Style){color_indexed(2), COLOR_DEFAULT, ATTR_UNDERDOTTED, color_indexed(1)};
    default: return (Style){color_indexed(9), COLOR_DEFAULT, ATTR_STRIKE, COLOR_DEFAULT};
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
            TRY(grid_put_cluster(g, x, y, cluster, grapheme_width(cluster, false), style));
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
    const TermCaps caps = {COLOR_LEVEL_TRUE, false, false, COLOR_DEFAULT, true, COLOR_DEFAULT};
    const TermCaps caps_sync = {COLOR_LEVEL_TRUE, true, false, COLOR_DEFAULT, true, COLOR_DEFAULT};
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
        if (!bad && out.len > 0 &&
            !style_eq(emu.style, (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT})) {
            bad = 107;
        }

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
    const TermCaps caps = {COLOR_LEVEL_TRUE, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
    Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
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

    // Two changes two cells apart on a row: the cells between are written
    // again, which is shorter than moving over them.
    strbuf_clear(&out);
    CHECK(grid_put_text(&next, 9, 5, S("L"), plain, NULL) == CX_OK);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[6;7HWorL")));

    // Adjacent changed cells are written as one run, with one style change.
    strbuf_clear(&out);
    CHECK(grid_put_text(&next, 0, 0, S("abc"),
                        (Style){color_indexed(1), COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT},
                        NULL) == CX_OK);
    CHECK(grid_put_text(&prev, 0, 5, S("hello WorLd"), plain, NULL) == CX_OK);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[1;31mabc\x1B[0m")));

    // A previous frame of another size cannot be diffed against: the whole
    // of `next` is drawn over whatever the screen held.
    {
        Emu emu = {0};
        strbuf_clear(&out);
        CHECK(grid_init(&other, a, 79, 24) == CX_OK);
        CHECK(grid_init(&emu.grid, a, 80, 24) == CX_OK);
        CHECK(grid_put_text(&emu.grid, 3, 10, S("junk"), plain, NULL) == CX_OK);
        CHECK(term_encode_frame(&other, &next, &caps, &out) == CX_OK);
        emu_feed(&emu, strbuf_str(&out));
        CHECK(!emu.bad && grids_equal(&emu.grid, &next));
    }
}

// What the encoder guarantees about where the cursor is, and how few bytes
// it spends. The two pull against each other: positioning is repeated after
// a cell whose width terminals may disagree on, and saved everywhere else.
static void test_encode_volume(Arena *a) {
    const TermCaps caps = {COLOR_LEVEL_TRUE, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
    const Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    Grid prev, next;
    StrBuf out;

    strbuf_init(&out, a);
    CHECK(grid_init(&prev, a, 6, 1) == CX_OK);
    CHECK(grid_init(&next, a, 6, 1) == CX_OK);

    // Width disagreement: the cell after one that is not a single printable
    // ASCII byte is positioned absolutely, even when it is adjacent.
    CHECK(grid_put_text(&next, 0, 0, S(CJK "a"), plain, NULL) == CX_OK);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H" CJK "\x1B[1;3Ha")));

    // Cells that are one printable ASCII byte each follow without moving.
    // A gap of up to three such cells is written again; a longer one is
    // jumped over.
    strbuf_clear(&out);
    CHECK(grid_init(&next, a, 6, 1) == CX_OK);
    CHECK(grid_put_text(&next, 0, 0, S("a"), plain, NULL) == CX_OK);
    CHECK(grid_put_text(&next, 4, 0, S("b"), plain, NULL) == CX_OK);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1Ha   b")));
    strbuf_clear(&out);
    CHECK(grid_init(&next, a, 6, 1) == CX_OK);
    CHECK(grid_put_text(&next, 0, 0, S("a"), plain, NULL) == CX_OK);
    CHECK(grid_put_text(&next, 5, 0, S("b"), plain, NULL) == CX_OK);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1Ha\x1B[4Cb")));

    // A style change sends what differs. Taking an attribute away takes a
    // reset, which then names everything the new style has.
    strbuf_clear(&out);
    CHECK(grid_init(&next, a, 3, 1) == CX_OK);
    CHECK(grid_init(&prev, a, 3, 1) == CX_OK);
    CHECK(grid_put_cluster(&next, 0, 0, S("a"), 1, (Style){0, 0, ATTR_BOLD, 0}) == CX_OK);
    CHECK(grid_put_cluster(&next, 1, 0, S("b"), 1, (Style){0, 0, ATTR_BOLD | ATTR_ITALIC, 0}) ==
          CX_OK);
    CHECK(grid_put_cluster(&next, 2, 0, S("c"), 1, (Style){color_indexed(1), 0, 0, 0}) == CX_OK);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[1ma\x1B[3mb\x1B[0;31mc\x1B[0m")));
    strbuf_clear(&out);
    CHECK(grid_put_cluster(&prev, 2, 0, S("z"), 1, plain) == CX_OK);
    CHECK(grid_put_cluster(&next, 0, 0, S("a"), 1, (Style){color_indexed(1), 0, 0, 0}) == CX_OK);
    CHECK(grid_put_cluster(&next, 1, 0, S("b"), 1, (Style){color_indexed(4), 0, 0, 0}) == CX_OK);
    CHECK(grid_put_cluster(&next, 2, 0, S("c"), 1, plain) == CX_OK);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[31ma\x1B[34mb\x1B[39mc")));

    // A blank tail is erased, once it is long enough to be worth it, in the
    // style the blanks have; a whole blank screen is one erase per row.
    CHECK(grid_init(&prev, a, 20, 2) == CX_OK);
    CHECK(grid_init(&next, a, 20, 2) == CX_OK);
    CHECK(grid_put_text(&prev, 0, 0, S("hello world"), plain, NULL) == CX_OK);
    CHECK(grid_put_text(&prev, 0, 1, S("hello wor"), plain, NULL) == CX_OK);
    CHECK(grid_put_text(&next, 0, 0, S("hello"), plain, NULL) == CX_OK);
    CHECK(grid_put_text(&next, 0, 1, S("hello"), plain, NULL) == CX_OK);
    strbuf_clear(&out);
    CHECK(term_encode_frame(&prev, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;7H\x1B[K\x1B[2;7H   ")));
    strbuf_clear(&out);
    grid_clear(&next, (Style){0, color_indexed(4), 0, 0}, false);
    CHECK(term_encode_frame(NULL, &next, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out),
                 S("\x1B[0m\x1B[1;1H\x1B[44m\x1B[K\x1B[2;1H\x1B[K\x1B[0m")));
    // Blanks that show more than a background are written, not erased.
    strbuf_clear(&out);
    grid_clear(&next, (Style){0, 0, ATTR_UNDERLINE, 0}, false);
    CHECK(term_encode_frame(NULL, &next, &caps, &out) == CX_OK);
    CHECK(out.len > 40);
    strbuf_clear(&out);
    grid_clear(&next, (Style){0, 0, ATTR_UNDERDOTTED, 0}, false);
    CHECK(term_encode_frame(NULL, &next, &caps, &out) == CX_OK);
    CHECK(out.len > 40);
}

// Underlines of other shapes and colours, where the terminal can draw them,
// and a plain line in the text's colour where it cannot.
static void test_encode_underlines(Arena *a) {
    TermCaps caps = {COLOR_LEVEL_TRUE, false, false, COLOR_DEFAULT, true, COLOR_DEFAULT};
    const Style curl = {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERCURL, color_rgb(200, 30, 40)};
    const Style dotted = {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERDOTTED, color_indexed(3)};
    const Style plain_line = {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE, COLOR_DEFAULT};
    const Style several = {COLOR_DEFAULT, COLOR_DEFAULT,
                           ATTR_UNDERLINE | ATTR_UNDERDASHED | ATTR_UNDERDOUBLE, COLOR_DEFAULT};
    Grid g;
    StrBuf out;

    strbuf_init(&out, a);
    CHECK(grid_init(&g, a, 5, 1) == CX_OK);
    CHECK(grid_put_cluster(&g, 0, 0, S("a"), 1, curl) == CX_OK);
    CHECK(grid_put_cluster(&g, 1, 0, S("b"), 1,
                           (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERCURL, COLOR_DEFAULT}) ==
          CX_OK);
    CHECK(grid_put_cluster(&g, 2, 0, S("c"), 1, dotted) == CX_OK);
    CHECK(grid_put_cluster(&g, 3, 0, S("d"), 1, plain_line) == CX_OK);
    CHECK(grid_put_cluster(&g, 4, 0, S("e"), 1, several) == CX_OK);
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    // The underline's own colour taken away is 59; curl then dotted is a
    // reset, as an attribute goes; of several underlines, the double one
    // is drawn.
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[4:3;58:2::200:30:40ma\x1B[59mb"
                                     "\x1B[0;4:4;58:5:3mc\x1B[0;4md\x1B[0;4:2me\x1B[0m")));

    // As 256 colours, the underline's colour goes down with the rest.
    strbuf_clear(&out);
    caps.colors = COLOR_LEVEL_256;
    CHECK(grid_init(&g, a, 1, 1) == CX_OK);
    CHECK(grid_put_cluster(&g, 0, 0, S("a"), 1, curl) == CX_OK);
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[4:3;58:5:160ma\x1B[0m")));

    // A terminal that cannot: one plain underline, nothing in colons.
    strbuf_clear(&out);
    caps.styled_underline = false;
    CHECK(grid_init(&g, a, 2, 1) == CX_OK);
    CHECK(grid_put_cluster(&g, 0, 0, S("a"), 1, curl) == CX_OK);
    CHECK(grid_put_cluster(&g, 1, 0, S("b"), 1, dotted) == CX_OK);
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[4mab\x1B[0m")));
}

// A screen sends the cursor only when it changed or a frame moved it.
static void test_encode_cursor_changes(void) {
    const TermCaps caps = {COLOR_LEVEL_TRUE, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
    const TermModes modes = {false, false, false};
    Screen s;
    isize first;

    CHECK(screen_init(&s, caps, modes, true) == CX_OK);
    CHECK(screen_resize(&s, 10, 3) == CX_OK && screen_enter(&s) == CX_OK);
    grid_clear(screen_grid(&s), (Style){0}, false);
    CHECK(screen_present(&s, 2, 1, CURSOR_BAR, true) == CX_OK);
    first = s.bytes_last_frame;
    CHECK(first > 0);

    grid_clear(screen_grid(&s), (Style){0}, false);
    CHECK(screen_present(&s, 2, 1, CURSOR_BAR, true) == CX_OK);
    CHECK(s.bytes_last_frame == 0);

    grid_clear(screen_grid(&s), (Style){0}, false);
    CHECK(screen_present(&s, 3, 1, CURSOR_BAR, true) == CX_OK);
    CHECK(s.bytes_last_frame == 6 + 5 + 6); // position, shape, show

    grid_clear(screen_grid(&s), (Style){0}, false);
    CHECK(grid_put_text(screen_grid(&s), 0, 0, S("x"), (Style){0}, NULL) == CX_OK);
    CHECK(screen_present(&s, 3, 1, CURSOR_BAR, true) == CX_OK);
    CHECK(s.bytes_last_frame > 6 + 5 + 6); // hidden, drawn, and put back

    CHECK(screen_resize(&s, 10, 3) == CX_OK);
    grid_clear(screen_grid(&s), (Style){0}, false);
    CHECK(screen_present(&s, 3, 1, CURSOR_BAR, true) == CX_OK);
    CHECK(s.bytes_last_frame > 0);
    screen_leave(&s);
    screen_destroy(&s);
}

static void test_encode_colors(Arena *a) {
    Style style = {color_rgb(255, 0, 0), color_rgb(0, 0, 255), 0, COLOR_DEFAULT};
    Grid g;
    StrBuf out;
    TermCaps caps = {COLOR_LEVEL_TRUE, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};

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
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[38;2;255;0;0;48;2;0;0;255mx\x1B[0m")));
    strbuf_clear(&out);
    caps.colors = COLOR_LEVEL_256;
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[38;5;196;48;5;21mx\x1B[0m")));
    strbuf_clear(&out);
    caps.colors = COLOR_LEVEL_16;
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[91;44mx\x1B[0m")));
    strbuf_clear(&out);
    caps.colors = COLOR_LEVEL_NONE;
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[7mx\x1B[0m")));
}

// A background the palette loses is shown as reverse video; one that is
// the theme's own, or already reversed, is left alone.
static void test_encode_lost_background(Arena *a) {
    const Style selected = {COLOR_DEFAULT, color_rgb(50, 56, 66), 0, COLOR_DEFAULT};
    const Style text = {COLOR_DEFAULT, color_rgb(40, 44, 52), 0, COLOR_DEFAULT};
    const Style reversed = {COLOR_DEFAULT, color_rgb(50, 56, 66), ATTR_REVERSE, COLOR_DEFAULT};
    TermCaps caps = {COLOR_LEVEL_NONE, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
    Grid g;
    StrBuf out;

    strbuf_init(&out, a);
    CHECK(grid_init(&g, a, 1, 1) == CX_OK);
    CHECK(grid_put_cluster(&g, 0, 0, S("a"), 1, selected) == CX_OK);
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[7ma\x1B[0m")));

    strbuf_clear(&out);
    CHECK(grid_put_cluster(&g, 0, 0, S("a"), 1, reversed) == CX_OK);
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[7ma\x1B[0m")));

    caps.colors = COLOR_LEVEL_16;
    caps.base_background = text.bg;
    strbuf_clear(&out);
    CHECK(grid_put_cluster(&g, 0, 0, S("a"), 1, text) == CX_OK);
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[40ma\x1B[0m")));
    strbuf_clear(&out);
    CHECK(grid_put_cluster(&g, 0, 0, S("a"), 1, selected) == CX_OK);
    CHECK(term_encode_frame(NULL, &g, &caps, &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[0m\x1B[1;1H\x1B[7;40ma\x1B[0m")));
}

static void test_caps_from_environment(void) {
    CHECK(term_caps_from_environment(S(""), S("xterm-kitty"), false).colors == COLOR_LEVEL_TRUE);
    CHECK(term_caps_from_environment(S(""), S("alacritty"), false).colors == COLOR_LEVEL_TRUE);
    CHECK(term_caps_from_environment(S("truecolor"), S("xterm"), false).colors == COLOR_LEVEL_TRUE);
    CHECK(term_caps_from_environment(S(""), S("xterm"), false).colors == COLOR_LEVEL_256);
    CHECK(term_caps_from_environment(S(""), S("screen"), false).colors == COLOR_LEVEL_256);
    CHECK(term_caps_from_environment(S(""), S(""), false).colors == COLOR_LEVEL_256);
    CHECK(term_caps_from_environment(S(""), S("linux"), false).colors == COLOR_LEVEL_16);
    CHECK(term_caps_from_environment(S(""), S("dumb"), false).colors == COLOR_LEVEL_NONE);
    CHECK(term_caps_from_environment(S(""), S("xterm"), true).colors == COLOR_LEVEL_TRUE);
    // Styled underlines and synchronised output: the terminals named, and
    // Windows Terminal.
    CHECK(term_caps_from_environment(S(""), S("xterm-kitty"), false).styled_underline);
    CHECK(term_caps_from_environment(S(""), S("xterm"), true).styled_underline);
    CHECK(!term_caps_from_environment(S("truecolor"), S("xterm-256color"), false)
               .styled_underline);
    CHECK(!term_caps_from_environment(S(""), S("linux"), false).styled_underline);
    CHECK(term_caps_from_environment(S(""), S("xterm-kitty"), false).sync_output);
    CHECK(term_caps_from_environment(S(""), S("xterm"), true).sync_output);
    CHECK(!term_caps_from_environment(S("truecolor"), S("xterm-256color"), false).sync_output);
    CHECK(!term_caps_from_environment(S(""), S("linux"), false).sync_output);
}

static void test_encode_session(Arena *a) {
    const TermCaps plain_caps = {COLOR_LEVEL_TRUE, false,         false,
                                 COLOR_DEFAULT,    false,         COLOR_DEFAULT};
    const TermCaps kitty_caps = {COLOR_LEVEL_TRUE, true, true, COLOR_DEFAULT, true, COLOR_DEFAULT};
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
                 S("\x1B[?2026l\x1B[<u\x1B[?1006l\x1B[?1002l\x1B[?1000l\x1B[?1004l\x1B[?2004l"
                   "\x1B[0m\x1B[0 q\x1B[?7h\x1B[?25h\x1B[?1049l")));

    // The questions, with device attributes last: every terminal answers
    // that one, so its answer says that no other is still to come.
    strbuf_clear(&out);
    CHECK(term_encode_query(&out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B[?2026$p\x1B[?u\x1B[c")));
    strbuf_clear(&out);
    CHECK(term_encode_query_background(&out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B]11;?\x1B\\")));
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
        TermCaps caps = {COLOR_LEVEL_TRUE, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
        TermModes modes = {false, false, false};
        CHECK(screen_init(&s, caps, modes, true) == CX_OK);
        CHECK(screen_resize(&s, 10, 3) == CX_OK && screen_enter(&s) == CX_OK);
        grid_clear(screen_grid(&s), (Style){0}, false);
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        CHECK(!s.background_touched);
        grid_clear(screen_grid(&s), (Style){0}, false);
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        plain_frame = s.bytes_last_frame; // nothing changed: nothing sent

        screen_set_background(&s, color_rgb(0x28, 0x2c, 0x34));
        grid_clear(screen_grid(&s), (Style){0}, false);
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        with_background = s.bytes_last_frame;
        CHECK(with_background == plain_frame + 19); // the 19 bytes of the request
        CHECK(s.background_touched && s.background_sent == color_rgb(0x28, 0x2c, 0x34));
        // The same colour again is not sent again.
        screen_set_background(&s, color_rgb(0x28, 0x2c, 0x34));
        grid_clear(screen_grid(&s), (Style){0}, false);
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        CHECK(s.bytes_last_frame == plain_frame);
        // A theme with no colour of its own gives the terminal's back.
        screen_set_background(&s, COLOR_DEFAULT);
        grid_clear(screen_grid(&s), (Style){0}, false);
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
        grid_clear(screen_grid(&s), (Style){0}, false);
        CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
        CHECK(!s.background_touched && s.background_sent == COLOR_DEFAULT);
        screen_leave(&s);
        screen_destroy(&s);
    }
}

static void test_encode_clipboard(Arena *a) {
    StrBuf out;
    strbuf_init(&out, a);
    CHECK(term_encode_clipboard(false, S("hello\nw\xC3\xB6rld"), &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B]52;c;aGVsbG8Kd8O2cmxk\x1B\\")));
    strbuf_clear(&out);
    CHECK(term_encode_clipboard(true, S("a"), &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B]52;p;YQ==\x1B\\")));
    strbuf_clear(&out);
    CHECK(term_encode_clipboard(false, S(""), &out) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("\x1B]52;c;\x1B\\")));
}

// Feeds `bytes` to a fresh parser and hands every reply in them to `s`;
// `*stale` is whether any of them left the frame on the terminal wrong.
static bool screen_takes(Screen *s, Str bytes, bool *stale) {
    InputParser p;
    InputEvent e;
    bool ok = true, one = false;
    *stale = false;
    input_parser_init(&p);
    while (input_parser_next(&p, &bytes, &e)) {
        ok = ok && e.kind == INPUT_REPLY && screen_take_reply(s, &e, &one) == CX_OK;
        *stale = *stale || one;
    }
    return ok;
}

// What the terminal answers to the queries is used from then on, and
// nothing else changes anything.
static void test_screen_replies(void) {
    const TermCaps caps = {COLOR_LEVEL_TRUE, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
    const TermModes modes = {false, false, false};
    const Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    Screen s;
    isize unbracketed;
    bool stale;

    CHECK(screen_init(&s, caps, modes, true) == CX_OK);
    CHECK(screen_resize(&s, 10, 3) == CX_OK && screen_enter(&s) == CX_OK);
    CHECK(screen_query(&s) == CX_OK);
    grid_clear(screen_grid(&s), plain, false);
    CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
    grid_clear(screen_grid(&s), plain, false);
    CHECK(grid_put_text(screen_grid(&s), 0, 0, S("a"), plain, NULL) == CX_OK);
    CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
    unbracketed = s.bytes_last_frame;

    // Mode 2026 not recognised, device attributes: still nothing known.
    CHECK(screen_takes(&s, S("\x1B[?2026;0$y\x1B[?62;22c\x1B[?1049;1$y"), &stale));
    CHECK(!s.caps.sync_output && !s.caps.kitty_keyboard && !stale);

    // The background colour is kept when it reads as one; another report, or
    // a colour that does not read, changes nothing.
    CHECK(screen_takes(&s, S("\x1B]11;nonsense\x07\x1B]12;rgb:1/2/3\x07"), &stale));
    CHECK(s.caps.reported_background == COLOR_DEFAULT);
    CHECK(screen_takes(&s, S("\x1B]11;rgb:ffff/fafa/e8e8\x1B\\"), &stale));
    CHECK(s.caps.reported_background == color_rgb(0xff, 0xfa, 0xe8) && !stale);

    // Synchronised output is reported (reset, as it is between frames): the
    // next frame is bracketed. Keyboard flags are reported: the protocol is
    // in use.
    // A terminal with the keyboard protocol draws styled underlines too: the
    // screen is drawn again whole, as it was sent without them, and the
    // caller is told that it is due now. A second report changes nothing.
    CHECK(screen_takes(&s, S("\x1B[?2026;2$y\x1B[?0u\x1B[?62;22c"), &stale));
    CHECK(s.caps.sync_output && s.caps.kitty_keyboard && s.caps.styled_underline && stale);
    grid_clear(screen_grid(&s), plain, false);
    CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
    CHECK(s.bytes_last_frame > 16);
    CHECK(screen_takes(&s, S("\x1B[?0u"), &stale) && !stale);
    grid_clear(screen_grid(&s), plain, false);
    CHECK(grid_put_text(screen_grid(&s), 0, 0, S("b"), plain, NULL) == CX_OK);
    CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
    CHECK(s.bytes_last_frame == unbracketed + 16); // CSI ? 2026 h and l
    // A terminal that reports mode 2026 unsupported turns it back off,
    // even if the environment initially suggested it.
    CHECK(screen_takes(&s, S("\x1B[?2026;0$y"), &stale));
    CHECK(!s.caps.sync_output && !stale);
    screen_leave(&s);
    screen_destroy(&s);
}

// Presenting before screen_enter enters the alternate screen and draws the
// first frame (and its background) in one write.
static void test_screen_first_present(void) {
    const TermCaps caps = {COLOR_LEVEL_TRUE, true, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
    const TermModes modes = {false, true, true};
    const Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    Screen s;

    CHECK(screen_init(&s, caps, modes, true) == CX_OK);
    CHECK(screen_resize(&s, 10, 3) == CX_OK);
    screen_set_background(&s, color_rgb(0x28, 0x2c, 0x34));
    grid_clear(screen_grid(&s), plain, false);
    CHECK(grid_put_text(screen_grid(&s), 0, 0, S("hi"), plain, NULL) == CX_OK);
    CHECK(!s.entered);
    CHECK(screen_present(&s, 0, 0, CURSOR_BLOCK, true) == CX_OK);
    CHECK(s.entered && s.shown_valid);
    CHECK(s.background_touched && s.background_sent == color_rgb(0x28, 0x2c, 0x34));
    CHECK(s.bytes_last_frame > 0);

    // An unchanged second frame writes nothing.
    grid_clear(screen_grid(&s), plain, false);
    CHECK(grid_put_text(screen_grid(&s), 0, 0, S("hi"), plain, NULL) == CX_OK);
    CHECK(screen_present(&s, 0, 0, CURSOR_BLOCK, true) == CX_OK);
    CHECK(s.bytes_last_frame == 0);

    screen_leave(&s);
    CHECK(!s.entered && !s.background_touched);
    screen_destroy(&s);
}

// The mouse reporting modes follow the setting during the session: turned on
// and off with the screen entered, and only noted before that.
static void test_screen_mouse(void) {
    const TermCaps caps = {COLOR_LEVEL_TRUE, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
    const TermModes modes = {false, false, false};
    Screen s;

    CHECK(screen_init(&s, caps, modes, true) == CX_OK);
    CHECK(screen_set_mouse(&s, true) == CX_OK);
    CHECK(s.modes.mouse && s.bytes_last_frame == 0);
    CHECK(screen_resize(&s, 10, 3) == CX_OK && screen_enter(&s) == CX_OK);
    s.bytes_last_frame = 0;
    CHECK(screen_set_mouse(&s, true) == CX_OK);
    CHECK(s.bytes_last_frame == 0);

    CHECK(screen_set_mouse(&s, false) == CX_OK);
    CHECK(!s.modes.mouse && s.bytes_last_frame == (isize)strlen("\x1B[?1006l\x1B[?1002l\x1B[?1000l"));
    CHECK(screen_set_mouse(&s, true) == CX_OK);
    CHECK(s.modes.mouse && s.bytes_last_frame == (isize)strlen("\x1B[?1000h\x1B[?1002h\x1B[?1006h"));
    screen_leave(&s);
    screen_destroy(&s);
}

// A change of colour depth in mid-session repaints the whole screen, since
// what the terminal shows was drawn in the old one.
static void test_screen_color_level(void) {
    TermCaps caps = {COLOR_LEVEL_256, false, false, COLOR_DEFAULT, false, COLOR_DEFAULT};
    TermModes modes = {false, false, false};
    Screen s;
    isize steady;

    CHECK(screen_init(&s, caps, modes, true) == CX_OK);
    CHECK(screen_resize(&s, 10, 3) == CX_OK && screen_enter(&s) == CX_OK);
    grid_clear(screen_grid(&s), (Style){color_rgb(1, 2, 3), COLOR_DEFAULT, 0, COLOR_DEFAULT},
               false);
    CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
    grid_clear(screen_grid(&s), (Style){color_rgb(1, 2, 3), COLOR_DEFAULT, 0, COLOR_DEFAULT},
               false);
    CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
    steady = s.bytes_last_frame;

    screen_set_color_level(&s, COLOR_LEVEL_256);
    grid_clear(screen_grid(&s), (Style){color_rgb(1, 2, 3), COLOR_DEFAULT, 0, COLOR_DEFAULT},
               false);
    CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
    CHECK(s.bytes_last_frame == steady);

    screen_set_color_level(&s, COLOR_LEVEL_TRUE);
    CHECK(s.caps.colors == COLOR_LEVEL_TRUE);
    grid_clear(screen_grid(&s), (Style){color_rgb(1, 2, 3), COLOR_DEFAULT, 0, COLOR_DEFAULT},
               false);
    CHECK(screen_present(&s, 0, 0, CURSOR_BAR, false) == CX_OK);
    CHECK(s.bytes_last_frame > steady);
    screen_leave(&s);
    screen_destroy(&s);
}

void test_encode(void) {
    Arena a;
    CHECK(arena_init(&a, MB(32)) == CX_OK);
    test_encode_clipboard(&a);
    test_encode_background(&a);
    test_screen_color_level();
    test_screen_mouse();
    test_screen_first_present();
    test_encode_frames(&a);
    test_encode_small_change(&a);
    test_encode_volume(&a);
    test_encode_underlines(&a);
    test_encode_cursor_changes();
    test_encode_colors(&a);
    test_encode_lost_background(&a);
    test_caps_from_environment();
    test_encode_session(&a);
    test_screen_replies();
    arena_destroy(&a);
}
