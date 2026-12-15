// The keys reference: the default keymaps, written as Markdown.
#include "editor/key_reference.h"

#include "core/str.h"

#include "editor_fixture.h"

static Status key_reference_stub(const CommandContext *cc, void *user) {
    (void)cc;
    (void)user;
    return CX_OK;
}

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

    // A built-in command that was replaced at run time is described as what
    // replaced it.
    CHECK(command_register(&f.ed, &f.perm, S("move_left"), S("Step back"), key_reference_stub,
                           NULL) == CX_OK);
    arena_reset(&f.check);
    strbuf_init(&text, &f.check);
    CHECK(key_reference(&f.ed, &f.scratch, &text) == CX_OK);
    CHECK(str_find(strbuf_str(&text), S("| `h` | `move_left` | Step back |\n")) >= 0);

    // Every id a key can hold is described: a command registered at run time,
    // which is past the built-in table, and a binding of the configuration
    // that runs several steps, which is no one command.
    CHECK(command_register(&f.ed, &f.perm, S("greet"), S("Say hello"), key_reference_stub, NULL) ==
          CX_OK);
    CHECK(load_config(&f, "[keys.normal]\n"
                          "\"A-g\" = \"greet\"\n"
                          "\"A-j\" = [\"move_left\", \":write\", \"@g g\"]\n"));
    CHECK(f.ed.config.total == 0);
    arena_reset(&f.check);
    strbuf_init(&text, &f.check);
    CHECK(key_reference(&f.ed, &f.scratch, &text) == CX_OK);
    CHECK(str_find(strbuf_str(&text), S("| `A-g` | `greet` | Say hello |\n")) >= 0);
    CHECK(str_find(strbuf_str(&text), S("| `A-j` | | move_left, :write, @g g |\n")) >= 0);
    fixture_end(&f);
}
