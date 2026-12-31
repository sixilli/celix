// The picker: the list and its drawing, then as the editor uses it.
#include "editor/picker.h"

#include "core/sort.h"
#include "core/str.h"

#include "platform/file.h"
#include "platform/job.h"
#include "platform/os.h"

#include "editor_fixture.h"

static const char *const NAMES[] = {
    "README.md",
    "src/editor/command.c",
    "src/editor/editor.c",
    "src/core/rope.c",
    "tests/core/test_rope.c",
    "docs/\xE6\x97\xA5\xE6\x9C\xAC.md", // two wide characters
};

// True if the selected item's text, or with columns its last field, is `want`.
static bool selected_is(const Picker *p, const char *want) {
    const PickerItem *item = picker_selected(p);
    Str text = item ? picker_item_field(item, p->column_count > 0 ? p->column_count - 1 : 0)
                    : (Str){0};
    bool ok = item && str_eq(text, str_from_cstr(want));
    if (!ok) fprintf(stderr, "  selected is \"%.*s\"\n", (int)text.len, (const char *)text.ptr);
    return ok;
}

static bool query(Picker *p, const char *text) {
    line_edit_clear(&p->query);
    return line_edit_insert(&p->query, str_from_cstr(text)) == CX_OK && picker_filter(p) == CX_OK;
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
        CHECK(picker_add(&p, str_from_cstr(NAMES[i]), (i64)i * 10) == CX_OK);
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
    CHECK(p.count == 0 && p.query.len == 0 && picker_filter(&p) == CX_OK && p.match_count == 0);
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
    line_edit_clear(&p->query);
    CHECK(line_edit_insert(&p->query, str_from_cstr(text)) == CX_OK);
}

// True if the two pickers have the same matches in the same order.
static bool same_matches(const Picker *a, const Picker *b) {
    return a->match_count == b->match_count &&
           (a->match_count == 0 ||
            memcmp(a->matches, b->matches, (usize)a->match_count * sizeof a->matches[0]) == 0);
}

static int background_wakes;

static void count_background_wake(void *user) {
    (void)user;
    background_wakes++;
}

// Asks for the matches with an event loop. True if a job was started.
static bool filter_soon(Picker *p, Loop *loop) {
    CHECK(picker_filter_soon(p, loop, count_background_wake, NULL) == CX_OK);
    return picker_running(p);
}

