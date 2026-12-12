#include "core/grid.h"

#include "test.h"

#define CJK "\xE6\x97\xA5"                                    // wide
#define E_ACUTE "e\xCC\x81"                                   // narrow, 3 bytes
#define MAN "\xF0\x9F\x91\xA8"
#define ZWJ "\xE2\x80\x8D"
#define FAMILY4 MAN ZWJ MAN ZWJ MAN ZWJ MAN                   // wide, 25 bytes: overflows a cell

_Static_assert(sizeof(FAMILY4) - 1 > CELL_INLINE_BYTES, "FAMILY4 must overflow a cell");

// The text of row `y` as one string, with '.' for each continuation cell.
static bool row_is(Arena *scratch, const Grid *g, i32 y, Str want) {
    ArenaMark mark = arena_mark(scratch);
    StrBuf buf;
    i32 x;
    bool ok = true;
    strbuf_init(&buf, scratch);
    for (x = 0; x < g->width && ok; x++) {
        const Cell *c = grid_cell_const(g, x, y);
        if (c->width == 0) {
            ok = strbuf_append_byte(&buf, '.') == CX_OK;
        } else {
            ok = strbuf_append(&buf, grid_cell_text(g, c)) == CX_OK;
        }
    }
    ok = ok && str_eq(strbuf_str(&buf), want);
    arena_rewind(mark);
    return ok;
}

