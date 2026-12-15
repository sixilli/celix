#include "core/autopair.h"

#include "test.h"

void test_autopair(void) {
    static const Str D = S_INIT(AUTOPAIR_DEFAULT_PAIRS);
    Str angle = S("<>\"\"");
    CHECK(autopair_closer(D, '(') == ')' && autopair_closer(D, '`') == '`');
    CHECK(autopair_closer(D, ')') == 0);

    // Openers pair before nothing, blanks and closers; not before a word.
    CHECK(autopair_typed(D, 'a', '(', 0) == AUTOPAIR_PAIR);
    CHECK(autopair_typed(D, 0, '[', ' ') == AUTOPAIR_PAIR);
    CHECK(autopair_typed(D, 'x', '{', '\n') == AUTOPAIR_PAIR);
    CHECK(autopair_typed(D, '(', '(', ')') == AUTOPAIR_PAIR);
    CHECK(autopair_typed(D, ' ', '(', 'f') == AUTOPAIR_INSERT);
    CHECK(autopair_typed(D, ' ', '(', ',') == AUTOPAIR_INSERT);

    // Quotes likewise, and not straight after a word character.
    CHECK(autopair_typed(D, ' ', '"', 0) == AUTOPAIR_PAIR);
    CHECK(autopair_typed(D, '(', '\'', ')') == AUTOPAIR_PAIR);
    CHECK(autopair_typed(D, 'n', '\'', 't') == AUTOPAIR_INSERT);
    CHECK(autopair_typed(D, 'n', '\'', ' ') == AUTOPAIR_INSERT);

    // A closer, or a quote, already next is typed over.
    CHECK(autopair_typed(D, '(', ')', ')') == AUTOPAIR_OVER);
    CHECK(autopair_typed(D, 'a', '"', '"') == AUTOPAIR_OVER);
    CHECK(autopair_typed(D, 'a', ')', 0) == AUTOPAIR_INSERT);
    CHECK(autopair_typed(D, 'a', '(', '(') == AUTOPAIR_INSERT);

    // The pairs are those given: angle brackets here, and no parentheses.
    CHECK(autopair_closer(angle, '<') == '>' && autopair_closer(angle, '(') == 0);
    CHECK(autopair_typed(angle, ' ', '<', 0) == AUTOPAIR_PAIR);
    CHECK(autopair_typed(angle, ' ', '(', 0) == AUTOPAIR_INSERT);
    CHECK(autopair_typed(angle, '<', '>', '>') == AUTOPAIR_OVER);
    CHECK(autopair_typed(angle, ' ', '<', '>') == AUTOPAIR_PAIR);

    // Anything else is just itself.
    CHECK(autopair_typed(D, ' ', 'x', 'x') == AUTOPAIR_INSERT);
}
