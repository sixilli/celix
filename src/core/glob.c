#include "core/glob.h"

#include "core/str.h"
#include "core/utf8.h"

// How many attempts one match may make. Several stars in a pattern can
// multiply the ways of trying it beyond all reason; a pattern has to be
// built for the purpose to need this many, and one that does simply fails
// to match.
#define GLOB_MAX_STEPS 20000
// Maximum active `{a,b}` frames on the call stack.
#define GLOB_MAX_BRACE_DEPTH 8

// Index of the closing `]` of a bracket expression starting at `p[open] == '['`,
// or -1 if it is not terminated.
static isize class_close(Str p, isize open) {
    isize i = open + 1;
    bool first = true;
    if (i < p.len && (p.ptr[i] == '!' || p.ptr[i] == '^')) i++;
    for (;;) {
        Utf8Decoded d;
        if (i >= p.len) return -1;
        if (p.ptr[i] == ']' && !first) return i;
        first = false;
        if (p.ptr[i] == '\\' && i + 1 < p.len) i++;
        d = utf8_decode(p, i);
        i += d.len;
        if (i + 1 < p.len && p.ptr[i] == '-' && p.ptr[i + 1] != ']') {
            i++;
            if (p.ptr[i] == '\\' && i + 1 < p.len) i++;
            d = utf8_decode(p, i);
            i += d.len;
        }
    }
}

// Index of the closing `}` of a `{a,b}` alternation starting at `p[open] == '{'`
// with at least one top-level comma, or -1 if unclosed or comma-less.
static isize brace_close(Str p, isize open) {
    isize i;
    i32 depth = 1;
    bool comma = false;
    for (i = open + 1; i < p.len; i++) {
        if (p.ptr[i] == '\\') {
            if (++i >= p.len) return -1;
            continue;
        }
        if (p.ptr[i] == '[') {
            isize end = class_close(p, i);
            if (end >= 0) {
                i = end;
                continue;
            }
        } else if (p.ptr[i] == '{') {
            depth++;
        } else if (p.ptr[i] == '}') {
            if (--depth == 0) return comma ? i : -1;
        } else if (p.ptr[i] == ',' && depth == 1) {
            comma = true;
        }
    }
    return -1;
}

static bool has_capital(Str p) {
    isize i;
    for (i = 0; i < p.len; i++) {
        if (p.ptr[i] >= 'A' && p.ptr[i] <= 'Z') return true;
    }
    return false;
}

static u32 fold_cp(u32 cp, bool fold) {
    return fold && cp < 0x80 ? (u32)str_ascii_lower((u8)cp) : cp;
}

// Matches the bracket expression starting at p[*at] == '[' against `c`.
// On return `*at` is past the closing bracket. A '[' with no ']' is an
// ordinary character.
static bool match_class(Str p, isize *at, u32 c, bool fold, bool *out_is_class) {
    isize i = *at + 1;
    bool negate = false, matched = false, first = true;
    u32 fc = fold_cp(c, fold);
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
        lo = hi = fold_cp(d.codepoint, fold);
        i += d.len;
        if (i + 1 < p.len && p.ptr[i] == '-' && p.ptr[i + 1] != ']') {
            i++;
            if (p.ptr[i] == '\\' && i + 1 < p.len) i++;
            d = utf8_decode(p, i);
            hi = fold_cp(d.codepoint, fold);
            i += d.len;
        }
        if (fc >= lo && fc <= hi) matched = true;
    }
    *at = i + 1;
    *out_is_class = true;
    return matched != negate && c != '/';
}

// One step that is not a star or a brace alternation: the pattern at `*pi`
// against one character of the text at `*ti`, which must be there. Both move
// past what matched.
static bool match_one(Str p, isize *pi, Str t, isize *ti, bool fold) {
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
        bool ok = match_class(p, &after, d.codepoint, fold, &is_class);
        if (is_class) {
            *pi = after;
            *ti += d.len;
            return ok;
        }
        // Not a class after all: a plain "[".
    } else if (pc == '\\' && *pi + 1 < p.len) {
        pc = p.ptr[++*pi];
    }
    if (fold ? str_ascii_lower(t.ptr[*ti]) != str_ascii_lower(pc) : t.ptr[*ti] != pc) return false;
    *pi += 1;
    *ti += 1;
    return true;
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

static bool match_from(Str p, isize pi, Str t, isize ti, isize *steps) {
    if (++*steps > GLOB_MAX_STEPS) return false;
    while (pi < p.len) {
        if (p.ptr[pi] == '*') return match_star(p, pi, t, ti, steps);
        if (ti >= t.len || !match_one(p, &pi, t, &ti, false)) return false;
    }
    return ti == t.len;
}

bool glob_match(Str pattern, Str text) {
    isize steps = 0;
    return match_from(pattern, 0, text, 0, &steps);
}

bool glob_is_pattern(Str pattern) {
    isize i;
    for (i = 0; i < pattern.len; i++) {
        u8 c = pattern.ptr[i];
        if (c == '\\') {
            i++;
            continue;
        }
        if (c == '*' || c == '?') return true;
        if (c == '[' && class_close(pattern, i) >= 0) return true;
        if (c == '{' && brace_close(pattern, i) >= 0) return true;
    }
    return false;
}