// A long list is matched on a worker, giving what matching in one go
// gives; until it is back the list in use is the last complete one, and a
// result that is no longer wanted is dropped. A short one is matched there
// and then.
static void test_picker_background(void) {
    static Picker p, whole;
    Arena loop_arena;
    Loop *loop = NULL;
    Err err = {0};
    isize before;

    CHECK(arena_init(&loop_arena, MB(4)) == CX_OK && loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (!loop) return;
    CHECK(picker_begin(&p, "Background", never_called) == CX_OK);
    CHECK(picker_begin(&whole, "Whole", never_called) == CX_OK);
    CHECK(add_many(&p, 50000) && add_many(&whole, 50000));
    CHECK(picker_filter(&p) == CX_OK && p.match_count == 50000);

    // A query typed: the job is started and the old list stands meanwhile.
    set_query(&p, "rare");
    CHECK(filter_soon(&p, loop) && picker_is_matching(&p) && p.match_count == 50000);
    picker_move(&p, 3); // the old list can still be moved in
    CHECK(p.selected == 3);
    background_wakes = 0;
    CHECK(loop_run(loop) == CX_OK && background_wakes == 1 && !picker_running(&p));
    CHECK(!picker_is_matching(&p) && p.match_count == 5000 && p.selected == 0);
    CHECK(query(&whole, "rare") && same_matches(&p, &whole));
    CHECK(!filter_soon(&p, loop)); // done is done

    // More typed while it runs: what was begun is cancelled, and the answer
    // is the one for what is typed now.
    set_query(&p, "rare 7");
    CHECK(!filter_soon(&p, loop) && !picker_is_matching(&p)); // 5000 to look at: there and then
    set_query(&p, "item");
    CHECK(filter_soon(&p, loop));
    set_query(&p, "dir 4");
    CHECK(filter_soon(&p, loop)); // the one running is told to stop, and still has to end
    CHECK(loop_run(loop) == CX_OK && picker_is_matching(&p));
    CHECK(filter_soon(&p, loop) && loop_run(loop) == CX_OK && !picker_is_matching(&p));
    CHECK(query(&whole, "dir 4") && same_matches(&p, &whole));

    // Items that come while it runs are looked at after it.
    set_query(&p, "rare");
    CHECK(filter_soon(&p, loop));
    CHECK(picker_add(&p, S("late/rare_one.c"), 50000) == CX_OK);
    CHECK(picker_add(&whole, S("late/rare_one.c"), 50000) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && p.filtered_count == 50000 && picker_is_matching(&p));
    CHECK(!filter_soon(&p, loop) && p.match_count == 5001);
    CHECK(query(&whole, "rare") && same_matches(&p, &whole));
    // The list matched there and then while a job runs for the same query:
    // the job's answer is not newer, so it is dropped and the selection stays.
    set_query(&p, "item");
    CHECK(filter_soon(&p, loop) && picker_filter(&p) == CX_OK);
    picker_move(&p, 2);
    before = p.matches[p.selected].item;
    CHECK(loop_run(loop) == CX_OK && p.matches[p.selected].item == before);

    // Starting over while a job runs: its answer is for items gone.
    set_query(&p, "dir");
    CHECK(filter_soon(&p, loop));
    CHECK(picker_begin(&p, "Again", never_called) == CX_OK && picker_add(&p, S("one"), 0) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && p.match_count == 0 && p.count == 1);
    CHECK(!filter_soon(&p, loop) && p.match_count == 1);
    // And the copy of the items is made again for the new ones.
    CHECK(add_many(&p, 20000));
    set_query(&p, "rare");
    CHECK(filter_soon(&p, loop) && loop_run(loop) == CX_OK && p.match_count == 2000);
    // Put away while a job runs: nothing is woken.
    set_query(&p, "item");
    CHECK(filter_soon(&p, loop));
    picker_stop(&p);
    background_wakes = 0;
    CHECK(loop_run(loop) == CX_OK && background_wakes == 0 && picker_is_matching(&p));

    picker_destroy(&p);
    picker_destroy(&whole);
    CHECK(job_live_count(loop) == 0);
    loop_destroy(loop);
    arena_destroy(&loop_arena);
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

static bool cell_is(const Grid *g, i32 x, i32 y, char want) {
    return grid_cell_text(g, grid_cell_const(g, x, y)).ptr[0] == (u8)want;
}

// Items in columns: words look in the columns that filter, `%name` sends
// them to one column, and the columns are drawn aligned under their names.
// Items can be marked.
// A column is as wide as its widest field however the terminal counts
// ambiguous-width characters.
static void test_picker_column_widths(void) {
    static const PickerColumn COLUMNS[] = {{"line", false, false}, {"text", true, false}};
    static Picker p;
    Str fields[2] = {S("1"), S("\xC2\xA7\xC2\xA7\xC2\xA7\xC2\xA7\xC2\xA7\xC2\xA7")};

    CHECK(picker_begin(&p, "Widths", never_called) == CX_OK);
    picker_set_columns(&p, COLUMNS, 2);
    CHECK(picker_add_fields(&p, fields, 0) == CX_OK);
    CHECK(p.column_width[0][1] == 6 && p.column_width[1][1] == 12);
    CHECK(p.column_width[0][0] == 4 && p.column_width[1][0] == 4);
    picker_destroy(&p);
}

static void test_picker_columns(void) {
    static const PickerColumn COLUMNS[] = {
        {"line", false, false}, {"severity", true, false}, {"message", true, false}};
    static const char *const ROWS[][3] = {
        {"1:1", "error", "unused variable x"},
        {"2:4", "warning", "unused import"},
        {"10:2", "error", "missing semicolon"},
        {"7:7", "hint", "consider err\nhandling"},
    };
    static Picker p;
    Arena a;
    Theme theme = theme_default();
    Grid g;
    ViewCursor cursor = {0, 0, false};
    usize i;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    CHECK(picker_begin(&p, "Columns", never_called) == CX_OK);
    picker_set_columns(&p, COLUMNS, 3);
    for (i = 0; i < ARRAY_COUNT(ROWS); i++) {
        Str fields[3] = {str_from_cstr(ROWS[i][0]), str_from_cstr(ROWS[i][1]),
                         str_from_cstr(ROWS[i][2])};
        CHECK(picker_add_fields(&p, fields, (i64)i) == CX_OK);
    }
    CHECK(str_eq(picker_item_field(&p.items[3], 2), S("consider err handling")));
    CHECK(str_eq(picker_item_field(&p.items[2], 0), S("10:2")) &&
          picker_item_field(&p.items[2], 5).len == 0);

    // Plain words look in the severity and the message, not the line.
    CHECK(query(&p, "unused") && p.match_count == 2);
    CHECK(query(&p, "10") && p.match_count == 0);
    CHECK(query(&p, "err") && p.match_count == 3);
    // `%name`, or the start of one, sends the words after it to that column.
    CHECK(query(&p, "%line 10") && p.match_count == 1 && picker_selected(&p)->data == 2);
    CHECK(query(&p, "%sev err") && p.match_count == 2);
    CHECK(query(&p, "%sev err %mes unused") && p.match_count == 1 && picker_selected(&p)->data == 0);
    CHECK(query(&p, "%zz") && p.match_count == 0); // no such column: an ordinary word
    // A `%` alone matches only what has one, and grown into a column's name
    // matches everything again: typed a letter at a time, not only the
    // earlier matches are looked at.
    CHECK(query(&p, "%") && p.match_count == 0);
    CHECK(line_edit_insert(&p.query, S("s")) == CX_OK && picker_filter(&p) == CX_OK &&
          p.match_count == 4);

    // Marks, one at a time and all at once; they stay with their items
    // whatever is typed.
    CHECK(query(&p, ""));
    picker_toggle_mark(&p);
    CHECK(p.items[0].marked && p.marked_count == 1);
    picker_mark_all(&p);
    CHECK(p.marked_count == 4 && p.items[3].marked);
    picker_mark_all(&p); // all marked: unmarks them
    CHECK(p.marked_count == 0 && !p.items[0].marked);
    CHECK(query(&p, "unused"));
    picker_mark_all(&p);
    CHECK(query(&p, "") && p.marked_count == 2 && p.items[1].marked && !p.items[2].marked);

    // Drawn: the names over the columns, each column as wide as its widest
    // field or name, two cells apart; a marked item has a star before it.
    CHECK(grid_init(&g, &a, 50, 10) == CX_OK);
    grid_clear(&g, theme.text, false);
    CHECK(query(&p, "%mes unused"));
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 50, 9, &cursor) == CX_OK);
    CHECK(row_has(&g, 0, "2/4 2 marked") && picker_list_rows(&p, 9) == 4);
    CHECK(cell_is(&g, 2, 3, 'l') && cell_is(&g, 8, 3, 's') && cell_is(&g, 18, 3, 'm'));
    // The shorter message is the better match, so first.
    CHECK(cell_is(&g, 1, 4, '*') && cell_is(&g, 2, 4, '2') && cell_is(&g, 8, 4, 'w'));
    CHECK(cell_is(&g, 18, 4, 'u') && cell_is(&g, 8, 5, 'e') && cell_is(&g, 18, 5, 'u'));
    // The words matched are picked out in the column they matched in.
    CHECK((grid_cell_const(&g, 18, 4)->style.attrs & ATTR_BOLD) &&
          !(grid_cell_const(&g, 8, 4)->style.attrs & ATTR_BOLD));

    picker_destroy(&p);
    arena_destroy(&a);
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
        CHECK(picker_add(&p, str_from_cstr(NAMES[i]), 0) == CX_OK);
    }
    CHECK(picker_set_note(&p, S("(note)")) == CX_OK);
    CHECK(query(&p, "rope"));

    // A frame with the title and the counts in it, the query, a rule, the
    // matches, and nothing outside the rectangle asked for.
    CHECK(grid_init(&g, &a, 40, 12) == CX_OK);
    grid_clear(&g, theme.text, false);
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
    grid_clear(&g, theme.text, false);
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 20, 8, &cursor) == CX_OK);
    CHECK(row_text(&g, 3, row) && strstr(row, "0123456789abcdef") != NULL && strstr(row, "g") == NULL);
    CHECK(row_text(&g, 4, row) && strstr(row, "0123456789012\xE6\x97\xA5") != NULL &&
          strstr(row, "\xE6\x9C\xAC") == NULL);

    // A path of a picker that cuts on the left keeps its end, and says it
    // has been cut.
    CHECK(picker_begin(&p, "Paths", never_called) == CX_OK);
    p.cut_left = true;
    CHECK(picker_add(&p, S("0123456789/0123456789/0123456789/0123456789/0123456789/file.c"), 0) ==
          CX_OK);
    CHECK(picker_filter(&p) == CX_OK);
    grid_clear(&g, theme.text, false);
    CHECK(picker_render(&p, &theme, &a, &g, 0, 0, 20, 8, &cursor) == CX_OK);
    CHECK(row_text(&g, 3, row) && strstr(row, "\xE2\x80\xA6") != NULL && strstr(row, "/file.c") != NULL &&
          strstr(row, "0123456789/0123456789/0123456789/0123456789/0123456789") == NULL);

    // More items than rows: the list scrolls to keep the selection in view.
    CHECK(picker_begin(&p, "Many", never_called) == CX_OK);
    for (n = 0; n < 50; n++) {
        char name[32];
        snprintf(name, sizeof name, "item-%02d", n);
        CHECK(picker_add(&p, str_from_cstr(name), n) == CX_OK);
    }
    CHECK(picker_filter(&p) == CX_OK && picker_list_rows(&p, 9) == 5);
    grid_clear(&g, theme.text, false);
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
    grid_clear(&g, theme.text, false);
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
    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 16);
    // Three buffers; none of the files exists, which is fine.
    command(&f, "o celix_pick_alpha.txt");
    command(&f, "o celix_pick_beta.txt");
    command(&f, "o celix_pick_gamma.txt");
    press(&f, "i x esc");
    f.ed.message[0] = 0;

    press(&f, "space b b");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 3);
    // The buffer shown before this one is first, this one last.
    CHECK(selected_is(&f.ed.picker, "celix_pick_beta.txt"));
    // Flags: the buffer being edited, with unsaved changes.
    CHECK(str_eq(picker_item_field(&f.ed.picker.items[2], 0), S("*+")));
    CHECK(str_eq(picker_item_field(&f.ed.picker.items[2], 1), S("celix_pick_gamma.txt")));
    // Over the text, which starts below the buffer line; the columns' names
    // over the list.
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "Buffers") && row_has(&g, 2, "3/3"));
    CHECK(row_has(&g, 5, "flags  path") && row_has(&g, 8, "*+     celix_pick_gamma.txt"));
    CHECK(row_has(&g, 6, "celix_pick_beta.txt") && cursor.visible && cursor.y == 3);
    CHECK(row_has(&g, 14, "PICK")); // the status line says what mode this is

    // Keys go to the picker: letters are typed, not run as commands.
    // Typing alone does not match the list again: that waits until the
    // list is next needed, here by drawing it.
    type(&f, "alq");
    CHECK(f.ed.mode == MODE_PICKER && !f.ed.quit && f.ed.picker.match_count == 3);
    CHECK(draw(&f, &g, &cursor) && f.ed.picker.match_count == 0 && row_has(&g, 2, "0/3"));
    press(&f, "backspace");
    CHECK(draw(&f, &g, &cursor) && f.ed.picker.match_count == 1);
    CHECK(selected_is(&f.ed.picker, "celix_pick_alpha.txt"));
    type(&f, "2"); // a digit is typed too, not a count
    CHECK(f.ed.picker.query.len == 3 && f.ed.count == 0);
    press(&f, "backspace enter");
    CHECK(f.ed.mode == MODE_NORMAL && str_eq(f.ed.doc->path, S("celix_pick_alpha.txt")));
    // Choosing is a jump: back returns to where the picker was opened.
    press(&f, "C-o");
    CHECK(str_eq(f.ed.doc->path, S("celix_pick_gamma.txt")));

    // Moving, and leaving without choosing.
    press(&f, "space b b down C-n up tab");
    CHECK(f.ed.picker.selected == 2);
    press(&f, "home end pageup");
    CHECK(f.ed.picker.selected == 0);
    press(&f, "S-tab"); // round to the last
    CHECK(f.ed.picker.selected == 2);
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && str_eq(f.ed.doc->path, S("celix_pick_gamma.txt")));
    press(&f, "space b b");
    type(&f, "a");
    press(&f, "C-c");
    CHECK(f.ed.mode == MODE_NORMAL);
    // Opened again, a picker starts empty; backing out of nothing leaves.
    press(&f, "space b b");
    CHECK(f.ed.picker.query.len == 0 && f.ed.picker.match_count == 3);
    press(&f, "backspace");
    CHECK(f.ed.mode == MODE_NORMAL);
    // Enter with nothing matching does nothing, and the picker stays.
    press(&f, "space b b");
    type(&f, "zzzz");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_PICKER);
    // Pasting types into it, up to the first line break.
    press(&f, "backspace backspace backspace backspace");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.query.len == 0);
    editor_handle_paste(&f.ed, S("alpha\nbeta"));
    CHECK(f.ed.picker.query.len == 5);
    CHECK(draw(&f, &g, &cursor));
    CHECK(selected_is(&f.ed.picker, "celix_pick_alpha.txt"));
    press(&f, "esc");

    // The query has a cursor, edited with the command line's keys.
    press(&f, "space b b");
    type(&f, "alha");
    press(&f, "left left");
    type(&f, "p");
    CHECK(str_eq(line_edit_text(&f.ed.picker.query), S("alpha")));
    CHECK(draw(&f, &g, &cursor));
    CHECK(selected_is(&f.ed.picker, "celix_pick_alpha.txt"));
    {
        i32 x = cursor.x;
        press(&f, "C-e");
        CHECK(draw(&f, &g, &cursor) && cursor.x == x + 2);
    }
    press(&f, "C-w");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.query.len == 0);
    press(&f, "C-r %");
    CHECK(str_eq(line_edit_text(&f.ed.picker.query), editor_buffer_name(f.ed.buffer)));
    press(&f, "esc");

    // Keys that arrive together, with no drawing between them, still act
    // on the list for everything typed: moving and choosing bring it up to
    // date first.
    press(&f, "space b b");
    type(&f, "pick");
    press(&f, "down");
    CHECK(f.ed.picker.match_count == 3 && f.ed.picker.selected == 1);
    press(&f, "esc space b b");
    type(&f, "gam");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && str_eq(f.ed.doc->path, S("celix_pick_gamma.txt")));
    press(&f, "space b b");
    type(&f, "alpha");
    press(&f, "backspace backspace backspace backspace backspace");
    type(&f, "bet");
    press(&f, "enter");
    CHECK(str_eq(f.ed.doc->path, S("celix_pick_beta.txt")));
    press(&f, "space b b esc");

    // From select mode it returns to select mode.
    press(&f, "v space b b esc");
    CHECK(f.ed.mode == MODE_SELECT);
    press(&f, "esc");

    // The picker's keys are a keymap like any other.
    CHECK(editor_load_config_text(&f.ed, S("t"),
                                  S("[keys.picker]\nC-j = \"picker_next\"\nC-k = \"picker_previous\"\n"),
                                  &(Err){0}) == CX_OK);
    CHECK(f.ed.config.total == 0);
    press(&f, "space b b C-j C-j C-k");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.selected == 1);
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL);
    fixture_end(&f);
}

