#include "core/line_edit.h"

#include "core/str.h"

#include "test.h"

static bool line_is(const LineEdit *e, const char *want, isize cursor) {
    bool ok = str_eq(line_edit_text(e), str_from_cstr(want)) && e->cursor == cursor;
    if (!ok) {
        fprintf(stderr, "  line is \"%.*s\", cursor %d\n", (int)e->len, (const char *)e->buf,
                (int)e->cursor);
    }
    return ok;
}

void test_line_edit(void) {
    u8 buf[16];
    LineEdit e;

    line_edit_init(&e, buf, (isize)sizeof buf);
    CHECK(line_is(&e, "", 0));

    // Typing goes in at the cursor.
    CHECK(line_edit_insert(&e, S("wd")) == CX_OK);
    line_edit_move(&e, LINE_EDIT_CLUSTER_BACK);
    CHECK(line_edit_insert(&e, S("q")) == CX_OK && line_is(&e, "wqd", 2));
    // What does not fit is refused whole.
    CHECK(line_edit_insert(&e, S("0123456789abcdef")) == CX_ERR_OVERFLOW && line_is(&e, "wqd", 2));

    // Replacing a part: what it gives back counts towards the room.
    CHECK(line_edit_replace(&e, 1, 2, S("rite")) == CX_OK && line_is(&e, "writed", 5));
    CHECK(line_edit_replace(&e, 0, 6, S("0123456789abcdef")) == CX_OK &&
          line_is(&e, "0123456789abcdef", 16));
    CHECK(line_edit_replace(&e, 0, 1, S("xy")) == CX_ERR_OVERFLOW &&
          line_is(&e, "0123456789abcdef", 16));
    CHECK(line_edit_replace(&e, 0, 16, S("wqd")) == CX_OK);
    line_edit_move(&e, LINE_EDIT_CLUSTER_BACK);

    // Moving: nowhere to go is no move. Clusters, not bytes or code points:
    // "e" with a combining acute, and a wide character.
    line_edit_move(&e, LINE_EDIT_END);
    line_edit_move(&e, LINE_EDIT_CLUSTER_FORWARD);
    CHECK(line_is(&e, "wqd", 3));
    line_edit_move(&e, LINE_EDIT_START);
    line_edit_move(&e, LINE_EDIT_CLUSTER_BACK);
    CHECK(line_is(&e, "wqd", 0));
    line_edit_clear(&e);
    CHECK(line_edit_insert(&e, S("e\xCC\x81\xE6\x97\xA5")) == CX_OK);
    line_edit_move(&e, LINE_EDIT_CLUSTER_BACK);
    CHECK(e.cursor == 3);
    line_edit_move(&e, LINE_EDIT_CLUSTER_BACK);
    CHECK(e.cursor == 0);
    line_edit_delete(&e, LINE_EDIT_CLUSTER_FORWARD);
    CHECK(line_is(&e, "\xE6\x97\xA5", 0));

    // Deleting a word back: blanks, then one kind of character.
    line_edit_clear(&e);
    CHECK(line_edit_insert(&e, S(":o src/a.c  ")) == CX_OK);
    line_edit_delete(&e, LINE_EDIT_WORD_BACK);
    CHECK(line_is(&e, ":o src/a.", 9));
    line_edit_delete(&e, LINE_EDIT_WORD_BACK);
    CHECK(line_is(&e, ":o src/a", 8));
    line_edit_move(&e, LINE_EDIT_CLUSTER_BACK);
    line_edit_delete(&e, LINE_EDIT_WORD_BACK);
    CHECK(line_is(&e, ":o srca", 6));
    line_edit_delete(&e, LINE_EDIT_END);
    CHECK(line_is(&e, ":o src", 6));

    // Fitting into a row: the tail with the cursor at the end, the part
    // shown kept while the cursor stays in it, and all of it once it fits.
    line_edit_clear(&e);
    CHECK(line_edit_insert(&e, S("abcdefghij")) == CX_OK);
    CHECK(line_edit_fit(&e, 4, false) == 3 && e.scroll == 7);
    line_edit_move(&e, LINE_EDIT_CLUSTER_BACK);
    CHECK(line_edit_fit(&e, 4, false) == 2 && e.scroll == 7);
    line_edit_move(&e, LINE_EDIT_START);
    CHECK(line_edit_fit(&e, 4, false) == 0 && e.scroll == 0);
    line_edit_move(&e, LINE_EDIT_CLUSTER_FORWARD);
    CHECK(line_edit_fit(&e, 4, false) == 1 && e.scroll == 0);
    line_edit_move(&e, LINE_EDIT_END);
    line_edit_fit(&e, 4, false);
    line_edit_delete(&e, LINE_EDIT_WORD_BACK);
    CHECK(line_edit_fit(&e, 4, false) == 0 && e.scroll == 0);
    // A wide character is never cut: the cursor after it needs three
    // columns.
    CHECK(line_edit_insert(&e, S("a\xE6\x97\xA5")) == CX_OK);
    CHECK(line_edit_fit(&e, 3, false) == 2 && e.scroll == 1);
}
