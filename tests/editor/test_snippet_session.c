// The tab stops of a snippet just put in: moved through with tab and S-tab, a
// placeholder replaced by what is typed over it, mirrors filled in together,
// carried through edits, and given up on leaving the snippet or insert mode.
#include "editor/snippet_session.h"

#include "core/changeset.h"

#include "editor_fixture.h"

static Status nothing(Editor *ed, const MenuItem *item) {
    (void)ed;
    (void)item;
    return CX_OK;
}

// Puts `snippet` in at the points `at` (ascending, in the text as it is),
// as a completion accepted there would, and begins its session.
static void put_snippet(Fixture *f, const char *snippet, const isize *at, isize count,
                        isize primary) {
    Snippet s;
    Selection sel;
    Range ranges[4];
    isize placed[4], i;
    CHECK(snippet_parse(&f->check, str_from_cstr(snippet), &s) == CX_OK);
    for (i = 0; i < count; i++) {
        ranges[i] = range_point(at[i]);
        placed[i] = at[i] + i * s.text.len;
    }
    CHECK(selection_from_ranges(&f->check, ranges, count, primary, &sel) == CX_OK);
    CHECK(document_set_selection(f->ed.doc, &sel) == CX_OK);
    CHECK(command_insert_text(&f->ed, s.text) == CX_OK);
    CHECK(snippet_session_begin(&f->ed, &s, placed, count, primary) == CX_OK);
}

void test_snippet_session(void) {
    static Fixture f; // too big for the stack
    const isize line_ends[] = {1, 3};
    const isize start[] = {0};
    Transaction t = {0};
    TextEdit edit = {0, 0, S_INIT("XYZ")};
    isize len;

    if (!start_with(&f, "a\nb\n")) return;
    press(&f, "i");

    // At two cursors: the first stop's places selected at both, the primary
    // in the primary's snippet.
    put_snippet(&f, "f(${1:x}, ${2:y}) $1;$0", line_ends, 2, 1);
    CHECK(f.ed.snippet.active && text_is(&f, "af(x, y) x;\nbf(x, y) x;\n"));
    CHECK(sel_is(&f, "3-4 9-10 15-16* 21-22"));
    // Typed over, a placeholder is replaced; its mirror is filled in with it.
    type(&f, "zz");
    CHECK(text_is(&f, "af(zz, y) zz;\nbf(zz, y) zz;\n"));
    CHECK(sel_is(&f, "5-5 12-12 19-19* 26-26"));
    // Moved on and back; a stop typed in has grown by what was typed.
    press(&f, "tab");
    CHECK(sel_is(&f, "7-8 21-22*"));
    press(&f, "S-tab");
    CHECK(sel_is(&f, "3-5 10-12 17-19* 24-26"));
    // While a menu is up, tab is the menu's.
    CHECK(menu_begin(&f.ed.menu, nothing, NULL) == CX_OK);
    CHECK(menu_add(&f.ed.menu, S("zza"), S(""), 0) == CX_OK);
    CHECK(menu_add(&f.ed.menu, S("zzb"), S(""), 1) == CX_OK);
    CHECK(menu_show(&f.ed, 17) == CX_OK && f.ed.menu.shown);
    press(&f, "tab");
    CHECK(menu_selected_item(&f.ed.menu)->data == 1 && f.ed.snippet.current == 0);
    press(&f, "C-c");
    // The last stop, the end here, ends it; tab is then a tab again.
    press(&f, "tab tab");
    CHECK(!f.ed.snippet.active && sel_is(&f, "13-13 27-27*"));
    len = f.ed.doc->text.len;
    press(&f, "tab");
    CHECK(f.ed.doc->text.len > len);

    // Carried along by an edit made elsewhere.
    put_snippet(&f, "g(${1:p}, ${2:q})", start, 1, 0);
    CHECK(changeset_from_edits(&f.check, f.ed.doc->text.len, &edit, 1, &t.changes) == CX_OK);
    CHECK(document_apply(f.ed.doc, &t) == CX_OK);
    press(&f, "tab");
    CHECK(f.ed.snippet.active && sel_is(&f, "8-9"));
    // Given up on when the cursor leaves the snippet, and on leaving insert mode.
    press(&f, "down");
    CHECK(!f.ed.snippet.active);
    put_snippet(&f, "g(${1:p}, ${2:q})", start, 1, 0);
    CHECK(f.ed.snippet.active);
    press(&f, "esc");
    CHECK(!f.ed.snippet.active && f.ed.mode == MODE_NORMAL);

    // Its keys are bound like any others'.
    press(&f, "i");
    put_snippet(&f, "h(${1:r}, ${2:s})", start, 1, 0);
    CHECK(load_config(&f, "[keys.snippet]\nC-j = \"snippet_next\"\n"));
    press(&f, "C-j");
    CHECK(sel_is(&f, "5-6"));

    fixture_end(&f);
}
