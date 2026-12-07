#include "core/glob.h"

#include "core/utf8.h"

// How many attempts one match may make. Several stars in a pattern can
// multiply the ways of trying it beyond all reason; a pattern has to be
// built for the purpose to need this many, and one that does simply fails
// to match.
#define GLOB_MAX_STEPS 20000

// Matches the bracket expression starting at p[*at] == '[' against `c`.
// On return `*at` is past the closing bracket. A '[' with no ']' is an
// ordinary character.
static bool match_class(Str p, isize *at, u32 c, bool *out_is_class) {
    isize i = *at + 1;
    bool negate = false, matched = false, first = true;
    if (i < p.len && (p.ptr[i] == '!' || p.ptr[i] == '^')) {
        negate = true;
        i++;
    }
    for (;;) {
        u32 lo, hi;
        Utf8Decoded d;
        if (i >= p.len) {
            *out_is_class = false; // unterminated
            return false;
        }
        if (p.ptr[i] == ']' && !first) break;
        first = false;
        if (p.ptr[i] == '\\' && i + 1 < p.len) i++;
        d = utf8_decode(p, i);
        lo = hi = d.codepoint;
        i += d.len;
        if (i + 1 < p.len && p.ptr[i] == '-' && p.ptr[i + 1] != ']') {
            i++;
            if (p.ptr[i] == '\\' && i + 1 < p.len) i++;
            d = utf8_decode(p, i);
            hi = d.codepoint;
            i += d.len;
        }
        if (c >= lo && c <= hi) matched = true;
    }
    *at = i + 1;
    *out_is_class = true;
    return matched != negate && c != '/';
}

static bool match_from(Str p, isize pi, Str t, isize ti, isize *steps);

// The pattern from a star at `pi` against the text from `ti`: "*" stops at
// a "/", "**" does not.
static bool match_star(Str p, isize pi, Str t, isize ti, isize *steps) {
    bool deep = pi + 1 < p.len && p.ptr[pi + 1] == '*';
    isize rest = pi + (deep ? 2 : 1);
    isize try_at;
    // "**/" also matches nothing at all: "**/a" matches "a".
    if (deep && rest < p.len && p.ptr[rest] == '/' && (pi == 0 || p.ptr[pi - 1] == '/') &&
        match_from(p, rest + 1, t, ti, steps)) {
        return true;
    }
    // Try every length for the star, shortest first.
    for (try_at = ti;; try_at++) {
        if (match_from(p, rest, t, try_at, steps)) return true;
        if (*steps > GLOB_MAX_STEPS) return false;
        if (try_at >= t.len || (!deep && t.ptr[try_at] == '/')) return false;
    }
}

// One step that is not a star: the pattern at `*pi` against one character
// of the text at `*ti`, which must be there. Both move past what matched.
static bool match_one(Str p, isize *pi, Str t, isize *ti) {
    u8 pc = p.ptr[*pi];
    if (pc == '?') {
        if (t.ptr[*ti] == '/') return false;
        *ti += utf8_decode(t, *ti).len;
        *pi += 1;
        return true;
    }
    if (pc == '[') {
        Utf8Decoded d = utf8_decode(t, *ti);
        bool is_class;
        isize after = *pi;
        bool ok = match_class(p, &after, d.codepoint, &is_class);
        if (is_class) {
            *pi = after;
            *ti += d.len;
            return ok;
        }
        // Not a class after all: a plain "[".
    } else if (pc == '\\' && *pi + 1 < p.len) {
        pc = p.ptr[++*pi];
    }
    if (t.ptr[*ti] != pc) return false;
    *pi += 1;
    *ti += 1;
    return true;
}

static bool match_from(Str p, isize pi, Str t, isize ti, isize *steps) {
    if (++*steps > GLOB_MAX_STEPS) return false;
    while (pi < p.len) {
        if (p.ptr[pi] == '*') return match_star(p, pi, t, ti, steps);
        if (ti >= t.len || !match_one(p, &pi, t, &ti)) return false;
    }
    return ti == t.len;
}

bool glob_match(Str pattern, Str text) {
    isize steps = 0;
    return match_from(pattern, 0, text, 0, &steps);
}
