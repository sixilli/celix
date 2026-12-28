// Configuration: what config.toml can say, and what happens when it is
// wrong.
#include "editor/config.h"

#include "core/grapheme.h"
#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define CONFIG_FILE "celix_test_config.toml"

// The style the theme draws source text called `name` in.
static Style scope_style(const Theme *t, const char *name) {
    return t->scopes[theme_scope_for(t, str_from_cstr(name))].style;
}

// True if problem `index` is on `line` and mentions `part`.
static bool problem_is(Fixture *f, isize index, i32 line, const char *part) {
    const ConfigReport *r = &f->ed.config;
    char text[300];
    if (index >= r->len) {
        fprintf(stderr, "  only %d problems recorded\n", (int)r->len);
        return false;
    }
    {
        Str t = r->items[index].text;
        isize n = t.len < (isize)sizeof text - 1 ? t.len : (isize)sizeof text - 1;
        memcpy(text, t.ptr, (usize)n);
        text[n] = 0;
    }
    if (r->items[index].line != line || strstr(text, part) == NULL) {
        fprintf(stderr, "  problem %d is line %d: %s\n", (int)index, (int)r->items[index].line, text);
        return false;
    }
    return true;
}

static void test_config_bindings(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    press(&f, "i");
    type(&f, "one two\nthree\n");
    press(&f, "esc g g");

    // With no configuration the defaults hold.
    CHECK(f.ed.config.total == 0 && f.ed.tab_width == 4);
    press(&f, "w");
    CHECK(sel_is(&f, "0-4"));

    CHECK(load_config(&f, "[editor]\n"
                   "tab-width = 8\n"
                   "\n"
                   "[keys.normal]\n"
                   "w = \"move_right\"\n"                         // rebind a default
                   "X = \"no_op\"\n"                              // unbind one
                   "C-s = \":write\"\n"                           // a typed command
                   "\"A-j\" = [\"extend_line_below\", \"yank\"]\n" // several commands
                   "g = { q = \":quit!\", g = \"goto_last_line\" }\n" // sequences
                   "space = { w = { q = \":q!\" } }\n"            // deeper
                   "\n"
                   "[keys.insert]\n"
                   "j = { k = \"normal_mode\" }\n"));
    CHECK(f.ed.config.total == 0 && f.ed.config.found);
    CHECK(str_eq(f.ed.config.path, S("test.toml")));
    CHECK(f.ed.tab_width == 8);

    // A rebound key does the new thing.
    press(&f, "g h w");
    CHECK(sel_is(&f, "1-2"));
    // Keys not mentioned keep their defaults: nothing had to be restated.
    press(&f, "g h e");
    CHECK(sel_is(&f, "0-3"));
    // An unbound key does nothing at all.
    press(&f, "X");
    CHECK(sel_is(&f, "0-3") && f.ed.message[0] == 0);

    // A sequence replaces what the same sequence did, and leaves its
    // neighbours under the same first key alone.
    press(&f, "g g");
    CHECK(sel_is(&f, "8-9")); // now "goto_last_line"
    press(&f, "g h g e");
    CHECK(sel_is(&f, "8-9")); // "g e" is still the default

    // A list of commands runs in order, as one key.
    press(&f, "2 G A-j");
    CHECK(sel_is(&f, "8-14") && message_text(&f, "Yanked 1 selection"));

    // A typed command on a key.
    press(&f, "C-s");
    CHECK(f.ed.message_is_error && message_text(&f, "no file name"));
    CHECK(!f.ed.quit);
    press(&f, "space w");
    CHECK(f.ed.key_state != 0 && !f.ed.quit); // waiting for the third key
    press(&f, "q");
    CHECK(f.ed.quit);
    f.ed.quit = false;
    press(&f, "g q");
    CHECK(f.ed.quit);
    f.ed.quit = false;

    // Insert mode: "jk" leaves it; a lone "j" followed by something else is
    // not inserted, because "j" now starts a sequence.
    press(&f, "g h i j k");
    CHECK(f.ed.mode == MODE_NORMAL && text_is(&f, "one two\nthree\n"));

    // Loading again starts from the defaults: what the last file set is gone.
    CHECK(load_config(&f, ""));
    CHECK(f.ed.tab_width == 4 && f.ed.config.total == 0);
    press(&f, "g g w");
    CHECK(sel_is(&f, "0-4"));
    press(&f, "i j esc");
    CHECK(text_is(&f, "jone two\nthree\n"));
    fixture_end(&f);
}

// Replacing a group of the defaults by a command, or a default command by a
// group, is not a problem; replacing a binding the user made is. A string
// beginning with "@" is a macro of keys; an empty string says to use no_op.
static void test_config_binding_forms(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;

    CHECK(load_config(&f, "[keys.normal]\n"
                          "g = \"no_op\"\n"
                          "x = { y = \"undo\" }\n"
                          "\"A-m\" = \"@i h i esc\"\n"
                          "\"A-n\" = [\"move_right\", \"@i y esc\"]\n"
                          "\"A-o\" = [\"@i y esc\", \"move_right\"]\n"
                          "\"A-p\" = \"@\"\n"
                          "\"A-q\" = \"@C- x\"\n"
                          "\"A-r\" = \"\"\n"
                          "\"A-s\" = \"@A-s\"\n"
                          "A = \"undo\"\n"
                          "\"S-a\" = { x = \"redo\" }\n"));
    CHECK(f.ed.config.total == 5);
    CHECK(problem_is(&f, 0, 6, "a macro of keys is pressed after everything else"));
    CHECK(problem_is(&f, 1, 7, "a macro is '@' and then keys"));
    CHECK(problem_is(&f, 2, 8, "'C-' is not a key"));
    CHECK(problem_is(&f, 3, 9, "bind the key to \"no_op\""));
    CHECK(problem_is(&f, 4, 12, "the binding you made of 'A' is gone"));

    press(&f, "g g");
    CHECK(f.ed.key_state == 0 && f.ed.message[0] == 0);
    press(&f, "x");
    CHECK(f.ed.key_state != 0);
    press(&f, "esc A-m");
    CHECK(text_is(&f, "hi") && f.ed.mode == MODE_NORMAL);
    press(&f, "A-n");
    CHECK(f.ed.doc->text.len == 3);
    press(&f, "A-s");
    CHECK(f.ed.message_is_error && message_text(&f, "cannot replay a macro"));
    fixture_end(&f);
}