// A buffer is closed from the buffer picker, unless it has unsaved changes;
// the picker stays open, with what was typed.
static void test_buffer_picker_close(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    command(&f, "o celix_pick_one.txt");
    command(&f, "o celix_pick_two.txt");
    command(&f, "o celix_pick_three.txt");
    press(&f, "i x esc");
    CHECK(f.ed.buffer_count == 3);

    press(&f, "space b b");
    type(&f, "pick");
    CHECK(picker_filter(&f.ed.picker) == CX_OK && selected_is(&f.ed.picker, "celix_pick_two.txt"));
    press(&f, "C-x");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.buffer_count == 2 && f.ed.picker.count == 2);
    CHECK(str_eq(line_edit_text(&f.ed.picker.query), S("pick")));
    CHECK(selected_is(&f.ed.picker, "celix_pick_one.txt"));

    press(&f, "down");
    CHECK(selected_is(&f.ed.picker, "celix_pick_three.txt"));
    press(&f, "C-x");
    CHECK(f.ed.buffer_count == 2 && asking(&f, "Unsaved changes in celix_pick_three.txt"));
    press(&f, "n");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.buffer_count == 2);
    press(&f, "C-x");
    press(&f, "y");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.buffer_count == 1 && f.ed.picker.count == 1);

    press(&f, "C-l");
    CHECK(f.ed.picker.query.len == 0);
    press(&f, "esc");
    fixture_end(&f);
}

