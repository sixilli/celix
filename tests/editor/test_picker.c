// The picker: the list and its drawing, then as the editor uses it.
#include "editor/picker.h"

#include "core/sort.h"

#include "platform/file.h"
#include "platform/job.h"

#include "editor_fixture.h"

static const char *const NAMES[] = {
    "README.md",
    "src/editor/command.c",
    "src/editor/editor.c",
    "src/core/rope.c",
    "tests/core/test_rope.c",
    "docs/\xE6\x97\xA5\xE6\x9C\xAC.md", // two wide characters
};

static bool selected_is(const Picker *p, const char *want) {
    const PickerItem *item = picker_selected(p);
    bool ok = item && str_eq(item->text, (Str){(const u8 *)want, (isize)strlen(want)});
    if (!ok) {
        fprintf(stderr, "  selected is \"%.*s\"\n", item ? (int)item->text.len : 0,
                item ? (const char *)item->text.ptr : "");
    }
    return ok;
}

static bool query(Picker *p, const char *text) {
    p->query_len = (isize)strlen(text);
    memcpy(p->query, text, (usize)p->query_len);
    return picker_filter(p) == CX_OK;
}

static Status never_called(Editor *ed, const PickerItem *item) {
    (void)ed;
    (void)item;
    return CX_ERR_UNSUPPORTED;
}

static void test_picker_list(void) {
    static Picker p;
    usize i, j;

    CHECK(picker_selected(&p) == NULL); // before anything
    CHECK(picker_begin(&p, "Things", never_called) == CX_OK);
    CHECK(picker_filter(&p) == CX_OK && p.match_count == 0 && picker_selected(&p) == NULL);
    picker_move(&p, 1); // nothing to move among
    for (i = 0; i < ARRAY_COUNT(NAMES); i++) {
        CHECK(picker_add(&p, (Str){(const u8 *)NAMES[i], (isize)strlen(NAMES[i])}, (i64)i * 10) == CX_OK);
    }

    // Nothing typed: everything, in the order given.
    CHECK(picker_filter(&p) == CX_OK && p.match_count == 6 && selected_is(&p, "README.md"));
    CHECK(p.matches[5].item == 5 && picker_selected(&p)->data == 0);

    // Typing narrows, best first.
    CHECK(query(&p, "rope") && p.match_count == 2 && selected_is(&p, "src/core/rope.c"));
    CHECK(picker_selected(&p)->data == 30);
    CHECK(query(&p, "ed") && p.match_count == 3); // "README.md" too, last: its letters are apart
    CHECK(p.matches[2].item == 0);
    CHECK(query(&p, "zzz") && p.match_count == 0 && picker_selected(&p) == NULL);
    // Words must all match, in any order.
    CHECK(query(&p, "cmd ed") && p.match_count == 1 && selected_is(&p, "src/editor/command.c"));
    CHECK(query(&p, "ed cmd") && p.match_count == 1);
    CHECK(query(&p, "  rope   test ") && p.match_count == 1 && selected_is(&p, "tests/core/test_rope.c"));
    CHECK(query(&p, "rope zzz") && p.match_count == 0);
    CHECK(query(&p, "\xE6\x97\xA5") && p.match_count == 1);
    // Smart case, as everywhere.
    CHECK(query(&p, "readme") && p.match_count == 1 && query(&p, "Readme") && p.match_count == 0);

    // Moving: a step goes round the ends, a leap stops at them.
    CHECK(query(&p, "") && p.match_count == 6);
    picker_move(&p, 1);
    CHECK(selected_is(&p, "src/editor/command.c"));
    picker_move(&p, -1);
    picker_move(&p, -1);
    CHECK(p.selected == 5);
    picker_move(&p, 1);
    CHECK(p.selected == 0);
    picker_move(&p, 4);
    picker_move(&p, 4);
    CHECK(p.selected == 5);
    picker_move(&p, -100);
    CHECK(p.selected == 0);
    // A new query starts again from the best match.
    picker_move(&p, 3);
    CHECK(query(&p, "c") && p.selected == 0);

    // Typing more on the end only looks again at what matched before, and
    // must give exactly what matching from scratch gives.
    {
        static const char *const STEPS[] = {"e", "ed", "ed ", "ed c", "ed cm", "ed cmD"};
        PickerMatch grown[8];
        isize grown_count;
        for (i = 0; i < ARRAY_COUNT(STEPS); i++) {
            CHECK(query(&p, "zz") && query(&p, "")); // from scratch from here on
            for (j = 0; j <= i; j++) CHECK(query(&p, STEPS[j]));
            grown_count = p.match_count;
            CHECK(grown_count <= 8);
            if (grown_count > 8) break;
            memcpy(grown, p.matches, (usize)grown_count * sizeof grown[0]);
            CHECK(query(&p, "zz") && query(&p, STEPS[i]));
            CHECK(p.match_count == grown_count);
            CHECK(memcmp(grown, p.matches, (usize)grown_count * sizeof grown[0]) == 0);
        }
        CHECK(query(&p, "ed cm") && p.match_count == 1 && query(&p, "ed cmD") && p.match_count == 0);
    }

    // Asking again with nothing changed leaves the selection where it is.
    CHECK(query(&p, "rope") && p.match_count == 2);
    picker_move(&p, 1);
    CHECK(picker_filter(&p) == CX_OK && p.selected == 1);
    // Items may arrive while the picker is open. Only they are looked at,
    // they take their place in the order, and what was selected stays
    // selected wherever it now is.
    CHECK(selected_is(&p, "tests/core/test_rope.c"));
    CHECK(picker_add(&p, S("rope.c"), 7) == CX_OK);        // a better match than either
    CHECK(picker_add(&p, S("nothing like it"), 8) == CX_OK); // no match
    CHECK(p.match_count == 2); // not until asked
    CHECK(picker_filter(&p) == CX_OK && p.match_count == 3 && p.count == 8);
    CHECK(selected_is(&p, "tests/core/test_rope.c") && p.matches[0].item == 6);
    // The same list as matching everything from scratch gives.
    {
        PickerMatch grown[3];
        memcpy(grown, p.matches, sizeof grown);
        CHECK(query(&p, "zz") && query(&p, "rope") && p.match_count == 3);
        CHECK(memcmp(grown, p.matches, sizeof grown) == 0);
    }
    // With nothing typed, new items go on the end and nothing moves.
    CHECK(query(&p, "") && p.match_count == 8);
    picker_move(&p, 2);
    CHECK(picker_add(&p, S("late"), 9) == CX_OK && picker_filter(&p) == CX_OK);
    CHECK(p.match_count == 9 && p.selected == 2 && p.matches[8].item == 8);
    // Typing more while items arrive: both are taken in at once.
    CHECK(picker_add(&p, S("later still"), 10) == CX_OK);
    CHECK(query(&p, "lat") && p.match_count == 2 && p.selected == 0);

    // Starting over forgets everything.
    CHECK(picker_begin(&p, "Other", never_called) == CX_OK);
    CHECK(p.count == 0 && p.query_len == 0 && picker_filter(&p) == CX_OK && p.match_count == 0);
    picker_destroy(&p);
    picker_destroy(&p); // harmless twice
}

