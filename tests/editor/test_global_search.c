// Global search: ripgrep run over a small directory of files made here,
// its results in a picker. Needs ripgrep; without it only the message
// that says so can be checked.
#include "editor/global_search.h"

#include "core/str.h"
#include "editor/search.h"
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
    // With no event loop there is nothing to run a search on: the key
    // immediately reports that and stays in normal mode.
    if (!start_with(&f, "needle one\nneedle two\n")) return;
    press(&f, "space /");
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "not available") && sel_is(&f, "0-1"));
    f.ed.message[0] = 0;
    press(&f, "space s d");
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "not available") && sel_is(&f, "0-1"));
    fixture_end(&f);
}

static void test_global_search_results(void) {
    static Fixture f; // too big for the stack
    Str rg;

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 70, 14);

    // Where the probe of tools found no ripgrep: a popup in the middle says
    // so, and where to get it, until a key puts it away.
    f.ed.health_probed = true;
    CHECK(global_search_start(&f.ed, S("needle"), S("."), NULL) == CX_OK);
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.popup.shown && f.ed.popup.centred);
    {
        Grid g;
        ViewCursor cursor = {0, 0, false};
        char row[512];
        bool named = false, linked = false;
        i32 y;
        CHECK(draw(&f, &g, &cursor));
        for (y = 0; y < g.height; y++) {
            named = named || (row_text(&g, y, row) && strstr(row, "ripgrep (rg"));
            linked = linked || (row_text(&g, y, row) && strstr(row, "github.com/BurntSushi"));
        }
        CHECK(named && linked);
    }
    press(&f, "esc");
    CHECK(!f.ed.popup.shown);
    f.ed.health_probed = false;

    if (os_find_program(&f.check, S("rg" CX_EXE_SUFFIX), &rg) != CX_OK) {
        fprintf(stderr, "  (ripgrep is not installed: global search results not tested)\n");
        fixture_end(&f);
        return;
    }
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));

    // The picker opens at once, empty, and fills as ripgrep reports.
    CHECK(global_search_start(&f.ed, S("needle"), S(ROOT), NULL) == CX_OK);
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
    CHECK(global_search_start(&f.ed, S("Needle"), S(ROOT), NULL) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK && f.ed.picker.count == 1);
    press(&f, "esc");

    // Nothing found: the picker closes and says so.
    CHECK(global_search_start(&f.ed, S("no_such_text_zqx"), S(ROOT), NULL) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "No matches"));

    // A pattern ripgrep cannot read: its own words for what is wrong.
    CHECK(global_search_start(&f.ed, S("needle("), S(ROOT), NULL) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.message_is_error);
    CHECK(strstr(f.ed.message, "ripgrep: ") != NULL && strlen(f.ed.message) > 12);
    // A pattern only PCRE2 can read (a look-ahead) works if this ripgrep
    // was built with PCRE2, and is refused in ripgrep's words if not.
    CHECK(global_search_start(&f.ed, S("needle(?= is)"), S(ROOT), NULL) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK);
    if (f.ed.mode == MODE_PICKER) {
        CHECK(f.ed.picker.count == 1 && has_item(&f, "one.txt:2: the needle is here"));
        press(&f, "esc");
    } else {
        fprintf(stderr, "  (this ripgrep has no PCRE2: look-around in global search not tested)\n");
        CHECK(f.ed.message_is_error && strstr(f.ed.message, "ripgrep: ") != NULL);
    }
    // A pattern that looks like an option is still a pattern.
    CHECK(global_search_start(&f.ed, S("--files"), S(ROOT), NULL) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK && f.ed.mode == MODE_NORMAL && message_text(&f, "No matches"));

    // Leaving the picker while the search runs ends the search; no result
    // turns up afterwards in whatever is on screen then.
    CHECK(global_search_start(&f.ed, S("needle"), S(ROOT), NULL) == CX_OK);
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.global_search.process == NULL);
    press(&f, "space b b");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 1);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.picker.count == 1 && process_live_count(f.loop) == 0);
    press(&f, "esc");

    // A second search replaces the first.
    CHECK(global_search_start(&f.ed, S("needle"), S(ROOT), NULL) == CX_OK);
    CHECK(global_search_start(&f.ed, S("last"), S(ROOT), NULL) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.picker.count == 1 && has_item(&f, "one.txt:3: last line"));
    press(&f, "esc");

    CHECK(test_remove_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    // The editor goes first, as a search may still be running; then the loop.
    fixture_end(&f);
}