void test_grid(void) {
    Arena a, scratch;
    Grid g, h;
    Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    Style red = {color_rgb(255, 0, 0), COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    Style blue = {color_indexed(4), color_indexed(7), 0, color_indexed(1)};
    i32 columns = -1;

    CHECK(arena_init(&a, MB(4)) == CX_OK);
    CHECK(arena_init(&scratch, MB(1)) == CX_OK);

    // Colours.
    CHECK(color_is_default(COLOR_DEFAULT));
    CHECK(color_is_indexed(color_indexed(200)) && !color_is_rgb(color_indexed(200)));
    CHECK(color_is_rgb(color_rgb(0, 0, 0)) && !color_is_default(color_rgb(0, 0, 0)));
    CHECK(color_rgb(1, 2, 3) != color_rgb(3, 2, 1));
    CHECK(style_eq(red, red) && !style_eq(red, blue));
    // Laid over: the default colours leave what is beneath, attributes add up.
    CHECK(style_eq(style_over(blue, red),
                   (Style){color_rgb(255, 0, 0), color_indexed(7), ATTR_BOLD, color_indexed(1)}));
    CHECK(style_eq(style_over(red, plain), red));
    CHECK(style_over(red, blue).underline == color_indexed(1) && !style_eq(blue, plain));
    blue.underline = COLOR_DEFAULT;
    CHECK(!style_eq(blue, (Style){color_indexed(4), color_indexed(7), 0, color_indexed(1)}));

    CHECK(grid_init(&g, &a, 10, 3) == CX_OK);
    CHECK(g.width == 10 && g.height == 3);
    CHECK(row_is(&scratch, &g, 0, S("          ")));
    CHECK(grid_init(&h, &a, -1, 3) == CX_ERR_INVALID_ARG);

    // Text: narrow, combining and wide clusters.
    CHECK(grid_put_text(&g, 0, 0, S("ab" E_ACUTE CJK "c"), red, &columns) == CX_OK);
    CHECK(columns == 6);
    CHECK(row_is(&scratch, &g, 0, S("ab" E_ACUTE CJK ".c    ")));
    CHECK(grid_cell(&g, 3, 0)->width == 2 && grid_cell(&g, 4, 0)->width == 0);
    CHECK(style_eq(grid_cell(&g, 0, 0)->style, red));
    CHECK(style_eq(grid_cell(&g, 6, 0)->style, plain));

    // Clipping at the right edge; a wide character that will not fit
    // becomes a space.
    CHECK(grid_put_text(&g, 7, 1, S("xyzw"), plain, &columns) == CX_OK);
    CHECK(columns == 3 && row_is(&scratch, &g, 1, S("       xyz")));
    CHECK(grid_put_text(&g, 8, 2, S("a" CJK "b"), plain, &columns) == CX_OK);
    CHECK(columns == 2 && row_is(&scratch, &g, 2, S("        a ")));
    // Entirely outside: nothing happens.
    CHECK(grid_put_text(&g, 3, 9, S("zz"), plain, &columns) == CX_OK);
    CHECK(grid_put_cluster(&g, -1, 0, S("z"), 1, plain) == CX_OK);
    CHECK(grid_put_cluster(&g, 10, 0, S("z"), 1, plain) == CX_OK);
    CHECK(row_is(&scratch, &g, 0, S("ab" E_ACUTE CJK ".c    ")));

    // Characters with no width are skipped.
    grid_clear(&g, plain, false);
    CHECK(grid_put_text(&g, 0, 0, S("a\tb\nc"), plain, &columns) == CX_OK);
    CHECK(columns == 3 && row_is(&scratch, &g, 0, S("abc       ")));
    // Bytes that are not UTF-8 are kept as U+FFFD.
    CHECK(grid_put_text(&g, 0, 1, S("a\xFF" "b"), plain, &columns) == CX_OK);
    CHECK(columns == 3 && row_is(&scratch, &g, 1, S("a\xEF\xBF\xBD" "b       ")));
    // A frame that counts ambiguous characters wide gives them two cells.
    grid_clear(&g, plain, true);
    CHECK(grid_put_text(&g, 0, 0, S("a\xC2\xB0" "b"), plain, &columns) == CX_OK);
    CHECK(columns == 4 && row_is(&scratch, &g, 0, S("a\xC2\xB0" ".b      ")));

    // Where ambiguous characters are wide, a frame is drawn in ASCII, so that
    // it stays aligned; where they are narrow, with box-drawing characters.
    grid_clear(&g, plain, true);
    CHECK(grid_put_frame(&g, 0, 0, 4, 3, S(""), plain) == CX_OK);
    CHECK(row_is(&scratch, &g, 0, S("+--+      ")) && row_is(&scratch, &g, 1, S("|  |      ")));
    CHECK(row_is(&scratch, &g, 2, S("+--+      ")));
    grid_clear(&g, plain, false);
    CHECK(grid_put_frame(&g, 0, 0, 4, 3, S(""), plain) == CX_OK);
    CHECK(row_is(&scratch, &g, 1, S("\xE2\x94\x82  \xE2\x94\x82      ")));

    // Overwriting half of a wide character blanks the other half.
    grid_clear(&g, plain, false);
    CHECK(grid_put_text(&g, 2, 0, S(CJK CJK), plain, NULL) == CX_OK);
    CHECK(row_is(&scratch, &g, 0, S("  " CJK "." CJK ".    ")));
    CHECK(grid_put_cluster(&g, 2, 0, S("L"), 1, plain) == CX_OK); // left half
    CHECK(row_is(&scratch, &g, 0, S("  L " CJK ".    ")));
    CHECK(grid_put_cluster(&g, 5, 0, S("R"), 1, plain) == CX_OK); // right half
    CHECK(row_is(&scratch, &g, 0, S("  L  R    ")));
    // A wide character landing on the right half of one and the left half
    // of another takes out both.
    CHECK(grid_put_text(&g, 0, 1, S(CJK CJK), plain, NULL) == CX_OK);
    CHECK(grid_put_cluster(&g, 1, 1, S(CJK), 2, plain) == CX_OK);
    CHECK(row_is(&scratch, &g, 1, S(" " CJK ".       ")));

    // Clusters too long for a cell are kept whole in the overflow buffer.
    grid_clear(&g, plain, false);
    CHECK(grid_put_text(&g, 1, 0, S("a" FAMILY4 "b"), plain, &columns) == CX_OK);
    CHECK(columns == 4);
    CHECK(row_is(&scratch, &g, 0, S(" a" FAMILY4 ".b     ")));
    CHECK(grid_cell(&g, 2, 0)->len == CELL_OVERFLOW);
    CHECK(str_eq(grid_cell_text(&g, grid_cell(&g, 2, 0)), S(FAMILY4)));

    // Cell equality looks through to the text, across grids.
    CHECK(grid_init(&h, &a, 10, 3) == CX_OK);
    CHECK(grid_put_text(&h, 0, 0, S("pad"), plain, NULL) == CX_OK);
    CHECK(grid_put_text(&h, 5, 2, S(FAMILY4), plain, NULL) == CX_OK);
    CHECK(grid_cell_eq(&g, grid_cell(&g, 2, 0), &h, grid_cell(&h, 5, 2)));
    CHECK(!grid_cell_eq(&g, grid_cell(&g, 1, 0), &h, grid_cell(&h, 5, 2)));
    CHECK(grid_cell_eq(&g, grid_cell(&g, 9, 2), &h, grid_cell(&h, 9, 0))); // two blanks
    grid_cell(&h, 9, 0)->style = red;
    CHECK(!grid_cell_eq(&g, grid_cell(&g, 9, 2), &h, grid_cell(&h, 9, 0)));

    // Fill, clipped; fill also splits wide characters cleanly.
    grid_clear(&g, plain, false);
    CHECK(grid_put_text(&g, 0, 0, S(CJK CJK CJK), plain, NULL) == CX_OK);
    grid_fill(&g, 1, 0, 2, 1, blue);
    CHECK(row_is(&scratch, &g, 0, S("    " CJK ".    ")));
    CHECK(style_eq(grid_cell(&g, 1, 0)->style, blue) && style_eq(grid_cell(&g, 2, 0)->style, blue));
    CHECK(style_eq(grid_cell(&g, 0, 0)->style, plain) && style_eq(grid_cell(&g, 3, 0)->style, plain));
    grid_fill(&g, 8, 1, 50, 50, red);
    CHECK(style_eq(grid_cell(&g, 9, 2)->style, red) && style_eq(grid_cell(&g, 7, 2)->style, plain));
    grid_fill(&g, -5, -5, 2, 2, red); // wholly outside

    // Invalid clusters are refused.
    CHECK(grid_put_cluster(&g, 0, 0, S("a"), 0, plain) == CX_ERR_INVALID_ARG);
    CHECK(grid_put_cluster(&g, 0, 0, S("a"), 3, plain) == CX_ERR_INVALID_ARG);
    CHECK(grid_put_cluster(&g, 0, 0, S(""), 1, plain) == CX_ERR_INVALID_ARG);

    arena_destroy(&scratch);
    arena_destroy(&a);
}
