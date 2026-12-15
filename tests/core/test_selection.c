#include "core/selection.h"

#include "test.h"

// Builds a selection and checks that it normalises to `want`, with the
// primary at `want_primary`.
static bool normalizes(Arena *a, const Range *in, isize in_count, isize in_primary,
                       const Range *want, isize want_count, isize want_primary) {
    Selection s;
    isize i;
    if (selection_from_ranges(a, in, in_count, in_primary, &s) != CX_OK) return false;
    if (s.len != want_count || s.primary != want_primary) return false;
    for (i = 0; i < want_count; i++) {
        if (!range_eq(s.items[i], want[i])) return false;
    }
    return selection_is_valid(&s, 1000000);
}

#define R(anchor, head) {anchor, head, -1}
#define NORMALIZES(in_primary, want_primary, in, want)                         \
    normalizes(&a, in, (isize)ARRAY_COUNT(in), in_primary, want, (isize)ARRAY_COUNT(want),  \
               want_primary)

void test_selection(void) {
    Arena a;
    Selection s, copy;
    Range r;

    CHECK(arena_init(&a, MB(4)) == CX_OK);

    // Range basics.
    r = range_new(7, 3);
    CHECK(range_from(r) == 3 && range_to(r) == 7 && range_len(r) == 4);
    CHECK(!range_is_forward(r) && !range_is_empty(r));
    CHECK(range_is_forward(range_new(3, 7)));
    CHECK(range_is_empty(range_point(5)) && range_is_forward(range_point(5)));
    CHECK(range_eq(range_point(5), range_new(5, 5)));
    // Apart: after the other's end, or at it when neither is empty.
    CHECK(range_apart(range_new(0, 3), range_new(9, 4)));
    CHECK(range_apart(range_new(3, 0), range_new(3, 5)));
    CHECK(!range_apart(range_new(0, 3), range_new(2, 5)));
    CHECK(!range_apart(range_new(4, 9), range_new(0, 3)));
    CHECK(!range_apart(range_new(0, 3), range_point(3)));
    CHECK(!range_apart(range_point(3), range_new(3, 5)));
    CHECK(range_apart(range_point(3), range_point(4)) && !range_apart(range_point(3), range_point(3)));

    {
        // Already sorted and separate: unchanged.
        const Range in[] = {R(0, 2), R(5, 9), R(12, 12)};
        CHECK(NORMALIZES(1, 1, in, in));
    }
    {
        // Out of order: sorted, and the primary follows its range.
        const Range in[] = {R(20, 25), R(0, 2), R(9, 5)};
        const Range want[] = {R(0, 2), R(9, 5), R(20, 25)};
        CHECK(NORMALIZES(0, 2, in, want));
        CHECK(NORMALIZES(2, 1, in, want));
    }
    {
        // Overlapping ranges merge; the result covers both.
        const Range in[] = {R(0, 5), R(3, 8), R(20, 22)};
        const Range want[] = {R(0, 8), R(20, 22)};
        CHECK(NORMALIZES(2, 1, in, want));
    }
    {
        // A merge takes the direction of the primary when it takes part.
        const Range in[] = {R(0, 5), R(8, 3)};
        const Range want_first[] = {R(0, 8)};
        const Range want_second[] = {R(8, 0)};
        CHECK(NORMALIZES(0, 0, in, want_first));
        CHECK(NORMALIZES(1, 0, in, want_second));
    }
    {
        // Touching non-empty ranges stay separate.
        const Range in[] = {R(0, 5), R(5, 9)};
        CHECK(NORMALIZES(0, 0, in, in));
    }
    {
        // A cursor touching or inside a range is absorbed by it.
        const Range at_end[] = {R(0, 5), R(5, 5)};
        const Range at_start[] = {R(5, 5), R(5, 9)};
        const Range inside[] = {R(0, 9), R(4, 4)};
        const Range want_end[] = {R(0, 5)};
        const Range want_start[] = {R(5, 9)};
        const Range want_inside[] = {R(0, 9)};
        CHECK(NORMALIZES(1, 0, at_end, want_end));
        CHECK(NORMALIZES(0, 0, at_start, want_start));
        CHECK(NORMALIZES(1, 0, inside, want_inside));
    }
    {
        // Duplicate cursors collapse to one.
        const Range in[] = {R(4, 4), R(4, 4), R(4, 4)};
        const Range want[] = {R(4, 4)};
        CHECK(NORMALIZES(2, 0, in, want));
    }
    {
        // A chain of overlaps merges into one range.
        const Range in[] = {R(6, 10), R(0, 3), R(2, 7), R(9, 12), R(30, 31)};
        const Range want[] = {R(0, 12), R(30, 31)};
        CHECK(NORMALIZES(4, 1, in, want));
        CHECK(NORMALIZES(1, 0, in, want));
    }
    {
        // Many ranges in reverse order (exercises the sort).
        Range in[200], want[200];
        isize i;
        for (i = 0; i < 200; i++) {
            in[i] = range_new((199 - i) * 10, (199 - i) * 10 + 3);
            want[i] = range_new(i * 10, i * 10 + 3);
        }
        CHECK(normalizes(&a, in, 200, 0, want, 200, 199));
        CHECK(normalizes(&a, in, 200, 150, want, 200, 49));
    }

    // Construction errors.
    r = range_new(-1, 3);
    CHECK(selection_from_ranges(&a, &r, 1, 0, &s) == CX_ERR_INVALID_ARG);
    r = range_new(1, 3);
    CHECK(selection_from_ranges(&a, &r, 0, 0, &s) == CX_ERR_INVALID_ARG);
    CHECK(selection_from_ranges(&a, &r, 1, 1, &s) == CX_ERR_INVALID_ARG);
    CHECK(s.len == 0 && s.items == NULL);

    // Point and copy.
    CHECK(selection_point(&a, 42, &s) == CX_OK);
    CHECK(s.len == 1 && s.primary == 0 && range_eq(selection_primary(&s), range_point(42)));
    CHECK(selection_copy(&a, &s, &copy) == CX_OK);
    CHECK(copy.items != s.items && copy.len == 1 && range_eq(copy.items[0], s.items[0]));
    CHECK(selection_eq(&s, &copy));
    copy.items[0] = range_new(42, 43);
    CHECK(!selection_eq(&s, &copy));

    // Validity is relative to the document length.
    CHECK(selection_is_valid(&s, 42));
    CHECK(!selection_is_valid(&s, 41));

    // The first range ending at or after a position: ranges [0,3) [10,13) [20,20).
    {
        Range three[3] = {range_new(0, 3), range_new(13, 10), range_point(20)};
        CHECK(selection_from_ranges(&a, three, 3, 0, &s) == CX_OK);
        CHECK(selection_first_ending_at_or_after(&s, 0) == 0);
        CHECK(selection_first_ending_at_or_after(&s, 3) == 0);
        CHECK(selection_first_ending_at_or_after(&s, 4) == 1);
        CHECK(selection_first_ending_at_or_after(&s, 14) == 2);
        CHECK(selection_first_ending_at_or_after(&s, 21) == 3);
    }

    arena_destroy(&a);
}