// Choosing a result opens the file, found from the directory the search
// was made in, with the cursor on the match.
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

    CHECK(global_search_start(&f.ed, S("another n"), S(ROOT), NULL) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK && f.ed.picker.count == 1);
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

static void test_global_search_line(void) {
    GlobalSearchOptions o;
    Str pattern;
    Err err = {0};

    CHECK(global_search_parse(S("needle"), &o, &pattern, &err) == CX_OK);
    CHECK(str_eq(pattern, S("needle")) && !o.literal && o.glob_count == 0);
    CHECK(global_search_parse(S("  -F  -g *.c -g !x/* a  b "), &o, &pattern, &err) == CX_OK);
    CHECK(o.literal && o.glob_count == 2 && str_eq(o.globs[0], S("*.c")) &&
          str_eq(o.globs[1], S("!x/*")) && str_eq(pattern, S("a  b ")));
    // Only the leading words are options; "--" ends them.
    CHECK(global_search_parse(S("a -F"), &o, &pattern, &err) == CX_OK);
    CHECK(!o.literal && str_eq(pattern, S("a -F")));
    CHECK(global_search_parse(S("-F -- -g x"), &o, &pattern, &err) == CX_OK);
    CHECK(o.literal && o.glob_count == 0 && str_eq(pattern, S("-g x")));
    CHECK(global_search_parse(S("-F"), &o, &pattern, &err) == CX_OK && pattern.len == 0);

    CHECK(global_search_parse(S("-g"), &o, &pattern, &err) == CX_ERR_INVALID_ARG);
    CHECK(strstr(err.msg, "-g needs a glob") != NULL && o.glob_count == 0 && pattern.len == 0);
    CHECK(global_search_parse(S("-g a -g b -g c -g d -g e x"), &o, &pattern, &err) ==
          CX_ERR_INVALID_ARG);
}

#define FAKE_ROOT "celix_search_fake"

// The project's top is FAKE_ROOT (it has a .celix directory); the editor
// works in its "sub".
static const char *const FAKE_TREE[] = {
    FAKE_ROOT "/",
    FAKE_ROOT "/.celix/",
    FAKE_ROOT "/sub/",
    FAKE_ROOT "/fake_rg_args.txt=",
    FAKE_ROOT "/sub/fake_rg_args.txt=",
};

// True if the file at `path` holds `part`.
static bool file_holds(Fixture *f, const char *path, const char *part) {
    Str text;
    char *c;
    bool ok = file_read_all(&f->check, str_from_cstr(path), KB(4), &text, NULL) == CX_OK &&
              str_to_cstr(&f->check, text, &c) == CX_OK && strstr(c, part) != NULL;
    if (!ok) fprintf(stderr, "  %s does not hold \"%s\"\n", path, part);
    return ok;
}

// Global search against a stand-in for ripgrep that records its arguments:
// where the search starts, and the literal and glob switches.
static void test_global_search_arguments(void) {
    static Fixture f; // too big for the stack
    Str path, saved_path, cwd;
    StrBuf path_var;
    Err err = {0};
    char *c;

    if (!start_with(&f, "text\n")) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    CHECK(os_env_get(&f.check, S("PATH"), &path) == CX_OK);
    CHECK(str_copy(&f.check, path, &saved_path) == CX_OK);
    strbuf_init(&path_var, &f.check);
    CHECK(strbuf_appendf(&path_var, "%s%c%.*s", TEST_FAKE_RG_DIR, CX_PATH_LIST_SEP,
                         (int)saved_path.len, (const char *)saved_path.ptr) == CX_OK);
    CHECK(os_env_set(&f.check, S("PATH"), strbuf_str(&path_var), &err) == CX_OK);
    CHECK(test_make_tree(&f.check, FAKE_TREE, ARRAY_COUNT(FAKE_TREE)));
    CHECK(os_cwd(&f.check, &cwd) == CX_OK);

    press(&f, "i");
    type(&f, "x");
    press(&f, "esc");
    CHECK(os_chdir(&f.check, S(FAKE_ROOT "/sub"), &err) == CX_OK);

    // From the key for the project: opens the live picker immediately and runs
    // at the project's top as the user types.
    press(&f, "space /");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0 &&
          strcmp(f.ed.picker.title, "Global search") == 0);
    type(&f, "-F -g *.c -g !sub/* needle");
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 1 &&
          str_eq(f.ed.picker.items[0].text, S("hit.txt:1: found")));
    CHECK(str_to_cstr(&f.check, f.ed.picker.note, &c) == CX_OK);
    CHECK(strstr(c, "(1 unsaved buffer not searched)") != NULL);
    CHECK(file_holds(&f, "../fake_rg_args.txt",
                     "--fixed-strings\n--glob\n*.c\n--glob\n!sub/*\n--regexp\nneedle\n.\n"));
    press(&f, "esc");

    // From the key for here: opens immediately in the directory the editor is in.
    press(&f, "space s d");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0 &&
          strcmp(f.ed.picker.title, "Search directory") == 0);
    type(&f, "needle");
    CHECK(loop_run(f.loop) == CX_OK && f.ed.mode == MODE_PICKER);
    CHECK(file_holds(&f, "fake_rg_args.txt", "--smart-case\n--engine=auto\n"));
    CHECK(file_holds(&f, "fake_rg_args.txt", "--regexp\nneedle\n.\n"));
    press(&f, "esc");

    // A malformed option keeps the picker open and explains the problem in the note.
    press(&f, "space /");
    type(&f, "-g");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0);
    CHECK(str_to_cstr(&f.check, f.ed.picker.note, &c) == CX_OK);
    CHECK(strstr(c, "-g needs a glob") != NULL);
    press(&f, "esc");

    CHECK(os_chdir(&f.check, cwd, &err) == CX_OK);
    CHECK(os_env_set(&f.check, S("PATH"), saved_path, &err) == CX_OK);
    CHECK(test_remove_tree(&f.check, FAKE_TREE, ARRAY_COUNT(FAKE_TREE)));
    fixture_end(&f);
}

