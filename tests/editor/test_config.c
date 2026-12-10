// Configuration: what config.toml can say, and what happens when it is
// wrong.
#include "editor/config.h"

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define CONFIG_FILE "celix_test_config.toml"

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
    CHECK(sel_is(&f, "14-14")); // now "goto_last_line"
    press(&f, "g h g e");
    CHECK(sel_is(&f, "14-14")); // "g e" is still the default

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

// A binding that hides others is reported and stands; a string beginning
// with "@" is a macro of keys; an empty string says to use no_op.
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
                          "\"A-s\" = \"@A-s\"\n"));
    CHECK(f.ed.config.total == 6);
    CHECK(problem_is(&f, 0, 2, "replaces the longer bindings that start with it"));
    CHECK(problem_is(&f, 1, 3, "the binding of 'x' is gone"));
    CHECK(problem_is(&f, 2, 6, "a macro of keys is pressed after everything else"));
    CHECK(problem_is(&f, 3, 7, "a macro is '@' and then keys"));
    CHECK(problem_is(&f, 4, 8, "'C-' is not a key"));
    CHECK(problem_is(&f, 5, 9, "bind the key to \"no_op\""));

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
    press(&f, "Z"); // back to its default, a feature not built yet
    CHECK(!f.ed.quit && message_text(&f, "not implemented"));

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
    CHECK(style_eq(t->syntax[SCOPE_KEYWORD], (Style){color_indexed(1), COLOR_DEFAULT, 0}));
    CHECK(style_eq(t->syntax[SCOPE_COMMENT],
                   (Style){color_rgb(0x60, 0x60, 0x60), COLOR_DEFAULT, ATTR_ITALIC | ATTR_DIM}));
    CHECK(style_eq(t->syntax[SCOPE_FUNCTION_BUILTIN],
                   (Style){color_rgb(0xff, 0xb4, 0x54), COLOR_DEFAULT, 0}));
    CHECK(t->syntax[SCOPE_STRING].fg == color_indexed(114));
    CHECK(t->syntax[SCOPE_NUMBER].fg == color_indexed(42));
    // A style that is given replaces the built-in one whole.
    CHECK(style_eq(t->syntax[SCOPE_TYPE], (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0}));
    // What is not given keeps the built-in style.
    CHECK(style_eq(t->syntax[SCOPE_FUNCTION], built_in.syntax[SCOPE_FUNCTION]));
    CHECK(style_eq(t->status, built_in.status) && style_eq(t->text, built_in.text));
    // The interface's styles; the general name first, wherever it stands.
    CHECK(style_eq(t->selection, (Style){color_indexed(15), color_indexed(8), 0}));
    CHECK(style_eq(t->cursor, (Style){color_indexed(0), color_indexed(11), 0}));
    CHECK(style_eq(t->cursor_secondary, (Style){COLOR_DEFAULT, built_in.text.bg, ATTR_REVERSE}));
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
    CHECK(style_eq(t->text, (Style){color_rgb(0xd0, 0xd0, 0xd0), color_rgb(0x10, 0x14, 0x18), 0}));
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
                   "nonsense = \"red\"\n"                          // 5: no such style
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
            {5, "no style called 'nonsense'"},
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
    CHECK(t->syntax[SCOPE_OPERATOR].fg == color_indexed(6));
    CHECK(style_eq(t->syntax[SCOPE_KEYWORD], built_in.syntax[SCOPE_KEYWORD]));
    CHECK(style_eq(t->syntax[SCOPE_STRING], built_in.syntax[SCOPE_STRING]));
    CHECK(style_eq(t->syntax[SCOPE_NUMBER], built_in.syntax[SCOPE_NUMBER]));
    CHECK(style_eq(t->syntax[SCOPE_FUNCTION], built_in.syntax[SCOPE_FUNCTION]));

    // [theme] and [theme.palette] of the wrong shape.
    CHECK(load_config(&f, "theme = \"dark\"\n"));
    CHECK(f.ed.config.total == 1 && problem_is(&f, 0, 1, "[theme] must be a table"));
    CHECK(load_config(&f, "[theme]\npalette = \"dark\"\nkeyword = \"red\"\n"));
    CHECK(f.ed.config.total == 1 && problem_is(&f, 0, 2, "[theme.palette] must be a table"));
    CHECK(t->syntax[SCOPE_KEYWORD].fg == color_indexed(1));
    // The other built-in theme to start from, and a name that is not one.
    CHECK(load_config(&f, "[theme]\nkeyword = \"red\"\ninherits = \"terminal\"\n"));
    CHECK(f.ed.config.total == 0 && t->text.bg == COLOR_DEFAULT && t->text.fg == COLOR_DEFAULT);
    CHECK(t->syntax[SCOPE_KEYWORD].fg == color_indexed(1));
    CHECK(t->syntax[SCOPE_STRING].fg == color_indexed(2) && t->status.attrs == ATTR_REVERSE);
    CHECK(load_config(&f, "[theme]\ninherits = \"solarized\"\nkeyword = \"red\"\n"));
    CHECK(f.ed.config.total == 1 && problem_is(&f, 0, 2, "inherits must be the name of a built-in theme"));
    CHECK(t->text.bg == built_in.text.bg && t->syntax[SCOPE_KEYWORD].fg == color_indexed(1));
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