// Any prefix can be made sticky from the configuration, by arming it and
// then pressing the prefix.
static void test_config_sticky_prefix(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "a\nb\nc\n")) return;

    CHECK(load_config(&f, "[keys.normal]\nY = [\"sticky_prefix\", \"@g\"]\n"));
    CHECK(f.ed.config.total == 0);
    press(&f, "Y");
    CHECK(f.ed.key_state != 0 && f.ed.sticky_state == f.ed.key_state);
    press(&f, "e");
    CHECK(f.ed.key_state != 0 && sel_is(&f, "4-5"));
    press(&f, "g");
    CHECK(f.ed.key_state != 0 && sel_is(&f, "0-1"));
    press(&f, "esc");
    CHECK(f.ed.key_state == 0 && f.ed.sticky_state == 0);
    press(&f, "g");
    CHECK(f.ed.key_state != 0 && f.ed.sticky_state == 0);
    press(&f, "esc");
    fixture_end(&f);
}

static void test_config_problems(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;

    // Each mistake is reported with its line, and everything else applies.
    CHECK(load_config(&f, "[editor]\n"                               // 1
                   "tab-width = 99\n"                         // 2: out of range
                   "tab-wdith = 2\n"                          // 3: misspelt
                   "\n"
                   "[keys.normal]\n"                          // 5
                   "w = \"move_rihgt\"\n"                     // 6: no such command
                   "x = \":wirte\"\n"                         // 7: no such typed command
                   "\"C-\" = \"undo\"\n"                      // 8: not a key
                   "y = 7\n"                                  // 9: not a binding
                   "z = [\"yank\", \"nope\", 3]\n"            // 10: a bad list (two faults)
                   "u = \"redo\"\n"                           // 11: fine
                   "\n"
                   "[keys.visual]\n"                          // 13: no such mode
                   "a = \"undo\"\n"
                   "\n"
                   "[plugins]\n"                              // 16: unknown section
                   "name = \"dark\"\n"));
    CHECK(f.ed.config.total == 10);
    CHECK(problem_is(&f, 0, 2, "tab-width must be between 1 and 16"));
    CHECK(problem_is(&f, 1, 3, "no setting called 'tab-wdith'"));
    CHECK(problem_is(&f, 2, 6, "no command called 'move_rihgt'"));
    CHECK(problem_is(&f, 3, 7, "no typed command ':wirte'"));
    CHECK(problem_is(&f, 4, 8, "'C-' is not a key"));
    CHECK(problem_is(&f, 5, 9, "not an integer"));
    CHECK(problem_is(&f, 6, 10, "no command called 'nope'"));
    CHECK(problem_is(&f, 7, 10, "only hold command names"));
    CHECK(problem_is(&f, 8, f.ed.config.items[8].line, "no such mode"));
    CHECK(problem_is(&f, 9, f.ed.config.items[9].line, "'plugins' is not something celix can be configured with"));
    CHECK(f.ed.config.items[8].line >= 13 && f.ed.config.items[9].line >= 16);
    // The message line shows the first and says there are more.
    CHECK(f.ed.message_is_error && message_text(&f, "config line 2"));
    CHECK(message_text(&f, "and more"));

    // What was right took effect; what was wrong left the defaults alone.
    CHECK(f.ed.tab_width == 4);
    press(&f, "i");
    type(&f, "one two\n");
    press(&f, "esc g g w");
    CHECK(sel_is(&f, "0-4"));          // "w" keeps its default
    press(&f, "u");
    CHECK(text_is(&f, "one two\n"));   // "u" is now redo: nothing to redo
    press(&f, "z");
    CHECK(f.ed.key_state != 0);        // "z" still starts the view keys: the bad list bound nothing
    press(&f, "esc");

    // A file that is not TOML at all: one problem, nothing applied.
    CHECK(load_config(&f, "[keys.normal\nw = \n"));
    CHECK(f.ed.config.total == 1 && f.ed.config.len == 1);
    CHECK(f.ed.message_is_error && message_text(&f, "config"));
    press(&f, "g g w");
    CHECK(sel_is(&f, "0-4"));

    // Sections of the wrong shape.
    CHECK(load_config(&f, "editor = 3\nkeys = \"no\"\n"));
    CHECK(f.ed.config.total == 2);
    CHECK(problem_is(&f, 0, 1, "[editor] must be a table"));
    CHECK(problem_is(&f, 1, 2, "[keys] must be a table"));
    CHECK(load_config(&f, "[keys]\nnormal = 5\n"));
    CHECK(f.ed.config.total == 1 && problem_is(&f, 0, 2, "must be a table of key bindings"));

    // A sequence longer than a keymap can hold.
    CHECK(load_config(&f, "[keys.normal]\n"
                   "a = { b = { c = { d = { e = { f = { g = { h = { i = \"undo\" } } } } } } } }\n"));
    CHECK(f.ed.config.total == 1 && problem_is(&f, 0, 2, "at most 8 keys"));

    // A great many problems: all counted, a bounded number kept.
    {
        StrBuf toml;
        int i, ok = 1;
        strbuf_init(&toml, &f.check);
        arena_reset(&f.check);
        strbuf_init(&toml, &f.check);
        ok = strbuf_append(&toml, S("[editor]\n")) == CX_OK;
        for (i = 0; i < 200 && ok; i++) ok = strbuf_appendf(&toml, "bogus-%d = 1\n", i) == CX_OK;
        CHECK(ok);
        CHECK(editor_load_config_text(&f.ed, S("many.toml"), strbuf_str(&toml), &(Err){0}) == CX_OK);
        CHECK(f.ed.config.total == 200 && f.ed.config.len == CONFIG_PROBLEMS_KEPT);
    }
    fixture_end(&f);
}

