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
    }

    CHECK(str_starts_with(S("edit 42"), S("edit")) && str_starts_with(S("edit"), S("edit")));
    CHECK(str_starts_with(S("edit"), S("")) && str_starts_with((Str){0}, (Str){0}));
    CHECK(!str_starts_with(S("edit"), S("edit 42")) && !str_starts_with(S("edit"), S("eda")));
    CHECK(str_eq_ascii_case(S("Content-Length"), S("content-LENGTH")) && str_eq_ascii_case(S(""), S("")));
    CHECK(!str_eq_ascii_case(S(".exe"), S(".ex")) && !str_eq_ascii_case(S("a["), S("a{")));
    CHECK(str_ascii_lower('Q') == 'q' && str_ascii_lower('q') == 'q');
    CHECK(str_ascii_lower('[') == '[');
    CHECK(str_ascii_lower(0xC3) == 0xC3);
    CHECK(str_hex_digit('0') == 0 && str_hex_digit('a') == 10 && str_hex_digit('F') == 15);
    CHECK(str_hex_digit('g') == -1 && str_hex_digit('/') == -1 && str_hex_digit(0xE9) == -1);
    {
        Str list = S("  ab c  d ");
        isize at = 0;
        CHECK(str_eq(str_next_word(list, &at), S("ab")) && at == 4);
        CHECK(str_eq(str_next_word(list, &at), S("c")));
        CHECK(str_eq(str_next_word(list, &at), S("d")));
        CHECK(str_next_word(list, &at).len == 0 && at == list.len);
        CHECK(str_has_word(list, S("c")) && !str_has_word(list, S("a")));
        CHECK(!str_has_word(list, S("")) && !str_has_word(S(""), S("a")));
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
