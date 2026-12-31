#include "core/str.h"

#include "test.h"

void test_str(void) {
    Arena a;
    Str copy, joined;
    char *cstr;

    CHECK(arena_init(&a, MB(1)) == CX_OK);

    CHECK(str_copy(&a, S("hello"), &copy) == CX_OK);
    CHECK(str_eq(copy, S("hello")));
    CHECK(str_copy(&a, S(""), &copy) == CX_OK);
    CHECK(copy.len == 0);

    CHECK(str_to_cstr(&a, S("hello"), &cstr) == CX_OK);
    CHECK(cstr && strcmp(cstr, "hello") == 0);
    CHECK(str_to_cstr(&a, S(""), &cstr) == CX_OK);
    CHECK(cstr && cstr[0] == 0);

    CHECK(str_concat(&a, S("foo"), S("bar"), &joined) == CX_OK);
    CHECK(str_eq(joined, S("foobar")));
    CHECK(str_concat(&a, S(""), S("bar"), &joined) == CX_OK);
    CHECK(str_eq(joined, S("bar")));

    {
        Str parts[3] = {S_INIT("a"), S_INIT(""), S_INIT("cd")};
        CHECK(str_join(&a, parts, 3, S(", "), &joined) == CX_OK);
        CHECK(str_eq(joined, S("a, , cd")));
        CHECK(str_join(&a, parts, 1, S(", "), &joined) == CX_OK && str_eq(joined, S("a")));
        CHECK(str_join(&a, parts, 3, S(""), &joined) == CX_OK && str_eq(joined, S("acd")));
        CHECK(str_join(&a, parts, 0, S(", "), &joined) == CX_OK && joined.len == 0);
        CHECK(str_repeat(&a, S("ab"), 3, &joined) == CX_OK && str_eq(joined, S("ababab")));
        CHECK(str_repeat(&a, S("ab"), 0, &joined) == CX_OK && joined.len == 0);
        CHECK(str_repeat(&a, S("ab"), PTRDIFF_MAX, &joined) == CX_ERR_OVERFLOW && joined.len == 0);
    }

    CHECK(str_eq(str_trim(S(" \t a b\r\n")), S("a b")) && str_trim(S(" \n")).len == 0);
    CHECK(str_compare(S("a"), S("b")) < 0 && str_compare(S("b"), S("a")) > 0);
    CHECK(str_compare(S("ab"), S("ab")) == 0 && str_compare(S(""), S("")) == 0);
    CHECK(str_compare(S("ab"), S("abc")) < 0 && str_compare(S("abc"), S("")) > 0);
    CHECK(str_compare(S("\xC3\xA9"), S("z")) > 0);

    CHECK(str_starts_with(S("edit 42"), S("edit")) && str_starts_with(S("edit"), S("edit")));
    CHECK(str_starts_with(S("edit"), S("")) && str_starts_with((Str){0}, (Str){0}));
    CHECK(!str_starts_with(S("edit"), S("edit 42")) && !str_starts_with(S("edit"), S("eda")));
    CHECK(str_ends_with(S("a\r\n"), S("\r\n")) && str_ends_with(S("ab"), S("")));
    CHECK(str_ends_with((Str){0}, (Str){0}) && !str_ends_with(S("\n"), S("\r\n")));
    CHECK(!str_ends_with(S("ab"), S("a")));
    CHECK(str_find(S("a, b, c"), S("b")) == 3 && str_find(S("a, b"), S("")) == 0);
    CHECK(str_find(S("a, b"), S("b, ")) == -1 && str_find((Str){0}, S("a")) == -1);
    CHECK(str_find((Str){0}, (Str){0}) == 0);
    CHECK(str_find_ascii_case(S("Toggle-Option"), S("le")) == 4);
    CHECK(str_find_ascii_case(S("clear-register"), S("LE")) == 1);
    CHECK(str_find_ascii_case(S("abc"), S("")) == 0 && str_find_ascii_case(S("ab"), S("abc")) == -1);
    CHECK(str_find_ascii_case((Str){0}, S("a")) == -1 && str_find_ascii_case((Str){0}, (Str){0}) == 0);
    CHECK(str_compare(S("ab"), S("abc")) < 0 && str_compare(S("b"), S("abc")) > 0);
    CHECK(str_compare(S("abc"), S("abc")) == 0 && str_compare((Str){0}, S("")) == 0);
    CHECK(str_eq_ascii_case(S("Content-Length"), S("content-LENGTH")) && str_eq_ascii_case(S(""), S("")));
    CHECK(!str_eq_ascii_case(S(".exe"), S(".ex")) && !str_eq_ascii_case(S("a["), S("a{")));
    CHECK(str_ascii_lower('Q') == 'q' && str_ascii_lower('q') == 'q');
    CHECK(str_ascii_lower('[') == '[');
    CHECK(str_ascii_lower(0xC3) == 0xC3);
    CHECK(str_hex_digit('0') == 0 && str_hex_digit('a') == 10 && str_hex_digit('F') == 15);
    CHECK(str_hex_digit('g') == -1 && str_hex_digit('/') == -1 && str_hex_digit(0xE9) == -1);
    {
        StrSplit it = str_split(S("a,,bc,"), S(","));
        Str piece;
        CHECK(str_split_next(&it, &piece) && str_eq(piece, S("a")));
        CHECK(str_split_next(&it, &piece) && piece.len == 0);
        CHECK(str_split_next(&it, &piece) && str_eq(piece, S("bc")));
        CHECK(str_split_next(&it, &piece) && piece.len == 0);
        CHECK(!str_split_next(&it, &piece) && piece.len == 0);
        it = str_split(S(""), S("::"));
        CHECK(str_split_next(&it, &piece) && piece.len == 0 && !str_split_next(&it, &piece));
        it = str_split(S("x::y:z"), S("::"));
        CHECK(str_split_next(&it, &piece) && str_eq(piece, S("x")));
        CHECK(str_split_next(&it, &piece) && str_eq(piece, S("y:z")) && !str_split_next(&it, &piece));
    }
    {
        Str list = S("  ab c  d ");
        isize at = 0;
        CHECK(str_eq(str_next_word(list, &at), S("ab")) && at == 4);
        CHECK(str_eq(str_next_word(list, &at), S("c")));
        CHECK(str_eq(str_next_word(list, &at), S("d")));
        CHECK(str_next_word(list, &at).len == 0 && at == list.len);
        CHECK(str_has_word(list, S("c")) && !str_has_word(list, S("a")));
        CHECK(!str_has_word(list, S("")) && !str_has_word(S(""), S("a")));
        CHECK(str_has_word_ascii_case(list, S("AB")) && !str_has_word_ascii_case(list, S("A")));
        CHECK(!str_has_word_ascii_case(list, S("")));
        at = 0;
        list = S("a\r\nb\tc");
        CHECK(str_eq(str_next_word(list, &at), S("a")) && str_eq(str_next_word(list, &at), S("b")));
        CHECK(str_eq(str_next_word(list, &at), S("c")));
    }
    CHECK(!str_eq_ascii_case(S("caf\xC3\xA9"), S("CAF\xC3\x89"))); // only ASCII letters
    CHECK(!str_starts_with(S(""), S("e")));

    // Failure leaves the out-parameter empty.
    arena_destroy(&a);
    CHECK(arena_init(&a, KB(64)) == CX_OK);
    CHECK(arena_push(&a, KB(64), 1) != NULL);
    copy = S("stale");
    CHECK(str_copy(&a, S("hello"), &copy) == CX_ERR_OOM);
    CHECK(copy.len == 0 && copy.ptr == NULL);

    arena_destroy(&a);
}