static void test_config_files(void) {
    static Fixture f; // too big for the stack
    Err err = {0};
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(CONFIG_FILE));

    // A named file that does not exist: said so, defaults kept.
    CHECK(editor_load_config(&f.ed, S(CONFIG_FILE), &err) == CX_OK);
    CHECK(!f.ed.config.found && path_is_absolute(f.ed.config.path) &&
          str_eq(path_base(f.ed.config.path), S(CONFIG_FILE)));
    CHECK(f.ed.message_is_error && message_text(&f, CONFIG_FILE));
    CHECK(f.ed.tab_width == 4);

    // A file that does.
    CHECK(test_write_file(&f.check, S(CONFIG_FILE),
                          S("[editor]\ntab-width = 2\n[keys.normal]\nZ = \":quit!\"\n")));
    f.ed.message[0] = 0;
    CHECK(editor_load_config(&f.ed, S(CONFIG_FILE), &err) == CX_OK);
    CHECK(f.ed.config.found && f.ed.config.total == 0 && f.ed.tab_width == 2);
    CHECK(f.ed.message[0] == 0);
    press(&f, "Z");
    CHECK(f.ed.quit);
    f.ed.quit = false;

    // Edit the file, reload from inside the editor: the new settings apply
    // and the old ones are gone.
    CHECK(test_write_file(&f.check, S(CONFIG_FILE), S("[editor]\ntab-width = 3\n")));
    command(&f, "config-reload");
    CHECK(f.ed.tab_width == 3 && message_text(&f, "Configuration reloaded"));
    press(&f, "Z"); // back to its default
    CHECK(!f.ed.quit && f.ed.sticky_state != 0);
    press(&f, "esc");

    // Reloading a file that has gained a mistake reports it.
    CHECK(test_write_file(&f.check, S(CONFIG_FILE), S("[editor]\ntab-width = \"wide\"\n")));
    command(&f, "config-reload");
    CHECK(f.ed.message_is_error && message_text(&f, "config line 2"));
    CHECK(f.ed.tab_width == 4);

    // The problems in a picker; choosing one opens the file at its line.
    command(&f, "config-problems");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 1 &&
          str_starts_with(f.ed.picker.items[0].text, S("line 2  tab-width must be")));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && str_eq(path_base(f.ed.doc->path), S(CONFIG_FILE)) &&
          sel_is(&f, "9-10"));
    CHECK(load_config(&f, ""));
    command(&f, "config-problems");
    CHECK(f.ed.mode == MODE_NORMAL && message_text(&f, "No configuration problems"));

    // A name given relative to the directory at startup is the same file
    // after :cd.
    {
        Str before;
        CHECK(test_write_file(&f.check, S(CONFIG_FILE), S("[editor]\ntab-width = 2\n")));
        CHECK(editor_load_config(&f.ed, S(CONFIG_FILE), &err) == CX_OK && f.ed.tab_width == 2);
        CHECK(os_cwd(&f.check, &before) == CX_OK);
        command(&f, "cd ..");
        f.ed.tab_width = 4;
        command(&f, "config-reload");
        CHECK(f.ed.tab_width == 2 && message_text(&f, "Configuration reloaded"));
        CHECK(os_chdir(&f.check, before, &err) == CX_OK);
    }

    // The standard location can be worked out, and ends as expected.
    {
        Str path;
        arena_reset(&f.check);
        if (config_default_path(&f.check, &path) == CX_OK) {
            Str tail = S("config.toml");
            CHECK(path.len > tail.len);
            CHECK(memcmp(path.ptr + path.len - tail.len, tail.ptr, (usize)tail.len) == 0);
        }
    }

    CHECK(file_remove(&f.check, S(CONFIG_FILE)) == CX_OK);
    fixture_end(&f);
}