#define LIVE_ROOT "celix_search_live"

static const char *const LIVE_TREE[] = {
    LIVE_ROOT "/",
    LIVE_ROOT "/.celix/",
    LIVE_ROOT "/sub/",
    LIVE_ROOT "/one.txt=first line\n\tthe needle is here\nlast line\n",
    LIVE_ROOT "/sub/two.txt=nothing\nnothing\nnothing\na Needle, and another needle\n",
    LIVE_ROOT "/three.txt=no such thing in here\n",
};

// Interactive live search: typing searches as you type, errors and empty
// results keep the picker open with a note, and choosing opens the match and
// remembers the pattern for `n`.
static void test_global_search_live(void) {
    static Fixture f; // too big for the stack
    Str rg, cwd;
    Err err = {0};
    char *c;

    if (!start_with(&f, "here to begin with\n")) return;
    if (os_find_program(&f.check, S("rg" CX_EXE_SUFFIX), &rg) != CX_OK) {
        fixture_end(&f);
        return;
    }
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 70, 14);
    CHECK(test_make_tree(&f.check, LIVE_TREE, ARRAY_COUNT(LIVE_TREE)));
    CHECK(os_cwd(&f.perm, &cwd) == CX_OK);
    CHECK(os_chdir(&f.check, S(LIVE_ROOT), &err) == CX_OK);

    // Opens immediately with no matches until something is typed.
    press(&f, "space /");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0 &&
          strcmp(f.ed.picker.title, "Global search") == 0);

    // A malformed regex keeps the picker open with ripgrep's error in the note.
    type(&f, "needle(");
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0 && f.ed.picker.note.len > 0);
    CHECK(str_to_cstr(&f.check, f.ed.picker.note, &c) == CX_OK);
    CHECK(strstr(c, "searching") == NULL && strstr(c, "no matches") == NULL);

    // Backspacing the '(' fixes the regex and populates both matches live.
    press(&f, "backspace");
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2);
    CHECK(has_item(&f, "one.txt:2: the needle is here"));
    CHECK(has_item(&f, "sub" "/" "two.txt:4: a Needle, and another needle") ||
          has_item(&f, "sub\\two.txt:4: a Needle, and another needle"));
    {
        Grid g;
        ViewCursor cursor = {0, 0, false};
        CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "Global search") && row_has(&g, 1, "2/2"));
    }

    // No matches keeps the picker open and says so in the note.
    press(&f, "C-l");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0);
    type(&f, "no_such_zqx");
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 0);
    CHECK(str_to_cstr(&f.check, f.ed.picker.note, &c) == CX_OK);
    CHECK(strstr(c, "(no matches)") != NULL);

    // Clearing, typing a match and pressing enter opens the file at the exact
    // column and remembers the pattern for `n`.
    press(&f, "C-l");
    type(&f, "another n");
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 1);
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.buffer_count == 2);
    CHECK(f.ed.doc->path.len > 7 &&
          memcmp(f.ed.doc->path.ptr + f.ed.doc->path.len - 7, "two.txt", 7) == 0);
    CHECK(sel_is(&f, "38-39"));
    press(&f, "g g n");
    CHECK(sel_is(&f, "38-47"));

    CHECK(os_chdir(&f.check, cwd, &err) == CX_OK);
    CHECK(test_remove_tree(&f.check, LIVE_TREE, ARRAY_COUNT(LIVE_TREE)));
    fixture_end(&f);
}