// Adds `count` items with names that all hold the letters of "item" and
// of which one in ten also holds "rare".
static bool add_many(Picker *p, int count) {
    int i;
    for (i = 0; i < count; i++) {
        char name[64];
        int len = snprintf(name, sizeof name, "dir_%03d/%sitem_%06d.c", i % 500,
                           i % 10 == 3 ? "rare_" : "", i);
        if (picker_add(p, (Str){(const u8 *)name, len}, i) != CX_OK) return false;
    }
    return true;
}

// Sets the query without matching it.
static void set_query(Picker *p, const char *text) {
    p->query_len = (isize)strlen(text);
    memcpy(p->query, text, (usize)p->query_len);
}

// Matches in the smallest pieces there are until it is done. Returns how
// many pieces it took; 0 on failure.
static int match_in_pieces(Picker *p) {
    bool done = false;
    int pieces = 0;
    while (!done) {
        if (picker_filter_for(p, 1, &done) != CX_OK) return 0;
        pieces++;
        if (pieces > 100000) return 0;
    }
    return pieces;
}

// True if the two pickers have the same matches in the same order.
static bool same_matches(const Picker *a, const Picker *b) {
    return a->match_count == b->match_count &&
           (a->match_count == 0 ||
            memcmp(a->matches, b->matches, (usize)a->match_count * sizeof a->matches[0]) == 0);
}