// The [theme] section: styles laid over the built-in theme by name.
static void test_config_theme(void) {
    static Fixture f; // too big for the stack
    const Theme built_in = theme_default();
    const Theme *t;
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!fixture_start(&f)) return;
    t = &f.ed.theme;

    CHECK(load_config(&f, "[theme]\n"
                   "keyword = \"red\"\n"                                           // a colour
                   "comment = { fg = \"faint\", modifiers = [\"italic\", \"dim\"] }\n"
                   "\"function.builtin\" = \"#ffB454\"\n"                          // a quoted name
                   "string = 114\n"                                                // one of the 256
                   "number = \"42\"\n"                                             // the same, as text
                   "type = { }\n"                                                  // nothing at all
                   "\"keyword.control.return\" = \"blue\"\n"                       // finer than is drawn
                   "\"ui.selection\" = { bg = \"gray\", fg = \"white\" }\n"
                   "\"ui.cursor.primary\" = { fg = \"black\", bg = \"accent\" }\n" // before the general
                   "\"ui.cursor\" = { modifiers = [\"reversed\"] }\n"
                   "\"ui.linenr\" = \"light-blue\"\n"
                   "\n"
                   "[theme.palette]\n"
                   "faint = \"#606060\"\n"
                   "accent = \"light-yellow\"\n"));
    CHECK(f.ed.config.total == 0);
    CHECK(style_eq(scope_style(t, "keyword"),
                   (Style){color_indexed(1), COLOR_DEFAULT, 0, COLOR_DEFAULT}));
    CHECK(style_eq(scope_style(t, "comment"), (Style){color_rgb(0x60, 0x60, 0x60), COLOR_DEFAULT,
                                                      ATTR_ITALIC | ATTR_DIM, COLOR_DEFAULT}));
    CHECK(style_eq(scope_style(t, "function.builtin"),
                   (Style){color_rgb(0xff, 0xb4, 0x54), COLOR_DEFAULT, 0, COLOR_DEFAULT}));
    CHECK(scope_style(t, "string").fg == color_indexed(114));
    CHECK(scope_style(t, "number").fg == color_indexed(42));
    // A finer name than the queries' has its own style, and the rest of
    // its kind keep the general one.
    CHECK(scope_style(t, "keyword.control.return").fg == color_indexed(4));
    CHECK(scope_style(t, "keyword.control").fg == color_indexed(1));
    // A style that is given replaces the built-in one whole.
    CHECK(style_eq(scope_style(t, "type"),
                   (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT}));
    // What is not given keeps the built-in style.
    CHECK(style_eq(scope_style(t, "function"), scope_style(&built_in, "function")));
    CHECK(style_eq(t->status, built_in.status) && style_eq(t->text, built_in.text));
    // The interface's styles; the general name first, wherever it stands.
    CHECK(style_eq(t->selection, (Style){color_indexed(15), color_indexed(8), 0, COLOR_DEFAULT}));
    CHECK(style_eq(t->cursor, (Style){color_indexed(0), color_indexed(11), 0, COLOR_DEFAULT}));
    CHECK(style_eq(t->cursor_secondary,
                   (Style){COLOR_DEFAULT, built_in.text.bg, ATTR_REVERSE, COLOR_DEFAULT}));
    CHECK(t->line_number.fg == color_indexed(12) && t->line_number_current.fg == color_indexed(12));
    CHECK(t->line_number_current.attrs == 0);

    // It is what frames are drawn with.
    press(&f, "i");
    type(&f, "ab\ncd");
    press(&f, "esc g g");
    CHECK(draw(&f, &g, &cursor));
    CHECK(style_eq(grid_cell_const(&g, 5, 0)->style, t->cursor));
    CHECK(grid_cell_const(&g, 3, 1)->style.fg == color_indexed(12)); // the "2" of line two

    // A background reaches every part of the screen that has none of its
    // own, not just the text.
    CHECK(load_config(&f, "[theme]\n"
                   "\"ui.background\" = { bg = \"#101418\" }\n"
                   "\"ui.text\" = \"#d0d0d0\"\n"
                   "\"ui.statusline\" = { fg = \"black\", bg = \"white\" }\n"));
    CHECK(f.ed.config.total == 0);
    CHECK(style_eq(t->text, (Style){color_rgb(0xd0, 0xd0, 0xd0), color_rgb(0x10, 0x14, 0x18), 0,
                                    COLOR_DEFAULT}));
    CHECK(t->line_number.bg == t->text.bg && t->message.bg == t->text.bg);
    CHECK(t->picker_border.bg == t->text.bg && t->past_end.bg == t->text.bg);
    CHECK(t->status.bg == color_indexed(15) && t->selection.bg == built_in.selection.bg); // their own
    CHECK(t->cursor.fg == built_in.cursor.fg); // loading again started from the built-in theme
    CHECK(draw(&f, &g, &cursor));
    CHECK(grid_cell_const(&g, 20, 3)->style.bg == t->text.bg);  // empty space beside a "~"
    CHECK(grid_cell_const(&g, 0, 0)->style.bg == t->text.bg);   // the gutter
    CHECK(grid_cell_const(&g, 10, 6)->style.bg == color_indexed(15)); // the status line

    // Mistakes are reported by line; the rest of the theme applies.
    CHECK(load_config(&f, "[theme]\n"                                     // 1
                   "keyword = \"redd\"\n"                          // 2: no such colour
                   "comment = true\n"                              // 3: not a style
                   "\"ui.nonsense\" = \"red\"\n"                   // 4: no such style
                   "\"key..word\" = \"red\"\n"                     // 5: not a name
                   "string = { fg = \"green\", weight = 3 }\n"     // 6: no such field
                   "number = { modifiers = [\"bold\", \"loud\"] }\n" // 7: no such modifier
                   "type = { modifiers = \"bold\" }\n"             // 8: not a list
                   "function.builtin = \"blue\"\n"                 // 9: a dotted name, not quoted
                   "constant = \"#12345\"\n"                       // 10: not six digits
                   "label = 256\n"                                 // 11: past the last colour
                   "tag = \"missing\"\n"                           // 12: not in the palette
                   "operator = \"cyan\"\n"                         // 13: fine
                   "\n"
                   "[theme.palette]\n"                             // 15
                   "bad = \"nope\"\n"                              // 16: not a colour
                   "worse = 3\n"));                                // 17: not a string
    CHECK(f.ed.config.total == 13);
    // The palette is looked at first, then the styles, shortest name first.
    CHECK(problem_is(&f, 0, 16, "[theme.palette] bad must be a colour"));
    CHECK(problem_is(&f, 1, 17, "[theme.palette] worse must be a colour"));
    {
        static const struct {
            i32 line;
            const char *part;
        } WANT[] = {
            {2, "'redd' is not a colour"},
            {3, "comment must be a colour, or a table"},
            {4, "no style called 'ui.nonsense'"},
            {5, "no style called 'key..word'"},
            {6, "not 'weight'"},
            {7, "a modifier is one of"},
            {8, "modifiers must be a list"},
            {9, "needs quotes: \"function.builtin\""},
            {10, "'#12345' is not a colour"},
            {11, "must be a string or a number from 0 to 255"},
            {12, "'missing' is not a colour"},
        };
        usize w;
        isize i;
        for (w = 0; w < ARRAY_COUNT(WANT); w++) {
            bool found = false;
            for (i = 0; i < f.ed.config.len && !found; i++) {
                const ConfigProblem *p = &f.ed.config.items[i];
                char text[300];
                isize n = p->text.len < (isize)sizeof text - 1 ? p->text.len : (isize)sizeof text - 1;
                memcpy(text, p->text.ptr, (usize)n);
                text[n] = 0;
                found = p->line == WANT[w].line && strstr(text, WANT[w].part) != NULL;
            }
            CHECK(found);
            if (!found) fprintf(stderr, "  no problem on line %d with \"%s\"\n", (int)WANT[w].line, WANT[w].part);
        }
    }
    // What was right took effect; what was wrong kept the built-in style.
    CHECK(scope_style(t, "operator").fg == color_indexed(6));
    CHECK(style_eq(scope_style(t, "keyword"), scope_style(&built_in, "keyword")));
    CHECK(style_eq(scope_style(t, "string"), scope_style(&built_in, "string")));
    CHECK(style_eq(scope_style(t, "number"), scope_style(&built_in, "number")));
    CHECK(style_eq(scope_style(t, "function"), scope_style(&built_in, "function")));

    // [theme] and [theme.palette] of the wrong shape.
    CHECK(load_config(&f, "theme = 3\n"));
    CHECK(f.ed.config.total == 1 &&
          problem_is(&f, 0, 1, "theme must be the name of a theme, or a table, not an integer"));
    CHECK(load_config(&f, "[theme]\npalette = \"dark\"\nkeyword = \"red\"\n"));
    CHECK(f.ed.config.total == 1 && problem_is(&f, 0, 2, "[theme.palette] must be a table"));
    CHECK(scope_style(t, "keyword").fg == color_indexed(1));
    // The other built-in theme to start from, and a name that is not one.
    CHECK(load_config(&f, "[theme]\nkeyword = \"red\"\ninherits = \"terminal\"\n"));
    CHECK(f.ed.config.total == 0 && t->text.bg == COLOR_DEFAULT && t->text.fg == COLOR_DEFAULT);
    CHECK(scope_style(t, "keyword").fg == color_indexed(1) &&
          str_eq(f.ed.theme_name, S("terminal")));
    CHECK(scope_style(t, "string").fg == color_indexed(2) && t->status.attrs == ATTR_REVERSE);
    CHECK(load_config(&f, "[theme]\ninherits = \"celix-no-such-theme\"\nkeyword = \"red\"\n"));
    CHECK(f.ed.config.total == 1 &&
          problem_is(&f, 0, 2, "there is no theme called 'celix-no-such-theme'"));
    CHECK(t->text.bg == built_in.text.bg && scope_style(t, "keyword").fg == color_indexed(1));
    CHECK(load_config(&f, "[theme]\ninherits = 3\n") && f.ed.config.total == 1);
    // The default's colours over the terminal's own background.
    CHECK(load_config(&f, "[theme]\n\"ui.background\" = { bg = \"default\" }\n") &&
          f.ed.config.total == 0);
    CHECK(t->text.bg == COLOR_DEFAULT && t->text.fg == built_in.text.fg);
    CHECK(t->line_number.bg == COLOR_DEFAULT && t->message.bg == COLOR_DEFAULT);
    CHECK(t->selection.bg == built_in.selection.bg && t->status.bg == built_in.status.bg);
    // With no configuration at all, the default.
    CHECK(load_config(&f, "") && memcmp(t, &built_in, sizeof built_in) == 0);
    // An empty theme is the built-in one.
    CHECK(load_config(&f, "[theme]\n") && f.ed.config.total == 0);
    CHECK(memcmp(t, &built_in, sizeof built_in) == 0);
    fixture_end(&f);
}

#define THEME_RUNTIME "celix_theme_runtime"