// The file picker lists what is below the current directory, which for a
// test is wherever it was started from: so one file is put there to find.
#define PROBE "celix_picker_probe_zqx.txt"

static void test_file_picker(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    CHECK(test_write_file(&f.check, S(PROBE), S("found me\n")));

    // (The current directory, not the project: where the project's top is
    // depends on what lies above the directory the tests are run in.)
    press(&f, "space f d");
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
    press(&f, "space f d");
    type(&f, "probezqx");
    press(&f, "enter");
    CHECK(str_eq(f.ed.doc->path, S(PROBE)) && f.ed.buffer_count == 2);

    // The project's files are a picker of the same kind.
    press(&f, "space f f");
    CHECK(f.ed.mode == MODE_PICKER && strcmp(f.ed.picker.title, "Open file") == 0);
    press(&f, "esc");

    test_remove_file(&f.check, S(PROBE));
    fixture_end(&f);
}

#define TREE "celix_picker_tree"

static const char *const TREE_ENTRIES[] = {
    TREE "/",
    TREE "/.celix/",
    TREE "/src/",
    TREE "/src/deep/",
    TREE "/top.txt=top\n",
    TREE "/src/mid.txt=mid\n",
    TREE "/src/deep/low.txt=low\n",
};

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
    if (!fixture_start(&f)) return;
    CHECK(test_make_tree(&f.check, TREE_ENTRIES, ARRAY_COUNT(TREE_ENTRIES)));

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

    CHECK(test_remove_tree(&f.check, TREE_ENTRIES, ARRAY_COUNT(TREE_ENTRIES)));
    fixture_end(&f);
}

