#include "editor/theme.h"

#include "core/str.h"

// The terminal's own sixteen colours and a few attributes.
static Theme terminal_theme(void) {
    Theme t = {0};
    t.text = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
    t.selection = (Style){COLOR_DEFAULT, color_indexed(8), 0};
    t.cursor = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE};
    t.cursor_secondary = (Style){COLOR_DEFAULT, color_indexed(8), ATTR_REVERSE};
    t.line_number = (Style){color_indexed(8), COLOR_DEFAULT, 0};
    t.line_number_current = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_BOLD};
    t.past_end = (Style){color_indexed(8), COLOR_DEFAULT, 0};
    t.overflow = (Style){color_indexed(8), COLOR_DEFAULT, 0};
    t.control = (Style){color_indexed(6), COLOR_DEFAULT, 0};
    t.whitespace = (Style){color_indexed(8), COLOR_DEFAULT, 0};
    t.indent_guide = (Style){color_indexed(8), COLOR_DEFAULT, 0};
    t.jump_label = (Style){color_indexed(0), color_indexed(11), ATTR_BOLD};
    t.status = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE};
    t.status_mode = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE | ATTR_BOLD};
    t.status_insert = t.status_mode;
    t.status_select = t.status_mode;
    t.cursor_select = t.cursor;
    t.message = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
    t.message_warning = (Style){color_indexed(11), COLOR_DEFAULT, 0};
    t.message_error = (Style){color_indexed(9), COLOR_DEFAULT, ATTR_BOLD};
    t.picker_border = (Style){color_indexed(8), COLOR_DEFAULT, 0};
    t.picker_selected = (Style){COLOR_DEFAULT, color_indexed(8), 0};
    t.picker_match = (Style){color_indexed(11), COLOR_DEFAULT, ATTR_BOLD};
    t.info = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
    t.info_key = (Style){color_indexed(11), COLOR_DEFAULT, ATTR_BOLD};
    t.popup = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
    t.popup_border = (Style){color_indexed(8), COLOR_DEFAULT, 0};
    t.popup_active = (Style){color_indexed(11), COLOR_DEFAULT, ATTR_BOLD | ATTR_UNDERLINE};
    t.menu = (Style){COLOR_DEFAULT, color_indexed(8), 0};
    t.menu_selected = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE};
    t.diagnostic[DIAGNOSTIC_ERROR] = (Style){color_indexed(9), COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_WARNING] = (Style){color_indexed(11), COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_INFO] = (Style){color_indexed(12), COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_HINT] = (Style){color_indexed(14), COLOR_DEFAULT, 0};
    t.cursorline = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};
    t.ruler = (Style){COLOR_DEFAULT, color_indexed(8), 0};
    t.cursor_match = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_BOLD | ATTR_UNDERLINE};
    t.search_match = (Style){color_indexed(0), color_indexed(11), 0};

    // Source text. Kinds not named here (variables, operators, punctuation)
    // are left as plain text: colour is for what stands apart.
    t.syntax[SCOPE_COMMENT] = (Style){color_indexed(8), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_KEYWORD] = (Style){color_indexed(5), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_STRING] = (Style){color_indexed(2), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_STRING_SPECIAL] = (Style){color_indexed(6), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_ESCAPE] = (Style){color_indexed(6), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_NUMBER] = (Style){color_indexed(3), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_CONSTANT] = (Style){color_indexed(3), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_CONSTANT_BUILTIN] = (Style){color_indexed(3), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_TYPE] = (Style){color_indexed(6), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_TYPE_BUILTIN] = (Style){color_indexed(6), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_CONSTRUCTOR] = (Style){color_indexed(6), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_FUNCTION] = (Style){color_indexed(4), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_FUNCTION_BUILTIN] = (Style){color_indexed(4), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_FUNCTION_SPECIAL] = (Style){color_indexed(4), COLOR_DEFAULT, ATTR_BOLD};
    t.syntax[SCOPE_ATTRIBUTE] = (Style){color_indexed(5), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_TAG] = (Style){color_indexed(4), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_LABEL] = (Style){color_indexed(5), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_MODULE] = (Style){color_indexed(6), COLOR_DEFAULT, 0};
    t.syntax[SCOPE_VARIABLE_BUILTIN] = (Style){color_indexed(1), COLOR_DEFAULT, 0};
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
#define ONE_VISUAL color_rgb(0x3e, 0x44, 0x52)
#define ONE_ACCENT color_rgb(0x52, 0x8b, 0xff)
#define ONE_CYAN color_rgb(0x56, 0xb6, 0xc2)
#define ONE_BLUE color_rgb(0x61, 0xaf, 0xef)
#define ONE_PURPLE color_rgb(0xc6, 0x78, 0xdd)
#define ONE_GREEN color_rgb(0x98, 0xc3, 0x79)
#define ONE_RED color_rgb(0xe0, 0x6c, 0x75)
#define ONE_ORANGE color_rgb(0xd1, 0x9a, 0x66)
#define ONE_YELLOW color_rgb(0xe5, 0xc0, 0x7b)

