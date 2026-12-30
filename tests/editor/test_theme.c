// The theme's names, colours and attributes, apart from any file.
#include "editor/theme.h"

#include "core/str.h"
#include "syntax/scope.h"

#include "test.h"

static Color color_of(const char *name) {
    Color c = color_rgb(1, 2, 3); // something no name gives
    bool ok = theme_color_from_name(str_from_cstr(name), &c);
    return ok ? c : color_rgb(9, 9, 9);
}

static bool is_color(const char *name) {
    Color c;
    return theme_color_from_name(str_from_cstr(name), &c);
}

// The style the theme draws source text called `name` in.
static Style scope_style(const Theme *t, const char *name) {
    return t->scopes[theme_scope_for(t, str_from_cstr(name))].style;
}

// True if the two themes have the same styles of the interface.
static bool same_interface(const Theme *a, const Theme *b) {
    return memcmp(a, b, offsetof(Theme, scope_count)) == 0;
}

// Source text: names a theme gives styles to, and what a capture of a
// query that is finer than any of them is drawn in.
static void test_theme_scopes(void) {
    const Style marker = {color_indexed(200), color_indexed(201), ATTR_ITALIC, COLOR_DEFAULT};
    const Style other = {color_indexed(3), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    static Theme t, before; // too big for the stack together
    int scope;
    i32 i;

    t = theme_base(THEME_TERMINAL);
    // Every built-in theme styles what marked-up text is made of, the
    // finer names by way of the coarser.
    for (i = 0; i < THEME_BASE_COUNT; i++) {
        Theme base = theme_base((ThemeBase)i);
        CHECK(scope_style(&base, "markup.heading.2").attrs & ATTR_BOLD);
        CHECK(scope_style(&base, "markup.italic").attrs & ATTR_ITALIC);
        CHECK(theme_scope_for(&base, S("markup.raw.block")) != 0 &&
              theme_scope_for(&base, S("markup.link.label")) != 0);
    }

    // Every name the queries are known to use can be given a style, and
    // nothing of the interface changes.
    for (scope = SCOPE_NONE + 1; scope < SCOPE_COUNT; scope++) {
        const char *name = scope_name((Scope)scope);
        before = t;
        CHECK(theme_set(&t, str_from_cstr(name), marker) == THEME_KEY_SET);
        CHECK(style_eq(scope_style(&t, name), marker));
        CHECK(same_interface(&before, &t));
    }

    // A finer name has a style of its own; what is finer still falls back
    // to the longest name the theme has, part by part.
    t = theme_base(THEME_TERMINAL);
    CHECK(theme_set(&t, S("keyword.control"), marker) == THEME_KEY_SET);
    CHECK(theme_set(&t, S("keyword.control.return.value"), other) == THEME_KEY_SET);
    CHECK(style_eq(scope_style(&t, "keyword.control.return"), marker));
    CHECK(style_eq(scope_style(&t, "keyword.control.return.value"), other));
    CHECK(style_eq(scope_style(&t, "keyword.control.return.values"), marker)); // not a part
    CHECK(style_eq(scope_style(&t, "keyword.operator"), scope_style(&t, "keyword")));
    CHECK(theme_scope_for(&t, S("keyword.control")) != theme_scope_for(&t, S("keyword")));
    // What the theme has nothing for is plain text, entry 0.
    CHECK(theme_scope_for(&t, S("keywords")) == 0 && theme_scope_for(&t, S("variable.other")) == 0);
    CHECK(theme_scope_for(&t, S("")) == 0 && theme_scope_for(&t, S(".")) == 0);
    CHECK(style_eq(t.scopes[0].style, (Style){0}));
    // A style is found by name: the interface's, and source text's as above.
    {
        Style found;
        CHECK(theme_style(&t, S("ui.statusline"), &found) && style_eq(found, t.status));
        CHECK(theme_style(&t, S("keyword.control.return"), &found) && style_eq(found, marker));
        CHECK(!theme_style(&t, S("keywords"), &found) && style_eq(found, t.scopes[0].style));
    }

    // Names that mean the same are one entry, under either name: a capture
    // of either, and anything finer, finds what the theme gave the other.
    CHECK(theme_set(&t, S("constant.numeric"), other) == THEME_KEY_SET);
    CHECK(theme_scope_for(&t, S("number")) == theme_scope_for(&t, S("constant.numeric")));
    CHECK(style_eq(scope_style(&t, "number"), other));
    CHECK(style_eq(scope_style(&t, "constant.numeric.integer"), other)); // not "constant"
    CHECK(style_eq(scope_style(&t, "float"), other));
    CHECK(theme_set(&t, S("number"), marker) == THEME_KEY_SET);
    CHECK(style_eq(scope_style(&t, "constant.numeric"), marker));
    CHECK(style_eq(scope_style(&t, "constant.character"), scope_style(&t, "constant")));

    // Names that are not names, or belong to the interface, set nothing.
    {
        static const char *const NOT_NAMES[] = {
            "ui.cursor.nonesuch", "ui", "diagnostic.nonesuch", "diff.nonesuch", "",
            ".keyword", "keyword.", "key..word", "key word", "keyword/x", "k\xC3\xA9"};
        usize n;
        before = t;
        for (n = 0; n < ARRAY_COUNT(NOT_NAMES); n++) {
            CHECK(theme_set(&t, str_from_cstr(NOT_NAMES[n]), marker) == THEME_KEY_UNKNOWN);
        }
        CHECK(memcmp(&before, &t, sizeof t) == 0);
        CHECK(theme_set(&t, S("uix.y"), marker) == THEME_KEY_SET); // only the part "ui" is theirs
    }

    // There is room for a bounded number of names; past it a name is
    // refused, and the names there were still work.
    t = theme_base(THEME_TERMINAL);
    for (i = t.scope_count; i < THEME_SCOPES_MAX; i++) {
        char name[32];
        snprintf(name, sizeof name, "markup.n%d", (int)i);
        CHECK(theme_set(&t, str_from_cstr(name), other) == THEME_KEY_SET);
    }
    CHECK(t.scope_count == THEME_SCOPES_MAX);
    CHECK(theme_set(&t, S("markup.one.more"), marker) == THEME_KEY_FULL);
    CHECK(theme_set(&t, S("keyword"), marker) == THEME_KEY_SET); // one it has
    CHECK(style_eq(scope_style(&t, "markup.n200"), other));
    CHECK(style_eq(scope_style(&t, "keyword"), marker));
    CHECK(style_eq(scope_style(&t, "markup.one.more"), (Style){0}));
}

void test_theme(void) {
    static const char *const UI_NAMES[] = {
        "ui.text", "ui.background", "ui.selection", "ui.cursor", "ui.cursor.primary",
        "ui.linenr", "ui.linenr.selected", "ui.past-end", "ui.statusline",
        "ui.statusline.mode", "ui.message", "ui.message.error", "ui.picker.border",
        "ui.picker.selected", "ui.picker.match", "ui.popup.info", "ui.popup.info.key",
        "ui.popup", "ui.popup.border", "ui.popup.active",
        "ui.bufferline", "ui.bufferline.active", "ui.statusline.normal", "ui.statusline.insert",
        "ui.statusline.select", "ui.cursor.normal", "ui.cursor.select",
        "ui.virtual.overflow", "ui.virtual.control",
        "ui.virtual.whitespace", "ui.virtual.indent-guide", "ui.virtual.jump-label",
        "ui.virtual.jump-backdrop",
        "error", "warning", "info", "hint", "diagnostic.error", "diagnostic.warning",
        "diagnostic.info", "diagnostic.hint", "ui.cursorline", "ui.virtual.ruler",
        "ui.cursor.match", "ui.search.match", "diff.plus", "diff.delta", "diff.minus"};
    static const char *const ATTRS[] = {"bold", "dim", "italic", "underlined", "reversed", "crossed_out"};
    static const char *const UNDERLINES[] = {"line", "curl", "dotted", "dashed", "double"};
    const Style marker = {color_indexed(200), color_indexed(201), ATTR_ITALIC, COLOR_DEFAULT};
    static Theme t; // the themes here are too big for the stack together
    u32 attr = 0, all = 0;
    isize i;

    t = theme_base(THEME_TERMINAL);
    // Colours: the terminal's sixteen by name, any of its 256 by number,
    // and any colour at all by its red, green and blue.
    CHECK(color_of("black") == color_indexed(0) && color_of("red") == color_indexed(1));
    CHECK(color_of("gray") == color_indexed(8) && color_of("grey") == color_indexed(8));
    CHECK(color_of("light-gray") == color_indexed(7) && color_of("white") == color_indexed(15));
    CHECK(color_of("light-magenta") == color_indexed(13));
    CHECK(color_of("default") == COLOR_DEFAULT);
    CHECK(color_of("0") == color_indexed(0) && color_of("255") == color_indexed(255));
    CHECK(color_of("#000000") == color_rgb(0, 0, 0) && color_of("#fFa07A") == color_rgb(255, 160, 122));
    CHECK(!is_color("256") && !is_color("1000") && !is_color("-1") && !is_color("1.5"));
    CHECK(color_of("#f80") == color_rgb(255, 136, 0) && color_of("#ABC") == color_rgb(170, 187, 204));
    CHECK(!is_color("#12g") && !is_color("#ff") && !is_color("#ffff") && !is_color("#12345g"));
    CHECK(!is_color("#1234567") && !is_color("123456") && !is_color("fff"));
    CHECK(!is_color("Red") && !is_color("lightblue") && !is_color("") && !is_color("#"));

    // Attributes: each name its own bit.
    for (i = 0; i < (isize)ARRAY_COUNT(ATTRS); i++) {
        CHECK(theme_attr_from_name(str_from_cstr(ATTRS[i]), &attr));
        CHECK(attr != 0 && (attr & all) == 0 && (attr & ~(u32)ATTR_MODIFIERS) == 0);
        all |= attr;
    }
    CHECK(all == ATTR_MODIFIERS);
    CHECK(!theme_attr_from_name(S("underline"), &attr) && attr == 0);
    CHECK(!theme_attr_from_name(S("Bold"), &attr) && !theme_attr_from_name(S(""), &attr));
    // Underlines: each shape its own bit, among the underlines.
    all = 0;
    for (i = 0; i < (isize)ARRAY_COUNT(UNDERLINES); i++) {
        CHECK(theme_underline_from_name(str_from_cstr(UNDERLINES[i]), &attr));
        CHECK(attr != 0 && (attr & all) == 0 && (attr & ~(u32)ATTR_UNDERLINES) == 0);
        all |= attr;
    }
    CHECK(all == ATTR_UNDERLINES);
    CHECK(!theme_underline_from_name(S("wavy"), &attr) && attr == 0);
    CHECK(!theme_underline_from_name(S("Curl"), &attr) && !theme_underline_from_name(S(""), &attr));

    test_theme_scopes();

    // Every name of the interface can be set, and changes the theme.
    for (i = 0; i < (isize)ARRAY_COUNT(UI_NAMES); i++) {
        static Theme fresh, base;
        fresh = theme_base(THEME_TERMINAL);
        base = fresh;
        CHECK(theme_set(&fresh, str_from_cstr(UI_NAMES[i]), marker) == THEME_KEY_SET);
        CHECK(memcmp(&base, &fresh, sizeof fresh) != 0);
        CHECK(memcmp(&base.scope_count, &fresh.scope_count,
                     sizeof fresh - offsetof(Theme, scope_count)) == 0);
        CHECK(theme_set(&t, str_from_cstr(UI_NAMES[i]), marker) == THEME_KEY_SET);
    }
    // And with all of them set, no style of the interface is as it was.
    CHECK(style_eq(t.selection, marker) && style_eq(t.cursor, marker));
    CHECK(style_eq(t.cursor_secondary, marker) && style_eq(t.line_number, marker));
    CHECK(style_eq(t.line_number_current, marker) && style_eq(t.past_end, marker));
    CHECK(style_eq(t.status, marker) && style_eq(t.status_mode, marker));
    CHECK(style_eq(t.message, marker) && style_eq(t.message_error, marker));
    CHECK(style_eq(t.picker_border, marker) && style_eq(t.picker_selected, marker));
    CHECK(style_eq(t.picker_match, marker));
    CHECK(style_eq(t.bufferline, marker) && style_eq(t.bufferline_active, marker));
    CHECK(style_eq(t.status_insert, marker) && style_eq(t.status_select, marker));
    CHECK(style_eq(t.cursor_select, marker));

    // The general names of the mode styles set each mode's; a mode's own
    // sets only that mode's.
    t = theme_base(THEME_TERMINAL);
    CHECK(theme_set(&t, S("ui.statusline"), marker) == THEME_KEY_SET);
    CHECK(style_eq(t.status_insert, marker) && style_eq(t.status_select, marker));
    CHECK(theme_set(&t, S("ui.cursor"), marker) == THEME_KEY_SET);
    CHECK(style_eq(t.cursor_select, marker));
    // Insert mode shows the terminal's cursor, so there is no style for it.
    CHECK(theme_set(&t, S("ui.cursor.insert"), (Style){0}) == THEME_KEY_UNKNOWN);
    CHECK(style_eq(t.cursor, marker));
    CHECK(theme_set(&t, S("ui.statusline.select"), (Style){0}) == THEME_KEY_SET);
    CHECK(style_eq(t.status_select, (Style){0}) && style_eq(t.status_insert, marker));

    // A general name sets the particular ones; a particular one only itself.
    t = theme_base(THEME_TERMINAL);
    CHECK(theme_set(&t, S("ui.statusline"), marker) == THEME_KEY_SET);
    CHECK(style_eq(t.status, marker) && style_eq(t.status_mode, marker));
    CHECK(theme_set(&t, S("ui.statusline.mode"), (Style){0}) == THEME_KEY_SET);
    CHECK(style_eq(t.status, marker) && style_eq(t.status_mode, (Style){0}));
    // The buffer line, not given styles of its own, has the status line's,
    // wherever in the file those were set; each of its own replaces one.
    theme_finish(&t);
    CHECK(style_eq(t.bufferline, marker) && style_eq(t.bufferline_active, (Style){0}));
    CHECK(theme_set(&t, S("ui.bufferline.active"), marker) == THEME_KEY_SET);
    CHECK(theme_set(&t, S("ui.statusline"), (Style){0}) == THEME_KEY_SET);
    theme_finish(&t);
    CHECK(style_eq(t.bufferline, (Style){0}) && style_eq(t.bufferline_active, marker));
    CHECK(theme_set(&t, S("ui.bufferline"), marker) == THEME_KEY_SET);
    CHECK(theme_set(&t, S("ui.statusline"), (Style){0}) == THEME_KEY_SET);
    theme_finish(&t);
    CHECK(style_eq(t.bufferline, marker) && style_eq(t.bufferline_active, marker));
    // Jump backdrop follows `comment` foreground unless set explicitly.
    t = theme_base(THEME_TERMINAL);
    CHECK(theme_set(&t, S("comment"), (Style){color_indexed(42), COLOR_DEFAULT, ATTR_ITALIC, 0}) ==
          THEME_KEY_SET);
    theme_finish(&t);
    CHECK(t.jump_backdrop.fg == color_indexed(42) && t.jump_backdrop.attrs == 0);
    CHECK(theme_set(&t, S("ui.virtual.jump-backdrop"), marker) == THEME_KEY_SET);
    CHECK(theme_set(&t, S("ui.bufferline"), (Style){0}) == THEME_KEY_SET);
    CHECK(theme_set(&t, S("comment"), (Style){color_indexed(43), COLOR_DEFAULT, 0, 0}) ==
          THEME_KEY_SET);
    theme_finish(&t);
    CHECK(style_eq(t.jump_backdrop, marker));
    // The text and what is behind it are set apart.
    t = theme_base(THEME_TERMINAL);
    CHECK(theme_set(&t, S("ui.background"), marker) == THEME_KEY_SET);
    CHECK(t.text.bg == marker.bg && t.text.fg == COLOR_DEFAULT && t.text.attrs == 0);
    CHECK(theme_set(&t, S("ui.text"), (Style){color_indexed(3), COLOR_DEFAULT, ATTR_DIM, 0}) ==
          THEME_KEY_SET);
    CHECK(t.text.bg == marker.bg && t.text.fg == color_indexed(3) && t.text.attrs == ATTR_DIM);

    // Finishing a theme with no background of its own changes nothing.
    t = theme_base(THEME_TERMINAL);
    {
        static Theme before;
        before = t;
        theme_finish(&t);
        CHECK(memcmp(&before, &t, sizeof t) == 0);
    }
    // With one, it goes under everything that has none.
    CHECK(theme_set(&t, S("ui.background"), marker) == THEME_KEY_SET);
    theme_finish(&t);
    CHECK(t.line_number.bg == marker.bg && t.cursor.bg == marker.bg && t.message.bg == marker.bg);
    CHECK(t.selection.bg == color_indexed(8)); // had its own
    CHECK(scope_style(&t, "keyword").bg == COLOR_DEFAULT); // only its foreground is ever used

    // The text a diagnostic is about: a curl for what is wrong, dots for
    // the rest, in the colour of the severity, in every built-in theme.
    for (i = 0; i < THEME_BASE_COUNT; i++) {
        Theme b = theme_base((ThemeBase)i);
        CHECK(b.diagnostic_text[DIAGNOSTIC_ERROR].attrs == ATTR_UNDERCURL);
        CHECK(b.diagnostic_text[DIAGNOSTIC_WARNING].attrs == ATTR_UNDERCURL);
        CHECK(b.diagnostic_text[DIAGNOSTIC_HINT].attrs == ATTR_UNDERDOTTED);
        CHECK(b.diagnostic_text[DIAGNOSTIC_ERROR].underline == b.diagnostic[DIAGNOSTIC_ERROR].fg);
        CHECK(b.diagnostic_text[DIAGNOSTIC_INFO].underline == b.diagnostic[DIAGNOSTIC_INFO].fg);
        CHECK(b.diagnostic_text[DIAGNOSTIC_ERROR].fg == COLOR_DEFAULT); // the text keeps its own
    }

    // The built-in themes. The default has colours and a background of
    // its own, and is ready to draw with: the background is under
    // everything. The terminal's leaves every background to the terminal.
    // Paper is light: dark text on a light background.
    {
        static Theme one, terminal, paper;
        ThemeBase base = THEME_TERMINAL;
        one = theme_default();
        terminal = theme_base(THEME_TERMINAL);
        paper = theme_base(THEME_PAPER);
        CHECK(color_is_rgb(one.text.fg) && color_is_rgb(one.text.bg));
        CHECK(one.line_number.bg == one.text.bg && one.message.bg == one.text.bg);
        CHECK(one.selection.bg != one.text.bg && one.cursor.bg != one.text.bg);
        CHECK(one.status.bg != one.text.bg && one.status_mode.bg != one.status.bg);
        CHECK(color_is_rgb(scope_style(&one, "keyword").fg));
        CHECK(scope_style(&one, "comment").attrs == ATTR_ITALIC);
        CHECK(scope_style(&one, "variable").fg == COLOR_DEFAULT); // the text's own colour
        // What tells things apart on screen is told apart.
        CHECK(!style_eq(one.cursor, one.cursor_secondary) && !style_eq(one.cursor, one.selection));
        CHECK(!style_eq(one.text, one.selection) && !style_eq(one.line_number, one.line_number_current));
        CHECK(!style_eq(one.jump_label, one.search_match));
        CHECK(!style_eq(terminal.jump_label, terminal.search_match));
        CHECK(!style_eq(paper.jump_label, paper.search_match));
        CHECK(scope_style(&one, "comment").fg != one.text.fg);
        CHECK(scope_style(&one, "string").fg != one.text.fg);
        CHECK(scope_style(&one, "comment").fg != one.selection.bg); // a selected comment can be read
        CHECK(terminal.text.fg == COLOR_DEFAULT && terminal.text.bg == COLOR_DEFAULT);
        CHECK(!color_is_rgb(scope_style(&terminal, "keyword").fg));
        {
            u32 fg = paper.text.fg, bg = paper.text.bg;
            u32 fg_sum = ((fg >> 16) & 0xFF) + ((fg >> 8) & 0xFF) + (fg & 0xFF);
            u32 bg_sum = ((bg >> 16) & 0xFF) + ((bg >> 8) & 0xFF) + (bg & 0xFF);
            CHECK(color_is_rgb(fg) && color_is_rgb(bg) && bg_sum > 3 * 0xE0 && fg_sum < 3 * 0x50);
        }
        CHECK(!style_eq(paper.cursor, paper.selection) && paper.selection.bg != paper.text.bg);
        CHECK(scope_style(&paper, "keyword").fg != scope_style(&paper, "string").fg);
        CHECK(theme_base_from_name(S("one-dark"), &base) && base == THEME_ONE_DARK);
        CHECK(theme_base_from_name(S("terminal"), &base) && base == THEME_TERMINAL);
        CHECK(theme_base_from_name(S("paper"), &base) && base == THEME_PAPER);
        CHECK(!theme_base_from_name(S("One-Dark"), &base) && base == THEME_ONE_DARK);
        CHECK(!theme_base_from_name(S(""), &base));
        for (i = 0; i < THEME_BASE_COUNT; i++) {
            CHECK(theme_base_from_name(str_from_cstr(theme_base_name((ThemeBase)i)), &base) &&
                  base == (ThemeBase)i);
        }
        // The unfinished default, finished, is the default.
        terminal = theme_base(THEME_ONE_DARK);
        CHECK(terminal.line_number.bg == COLOR_DEFAULT);
        theme_finish(&terminal);
        CHECK(memcmp(&terminal, &one, sizeof one) == 0);
    }
}
