#include "editor/theme.h"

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
    t.status = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE};
    t.status_mode = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_REVERSE | ATTR_BOLD};
    t.message = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
    t.message_error = (Style){color_indexed(9), COLOR_DEFAULT, ATTR_BOLD};
    t.picker_border = (Style){color_indexed(8), COLOR_DEFAULT, 0};
    t.picker_selected = (Style){COLOR_DEFAULT, color_indexed(8), 0};
    t.picker_match = (Style){color_indexed(11), COLOR_DEFAULT, ATTR_BOLD};
    t.info = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
    t.info_key = (Style){color_indexed(11), COLOR_DEFAULT, ATTR_BOLD};
    t.diagnostic[DIAGNOSTIC_ERROR] = (Style){color_indexed(9), COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_WARNING] = (Style){color_indexed(11), COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_INFO] = (Style){color_indexed(12), COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_HINT] = (Style){color_indexed(14), COLOR_DEFAULT, 0};
    t.diagnostic_text[DIAGNOSTIC_ERROR] = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};
    t.diagnostic_text[DIAGNOSTIC_WARNING] = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};
    t.diagnostic_text[DIAGNOSTIC_INFO] = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};
    t.diagnostic_text[DIAGNOSTIC_HINT] = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};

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
    t.status = (Style){ONE_FG, ONE_CURSOR_LINE, 0};
    t.status_mode = (Style){ONE_BG, ONE_GREEN, ATTR_BOLD};
    t.message = (Style){ONE_FG, COLOR_DEFAULT, 0};
    t.message_error = (Style){ONE_RED, COLOR_DEFAULT, 0};
    t.picker_border = (Style){ONE_MONO_3, COLOR_DEFAULT, 0};
    t.picker_selected = (Style){COLOR_DEFAULT, ONE_VISUAL, 0};
    t.picker_match = (Style){ONE_YELLOW, COLOR_DEFAULT, ATTR_BOLD};
    t.info = (Style){ONE_FG, ONE_CURSOR_LINE, 0};
    t.info_key = (Style){ONE_YELLOW, ONE_CURSOR_LINE, 0};
    t.diagnostic[DIAGNOSTIC_ERROR] = (Style){ONE_RED, COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_WARNING] = (Style){ONE_YELLOW, COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_INFO] = (Style){ONE_BLUE, COLOR_DEFAULT, 0};
    t.diagnostic[DIAGNOSTIC_HINT] = (Style){ONE_CYAN, COLOR_DEFAULT, 0};
    // The text keeps its colour; the underline says something is said of it.
    t.diagnostic_text[DIAGNOSTIC_ERROR] = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};
    t.diagnostic_text[DIAGNOSTIC_WARNING] = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};
    t.diagnostic_text[DIAGNOSTIC_INFO] = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};
    t.diagnostic_text[DIAGNOSTIC_HINT] = (Style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_UNDERLINE};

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

Theme theme_base(ThemeBase base) {
    switch (base) {
    case THEME_TERMINAL: return terminal_theme();
    case THEME_ONE_DARK: break;
    }
    return one_dark_theme();
}

bool theme_base_from_name(Str name, ThemeBase *out) {
    *out = THEME_ONE_DARK;
    if (str_eq(name, S("one-dark"))) return true;
    *out = THEME_TERMINAL;
    if (str_eq(name, S("terminal"))) return true;
    *out = THEME_ONE_DARK;
    return false;
}

Theme theme_default(void) {
    Theme t = theme_base(THEME_ONE_DARK);
    theme_finish(&t);
    return t;
}

// --- Names ---------------------------------------------------------------------

// The styles of the interface.
typedef enum UiStyle {
    UI_NONE,
    UI_TEXT,
    UI_SELECTION,
    UI_CURSOR,
    UI_CURSOR_SECONDARY,
    UI_LINE_NUMBER,
    UI_LINE_NUMBER_CURRENT,
    UI_PAST_END,
    UI_STATUS,
    UI_STATUS_MODE,
    UI_MESSAGE,
    UI_MESSAGE_ERROR,
    UI_PICKER_BORDER,
    UI_PICKER_SELECTED,
    UI_PICKER_MATCH,
    UI_HINT_BOX,
    UI_HINT_BOX_KEY,
    UI_ERROR,
    UI_WARNING,
    UI_INFO,
    UI_HINT,
    UI_DIAGNOSTIC_ERROR,
    UI_DIAGNOSTIC_WARNING,
    UI_DIAGNOSTIC_INFO,
    UI_DIAGNOSTIC_HINT,
    UI_COUNT
} UiStyle;

static Style *ui_style(Theme *t, UiStyle which) {
    switch (which) {
    case UI_TEXT: return &t->text;
    case UI_SELECTION: return &t->selection;
    case UI_CURSOR: return &t->cursor;
    case UI_CURSOR_SECONDARY: return &t->cursor_secondary;
    case UI_LINE_NUMBER: return &t->line_number;
    case UI_LINE_NUMBER_CURRENT: return &t->line_number_current;
    case UI_PAST_END: return &t->past_end;
    case UI_STATUS: return &t->status;
    case UI_STATUS_MODE: return &t->status_mode;
    case UI_MESSAGE: return &t->message;
    case UI_MESSAGE_ERROR: return &t->message_error;
    case UI_PICKER_BORDER: return &t->picker_border;
    case UI_PICKER_SELECTED: return &t->picker_selected;
    case UI_PICKER_MATCH: return &t->picker_match;
    case UI_HINT_BOX: return &t->info;
    case UI_HINT_BOX_KEY: return &t->info_key;
    case UI_ERROR: return &t->diagnostic[DIAGNOSTIC_ERROR];
    case UI_WARNING: return &t->diagnostic[DIAGNOSTIC_WARNING];
    case UI_INFO: return &t->diagnostic[DIAGNOSTIC_INFO];
    case UI_HINT: return &t->diagnostic[DIAGNOSTIC_HINT];
    case UI_DIAGNOSTIC_ERROR: return &t->diagnostic_text[DIAGNOSTIC_ERROR];
    case UI_DIAGNOSTIC_WARNING: return &t->diagnostic_text[DIAGNOSTIC_WARNING];
    case UI_DIAGNOSTIC_INFO: return &t->diagnostic_text[DIAGNOSTIC_INFO];
    case UI_DIAGNOSTIC_HINT: return &t->diagnostic_text[DIAGNOSTIC_HINT];
    case UI_NONE:
    case UI_COUNT: break;
    }
    // Not one of the styles: a mistake in this file's own table.
    ASSERT(which > UI_NONE && which < UI_COUNT);
    return &t->text;
}