// Matching a piece at a time gives what matching in one go gives, and
// until it is done the list in use is the last complete one.
static void test_picker_pieces(void) {
    static Picker p, whole;
    bool done = false;
    isize before;
    int pieces;

    CHECK(picker_begin(&p, "Pieces", never_called) == CX_OK);
    CHECK(picker_begin(&whole, "Whole", never_called) == CX_OK);
    CHECK(add_many(&p, 5000) && add_many(&whole, 5000));
    CHECK(picker_filter(&p) == CX_OK && p.match_count == 5000 && !picker_is_matching(&p));

    // A query typed: nothing changes until matching is asked for, and
    // then it comes in pieces, the old list standing meanwhile.
    set_query(&p, "rare");
    CHECK(picker_is_matching(&p) && p.match_count == 5000);
    CHECK(picker_filter_for(&p, 1, &done) == CX_OK && !done);
    CHECK(picker_is_matching(&p) && p.match_count == 5000 && picker_selected(&p) != NULL);
    picker_move(&p, 3); // the old list can still be moved in
    CHECK(p.selected == 3);
    pieces = match_in_pieces(&p);
    CHECK(pieces > 5 && !picker_is_matching(&p) && p.match_count == 500 && p.selected == 0);
    CHECK(query(&whole, "rare") && same_matches(&p, &whole));
    // Done is done: asking again does no work.
    CHECK(picker_filter_for(&p, 1, &done) == CX_OK && done);

    // More typed part of the way through: what was begun is dropped, and
    // the answer is the one for what is typed now.
    set_query(&p, "rare 7");
    CHECK(picker_filter_for(&p, 1, &done) == CX_OK && !done && p.match_count == 500);
    set_query(&p, "rare 77");
    CHECK(match_in_pieces(&p) > 0 && !picker_is_matching(&p));
    CHECK(query(&whole, "rare 77") && same_matches(&p, &whole) && p.match_count > 0);
    // A query that is not a longer form of the last: from every item.
    set_query(&p, "item 12");
    CHECK(picker_filter_for(&p, 1, &done) == CX_OK && !done);
    set_query(&p, "dir 4");
    CHECK(match_in_pieces(&p) > 5);
    CHECK(query(&whole, "dir 4") && same_matches(&p, &whole));

    // Items that come part of the way through are taken in before it is
    // called done.
    set_query(&p, "rare");
    CHECK(picker_filter_for(&p, 1, &done) == CX_OK && !done);
    CHECK(picker_add(&p, S("late/rare_one.c"), 5000) == CX_OK);
    CHECK(picker_add(&whole, S("late/rare_one.c"), 5000) == CX_OK);
    CHECK(match_in_pieces(&p) > 0 && p.match_count == 501);
    CHECK(query(&whole, "rare") && same_matches(&p, &whole));
    // And items that come when nothing else has changed: the selection
    // stays on its item.
    picker_move(&p, 2);
    before = p.matches[p.selected].item;
    CHECK(picker_add(&p, S("rare"), 5001) == CX_OK); // as good a match as there could be
    CHECK(picker_is_matching(&p));
    CHECK(match_in_pieces(&p) > 0 && p.match_count == 502);
    CHECK(p.matches[p.selected].item == before && p.matches[0].item == 5001);

    // Starting over in the middle of matching forgets the matching too.
    set_query(&p, "item");
    CHECK(picker_filter_for(&p, 1, &done) == CX_OK && !done);
    CHECK(picker_begin(&p, "Again", never_called) == CX_OK);
    CHECK(picker_filter_for(&p, 1, &done) == CX_OK && done && p.match_count == 0);

    picker_destroy(&p);
    picker_destroy(&whole);
}

static int by_score_then_item(const void *a, const void *b, void *ctx) {
    const PickerMatch *x = a, *y = b;
    (void)ctx;
    if (x->score != y->score) return x->score > y->score ? -1 : 1;
    return x->item < y->item ? -1 : x->item > y->item;
}

// A list of matches too long to sort in a frame has its best put first,
// in order; the rest follow, every one of them, in no promised order.
static void test_picker_long_lists(void) {
    enum { ITEMS = 60000, BEST = 2000 };
    static Picker p;
    static PickerMatch sorted[ITEMS];
    static u8 seen[ITEMS];
    isize i;
    bool ok = true;

    CHECK(picker_begin(&p, "Long", never_called) == CX_OK);
    CHECK(add_many(&p, ITEMS));
    CHECK(query(&p, "it") && p.match_count == ITEMS); // every item has an i and a t
    // Every item is there exactly once.
    for (i = 0; i < p.match_count && ok; i++) {
        ok = p.matches[i].item >= 0 && p.matches[i].item < ITEMS && !seen[p.matches[i].item];
        if (ok) seen[p.matches[i].item] = 1;
    }
    CHECK(ok);
    // The first two thousand are the two thousand a full sort would put
    // first, in that order.
    memcpy(sorted, p.matches, sizeof sorted);
    sort_array(sorted, ITEMS, sizeof sorted[0], by_score_then_item, NULL);
    CHECK(memcmp(sorted, p.matches, BEST * sizeof sorted[0]) == 0);
    // And nothing after them is better than the last of them.
    for (i = BEST; i < p.match_count && ok; i++) ok = p.matches[i].score <= p.matches[BEST - 1].score;
    CHECK(ok);

    // Narrowed to a list short enough, it is sorted through and through.
    CHECK(query(&p, "it rare") && p.match_count == ITEMS / 10);
    memcpy(sorted, p.matches, (usize)p.match_count * sizeof sorted[0]);
    sort_array(sorted, p.match_count, sizeof sorted[0], by_score_then_item, NULL);
    CHECK(memcmp(sorted, p.matches, (usize)p.match_count * sizeof sorted[0]) == 0);
    picker_destroy(&p);
}

