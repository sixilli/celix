#include "core/virtual_text.h"

#include "test.h"

void test_virtual_text(void) {
    static const VirtualText ITEMS[] = {{2, 1, 0, S_INIT("a")},
                                        {2, 3, 0, S_INIT("bcd")},
                                        {5, 2, 0, S_INIT("ef")},
                                        {40, 1, 0, S_INIT("g")}};
    VirtualTexts v = {ITEMS, 4};
    isize index = -1;

    CHECK(virtual_text_first(&v, 0) == 0 && virtual_text_first(&v, 3) == 2);
    CHECK(virtual_text_first(&v, 41) == 4 && virtual_text_first(NULL, 3) == 0);

    // Forward, from where the last call left off, and back or far, by search.
    CHECK(virtual_text_at(&v, 0, &index) == 0 && index == 0);
    CHECK(virtual_text_at(&v, 2, &index) == 4 && index == 0);
    CHECK(virtual_text_at(&v, 3, &index) == 0 && index == 2);
    CHECK(virtual_text_at(&v, 5, &index) == 2 && index == 2);
    CHECK(virtual_text_at(&v, 2, &index) == 4 && index == 0);
    CHECK(virtual_text_at(&v, 40, &index) == 1 && index == 3);
    CHECK(virtual_text_at(&v, 99, &index) == 0 && index == 4);
    index = -1;
    CHECK(virtual_text_at(NULL, 2, &index) == 0 && index == 0);

    CHECK(virtual_text_columns_in(&v, 0, 6) == 6 && virtual_text_columns_in(&v, 3, 40) == 2);
    CHECK(virtual_text_columns_in(&v, 6, 40) == 0 && virtual_text_columns_in(NULL, 0, 9) == 0);

    // A label as drawn: controls and bad bytes stand in, the widthless go,
    // and what is too long is cut to end in an ellipsis within the maximum.
    {
        Arena a;
        StrBuf out;
        i32 columns;
        CHECK(arena_init(&a, MB(1)) == CX_OK);
        strbuf_init(&out, &a);
        CHECK(virtual_text_append_label(&out, S("a\nb\xFF" "c"), 20, false, &columns) == CX_OK);
        CHECK(str_eq(strbuf_str(&out), S("a b\xEF\xBF\xBD" "c")) && columns == 5);
        strbuf_clear(&out);
        CHECK(virtual_text_append_label(&out, S("abcdefgh"), 5, false, &columns) == CX_OK);
        CHECK(str_eq(strbuf_str(&out), S("abcd\xE2\x80\xA6")) && columns == 5);
        strbuf_clear(&out);
        CHECK(virtual_text_append_label(&out, S(""), 5, false, &columns) == CX_OK && columns == 0);
        arena_destroy(&a);
    }
}