static Theme one_dark_theme(void) {
    Theme t = {0};
    t.text = (Style){ONE_FG, ONE_BG, 0};
    t.selection = (Style){COLOR_DEFAULT, ONE_VISUAL, 0};
    t.cursor = (Style){ONE_BG, ONE_ACCENT, 0};
    t.cursor_secondary = (Style){ONE_BG, ONE_MONO_2, 0};
    t.line_number = (Style){ONE_GUTTER, COLOR_DEFAULT, 0};
    t.line_number_current = (Style){ONE_FG, COLOR_DEFAULT, 0};
    t.past_end = (Style){ONE_MONO_4, COLOR_DEFAULT, 0};
    t.overflow = (Style){ONE_MONO_3, COLOR_DEFAULT, 0};
    t.control = (Style){ONE_CYAN, COLOR_DEFAULT, 0};
    t.whitespace = (Style){ONE_MONO_4, COLOR_DEFAULT, 0};
    t.indent_guide = (Style){ONE_MONO_4, COLOR_DEFAULT, 0};
    t.jump_label = (Style){ONE_BG, ONE_YELLOW, ATTR_BOLD};
    t.status = (Style){ONE_FG, ONE_CURSOR_LINE, 0};
    t.status_mode = (Style){ONE_BG, ONE_GREEN, ATTR_BOLD};
    t.status_insert = (Style){ONE_BG, ONE_BLUE, ATTR_BOLD};
    t.status_select = (Style){ONE_BG, ONE_PURPLE, ATTR_BOLD};
    t.cursor_select = t.cursor;
    t.message = (Style){ONE_FG, COLOR_DEFAULT, 0};
    t.message_warning = (Style){ONE_YELLOW, COLOR_DEFAULT, 0};
    t.message_error = (Style){ONE_RED, COLOR_DEFAULT, 0};
    t.picker_border = (Style){ONE_MONO_3, COLOR_DEFAULT, 0};
    t.picker_selected = (Style){COLOR_DEFAULT, ONE_VISUAL, 0};
    t.picker_match = (Style){ONE_YELLOW, COLOR_DEFAULT, ATTR_BOLD};
    t.info = (Style){ONE_FG, ONE_CURSOR_LINE, 0};
    t.info_key = (Style){ONE_YELLOW, ONE_CURSOR_LINE, 0};
    t.popup = (Style){ONE_FG, ONE_CURSOR_LINE, 0};
    t.popup_border = (Style){ONE_MONO_3, ONE_CURSOR_LINE, 0};
    t.popup_active = (Style){ONE_YELLOW, ONE_CURSOR_LINE, ATTR_BOLD | ATTR_UNDERLINE};
    t.menu = (Style){ONE_FG, ONE_CURSOR_LINE, 0};
    t.menu_selected = (Style){ONE_FG, ONE_VISUAL, 0};
    t.diagnostic[DIAGNOSTIC_ERROR] = (Style){ONE_RED, COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_WARNING] = (Style){ONE_YELLOW, COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_INFO] = (Style){ONE_BLUE, COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_HINT] = (Style){ONE_CYAN, COLOR_DEFAULT, 0};
    t.cursorline = (Style){COLOR_DEFAULT, ONE_CURSOR_LINE, 0};
    t.ruler = (Style){COLOR_DEFAULT, ONE_CURSOR_LINE, 0};
    t.cursor_match = (Style){COLOR_DEFAULT, ONE_MONO_4, ATTR_BOLD};
    t.search_match = (Style){ONE_BG, ONE_YELLOW, 0};

    // Variables, parameters and punctuation are left in the text's colour.
    t.syntax[SCOPE_COMMENT] = (Style){ONE_MONO_3, COLOR_DEFAULT, ATTR_ITALIC};
    t.syntax[SCOPE_KEYWORD] = (Style){ONE_PURPLE, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_LABEL] = (Style){ONE_PURPLE, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_STRING] = (Style){ONE_GREEN, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_STRING_SPECIAL] = (Style){ONE_CYAN, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_ESCAPE] = (Style){ONE_CYAN, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_NUMBER] = (Style){ONE_ORANGE, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_CONSTANT] = (Style){ONE_ORANGE, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_CONSTANT_BUILTIN] = (Style){ONE_ORANGE, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_ATTRIBUTE] = (Style){ONE_ORANGE, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_TYPE] = (Style){ONE_YELLOW, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_TYPE_BUILTIN] = (Style){ONE_YELLOW, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_CONSTRUCTOR] = (Style){ONE_YELLOW, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_MODULE] = (Style){ONE_YELLOW, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_FUNCTION] = (Style){ONE_BLUE, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_FUNCTION_BUILTIN] = (Style){ONE_CYAN, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_FUNCTION_SPECIAL] = (Style){ONE_BLUE, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_PROPERTY] = (Style){ONE_RED, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_TAG] = (Style){ONE_RED, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_VARIABLE_BUILTIN] = (Style){ONE_RED, COLOR_DEFAULT, 0};
    t.syntax[SCOPE_OPERATOR] = (Style){ONE_ACCENT, COLOR_DEFAULT, 0};
    return t;
}