static void test_picker_drawing(void) {
    static Picker p;
    Arena a;
    Theme theme = theme_default();
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char row[512];
    usize i;
    i32 x;
    int n;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    CHECK(picker_begin(&p, "Things", never_called) == CX_OK);
    for (i = 0; i < ARRAY_COUNT(NAMES); i++) {
        CHECK(picker_add(&p, (Str){(const u8 *)NAMES[i], (isize)strlen(NAMES[i])}, 0) == CX_OK);
    }
    CHECK(picker_set_note(&p, S("(note)")) == CX_OK);
    CHECK(query(&p, "rope"));

    // A frame with the title and the counts in it, the query, a rule, the
    // matches, and nothing outside the rectangle asked for.
    CHECK(grid_init(&g, &a, 40, 12) == CX_OK);
    grid_clear(&g, theme.text);
    CHECK(picker_render(&p, &theme, &a, &g, 2, 1, 36, 9, &cursor) == CX_OK);
    CHECK(row_is(&g, 0, "") && row_is(&g, 10, ""));
    CHECK(row_has(&g, 1, "Things") && row_has(&g, 1, "2/6 (note)"));
    CHECK(row_text(&g, 2, row) && strstr(row, " rope") != NULL);
    CHECK(cursor.visible && cursor.y == 2 && cursor.x == 2 + 2 + 4);
    CHECK(row_has(&g, 4, "src/core/rope.c") && row_has(&g, 5, "tests/core/test_rope.c"));
    CHECK(row_text(&g, 6, row) && strstr(row, "README") == NULL);
    CHECK(grid_cell_text(&g, grid_cell_const(&g, 1, 4)).ptr[0] == ' '); // left of the frame
    CHECK(grid_cell_text(&g, grid_cell_const(&g, 38, 4)).ptr[0] == ' '); // right of it

    // The selected row is marked, and the letters that matched stand out:
    // "rope" in "src/core/rope.c" starts 9 in, and the text starts at x 4.
    CHECK(style_eq(grid_cell_const(&g, 4, 4)->style, theme.picker_selected));
    CHECK(style_eq(grid_cell_const(&g, 30, 4)->style, theme.picker_selected)); // the whole row
    CHECK(style_eq(grid_cell_const(&g, 4, 5)->style, theme.text));
    for (x = 0; x < 4; x++) {
        Style s = grid_cell_const(&g, 4 + 9 + x, 4)->style;
        CHECK(s.attrs & ATTR_BOLD);
        CHECK(!(grid_cell_const(&g, 4 + 8, 4)->style.attrs & ATTR_BOLD));
    }

    // An item too long for the frame is cut at its edge; a wide character
    // that would straddle the edge is left off.
    CHECK(picker_begin(&p, "Long", never_called) == CX_OK);
    CHECK(picker_add(&p, S("0123456789abcdefghijklmnopqrstuvwxyz"), 0) == CX_OK);
    CHECK(picker_add(&p, S("0123456789012\xE6\x97\xA5\xE6\x9C\xAC"), 0) == CX_OK);
    CHECK(picker_filter(&p) == CX_OK);
    grid_clear(&g, theme.text);
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 20, 8, &cursor) == CX_OK);
    CHECK(row_text(&g, 3, row) && strstr(row, "0123456789abcdef") != NULL && strstr(row, "g") == NULL);
    CHECK(row_text(&g, 4, row) && strstr(row, "0123456789012\xE6\x97\xA5") != NULL &&
          strstr(row, "\xE6\x9C\xAC") == NULL);

    // More items than rows: the list scrolls to keep the selection in view.
    CHECK(picker_begin(&p, "Many", never_called) == CX_OK);
    for (n = 0; n < 50; n++) {
        char name[32];
        snprintf(name, sizeof name, "item-%02d", n);
        CHECK(picker_add(&p, (Str){(const u8 *)name, (isize)strlen(name)}, n) == CX_OK);
    }
    CHECK(picker_filter(&p) == CX_OK && picker_list_rows(9) == 5);
    grid_clear(&g, theme.text);
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 30, 9, &cursor) == CX_OK);
    CHECK(row_has(&g, 3, "item-00") && row_has(&g, 7, "item-04") && p.top == 0);
    picker_move(&p, 7);
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 30, 9, &cursor) == CX_OK);
    CHECK(p.top == 3 && row_has(&g, 7, "item-07") && row_has(&g, 3, "item-03"));
    picker_move(&p, -1);
    picker_move(&p, -1); // still on screen: no scrolling
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 30, 9, &cursor) == CX_OK && p.top == 3);
    picker_move(&p, -100);
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 30, 9, &cursor) == CX_OK && p.top == 0);
    picker_move(&p, -1); // round to the last
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 30, 9, &cursor) == CX_OK);
    CHECK(p.top == 45 && row_has(&g, 7, "item-49"));

    // No room for a picker: nothing is drawn, and nothing breaks.
    grid_clear(&g, theme.text);
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 5, 9, &cursor) == CX_OK && !cursor.visible);
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 30, 4, &cursor) == CX_OK && !cursor.visible);
    CHECK(row_is(&g, 0, "") && row_is(&g, 3, ""));

    picker_destroy(&p);
    arena_destroy(&a);
}