static const char *const THEME_FILES[] = {
    THEME_RUNTIME "/",
    THEME_RUNTIME "/themes/",
    // A file inheriting a built-in theme, with a palette.
    THEME_RUNTIME "/themes/mine.toml="
                  "inherits = \"paper\"\n"
                  "keyword = \"accent\"\n"
                  "\"keyword.control.return\" = { fg = \"accent\", "
                  "underline = { style = \"curl\", color = \"red\" } }\n"
                  "[palette]\n"
                  "accent = \"#123456\"\n",
    // One inheriting that, using its palette.
    THEME_RUNTIME "/themes/child.toml="
                  "inherits = \"mine\"\n"
                  "string = \"accent\"\n",
    // Two inheriting each other.
    THEME_RUNTIME "/themes/loop-a.toml=inherits = \"loop-b\"\nkeyword = \"red\"\n",
    THEME_RUNTIME "/themes/loop-b.toml=inherits = \"loop-a\"\nstring = \"blue\"\n",
    // Not TOML; a mistake on its second line; and no inherits at all.
    THEME_RUNTIME "/themes/broken.toml=keyword = \n",
    THEME_RUNTIME "/themes/wrong.toml="
                  "inherits = \"paper\"\nkeyword = \"redd\"\nstring = \"red\"\n",
    THEME_RUNTIME "/themes/plain.toml=comment = \"green\"\n",
    THEME_RUNTIME "/themes/notes.txt=not a theme",
};

// Theme files, chosen by name from config.toml and with :theme: what they
// inherit, what goes wrong in them, and where that is reported.
static void test_config_theme_files(void) {
    static Fixture f; // too big for the stack
    const Theme one = theme_default();
    const Theme *t;
    Theme paper = theme_base(THEME_PAPER);
    const ConfigProblem *p;

    theme_finish(&paper);
    if (!fixture_start(&f)) return;
    t = &f.ed.theme;
    CHECK(test_remove_all(&f.check, S(THEME_RUNTIME)));
    CHECK(test_make_tree(&f.check, THEME_FILES, ARRAY_COUNT(THEME_FILES)));
    CHECK(editor_add_runtime_dir(&f.ed, S(THEME_RUNTIME)) == CX_OK);
    CHECK(str_eq(f.ed.theme_name, S("one-dark")));

    // A built-in theme by name.
    CHECK(load_config(&f, "theme = \"paper\"\n") && f.ed.config.total == 0);
    CHECK(str_eq(f.ed.theme_name, S("paper")) && memcmp(t, &paper, sizeof paper) == 0);

    // A file, over the built-in theme it inherits, with its palette; and
    // one over that, which has the palette too.
    CHECK(load_config(&f, "theme = \"mine\"\n") && f.ed.config.total == 0);
    CHECK(str_eq(f.ed.theme_name, S("mine")) && t->text.bg == paper.text.bg);
    CHECK(scope_style(t, "keyword").fg == color_rgb(0x12, 0x34, 0x56));
    CHECK(style_eq(scope_style(t, "keyword.control.return"),
                   (Style){color_rgb(0x12, 0x34, 0x56), COLOR_DEFAULT, ATTR_UNDERCURL,
                           color_indexed(1)}));
    CHECK(style_eq(scope_style(t, "string"), scope_style(&paper, "string")));
    CHECK(load_config(&f, "theme = \"child\"\n") && f.ed.config.total == 0);
    CHECK(str_eq(f.ed.theme_name, S("child")));
    CHECK(scope_style(t, "string").fg == color_rgb(0x12, 0x34, 0x56));
    CHECK(scope_style(t, "keyword").fg == color_rgb(0x12, 0x34, 0x56) &&
          t->text.bg == paper.text.bg);

    // [theme] over a file: its palette first, then the file's.
    CHECK(load_config(&f, "[theme]\ninherits = \"mine\"\nstring = \"accent\"\n"
                          "comment = \"other\"\n"
                          "[theme.palette]\naccent = \"#abcdef\"\n"));
    CHECK(f.ed.config.total == 1 && problem_is(&f, 0, 4, "'other' is not a colour"));
    CHECK(f.ed.config.items[0].file.len == 0); // in config.toml
    CHECK(scope_style(t, "string").fg == color_rgb(0xab, 0xcd, 0xef));
    CHECK(scope_style(t, "keyword").fg == color_rgb(0x12, 0x34, 0x56));

    // A circle: said once, in the file where it closes; what was read applies.
    CHECK(load_config(&f, "theme = \"loop-a\"\n") && f.ed.config.total == 1);
    CHECK(problem_is(&f, 0, 1, "themes inherit each other in a circle: 'loop-a'"));
    CHECK(str_eq(path_base(f.ed.config.items[0].file), S("loop-b.toml")));
    CHECK(scope_style(t, "keyword").fg == color_indexed(1) &&
          scope_style(t, "string").fg == color_indexed(4) && t->text.bg == one.text.bg);

    // A file that is not TOML: said with its name, and the default instead.
    CHECK(load_config(&f, "theme = \"broken\"\n") && f.ed.config.total == 1);
    p = &f.ed.config.items[0];
    CHECK(str_eq(path_base(p->file), S("broken.toml")));
    CHECK(str_eq(f.ed.theme_name, S("one-dark")) && memcmp(t, &one, sizeof one) == 0);
    // A mistake in a file: its line, in that file; the rest applies.
    CHECK(load_config(&f, "\n\ntheme = \"wrong\"\n") && f.ed.config.total == 1);
    CHECK(problem_is(&f, 0, 2, "'redd' is not a colour"));
    CHECK(problem_is(&f, 0, 2, "a name from [palette]"));
    CHECK(str_eq(path_base(f.ed.config.items[0].file), S("wrong.toml")));
    CHECK(str_eq(f.ed.theme_name, S("wrong")) && scope_style(t, "string").fg == color_indexed(1));
    CHECK(t->text.bg == paper.text.bg);
    // No inherits: over the default.
    CHECK(load_config(&f, "theme = \"plain\"\n") && f.ed.config.total == 0);
    CHECK(scope_style(t, "comment").fg == color_indexed(2) && t->text.bg == one.text.bg);
    // No such theme, and a name that is not one: said in config.toml.
    CHECK(load_config(&f, "theme = \"notes\"\n") && f.ed.config.total == 1);
    CHECK(problem_is(&f, 0, 1, "there is no theme called 'notes'"));
    CHECK(f.ed.config.items[0].file.len == 0 && memcmp(t, &one, sizeof one) == 0);
    CHECK(load_config(&f, "theme = \"../themes/mine\"\n") && f.ed.config.total == 1);
    CHECK(problem_is(&f, 0, 1, "is not the name of a theme"));

    // :theme, for the session: with no name it says which.
    CHECK(load_config(&f, ""));
    command(&f, "theme child");
    CHECK(str_eq(f.ed.theme_name, S("child")) && f.ed.message[0] == 0);
    CHECK(scope_style(t, "string").fg == color_rgb(0x12, 0x34, 0x56));
    command(&f, "theme");
    CHECK(!f.ed.message_is_error && message_text(&f, "theme = child"));
    command(&f, "theme terminal");
    CHECK(str_eq(f.ed.theme_name, S("terminal")) && t->text.bg == COLOR_DEFAULT);
    command(&f, "theme nonesuch");
    CHECK(f.ed.message_is_error && message_text(&f, "there is no theme called 'nonesuch'"));
    CHECK(str_eq(f.ed.theme_name, S("terminal")) && t->text.bg == COLOR_DEFAULT); // kept
    command(&f, "theme wrong");
    CHECK(f.ed.message_is_error && message_text(&f, "wrong.toml line 2: 'redd' is not a colour"));
    CHECK(str_eq(f.ed.theme_name, S("wrong")));

    // Its names complete: the built-in ones and the files, in order.
    press(&f, ":");
    type(&f, "theme ");
    press(&f, "tab");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S("theme broken")));
    press(&f, "C-u");
    type(&f, "theme p");
    press(&f, "tab");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S("theme paper")));
    press(&f, "tab");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S("theme plain")));
    press(&f, "tab");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S("theme p")));
    press(&f, "C-u");
    type(&f, "theme n");
    press(&f, "tab");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S("theme n"))); // notes.txt is not a theme
    press(&f, "esc");

    // The theme files that come with celix, one inheriting the other, are
    // read without a problem.
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    CHECK(load_config(&f, "theme = \"sepia-quiet\"\n") && f.ed.config.total == 0);
    CHECK(str_eq(f.ed.theme_name, S("sepia-quiet")) && t->text.bg == color_rgb(0xf4, 0xec, 0xd8));
    CHECK(scope_style(t, "keyword").attrs == ATTR_BOLD);
    {
        static const char *const BUNDLED[] = {
            "catppuccin-latte", "catppuccin-mocha", "dracula",       "everforest",
            "gruvbox",          "gruvbox-light",    "kanagawa",      "monokai",
            "nord",             "rose-pine",        "sepia",         "sepia-quiet",
            "solarized-dark",   "solarized-light",  "tokyo-night",
        };
        usize bi;
        for (bi = 0; bi < ARRAY_COUNT(BUNDLED); bi++) {
            Str name = str_from_cstr(BUNDLED[bi]);
            Err err = {0};
            CHECK(config_theme(&f.ed, name, &err) == CX_OK);
            CHECK(f.ed.config.total == 0);
            CHECK(str_eq(f.ed.theme_name, name));
            CHECK(t->text.bg != COLOR_DEFAULT && t->text.fg != COLOR_DEFAULT &&
                  t->text.fg != t->text.bg);
            CHECK(t->diagnostic_text[DIAGNOSTIC_ERROR].attrs == ATTR_UNDERCURL);
        }
    }

    CHECK(test_remove_all(&f.check, S(THEME_RUNTIME)));
    fixture_end(&f);
}