// How the view scrolls and what it numbers lines by.
static void test_config_view(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "a\nb\nc\nd\n")) return;

    CHECK(f.ed.scrolloff == 5 && f.ed.line_numbers == VIEW_NUMBERS_ABSOLUTE);
    press(&f, "j j");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 a") && row_is(&g, 2, "   3 c"));
    // From the cursor's line, which is 0.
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
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   2 a") && row_is(&g, 2, "   0 c"));
    CHECK(row_is(&g, 3, "   1 d"));
    // The same, but the cursor's line has its own number.
    CHECK(load_config(&f, "[editor]\nline-number = \"both\"\n"));
    CHECK(f.ed.config.total == 0 && f.ed.scrolloff == 5);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   2 a") && row_is(&g, 2, "   3 c"));

    CHECK(load_config(&f, "[editor]\nline-number = \"hybrid\"\nscrolloff = -1\n"));
    CHECK(f.ed.config.total == 2 && f.ed.line_numbers == VIEW_NUMBERS_ABSOLUTE);
    CHECK(problem_is(&f, 0, 2, "line-number must be one of these, in quotes: absolute relative both"));
    CHECK(problem_is(&f, 1, 3, "scrolloff must be between 0 and 1000"));
    CHECK(load_config(&f, "[editor]\nline-number = 2\n"));
    CHECK(problem_is(&f, 0, 2, "line-number must be one of these"));
    CHECK(load_config(&f, "[editor]\nrulers = [80, 0]\n") && f.ed.ruler_count == 0);
    CHECK(problem_is(&f, 0, 2, "rulers must be a list of at most 8 whole numbers from 1 to 1000"));
    CHECK(load_config(&f, "[editor]\njump-label-alphabet = \"xyz\"\n") &&
          f.ed.config.total == 0 && str_eq(f.ed.jump_label_alphabet, S("xyz")));
    CHECK(load_config(&f, "[editor]\njump-label-alphabet = \"x\"\n") && f.ed.config.total == 1 &&
          str_eq(f.ed.jump_label_alphabet, S(JUMP_LABEL_ALPHABET_DEFAULT)));
    CHECK(problem_is(&f, 0, 2, "jump-label-alphabet: a label alphabet is 2 to 32 characters"));
    CHECK(load_config(&f, "[editor]\njump-label-alphabet = 5\n") && f.ed.config.total == 1);
    CHECK(problem_is(&f, 0, 2, "jump-label-alphabet must be a string, not an integer"));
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
    CHECK(f.ed.line_numbers == VIEW_NUMBERS_RELATIVE && message_text(&f, "line-number = relative"));
    command(&f, "set line-number hybrid");
    CHECK(f.ed.line_numbers == VIEW_NUMBERS_RELATIVE && message_text(&f, "absolute relative both"));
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
    fixture_end(&f);
}

void test_config(void) {
    test_config_session();
    test_config_view();
    test_config_bindings();
    test_config_binding_forms();
    test_config_problems();
    test_config_files();
    test_config_theme();
}
