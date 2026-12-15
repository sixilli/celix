#include "core/decoration.h"

#include "core/num.h"
#include "core/str.h"

#include "test.h"

typedef struct Want {
    isize from;
    isize to;
    i32 ns;
} Want;

// True if the decorations of `kind` anywhere in a text of `len` bytes are
// `want`, in that order.
static bool found_are(const Decorations *s, Arena *scratch, DecorationKind kind, isize len,
                      const Want *want, isize count) {
    ArenaMark mark = arena_mark(scratch);
    DecorationList list;
    bool same;
    isize i;
    if (decoration_collect(s, scratch, kind, 0, len, &list) != CX_OK) return false;
    same = list.count == count;
    for (i = 0; same && i < count; i++) {
        same = list.items[i].from == want[i].from && list.items[i].to == want[i].to &&
               list.items[i].ns == want[i].ns;
    }
    if (!same) {
        for (i = 0; i < list.count; i++) {
            fprintf(stderr, "  [%d, %d) of %d\n", (int)list.items[i].from, (int)list.items[i].to,
                    (int)list.items[i].ns);
        }
    }
    arena_rewind(mark);
    return same;
}

// A change to a text of `len` bytes: [from, to) becomes `text`.
static ChangeSet replace(Arena *a, isize len, isize from, isize to, Str text) {
    TextEdit edit = {from, to, text};
    ChangeSet cs = {0};
    CHECK(changeset_from_edits(a, len, &edit, 1, &cs) == CX_OK);
    return cs;
}

static void test_decoration_order(Arena *scratch) {
    Decorations s = {0};
    Decoration d = {.from = 4, .to = 8, .ns = 2, .kind = DECORATION_STYLE};
    static const Want WANT[] = {{0, 6, 3}, {2, 5, 1}, {4, 8, 2}, {1, 9, 1}};
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    d = (Decoration){.from = 1, .to = 9, .ns = 1, .priority = 5, .kind = DECORATION_STYLE};
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    d = (Decoration){.from = 2, .to = 5, .ns = 1, .kind = DECORATION_STYLE};
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    d = (Decoration){.from = 0, .to = 6, .ns = 3, .priority = -1, .kind = DECORATION_STYLE};
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    // By priority, then namespace: the last is drawn over the others.
    CHECK(found_are(&s, scratch, DECORATION_STYLE, 10, WANT, 4));
    {
        // Only what covers a byte of the stretch asked about, or starts in it.
        DecorationList list;
        CHECK(decoration_collect(&s, scratch, DECORATION_STYLE, 8, 9, &list) == CX_OK);
        CHECK(list.count == 1 && list.items[0].from == 1);
        CHECK(decoration_collect(&s, scratch, DECORATION_SIGN, 0, 10, &list) == CX_OK);
        CHECK(list.count == 0);
    }
    decoration_destroy(&s);
}

static void test_decoration_refused(Arena *scratch) {
    Decorations s = {0};
    Decoration d = {.from = 4, .to = 11, .kind = DECORATION_STYLE};
    DecorationList list;
    CHECK(decoration_add(&s, &d, 10) == CX_ERR_INVALID_ARG);
    d = (Decoration){.from = 5, .to = 4, .kind = DECORATION_STYLE};
    CHECK(decoration_add(&s, &d, 10) == CX_ERR_INVALID_ARG);
    d = (Decoration){.from = 4, .to = 4, .kind = DECORATION_SIGN};
    CHECK(decoration_add(&s, &d, 10) == CX_ERR_INVALID_ARG);
    CHECK(found_are(&s, scratch, DECORATION_SIGN, 10, NULL, 0) && s.signs == 0);

    // The text is kept as one line that can be drawn, a sign as one column.
    d = (Decoration){.from = 4, .to = 4, .kind = DECORATION_SIGN, .text = S("ab")};
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    d = (Decoration){.from = 4, .to = 4, .kind = DECORATION_EOL, .text = S("a\nb")};
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    CHECK(decoration_collect(&s, scratch, DECORATION_SIGN, 0, 10, &list) == CX_OK);
    CHECK(list.count == 1 && str_eq(list.items[0].text, S("\xE2\x80\xA6")));
    CHECK(decoration_collect(&s, scratch, DECORATION_EOL, 0, 10, &list) == CX_OK);
    CHECK(list.count == 1 && str_eq(list.items[0].text, S("a b")));
    CHECK(s.signs == 1);
    decoration_destroy(&s);
}