#define HIDDEN_TREE "celix_picker_hidden"

static const char *const HIDDEN_ENTRIES[] = {
    HIDDEN_TREE "/",
    HIDDEN_TREE "/.git/",
    HIDDEN_TREE "/.git/config=x\n",
    HIDDEN_TREE "/.gitignore=x\n",
    HIDDEN_TREE "/a.txt=a\n",
    HIDDEN_TREE "/c.txt=c\n",
};

// Hidden files are listed when asked for, by the key or by the setting;
// files open in a buffer come first.
static void test_file_picker_hidden_and_open(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    CHECK(test_make_tree(&f.check, HIDDEN_ENTRIES, ARRAY_COUNT(HIDDEN_ENTRIES)));

    CHECK(file_picker_open(&f.ed, S(HIDDEN_TREE), false) == CX_OK);
    CHECK(f.ed.picker.count == 2 && has_item(&f, "a.txt") && has_item(&f, "c.txt"));
    type(&f, "git");
    press(&f, "A-h");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 3 && has_item(&f, ".gitignore") &&
          !has_item(&f, ".git/config"));
    CHECK(str_eq(line_edit_text(&f.ed.picker.query), S("git")) && f.ed.picker.match_count == 1);
    press(&f, "A-h");
    CHECK(f.ed.picker.count == 2 && f.ed.picker.match_count == 0);
    press(&f, "esc");

    CHECK(f.ed.file_picker.show_hidden == false);
    command(&f, "set file-picker-show-hidden true");
    CHECK(file_picker_open(&f.ed, S(HIDDEN_TREE), false) == CX_OK && f.ed.picker.count == 3);
    press(&f, "esc");
    command(&f, "set file-picker-show-hidden false");

    command(&f, "o " HIDDEN_TREE "/c.txt");
    CHECK(file_picker_open(&f.ed, S(HIDDEN_TREE), false) == CX_OK);
    CHECK(f.ed.picker.count == 2 && str_eq(f.ed.picker.items[0].text, S("c.txt")) &&
          str_eq(f.ed.picker.items[1].text, S("a.txt")));
    press(&f, "esc");

    press(&f, "space b b A-h");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.message_is_error);
    press(&f, "esc");

    CHECK(test_remove_tree(&f.check, HIDDEN_ENTRIES, ARRAY_COUNT(HIDDEN_ENTRIES)));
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

// With an event loop the files are listed on another thread.
static void test_file_picker_background(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    int i;

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 60, 14);
    CHECK(test_make_tree(&f.check, TREE_ENTRIES, ARRAY_COUNT(TREE_ENTRIES)));

    // The picker opens at once, empty, and says what it is waiting for.
    CHECK(file_picker_open(&f.ed, S(TREE), false) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0 && file_picker_running(&f.ed) == 1);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "(listing)"));
    type(&f, "mid"); // typing ahead is fine
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.wakes == 1 && file_picker_running(&f.ed) == 0 && f.ed.picker.count == 3);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "1/3") && row_has(&g, 4, "src/mid.txt"));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && text_is(&f, "mid\n"));

    // Left before the list has come: nothing turns up later, in this
    // picker or the next.
    f.wakes = 0;
    CHECK(file_picker_open(&f.ed, S(TREE), false) == CX_OK);
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.file_picker.current == NULL);
    press(&f, "space b b");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 1);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.picker.count == 1 && f.wakes == 0 && file_picker_running(&f.ed) == 0);
    press(&f, "esc");

    // Opened again and again without waiting: each takes the place of
    // the one before, and the last is the one that fills the picker.
    for (i = 0; i < 6; i++) {
        Str dir = S(TREE);
        if (i % 2) dir = S(TREE "/src");
        CHECK(file_picker_open(&f.ed, dir, false) == CX_OK);
    }
    CHECK(loop_run(f.loop) == CX_OK && file_picker_running(&f.ed) == 0);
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
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "No files here"));

    // The editor closed while a walk is going waits for the walk.
    CHECK(file_picker_open(&f.ed, S(TREE), false) == CX_OK);
    CHECK(test_remove_tree(&f.check, TREE_ENTRIES, ARRAY_COUNT(TREE_ENTRIES)));
    fixture_end(&f);
}

#define STREAM_TREE "celix_picker_stream"
#define STREAM_FILES 2500

