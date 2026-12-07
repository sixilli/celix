// Global search: ripgrep run over a small directory of files made here,
// its results in a picker. Needs ripgrep; without it only the message
// that says so can be checked.
#include "editor/global_search.h"

#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define ROOT "celix_search_root"

static const char *const TREE[] = {
    ROOT "/",
    ROOT "/sub/",
    ROOT "/one.txt=first line\n\tthe needle is here\nlast line\n",
    ROOT "/sub/two.txt=nothing\nnothing\nnothing\na Needle, and another needle\n",
    ROOT "/three.txt=no such thing in here\n",
};

// True if some item of the picker reads exactly `want`.
static bool has_item(const Fixture *f, const char *want) {
    Str text = {(const u8 *)want, (isize)strlen(want)};
    isize i;
    for (i = 0; i < f->ed.picker.count; i++) {
        if (str_eq(f->ed.picker.items[i].text, text)) return true;
    }
    return false;
}

static void test_global_search_without(void) {
    static Fixture f; // too big for the stack
    // The key opens a line to type the pattern on; nothing is shown at
    // work in the document while it is typed, and escape leaves.
    if (!start_with(&f, "needle one\nneedle two\n")) return;
    press(&f, "space /");
    CHECK(f.ed.mode == MODE_PROMPT && f.ed.prompt_kind == PROMPT_GLOBAL_SEARCH);
    type(&f, "two");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "0-1"));
    // With no event loop there is nothing to run a search on.
    press(&f, "space /");
    type(&f, "needle");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "not available"));
    // Nothing typed: nothing happens.
    f.ed.message[0] = 0;
    press(&f, "space / enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.message[0] == 0);
    fixture_end(&f);
}

static void test_global_search_results(void) {
    static Fixture f; // too big for the stack
    Str rg;

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 70, 14);

    if (os_find_program(&f.check, S("rg" CX_EXE_SUFFIX), &rg) != CX_OK) {
        fprintf(stderr, "  (ripgrep is not installed: global search results not tested)\n");
        CHECK(global_search_start(&f.ed, S("needle"), S(".")) == CX_OK);
        CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "ripgrep"));
        fixture_end(&f);
        return;
    }
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));

    // The picker opens at once, empty, and fills as ripgrep reports.
    CHECK(global_search_start(&f.ed, S("needle"), S(ROOT)) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0 && f.ed.global_search.process);
    CHECK(strcmp(f.ed.picker.title, "Global search") == 0);
    CHECK(process_live_count(f.loop) == 1);
    CHECK(loop_run(f.loop) == CX_OK); // until ripgrep has ended
    CHECK(f.ed.global_search.process == NULL && process_live_count(f.loop) == 0);
    CHECK(f.wakes >= 2); // results, then the end
    // Smart case: both lines, one item a line however many matches in it;
    // indentation gone; the path as given from the root.
    CHECK(f.ed.picker.count == 2 && f.ed.mode == MODE_PICKER);
    CHECK(has_item(&f, "one.txt:2: the needle is here"));
    CHECK(has_item(&f, "sub" "/" "two.txt:4: a Needle, and another needle") ||
          has_item(&f, "sub\\two.txt:4: a Needle, and another needle"));
    {
        Grid g;
        ViewCursor cursor = {0, 0, false};
        char row[512];
        CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "Global search") && row_has(&g, 1, "2/2"));
        CHECK(row_text(&g, 1, row) && strstr(row, "searching") == NULL);
    }
    // Typing narrows them like any picker's items.
    type(&f, "two");
    press(&f, "down"); // brings the list up to date
    CHECK(f.ed.picker.match_count == 1);
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL);

    // A capital in the pattern makes case matter.
    CHECK(global_search_start(&f.ed, S("Needle"), S(ROOT)) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK && f.ed.picker.count == 1);
    press(&f, "esc");

    // Nothing found: the picker closes and says so.
    CHECK(global_search_start(&f.ed, S("no_such_text_zqx"), S(ROOT)) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "No matches"));

    // A pattern ripgrep cannot read: its own words for what is wrong.
    CHECK(global_search_start(&f.ed, S("needle("), S(ROOT)) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.message_is_error);
    CHECK(strstr(f.ed.message, "ripgrep: ") != NULL && strlen(f.ed.message) > 12);
    // A pattern only PCRE2 can read (a look-ahead) works if this ripgrep
    // was built with PCRE2, and is refused in ripgrep's words if not.
    CHECK(global_search_start(&f.ed, S("needle(?= is)"), S(ROOT)) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK);
    if (f.ed.mode == MODE_PICKER) {
        CHECK(f.ed.picker.count == 1 && has_item(&f, "one.txt:2: the needle is here"));
        press(&f, "esc");
    } else {
        fprintf(stderr, "  (this ripgrep has no PCRE2: look-around in global search not tested)\n");
        CHECK(f.ed.message_is_error && strstr(f.ed.message, "ripgrep: ") != NULL);
    }
    // A pattern that looks like an option is still a pattern.
    CHECK(global_search_start(&f.ed, S("--files"), S(ROOT)) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK && f.ed.mode == MODE_NORMAL && message_text(&f, "No matches"));

    // Leaving the picker while the search runs ends the search; no result
    // turns up afterwards in whatever is on screen then.
    CHECK(global_search_start(&f.ed, S("needle"), S(ROOT)) == CX_OK);
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.global_search.process == NULL);
    press(&f, "space b");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 1);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.picker.count == 1 && process_live_count(f.loop) == 0);
    press(&f, "esc");

    // A second search replaces the first.
    CHECK(global_search_start(&f.ed, S("needle"), S(ROOT)) == CX_OK);
    CHECK(global_search_start(&f.ed, S("last"), S(ROOT)) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.picker.count == 1 && has_item(&f, "one.txt:3: last line"));
    press(&f, "esc");

    CHECK(test_remove_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    // The editor goes first, as a search may still be running; then the loop.
    fixture_end(&f);
}

