#include "core/autopair.h"

#include "core/text.h"
#include "core/utf8.h"

// The closer of the pair `ch` opens, 0 if it opens none. `*closes` is set if
// `ch` is the closer of a pair whose opener is another character.
static u32 pair_scan(Str pairs, u32 ch, bool *closes) {
    u32 found = 0;
    isize at = 0;
    *closes = false;
    while (at < pairs.len) {
        Utf8Decoded open = utf8_decode(pairs, at);
        Utf8Decoded close = utf8_decode(pairs, at + open.len);
        if (open.codepoint == ch && found == 0) found = close.codepoint;
        if (close.codepoint == ch && open.codepoint != ch) *closes = true;
        at += open.len + close.len;
    }
    return found;
}

u32 autopair_closer(Str pairs, u32 opener) {
    bool closes;
    return pair_scan(pairs, opener, &closes);
}

AutoPairAction autopair_typed(Str pairs, u32 before, u32 typed, u32 after) {
    bool typed_closes, after_closes;
    u32 closer = pair_scan(pairs, typed, &typed_closes);
    bool quote = closer == typed;
    bool room;
    (void)pair_scan(pairs, after, &after_closes);
    room = after == 0 || after_closes || text_char_class(after) == CHAR_SPACE ||
           text_char_class(after) == CHAR_EOL;
    if (typed == after && (quote || typed_closes)) return AUTOPAIR_OVER;
    if (closer == 0 || !room) return AUTOPAIR_INSERT;
    if (quote && before != 0 && text_char_class(before) == CHAR_WORD) return AUTOPAIR_INSERT;
    return AUTOPAIR_PAIR;
}
