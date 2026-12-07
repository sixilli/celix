// The "m" keys that need no syntax tree: selecting a word, a paragraph or
// what is between brackets and quotes, and putting pairs round
// selections, changing them and taking them off.
#include "editor/cursor.h"

#include "editor_fixture.h"

// Puts the cursor on the character at `pos`.
static void cursor_at(Fixture *f, isize pos) {
    Selection sel;
    Range r = range_new(pos, pos + 1);
    CHECK(selection_from_ranges(&f->check, &r, 1, 0, &sel) == CX_OK);
    CHECK(document_set_selection(f->ed.doc, &sel) == CX_OK);
}

// The text selected, each range's in turn, with '|' between: "foo|bar".
static bool selected_is(Fixture *f, const char *want) {
    const Selection *s = &f->ed.doc->selection;
    char got[256];
    usize n = 0;
    isize i;
    for (i = 0; i < s->len; i++) {
        isize from = range_from(s->items[i]), to = range_to(s->items[i]);
        if (i > 0 && n + 1 < sizeof got) got[n++] = '|';
        if (n + (usize)(to - from) + 1 >= sizeof got) return false;
        rope_copy(f->ed.doc->text, from, to, (u8 *)got + n);
        n += (usize)(to - from);
    }
    got[n] = 0;
    if (strcmp(got, want) != 0) fprintf(stderr, "  selected is \"%s\"\n", got);
    return strcmp(got, want) == 0;
}

//                         0         1         2         3
//                         0123456789012345678901234567890123456789
static const char TEXT[] = "call(one, [two, three], \"four five\");\n"
                           "\n"
                           "second paragraph here\n"
                           "and its second line\n";

static void test_plain_objects(void) {
    static Fixture f; // too big for the stack
    CHECK(start_with(&f, TEXT));
    if (!f.ready) return;

    // Words.
    cursor_at(&f, 12); // the "w" of two
    press(&f, "m i w");
    CHECK(selected_is(&f, "two"));
    cursor_at(&f, 17); // in "three"
    press(&f, "m a w");
    CHECK(selected_is(&f, " three")); // no blank after it: the one before
    cursor_at(&f, 12);
    press(&f, "m i W");
    CHECK(selected_is(&f, "[two,"));
    // Brackets: by either of the two, and the nearest whatever its kind.
    cursor_at(&f, 12);
    press(&f, "m i [");
    CHECK(selected_is(&f, "two, three"));
    cursor_at(&f, 12);
    press(&f, "m a ]");
    CHECK(selected_is(&f, "[two, three]"));
    cursor_at(&f, 12);
    press(&f, "m i (");
    CHECK(selected_is(&f, "one, [two, three], \"four five\""));
    cursor_at(&f, 12);
    press(&f, "m a m");
    CHECK(selected_is(&f, "[two, three]"));
    press(&f, "m a m"); // and out again from there
    CHECK(selected_is(&f, "(one, [two, three], \"four five\")"));
    // Quotes.
    cursor_at(&f, 27);
    press(&f, "m i \"");
    CHECK(selected_is(&f, "four five"));
    cursor_at(&f, 27);
    press(&f, "m a \"");
    CHECK(selected_is(&f, "\"four five\""));
    // Paragraphs.
    cursor_at(&f, 45);
    press(&f, "m i p");
    CHECK(selected_is(&f, "second paragraph here\nand its second line\n"));
    cursor_at(&f, 2);
    press(&f, "m a p");
    CHECK(selected_is(&f, "call(one, [two, three], \"four five\");\n\n"));

    // Where there is no such thing, nothing changes and nothing is said.
    cursor_at(&f, 39); // the "s" of "second"
    f.ed.message[0] = 0;
    press(&f, "m i (");
    CHECK(selected_is(&f, "s") && f.ed.message[0] == 0);
    press(&f, "m a {");
    CHECK(selected_is(&f, "s"));
    // These need no syntax tree: no complaint that there is none.
    press(&f, "m i w");
    CHECK(selected_is(&f, "second") && f.ed.message[0] == 0);
    // A key that is nothing says what there is.
    press(&f, "m i q");
    CHECK(f.ed.message_is_error && message_text(&f, "No text object goes by that key"));

    // Every selection gets its own, and a backward one stays backward.
    cursor_at(&f, 5);
    press(&f, "C");
    {
        Selection sel;
        Range two[2] = {range_new(6, 5), range_new(12, 13)};
        CHECK(selection_from_ranges(&f.check, two, 2, 0, &sel) == CX_OK);
        CHECK(document_set_selection(f.ed.doc, &sel) == CX_OK);
    }
    press(&f, "m i w");
    CHECK(selected_is(&f, "one|two"));
    CHECK(f.ed.doc->selection.items[0].head < f.ed.doc->selection.items[0].anchor);
    CHECK(f.ed.doc->selection.items[1].head > f.ed.doc->selection.items[1].anchor);
    fixture_end(&f);
}