// Choosing a result opens the file with the cursor on the match. The
// search here is in the current directory, so that the paths it gives
// are ones the editor can open as they are.
static void test_global_search_choose(void) {
    static Fixture f; // too big for the stack
    Str rg;

    if (!start_with(&f, "here to begin with\n")) return;
    if (os_find_program(&f.check, S("rg" CX_EXE_SUFFIX), &rg) != CX_OK) {
        fixture_end(&f);
        return;
    }
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));

    // Search from inside the directory, as the key would from the current one.
    CHECK(global_search_start(&f.ed, S("another n"), S(ROOT)) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK && f.ed.picker.count == 1);
    // What is chosen is opened by its path from the root: make that the
    // path from here for the purpose of the test.
    {
        PickerItem *item = &f.ed.picker.items[0];
        StrBuf full;
        u64 packed = (u64)item->data;
        isize path_len = (isize)(packed & 0xFFFF);
        strbuf_init(&full, &f.perm);
        CHECK(strbuf_appendf(&full, ROOT "/%.*s", (int)item->text.len,
                             (const char *)item->text.ptr) == CX_OK);
        item->text = strbuf_str(&full);
        item->data = (i64)((packed & ~(u64)0xFFFF) | (u64)(path_len + (isize)strlen(ROOT) + 1));
    }
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.buffer_count == 2);
    CHECK(f.ed.doc->path.len > 7 &&
          memcmp(f.ed.doc->path.ptr + f.ed.doc->path.len - 7, "two.txt", 7) == 0);
    // Line 4, at the 'a' of "another": 3 lines of 8 bytes, then 14 in.
    CHECK(sel_is(&f, "38-39"));
    // The pattern is the one `n` goes by, and choosing was a jump.
    press(&f, "g g n");
    CHECK(sel_is(&f, "38-47"));
    {
        int back;
        for (back = 0; back < 4 && f.ed.doc->path.len > 0; back++) press(&f, "C-o");
        CHECK(f.ed.doc->path.len == 0 && text_is(&f, "here to begin with\n"));
    }

    CHECK(test_remove_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    fixture_end(&f);
}

void test_global_search(void) {
    test_global_search_without();
    test_global_search_results();
    test_global_search_choose();
}