// A walk of more files than one batch shows the first batch while the rest
// is still being found, the file open in a buffer is first and not listed
// twice, and leaving part-way ends the walk.
static void test_file_picker_streaming(void) {
    static Fixture f; // too big for the stack
    char name[64];
    Str path;
    int i;

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    CHECK(dir_create(&f.check, S(STREAM_TREE)) == CX_OK || dir_exists(&f.check, S(STREAM_TREE)));
    for (i = 0; i < STREAM_FILES; i++) {
        snprintf(name, sizeof name, STREAM_TREE "/f%04d.txt", i);
        path = str_from_cstr(name);
        CHECK(test_write_file(&f.check, path, S("x")));
    }
    command(&f, "o " STREAM_TREE "/f2000.txt");

    CHECK(file_picker_open(&f.ed, S(STREAM_TREE), false) == CX_OK);
    CHECK(f.ed.picker.count == 1 && file_picker_running(&f.ed) == 1);
    // An unrelated timer or wake may turn the loop before the first batch
    // lands, so turn until the first batch arrives.
    while (file_picker_running(&f.ed) && f.ed.picker.count == 1) loop_turn(f.loop);
    CHECK(f.ed.mode == MODE_PICKER && file_picker_running(&f.ed) == 1);
    CHECK(f.ed.picker.count > 1 && f.ed.picker.count < STREAM_FILES);
    CHECK(str_eq(f.ed.picker.items[0].text, S("f2000.txt")) && str_eq(f.ed.picker.note, S("(listing)")));
    CHECK(loop_run(f.loop) == CX_OK && file_picker_running(&f.ed) == 0);
    CHECK(f.ed.picker.count == STREAM_FILES && f.ed.picker.note.len == 0);
    CHECK(str_eq(f.ed.picker.items[0].text, S("f2000.txt")) &&
          !str_eq(f.ed.picker.items[2000].text, S("f2000.txt")));
    press(&f, "esc");

    CHECK(file_picker_open(&f.ed, S(STREAM_TREE), false) == CX_OK);
    loop_turn(f.loop);
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.file_picker.current == NULL);
    CHECK(loop_run(f.loop) == CX_OK && file_picker_running(&f.ed) == 0);
    CHECK(f.ed.picker.count < STREAM_FILES && str_eq(f.ed.picker.note, S("(not all listed)")));

    for (i = 0; i < STREAM_FILES; i++) {
        snprintf(name, sizeof name, STREAM_TREE "/f%04d.txt", i);
        path = str_from_cstr(name);
        CHECK(file_remove(&f.check, path) == CX_OK);
    }
    CHECK(dir_remove(&f.check, S(STREAM_TREE)) == CX_OK);
    fixture_end(&f);
}

// In the editor, with an event loop: a list too long to match in a frame
// is matched on a worker, keys are taken meanwhile, and the frame says that
// the list is not final yet.
static void test_picker_between_frames(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char row[512];
    int frames = 0;

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 70, 14);

    // The command palette, with a great many items put in behind its back.
    press(&f, "space space");
    CHECK(f.ed.mode == MODE_PICKER);
    picker_clear_items(&f.ed.picker);
    CHECK(add_many(&f.ed.picker, 400000) && picker_add(&f.ed.picker, S("x"), -1) == CX_OK);
    CHECK(picker_filter(&f.ed.picker) == CX_OK);
    type(&f, "it");
    CHECK(draw(&f, &g, &cursor) && picker_is_matching(&f.ed.picker));
    CHECK(picker_running(&f.ed.picker) && row_text(&g, 1, row) && strstr(row, "...") != NULL);
    CHECK(f.ed.picker.match_count == 400001); // still the list from before the typing
    // The job's end asks for a frame, which shows its list.
    CHECK(loop_run(f.loop) == CX_OK && f.wakes == 1 && !picker_is_matching(&f.ed.picker));
    CHECK(draw(&f, &g, &cursor) && f.ed.picker.match_count == 400000);
    CHECK(row_text(&g, 1, row) && strstr(row, "...") == NULL && strstr(row, "400000/400001"));

    // A key while it runs changes what is being matched for.
    type(&f, " rare");
    CHECK(draw(&f, &g, &cursor) && picker_running(&f.ed.picker));
    type(&f, " 777");
    while (picker_is_matching(&f.ed.picker) && frames < 100) {
        CHECK(draw(&f, &g, &cursor) && loop_run(f.loop) == CX_OK);
        frames++;
    }
    CHECK(f.ed.picker.match_count > 0 && f.ed.picker.match_count < 40000);
    // Enter does not wait for a frame: the list is finished there and
    // then, and the best match for everything typed is the one chosen.
    press(&f, "backspace backspace backspace backspace");
    type(&f, " 123453");
    CHECK(draw(&f, &g, &cursor) && picker_is_matching(&f.ed.picker));
    f.ed.picker.accept = remember_choice;
    chosen[0] = 0;
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && strstr(chosen, "rare_item_123453") != NULL);
    f.wakes = 0;
    CHECK(loop_run(f.loop) == CX_OK && f.wakes == 0); // the job left running wakes nothing

    // Leaving in the middle of matching leaves nothing behind.
    press(&f, "space space");
    CHECK(add_many(&f.ed.picker, 400000));
    type(&f, "it");
    CHECK(draw(&f, &g, &cursor) && picker_running(&f.ed.picker));
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL);
    CHECK(loop_run(f.loop) == CX_OK && f.wakes == 0 && !picker_running(&f.ed.picker));

    // Closed in the middle of matching, too: the editor waits for the job.
    press(&f, "space space");
    CHECK(add_many(&f.ed.picker, 400000));
    type(&f, "it");
    CHECK(draw(&f, &g, &cursor) && picker_running(&f.ed.picker));
    fixture_end(&f);
    CHECK(f.wakes == 0);
}