static void test_buffer_picker(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    editor_resize(&f.ed, 60, 16);
    // Three buffers; none of the files exists, which is fine.
    command(&f, "o celix_pick_alpha.txt");
    command(&f, "o celix_pick_beta.txt");
    command(&f, "o celix_pick_gamma.txt");
    press(&f, "i x esc");
    f.ed.message[0] = 0;

    press(&f, "space b");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 3);
    // The buffer shown before this one is first, this one last.
    CHECK(selected_is(&f.ed.picker, "celix_pick_beta.txt"));
    CHECK(str_eq(f.ed.picker.items[2].text, S("celix_pick_gamma.txt [+]")));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "Buffers") && row_has(&g, 1, "3/3"));
    CHECK(row_has(&g, 4, "celix_pick_beta.txt") && cursor.visible && cursor.y == 2);
    CHECK(row_has(&g, 14, "PICK")); // the status line says what mode this is

    // Keys go to the picker: letters are typed, not run as commands.
    // Typing alone does not match the list again: that waits until the
    // list is next needed, here by drawing it.
    type(&f, "alq");
    CHECK(f.ed.mode == MODE_PICKER && !f.ed.quit && f.ed.picker.match_count == 3);
    CHECK(draw(&f, &g, &cursor) && f.ed.picker.match_count == 0 && row_has(&g, 1, "0/3"));
    press(&f, "backspace");
    CHECK(draw(&f, &g, &cursor) && f.ed.picker.match_count == 1);
    CHECK(selected_is(&f.ed.picker, "celix_pick_alpha.txt"));
    type(&f, "2"); // a digit is typed too, not a count
    CHECK(f.ed.picker.query_len == 3 && f.ed.count == 0);
    press(&f, "backspace enter");
    CHECK(f.ed.mode == MODE_NORMAL && str_eq(f.ed.doc->path, S("celix_pick_alpha.txt")));
    // Choosing is a jump: back returns to where the picker was opened.
    press(&f, "C-o");
    CHECK(str_eq(f.ed.doc->path, S("celix_pick_gamma.txt")));

    // Moving, and leaving without choosing.
    press(&f, "space b down C-n up tab");
    CHECK(f.ed.picker.selected == 2);
    press(&f, "home end pageup");
    CHECK(f.ed.picker.selected == 0);
    press(&f, "S-tab"); // round to the last
    CHECK(f.ed.picker.selected == 2);
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && str_eq(f.ed.doc->path, S("celix_pick_gamma.txt")));
    press(&f, "space b");
    type(&f, "a");
    press(&f, "C-c");
    CHECK(f.ed.mode == MODE_NORMAL);
    // Opened again, a picker starts empty; backing out of nothing leaves.
    press(&f, "space b");
    CHECK(f.ed.picker.query_len == 0 && f.ed.picker.match_count == 3);
    press(&f, "backspace");
    CHECK(f.ed.mode == MODE_NORMAL);
    // Enter with nothing matching does nothing, and the picker stays.
    press(&f, "space b");
    type(&f, "zzzz");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_PICKER);
    // Pasting types into it, up to the first line break.
    press(&f, "backspace backspace backspace backspace");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.query_len == 0);
    editor_handle_paste(&f.ed, S("alpha\nbeta"));
    CHECK(f.ed.picker.query_len == 5 && draw(&f, &g, &cursor));
    CHECK(selected_is(&f.ed.picker, "celix_pick_alpha.txt"));
    press(&f, "esc");

    // Keys that arrive together, with no drawing between them, still act
    // on the list for everything typed: moving and choosing bring it up to
    // date first.
    press(&f, "space b");
    type(&f, "pick");
    press(&f, "down");
    CHECK(f.ed.picker.match_count == 3 && f.ed.picker.selected == 1);
    press(&f, "esc space b");
    type(&f, "gam");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && str_eq(f.ed.doc->path, S("celix_pick_gamma.txt")));
    press(&f, "space b");
    type(&f, "alpha");
    press(&f, "backspace backspace backspace backspace backspace");
    type(&f, "bet");
    press(&f, "enter");
    CHECK(str_eq(f.ed.doc->path, S("celix_pick_beta.txt")));
    press(&f, "space b esc");

    // From select mode it returns to select mode.
    press(&f, "v space b esc");
    CHECK(f.ed.mode == MODE_SELECT);
    press(&f, "esc");

    // The picker's keys are a keymap like any other.
    CHECK(editor_load_config_text(&f.ed, S("t"),
                                  S("[keys.picker]\nC-j = \"picker_next\"\nC-k = \"picker_previous\"\n"),
                                  &(Err){0}) == CX_OK);
    CHECK(f.ed.config.total == 0);
    press(&f, "space b C-j C-j C-k");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.selected == 1);
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL);
    fixture_end(&f);
}

