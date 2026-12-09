#include "core/autopair.h"

#include "core/text.h"

u32 autopair_closer(u32 opener) {
    switch (opener) {
    case '(': return ')';
    case '[': return ']';
    case '{': return '}';
    case '"':
    case '\'':
    case '`': return opener;
    default: return 0;
    }
}

AutoPairAction autopair_typed(u32 before, u32 typed, u32 after) {
    u32 closer = autopair_closer(typed);
    bool quote = closer == typed;
    bool room = after == 0 || after == ')' || after == ']' || after == '}' ||
                text_char_class(after) == CHAR_SPACE || text_char_class(after) == CHAR_EOL;
    if (typed == after && (quote || typed == ')' || typed == ']' || typed == '}')) {
        return AUTOPAIR_OVER;
    }
    if (closer == 0 || !room) return AUTOPAIR_INSERT;
    if (quote && before != 0 && text_char_class(before) == CHAR_WORD) return AUTOPAIR_INSERT;
    return AUTOPAIR_PAIR;
}