// A picker opened over a long list with a query already typed is matched on a
// worker too: it opens at once and the list arrives with a wake.
static void test_picker_open_kept_query(void) {
    static Fixture f; // too big for the stack

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    CHECK(picker_begin(&f.ed.picker, "Test", remember_choice) == CX_OK);
    CHECK(add_many(&f.ed.picker, 400000));
    set_query(&f.ed.picker, "rare");
    CHECK(editor_open_picker(&f.ed, NULL) == CX_OK && f.ed.mode == MODE_PICKER);
    CHECK(picker_running(&f.ed.picker) && f.ed.picker.match_count == 0);
    CHECK(loop_run(f.loop) == CX_OK && f.wakes == 1 && f.ed.picker.match_count == 40000);
    press(&f, "esc");
    fixture_end(&f);
}

// Marked items are all chosen; only a picker of places marks.
static void test_picker_marks(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    CHECK(test_make_tree(&f.check, TREE_ENTRIES, ARRAY_COUNT(TREE_ENTRIES)));

    CHECK(file_picker_open(&f.ed, S(TREE), false) == CX_OK && f.ed.picker.count == 3);
    type(&f, "mid");
    press(&f, "C-space");
    press(&f, "C-w");
    type(&f, "low");
    press(&f, "C-space");
    press(&f, "C-w");
    CHECK(f.ed.picker.marked_count == 2);
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.buffer_count == 2);
    CHECK(str_ends_with(f.ed.buffers[0]->doc.path, S("mid.txt")) !=
          str_ends_with(f.ed.buffers[1]->doc.path, S("mid.txt")));
    CHECK(str_ends_with(f.ed.buffers[0]->doc.path, S("low.txt")) !=
          str_ends_with(f.ed.buffers[1]->doc.path, S("low.txt")));

    // Marking all and again none.
    CHECK(file_picker_open(&f.ed, S(TREE), false) == CX_OK);
    press(&f, "A-a");
    CHECK(f.ed.picker.marked_count == 3);
    press(&f, "A-a");
    CHECK(f.ed.picker.marked_count == 0);
    press(&f, "esc");

    // The command palette runs commands, which are not places.
    press(&f, "space space C-space");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.marked_count == 0 && f.ed.message_is_error);
    press(&f, "esc");

    CHECK(test_remove_tree(&f.check, TREE_ENTRIES, ARRAY_COUNT(TREE_ENTRIES)));
    fixture_end(&f);
}

#define GLOB_TREE "celix_picker_glob"

static const char *const GLOB_ENTRIES[] = {
    GLOB_TREE "/",
    GLOB_TREE "/.celix/",
    GLOB_TREE "/cmd/",
    GLOB_TREE "/cmd/server/",
    GLOB_TREE "/internal/",
    GLOB_TREE "/internal/auth/",
    GLOB_TREE "/main.go=package main\n",
    GLOB_TREE "/go.mod=module example\n",
    GLOB_TREE "/README.md=hello\n",
    GLOB_TREE "/cmd/server/handler.go=package server\n",
    GLOB_TREE "/cmd/server/handler_test.go=package server\n",
    GLOB_TREE "/internal/auth/token.go=package auth\n",
};

// File picker glob patterns: typing `*.go` character by character, combining
// globs with fuzzy terms, brace/path globs, highlighting `.go`, background
// filtering parity, and leaving non-file pickers literal.
static void test_file_picker_globs(void) {
    static Picker p, plain;
    static Fixture f; // too big for the stack
    static const char *const PATHS[] = {
        "README.md",
        "go.mod",
        "main.go",
        "cmd/server/handler.go",
        "cmd/server/handler_test.go",
        "internal/auth/token.go",
        "notes/main.gob",
    };
    Arena scratch;
    Grid g;
    Theme theme = theme_default();
    ViewCursor cursor = {0, 0, false};
    Str cwd;
    Err err = {0};
    usize i;
    i32 x;
    bool saw_dot = false, saw_g = false, saw_o = false;

    CHECK(arena_init(&scratch, MB(1)) == CX_OK);
    CHECK(picker_begin(&p, "Files", never_called) == CX_OK);
    p.glob_terms = true;
    for (i = 0; i < ARRAY_COUNT(PATHS); i++) {
        CHECK(picker_add(&p, str_from_cstr(PATHS[i]), (i64)i) == CX_OK);
    }

    // Typing `*.go` one character at a time must not get stuck at 0 matches
    // after `*.` and `*.g` match nothing.
    CHECK(query(&p, "*") && p.match_count == 7);
    CHECK(query(&p, "*.") && p.match_count == 0);
    CHECK(query(&p, "*.g") && p.match_count == 0);
    CHECK(query(&p, "*.go") && p.match_count == 4 && selected_is(&p, "main.go"));

    // Mixed glob + fuzzy word works in either order and ranks by fuzzy score.
    CHECK(query(&p, "*.go auth") && p.match_count == 1 && selected_is(&p, "internal/auth/token.go"));
    CHECK(query(&p, "auth *.go") && p.match_count == 1 && selected_is(&p, "internal/auth/token.go"));
    CHECK(query(&p, "*_test.go") && p.match_count == 1 &&
          selected_is(&p, "cmd/server/handler_test.go"));
    CHECK(query(&p, "server/*.go") && p.match_count == 2);
    CHECK(query(&p, "/*.go") && p.match_count == 1 && selected_is(&p, "main.go"));
    CHECK(query(&p, "*.{go,mod}") && p.match_count == 5);

    // Drawing highlights the non-`*` matched suffix (".go") in picker_match.
    CHECK(query(&p, "*.go") && grid_init(&g, &scratch, 50, 10) == CX_OK);
    CHECK(picker_render(&p, &theme, &scratch, &g, 0, 0, 50, 10, &cursor) == CX_OK);
    for (x = 2; x < 48; x++) {
        const Cell *c = grid_cell_const(&g, x, 3);
        Str t = grid_cell_text(&g, c);
        bool hit = c->style.fg == theme.picker_match.fg &&
                   (c->style.attrs & theme.picker_match.attrs) == theme.picker_match.attrs;
        if (str_eq(t, S(".")) && hit) saw_dot = true;
        if (str_eq(t, S("g")) && hit) saw_g = true;
        if (str_eq(t, S("o")) && hit) saw_o = true;
    }
    CHECK(saw_dot && saw_g && saw_o);

    // Without glob_terms (non-file pickers), `*` stays a literal fuzzy char.
    CHECK(picker_begin(&plain, "Plain", never_called) == CX_OK);
    CHECK(picker_add(&plain, S("main.go"), 0) == CX_OK);
    CHECK(picker_add(&plain, S("*star.go"), 1) == CX_OK);
    CHECK(query(&plain, "*.go") && plain.match_count == 1 && selected_is(&plain, "*star.go"));

    picker_destroy(&plain);
    picker_destroy(&p);
    arena_destroy(&scratch);

    // End-to-end through `space f f`: typing `*.go` lists only Go files and
    // choosing one opens it.
    if (!fixture_start(&f)) return;
    CHECK(test_make_tree(&f.check, GLOB_ENTRIES, ARRAY_COUNT(GLOB_ENTRIES)));
    CHECK(os_cwd(&f.perm, &cwd) == CX_OK);
    CHECK(os_chdir(&f.check, S(GLOB_TREE), &err) == CX_OK);

    press(&f, "space f f");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.glob_terms && f.ed.picker.count == 6);
    type(&f, "*.go");
    CHECK(picker_filter(&f.ed.picker) == CX_OK && f.ed.picker.match_count == 4);
    type(&f, " token");
    CHECK(picker_filter(&f.ed.picker) == CX_OK && f.ed.picker.match_count == 1);
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && text_is(&f, "package auth\n"));

    CHECK(os_chdir(&f.check, cwd, &err) == CX_OK);
    CHECK(test_remove_tree(&f.check, GLOB_ENTRIES, ARRAY_COUNT(GLOB_ENTRIES)));
    fixture_end(&f);
}

