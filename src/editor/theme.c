#include "editor/theme.h"

#include "core/number.h"
#include "core/str.h"
#include "syntax/scope.h"

// A name of source text and its style, as the built-in themes list them.
typedef struct ThemeRow {
    const char *name;
    Style style;
} ThemeRow;

// Lays the rows over `t`. The built-in themes' names all fit.
static void set_rows(Theme *t, const ThemeRow *rows, usize count) {
    usize i;
    for (i = 0; i < count; i++) {
        ThemeKey key = theme_set(t, str_from_cstr(rows[i].name), rows[i].style);
        ASSERT(key == THEME_KEY_SET);
    }
}

// The terminal's own sixteen colours and a few attributes.
static Theme terminal_theme(void) {
    // Source text. Kinds not named here (variables, operators, punctuation)
    // are left as plain text: colour is for what stands apart.
    const ThemeRow rows[] = {
        {"comment", {color_indexed(8), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"keyword", {color_indexed(5), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"string", {color_indexed(2), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"string.special", {color_indexed(6), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"escape", {color_indexed(6), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"number", {color_indexed(3), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"constant", {color_indexed(3), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"constant.builtin", {color_indexed(3), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"type", {color_indexed(6), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"type.builtin", {color_indexed(6), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"constructor", {color_indexed(6), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"function", {color_indexed(4), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"function.builtin", {color_indexed(4), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"function.special", {color_indexed(4), COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"attribute", {color_indexed(5), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"tag", {color_indexed(4), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"label", {color_indexed(5), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"module", {color_indexed(6), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"variable.builtin", {color_indexed(1), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"markup.heading", {color_indexed(4), COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"markup.strong", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"markup.italic", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT}},
        {"markup.strikethrough", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_STRIKE, COLOR_DEFAULT}},
        {"markup.underline", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE, COLOR_DEFAULT}},
        {"markup.raw", {color_indexed(2), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"markup.link", {color_indexed(6), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"markup.link.url", {color_indexed(6), COLOR_DEFAULT, ATTR_UNDERLINE, COLOR_DEFAULT}},
        {"markup.quote", {color_indexed(8), COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT}},
        {"markup.list", {color_indexed(5), COLOR_DEFAULT, 0, COLOR_DEFAULT}},
    };
    const Color severity[DIAGNOSTIC_SEVERITY_COUNT] = {color_indexed(9), color_indexed(11),
                                                       color_indexed(12), color_indexed(14)};
    Theme t = {0};
    int i;
    t.text = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.selection = (Style){COLOR_DEFAULT, color_indexed(8), 0, COLOR_DEFAULT};
    t.cursor = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE, COLOR_DEFAULT};
    t.cursor_secondary = (Style){COLOR_DEFAULT, color_indexed(8), ATTR_REVERSE, COLOR_DEFAULT};
    t.line_number = (Style){color_indexed(8), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.line_number_current = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    t.past_end = (Style){color_indexed(8), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.overflow = (Style){color_indexed(8), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.control = (Style){color_indexed(6), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.whitespace = (Style){color_indexed(8), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.indent_guide = (Style){color_indexed(8), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.jump_label = (Style){color_indexed(0), color_indexed(13), ATTR_BOLD, COLOR_DEFAULT};
    t.jump_backdrop = (Style){color_indexed(8), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.inlay_hint = (Style){color_indexed(8), COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT};
    t.status = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE, COLOR_DEFAULT};
    t.status_mode = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE | ATTR_BOLD, COLOR_DEFAULT};
    t.status_insert = t.status_mode;
    t.status_select = t.status_mode;
    t.cursor_select = t.cursor;
    t.message = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.message_warning = (Style){color_indexed(11), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.message_error = (Style){color_indexed(9), COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    t.picker_border = (Style){color_indexed(8), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.picker_selected = (Style){COLOR_DEFAULT, color_indexed(8), 0, COLOR_DEFAULT};
    t.picker_match = (Style){color_indexed(11), COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    t.info = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.info_key = (Style){color_indexed(11), COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    t.popup = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.popup_border = (Style){color_indexed(8), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.popup_active =
        (Style){color_indexed(11), COLOR_DEFAULT, ATTR_BOLD | ATTR_UNDERLINE, COLOR_DEFAULT};
    t.menu = (Style){COLOR_DEFAULT, color_indexed(8), 0, COLOR_DEFAULT};
    t.menu_selected = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE, COLOR_DEFAULT};
    for (i = 0; i < DIAGNOSTIC_SEVERITY_COUNT; i++) {
        t.diagnostic[i] = (Style){severity[i], COLOR_DEFAULT, 0, COLOR_DEFAULT};
        t.diagnostic_text[i].underline = severity[i];
    }
    t.diff[DIFF_MARK_ADDED] = (Style){color_indexed(2), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.diff[DIFF_MARK_CHANGED] = (Style){color_indexed(3), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.diff[DIFF_MARK_REMOVED] = (Style){color_indexed(1), COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.cursorline = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE, COLOR_DEFAULT};
    t.cursorcolumn = (Style){COLOR_DEFAULT, color_indexed(8), 0, COLOR_DEFAULT};
    t.ruler = (Style){COLOR_DEFAULT, color_indexed(8), 0, COLOR_DEFAULT};
    t.cursor_match =
        (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_BOLD | ATTR_UNDERLINE, COLOR_DEFAULT};
    t.search_match = (Style){color_indexed(0), color_indexed(3), 0, COLOR_DEFAULT};
    set_rows(&t, rows, ARRAY_COUNT(rows));
    return t;
}

// The dark colours of "One": those of vim-one (github.com/rakr/vim-one,
// MIT, see third_party/vim-one), which follow Atom's One Dark. The colour
// values are that scheme's; which of them goes on what is decided here,
// after it where there is something to go by.
#define ONE_FG color_rgb(0xab, 0xb2, 0xbf)
#define ONE_BG color_rgb(0x28, 0x2c, 0x34)
#define ONE_MONO_2 color_rgb(0x82, 0x89, 0x97)
#define ONE_MONO_3 color_rgb(0x5c, 0x63, 0x70)
#define ONE_MONO_4 color_rgb(0x4b, 0x52, 0x63)
#define ONE_GUTTER color_rgb(0x63, 0x6d, 0x83)
#define ONE_CURSOR_LINE color_rgb(0x2c, 0x32, 0x3c)
#define ONE_VISUAL color_rgb(0x4a, 0x55, 0x6b)
#define ONE_SEARCH color_rgb(0x47, 0x40, 0x30)
#define ONE_ACCENT color_rgb(0x52, 0x8b, 0xff)
#define ONE_CYAN color_rgb(0x56, 0xb6, 0xc2)
#define ONE_BLUE color_rgb(0x61, 0xaf, 0xef)
#define ONE_PURPLE color_rgb(0xc6, 0x78, 0xdd)
#define ONE_GREEN color_rgb(0x98, 0xc3, 0x79)
#define ONE_RED color_rgb(0xe0, 0x6c, 0x75)
#define ONE_ORANGE color_rgb(0xd1, 0x9a, 0x66)
#define ONE_YELLOW color_rgb(0xe5, 0xc0, 0x7b)

static Theme one_dark_theme(void) {
    // Variables, parameters and punctuation are left in the text's colour.
    const ThemeRow rows[] = {
        {"comment", {ONE_MONO_3, COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT}},
        {"keyword", {ONE_PURPLE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"label", {ONE_PURPLE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"string", {ONE_GREEN, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"string.special", {ONE_CYAN, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"escape", {ONE_CYAN, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"number", {ONE_ORANGE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"constant", {ONE_ORANGE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"constant.builtin", {ONE_ORANGE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"attribute", {ONE_ORANGE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"type", {ONE_YELLOW, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"type.builtin", {ONE_YELLOW, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"constructor", {ONE_YELLOW, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"module", {ONE_YELLOW, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"function", {ONE_BLUE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"function.builtin", {ONE_CYAN, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"function.special", {ONE_BLUE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"property", {ONE_RED, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"tag", {ONE_RED, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"variable.builtin", {ONE_RED, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"markup.heading", {ONE_RED, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"markup.strong", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"markup.italic", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT}},
        {"markup.strikethrough", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_STRIKE, COLOR_DEFAULT}},
        {"markup.underline", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE, COLOR_DEFAULT}},
        {"markup.raw", {ONE_GREEN, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"markup.link", {ONE_BLUE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"markup.link.url", {ONE_BLUE, COLOR_DEFAULT, ATTR_UNDERLINE, COLOR_DEFAULT}},
        {"markup.quote", {ONE_MONO_3, COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT}},
        {"markup.list", {ONE_PURPLE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"operator", {ONE_ACCENT, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
    };
    const Color severity[DIAGNOSTIC_SEVERITY_COUNT] = {ONE_RED, ONE_YELLOW, ONE_BLUE, ONE_CYAN};
    Theme t = {0};
    int i;
    t.text = (Style){ONE_FG, ONE_BG, 0, COLOR_DEFAULT};
    t.selection = (Style){COLOR_DEFAULT, ONE_VISUAL, 0, COLOR_DEFAULT};
    t.cursor = (Style){ONE_BG, ONE_ACCENT, 0, COLOR_DEFAULT};
    t.cursor_secondary = (Style){ONE_BG, ONE_MONO_2, 0, COLOR_DEFAULT};
    t.line_number = (Style){ONE_GUTTER, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.line_number_current = (Style){ONE_FG, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.past_end = (Style){ONE_MONO_4, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.overflow = (Style){ONE_MONO_3, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.control = (Style){ONE_CYAN, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.whitespace = (Style){ONE_MONO_4, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.indent_guide = (Style){ONE_MONO_4, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.jump_label = (Style){ONE_BG, ONE_RED, ATTR_BOLD, COLOR_DEFAULT};
    t.jump_backdrop = (Style){ONE_MONO_3, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.inlay_hint = (Style){ONE_MONO_3, COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT};
    t.status = (Style){ONE_FG, ONE_CURSOR_LINE, 0, COLOR_DEFAULT};
    t.status_mode = (Style){ONE_BG, ONE_GREEN, ATTR_BOLD, COLOR_DEFAULT};
    t.status_insert = (Style){ONE_BG, ONE_BLUE, ATTR_BOLD, COLOR_DEFAULT};
    t.status_select = (Style){ONE_BG, ONE_PURPLE, ATTR_BOLD, COLOR_DEFAULT};
    t.cursor_select = t.cursor;
    t.message = (Style){ONE_FG, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.message_warning = (Style){ONE_YELLOW, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.message_error = (Style){ONE_RED, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.picker_border = (Style){ONE_MONO_3, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.picker_selected = (Style){COLOR_DEFAULT, ONE_VISUAL, 0, COLOR_DEFAULT};
    t.picker_match = (Style){ONE_YELLOW, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    t.info = (Style){ONE_FG, ONE_CURSOR_LINE, 0, COLOR_DEFAULT};
    t.info_key = (Style){ONE_YELLOW, ONE_CURSOR_LINE, 0, COLOR_DEFAULT};
    t.popup = (Style){ONE_FG, ONE_CURSOR_LINE, 0, COLOR_DEFAULT};
    t.popup_border = (Style){ONE_MONO_3, ONE_CURSOR_LINE, 0, COLOR_DEFAULT};
    t.popup_active =
        (Style){ONE_YELLOW, ONE_CURSOR_LINE, ATTR_BOLD | ATTR_UNDERLINE, COLOR_DEFAULT};
    t.menu = (Style){ONE_FG, ONE_CURSOR_LINE, 0, COLOR_DEFAULT};
    t.menu_selected = (Style){ONE_FG, ONE_VISUAL, 0, COLOR_DEFAULT};
    for (i = 0; i < DIAGNOSTIC_SEVERITY_COUNT; i++) {
        t.diagnostic[i] = (Style){severity[i], COLOR_DEFAULT, 0, COLOR_DEFAULT};
        t.diagnostic_text[i].underline = severity[i];
    }
    t.diff[DIFF_MARK_ADDED] = (Style){ONE_GREEN, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.diff[DIFF_MARK_CHANGED] = (Style){ONE_ORANGE, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.diff[DIFF_MARK_REMOVED] = (Style){ONE_RED, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.cursorline = (Style){COLOR_DEFAULT, ONE_CURSOR_LINE, 0, COLOR_DEFAULT};
    t.cursorcolumn = (Style){COLOR_DEFAULT, ONE_CURSOR_LINE, 0, COLOR_DEFAULT};
    t.ruler = (Style){COLOR_DEFAULT, ONE_CURSOR_LINE, 0, COLOR_DEFAULT};
    t.cursor_match = (Style){COLOR_DEFAULT, ONE_MONO_4, ATTR_BOLD, COLOR_DEFAULT};
    t.search_match = (Style){COLOR_DEFAULT, ONE_SEARCH, 0, COLOR_DEFAULT};
    set_rows(&t, rows, ARRAY_COUNT(rows));
    return t;
}

// Dark text on a warm white: this project's own colours, each dark enough
// to read on the background and the panels.
#define PAPER_BG color_rgb(0xf7, 0xf5, 0xf0)
#define PAPER_FG color_rgb(0x2f, 0x32, 0x37)
#define PAPER_PANEL color_rgb(0xeb, 0xe7, 0xde)
#define PAPER_BAR color_rgb(0xdf, 0xda, 0xce)
#define PAPER_SELECTION color_rgb(0xc4, 0xd1, 0xe8)
#define PAPER_RULE color_rgb(0xd6, 0xd1, 0xc5)
#define PAPER_FAINT color_rgb(0x9a, 0x96, 0x8b)
#define PAPER_COMMENT color_rgb(0x84, 0x7f, 0x71)
#define PAPER_SLATE color_rgb(0x5b, 0x62, 0x70)
#define PAPER_RED color_rgb(0xc2, 0x3b, 0x32)
#define PAPER_BROWN color_rgb(0x8c, 0x4a, 0x2f)
#define PAPER_ORANGE color_rgb(0xa8, 0x5a, 0x12)
#define PAPER_OCHRE color_rgb(0x95, 0x6c, 0x00)
#define PAPER_HIGHLIGHT color_rgb(0xf0, 0xe0, 0xa0)
#define PAPER_GREEN color_rgb(0x3f, 0x7d, 0x2c)
#define PAPER_TEAL color_rgb(0x17, 0x76, 0x7d)
#define PAPER_BLUE color_rgb(0x2b, 0x5c, 0xb8)
#define PAPER_PLUM color_rgb(0x9a, 0x35, 0x77)

static Theme paper_theme(void) {
    const ThemeRow rows[] = {
        {"comment", {PAPER_COMMENT, COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT}},
        {"keyword", {PAPER_PLUM, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"label", {PAPER_PLUM, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"string", {PAPER_GREEN, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"string.special", {PAPER_TEAL, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"escape", {PAPER_TEAL, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"number", {PAPER_ORANGE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"constant", {PAPER_ORANGE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"constant.builtin", {PAPER_ORANGE, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"attribute", {PAPER_ORANGE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"type", {PAPER_TEAL, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"type.builtin", {PAPER_TEAL, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"constructor", {PAPER_TEAL, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"module", {PAPER_TEAL, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"function", {PAPER_BLUE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"function.builtin", {PAPER_BLUE, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"function.special", {PAPER_PLUM, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"property", {PAPER_BROWN, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"tag", {PAPER_RED, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"variable.builtin", {PAPER_RED, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"markup.heading", {PAPER_BLUE, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"markup.strong", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT}},
        {"markup.italic", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT}},
        {"markup.strikethrough", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_STRIKE, COLOR_DEFAULT}},
        {"markup.underline", {COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE, COLOR_DEFAULT}},
        {"markup.raw", {PAPER_GREEN, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"markup.link", {PAPER_TEAL, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"markup.link.url", {PAPER_TEAL, COLOR_DEFAULT, ATTR_UNDERLINE, COLOR_DEFAULT}},
        {"markup.quote", {PAPER_COMMENT, COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT}},
        {"markup.list", {PAPER_PLUM, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"operator", {PAPER_SLATE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
        {"punctuation", {PAPER_SLATE, COLOR_DEFAULT, 0, COLOR_DEFAULT}},
    };
    const Color severity[DIAGNOSTIC_SEVERITY_COUNT] = {PAPER_RED, PAPER_OCHRE, PAPER_BLUE,
                                                       PAPER_TEAL};
    Theme t = {0};
    int i;
    t.text = (Style){PAPER_FG, PAPER_BG, 0, COLOR_DEFAULT};
    t.selection = (Style){COLOR_DEFAULT, PAPER_SELECTION, 0, COLOR_DEFAULT};
    t.cursor = (Style){PAPER_BG, PAPER_BLUE, 0, COLOR_DEFAULT};
    t.cursor_secondary = (Style){PAPER_BG, PAPER_FAINT, 0, COLOR_DEFAULT};
    t.line_number = (Style){PAPER_FAINT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.line_number_current = (Style){PAPER_FG, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    t.past_end = (Style){PAPER_RULE, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.overflow = (Style){PAPER_FAINT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.control = (Style){PAPER_TEAL, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.whitespace = (Style){PAPER_RULE, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.indent_guide = (Style){PAPER_RULE, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.jump_label = (Style){PAPER_BG, PAPER_RED, ATTR_BOLD, COLOR_DEFAULT};
    t.jump_backdrop = (Style){PAPER_COMMENT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.inlay_hint = (Style){PAPER_FAINT, COLOR_DEFAULT, ATTR_ITALIC, COLOR_DEFAULT};
    t.status = (Style){PAPER_FG, PAPER_BAR, 0, COLOR_DEFAULT};
    t.status_mode = (Style){PAPER_BG, PAPER_GREEN, ATTR_BOLD, COLOR_DEFAULT};
    t.status_insert = (Style){PAPER_BG, PAPER_BLUE, ATTR_BOLD, COLOR_DEFAULT};
    t.status_select = (Style){PAPER_BG, PAPER_PLUM, ATTR_BOLD, COLOR_DEFAULT};
    t.cursor_select = (Style){PAPER_BG, PAPER_PLUM, 0, COLOR_DEFAULT};
    t.message = (Style){PAPER_FG, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.message_warning = (Style){PAPER_OCHRE, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.message_error = (Style){PAPER_RED, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    t.picker_border = (Style){PAPER_FAINT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.picker_selected = (Style){COLOR_DEFAULT, PAPER_SELECTION, 0, COLOR_DEFAULT};
    t.picker_match = (Style){PAPER_ORANGE, COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
    t.info = (Style){PAPER_FG, PAPER_PANEL, 0, COLOR_DEFAULT};
    t.info_key = (Style){PAPER_PLUM, PAPER_PANEL, ATTR_BOLD, COLOR_DEFAULT};
    t.popup = (Style){PAPER_FG, PAPER_PANEL, 0, COLOR_DEFAULT};
    t.popup_border = (Style){PAPER_FAINT, PAPER_PANEL, 0, COLOR_DEFAULT};
    t.popup_active = (Style){PAPER_ORANGE, PAPER_PANEL, ATTR_BOLD | ATTR_UNDERLINE, COLOR_DEFAULT};
    t.menu = (Style){PAPER_FG, PAPER_PANEL, 0, COLOR_DEFAULT};
    t.menu_selected = (Style){PAPER_FG, PAPER_SELECTION, 0, COLOR_DEFAULT};
    for (i = 0; i < DIAGNOSTIC_SEVERITY_COUNT; i++) {
        t.diagnostic[i] = (Style){severity[i], COLOR_DEFAULT, 0, COLOR_DEFAULT};
        t.diagnostic_text[i].underline = severity[i];
    }
    t.diff[DIFF_MARK_ADDED] = (Style){PAPER_GREEN, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.diff[DIFF_MARK_CHANGED] = (Style){PAPER_ORANGE, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.diff[DIFF_MARK_REMOVED] = (Style){PAPER_RED, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    t.cursorline = (Style){COLOR_DEFAULT, PAPER_PANEL, 0, COLOR_DEFAULT};
    t.cursorcolumn = (Style){COLOR_DEFAULT, PAPER_PANEL, 0, COLOR_DEFAULT};
    t.ruler = (Style){COLOR_DEFAULT, PAPER_PANEL, 0, COLOR_DEFAULT};
    t.cursor_match = (Style){COLOR_DEFAULT, PAPER_RULE, ATTR_BOLD, COLOR_DEFAULT};
    t.search_match = (Style){COLOR_DEFAULT, PAPER_HIGHLIGHT, 0, COLOR_DEFAULT};
    set_rows(&t, rows, ARRAY_COUNT(rows));
    return t;
}

static const char *const BASE_NAMES[THEME_BASE_COUNT] = {"one-dark", "terminal", "paper"};

// The text a diagnostic is about keeps its colour in every theme: a curly
// underline in the severity's colour says that something is said of it,
// dotted for what is only information or a hint. A terminal that cannot
// draw those draws a plain line. The buffer line looks like the status line.
Theme theme_base(ThemeBase base) {
    Theme t = base == THEME_TERMINAL ? terminal_theme()
              : base == THEME_PAPER  ? paper_theme()
                                     : one_dark_theme();
    t.diagnostic_text[DIAGNOSTIC_ERROR].attrs = ATTR_UNDERCURL;
    t.diagnostic_text[DIAGNOSTIC_WARNING].attrs = ATTR_UNDERCURL;
    t.diagnostic_text[DIAGNOSTIC_INFO].attrs = ATTR_UNDERDOTTED;
    t.diagnostic_text[DIAGNOSTIC_HINT].attrs = ATTR_UNDERDOTTED;
    t.diagnostic_unnecessary = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_DIM, COLOR_DEFAULT};
    t.diagnostic_deprecated = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_STRIKE, COLOR_DEFAULT};
    t.bufferline = t.status;
    t.bufferline_active = t.status_mode;
    return t;
}

bool theme_base_from_name(Str name, ThemeBase *out) {
    int i;
    *out = THEME_ONE_DARK;
    for (i = 0; i < THEME_BASE_COUNT; i++) {
        if (!str_eq(name, str_from_cstr(BASE_NAMES[i]))) continue;
        *out = (ThemeBase)i;
        return true;
    }
    return false;
}

const char *theme_base_name(ThemeBase base) {
    return BASE_NAMES[base];
}

Theme theme_default(void) {
    Theme t = theme_base(THEME_ONE_DARK);
    theme_finish(&t);
    return t;
}

// --- Names ---------------------------------------------------------------------

// A name of the interface, and the offsets in Theme of the styles it stands
// for. A general name stands for two.
typedef struct UiKey {
    const char *name;
    usize first;
    usize second; // 0 if it stands for one only: the text is never a second
} UiKey;

// The names that also set what a mode makes of the same thing: the cursor
// and the mode's name in the status line are, by default, the same in all.
// `insert` is 0 for what has no insert-mode style (the cursor).
typedef struct UiModes {
    const char *name;
    usize insert;
    usize select;
} UiModes;

static const UiModes UI_MODES[] = {
    {"ui.cursor", 0, offsetof(Theme, cursor_select)},
    {"ui.cursor.primary", 0, offsetof(Theme, cursor_select)},
    {"ui.statusline", offsetof(Theme, status_insert), offsetof(Theme, status_select)},
    {"ui.statusline.mode", offsetof(Theme, status_insert), offsetof(Theme, status_select)},
};

// The styles of Theme from `text` up to `diagnostic_text` lie in one run, which
// is what theme_finish gives the background to.
#define THEME_FINISH_END offsetof(Theme, diagnostic_text)
_Static_assert(offsetof(Theme, text) == 0 &&
                   THEME_FINISH_END ==
                       (28 + DIFF_MARK_COUNT + DIAGNOSTIC_SEVERITY_COUNT) * sizeof(Style),
               "theme_finish walks the styles from text to diagnostic as one run");

// A general name before the particular ones it covers.
static const UiKey UI_KEYS[] = {
    {"ui.text", offsetof(Theme, text), 0},
    {"ui.background", offsetof(Theme, text), 0},
    {"ui.selection", offsetof(Theme, selection), 0},
    {"ui.cursor", offsetof(Theme, cursor_secondary), offsetof(Theme, cursor)},
    {"ui.cursor.primary", offsetof(Theme, cursor), 0},
    {"ui.cursor.normal", offsetof(Theme, cursor), 0},
    {"ui.cursor.select", offsetof(Theme, cursor_select), 0},
    {"ui.linenr", offsetof(Theme, line_number), offsetof(Theme, line_number_current)},
    {"ui.linenr.selected", offsetof(Theme, line_number_current), 0},
    {"ui.past-end", offsetof(Theme, past_end), 0},
    {"ui.virtual.overflow", offsetof(Theme, overflow), 0},
    {"ui.virtual.control", offsetof(Theme, control), 0},
    {"ui.virtual.whitespace", offsetof(Theme, whitespace), 0},
    {"ui.virtual.indent-guide", offsetof(Theme, indent_guide), 0},
    {"ui.virtual.jump-label", offsetof(Theme, jump_label), 0},
    {"ui.virtual.jump-backdrop", offsetof(Theme, jump_backdrop), 0},
    {"ui.virtual.inlay-hint", offsetof(Theme, inlay_hint), 0},
    {"ui.virtual.inlay-hint.type", offsetof(Theme, inlay_hint_type), 0},
    {"ui.virtual.inlay-hint.parameter", offsetof(Theme, inlay_hint_parameter), 0},
    {"ui.virtual.diagnostic.error", offsetof(Theme, inline_diagnostic[DIAGNOSTIC_ERROR]), 0},
    {"ui.virtual.diagnostic.warning", offsetof(Theme, inline_diagnostic[DIAGNOSTIC_WARNING]), 0},
    {"ui.virtual.diagnostic.info", offsetof(Theme, inline_diagnostic[DIAGNOSTIC_INFO]), 0},
    {"ui.virtual.diagnostic.hint", offsetof(Theme, inline_diagnostic[DIAGNOSTIC_HINT]), 0},
    {"ui.statusline", offsetof(Theme, status), offsetof(Theme, status_mode)},
    {"ui.statusline.mode", offsetof(Theme, status_mode), 0},
    {"ui.statusline.normal", offsetof(Theme, status_mode), 0},
    {"ui.statusline.insert", offsetof(Theme, status_insert), 0},
    {"ui.statusline.select", offsetof(Theme, status_select), 0},
    {"ui.message", offsetof(Theme, message), 0},
    {"ui.message.warning", offsetof(Theme, message_warning), 0},
    {"ui.message.error", offsetof(Theme, message_error), 0},
    {"ui.picker.border", offsetof(Theme, picker_border), 0},
    {"ui.picker.selected", offsetof(Theme, picker_selected), 0},
    {"ui.picker.match", offsetof(Theme, picker_match), 0},
    {"ui.popup.info", offsetof(Theme, info), offsetof(Theme, info_key)},
    {"ui.popup.info.key", offsetof(Theme, info_key), 0},
    {"ui.popup", offsetof(Theme, popup), offsetof(Theme, popup_border)},
    {"ui.popup.border", offsetof(Theme, popup_border), 0},
    {"ui.popup.active", offsetof(Theme, popup_active), 0},
    {"ui.menu", offsetof(Theme, menu), 0},
    {"ui.menu.selected", offsetof(Theme, menu_selected), 0},
    {"ui.bufferline", offsetof(Theme, bufferline), offsetof(Theme, bufferline_active)},
    {"ui.bufferline.active", offsetof(Theme, bufferline_active), 0},
    {"error", offsetof(Theme, diagnostic[DIAGNOSTIC_ERROR]), 0},
    {"warning", offsetof(Theme, diagnostic[DIAGNOSTIC_WARNING]), 0},
    {"info", offsetof(Theme, diagnostic[DIAGNOSTIC_INFO]), 0},
    {"hint", offsetof(Theme, diagnostic[DIAGNOSTIC_HINT]), 0},
    {"diff.plus", offsetof(Theme, diff[DIFF_MARK_ADDED]), 0},
    {"diff.delta", offsetof(Theme, diff[DIFF_MARK_CHANGED]), 0},
    {"diff.minus", offsetof(Theme, diff[DIFF_MARK_REMOVED]), 0},
    {"diagnostic.error", offsetof(Theme, diagnostic_text[DIAGNOSTIC_ERROR]), 0},
    {"diagnostic.warning", offsetof(Theme, diagnostic_text[DIAGNOSTIC_WARNING]), 0},
    {"diagnostic.info", offsetof(Theme, diagnostic_text[DIAGNOSTIC_INFO]), 0},
    {"diagnostic.hint", offsetof(Theme, diagnostic_text[DIAGNOSTIC_HINT]), 0},
    {"diagnostic.unnecessary", offsetof(Theme, diagnostic_unnecessary), 0},
    {"diagnostic.deprecated", offsetof(Theme, diagnostic_deprecated), 0},
    {"ui.cursorline", offsetof(Theme, cursorline), 0},
    {"ui.cursorcolumn", offsetof(Theme, cursorcolumn), 0},
    {"ui.virtual.ruler", offsetof(Theme, ruler), 0},
    {"ui.cursor.match", offsetof(Theme, cursor_match), 0},
    {"ui.search.match", offsetof(Theme, search_match), 0},
};

// The entry of the theme's styles of source text that goes by exactly
// `name`; 0 if there is none.
static i32 scope_find(const Theme *t, Str name) {
    i32 i;
    for (i = 1; i < t->scope_count; i++) {
        const ThemeScope *s = &t->scopes[i];
        if (str_eq(name, (Str){(const u8 *)t->scope_text + s->at, s->len})) return i;
    }
    return 0;
}

ThemeKey theme_set(Theme *t, Str key, Style style) {
    static const char *const INTERFACE[] = {"ui", "diagnostic", "diff"};
    usize i, k;
    isize at;
    Scope known;
    i32 found;

    if (str_eq(key, S("ui.background"))) {
        t->text.bg = style.bg;
        return THEME_KEY_SET;
    }
    if (str_eq(key, S("ui.text"))) {
        t->text.fg = style.fg;
        t->text.attrs = style.attrs;
        t->text.underline = style.underline;
        if (style.bg != COLOR_DEFAULT) t->text.bg = style.bg;
        return THEME_KEY_SET;
    }
    for (i = 0; i < ARRAY_COUNT(UI_KEYS); i++) {
        if (!str_eq(key, str_from_cstr(UI_KEYS[i].name))) continue;
        memcpy((u8 *)t + UI_KEYS[i].first, &style, sizeof style);
        if (UI_KEYS[i].second != 0) memcpy((u8 *)t + UI_KEYS[i].second, &style, sizeof style);
        for (k = 0; k < ARRAY_COUNT(UI_MODES); k++) {
            if (!str_eq(key, str_from_cstr(UI_MODES[k].name))) continue;
            if (UI_MODES[k].insert != 0) memcpy((u8 *)t + UI_MODES[k].insert, &style, sizeof style);
            memcpy((u8 *)t + UI_MODES[k].select, &style, sizeof style);
        }
        if (UI_KEYS[i].first == offsetof(Theme, bufferline)) t->bufferline_given |= 3;
        if (UI_KEYS[i].first == offsetof(Theme, bufferline_active)) t->bufferline_given |= 2;
        if (UI_KEYS[i].first == offsetof(Theme, jump_backdrop)) t->bufferline_given |= 4;
        return THEME_KEY_SET;
    }

    // Otherwise a name of source text: dotted parts of letters, digits, "_"
    // and "-", the first not one of the interface's.
    for (at = 0; at < key.len; at++) {
        u8 c = key.ptr[at];
        bool part = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-';
        bool empty = c == '.' && (at == 0 || at + 1 == key.len || key.ptr[at - 1] == '.');
        if (!part && (c != '.' || empty)) return THEME_KEY_UNKNOWN;
    }
    for (i = 0; i < ARRAY_COUNT(INTERFACE); i++) {
        Str first = str_from_cstr(INTERFACE[i]);
        if (str_starts_with(key, first) && (key.len == first.len || key.ptr[first.len] == '.')) {
            return THEME_KEY_UNKNOWN;
        }
    }
    if (key.len == 0) return THEME_KEY_UNKNOWN;
    known = scope_from_exact_name(key);
    if (known != SCOPE_NONE) key = str_from_cstr(scope_name(known));
    found = scope_find(t, key);
    if (found == 0) {
        if (t->scope_count == 0) t->scope_count = 1; // entry 0 is plain text
        if (t->scope_count == THEME_SCOPES_MAX ||
            key.len > (isize)THEME_SCOPE_TEXT_MAX - t->scope_text_len) {
            return THEME_KEY_FULL;
        }
        found = t->scope_count++;
        memcpy(t->scope_text + t->scope_text_len, key.ptr, (usize)key.len);
        t->scopes[found].at = (u16)t->scope_text_len;
        t->scopes[found].len = (u16)key.len;
        t->scope_text_len += (i32)key.len;
    }
    t->scopes[found].style = style;
    return THEME_KEY_SET;
}

void theme_finish(Theme *t) {
    usize at;
    if (!(t->bufferline_given & 1)) t->bufferline = t->status;
    if (!(t->bufferline_given & 2)) t->bufferline_active = t->status_mode;
    if (!(t->bufferline_given & 4)) {
        u8 c = theme_scope_for(t, S("comment"));
        if (c != 0 && t->scopes[c].style.fg != COLOR_DEFAULT) {
            t->jump_backdrop = (Style){t->scopes[c].style.fg, COLOR_DEFAULT, 0, COLOR_DEFAULT};
        }
    }
    if (t->text.bg == COLOR_DEFAULT) return;
    for (at = 0; at < THEME_FINISH_END; at += sizeof(Style)) {
        Style style;
        memcpy(&style, (u8 *)t + at, sizeof style);
        if (style.bg != COLOR_DEFAULT) continue;
        style.bg = t->text.bg;
        memcpy((u8 *)t + at, &style, sizeof style);
    }
}

u8 theme_scope_for(const Theme *t, Str name) {
    while (name.len > 0) {
        Scope known = scope_from_exact_name(name);
        i32 found = scope_find(t, name);
        if (found == 0 && known != SCOPE_NONE) {
            found = scope_find(t, str_from_cstr(scope_name(known)));
        }
        if (found != 0) return (u8)found;
        while (name.len > 0 && name.ptr[name.len - 1] != '.') name.len--;
        if (name.len > 0) name.len--; // and the dot
    }
    return 0;
}

bool theme_style(const Theme *t, Str key, Style *out) {
    u8 scope;
    usize i;
    for (i = 0; i < ARRAY_COUNT(UI_KEYS); i++) {
        if (!str_eq(key, str_from_cstr(UI_KEYS[i].name))) continue;
        memcpy(out, (const u8 *)t + UI_KEYS[i].first, sizeof *out);
        return true;
    }
    scope = theme_scope_for(t, key);
    *out = t->scopes[scope].style;
    return scope != 0;
}

// --- Colours and attributes ------------------------------------------------------

typedef struct ColorName {
    const char *name;
    u8 index; // in the terminal's 16
} ColorName;

static const ColorName COLOR_NAMES[] = {
    {"black", 0},         {"red", 1},          {"green", 2},       {"yellow", 3},
    {"blue", 4},          {"magenta", 5},      {"cyan", 6},        {"light-gray", 7},
    {"gray", 8},          {"light-red", 9},    {"light-green", 10}, {"light-yellow", 11},
    {"light-blue", 12},   {"light-magenta", 13}, {"light-cyan", 14}, {"white", 15},
    {"grey", 8},          {"light-grey", 7},
};

bool theme_color_from_name(Str name, Color *out) {
    usize i;
    isize k;
    *out = COLOR_DEFAULT;
    if (str_eq(name, S("default"))) return true;
    for (i = 0; i < ARRAY_COUNT(COLOR_NAMES); i++) {
        const char *known = COLOR_NAMES[i].name;
        if (str_eq(name, str_from_cstr(known))) {
            *out = color_indexed(COLOR_NAMES[i].index);
            return true;
        }
    }
    if ((name.len == 7 || name.len == 4) && name.ptr[0] == '#') {
        int digits[6] = {0};
        isize count = name.len - 1;
        for (k = 0; k < count; k++) {
            digits[k] = str_hex_digit(name.ptr[k + 1]);
            if (digits[k] < 0) return false;
        }
        if (count == 3) {
            for (k = 2; k >= 0; k--) {
                digits[2 * k + 1] = digits[k];
                digits[2 * k] = digits[k];
            }
        }
        *out = color_rgb((u8)(digits[0] * 16 + digits[1]), (u8)(digits[2] * 16 + digits[3]),
                         (u8)(digits[4] * 16 + digits[5]));
        return true;
    }
    if (name.len >= 1 && name.len <= 3) {
        isize value;
        if (number_parse_count(name, &value) != CX_OK || value > 255) return false;
        *out = color_indexed((u8)value);
        return true;
    }
    return false;
}

typedef struct AttrName {
    const char *name;
    u32 attr;
} AttrName;

// The name of each attribute, in a list of its kind.
static bool attr_from_list(const AttrName *list, usize count, Str name, u32 *out) {
    usize i;
    *out = 0;
    for (i = 0; i < count; i++) {
        if (!str_eq(name, str_from_cstr(list[i].name))) continue;
        *out = list[i].attr;
        return true;
    }
    return false;
}

bool theme_attr_from_name(Str name, u32 *out) {
    static const AttrName MODIFIERS[] = {
        {"bold", ATTR_BOLD},           {"dim", ATTR_DIM},         {"italic", ATTR_ITALIC},
        {"underlined", ATTR_UNDERLINE}, {"reversed", ATTR_REVERSE}, {"crossed_out", ATTR_STRIKE},
    };
    return attr_from_list(MODIFIERS, ARRAY_COUNT(MODIFIERS), name, out);
}

bool theme_underline_from_name(Str name, u32 *out) {
    static const AttrName SHAPES[] = {
        {"line", ATTR_UNDERLINE},     {"curl", ATTR_UNDERCURL},     {"dotted", ATTR_UNDERDOTTED},
        {"dashed", ATTR_UNDERDASHED}, {"double", ATTR_UNDERDOUBLE},
    };
    return attr_from_list(SHAPES, ARRAY_COUNT(SHAPES), name, out);
}