#define PREVIEW_ROOT "celix_search_preview"

static const char *const PREVIEW_TREE[] = {
    PREVIEW_ROOT "/",
    PREVIEW_ROOT "/.celix/",
    PREVIEW_ROOT "/sub/",
    PREVIEW_ROOT "/one.txt=first line\n\tthe needle is here\nlast line\n",
    PREVIEW_ROOT "/sub/two.txt=nothing\nnothing\nnothing\na Needle, and another needle\n",
    PREVIEW_ROOT "/meta.txt=val = a+b(c) + 1\n",
    PREVIEW_ROOT "/long.txt="
                 "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
                 "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
                 " far_target tail\n",
};

// Draws once to kick off any asynchronous preview read, runs the loop until
// the preview is loaded, and draws again so the rendered cells show the file.
static bool draw_preview(Fixture *f, Grid *g) {
    ViewCursor cursor = {0, 0, false};
    if (!draw(f, g, &cursor)) return false;
    if (loop_run(f->loop) != CX_OK) return false;
    return draw(f, g, &cursor);
}

// Moves the picker selection to the item whose text contains `part`.
static bool select_item_with(Fixture *f, const char *part) {
    isize i;
    if (picker_filter(&f->ed.picker) != CX_OK) return false;
    for (i = 0; i < f->ed.picker.match_count; i++) {
        const PickerItem *item = picker_selected(&f->ed.picker);
        char *c;
        if (item && str_to_cstr(&f->check, item->text, &c) == CX_OK && strstr(c, part)) return true;
        press(f, "down");
    }
    return false;
}

// Finds `text` (single-cell ASCII characters) in `[min_x, max_x)` of `g`,
// writing its top-left cell to `*out_x`, `*out_y`.
static bool grid_find_span(const Grid *g, i32 min_x, i32 max_x, const char *text, i32 *out_x,
                           i32 *out_y) {
    i32 len = (i32)strlen(text), x, y, k;
    for (y = 1; y < g->height - 1; y++) {
        for (x = min_x; x + len <= max_x; x++) {
            bool ok = true;
            for (k = 0; k < len; k++) {
                Str cell = grid_cell_text(g, grid_cell_const(g, x + k, y));
                if (cell.len != 1 || cell.ptr[0] != (u8)text[k]) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                *out_x = x;
                *out_y = y;
                return true;
            }
        }
    }
    return false;
}

static bool preview_find_span(const Grid *g, i32 min_x, const char *text, i32 *out_x, i32 *out_y) {
    return grid_find_span(g, min_x, g->width, text, out_x, out_y);
}

static bool span_has_style(const Grid *g, i32 x, i32 y, i32 len, Style want) {
    i32 k;
    for (k = 0; k < len; k++) {
        if (!style_eq(grid_cell_const(g, x + k, y)->style, want)) return false;
    }
    return true;
}

