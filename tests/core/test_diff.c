#include "core/diff.h"

#include "core/str.h"

#include "test.h"

// For diff_lines's temporaries; the hunks go in the arena each test has.
static Arena g_scratch;

// The hunks diff_lines finds between two texts, written as
// "old_from-old_to:new_from-new_to" each, with a "~" at the end if the
// answer is not exact.
static bool hunks_are(Arena *a, const char *old, const char *new_text, isize work_limit,
                      const char *want) {
    DiffHunk *hunks;
    isize count, i, len = 0;
    bool exact;
    char got[512] = "";
    if (diff_lines(a, &g_scratch, str_from_cstr(old), str_from_cstr(new_text), work_limit, &hunks,
                   &count, &exact) != CX_OK) {
        return false;
    }
    for (i = 0; i < count; i++) {
        len += snprintf(got + len, sizeof got - (usize)len, "%s%d-%d:%d-%d", i ? " " : "",
                        (int)hunks[i].old_from, (int)hunks[i].old_to, (int)hunks[i].new_from,
                        (int)hunks[i].new_to);
    }
    if (!exact) snprintf(got + len, sizeof got - (usize)len, "~");
    if (strcmp(got, want) != 0) fprintf(stderr, "  hunks are \"%s\"\n", got);
    return strcmp(got, want) == 0;
}

#define RANDOM_LINES_MAX 40

// The starts of the lines of `t`, and its length after the last.
static isize split_lines(Str t, isize starts[RANDOM_LINES_MAX * 2 + 2]) {
    isize n = 0, at = 0;
    while (at < t.len) {
        starts[n++] = at;
        while (at < t.len && t.ptr[at] != '\n') at++;
        if (at < t.len) at++;
    }
    starts[n] = t.len;
    return n;
}

// True if putting the new lines of each hunk in place of its old lines
// turns `old` into `new_text`, and the hunks are in order without touching.
static bool hunks_apply(Str old, Str new_text, const DiffHunk *hunks, isize count) {
    isize os[RANDOM_LINES_MAX * 2 + 2], ns[RANDOM_LINES_MAX * 2 + 2];
    isize on = split_lines(old, os), nn = split_lines(new_text, ns);
    u8 built[RANDOM_LINES_MAX * 8];
    isize len = 0, o = 0, nl = 0, i;
    for (i = 0; i <= count; i++) {
        DiffHunk h = i < count ? hunks[i] : (DiffHunk){on, on, nn, nn};
        if (h.old_from < o || h.new_from - nl != h.old_from - o) return false;
        if (h.old_to < h.old_from || h.old_to > on || h.new_to < h.new_from || h.new_to > nn) {
            return false;
        }
        if (i > 0 && i < count && h.old_from == o) return false;
        if (i < count && h.old_from == h.old_to && h.new_from == h.new_to) return false;
        memcpy(built + len, old.ptr + os[o], (usize)(os[h.old_from] - os[o]));
        len += os[h.old_from] - os[o];
        memcpy(built + len, new_text.ptr + ns[h.new_from], (usize)(ns[h.new_to] - ns[h.new_from]));
        len += ns[h.new_to] - ns[h.new_from];
        o = h.old_to;
        nl = h.new_to;
    }
    return str_eq((Str){built, len}, new_text);
}

// The length of the longest run of lines, in order, common to both: the
// fewest lines a diff can leave alone.
static isize common_lines(Str old, Str new_text) {
    static isize table[RANDOM_LINES_MAX * 2 + 2][RANDOM_LINES_MAX * 2 + 2];
    isize os[RANDOM_LINES_MAX * 2 + 2], ns[RANDOM_LINES_MAX * 2 + 2];
    isize on = split_lines(old, os), nn = split_lines(new_text, ns), i, j;
    for (i = on; i >= 0; i--) {
        for (j = nn; j >= 0; j--) {
            Str a = {old.ptr + os[i], i < on ? os[i + 1] - os[i] : 0};
            Str b = {new_text.ptr + ns[j], j < nn ? ns[j + 1] - ns[j] : 0};
            if (i == on || j == nn) {
                table[i][j] = 0;
            } else if (str_eq(a, b)) {
                table[i][j] = table[i + 1][j + 1] + 1;
            } else {
                table[i][j] = table[i + 1][j] > table[i][j + 1] ? table[i + 1][j] : table[i][j + 1];
            }
        }
    }
    return table[0][0];
}