// Selecting text, pressing '*', opening any picker, and pressing Enter on a
// blank query pastes the plain selection text (without '\b' or regex escapes)
// and filters the picker; a second Enter accepts the match.
static void test_picker_search_register(void) {
    static Fixture f; // too big for the stack
    Str cwd;
    Err err = {0};

    if (!start_with(&f, "mid low.txt\n")) return;
    CHECK(test_make_tree(&f.check, TREE_ENTRIES, ARRAY_COUNT(TREE_ENTRIES)));
    CHECK(os_cwd(&f.perm, &cwd) == CX_OK);
    CHECK(os_chdir(&f.check, S(TREE), &err) == CX_OK);

    // Select "mid" -> * -> space f f -> enter pastes "mid" (no \b), filters,
    // and a second enter opens src/mid.txt.
    press(&f, "e *");
    CHECK(message_text(&f, "Searching for 'mid'"));
    press(&f, "space f f");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.query.len == 0 && f.ed.picker.count == 3);
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_PICKER && str_eq(line_edit_text(&f.ed.picker.query), S("mid")));
    CHECK(f.ed.picker.match_count == 1 && selected_is(&f.ed.picker, "src/mid.txt"));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && text_is(&f, "mid\n"));

    // Select "low.txt" (contains '.') -> * -> space f f -> enter pastes
    // "low.txt" (no \. or \b) and matches src/deep/low.txt.
    press(&f, "g a");
    cursor_at(&f, 4);
    press(&f, "E *");
    CHECK(message_text(&f, "Searching for 'low.txt'"));
    press(&f, "space f f enter");
    CHECK(f.ed.mode == MODE_PICKER && str_eq(line_edit_text(&f.ed.picker.query), S("low.txt")));
    CHECK(f.ed.picker.match_count == 1 && selected_is(&f.ed.picker, "src/deep/low.txt"));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && text_is(&f, "low\n"));

    // Moving in the list before pressing Enter accepts the highlighted item
    // directly instead of pasting the '/' register.
    press(&f, "space b b down enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.picker.query.len == 0);

    // Clearing a pasted query back to blank and pressing Enter accepts item 0
    // rather than re-pasting in a loop.
    press(&f, "space b b enter");
    CHECK(f.ed.mode == MODE_PICKER && str_eq(line_edit_text(&f.ed.picker.query), S("low.txt")));
    press(&f, "C-l enter");
    CHECK(f.ed.mode == MODE_NORMAL);

    CHECK(os_chdir(&f.check, cwd, &err) == CX_OK);
    CHECK(test_remove_tree(&f.check, TREE_ENTRIES, ARRAY_COUNT(TREE_ENTRIES)));
    fixture_end(&f);
}

void test_picker(void) {
    test_picker_list();
    test_picker_background();
    test_picker_long_lists();
    test_picker_column_widths();
    test_picker_columns();
    test_picker_drawing();
    test_buffer_picker();
    test_buffer_picker_close();
    test_file_picker();
    test_file_picker_roots();
    test_file_picker_hidden_and_open();
    test_file_picker_background();
    test_file_picker_streaming();
    test_picker_between_frames();
    test_picker_open_kept_query();
    test_picker_marks();
    test_file_picker_globs();
    test_picker_search_register();
}