static void test_surround_add(void) {
    static Fixture f; // too big for the stack
    CHECK(start_with(&f, "one two three\n"));
    if (!f.ready) return;

    // Round a word: the pair goes on, and the selection takes it in.
    cursor_at(&f, 4);
    press(&f, "m i w m s (");
    CHECK(text_is(&f, "one (two) three\n") && selected_is(&f, "(two)"));
    // Either bracket of a pair gives the pair the right way round.
    press(&f, "m s ]");
    CHECK(text_is(&f, "one [(two)] three\n") && selected_is(&f, "[(two)]"));
    // Any other character goes on both sides as it is.
    press(&f, "m s *");
    CHECK(text_is(&f, "one *[(two)]* three\n"));
    press(&f, "m s \"");
    CHECK(text_is(&f, "one \"*[(two)]*\" three\n"));
    // What was just put on is what comes off: the selection is the whole
    // pair, and that is the pair meant, not one further out.
    press(&f, "m d \"");
    CHECK(text_is(&f, "one *[(two)]* three\n"));
    press(&f, "u");
    CHECK(text_is(&f, "one \"*[(two)]*\" three\n"));
    // One undo for one surround.
    press(&f, "u");
    CHECK(text_is(&f, "one *[(two)]* three\n"));
    press(&f, "u u u");
    CHECK(text_is(&f, "one two three\n"));

    // Every selection, and ranges that touch.
    press(&f, "g g x s");
    type(&f, "\\w+");
    press(&f, "enter"); // each word
    CHECK(selected_is(&f, "one|two|three"));
    press(&f, "m s <");
    CHECK(text_is(&f, "<one> <two> <three>\n") && selected_is(&f, "<one>|<two>|<three>"));
    press(&f, "u ,");
    CHECK(text_is(&f, "one two three\n"));
    {
        Selection sel;
        Range touching[2] = {range_new(0, 3), range_new(3, 7)}; // "one" and " two"
        CHECK(selection_from_ranges(&f.check, touching, 2, 0, &sel) == CX_OK);
        CHECK(document_set_selection(f.ed.doc, &sel) == CX_OK);
    }
    press(&f, "m s {");
    CHECK(text_is(&f, "{one}{ two} three\n"));
    press(&f, "u");

    // Escape leaves without doing anything.
    cursor_at(&f, 4);
    press(&f, "m s esc");
    CHECK(text_is(&f, "one two three\n") && f.ed.next_key == NULL);
    // A character that is not ASCII.
    press(&f, "m i w m s");
    type(&f, "\xC2\xAB"); // a left guillemet, both sides
    CHECK(text_is(&f, "one \xC2\xABtwo\xC2\xAB three\n"));
    fixture_end(&f);
}

static void test_surround_change(void) {
    static Fixture f; // too big for the stack
    CHECK(start_with(&f, "f(a, [b, c], \"d\")\n"));
    if (!f.ready) return;

    // Taking a pair off, from anywhere inside it.
    cursor_at(&f, 7); // the "b"
    press(&f, "m d [");
    CHECK(text_is(&f, "f(a, b, c, \"d\")\n"));
    press(&f, "u");
    // The nearest, whatever it is.
    cursor_at(&f, 7);
    press(&f, "m d m");
    CHECK(text_is(&f, "f(a, b, c, \"d\")\n"));
    press(&f, "m d m"); // and the next one out
    CHECK(text_is(&f, "fa, b, c, \"d\"\n"));
    press(&f, "u u");
    CHECK(text_is(&f, "f(a, [b, c], \"d\")\n"));
    // Quotes.
    cursor_at(&f, 14);
    press(&f, "m d \"");
    CHECK(text_is(&f, "f(a, [b, c], d)\n"));
    press(&f, "u");

    // Changing one pair for another: the old by either of its halves, the
    // new the right way round.
    cursor_at(&f, 7);
    press(&f, "m r [ {");
    CHECK(text_is(&f, "f(a, {b, c}, \"d\")\n"));
    press(&f, "m r } )");
    CHECK(text_is(&f, "f(a, (b, c), \"d\")\n"));
    press(&f, "m r m <"); // the nearest, to angle brackets
    CHECK(text_is(&f, "f(a, <b, c>, \"d\")\n"));
    cursor_at(&f, 14);
    press(&f, "m r \" '");
    CHECK(text_is(&f, "f(a, <b, c>, 'd')\n"));
    press(&f, "u u u u");
    CHECK(text_is(&f, "f(a, [b, c], \"d\")\n"));

    // Two cursors in the same pair change it once; in different pairs, each its own.
    {
        Selection sel;
        Range same[2] = {range_new(6, 7), range_new(9, 10)}; // "b" and "c"
        CHECK(selection_from_ranges(&f.check, same, 2, 0, &sel) == CX_OK);
        CHECK(document_set_selection(f.ed.doc, &sel) == CX_OK);
    }
    press(&f, "m d [");
    CHECK(text_is(&f, "f(a, b, c, \"d\")\n"));
    press(&f, "u");
    {
        Selection sel;
        Range apart[2] = {range_new(2, 3), range_new(6, 7)}; // "a" in (), "b" in []
        CHECK(selection_from_ranges(&f.check, apart, 2, 0, &sel) == CX_OK);
        CHECK(document_set_selection(f.ed.doc, &sel) == CX_OK);
    }
    press(&f, "m r m |"); // each one's nearest pair
    CHECK(text_is(&f, "f|a, |b, c|, \"d\"|\n"));
    press(&f, "u");

    // No such pair: said, and nothing changes. Not a bracket: likewise.
    cursor_at(&f, 0);
    f.ed.message[0] = 0;
    press(&f, "m d (");
    CHECK(text_is(&f, "f(a, [b, c], \"d\")\n") && message_text(&f, "No such pair"));
    press(&f, "m d x");
    CHECK(text_is(&f, "f(a, [b, c], \"d\")\n") && message_text(&f, "not a bracket or a quote"));
    // Escape at either key of a change.
    press(&f, "m r esc");
    CHECK(f.ed.next_key == NULL);
    press(&f, "m r ( esc");
    CHECK(f.ed.next_key == NULL && text_is(&f, "f(a, [b, c], \"d\")\n"));
    fixture_end(&f);
}

void test_surround(void) {
    test_plain_objects();
    test_surround_add();
    test_surround_change();
}
