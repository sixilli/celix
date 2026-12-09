// Key: one key press, and the notation for writing keys down.
//
// The notation is used everywhere a key is shown or read: config.toml,
// which-key hints, the keymap reference and error messages.
//
//   a  A  ;  é         a character key is written as itself
//   space  minus        names for the two characters that would be confusing
//   enter tab backspace esc
//   up down left right home end pageup pagedown insert del
//   f1 ... f24
//   C-x  A-x  S-tab  W-x   modifiers: Ctrl, Alt, Shift, Super ("Windows" key)
//   C-A-del                 several modifiers, always in the order C A S W
//
// Shift is part of the character for letters: Shift+a is written `A`, never
// `S-a`. Shift is written out only where there is no shifted character to
// name: `S-tab`, `S-left`, `S-f5`.
#ifndef CELIX_CORE_KEY_H
#define CELIX_CORE_KEY_H

#include "base/base.h"
#include "core/strbuf.h"

// A key is a Unicode code point for character keys, or one of these,
// which are numbered from above every code point.
#define KEY_SPECIAL_BASE 0x110000

enum {
    KEY_ENTER = KEY_SPECIAL_BASE,
    KEY_TAB,
    KEY_BACKSPACE,
    KEY_ESC,
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_INSERT,
    KEY_DELETE,
    KEY_BEGIN, // the middle of the keypad (5) with Num Lock off
    KEY_F1 // KEY_F1 + (n - 1) is Fn, up to KEY_F_COUNT
};

// Function keys are numbered from KEY_F1; the special keys end after them.
#define KEY_F_COUNT 24
#define KEY_SPECIAL_END (KEY_F1 + KEY_F_COUNT)

enum {
    KEY_MOD_CTRL = 1 << 0,
    KEY_MOD_ALT = 1 << 1,
    KEY_MOD_SHIFT = 1 << 2,
    KEY_MOD_SUPER = 1 << 3
};

typedef struct Key {
    u32 code;
    u32 mods; // KEY_MOD_* bits
} Key;

static inline Key key_new(u32 code, u32 mods) {
    Key k = {code, mods};
    return k;
}

static inline bool key_eq(Key a, Key b) {
    return a.code == b.code && a.mods == b.mods;
}

static inline bool key_is_char(Key k) {
    return k.code < KEY_SPECIAL_BASE;
}

// Puts a key in the one form the rest of the editor uses, so that the same
// key always compares equal however the terminal reported it: Shift plus a
// lower-case ASCII letter becomes the upper-case letter without Shift.
Key key_normalize(Key k);

// Reads one key in the notation above. Modifier prefixes and key names are
// case-sensitive as shown. CX_ERR_INVALID_ARG if `text` is not a key.
MUST_CHECK Status key_parse(Str text, Key *out);

// Reads the keys of `text` from byte `at`, written in the notation above and
// separated by spaces, into `out`, which holds `cap`. `*out_count` is how many
// there are, 0 on failure. CX_ERR_INVALID_ARG if a word is not a key,
// CX_ERR_OVERFLOW if there are more than `cap`; `*out_bad` is that word,
// viewing `text`, and empty on success.
MUST_CHECK Status key_parse_sequence(Str text, isize at, Key *out, isize cap, isize *out_count,
                                     Str *out_bad);

// Appends the notation for `k` (normalised) to `out`. Parsing the result
// gives back the same key.
MUST_CHECK Status key_format(Key k, StrBuf *out);

// Appends the notation for each of the `count` keys, one space between
// neighbours and none before the first, whatever `out` already holds.
MUST_CHECK Status key_format_sequence(const Key *keys, isize count, StrBuf *out);

#endif