// The file picker lists what is below the current directory, which for a
// test is wherever it was started from: so one file is put there to find.
#define PROBE "celix_picker_probe_zqx.txt"

static void test_file_picker(void) {
    static Fixture f; // too big for the stack
    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    CHECK(test_write_file(&f.check, S(PROBE), S("found me\n")));

    // (The current directory, not the project: where the project's top is
    // depends on what lies above the directory the tests are run in.)
    press(&f, "space F");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count > 0);
    CHECK(strcmp(f.ed.picker.title, "Open file") == 0);
    type(&f, "probezqx");
    CHECK(picker_filter(&f.ed.picker) == CX_OK && selected_is(&f.ed.picker, PROBE));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && str_eq(f.ed.doc->path, S(PROBE)) && text_is(&f, "found me\n"));
    CHECK(f.ed.buffer_count == 1); // it took the untouched scratch buffer's place

    // Choosing a file that is already open shows it rather than opening it
    // twice.
    command(&f, "new");
    press(&f, "space F");
    type(&f, "probezqx");
    press(&f, "enter");
    CHECK(str_eq(f.ed.doc->path, S(PROBE)) && f.ed.buffer_count == 2);

    // The project's files are a picker of the same kind.
    press(&f, "space f");
    CHECK(f.ed.mode == MODE_PICKER && strcmp(f.ed.picker.title, "Open file") == 0);
    press(&f, "esc");

    test_remove_file(&f.check, S(PROBE));
    fixture_end(&f);
}

#define TREE "celix_picker_tree"

static void make_tree(Fixture *f) {
    static const char *const DIRS[] = {TREE, TREE "/.celix", TREE "/src", TREE "/src/deep"};
    usize i;
    for (i = 0; i < ARRAY_COUNT(DIRS); i++) {
        Status st = dir_create(&f->check, (Str){(const u8 *)DIRS[i], (isize)strlen(DIRS[i])});
        CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    }
    CHECK(test_write_file(&f->check, S(TREE "/top.txt"), S("top\n")));
    CHECK(test_write_file(&f->check, S(TREE "/src/mid.txt"), S("mid\n")));
    CHECK(test_write_file(&f->check, S(TREE "/src/deep/low.txt"), S("low\n")));
}

