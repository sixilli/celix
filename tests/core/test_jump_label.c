#include "core/jump_label.h"

#include "test.h"

// True if the labels of `got[0..count)` are `want`, a string of positions
// and their labels, "10:aa 14:ab".
static bool labelled(const JumpLabel *got, isize count, const char *want) {
    char text[256] = "";
    isize i, len = 0;
    for (i = 0; i < count; i++) {
        len += snprintf(text + len, sizeof text - (usize)len, "%s%d:%c%c", i ? " " : "",
                        (int)got[i].pos, got[i].text[0], got[i].text[1]);
    }
    if (strcmp(text, want) != 0) fprintf(stderr, "  labels are \"%s\"\n", text);
    return strcmp(text, want) == 0;
}

void test_jump_label(void) {
    static const isize STARTS[] = {2, 5, 9, 12, 20, 31};
    JumpLabel out[JUMP_LABEL_MAX];
    isize count, i, found;
    Err err = {0};

    // Nearest first, after the cursor then before it, in turn; the result is
    // in the order of the places.
    count = jump_label_assign(STARTS, 6, 12, S("abcd"), out);
    CHECK(count == 6 && labelled(out, count, "2:bb 5:ad 9:ab 12:aa 20:ac 31:ba"));
    // A place at the cursor counts as after it (12, labelled first). With fewer places after the cursor than before it, the rest go on.
    count = jump_label_assign(STARTS, 6, 13, S("abcd"), out);
    CHECK(labelled(out, count, "2:bb 5:ba 9:ad 12:ab 20:aa 31:ac"));
    // With one side only, the nearest first; and with nothing, no labels.
    count = jump_label_assign(STARTS, 6, 0, S("abcd"), out);
    CHECK(labelled(out, count, "2:aa 5:ab 9:ac 12:ad 20:ba 31:bb"));
    count = jump_label_assign(STARTS, 6, 99, S("abcd"), out);
    CHECK(labelled(out, count, "2:bb 5:ba 9:ad 12:ac 20:ab 31:aa"));
    CHECK(jump_label_assign(STARTS, 0, 5, S("abcd"), out) == 0);
    // When the labels run out, the farthest places go without.
    count = jump_label_assign(STARTS, 6, 12, S("ab"), out);
    CHECK(labelled(out, count, "5:bb 9:ab 12:aa 20:ba"));

    // Every label is its own, and as many as the alphabet allows are given.
    {
        isize starts[JUMP_LABEL_MAX + 5];
        for (i = 0; i < JUMP_LABEL_MAX + 5; i++) starts[i] = i * 2;
        count = jump_label_assign(starts, JUMP_LABEL_MAX + 5, 100,
                                  S("abcdefghijklmnopqrstuvwxyz012345"), out);
        bool distinct = true;
        CHECK(count == JUMP_LABEL_MAX);
        for (i = 1; i < count; i++) {
            isize k;
            for (k = 0; k < i; k++) {
                distinct = distinct &&
                           (out[i].text[0] != out[k].text[0] || out[i].text[1] != out[k].text[1]);
            }
        }
        CHECK(distinct);
    }

    count = jump_label_assign(STARTS, 6, 12, S("abcd"), out);
    CHECK(jump_label_find(out, count, 'a', 'c', &found) && found == 20);
    CHECK(!jump_label_find(out, count, 'z', 'a', &found) && found == 0);
    CHECK(jump_label_keep_first(out, count, 'b') == 2 && out[0].pos == 2 && out[1].pos == 31);
    CHECK(jump_label_keep_first(out, 2, 'q') == 0);

    // What an alphabet may be.
    CHECK(jump_label_check_alphabet(S("abcdefghijklmnopqrstuvwxyz"), &err) == CX_OK);
    CHECK(jump_label_check_alphabet(S("asdfghjkl;"), &err) == CX_OK);
    CHECK(jump_label_check_alphabet(S("a"), &err) == CX_ERR_INVALID_ARG);
    CHECK(strstr(err.msg, "2 to 32") != NULL);
    CHECK(jump_label_check_alphabet(S("abcdefghijklmnopqrstuvwxyz0123456"), NULL) ==
          CX_ERR_INVALID_ARG);
    CHECK(jump_label_check_alphabet(S("aba"), &err) == CX_ERR_INVALID_ARG);
    CHECK(strstr(err.msg, "'a' twice") != NULL);
    CHECK(jump_label_check_alphabet(S("a b"), &err) == CX_ERR_INVALID_ARG);
    CHECK(jump_label_check_alphabet(S("a\xC3\xA9"), &err) == CX_ERR_INVALID_ARG);

    // Single-character match labels: outward from cursor (after, before, at
    // cursor last), skipping continuation bytes and undrawable places.
    {
        static const JumpMatch MATCHES[] = {
            {2, 4, 0},
            {7, 9, 0},
            {12, 14, 0},
            {20, 22, 0},
            {31, 33, 0},
        };
        JumpLabel single[JUMP_LABEL_ALPHABET_MAX];
        isize targets[JUMP_LABEL_ALPHABET_MAX];

        count = jump_label_assign_matches(MATCHES, 5, 12, S("abcdef"), false, single, targets);
        CHECK(count == 5);
        CHECK(single[0].pos == 4 && single[0].text[0] == 'd' && single[0].text[1] == 0 &&
              targets[0] == 2);
        CHECK(single[1].pos == 9 && single[1].text[0] == 'b' && single[1].text[1] == 0 &&
              targets[1] == 7);
        CHECK(single[2].pos == 14 && single[2].text[0] == 'e' && single[2].text[1] == 0 &&
              targets[2] == 12);
        CHECK(single[3].pos == 22 && single[3].text[0] == 'a' && single[3].text[1] == 0 &&
              targets[3] == 20);
        CHECK(single[4].pos == 33 && single[4].text[0] == 'c' && single[4].text[1] == 0 &&
              targets[4] == 31);
        CHECK(jump_label_find_one(single, targets, count, 'a', &found) && found == 20);
        CHECK(jump_label_find_one(single, targets, count, 'e', &found) && found == 12);
        CHECK(!jump_label_find_one(single, targets, count, 'z', &found) && found == 0);
        CHECK(jump_label_nearest_match(MATCHES, 5, 12) == 3);
        CHECK(jump_label_nearest_match(MATCHES, 5, 31) == 3);
        CHECK(jump_label_nearest_match(MATCHES, 5, 99) == 4);
        CHECK(jump_label_nearest_match(MATCHES, 1, 2) == 0);
        CHECK(jump_label_nearest_match(MATCHES, 0, 0) == -1);
    }

    // Continuation bytes block labels; caseless also blocks the lowercase of
    // an uppercase next byte, and undrawable matches still reserve their next.
    {
        static const JumpMatch BLOCKED[] = {
            {0, 2, 'A'},
            {10, -1, 'b'},
            {20, 22, 'c'},
        };
        JumpLabel single[JUMP_LABEL_ALPHABET_MAX];
        isize targets[JUMP_LABEL_ALPHABET_MAX];

        count = jump_label_assign_matches(BLOCKED, 3, 0, S("abcd"), true, single, targets);
        CHECK(count == 1 && single[0].pos == 22 && single[0].text[0] == 'd' && targets[0] == 20);
        // Case-sensitive: uppercase 'A' does not block lowercase 'a'.
        count = jump_label_assign_matches(BLOCKED, 3, 0, S("abcd"), false, single, targets);
        CHECK(count == 2 && single[0].pos == 2 && single[0].text[0] == 'd' && targets[0] == 0 &&
              single[1].pos == 22 && single[1].text[0] == 'a' && targets[1] == 20);
        // All alphabet characters blocked -> 0 labels, nearest still works.
        count = jump_label_assign_matches(BLOCKED, 3, 0, S("abc"), true, single, targets);
        CHECK(count == 0 && jump_label_nearest_match(BLOCKED, 3, 0) == 1);
    }
}
