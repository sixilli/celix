#include "lsp/position.h"

#include "core/str.h"
#include "test.h"

static bool at_is(Rope r, isize pos, LspEncoding e, isize line, isize character) {
    LspPosition p = lsp_position_at(r, pos, e);
    if (p.line != line || p.character != character) {
        fprintf(stderr, "  offset %d is %d:%d\n", (int)pos, (int)p.line, (int)p.character);
        return false;
    }
    return true;
}

static isize offset(Rope r, LspEncoding e, isize line, isize character) {
    return lsp_position_offset(r, (LspPosition){line, character}, e);
}

void test_position(void) {
    //                        0123 4 5   6 7  8 9  10 11 12 13   14   15 16
    static const char TEXT[] =
        "abc\n"                 // line 0: bytes 0..3
        "\xC3\xA9x\n"           // line 1: e-acute (2 bytes, 1 unit), x
        "\xF0\x9F\x98\x80y\r\n" // line 2: an emoji (4 bytes, 2 units), y, CRLF
        "end";                  // line 3, no line break
    Arena nodes;
    RopePool pool;
    Rope r;
    isize pos;

    CHECK(arena_init(&nodes, MB(4)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    CHECK(rope_from_str(&pool, str_from_cstr(TEXT), &r) == CX_OK);

    // Plain text is the same either way.
    CHECK(at_is(r, 0, LSP_ENCODING_UTF16, 0, 0) && at_is(r, 2, LSP_ENCODING_UTF8, 0, 2));
    CHECK(at_is(r, 3, LSP_ENCODING_UTF16, 0, 3)); // on the line break
    CHECK(at_is(r, 4, LSP_ENCODING_UTF16, 1, 0)); // the start of the next line
    // A character of two bytes is two in UTF-8 and one in UTF-16.
    CHECK(at_is(r, 6, LSP_ENCODING_UTF8, 1, 2) && at_is(r, 6, LSP_ENCODING_UTF16, 1, 1));
    // One outside the basic plane is four bytes, and two units of UTF-16.
    CHECK(at_is(r, 12, LSP_ENCODING_UTF8, 2, 4) && at_is(r, 12, LSP_ENCODING_UTF16, 2, 2));
    CHECK(at_is(r, 13, LSP_ENCODING_UTF16, 2, 3));
    // The last line and the very end.
    CHECK(at_is(r, 15, LSP_ENCODING_UTF16, 3, 0) && at_is(r, r.len, LSP_ENCODING_UTF8, 3, 3));

    // And back: every offset that starts a character survives the trip.
    for (pos = 0; pos <= r.len; pos++) {
        u8 b = pos < r.len ? rope_byte_at(r, pos) : 0;
        LspPosition p8, p16;
        if ((b & 0xC0) == 0x80) continue; // inside a character
        p8 = lsp_position_at(r, pos, LSP_ENCODING_UTF8);
        p16 = lsp_position_at(r, pos, LSP_ENCODING_UTF16);
        // (The "\n" of a "\r\n" belongs to its line's break: a position
        // there means the end of the line's text.)
        if (pos == 14) continue;
        CHECK(lsp_position_offset(r, p8, LSP_ENCODING_UTF8) == pos);
        CHECK(lsp_position_offset(r, p16, LSP_ENCODING_UTF16) == pos);
    }

    // What a server may say that is not quite a place.
    CHECK(offset(r, LSP_ENCODING_UTF16, 0, 99) == 3);     // past the end of a line: its end
    CHECK(offset(r, LSP_ENCODING_UTF16, 2, 99) == 13);    // before the "\r\n", not inside it
    CHECK(offset(r, LSP_ENCODING_UTF16, 99, 0) == r.len); // past the last line: the end
    CHECK(offset(r, LSP_ENCODING_UTF16, 3, 99) == r.len);
    CHECK(offset(r, LSP_ENCODING_UTF16, -1, 5) == 0);
    CHECK(offset(r, LSP_ENCODING_UTF16, 1, -3) == 4);
    // Half-way through a character: its start.
    CHECK(offset(r, LSP_ENCODING_UTF16, 2, 1) == 8);
    CHECK(offset(r, LSP_ENCODING_UTF8, 2, 2) == 8 && offset(r, LSP_ENCODING_UTF8, 1, 1) == 4);

    // One walk to many places finds each as one look would, back along a line too.
    {
        LspPositionWalk walk = lsp_position_walk(r, LSP_ENCODING_UTF16);
        CHECK(lsp_position_walk_to(&walk, (LspPosition){0, 2}) == 2);
        CHECK(lsp_position_walk_to(&walk, (LspPosition){2, 3}) == 13);
        CHECK(lsp_position_walk_to(&walk, (LspPosition){2, 1}) == 8);
        CHECK(lsp_position_walk_to(&walk, (LspPosition){2, 2}) == 12);
        CHECK(lsp_position_walk_to(&walk, (LspPosition){3, 1}) == 16);
    }

    // Along a string of its own: an emoji is four bytes and two units.
    {
        Str label = S("f(\xF0\x9F\x98\x80, b)");
        CHECK(lsp_units_to_bytes(label, 2, LSP_ENCODING_UTF16) == 2);
        CHECK(lsp_units_to_bytes(label, 4, LSP_ENCODING_UTF16) == 6);
        CHECK(lsp_units_to_bytes(label, 3, LSP_ENCODING_UTF16) == 2); // half an emoji
        CHECK(lsp_units_to_bytes(label, 6, LSP_ENCODING_UTF8) == 6);
        CHECK(lsp_units_to_bytes(label, 99, LSP_ENCODING_UTF16) == label.len);
    }

    // An empty text has one place.
    {
        Rope empty = rope_empty(&pool);
        CHECK(at_is(empty, 0, LSP_ENCODING_UTF16, 0, 0));
        CHECK(lsp_position_offset(empty, (LspPosition){0, 5}, LSP_ENCODING_UTF8) == 0);
        CHECK(lsp_position_offset(empty, (LspPosition){3, 0}, LSP_ENCODING_UTF16) == 0);
    }
    rope_release(&r);
    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
}
