#include "core/reflow.h"

#include "core/str.h"

#include "test.h"

static bool reflows_to(Str text, isize width, Str eol, const char *want) {
    Arena a;
    Str out;
    bool ok;
    if (arena_init(&a, MB(1)) != CX_OK) return false;
    ok = reflow_text(&a, text, width, (TextColumns){4, false}, eol, &out) == CX_OK &&
         str_eq(out, str_from_cstr(want));
    if (!ok) fprintf(stderr, "  reflowed to \"%.*s\"\n", (int)out.len, (const char *)out.ptr);
    arena_destroy(&a);
    return ok;
}

void test_reflow(void) {
    Str lf = S("\n");
    // Filled greedily; the break after a word that just fits.
    CHECK(reflows_to(S("aa bb cc dd ee"), 8, lf, "aa bb cc\ndd ee"));
    CHECK(reflows_to(S("aa bb cc\ndd"), 20, lf, "aa bb cc dd"));
    CHECK(reflows_to(S("aa  bb\t cc"), 20, lf, "aa bb cc"));
    // A word wider than the room stands alone.
    CHECK(reflows_to(S("a bbbbbbbbbb c"), 5, lf, "a\nbbbbbbbbbb\nc"));
    // Blank lines separate paragraphs and stay; so does a final line break.
    CHECK(reflows_to(S("aa\nbb\n\ncc\ndd\n"), 20, lf, "aa bb\n\ncc dd\n"));
    // The first line's indentation is kept on each line; a tab counts to
    // the next stop.
    CHECK(reflows_to(S("  aa bb cc"), 7, lf, "  aa bb\n  cc"));
    CHECK(reflows_to(S("\taa bb"), 7, lf, "\taa\n\tbb"));
    // Width is in columns: a wide character counts 2.
    CHECK(reflows_to(S("\xE6\x97\xA5\xE6\x97\xA5 \xE6\x97\xA5 a"), 7, lf,
                     "\xE6\x97\xA5\xE6\x97\xA5 \xE6\x97\xA5\na"));
    // Lines are read as ending either way and written as asked.
    CHECK(reflows_to(S("aa\r\nbb\r\n\ncc dd"), 5, S("\r\n"), "aa bb\r\n\r\ncc dd"));
    CHECK(reflows_to(S(""), 20, lf, ""));
}
