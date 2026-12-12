// The keys reference: the default keymaps, written as Markdown.
#include "editor/key_reference.h"

#include "core/str.h"

#include "editor_fixture.h"

void test_key_reference(void) {
    static Fixture f; // too big for the stack
    StrBuf text;
    Str all;
    if (!fixture_start(&f)) return;
    strbuf_init(&text, &f.check);
    CHECK(key_reference(&f.ed, &f.scratch, &text) == CX_OK);
    all = strbuf_str(&text);

    CHECK(str_find(all, S("## normal\n")) >= 0 && str_find(all, S("## snippet\n")) >= 0);
    CHECK(str_find(all, S("| `h` | `move_left` | Move left |\n")) >= 0);
    // A group, then the keys in it, named as they are typed.
    CHECK(str_find(all, S("| `space` | | Group: Space |\n| `space f` |")) >= 0);
    // A key that is a table's own separator is escaped.
    CHECK(str_find(all, S("| `\\|` | `shell_pipe` |")) >= 0);
    CHECK(str_find(all, S("not_implemented")) < 0);
    fixture_end(&f);
}
