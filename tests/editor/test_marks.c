// Marks: named places that follow edits, set, gone to and listed.
#include "editor/marks.h"

#include "editor_fixture.h"

void test_marks(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "one\ntwo\nthree\n")) return;

    // A mark set on "three" follows an insertion above it, and going to it
    // is a jump that C-o undoes.
    press(&f, "j j space m m a g g");
    press(&f, "i");
    type(&f, "XX");
    press(&f, "esc space m g a");
    CHECK(sel_is(&f, "10-11"));
    press(&f, "C-o");
    CHECK(sel_is(&f, "2-3"));

    // A name not set, and a key that is not a name, change nothing and say so.
    press(&f, "space m g z");
    CHECK(sel_is(&f, "2-3") && f.ed.message_is_error && message_text(&f, "Mark z is not set"));
    press(&f, "space m m esc");
    CHECK(!f.ed.next_key);
    press(&f, "space m m enter");
    CHECK(message_text(&f, "one printable ASCII character"));

    // Setting a name again moves it. The list shows each mark in name order.
    press(&f, "g g space m m a space m m b");
    press(&f, "space m l");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2 &&
          str_starts_with(f.ed.picker.items[0].text, S("a  [scratch]:1  XXone")) &&
          str_starts_with(f.ed.picker.items[1].text, S("b  [scratch]:1  XXone")));
    press(&f, "esc g g");
    press(&f, "space m g b");
    CHECK(sel_is(&f, "0-1"));

    // Closing a buffer forgets its marks and no others.
    command(&f, "new");
    press(&f, "i x esc space m m c");
    command(&f, "bc!");
    press(&f, "space m g c");
    CHECK(f.ed.message_is_error && message_text(&f, "Mark c is not set"));
    press(&f, "space m g a");
    CHECK(sel_is(&f, "0-1") && f.ed.marks.items['a' - MARKS_NAME_FIRST].used);
    fixture_end(&f);
}