// In the space+/ live search window, the right-hand preview pane highlights
// matches in the theme's search_match style (smart-case, literal -F, and
// horizontally scrolled into view for matches far along a line).
static void test_global_search_preview(void) {
    static Fixture f; // too big for the stack
    Str rg, cwd;
    Err err = {0};
    Grid g;
    Style line_style, match_on_line;
    i32 px = 0, py = 0, min_x = 55;

    if (!start_with(&f, "start\n")) return;
    if (os_find_program(&f.check, S("rg" CX_EXE_SUFFIX), &rg) != CX_OK) {
        fixture_end(&f);
        return;
    }
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 110, 16);
    CHECK(test_make_tree(&f.check, PREVIEW_TREE, ARRAY_COUNT(PREVIEW_TREE)));
    CHECK(os_cwd(&f.perm, &cwd) == CX_OK);
    CHECK(os_chdir(&f.check, S(PREVIEW_ROOT), &err) == CX_OK);

    line_style = style_over(f.ed.theme.text, f.ed.theme.cursorline);
    match_on_line = style_over(line_style, f.ed.theme.search_match);

    press(&f, "space /");
    type(&f, "needle");
    CHECK(loop_run(f.loop) == CX_OK && f.ed.picker.count == 2);

    // Lowercase smart-case match on one.txt: "needle" highlighted in
    // search_match over cursorline, surrounding text in cursorline, line 1 plain.
    CHECK(select_item_with(&f, "one.txt"));
    CHECK(draw_preview(&f, &g));
    CHECK(preview_find_span(&g, min_x, "the needle is here", &px, &py));
    CHECK(span_has_style(&g, px, py, 4, line_style));
    CHECK(span_has_style(&g, px + 4, py, 6, match_on_line));
    CHECK(span_has_style(&g, px + 10, py, 8, line_style));
    CHECK(preview_find_span(&g, min_x, "first line", &px, &py));
    CHECK(span_has_style(&g, px, py, 10, f.ed.theme.text));

    // On sub/two.txt, lowercase "needle" highlights both "Needle" and "needle".
    CHECK(select_item_with(&f, "two.txt"));
    CHECK(draw_preview(&f, &g));
    CHECK(preview_find_span(&g, min_x, "a Needle, and another needle", &px, &py));
    CHECK(span_has_style(&g, px, py, 2, line_style));
    CHECK(span_has_style(&g, px + 2, py, 6, match_on_line));
    CHECK(span_has_style(&g, px + 8, py, 14, line_style));
    CHECK(span_has_style(&g, px + 22, py, 6, match_on_line));

    // Uppercase "Needle" makes smart-case sensitive: only "Needle" highlights.
    press(&f, "C-l");
    type(&f, "Needle");
    CHECK(loop_run(f.loop) == CX_OK && f.ed.picker.count == 1);
    CHECK(draw_preview(&f, &g));
    CHECK(preview_find_span(&g, min_x, "a Needle, and another needle", &px, &py));
    CHECK(span_has_style(&g, px + 2, py, 6, match_on_line));
    CHECK(span_has_style(&g, px + 22, py, 6, line_style));

    // Literal -F query escapes regex metacharacters in the preview highlight.
    press(&f, "C-l");
    type(&f, "-F a+b(c)");
    CHECK(loop_run(f.loop) == CX_OK && f.ed.picker.count == 1);
    CHECK(draw_preview(&f, &g));
    CHECK(preview_find_span(&g, min_x, "val = a+b(c) + 1", &px, &py));
    CHECK(span_has_style(&g, px, py, 6, line_style));
    CHECK(span_has_style(&g, px + 6, py, 6, match_on_line));
    CHECK(span_has_style(&g, px + 12, py, 4, line_style));

    // A match far to the right on a long line scrolls horizontally into view
    // and is highlighted in the preview pane.
    press(&f, "C-l");
    type(&f, "far_target");
    CHECK(loop_run(f.loop) == CX_OK && f.ed.picker.count == 1);
    CHECK(draw_preview(&f, &g));
    CHECK(preview_find_span(&g, min_x, "far_target tail", &px, &py));
    CHECK(span_has_style(&g, px, py, 10, match_on_line));
    CHECK(span_has_style(&g, px + 10, py, 5, line_style));

    // Closing and reopening with last_picker preserves the preview highlight;
    // opening another picker clears it.
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL);
    press(&f, "space '");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.search != NULL);
    CHECK(draw_preview(&f, &g));
    CHECK(preview_find_span(&g, min_x, "far_target tail", &px, &py));
    CHECK(span_has_style(&g, px, py, 10, match_on_line));
    press(&f, "esc");
    press(&f, "space b b");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.search == NULL);
    press(&f, "esc");

    CHECK(os_chdir(&f.check, cwd, &err) == CX_OK);
    CHECK(test_remove_tree(&f.check, PREVIEW_TREE, ARRAY_COUNT(PREVIEW_TREE)));
    fixture_end(&f);
}

#define SELECTION_ROOT "celix_search_sel"

static const char *const SELECTION_TREE[] = {
    SELECTION_ROOT "/",
    SELECTION_ROOT "/.celix/",
    SELECTION_ROOT "/sub/",
    SELECTION_ROOT "/one.txt=first line\n\tthe needle is here\nlast line\n",
    SELECTION_ROOT "/sub/two.txt=nothing\nnothing\nnothing\na Needle, and another needle\n",
    SELECTION_ROOT "/three.txt=needles and -g flag\n",
};