static void remove_tree(Fixture *f) {
    static const char *const FILES[] = {TREE "/top.txt", TREE "/src/mid.txt",
                                        TREE "/src/deep/low.txt"};
    static const char *const DIRS[] = {TREE "/src/deep", TREE "/src", TREE "/.celix", TREE};
    usize i;
    for (i = 0; i < ARRAY_COUNT(FILES); i++) {
        Status st = file_remove(&f->check, (Str){(const u8 *)FILES[i], (isize)strlen(FILES[i])});
        CHECK(st == CX_OK || st == CX_ERR_NOT_FOUND);
    }
    for (i = 0; i < ARRAY_COUNT(DIRS); i++) {
        Status st = dir_remove(&f->check, (Str){(const u8 *)DIRS[i], (isize)strlen(DIRS[i])});
        CHECK(st == CX_OK);
    }
}

static bool has_item(const Fixture *f, const char *want) {
    Str text = {(const u8 *)want, (isize)strlen(want)};
    isize i;
    for (i = 0; i < f->ed.picker.count; i++) {
        if (str_eq(f->ed.picker.items[i].text, text)) return true;
    }
    return false;
}

// From a directory inside a project: its files alone, or the project's.
static void test_file_picker_roots(void) {
    static Fixture f; // too big for the stack
    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    make_tree(&f);

    // Below the directory itself: paths are given from it.
    CHECK(file_picker_open(&f.ed, S(TREE "/src"), false) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2);
    CHECK(has_item(&f, "mid.txt") && has_item(&f, "deep/low.txt"));
    press(&f, "esc");
    // From the top of the project it is in: paths are given from there,
    // and the marker directory, being hidden, is not listed.
    CHECK(file_picker_open(&f.ed, S(TREE "/src/deep"), true) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 3);
    CHECK(has_item(&f, "top.txt") && has_item(&f, "src/mid.txt") && has_item(&f, "src/deep/low.txt"));
    // What is chosen is opened where it is, not where the path would
    // lead from the current directory.
    type(&f, "low");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && text_is(&f, "low\n"));
    CHECK(f.ed.doc->path.len > 7 &&
          memcmp(f.ed.doc->path.ptr + f.ed.doc->path.len - 7, "low.txt", 7) == 0);
    // A directory that is not there says so and opens nothing.
    f.ed.message[0] = 0;
    CHECK(file_picker_open(&f.ed, S("celix_no_such_dir"), false) != CX_OK || f.ed.message[0] != 0);
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.message[0] != 0);

    remove_tree(&f);
    fixture_end(&f);
}

static char chosen[128];

static Status remember_choice(Editor *ed, const PickerItem *item) {
    usize len = (usize)item->text.len < sizeof chosen - 1 ? (usize)item->text.len : sizeof chosen - 1;
    (void)ed;
    memcpy(chosen, item->text.ptr, len);
    chosen[len] = 0;
    return CX_OK;
}

static void count_wake(void *user) {
    int *wakes = user;
    (*wakes)++;
}

// With an event loop the files are listed on another thread.
static void test_file_picker_background(void) {
    static Fixture f; // too big for the stack
    Arena loop_arena; // the loop outlives the editor, so it is not in the fixture's
    Loop *loop = NULL;
    Err err = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    int wakes = 0, i;

    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    CHECK(arena_init(&loop_arena, MB(4)) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (!loop) return;
    editor_attach_loop(&f.ed, loop, count_wake, &wakes);
    editor_resize(&f.ed, 60, 14);
    make_tree(&f);

    // The picker opens at once, empty, and says what it is waiting for.
    CHECK(file_picker_open(&f.ed, S(TREE), false) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0 && file_picker_running(&f.ed) == 1);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "(listing)"));
    type(&f, "mid"); // typing ahead is fine
    CHECK(loop_run(loop) == CX_OK);
    CHECK(wakes == 1 && file_picker_running(&f.ed) == 0 && f.ed.picker.count == 3);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "1/3") && row_has(&g, 4, "src/mid.txt"));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && text_is(&f, "mid\n"));

    // Left before the list has come: nothing turns up later, in this
    // picker or the next.
    wakes = 0;
    CHECK(file_picker_open(&f.ed, S(TREE), false) == CX_OK);
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.file_picker.current == NULL);
    press(&f, "space b");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 1);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(f.ed.picker.count == 1 && wakes == 0 && file_picker_running(&f.ed) == 0);
    press(&f, "esc");

    // Opened again and again without waiting: each takes the place of
    // the one before, and the last is the one that fills the picker.
    for (i = 0; i < 6; i++) {
        Str dir = S(TREE);
        if (i % 2) dir = S(TREE "/src");
        CHECK(file_picker_open(&f.ed, dir, false) == CX_OK);
    }
    CHECK(loop_run(loop) == CX_OK && file_picker_running(&f.ed) == 0);
    if (f.ed.mode == MODE_PICKER) {
        CHECK(f.ed.picker.count == 2 && has_item(&f, "deep/low.txt"));
        press(&f, "esc");
    } else {
        // Every walk was still stopping when the last was asked for.
        CHECK(message_text(&f, "Still busy"));
    }

    // An empty directory closes the picker and says so.
    CHECK(file_picker_open(&f.ed, S(TREE "/.celix"), false) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "No files here"));

    // The editor closed while a walk is going waits for the walk.
    CHECK(file_picker_open(&f.ed, S(TREE), false) == CX_OK);
    remove_tree(&f);
    fixture_end(&f);
    CHECK(job_live_count(loop) == 0);
    loop_destroy(loop);
    arena_destroy(&loop_arena);
}