// Texts of a few lines from a small alphabet, the second an edit of the
// first; the diff turns one into the other, with the fewest changes when it
// is exact, and also when it gives up early.
static void test_random(Arena *a) {
    static const char *const LINES[] = {"a\n", "b\n", "c\n", "d\n"};
    u64 seed = 7;
    int round;
    for (round = 0; round < 400; round++) {
        u8 old[RANDOM_LINES_MAX * 2], fresh[RANDOM_LINES_MAX * 4];
        isize on = (isize)(test_rand(&seed) % RANDOM_LINES_MAX), i, count, changed = 0;
        isize olen = 0, nlen = 0, starts[RANDOM_LINES_MAX * 2 + 2];
        DiffHunk *hunks;
        bool exact;
        Str o, n;
        for (i = 0; i < on; i++) {
            memcpy(old + olen, LINES[test_rand(&seed) % 4], 2);
            olen += 2;
        }
        // Each line kept, dropped, replaced, or with one put before it.
        for (i = 0; i < on; i++) {
            u64 what = test_rand(&seed) % 8;
            if (what == 0) continue;
            if (what == 1) {
                memcpy(fresh + nlen, LINES[test_rand(&seed) % 4], 2);
                nlen += 2;
            }
            memcpy(fresh + nlen,
                   what == 2 ? LINES[test_rand(&seed) % 4] : (const char *)old + 2 * i, 2);
            nlen += 2;
        }
        // Sometimes the last line has no line break.
        if (test_rand(&seed) % 4 == 0 && olen > 0) olen--;
        if (test_rand(&seed) % 4 == 0 && nlen > 0) nlen--;
        o = (Str){old, olen};
        n = (Str){fresh, nlen};

        CHECK(diff_lines(a, &g_scratch, o, n, DIFF_WORK_DEFAULT, &hunks, &count, &exact) == CX_OK);
        CHECK(exact && hunks_apply(o, n, hunks, count));
        for (i = 0; i < count; i++) {
            changed += hunks[i].old_to - hunks[i].old_from + hunks[i].new_to - hunks[i].new_from;
        }
        CHECK(changed == split_lines(o, starts) + split_lines(n, starts) - 2 * common_lines(o, n));
        CHECK(diff_lines(a, &g_scratch, o, n, 10, &hunks, &count, &exact) == CX_OK);
        CHECK(hunks_apply(o, n, hunks, count));
        arena_reset(a);
    }
}

void test_diff(void) {
    Arena a;
    DiffHunk *hunks;
    isize count;
    bool exact;
    if (arena_init(&a, MB(64)) != CX_OK || arena_init(&g_scratch, MB(64)) != CX_OK) {
        CHECK(false);
        return;
    }

    // Nothing, or nothing different.
    CHECK(hunks_are(&a, "", "", DIFF_WORK_DEFAULT, ""));
    CHECK(hunks_are(&a, "a\nb\n", "a\nb\n", DIFF_WORK_DEFAULT, ""));
    // All added, all removed.
    CHECK(hunks_are(&a, "", "a\nb\n", DIFF_WORK_DEFAULT, "0-0:0-2"));
    CHECK(hunks_are(&a, "a\nb", "", DIFF_WORK_DEFAULT, "0-2:0-0"));
    // A line changed, one put in, one taken out, apart from each other.
    CHECK(hunks_are(&a, "a\nb\nc\nd\ne\nf\n", "a\nB\nc\nd\nX\ne\n", DIFF_WORK_DEFAULT,
                    "1-2:1-2 4-4:4-5 5-6:6-6"));
    // A last line without a line break differs from the same line with one,
    // and "\r\n" is the same line break as "\n".
    CHECK(hunks_are(&a, "a\nb", "a\nb\n", DIFF_WORK_DEFAULT, "1-2:1-2"));
    CHECK(hunks_are(&a, "a\r\nb\r\n", "a\nb\n", DIFF_WORK_DEFAULT, ""));
    CHECK(hunks_are(&a, "a\r\nb\r\nc\r\n", "a\nB\nc\n", DIFF_WORK_DEFAULT, "1-2:1-2"));
    CHECK(hunks_are(&a, "\r\n", "\n", DIFF_WORK_DEFAULT, ""));
    // Past the work limit: one hunk from the first difference to the last.
    CHECK(hunks_are(&a, "a\nb\nc\nd\ne\n", "a\nB\nc\nD\ne\n", 2, "1-4:1-4~"));
    arena_reset(&a);

    // The marks beside the new text's lines, and the hunks before and after
    // a line.
    CHECK(diff_lines(&a, &g_scratch, S("1\n2\n3\n4\n5\n6\n"), S("1\nX\n3\n5\n6\nY\n"),
                     DIFF_WORK_DEFAULT, &hunks, &count, &exact) == CX_OK);
    CHECK(count == 3);
    CHECK(diff_mark(hunks, count, 0) == DIFF_MARK_NONE);
    CHECK(diff_mark(hunks, count, 1) == DIFF_MARK_CHANGED);
    CHECK(diff_mark(hunks, count, 2) == DIFF_MARK_NONE);
    CHECK(diff_mark(hunks, count, 3) == DIFF_MARK_REMOVED);
    CHECK(diff_mark(hunks, count, 4) == DIFF_MARK_NONE);
    CHECK(diff_mark(hunks, count, 5) == DIFF_MARK_ADDED);
    CHECK(diff_mark(hunks, count, 6) == DIFF_MARK_NONE);
    CHECK(diff_hunk_near(hunks, count, 0, true) == 0);
    CHECK(diff_hunk_near(hunks, count, 1, true) == 1);
    CHECK(diff_hunk_near(hunks, count, 3, true) == 2);
    CHECK(diff_hunk_near(hunks, count, 5, true) == -1);
    CHECK(diff_hunk_near(hunks, count, 5, false) == 1);
    CHECK(diff_hunk_near(hunks, count, 3, false) == 0);
    CHECK(diff_hunk_near(hunks, count, 1, false) == -1);
    // The old line each new one is.
    CHECK(diff_old_line(hunks, count, 0) == 0 && diff_old_line(hunks, count, 1) == -1);
    CHECK(diff_old_line(hunks, count, 2) == 2 && diff_old_line(hunks, count, 3) == 4);
    CHECK(diff_old_line(hunks, count, 4) == 5 && diff_old_line(hunks, count, 5) == -1);
    arena_reset(&a);

    test_random(&a);
    // The temporaries are given back.
    CHECK(g_scratch.used == 0);
    arena_destroy(&a);
    arena_destroy(&g_scratch);
}