// Pressing Enter with no pattern typed in live global search populates the
// search query from the '/' register (as set by '*' or 'A-*') and runs it.
static void test_global_search_selection(void) {
    static Fixture f; // too big for the stack
    Str rg, cwd;
    Err err = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Style item_base, item_hit;
    i32 lx = 0, ly = 0;
    char *c;

    if (!start_with(&f, "needle needlework\n")) return;
    if (os_find_program(&f.check, S("rg" CX_EXE_SUFFIX), &rg) != CX_OK) {
        fixture_end(&f);
        return;
    }
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 110, 16);
    CHECK(test_make_tree(&f.check, SELECTION_TREE, ARRAY_COUNT(SELECTION_TREE)));
    CHECK(os_cwd(&f.perm, &cwd) == CX_OK);
    CHECK(os_chdir(&f.check, S(SELECTION_ROOT), &err) == CX_OK);

    // Nothing in '/' yet: Enter keeps the picker open and says so in the note.
    press(&f, "space / enter");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.query.len == 0 && f.ed.picker.count == 0);
    CHECK(str_to_cstr(&f.check, f.ed.picker.note, &c) == CX_OK);
    CHECK(strstr(c, "(nothing searched for yet)") != NULL);
    press(&f, "esc");

    // Select word -> * -> Space / -> Enter fills \bneedle\b and searches.
    press(&f, "e * space /");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.query.len == 0);
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_PICKER &&
          str_eq(line_edit_text(&f.ed.picker.query), S("\\bneedle\\b")));
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2);
    CHECK(has_item(&f, "one.txt:2: the needle is here"));
    CHECK(has_item(&f, "sub" "/" "two.txt:4: a Needle, and another needle") ||
          has_item(&f, "sub\\two.txt:4: a Needle, and another needle"));

    // Left-hand picker list highlights the regex match (\bneedle\b).
    CHECK(select_item_with(&f, "one.txt"));
    CHECK(draw(&f, &g, &cursor));
    item_base = f.ed.theme.picker_selected;
    item_hit = item_base;
    item_hit.fg = f.ed.theme.picker_match.fg;
    item_hit.attrs |= f.ed.theme.picker_match.attrs;
    CHECK(grid_find_span(&g, 0, 55, "the needle is here", &lx, &ly));
    CHECK(span_has_style(&g, lx, ly, 4, item_base));
    CHECK(span_has_style(&g, lx + 4, ly, 6, item_hit));
    CHECK(span_has_style(&g, lx + 10, ly, 8, item_base));

    // A second Enter accepts the selected result and opens the file.
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.buffer_count == 2);
    CHECK(str_ends_with(f.ed.doc->path, S("one.txt")));
    CHECK(sel_is(&f, "16-17"));
    press(&f, "g g n");
    CHECK(sel_is(&f, "16-22"));

    // Leading options typed before Enter are preserved ahead of the register.
    press(&f, "space /");
    type(&f, "-g one.txt");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_PICKER &&
          str_eq(line_edit_text(&f.ed.picker.query), S("-g one.txt \\bneedle\\b")));
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.picker.count == 1 && has_item(&f, "one.txt:2: the needle is here"));
    press(&f, "esc");

    // Works with A-* and space s d (current directory search) too.
    press(&f, "A-* space s d enter");
    CHECK(f.ed.mode == MODE_PICKER && strcmp(f.ed.picker.title, "Search directory") == 0);
    CHECK(str_eq(line_edit_text(&f.ed.picker.query), S("needle")));
    CHECK(loop_run(f.loop) == CX_OK && f.ed.picker.count == 3);
    press(&f, "esc");

    // A '/' register starting with an option token is guarded by "-- ".
    CHECK(search_remember(&f.ed, S("-g")) == CX_OK);
    press(&f, "space / enter");
    CHECK(f.ed.mode == MODE_PICKER && str_eq(line_edit_text(&f.ed.picker.query), S("-- -g")));
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.picker.count == 1 && has_item(&f, "three.txt:1: needles and -g flag"));
    press(&f, "esc");

    CHECK(os_chdir(&f.check, cwd, &err) == CX_OK);
    CHECK(test_remove_tree(&f.check, SELECTION_TREE, ARRAY_COUNT(SELECTION_TREE)));
    fixture_end(&f);
}

void test_global_search(void) {
    test_global_search_without();
    test_global_search_line();
    test_global_search_arguments();
    test_global_search_results();
    test_global_search_choose();
    test_global_search_live();
    test_global_search_preview();
    test_global_search_selection();
}