// In the editor, with an event loop: a list too long to match in a frame
// is matched over several, keys are taken between them, and the frame
// says that the list is not final yet.
static void test_picker_between_frames(void) {
    static Fixture f; // too big for the stack
    Arena loop_arena; // the loop outlives the editor, so it is not in the fixture's
    Loop *loop = NULL;
    Err err = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char row[512];
    int wakes = 0, frames = 0;

    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    CHECK(arena_init(&loop_arena, MB(4)) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (!loop) return;
    editor_attach_loop(&f.ed, loop, count_wake, &wakes);
    editor_resize(&f.ed, 70, 14);

    // The buffer picker, with a great many items put in behind its back.
    press(&f, "space b");
    CHECK(f.ed.mode == MODE_PICKER && add_many(&f.ed.picker, 400000));
    type(&f, "it");
    CHECK(draw(&f, &g, &cursor) && picker_is_matching(&f.ed.picker));
    CHECK(f.ed.picker_timer != NULL && row_text(&g, 1, row) && strstr(row, "...") != NULL);
    CHECK(f.ed.picker.match_count == 1); // still the list from before the typing
    // Each turn of the loop asks for a frame, and each frame does a piece.
    while (picker_is_matching(&f.ed.picker) && frames < 10000) {
        CHECK(loop_run(loop) == CX_OK);
        CHECK(draw(&f, &g, &cursor));
        frames++;
    }
    CHECK(frames > 1 && wakes == frames && f.ed.picker_timer == NULL);
    CHECK(f.ed.picker.match_count == 400000);
    CHECK(row_text(&g, 1, row) && strstr(row, "...") == NULL && strstr(row, "400000/400001"));

    // A key between pieces changes what is being matched for.
    type(&f, " rare");
    CHECK(draw(&f, &g, &cursor) && picker_is_matching(&f.ed.picker));
    type(&f, " 777");
    frames = 0;
    while (picker_is_matching(&f.ed.picker) && frames < 10000) {
        CHECK(loop_run(loop) == CX_OK && draw(&f, &g, &cursor));
        frames++;
    }
    CHECK(f.ed.picker.match_count > 0 && f.ed.picker.match_count < 40000);
    // Enter does not wait for a frame: the list is finished there and
    // then, and the best match for everything typed is the one chosen.
    press(&f, "backspace backspace backspace backspace");
    type(&f, " 123453");
    CHECK(picker_is_matching(&f.ed.picker));
    f.ed.picker.accept = remember_choice;
    chosen[0] = 0;
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && strstr(chosen, "rare_item_123453") != NULL);

    // Leaving in the middle of matching leaves nothing behind.
    press(&f, "space b");
    CHECK(add_many(&f.ed.picker, 400000));
    type(&f, "it");
    CHECK(draw(&f, &g, &cursor) && f.ed.picker_timer != NULL);
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.picker_timer == NULL);
    wakes = 0;
    CHECK(loop_run(loop) == CX_OK && wakes == 0);

    // Closed in the middle of matching, too.
    press(&f, "space b");
    CHECK(add_many(&f.ed.picker, 400000));
    type(&f, "it");
    CHECK(draw(&f, &g, &cursor) && f.ed.picker_timer != NULL);
    wakes = 0;
    fixture_end(&f);
    // The timer was cancelled with the editor: it never fires, and is
    // gone once the loop has had a turn to let go of it.
    CHECK(loop_run(loop) == CX_OK && wakes == 0 && loop_live_timers(loop) == 0);
    loop_destroy(loop);
    arena_destroy(&loop_arena);
}

void test_picker(void) {
    test_picker_list();
    test_picker_pieces();
    test_picker_long_lists();
    test_picker_drawing();
    test_buffer_picker();
    test_file_picker();
    test_file_picker_roots();
    test_file_picker_background();
    test_picker_between_frames();
}
