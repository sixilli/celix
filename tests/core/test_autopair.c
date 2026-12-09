#include "core/autopair.h"

#include "test.h"

void test_autopair(void) {
    CHECK(autopair_closer('(') == ')' && autopair_closer('`') == '`' && autopair_closer(')') == 0);

    // Openers pair before nothing, blanks and closers; not before a word.
    CHECK(autopair_typed('a', '(', 0) == AUTOPAIR_PAIR);
    CHECK(autopair_typed(0, '[', ' ') == AUTOPAIR_PAIR);
    CHECK(autopair_typed('x', '{', '\n') == AUTOPAIR_PAIR);
    CHECK(autopair_typed('(', '(', ')') == AUTOPAIR_PAIR);
    CHECK(autopair_typed(' ', '(', 'f') == AUTOPAIR_INSERT);
    CHECK(autopair_typed(' ', '(', ',') == AUTOPAIR_INSERT);

    // Quotes likewise, and not straight after a word character.
    CHECK(autopair_typed(' ', '"', 0) == AUTOPAIR_PAIR);
    CHECK(autopair_typed('(', '\'', ')') == AUTOPAIR_PAIR);
    CHECK(autopair_typed('n', '\'', 't') == AUTOPAIR_INSERT);
    CHECK(autopair_typed('n', '\'', ' ') == AUTOPAIR_INSERT);

    // A closer, or a quote, already next is typed over.
    CHECK(autopair_typed('(', ')', ')') == AUTOPAIR_OVER);
    CHECK(autopair_typed('a', '"', '"') == AUTOPAIR_OVER);
    CHECK(autopair_typed('a', ')', 0) == AUTOPAIR_INSERT);
    CHECK(autopair_typed('a', '(', '(') == AUTOPAIR_INSERT);

    // Anything else is just itself.
    CHECK(autopair_typed(' ', 'x', 'x') == AUTOPAIR_INSERT);
}