static void test_decoration_edit(Arena *scratch) {
    Decorations s = {0};
    Decoration d = {.from = 4, .to = 7, .ns = 1, .kind = DECORATION_STYLE};
    ChangeSet cs;
    CHECK(decoration_add(&s, &d, 10) == CX_OK);

    // Text put in before it moves it; at either end, it stays outside; inside,
    // it is part of it.
    cs = replace(scratch, 10, 0, 0, S("ab"));
    decoration_edit(&s, &cs);
    CHECK(found_are(&s, scratch, DECORATION_STYLE, 12, (Want[]){{6, 9, 1}}, 1));
    cs = replace(scratch, 12, 6, 6, S("c"));
    decoration_edit(&s, &cs);
    cs = replace(scratch, 13, 10, 10, S("d"));
    decoration_edit(&s, &cs);
    CHECK(found_are(&s, scratch, DECORATION_STYLE, 14, (Want[]){{7, 10, 1}}, 1));
    cs = replace(scratch, 14, 8, 8, S("ef"));
    decoration_edit(&s, &cs);
    CHECK(found_are(&s, scratch, DECORATION_STYLE, 16, (Want[]){{7, 12, 1}}, 1));

    // All of its text taken out leaves it empty where the text was: no style
    // to draw, but a sign stays.
    d = (Decoration){.from = 7, .to = 12, .ns = 1, .kind = DECORATION_SIGN, .text = S("x")};
    CHECK(decoration_add(&s, &d, 16) == CX_OK);
    d = (Decoration){.from = 8, .to = 11, .ns = 2, .kind = DECORATION_SIGN, .text = S("y"),
                     .drop_deleted = true};
    CHECK(decoration_add(&s, &d, 16) == CX_OK);
    d = (Decoration){.from = 9, .to = 9, .ns = 2, .kind = DECORATION_SIGN, .text = S("z"),
                     .drop_deleted = true};
    CHECK(decoration_add(&s, &d, 16) == CX_OK);
    CHECK(s.signs == 3);
    cs = replace(scratch, 16, 5, 13, S(""));
    decoration_edit(&s, &cs);
    CHECK(found_are(&s, scratch, DECORATION_STYLE, 8, NULL, 0));
    // The one that asked to be dropped is gone; the one added empty is not.
    CHECK(found_are(&s, scratch, DECORATION_SIGN, 8, (Want[]){{5, 5, 1}, {5, 5, 2}}, 2));
    CHECK(s.signs == 2);
    decoration_destroy(&s);
}

static void test_decoration_clear(Arena *scratch) {
    Decorations s = {0};
    Decoration d = {.from = 1, .to = 2, .ns = 7, .kind = DECORATION_SIGN, .text = S("a")};
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    d.ns = 8;
    d.from = 0;
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    d.ns = 7;
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    decoration_clear(&s, 7);
    CHECK(found_are(&s, scratch, DECORATION_SIGN, 10, (Want[]){{0, 2, 8}}, 1) && s.signs == 1);
    // Clearing a namespace that has nothing is nothing.
    decoration_clear(&s, 7);
    decoration_clear(&s, 99);
    CHECK(s.signs == 1);
    // Its place is used again.
    d.ns = 9;
    CHECK(decoration_add(&s, &d, 10) == CX_OK);
    CHECK(s.space_count == 2);
    decoration_clear_all(&s);
    CHECK(found_are(&s, scratch, DECORATION_SIGN, 10, NULL, 0) && s.signs == 0);
    decoration_destroy(&s);
}

#define MANY 3000

// Many decorations, more than two blocks of them, a few of them long, through
// changes at places far apart: each is where mapping its two ends puts it, and
// a look-up of any stretch finds those that cover it.
static void test_decoration_many(Arena *scratch) {
    Decorations s = {0};
    static Want model[MANY + 64], shown[MANY + 64];
    uint64_t seed = 14;
    isize len = 100000, count = 0, round, i, k;

    for (round = 0; round < 64; round++) {
        ArenaMark mark = arena_mark(scratch);
        isize adding = round == 0 ? MANY : 1, from, to, kept = 0, found = 0;
        ChangeSet cs;
        DecorationList list;
        for (i = 0; i < adding; i++) {
            isize at = count;
            Decoration d = {.kind = DECORATION_STYLE};
            d.from = (isize)(test_rand(&seed) % (uint64_t)len);
            d.to = d.from + (isize)(test_rand(&seed) % (i % 500 == 7 ? 50000 : 40));
            if (d.to > len) d.to = len;
            CHECK(decoration_add(&s, &d, len) == CX_OK);
            while (at > 0 && model[at - 1].from > d.from) {
                model[at] = model[at - 1];
                at--;
            }
            model[at] = (Want){d.from, d.to, 0};
            count++;
        }
        from = (isize)(test_rand(&seed) % (uint64_t)len);
        to = num_min(from + (isize)(test_rand(&seed) % 60), len);
        cs = replace(scratch, len, from, to, round % 3 == 0 ? S("") : S("xyz"));
        decoration_edit(&s, &cs);
        len = cs.len_after;
        for (i = 0; i < count; i++) {
            model[i].from = changeset_map_pos(&cs, model[i].from, ASSOC_AFTER);
            model[i].to = num_max(changeset_map_pos(&cs, model[i].to, ASSOC_BEFORE), model[i].from);
            if (model[i].to > model[i].from) shown[kept++] = model[i];
        }
        CHECK(found_are(&s, scratch, DECORATION_STYLE, len, shown, kept));
        from = (isize)(test_rand(&seed) % (uint64_t)len);
        to = num_min(from + 200, len);
        for (k = 0; k < kept; k++) {
            if (shown[k].from <= to && shown[k].to > from) found++;
        }
        CHECK(decoration_collect(&s, scratch, DECORATION_STYLE, from, to, &list) == CX_OK);
        CHECK(list.count == found);
        arena_rewind(mark);
    }
    decoration_destroy(&s);
}

void test_decoration(void) {
    Arena scratch;
    CHECK(arena_init(&scratch, MB(16)) == CX_OK);
    test_decoration_order(&scratch);
    test_decoration_refused(&scratch);
    test_decoration_edit(&scratch);
    test_decoration_clear(&scratch);
    test_decoration_many(&scratch);
    arena_destroy(&scratch);
}
