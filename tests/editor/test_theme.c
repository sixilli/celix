// The theme's names, colours and attributes, apart from any file.
#include "editor/theme.h"

#include "core/str.h"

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
        "error", "warning", "info", "hint", "diagnostic.error", "diagnostic.warning",
        "diagnostic.info", "diagnostic.hint", "ui.cursorline", "ui.virtual.ruler",
        "ui.cursor.match", "ui.search.match"};
    static const char *const ATTRS[] = {"bold", "dim", "italic", "underlined", "reversed", "crossed_out"};
    const Style marker = {color_indexed(200), color_indexed(201), ATTR_ITALIC};
    Theme t = theme_base(THEME_TERMINAL);
    u32 attr = 0, all = 0;
    isize i;
    int scope;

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
        CHECK(attr != 0 && (attr & all) == 0 && (attr & ~(u32)ATTR_ALL) == 0);
        all |= attr;
    }
    CHECK(all == ATTR_ALL);
    CHECK(!theme_attr_from_name(S("underline"), &attr) && attr == 0);
    CHECK(!theme_attr_from_name(S("Bold"), &attr) && !theme_attr_from_name(S(""), &attr));

    // Every scope can be set by its name, and only it changes.
    for (scope = SCOPE_NONE + 1; scope < SCOPE_COUNT; scope++) {
        const char *name = scope_name((Scope)scope);
        Theme before = t;
        CHECK(theme_set(&t, str_from_cstr(name), marker) == THEME_KEY_SET);
        CHECK(style_eq(t.syntax[scope], marker));
        before.syntax[scope] = marker;
        CHECK(memcmp(&before, &t, sizeof t) == 0);
    }
    // Every name of the interface can be set, and changes the theme.
    for (i = 0; i < (isize)ARRAY_COUNT(UI_NAMES); i++) {
        Theme fresh = theme_base(THEME_TERMINAL);
        Theme base = fresh;
        CHECK(theme_set(&fresh, str_from_cstr(UI_NAMES[i]), marker) == THEME_KEY_SET);
        CHECK(memcmp(&base, &fresh, sizeof fresh) != 0);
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
    // The text and what is behind it are set apart.
    t = theme_base(THEME_TERMINAL);
    CHECK(theme_set(&t, S("ui.background"), marker) == THEME_KEY_SET);
    CHECK(t.text.bg == marker.bg && t.text.fg == COLOR_DEFAULT && t.text.attrs == 0);
    CHECK(theme_set(&t, S("ui.text"), (Style){color_indexed(3), COLOR_DEFAULT, ATTR_DIM}) ==
          THEME_KEY_SET);
    CHECK(t.text.bg == marker.bg && t.text.fg == color_indexed(3) && t.text.attrs == ATTR_DIM);

    // Names that set nothing: a finer scope than is drawn, and nonsense.
    t = theme_base(THEME_TERMINAL);
    {
        Theme before = t;
        CHECK(theme_set(&t, S("keyword.control"), marker) == THEME_KEY_FINER);
        CHECK(theme_set(&t, S("function.builtin.static"), marker) == THEME_KEY_FINER);
        CHECK(theme_set(&t, S("ui.cursor.nonesuch"), marker) == THEME_KEY_UNKNOWN);
        CHECK(theme_set(&t, S("ui"), marker) == THEME_KEY_UNKNOWN);
        CHECK(theme_set(&t, S("nonsense"), marker) == THEME_KEY_UNKNOWN);
        CHECK(theme_set(&t, S(""), marker) == THEME_KEY_UNKNOWN);
        CHECK(memcmp(&before, &t, sizeof t) == 0);
        // Finishing a theme with no background of its own changes nothing.
        theme_finish(&t);
        CHECK(memcmp(&before, &t, sizeof t) == 0);
    }
    // With one, it goes under everything that has none.
    CHECK(theme_set(&t, S("ui.background"), marker) == THEME_KEY_SET);
    theme_finish(&t);
    CHECK(t.line_number.bg == marker.bg && t.cursor.bg == marker.bg && t.message.bg == marker.bg);
    CHECK(t.selection.bg == color_indexed(8)); // had its own
    CHECK(t.syntax[SCOPE_KEYWORD].bg == COLOR_DEFAULT); // only its foreground is ever used

    // The built-in themes. The default has colours and a background of
    // its own, and is ready to draw with: the background is under
    // everything. The other leaves every background to the terminal.
    {
        Theme one = theme_default(), terminal = theme_base(THEME_TERMINAL);
        ThemeBase base = THEME_TERMINAL;
        CHECK(color_is_rgb(one.text.fg) && color_is_rgb(one.text.bg));
        CHECK(one.line_number.bg == one.text.bg && one.message.bg == one.text.bg);
        CHECK(one.selection.bg != one.text.bg && one.cursor.bg != one.text.bg);
        CHECK(one.status.bg != one.text.bg && one.status_mode.bg != one.status.bg);
        CHECK(color_is_rgb(one.syntax[SCOPE_KEYWORD].fg) && one.syntax[SCOPE_COMMENT].attrs == ATTR_ITALIC);
        CHECK(one.syntax[SCOPE_VARIABLE].fg == COLOR_DEFAULT); // the text's own colour
        // What tells things apart on screen is told apart.
        CHECK(!style_eq(one.cursor, one.cursor_secondary) && !style_eq(one.cursor, one.selection));
        CHECK(!style_eq(one.text, one.selection) && !style_eq(one.line_number, one.line_number_current));
        CHECK(one.syntax[SCOPE_COMMENT].fg != one.text.fg && one.syntax[SCOPE_STRING].fg != one.text.fg);
        CHECK(one.syntax[SCOPE_COMMENT].fg != one.selection.bg); // a selected comment can be read
        CHECK(terminal.text.fg == COLOR_DEFAULT && terminal.text.bg == COLOR_DEFAULT);
        CHECK(!color_is_rgb(terminal.syntax[SCOPE_KEYWORD].fg));
        CHECK(theme_base_from_name(S("one-dark"), &base) && base == THEME_ONE_DARK);
        CHECK(theme_base_from_name(S("terminal"), &base) && base == THEME_TERMINAL);
        CHECK(!theme_base_from_name(S("One-Dark"), &base) && base == THEME_ONE_DARK);
        CHECK(!theme_base_from_name(S(""), &base));
        // The unfinished default, finished, is the default.
        terminal = theme_base(THEME_ONE_DARK);
        CHECK(terminal.line_number.bg == COLOR_DEFAULT);
        theme_finish(&terminal);
        CHECK(memcmp(&terminal, &one, sizeof one) == 0);
    }
}