// How the view scrolls and what it numbers lines by.
static void test_config_view(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "a\nb\nc\nd\n")) return;

    CHECK(f.ed.scrolloff == 5 && f.ed.gutters.numbers == VIEW_NUMBERS_ABSOLUTE);
    press(&f, "j j");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 a") && row_is(&g, 2, "   3 c"));
    // From the cursor's line, which has its own number.
    CHECK(load_config(&f, "[editor]\nscrolloff = 0\nline-number = \"relative\"\n"));
    CHECK(f.ed.config.total == 0 && f.ed.scrolloff == 0);
    CHECK(!f.ed.true_color);
    CHECK(load_config(&f, "[editor]\ntrue-color = true\n"));
    CHECK(f.ed.config.total == 0 && f.ed.true_color);
    CHECK(f.ed.escape_delay_ms == 25);
    CHECK(load_config(&f, "[editor]\nescape-delay = 200\n"));
    CHECK(f.ed.config.total == 0 && f.ed.escape_delay_ms == 200);
    CHECK(f.ed.language_server_timeout_s == 20);
    CHECK(load_config(&f, "[editor]\nlanguage-server-timeout = 5\n"));
    CHECK(f.ed.config.total == 0 && f.ed.language_server_timeout_s == 5);
    CHECK(load_config(&f, "[editor]\nlanguage-server-timeout = 0\n"));
    CHECK(problem_is(&f, 0, 2, "language-server-timeout must be between 1 and 3600"));
    CHECK(f.ed.language_server_timeout_s == 20);
    CHECK(load_config(&f, "[editor]\nscrolloff = 0\nline-number = \"relative\"\n"));
    CHECK(!f.ed.true_color);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   2 a") && row_is(&g, 2, "   3 c"));
    CHECK(row_is(&g, 3, "   1 d"));
    // Each line its own number and its distance, in two columns.
    CHECK(load_config(&f, "[editor]\nline-number = \"both\"\n"));
    CHECK(f.ed.config.total == 0 && f.ed.scrolloff == 5);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1   2 a") && row_is(&g, 2, "   3   0 c"));

    CHECK(load_config(&f, "[editor]\nline-number = \"hybrid\"\nscrolloff = -1\n"));
    CHECK(f.ed.config.total == 2 && f.ed.gutters.numbers == VIEW_NUMBERS_ABSOLUTE);
    CHECK(problem_is(&f, 0, 2, "line-number must be one of these, in quotes: absolute relative both"));
    CHECK(problem_is(&f, 1, 3, "scrolloff must be between 0 and 1000"));
    CHECK(load_config(&f, "[editor]\nline-number = 2\n"));
    CHECK(problem_is(&f, 0, 2, "line-number must be one of these"));
    CHECK(load_config(&f, "[editor]\nrulers = [80, 0]\n") && f.ed.ruler_count == 0);
    CHECK(problem_is(&f, 0, 2, "rulers must be a list of at most 8 whole numbers from 1 to 1000"));
    // A list of words: one that is none of them is reported on its own line.
    CHECK(load_config(&f, "[editor]\ngutters = [\n  \"spacer\",\n  \"numbers\",\n]\n"));
    CHECK(f.ed.config.total == 1 && f.ed.gutters.count == 5);
    CHECK(problem_is(&f, 0, 4, "gutters has no 'numbers': the choices are diagnostics"));
    CHECK(load_config(&f, "[editor]\nstatusline-right = [1]\n") && f.ed.status_right.count == 10);
    CHECK(problem_is(&f, 0, 2, "statusline-right must be a list of at most 16 of these, in quotes"));
    CHECK(load_config(&f, "[editor]\njump-label-alphabet = \"xyz\"\n") &&
          f.ed.config.total == 0 && str_eq(f.ed.jump_label_alphabet, S("xyz")));
    CHECK(load_config(&f, "[editor]\njump-label-alphabet = \"x\"\n") && f.ed.config.total == 1 &&
          str_eq(f.ed.jump_label_alphabet, S(JUMP_LABEL_ALPHABET_DEFAULT)));
    CHECK(problem_is(&f, 0, 2, "jump-label-alphabet: a label alphabet is 2 to 32 characters"));
    CHECK(load_config(&f, "[editor]\njump-label-alphabet = 5\n") && f.ed.config.total == 1);
    CHECK(problem_is(&f, 0, 2, "jump-label-alphabet must be a string, not an integer"));
    // The history's memory limit is that of the documents opened afterwards.
    CHECK(f.ed.doc->history_arena.reserved >= GB(1));
    CHECK(load_config(&f, "[editor]\nhistory-size = 16\n") && f.ed.config.total == 0);
    CHECK(f.ed.doc->history_arena.reserved >= GB(1) && editor_new_buffer(&f.ed) == CX_OK);
    CHECK(f.ed.doc->history_arena.reserved >= MB(16) && f.ed.doc->history_arena.reserved < GB(1));
    fixture_end(&f);
}

