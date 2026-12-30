// The jump list: the record itself, and the commands that use it.
#include "editor/jumps.h"

#include "editor_fixture.h"

// A one-range selection at `at`, in `a`.
static Selection point(Arena *a, isize at) {
    Selection s = {0};
    Status st = selection_point(a, at, &s);
    CHECK(st == CX_OK);
    return s;
}

static bool at(const Jump *j, i32 buffer, isize pos) {
    return j->buffer_id == buffer && jump_range_count(j) == 1 && jump_range(j, 0).head == pos;
}

// Documents 1 to 5, indexed by buffer id, each a text long enough for the
// places the list test uses.
enum { LIST_DOC_LEN = 20000 };

static void test_jumps_list(void) {
    static Jumps j; // large: not for the stack
    static Document docs[6]; // large: not for the stack
    RopePool pool;
    Arena a, scratch, nodes;
    Selection s, here;
    Jump out;
    bool moved = true;
    isize i;

    CHECK(arena_init(&a, MB(8)) == CX_OK && arena_init(&scratch, MB(16)) == CX_OK);
    CHECK(arena_init(&nodes, MB(64)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    for (i = 1; i < 6; i++) {
        Transaction t = {0};
        u8 *bytes = ARENA_ARRAY(&a, u8, LIST_DOC_LEN);
        CHECK(bytes != NULL);
        if (bytes) memset(bytes, 'x', LIST_DOC_LEN);
        CHECK(document_init(&docs[i], &pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
        CHECK(changeset_insert(&scratch, &t.changes, (Str){bytes, LIST_DOC_LEN}) == CX_OK);
        CHECK(document_apply(&docs[i], &t) == CX_OK);
    }
    CHECK(jumps_init(&j) == CX_OK);

    // Nothing recorded: nowhere to go, and trying records nothing.
    here = point(&a, 99);
    CHECK(jumps_backward(&j, &scratch, &docs[1], 1, &here, 1, &out, &moved) == CX_OK && !moved);
    CHECK(!jumps_forward(&j, 1, &out) && j.len == 0);

    // Three places, then back through them. Leaving from the head records
    // "here" first, so that forward comes back to it.
    for (i = 0; i < 3; i++) {
        s = point(&a, 10 * (i + 1));
        CHECK(jumps_record(&j, &scratch, &docs[1], 1, &s) == CX_OK);
    }
    CHECK(j.len == 3 && j.current == 3);
    CHECK(jumps_backward(&j, &scratch, &docs[2], 2, &here, 1, &out, &moved) == CX_OK && moved &&
          at(&out, 1, 30));
    CHECK(j.len == 4);
    CHECK(jumps_backward(&j, &scratch, &docs[1], 1, &s, 1, &out, &moved) == CX_OK && moved &&
          at(&out, 1, 20));
    CHECK(j.len == 4); // not from the head this time: nothing more recorded
    CHECK(jumps_backward(&j, &scratch, &docs[1], 1, &s, 5, &out, &moved) == CX_OK && moved &&
          at(&out, 1, 10));
    CHECK(jumps_backward(&j, &scratch, &docs[1], 1, &s, 1, &out, &moved) == CX_OK && !moved);
    CHECK(jumps_forward(&j, 1, &out) && at(&out, 1, 20));
    CHECK(jumps_forward(&j, 9, &out) && at(&out, 2, 99)); // as far as it goes
    CHECK(!jumps_forward(&j, 1, &out));

    // Recording from the middle discards what lay ahead.
    CHECK(jumps_backward(&j, &scratch, &docs[2], 2, &here, 2, &out, &moved) == CX_OK && moved &&
          at(&out, 1, 20));
    s = point(&a, 55);
    CHECK(jumps_record(&j, &scratch, &docs[3], 3, &s) == CX_OK);
    CHECK(j.len == 2 && j.current == 2);
    CHECK(at(&j.items[0], 1, 10) && at(&j.items[1], 3, 55));
    // The same place twice in a row is one jump.
    CHECK(jumps_record(&j, &scratch, &docs[3], 3, &s) == CX_OK && j.len == 2);
    // Going back from a place that is already the newest jump does not
    // record it again.
    CHECK(jumps_backward(&j, &scratch, &docs[3], 3, &s, 1, &out, &moved) == CX_OK && moved &&
          at(&out, 1, 10));
    CHECK(j.len == 2);
    CHECK(jumps_forward(&j, 1, &out) && at(&out, 3, 55));

    // A closed buffer's jumps go, and the position stays on the same jump.
    // (Recording while standing on a jump replaces it and what lay ahead.)
    s = point(&a, 7);
    CHECK(jumps_record(&j, &scratch, &docs[4], 4, &s) == CX_OK);
    CHECK(j.len == 2 && at(&j.items[0], 1, 10) && at(&j.items[1], 4, 7));
    s = point(&a, 1);
    CHECK(jumps_record(&j, &scratch, &docs[5], 5, &s) == CX_OK && j.len == 3);
    CHECK(jumps_backward(&j, &scratch, &docs[5], 5, &s, 1, &out, &moved) == CX_OK &&
          at(&out, 4, 7));
    jumps_forget_buffer(&j, 1);
    CHECK(j.len == 2 && j.current == 0 && at(&j.items[0], 4, 7));
    CHECK(jumps_forward(&j, 1, &out) && at(&out, 5, 1));
    jumps_forget_buffer(&j, 4);
    jumps_forget_buffer(&j, 5);
    CHECK(j.len == 0 && j.current == 0);
    CHECK(docs[1].spans == NULL && docs[4].spans == NULL && docs[5].spans == NULL);

    // Only the newest JUMPS_MAX are kept, and a long session does not pile
    // up memory: selections of a few thousand ranges, recorded many times.
    {
        enum { RANGES = 4000 };
        Range *ranges = ARENA_ARRAY(&a, Range, RANGES);
        Selection big;
        CHECK(ranges != NULL);
        for (i = 0; ranges && i < RANGES; i++) ranges[i] = range_new(i * 4, i * 4 + 2);
        for (i = 0; ranges && i < 300; i++) {
            ranges[0] = range_new(0, 1 + i % 2); // differs from the one before
            CHECK(selection_from_ranges(&scratch, ranges, RANGES, 0, &big) == CX_OK);
            CHECK(jumps_record(&j, &scratch, &docs[1], 1, &big) == CX_OK);
            arena_reset(&scratch);
        }
        CHECK(j.len == JUMPS_MAX && j.current == JUMPS_MAX);
        CHECK(j.arena.used < MB(8));
        CHECK(jump_range_count(&j.items[JUMPS_MAX - 1]) == RANGES &&
              jump_range(&j.items[0], RANGES - 1).head == (RANGES - 1) * 4 + 2);
    }

    jumps_destroy(&j);
    CHECK(docs[1].spans == NULL);
    for (i = 1; i < 6; i++) document_destroy(&docs[i]);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&a);
    arena_destroy(&scratch);
}

static void test_jump_commands(void) {
    static Fixture f; // too big for the stack
    int i;
    if (!fixture_start(&f)) return;
    press(&f, "i");
    for (i = 0; i < 9; i++) type(&f, "line\n"); // lines start at 0, 5, 10...
    type(&f, "needle\n");
    press(&f, "esc g g");
    jumps_forget_buffer(&f.ed.window->jumps, f.ed.buffer->id); // start the record from here

    press(&f, "C-o");
    CHECK(message_text(&f, "No older jump") && !f.ed.message_is_error && sel_is(&f, "0-1"));
    press(&f, "C-i");
    CHECK(message_text(&f, "No newer jump"));

    // Going to a line, to the end, and searching each leave a jump behind;
    // ordinary movement does not.
    press(&f, "j j l");
    CHECK(sel_is(&f, "11-12"));
    press(&f, "5 G");
    CHECK(sel_is(&f, "20-21"));
    press(&f, "j g e");
    CHECK(sel_is(&f, "45-46"));
    press(&f, "g g /");
    type(&f, "needle");
    CHECK(f.ed.window->jumps.len == 3); // previewing a search records nothing
    press(&f, "enter");
    CHECK(sel_is(&f, "45-51") && f.ed.window->jumps.len == 4);

    press(&f, "C-o");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "C-o");
    CHECK(sel_is(&f, "45-46"));
    press(&f, "C-o");
    CHECK(sel_is(&f, "25-26")); // where "g e" was pressed, not where "5 G" landed
    press(&f, "C-o");
    CHECK(sel_is(&f, "11-12"));
    press(&f, "C-o");
    CHECK(sel_is(&f, "11-12") && message_text(&f, "No older jump"));
    // Forward again, all the way to where the walk began. Tab is the same
    // key as C-i in most terminals, and bound the same.
    press(&f, "C-i");
    CHECK(sel_is(&f, "25-26"));
    press(&f, "tab");
    CHECK(sel_is(&f, "45-46"));
    press(&f, "9 C-i");
    CHECK(sel_is(&f, "45-51"));
    press(&f, "C-i");
    CHECK(message_text(&f, "No newer jump"));
    press(&f, "3 C-o");
    CHECK(sel_is(&f, "25-26"));

    // C-s records a place by hand; and the whole selection comes back.
    press(&f, "g g % A-/");
    type(&f, "li");
    press(&f, "enter C-s");
    CHECK(message_text(&f, "saved") && f.ed.doc->selection.len == 9);
    press(&f, ", g e C-o C-o");
    CHECK(f.ed.doc->selection.len == 9);

    // A place that no longer exists is brought inside the text.
    press(&f, "g e C-s g g % d");
    CHECK(text_is(&f, ""));
    press(&f, "C-o");
    CHECK(sel_is(&f, "0-0") && text_is(&f, ""));

    // A place that now falls inside a character is brought to where the
    // character starts, so that deleting there leaves whole characters.
    press(&f, "i");
    type(&f, "aa\xC3\xA9");
    press(&f, "esc g h l l");
    CHECK(sel_is(&f, "2-4"));
    press(&f, "C-s g h d C-o d");
    {
        Str flat = {0};
        arena_reset(&f.check);
        CHECK(rope_to_str(&f.check, f.ed.doc->text, &flat) == CX_OK && utf8_is_valid(flat));
        CHECK(text_is(&f, "a"));
    }
    fixture_end(&f);
}

// A jump follows the text it was made in: through typing, undo and redo, and
// where its text was deleted it is left where the text was; the picker shows
// the mapped line.
static void test_jumps_follow_edits(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    press(&f, "i");
    type(&f, "one\ntwo\nthree\nfour\n");
    press(&f, "esc g g");
    jumps_forget_buffer(&f.ed.window->jumps, f.ed.buffer->id);
    press(&f, "3 G g g"); // jumps at 0 and at 8 ("three")

    press(&f, "i");
    type(&f, "XX");
    press(&f, "esc C-o");
    CHECK(sel_is(&f, "10-11"));
    press(&f, "C-i u C-o");
    CHECK(text_is(&f, "one\ntwo\nthree\nfour\n") && sel_is(&f, "8-9"));
    press(&f, "C-i U C-o");
    CHECK(sel_is(&f, "10-11"));

    press(&f, "C-i u g g x x d C-o");
    CHECK(text_is(&f, "three\nfour\n") && sel_is(&f, "0-1"));

    press(&f, "space s j");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count > 0 &&
          str_starts_with(f.ed.picker.items[0].text, S("[scratch]:1  three")));
    fixture_end(&f);
}

static void test_jumps_between_buffers(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    press(&f, "i");
    type(&f, "first buffer");
    press(&f, "esc g h l l");
    command(&f, "new");
    press(&f, "i");
    type(&f, "second");
    press(&f, "esc");
    CHECK(f.ed.buffer == f.ed.buffers[1]);

    // Changing buffer is a jump: back returns to the other buffer, at the
    // place that was left.
    press(&f, "C-o");
    CHECK(f.ed.buffer == f.ed.buffers[0] && sel_is(&f, "2-3"));
    press(&f, "C-i");
    CHECK(f.ed.buffer == f.ed.buffers[1] && text_is(&f, "second"));
    press(&f, "g n C-o");
    CHECK(f.ed.buffer == f.ed.buffers[1]);
    press(&f, "g a g a C-o C-o");
    CHECK(f.ed.buffer == f.ed.buffers[1]);

    // Closing a buffer takes its jumps with it: nothing leads back there.
    command(&f, "bc!");
    CHECK(f.ed.buffer_count == 1 && text_is(&f, "first buffer"));
    for (int i = 0; i < f.ed.window->jumps.len; i++) {
        CHECK(f.ed.window->jumps.items[i].buffer_id == f.ed.buffer->id);
    }
    press(&f, "9 C-o 9 C-i C-o");
    CHECK(f.ed.buffer_count == 1 && text_is(&f, "first buffer"));
    fixture_end(&f);
}

void test_jumps(void) {
    test_jumps_list();
    test_jump_commands();
    test_jumps_follow_edits();
    test_jumps_between_buffers();
}
