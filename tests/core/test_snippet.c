#include "core/snippet.h"

#include "core/str.h"
#include "core/strbuf.h"

#include "test.h"

// True if `snippet` puts in `want`, with its tab stops at `stops`: each place
// as "number:from-to", in the order they are visited, separated by spaces.
static bool puts_in(Arena *a, const char *snippet, const char *want, const char *stops) {
    Snippet s;
    StrBuf places;
    isize i;
    bool ok;
    if (snippet_parse(a, str_from_cstr(snippet), &s) != CX_OK) return false;
    strbuf_init(&places, a);
    for (i = 0; i < s.count; i++) {
        const SnippetStop *stop = &s.stops[i];
        if (strbuf_appendf(&places, "%s%d:%d-%d", i ? " " : "", (int)stop->number, (int)stop->from,
                           (int)stop->to) != CX_OK) {
            return false;
        }
    }
    ok = str_eq(s.text, str_from_cstr(want)) && str_eq(strbuf_str(&places), str_from_cstr(stops));
    if (!ok) {
        fprintf(stderr, "  \"%s\" put in \"%.*s\", stops \"%.*s\"\n", snippet, (int)s.text.len,
                (const char *)s.text.ptr, (int)places.len, (const char *)places.ptr);
    }
    return ok;
}

void test_snippet(void) {
    Arena a;
    CHECK(arena_init(&a, MB(1)) == CX_OK);

    // Tab stops out and their places kept, by number with $0 last; the end
    // is the last when there is no $0.
    CHECK(puts_in(&a, "plain", "plain", "0:5-5"));
    CHECK(puts_in(&a, "f($1)$0", "f()", "1:2-2 0:3-3"));
    CHECK(puts_in(&a, "a$0b", "ab", "0:1-1"));
    CHECK(puts_in(&a, "x${2}y${1}z", "xyz", "1:2-2 2:1-1 0:3-3"));
    CHECK(puts_in(&a, "$10$2", "", "2:0-0 10:0-0 0:0-0"));
    // Placeholders as their text, nested ones too, each a stop over its text.
    CHECK(puts_in(&a, "snip(${1:first}, $2)$0", "snip(first, )", "1:5-10 2:12-12 0:13-13"));
    CHECK(puts_in(&a, "${1:a ${2:b} c}d", "a b cd", "1:0-5 2:2-3 0:6-6"));
    // A number written twice has both places, the later with the first's text.
    CHECK(puts_in(&a, "${1:x} = $1;", "x = x;", "1:0-1 1:4-5 0:6-6"));
    CHECK(puts_in(&a, "${1:ab}${2:c}${1}$2$0", "abcabc", "1:0-2 1:3-5 2:2-3 2:5-6 0:6-6"));
    CHECK(puts_in(&a, "$1 ${1:x}", " x", "1:0-0 1:1-2 0:2-2"));
    // The first of a choice; variables by their defaults, else their names.
    CHECK(puts_in(&a, "${1|one,t\\,wo|}!", "one!", "1:0-3 0:4-4"));
    CHECK(puts_in(&a, "${1|\\,x,y|}", ",x", "1:0-2 0:2-2"));
    CHECK(puts_in(&a, "$TM_FILENAME ${CLIP:none} ${YEAR} ${NAME/(.*)/$1/g}",
                  "TM_FILENAME none YEAR NAME", "0:26-26"));
    // Escapes undone; what is not snippet syntax is text.
    CHECK(puts_in(&a, "\\$1 \\} \\\\ \\x", "$1 } \\ \\x", "0:9-9"));
    CHECK(puts_in(&a, "a $ b $", "a $ b $", "0:7-7"));
    CHECK(puts_in(&a, "${ ${1 ${x", "${ ${1 ${x", "0:10-10"));
    CHECK(puts_in(&a, "}{", "}{", "0:2-2"));
    // Never closed: text, but for what it holds that is closed.
    CHECK(puts_in(&a, "${1:a ${2:b} c", "${1:a b c", "2:6-7 0:9-9"));
    CHECK(puts_in(&a, "${1|a,b", "${1|a,b", "0:7-7"));
    CHECK(puts_in(&a, "${1:${2:${3:x", "${1:${2:${3:x", "0:13-13"));
    arena_destroy(&a);
}