// :set, :get, :toggle, :indent-style and :config-open over the settings.
static void test_config_session(void) {
    static Fixture f; // too big for the stack
    bool which_key;

    if (!fixture_start(&f)) return;
    command(&f, "set tab-width 8");
    CHECK(f.ed.tab_width == 8 && !f.ed.message_is_error && message_text(&f, "tab-width = 8"));
    command(&f, "set tab-width 99");
    CHECK(f.ed.tab_width == 8 && f.ed.message_is_error && message_text(&f, "between 1 and 16"));
    command(&f, "set tab-width wide");
    CHECK(f.ed.tab_width == 8 && message_text(&f, "whole number from 1 to 16"));
    command(&f, "set line-number relative");
    CHECK(f.ed.gutters.numbers == VIEW_NUMBERS_RELATIVE &&
          message_text(&f, "line-number = relative"));
    command(&f, "set line-number hybrid");
    CHECK(f.ed.gutters.numbers == VIEW_NUMBERS_RELATIVE &&
          message_text(&f, "absolute relative both"));
    command(&f, "set which-key maybe");
    CHECK(message_text(&f, "true or false"));
    command(&f, "set nonesuch 1");
    CHECK(f.ed.message_is_error && message_text(&f, "no setting called 'nonesuch' (tab-width"));
    command(&f, "set scrolloff");
    CHECK(f.ed.message_is_error && message_text(&f, "set needs"));
    command(&f, "get scrolloff");
    CHECK(!f.ed.message_is_error && message_text(&f, "scrolloff = "));
    // A list: written plainly or as in the file; "[]" is none.
    command(&f, "set rulers 80 120");
    CHECK(f.ed.ruler_count == 2 && f.ed.rulers[1] == 120 && message_text(&f, "rulers = [80, 120]"));
    command(&f, "set rulers [72]");
    CHECK(f.ed.ruler_count == 1 && f.ed.rulers[0] == 72);
    command(&f, "set rulers 1 2 3 4 5 6 7 8 9");
    CHECK(f.ed.ruler_count == 1 && f.ed.message_is_error &&
          message_text(&f, "rulers must be a list of at most 8 whole numbers from 1 to 1000"));
    command(&f, "set rulers 0");
    CHECK(f.ed.ruler_count == 1 && f.ed.message_is_error);
    command(&f, "set rulers []");
    CHECK(f.ed.ruler_count == 0 && message_text(&f, "rulers = []"));
    // A list of words, likewise.
    command(&f, "set gutters line-numbers spacer");
    CHECK(f.ed.gutters.count == 2 && message_text(&f, "gutters = [\"line-numbers\", \"spacer\"]"));
    command(&f, "set gutters [\"diff\", \"numbers\"]");
    CHECK(f.ed.gutters.count == 2 && f.ed.message_is_error && message_text(&f, "no 'numbers'"));
    // Text: the alphabet of jump labels, as given or not at all.
    command(&f, "set jump-label-alphabet asdf");
    CHECK(str_eq(f.ed.jump_label_alphabet, S("asdf")) &&
          message_text(&f, "jump-label-alphabet = asdf"));
    command(&f, "set jump-label-alphabet aa");
    CHECK(str_eq(f.ed.jump_label_alphabet, S("asdf")) && f.ed.message_is_error &&
          message_text(&f, "'a' twice"));

    which_key = f.ed.which_key.enabled;
    command(&f, "toggle which-key");
    CHECK(f.ed.which_key.enabled == !which_key && message_text(&f, which_key ? "false" : "true"));
    command(&f, "toggle which-key");
    CHECK(f.ed.which_key.enabled == which_key);
    command(&f, "toggle tab-width");
    CHECK(f.ed.message_is_error && f.ed.tab_width == 8 && message_text(&f, "cannot be toggled"));

    command(&f, "indent-style 2");
    CHECK(f.ed.doc->indent_known && f.ed.doc->indent == 2 && message_text(&f, "2 spaces"));
    command(&f, "indent-style 99");
    CHECK(f.ed.doc->indent == 2 && f.ed.message_is_error && message_text(&f, "from 1 to 16"));
    command(&f, "indent-style tabs");
    CHECK(f.ed.doc->indent == 0 && message_text(&f, "tabs"));
    command(&f, "indent-style");
    CHECK(!f.ed.message_is_error && message_text(&f, "tabs"));

    CHECK(load_config(&f, ""));
    command(&f, "config-open");
    CHECK(str_eq(f.ed.doc->path, S("test.toml")));
    command(&f, "config-open-workspace");
    CHECK(str_eq(path_base(f.ed.doc->path), S("config.toml")) &&
          str_eq(path_base(path_dir(f.ed.doc->path)), S(".celix")));
    fixture_end(&f);
}

// :bind and :unbind last until the configuration is loaded again, take the
// forms a binding of the file takes, and say what is wrong with a line.
static void test_config_bind_command(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    press(&f, "i");
    type(&f, "one two\n");
    press(&f, "esc");

    command(&f, "bind normal Q -> goto_last_line ; :set tab-width 3 ; @i x esc");
    CHECK(f.ed.message[0] == 0);
    press(&f, "g g Q");
    CHECK(f.ed.tab_width == 3 && text_is(&f, "xone two\n"));

    command(&f, "bind normal space w x -> wonly");
    press(&f, "space w");
    CHECK(f.ed.key_state != 0);
    press(&f, "esc");

    command(&f, "unbind normal Q");
    CHECK(f.ed.message[0] == 0);
    press(&f, "Q");
    CHECK(f.ed.key_state == 0 && text_is(&f, "xone two\n"));
    command(&f, "unbind normal Q");
    CHECK(f.ed.message_is_error && message_text(&f, "not bound"));

    command(&f, "bind nowhere Q -> undo");
    CHECK(f.ed.message_is_error && message_text(&f, "no keymap called 'nowhere'"));
    command(&f, "bind normal Qq -> undo");
    CHECK(f.ed.message_is_error && message_text(&f, "'Qq' is not a key"));
    command(&f, "bind normal Q -> nothing_here");
    CHECK(f.ed.message_is_error && message_text(&f, "no command called 'nothing_here'"));
    command(&f, "bind normal Q");
    CHECK(f.ed.message_is_error && message_text(&f, "usage: bind"));

    // Pasted text is no key: refused in the keys, accepted in a macro.
    command(&f, "bind normal paste:x -> undo");
    CHECK(f.ed.message_is_error && message_text(&f, "no key can be pasted text"));
    command(&f, "unbind normal g paste:x");
    CHECK(f.ed.message_is_error && message_text(&f, "no key can be pasted text"));
    command(&f, "bind normal Q -> @i paste:x esc");
    CHECK(f.ed.message[0] == 0);
    press(&f, "Q");
    CHECK(f.ed.doc->text.len == 10);
    command(&f, "unbind normal Q");

    command(&f, "bind normal Z -> undo");
    command(&f, "bind normal Z x -> redo");
    CHECK(f.ed.message_is_error == false && message_text(&f, "the binding you made of 'Z' is gone"));

    CHECK(load_config(&f, ""));
    press(&f, "g");
    CHECK(f.ed.key_state != 0);
    fixture_end(&f);
}

