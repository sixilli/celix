// The scoring is the well-known one from the fzy matcher (its algorithm is
// published and widely reimplemented): for each letter of the pattern and
// each position of the text, the best score of a match that puts the letter
// there, and the best score of any match that has placed the letter by
// there. Written afresh for this project.
#include "core/fuzzy.h"

// All in thousandths, so that everything is integers.
#define SCORE_GAP_LEADING (-5)
#define SCORE_GAP_TRAILING (-5)
#define SCORE_GAP_INNER (-10)
#define SCORE_CONSECUTIVE 1000
#define SCORE_AFTER_SLASH 900
#define SCORE_AFTER_WORD_BREAK 800 // '-', '_', ' '
#define SCORE_CAPITAL 700          // a capital after a lower-case letter
#define SCORE_AFTER_DOT 600

// "Cannot be": low enough that adding to it never makes it a contender,
// high enough that adding to it never overflows. Real scores are nowhere
// near it, so anything in its lower half of the range is "cannot be" too.
#define SCORE_NONE (INT32_MIN / 2)

static bool is_score(i32 s) {
    return s > SCORE_NONE / 2;
}

static u8 lower(u8 c) {
    return c >= 'A' && c <= 'Z' ? (u8)(c + ('a' - 'A')) : c;
}

static bool is_lower(u8 c) {
    return c >= 'a' && c <= 'z';
}

static bool is_upper(u8 c) {
    return c >= 'A' && c <= 'Z';
}

static bool has_capital(Str s) {
    isize i;
    for (i = 0; i < s.len; i++) {
        if (is_upper(s.ptr[i])) return true;
    }
    return false;
}

static bool same(u8 pattern_byte, u8 text_byte, bool fold) {
    return fold ? lower(pattern_byte) == lower(text_byte) : pattern_byte == text_byte;
}

// The plain test: do the pattern's bytes appear in the text, in order?
// With `positions`, records the first place each can go.
static bool is_subsequence(Str pattern, Str text, bool fold, isize *positions) {
    isize i = 0, j;
    for (j = 0; j < text.len && i < pattern.len; j++) {
        if (same(pattern.ptr[i], text.ptr[j], fold)) {
            if (positions) positions[i] = j;
            i++;
        }
    }
    return i == pattern.len;
}

// What a match is worth at each position of the text, for where it falls.
static void fill_bonus(Str text, i32 *bonus) {
    u8 before = '/';
    isize j;
    for (j = 0; j < text.len; j++) {
        u8 c = text.ptr[j];
        i32 b = 0;
        if (before == '/') b = SCORE_AFTER_SLASH;
        else if (before == '-' || before == '_' || before == ' ') b = SCORE_AFTER_WORD_BREAK;
        else if (before == '.') b = SCORE_AFTER_DOT;
        else if (is_lower(before) && is_upper(c)) b = SCORE_CAPITAL;
        bonus[j] = b;
        before = c;
    }
}

// One row of the two tables: the scores for pattern letter `i`, from the
// row for the letter before it. `d[j]` is the best score with letter i
// matched at position j; `m[j]` the best with it matched at or before j.
static void fill_row(Str pattern, Str text, bool fold, isize i, const i32 *bonus,
                     const i32 *prev_d, const i32 *prev_m, i32 *d, i32 *m) {
    i32 gap = i == pattern.len - 1 ? SCORE_GAP_TRAILING : SCORE_GAP_INNER;
    i32 best = SCORE_NONE;
    isize j;
    for (j = 0; j < text.len; j++) {
        i32 score = SCORE_NONE;
        if (same(pattern.ptr[i], text.ptr[j], fold)) {
            if (i == 0) {
                score = (i32)j * SCORE_GAP_LEADING + bonus[j];
            } else if (j > 0) {
                i32 after_gap = is_score(prev_m[j - 1]) ? prev_m[j - 1] + bonus[j] : SCORE_NONE;
                i32 in_a_run = is_score(prev_d[j - 1]) ? prev_d[j - 1] + SCORE_CONSECUTIVE
                                                       : SCORE_NONE;
                score = after_gap > in_a_run ? after_gap : in_a_run;
            }
        }
        d[j] = score;
        if (is_score(best)) best += gap;
        if (score > best) best = score;
        m[j] = best;
    }
}

bool fuzzy_score(Str pattern, Str text, i32 *out_score) {
    i32 bonus[FUZZY_TEXT_MAX];
    i32 rows[4][FUZZY_TEXT_MAX];
    i32 *prev_d = rows[0], *prev_m = rows[1], *d = rows[2], *m = rows[3];
    bool fold = !has_capital(pattern);
    isize i;

    *out_score = 0;
    if (pattern.len == 0) return true;
    if (pattern.len > FUZZY_PATTERN_MAX || pattern.len > text.len) return false;
    if (!is_subsequence(pattern, text, fold, NULL)) return false;
    if (text.len > FUZZY_TEXT_MAX) {
        *out_score = FUZZY_SCORE_MIN;
        return true;
    }
    fill_bonus(text, bonus);
    for (i = 0; i < pattern.len; i++) {
        i32 *swap;
        fill_row(pattern, text, fold, i, bonus, prev_d, prev_m, d, m);
        swap = prev_d;
        prev_d = d;
        d = swap;
        swap = prev_m;
        prev_m = m;
        m = swap;
    }
    *out_score = prev_m[text.len - 1];
    return true;
}

bool fuzzy_positions(Arena *scratch, Str pattern, Str text, isize *positions) {
    ArenaMark mark = arena_mark(scratch);
    bool fold = !has_capital(pattern);
    i32 *bonus, *d, *m;
    isize n = pattern.len, w = text.len, i, j;
    bool required = false;

    if (n == 0) return true;
    if (n > FUZZY_PATTERN_MAX || n > w) return false;
    if (!is_subsequence(pattern, text, fold, positions)) return false;
    if (w > FUZZY_TEXT_MAX) return true; // the first way of matching will do

    bonus = ARENA_ARRAY(scratch, i32, w);
    d = ARENA_ARRAY(scratch, i32, n * w);
    m = ARENA_ARRAY(scratch, i32, n * w);
    if (!bonus || !d || !m) {
        arena_rewind(mark);
        return false;
    }
    fill_bonus(text, bonus);
    for (i = 0; i < n; i++) {
        fill_row(pattern, text, fold, i, bonus, i ? d + (i - 1) * w : NULL,
                 i ? m + (i - 1) * w : NULL, d + i * w, m + i * w);
    }
    // Walk back from the last letter, taking for each the latest position
    // that the best score could have come through.
    j = w - 1;
    for (i = n - 1; i >= 0; i--) {
        for (; j >= 0; j--) {
            i32 here = d[i * w + j];
            if (is_score(here) && (required || here == m[i * w + j])) {
                // If this score came from a run, the letter before must be
                // matched at the position before.
                required = i > 0 && j > 0 && is_score(d[(i - 1) * w + j - 1]) &&
                           m[i * w + j] == d[(i - 1) * w + j - 1] + SCORE_CONSECUTIVE;
                positions[i] = j--;
                break;
            }
        }
    }
    arena_rewind(mark);
    return true;
}
