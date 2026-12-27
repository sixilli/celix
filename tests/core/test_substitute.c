#include "core/substitute.h"

#include "core/str.h"
#include "core/strbuf.h"

#include "test.h"

// Parses `line` with the cursor on line 3 of 10 (counting from 0, 2 and 9)
// and writes what came of it as "lines|pattern|parts|flags", where lines is
// "sel" or "first-last", each part is its text, "\N" for group N or "\n"
// for a line break, and flags are those set of "g", "i", "I"; or the error.
static bool parses_to(const char *line, const char *want) {
    Arena a;
    Substitute s;
    Err err = {0};
    StrBuf out;
    Status st;
    isize i;
    bool ok;
    if (arena_init(&a, MB(1)) != CX_OK) return false;
    strbuf_init(&out, &a);
    CHECK(substitute_is_command(str_from_cstr(line)));
    st = substitute_parse(&a, str_from_cstr(line), 2, 9, &s, &err);
    if (st != CX_OK) {
        ok = strbuf_appendf(&out, "error: %s", err.msg) == CX_OK;
    } else if (s.selections) {
        ok = strbuf_append(&out, S("sel|")) == CX_OK;
    } else {
        ok = strbuf_appendf(&out, "%d-%d|", (int)s.first_line, (int)s.last_line) == CX_OK;
    }
    if (st == CX_OK) {
        ok = ok && strbuf_appendf(&out, "%.*s|", (int)s.pattern.len, (const char *)s.pattern.ptr) ==
                       CX_OK;
        for (i = 0; ok && i < s.part_count; i++) {
            const SubstitutePart *p = &s.parts[i];
            if (p->group == SUBSTITUTE_TEXT) {
                ok = strbuf_append(&out, p->text) == CX_OK;
            } else if (p->group == SUBSTITUTE_LINE_BREAK) {
                ok = strbuf_append(&out, S("\\n")) == CX_OK;
            } else {
                ok = strbuf_appendf(&out, "\\%d", (int)p->group) == CX_OK;
            }
        }
        ok = ok && strbuf_appendf(&out, "|%s%s", s.every ? "g" : "",
                                  s.letter_case == SUBSTITUTE_CASE_IGNORE  ? "i"
                                  : s.letter_case == SUBSTITUTE_CASE_MATCH ? "I"
                                                                           : "") == CX_OK;
    }
    ok = ok && str_eq(strbuf_str(&out), str_from_cstr(want));
    if (!ok) fprintf(stderr, "  '%s' gave \"%.*s\"\n", line, (int)out.len, (const char *)out.ptr);
    arena_destroy(&a);
    return ok;
}

void test_substitute(void) {
    // Which lines.
    CHECK(parses_to("s/a/b/", "sel|a|b|"));
    CHECK(parses_to("'<,'>s/a/b/", "sel|a|b|"));
    CHECK(parses_to("%s/a/b/", "0-9|a|b|"));
    CHECK(parses_to("4s/a/b/", "3-3|a|b|"));
    CHECK(parses_to("5,2substitute/a/b/", "1-4|a|b|")); // swapped
    CHECK(parses_to(".,$s/a/b/", "2-9|a|b|"));
    CHECK(parses_to("11s/a/b/", "error: line 11 is past the last line, 10"));
    CHECK(parses_to("1,%s/a/b/",
                    "error: '1,%' is not a range: use %, '<,'>, line numbers, '.' or '$'"));

    // The parts, and other delimiters; the last delimiter may be left out.
    CHECK(parses_to("s#a/b#c/d#g", "sel|a/b|c/d|g"));
    CHECK(parses_to("s/a\\/b/c\\/d", "sel|a\\/b|c/d|"));
    CHECK(parses_to("s/(\\w+) (\\w+)/\\2 & \\1\\n\\&\\\\\\t\\x",
                    "sel|(\\w+) (\\w+)|\\2 \\0 \\1\\n&\\\t"
                    "x|"));
    CHECK(parses_to("s/a", "sel|a||"));
    CHECK(parses_to("s//b/Ig", "sel||b|gI"));
    CHECK(parses_to("s/a/b/i", "sel|a|b|i"));

    // What is not one.
    CHECK(parses_to("s", "error: s needs a pattern: s/pattern/replacement/flags"));
    CHECK(parses_to("s a b", "error: ' ' cannot separate the parts of s: use '/'"));
    CHECK(parses_to("s/a/b/c",
                    "error: s cannot ask before each change: select the matches with 's' instead"));
    CHECK(parses_to("s/a/b/gx", "error: 'x' is not a flag of s: g, i or I"));
    CHECK(!substitute_is_command(S("set tab-width 4")));
    CHECK(!substitute_is_command(S("sort")));
    CHECK(!substitute_is_command(S("5")));
    CHECK(!substitute_is_command(S("%")));
    CHECK(substitute_is_command(S("s|a|b")));
}