// The workspace's file: read only when the user's file allows it, and
// laid over it without being trusted.
static void test_config_workspace(void) {
    static Fixture f; // too big for the stack
    static const char WORKSPACE_CONFIG[] =
        "celix_test_workspace/.celix/config.toml=[editor]\ntab-width = 2\nshell = [\"evil\"]\n"
        "[keys.normal]\nZ = \":quit!\"\nX = \"@j\"\nY = \"undo\"\n";
    static const char *const TREE[] = {
        "celix_test_workspace/",
        "celix_test_workspace/.celix/",
        WORKSPACE_CONFIG,
        "celix_test_workspace/user.toml=[editor]\nworkspace-config = true\n",
        "celix_test_workspace/off.toml=[editor]\ntab-width = 6\n",
    };
    Err err = {0};
    Str before;
    if (!fixture_start(&f)) return;
    test_remove_tree(&f.check, TREE, ARRAY_COUNT(TREE));
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(os_cwd(&f.check, &before) == CX_OK);
    CHECK(os_chdir(&f.check, S("celix_test_workspace"), &err) == CX_OK);
    CHECK(editor_refresh_cwd(&f.ed) == CX_OK);

    CHECK(editor_load_config(&f.ed, S("off.toml"), &err) == CX_OK);
    CHECK(f.ed.tab_width == 6 && f.ed.config.workspace.len == 0);

    CHECK(editor_load_config(&f.ed, S("user.toml"), &err) == CX_OK);
    CHECK(f.ed.tab_width == 2 && !str_eq(f.ed.shell.words[0], S("evil")));
    CHECK(f.ed.config.total == 3 && f.ed.user_bindings.len == 1);
    CHECK(str_find(f.ed.config.items[0].file, S(".celix")) >= 0 &&
          str_eq(f.ed.config.items[0].file, f.ed.config.workspace));
    CHECK(str_find(f.ed.config.items[0].text, S("only your own file")) >= 0);

    f.ed.tab_width = 4;
    command(&f, "config-reload");
    CHECK(f.ed.tab_width == 2 && f.ed.config.total == 3);

    CHECK(os_chdir(&f.check, before, &err) == CX_OK);
    CHECK(test_remove_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    fixture_end(&f);
}

static void test_config_reference(void) {
    static Fixture f; // too big for the stack
    StrBuf text;
    if (!fixture_start(&f)) return;
    strbuf_init(&text, &f.check);
    CHECK(config_settings_reference(&f.ed, &f.scratch, &text) == CX_OK);
    CHECK(str_find(strbuf_str(&text),
                   S("| `tab-width` | 1 to 16 | `4` | Width of a tab character, in columns. |\n")) >= 0);
    CHECK(str_find(strbuf_str(&text),
                   S("| `line-number` | `\"absolute\"`, `\"relative\"`, `\"both\"` | `absolute` |")) >=
          0);
    CHECK(str_find(strbuf_str(&text), S("| `shell` | 1 to 8 words | `system shell` |")) >= 0);
    fixture_end(&f);
}

// What the terminal says about itself: its background chooses the default
// theme, and bindings of keys it cannot tell apart are reported.
static void test_config_terminal(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;

    CHECK(editor_set_terminal_light(&f.ed, true));
    CHECK(str_eq(f.ed.theme_name, S("paper")));
    CHECK(!editor_set_terminal_light(&f.ed, true));
    CHECK(load_config(&f, "[editor]\ntab-width = 2\n") && str_eq(f.ed.theme_name, S("paper")));
    CHECK(editor_set_terminal_light(&f.ed, false) && str_eq(f.ed.theme_name, S("one-dark")));
    CHECK(editor_set_terminal_light(&f.ed, true));
    CHECK(load_config(&f, "theme = \"terminal\"\n") && str_eq(f.ed.theme_name, S("terminal")));
    CHECK(!editor_set_terminal_light(&f.ed, false) && str_eq(f.ed.theme_name, S("terminal")));
    CHECK(load_config(&f, "[theme]\nkeyword = \"red\"\n") && !editor_set_terminal_light(&f.ed, true));
    CHECK(load_config(&f, "") && str_eq(f.ed.theme_name, S("paper")));
    command(&f, "theme one-dark");
    CHECK(!editor_set_terminal_light(&f.ed, true) && str_eq(f.ed.theme_name, S("one-dark")));

    CHECK(load_config(&f, "[keys.normal]\n"
                          "C-i = \"move_right\"\n"
                          "\"S-;\" = \"move_left\"\n"
                          "tab = \"move_down\"\n"
                          "[keys.insert]\n"
                          "A-C-m = \"normal_mode\"\n"));
    CHECK(f.ed.config.total == 0);
    CHECK(config_report_legacy_keys(&f.ed) == CX_OK && f.ed.config.total == 3);
    CHECK(problem_is(&f, 0, 0, "[keys.normal] C-i: a terminal without the kitty keyboard protocol "
                               "cannot tell it from tab"));
    CHECK(problem_is(&f, 1, 0, "[keys.normal] S-;: a terminal without the kitty"));
    CHECK(problem_is(&f, 2, 0, "[keys.insert] C-A-m: a terminal without the kitty keyboard "
                               "protocol cannot tell it from A-enter"));
    CHECK(load_config(&f, "[keys.normal]\nC-i = \"move_right\"\n") && f.ed.config.total == 1);
    fixture_end(&f);
}

void test_config(void) {
    test_config_terminal();
    test_config_workspace();
    test_config_reference();
    test_config_bind_command();
    test_config_session();
    test_config_view();
    test_config_bindings();
    test_config_binding_forms();
    test_config_sticky_prefix();
    test_config_problems();
    test_config_files();
    test_config_theme();
    test_config_theme_files();
}