// A name of the interface, and the styles it stands for. A general name
// stands for two.
typedef struct UiKey {
    const char *name;
    UiStyle first;
    UiStyle second; // UI_NONE if it stands for one only
} UiKey;

// A general name before the particular ones it covers.
static const UiKey UI_KEYS[] = {
    {"ui.text", UI_TEXT, UI_NONE},
    {"ui.background", UI_TEXT, UI_NONE},
    {"ui.selection", UI_SELECTION, UI_NONE},
    {"ui.cursor", UI_CURSOR_SECONDARY, UI_CURSOR},
    {"ui.cursor.primary", UI_CURSOR, UI_NONE},
    {"ui.linenr", UI_LINE_NUMBER, UI_LINE_NUMBER_CURRENT},
    {"ui.linenr.selected", UI_LINE_NUMBER_CURRENT, UI_NONE},
    {"ui.past-end", UI_PAST_END, UI_NONE},
    {"ui.statusline", UI_STATUS, UI_STATUS_MODE},
    {"ui.statusline.mode", UI_STATUS_MODE, UI_NONE},
    {"ui.message", UI_MESSAGE, UI_NONE},
    {"ui.message.error", UI_MESSAGE_ERROR, UI_NONE},
    {"ui.picker.border", UI_PICKER_BORDER, UI_NONE},
    {"ui.picker.selected", UI_PICKER_SELECTED, UI_NONE},
    {"ui.picker.match", UI_PICKER_MATCH, UI_NONE},
    {"ui.popup.info", UI_HINT_BOX, UI_HINT_BOX_KEY},
    {"ui.popup.info.key", UI_HINT_BOX_KEY, UI_NONE},
    {"error", UI_ERROR, UI_NONE},
    {"warning", UI_WARNING, UI_NONE},
    {"info", UI_INFO, UI_NONE},
    {"hint", UI_HINT, UI_NONE},
    {"diagnostic.error", UI_DIAGNOSTIC_ERROR, UI_NONE},
    {"diagnostic.warning", UI_DIAGNOSTIC_WARNING, UI_NONE},
    {"diagnostic.info", UI_DIAGNOSTIC_INFO, UI_NONE},
    {"diagnostic.hint", UI_DIAGNOSTIC_HINT, UI_NONE},
};

const char *theme_ui_key_name(isize index) {
    return index >= 0 && index < (isize)ARRAY_COUNT(UI_KEYS) ? UI_KEYS[index].name : NULL;
}

ThemeKey theme_set(Theme *t, Str key, Style style) {
    Scope scope = scope_from_exact_name(key);
    usize i;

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
        Str name = {(const u8 *)UI_KEYS[i].name, (isize)strlen(UI_KEYS[i].name)};
        if (!str_eq(key, name)) continue;
        *ui_style(t, UI_KEYS[i].first) = style;
        if (UI_KEYS[i].second != UI_NONE) *ui_style(t, UI_KEYS[i].second) = style;
        return THEME_KEY_SET;
    }
    return scope_from_name(key) != SCOPE_NONE ? THEME_KEY_FINER : THEME_KEY_UNKNOWN;
}

void theme_finish(Theme *t) {
    int which;
    if (t->text.bg == COLOR_DEFAULT) return;
    for (which = UI_NONE + 1; which < UI_COUNT; which++) {
        Style *style = ui_style(t, (UiStyle)which);
        // Laid over the text, keeping its background: not given one.
        if (which >= UI_DIAGNOSTIC_ERROR && which <= UI_DIAGNOSTIC_HINT) continue;
        if (style->bg == COLOR_DEFAULT) style->bg = t->text.bg;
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

// The value of a hexadecimal digit, or -1.
static int hex_digit(u8 c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool theme_color_from_name(Str name, Color *out) {
    usize i;
    isize k;
    *out = COLOR_DEFAULT;
    if (str_eq(name, S("default"))) return true;
    for (i = 0; i < ARRAY_COUNT(COLOR_NAMES); i++) {
        const char *known = COLOR_NAMES[i].name;
        if (str_eq(name, (Str){(const u8 *)known, (isize)strlen(known)})) {
            *out = color_indexed(COLOR_NAMES[i].index);
            return true;
        }
    }
    if (name.len == 7 && name.ptr[0] == '#') {
        int digits[6];
        for (k = 0; k < 6; k++) {
            digits[k] = hex_digit(name.ptr[k + 1]);
            if (digits[k] < 0) return false;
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
        if (str_eq(name, (Str){(const u8 *)known, (isize)strlen(known)})) {
            *out = ATTR_NAMES[i].attr;
            return true;
        }
    }
    return false;
}