// What remains of the pattern after a `{a,b}` group has matched.
typedef struct GlobRest {
    Str p;
    const struct GlobRest *next;
} GlobRest;

static bool match_ext(Str p, isize pi, const GlobRest *rest, i32 brace_depth, bool fold, Str t,
                      isize ti, isize *steps, bool *hits);

static bool match_star_ext(Str p, isize pi, const GlobRest *after, i32 brace_depth, bool fold,
                           Str t, isize ti, isize *steps, bool *hits) {
    bool deep = pi + 1 < p.len && p.ptr[pi + 1] == '*';
    isize rest = pi + (deep ? 2 : 1);
    isize try_at;
    if (deep && rest < p.len && p.ptr[rest] == '/' && (pi == 0 || p.ptr[pi - 1] == '/') &&
        match_ext(p, rest + 1, after, brace_depth, fold, t, ti, steps, hits)) {
        return true;
    }
    for (try_at = ti;; try_at++) {
        if (match_ext(p, rest, after, brace_depth, fold, t, try_at, steps, hits)) return true;
        if (*steps > GLOB_MAX_STEPS) return false;
        if (try_at >= t.len || (!deep && t.ptr[try_at] == '/')) return false;
    }
}

static bool match_brace_ext(Str p, isize open, isize close, const GlobRest *rest, i32 brace_depth,
                            bool fold, Str t, isize ti, isize *steps, bool *hits) {
    GlobRest after = {{p.ptr + close + 1, p.len - close - 1}, rest};
    isize start = open + 1, i;
    i32 depth = 0;

    for (i = start; i <= close; i++) {
        if (i < close && p.ptr[i] == '\\') {
            if (++i >= close) break;
            continue;
        }
        if (i < close && p.ptr[i] == '[') {
            isize end = class_close(p, i);
            if (end >= 0 && end < close) {
                i = end;
                continue;
            }
        }
        if (i < close && p.ptr[i] == '{') {
            depth++;
        } else if (i < close && p.ptr[i] == '}') {
            depth--;
        } else if (i == close || (p.ptr[i] == ',' && depth == 0)) {
            Str alt = {p.ptr + start, i - start};
            if (match_ext(alt, 0, &after, brace_depth + 1, fold, t, ti, steps, hits)) return true;
            if (*steps > GLOB_MAX_STEPS) return false;
            start = i + 1;
        }
    }
    return false;
}

static bool match_ext(Str p, isize pi, const GlobRest *rest, i32 brace_depth, bool fold, Str t,
                      isize ti, isize *steps, bool *hits) {
    isize hit_from = ti;
    bool ok = false;

    if (++*steps > GLOB_MAX_STEPS) return false;
    while (pi < p.len) {
        if (p.ptr[pi] == '*') {
            ok = match_star_ext(p, pi, rest, brace_depth, fold, t, ti, steps, hits);
            goto done;
        }
        if (p.ptr[pi] == '{' && brace_depth < GLOB_MAX_BRACE_DEPTH) {
            isize close = brace_close(p, pi);
            if (close >= 0) {
                ok = match_brace_ext(p, pi, close, rest, brace_depth, fold, t, ti, steps, hits);
                goto done;
            }
        }
        if (ti >= t.len || !match_one(p, &pi, t, &ti, fold)) return false;
    }
    if (rest) {
        ok = match_ext(rest->p, 0, rest->next, brace_depth, fold, t, ti, steps, hits);
    } else {
        ok = ti == t.len;
    }

done:
    if (ok && hits) {
        isize k;
        for (k = hit_from; k < ti; k++) hits[k] = true;
    }
    return ok;
}

static bool pattern_has_slash(Str p) {
    isize i;
    for (i = 0; i < p.len; i++) {
        if (p.ptr[i] == '\\') {
            i++;
            continue;
        }
        if (p.ptr[i] == '[') {
            isize end = class_close(p, i);
            if (end >= 0) {
                i = end;
                continue;
            }
        }
        if (p.ptr[i] == '/') return true;
    }
    return false;
}

bool glob_match_path(Str pattern, Str path, i32 *out_score, bool *hits) {
    bool fold = !has_capital(pattern);
    isize steps = 0, i;

    if (out_score) *out_score = 0;
    if (!pattern_has_slash(pattern)) {
        isize base = 0;
        for (i = 0; i < path.len; i++) {
            if (path.ptr[i] == '/') base = i + 1;
        }
        return match_ext(pattern, 0, NULL, 0, fold, (Str){path.ptr + base, path.len - base}, 0,
                         &steps, hits ? hits + base : NULL);
    }
    if (pattern.len > 0 && pattern.ptr[0] == '/') {
        Str anchored = {pattern.ptr + 1, pattern.len - 1};
        return match_ext(anchored, 0, NULL, 0, fold, path, 0, &steps, hits);
    }
    if (match_ext(pattern, 0, NULL, 0, fold, path, 0, &steps, hits)) return true;
    for (i = 0; i < path.len && steps <= GLOB_MAX_STEPS; i++) {
        if (path.ptr[i] != '/') continue;
        if (match_ext(pattern, 0, NULL, 0, fold, (Str){path.ptr + i + 1, path.len - i - 1}, 0,
                      &steps, hits ? hits + i + 1 : NULL)) {
            if (out_score) *out_score = -1;
            return true;
        }
    }
    return false;
}