// The text of a diagnostic keeps its colour in both themes; the underline
// says something is said of it. The buffer line looks like the status line.
Theme theme_base(ThemeBase base) {
    Theme t = base == THEME_TERMINAL ? terminal_theme() : one_dark_theme();
    int i;
    for (i = 0; i < DIAGNOSTIC_SEVERITY_COUNT; i++) {
        t.diagnostic_text[i] = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};
    }
    t.diagnostic_unnecessary = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_DIM};
    t.diagnostic_deprecated = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_STRIKE};
    t.bufferline = t.status;
    t.bufferline_active = t.status_mode;
    return t;
}

bool theme_base_from_name(Str name, ThemeBase *out) {
    bool terminal = str_eq(name, S("terminal"));
    *out = terminal ? THEME_TERMINAL : THEME_ONE_DARK;
    return terminal || str_eq(name, S("one-dark"));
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
                   THEME_FINISH_END == (28 + DIAGNOSTIC_SEVERITY_COUNT) * sizeof(Style),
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
    {"diagnostic.error", offsetof(Theme, diagnostic_text[DIAGNOSTIC_ERROR]), 0},
    {"diagnostic.warning", offsetof(Theme, diagnostic_text[DIAGNOSTIC_WARNING]), 0},
    {"diagnostic.info", offsetof(Theme, diagnostic_text[DIAGNOSTIC_INFO]), 0},
    {"diagnostic.hint", offsetof(Theme, diagnostic_text[DIAGNOSTIC_HINT]), 0},
    {"diagnostic.unnecessary", offsetof(Theme, diagnostic_unnecessary), 0},
    {"diagnostic.deprecated", offsetof(Theme, diagnostic_deprecated), 0},
    {"ui.cursorline", offsetof(Theme, cursorline), 0},
    {"ui.virtual.ruler", offsetof(Theme, ruler), 0},
    {"ui.cursor.match", offsetof(Theme, cursor_match), 0},
    {"ui.search.match", offsetof(Theme, search_match), 0},
};

ThemeKey theme_set(Theme *t, Str key, Style style) {
    Scope scope = scope_from_exact_name(key);
    usize i, k;

    if (scope != SCOPE_NONE) {
        t->syntax[scope] = style;
        return THEME_KEY_SET;
    }
    if (str_eq(key, S("ui.background"))) {
        t->text.bg = style.bg;
        return THEME_KEY_SET;
    }
    if (str_eq(key, S("ui.text"))) {
        t->text.fg = style.fg;
        t->text.attrs = style.attrs;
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
        if (UI_KEYS[i].first == offsetof(Theme, bufferline)) t->bufferline_given = 3;
        if (UI_KEYS[i].first == offsetof(Theme, bufferline_active)) t->bufferline_given |= 2;
        return THEME_KEY_SET;
    }
    return scope_from_name(key) != SCOPE_NONE ? THEME_KEY_FINER : THEME_KEY_UNKNOWN;
}

void theme_finish(Theme *t) {
    usize at;
    if (!(t->bufferline_given & 1)) t->bufferline = t->status;
    if (!(t->bufferline_given & 2)) t->bufferline_active = t->status_mode;
    if (t->text.bg == COLOR_DEFAULT) return;
    for (at = 0; at < THEME_FINISH_END; at += sizeof(Style)) {
        Style style;
        memcpy(&style, (u8 *)t + at, sizeof style);
        if (style.bg != COLOR_DEFAULT) continue;
        style.bg = t->text.bg;
        memcpy((u8 *)t + at, &style, sizeof style);
    }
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
        int digits[6];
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
        int value = 0;
        for (k = 0; k < name.len; k++) {
            if (name.ptr[k] < '0' || name.ptr[k] > '9') return false;
            value = value * 10 + (name.ptr[k] - '0');
        }
        if (value > 255) return false;
        *out = color_indexed((u8)value);
        return true;
    }
    return false;
}

typedef struct AttrName {
    const char *name;
    u32 attr;
} AttrName;

static const AttrName ATTR_NAMES[] = {
    {"bold", ATTR_BOLD},           {"dim", ATTR_DIM},         {"italic", ATTR_ITALIC},
    {"underlined", ATTR_UNDERLINE}, {"reversed", ATTR_REVERSE}, {"crossed_out", ATTR_STRIKE},
};

bool theme_attr_from_name(Str name, u32 *out) {
    usize i;
    *out = 0;
    for (i = 0; i < ARRAY_COUNT(ATTR_NAMES); i++) {
        const char *known = ATTR_NAMES[i].name;
        if (str_eq(name, str_from_cstr(known))) {
            *out = ATTR_NAMES[i].attr;
            return true;
        }
    }
    return false;
}
