#include "editor/config.h"

#include <stdarg.h>
#include <stdio.h>
#include <tomlc17.h>

#include "core/array.h"
#include "core/path.h"
#include "core/sort.h"
#include "core/str.h"
#include "editor/command.h"
#include "platform/os.h"

// ---------------------------------------------------------------------------
// Problems
// ---------------------------------------------------------------------------

// Records one thing wrong with the file. Never fails: if it cannot be
// recorded for lack of memory it is still counted.
static void problem(Editor *ed, int line, const char *fmt, ...) PRINTF_LIKE(3, 4);

static void problem(Editor *ed, int line, const char *fmt, ...) {
    ConfigReport *report = &ed->config;
    ConfigProblem p = {(i32)line, {0}};
    char text[240];
    va_list ap;
    int len;

    report->total++;
    if (report->len >= CONFIG_PROBLEMS_KEPT) return;
    va_start(ap, fmt);
    len = vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (len < 0) return;
    if (len >= (int)sizeof text) len = (int)sizeof text - 1;
    if (str_copy(&ed->config_arena, (Str){(const u8 *)text, len}, &p.text) != CX_OK) return;
    if (ARRAY_PUSH(&ed->config_arena, report, &p) != CX_OK) return;
}

static const char *type_name(toml_type_t type) {
    switch (type) {
    case TOML_STRING: return "a string";
    case TOML_INT64: return "an integer";
    case TOML_FP64: return "a number";
    case TOML_BOOLEAN: return "true or false";
    case TOML_ARRAY: return "a list";
    case TOML_TABLE: return "a table";
    case TOML_DATE:
    case TOML_TIME:
    case TOML_DATETIME:
    case TOML_DATETIMETZ: return "a date or time";
    case TOML_UNKNOWN: break;
    }
    return "something unknown";
}

static Str table_key(toml_datum_t table, int i) {
    return (Str){(const u8 *)table.u.tab.key[i], table.u.tab.len[i]};
}

// ---------------------------------------------------------------------------
// [editor]
// ---------------------------------------------------------------------------

// The longest list a setting can hold.
#define SETTING_LIST_MAX 16

// A setting is a whole number within limits; or (`is_bool`) true or
// false, which `set` is given as 1 or 0; or (`choices`) one of a few
// words, separated by spaces there, which `set` is given the place of,
// counting from 0. `get` returns what `set` was given. A list
// (`list_max` above 0) is up to that many whole numbers, each within the
// limits, given to `set_list` all at once; `get_list` writes them to `out`
// and returns how many there are. A list has no `set` or `get`. A list of
// words (`words`) is 1 to `list_max` strings, none empty, given to
// `words->set` as copies in the configuration arena.
typedef struct SettingWords {
    void (*set)(Editor *ed, const Str *words, isize count);
    isize (*get)(const Editor *ed, const Str **out);
} SettingWords;

// A setting that is text (`text`): a string that `check` accepts, given to
// `set` as a copy in the configuration arena.
typedef struct SettingText {
    Status (*check)(Str value, Err *err);
    void (*set)(Editor *ed, Str value);
    Str (*get)(const Editor *ed);
} SettingText;

typedef struct Setting {
    const char *name;
    i64 min;
    i64 max;
    void (*set)(Editor *ed, i64 value);
    i64 (*get)(const Editor *ed);
    bool is_bool;
    const char *choices;
    isize list_max;
    void (*set_list)(Editor *ed, const i64 *values, isize count);
    isize (*get_list)(const Editor *ed, i64 out[SETTING_LIST_MAX]);
    const SettingWords *words;
    const SettingText *text;
} Setting;

static void set_tab_width(Editor *ed, i64 value) {
    ed->tab_width = (i32)value;
}

static i64 get_tab_width(const Editor *ed) {
    return ed->tab_width;
}

static void set_indent(Editor *ed, i64 value) {
    ed->indent = (i32)value;
}

static i64 get_indent(const Editor *ed) {
    return ed->indent;
}

static void set_auto_pairs(Editor *ed, i64 value) {
    ed->auto_pairs = value != 0;
}

static i64 get_auto_pairs(const Editor *ed) {
    return ed->auto_pairs ? 1 : 0;
}

static void set_which_key(Editor *ed, i64 value) {
    ed->which_key.enabled = value != 0;
}

static i64 get_which_key(const Editor *ed) {
    return ed->which_key.enabled ? 1 : 0;
}

static void set_which_key_delay(Editor *ed, i64 value) {
    ed->which_key.delay_ms = (i32)value;
}

static i64 get_which_key_delay(const Editor *ed) {
    return ed->which_key.delay_ms;
}

static void set_true_color(Editor *ed, i64 value) {
    ed->true_color = value != 0;
}

static i64 get_true_color(const Editor *ed) {
    return ed->true_color ? 1 : 0;
}

static void set_mouse(Editor *ed, i64 value) {
    ed->mouse = value != 0;
}

static i64 get_mouse(const Editor *ed) {
    return ed->mouse ? 1 : 0;
}

static void set_escape_delay(Editor *ed, i64 value) {
    ed->escape_delay_ms = (i32)value;
}

static i64 get_escape_delay(const Editor *ed) {
    return ed->escape_delay_ms;
}

static void set_scrolloff(Editor *ed, i64 value) {
    ed->scrolloff = (i32)value;
}

static i64 get_scrolloff(const Editor *ed) {
    return ed->scrolloff;
}

static void set_language_server_timeout(Editor *ed, i64 value) {
    ed->language_server_timeout_s = (i32)value;
}

static i64 get_language_server_timeout(const Editor *ed) {
    return ed->language_server_timeout_s;
}

static void set_line_number(Editor *ed, i64 value) {
    ed->line_numbers = (ViewNumbers)value;
}

static i64 get_line_number(const Editor *ed) {
    return (i64)ed->line_numbers;
}

static void set_bufferline(Editor *ed, i64 value) {
    ed->bufferline = (EditorBufferline)value;
}

static i64 get_bufferline(const Editor *ed) {
    return (i64)ed->bufferline;
}

static void set_cursor_shape_normal(Editor *ed, i64 value) {
    ed->cursor_shapes[MODE_NORMAL] = (CursorShape)value;
}

static i64 get_cursor_shape_normal(const Editor *ed) {
    return (i64)ed->cursor_shapes[MODE_NORMAL];
}

static void set_cursor_shape_insert(Editor *ed, i64 value) {
    ed->cursor_shapes[MODE_INSERT] = (CursorShape)value;
}

static i64 get_cursor_shape_insert(const Editor *ed) {
    return (i64)ed->cursor_shapes[MODE_INSERT];
}

static void set_cursor_shape_select(Editor *ed, i64 value) {
    ed->cursor_shapes[MODE_SELECT] = (CursorShape)value;
}

static i64 get_cursor_shape_select(const Editor *ed) {
    return (i64)ed->cursor_shapes[MODE_SELECT];
}

static void set_cursorline(Editor *ed, i64 value) {
    ed->cursorline = value != 0;
}

static i64 get_cursorline(const Editor *ed) {
    return ed->cursorline ? 1 : 0;
}

static void set_search_highlight(Editor *ed, i64 value) {
    ed->search_highlight = value != 0;
}

static i64 get_search_highlight(const Editor *ed) {
    return ed->search_highlight ? 1 : 0;
}

static void set_whitespace(Editor *ed, i64 value) {
    ed->whitespace = (ViewWhitespace)value;
}

static i64 get_whitespace(const Editor *ed) {
    return (i64)ed->whitespace;
}

static void set_indent_guides(Editor *ed, i64 value) {
    ed->indent_guides = value != 0;
}

static i64 get_indent_guides(const Editor *ed) {
    return ed->indent_guides ? 1 : 0;
}

static void set_soft_wrap(Editor *ed, i64 value) {
    ed->soft_wrap = value != 0;
}

static i64 get_soft_wrap(const Editor *ed) {
    return ed->soft_wrap ? 1 : 0;
}

static void set_file_picker_show_hidden(Editor *ed, i64 value) {
    ed->file_picker.show_hidden = value != 0;
}

static i64 get_file_picker_show_hidden(const Editor *ed) {
    return ed->file_picker.show_hidden ? 1 : 0;
}

static void set_picker_preview(Editor *ed, i64 value) {
    ed->preview.enabled = value != 0;
}

static i64 get_picker_preview(const Editor *ed) {
    return ed->preview.enabled ? 1 : 0;
}

static void set_format_on_save(Editor *ed, i64 value) {
    ed->format_on_save = value != 0;
}

static i64 get_format_on_save(const Editor *ed) {
    return ed->format_on_save ? 1 : 0;
}

_Static_assert(EDITOR_RULERS_MAX <= SETTING_LIST_MAX, "rulers is a list setting");

static void set_rulers(Editor *ed, const i64 *values, isize count) {
    isize i;
    for (i = 0; i < count; i++) ed->rulers[i] = (i32)values[i];
    ed->ruler_count = (i32)count;
}

static isize get_rulers(const Editor *ed, i64 out[SETTING_LIST_MAX]) {
    i32 i;
    for (i = 0; i < ed->ruler_count; i++) out[i] = ed->rulers[i];
    return ed->ruler_count;
}

_Static_assert(SHELL_WORDS_MAX <= SETTING_LIST_MAX, "shell is a list setting");

static void set_shell(Editor *ed, const Str *words, isize count) {
    memcpy(ed->shell.words, words, sizeof(Str) * (usize)count);
    ed->shell.word_count = count;
}

static isize get_shell(const Editor *ed, const Str **out) {
    *out = ed->shell.words;
    return ed->shell.word_count;
}

static const SettingWords SHELL_WORDS = {set_shell, get_shell};

static void set_jump_label_alphabet(Editor *ed, Str value) {
    ed->jump_label_alphabet = value;
}

static Str get_jump_label_alphabet(const Editor *ed) {
    return ed->jump_label_alphabet;
}

static const SettingText JUMP_LABEL_ALPHABET = {jump_label_check_alphabet, set_jump_label_alphabet,
                                                get_jump_label_alphabet};

// Every setting there is. The settings reference is generated from this.
// The words of "line-number" are in the order of ViewNumbers, those of
// "bufferline" in the order of EditorBufferline, those of the cursor shapes
// in the order of CursorShape, and those of "whitespace" in the order of
// ViewWhitespace. "indent" is 0 for a tab, or the number
// of spaces in one level of indentation. "rulers" are text columns, counting
// from 1. "shell" is the program that runs shell command lines (editor/shell.h)
// and the words that go before the line.
static const Setting SETTINGS[] = {
    {"tab-width", 1, 16, set_tab_width, get_tab_width, false, NULL, 0, NULL, NULL, NULL, NULL},
    {"indent", 0, EDITOR_INDENT_MAX, set_indent, get_indent, false, NULL, 0, NULL, NULL, NULL,
     NULL},
    {"auto-pairs", 0, 1, set_auto_pairs, get_auto_pairs, true, NULL, 0, NULL, NULL, NULL, NULL},
    {"which-key", 0, 1, set_which_key, get_which_key, true, NULL, 0, NULL, NULL, NULL, NULL},
    {"which-key-delay", 0, WHICH_KEY_DELAY_MAX_MS, set_which_key_delay, get_which_key_delay, false,
     NULL, 0, NULL, NULL, NULL, NULL},
    {"mouse", 0, 1, set_mouse, get_mouse, true, NULL, 0, NULL, NULL, NULL, NULL},
    {"scrolloff", 0, 1000, set_scrolloff, get_scrolloff, false, NULL, 0, NULL, NULL, NULL, NULL},
    {"language-server-timeout", 1, LANGUAGE_SERVER_TIMEOUT_MAX_S, set_language_server_timeout,
     get_language_server_timeout, false, NULL, 0, NULL, NULL, NULL, NULL},
    {"line-number", 0, 0, set_line_number, get_line_number, false, "absolute relative both", 0,
     NULL, NULL, NULL, NULL},
    {"bufferline", 0, 0, set_bufferline, get_bufferline, false, "multiple always never", 0, NULL,
     NULL, NULL, NULL},
    {"true-color", 0, 1, set_true_color, get_true_color, true, NULL, 0, NULL, NULL, NULL, NULL},
    {"escape-delay", 0, EDITOR_ESCAPE_DELAY_MAX_MS, set_escape_delay, get_escape_delay, false, NULL,
     0, NULL, NULL, NULL, NULL},
    {"cursor-shape-normal", 0, 0, set_cursor_shape_normal, get_cursor_shape_normal, false,
     "block underline bar", 0, NULL, NULL, NULL, NULL},
    {"cursor-shape-insert", 0, 0, set_cursor_shape_insert, get_cursor_shape_insert, false,
     "block underline bar", 0, NULL, NULL, NULL, NULL},
    {"cursor-shape-select", 0, 0, set_cursor_shape_select, get_cursor_shape_select, false,
     "block underline bar", 0, NULL, NULL, NULL, NULL},
    {"cursorline", 0, 1, set_cursorline, get_cursorline, true, NULL, 0, NULL, NULL, NULL, NULL},
    {"search-highlight", 0, 1, set_search_highlight, get_search_highlight, true, NULL, 0, NULL,
     NULL, NULL, NULL},
    {"rulers", 1, 1000, NULL, NULL, false, NULL, EDITOR_RULERS_MAX, set_rulers, get_rulers, NULL,
     NULL},
    {"whitespace", 0, 0, set_whitespace, get_whitespace, false, "none all trailing", 0, NULL,
     NULL, NULL, NULL},
    {"indent-guides", 0, 1, set_indent_guides, get_indent_guides, true, NULL, 0, NULL, NULL, NULL,
     NULL},
    {"soft-wrap", 0, 1, set_soft_wrap, get_soft_wrap, true, NULL, 0, NULL, NULL, NULL, NULL},
    {"file-picker-show-hidden", 0, 1, set_file_picker_show_hidden, get_file_picker_show_hidden,
     true, NULL, 0, NULL, NULL, NULL, NULL},
    {"picker-preview", 0, 1, set_picker_preview, get_picker_preview, true, NULL, 0, NULL, NULL,
     NULL, NULL},
    {"shell", 0, 0, NULL, NULL, false, NULL, SHELL_WORDS_MAX, NULL, NULL, &SHELL_WORDS, NULL},
    {"format-on-save", 0, 1, set_format_on_save, get_format_on_save, true, NULL, 0, NULL, NULL,
     NULL, NULL},
    {"jump-label-alphabet", 0, 0, NULL, NULL, false, NULL, 0, NULL, NULL, NULL,
     &JUMP_LABEL_ALPHABET},
};

// The setting called `name`, or NULL.
static const Setting *setting_find(Str name) {
    usize s;
    for (s = 0; s < ARRAY_COUNT(SETTINGS); s++) {
        if (str_eq(name, str_from_cstr(SETTINGS[s].name))) return &SETTINGS[s];
    }
    return NULL;
}

// The place of `word` among the choices of `setting`, counting from 0; -1
// if it is none of them.
static i64 choice_place(const Setting *setting, Str word) {
    Str choices = str_from_cstr(setting->choices);
    isize at = 0;
    i64 place;
    for (place = 0; at < choices.len; place++) {
        if (str_eq(str_next_word(choices, &at), word)) return place;
    }
    return -1;
}

// Gives a setting that is one of a few words the place of the word in
// `value`, or records that it is none of them.
static void apply_choice(Editor *ed, const Setting *setting, toml_datum_t value) {
    Str given = {(const u8 *)value.u.str.ptr, value.type == TOML_STRING ? value.u.str.len : 0};
    i64 place = value.type == TOML_STRING ? choice_place(setting, given) : -1;
    if (place >= 0) {
        setting->set(ed, place);
        return;
    }
    problem(ed, value.lineno, "%s must be one of these, in quotes: %s", setting->name,
            setting->choices);
}

// What a list setting must be, for messages.
#define LIST_SHAPE "%s must be a list of at most %d whole numbers from %d to %d"

// Gives a list setting the numbers in `value`, or records what is wrong
// with them, in which case the setting keeps what it had.
static void apply_list(Editor *ed, const Setting *setting, toml_datum_t value) {
    i64 values[SETTING_LIST_MAX];
    bool ok = value.type == TOML_ARRAY && value.u.arr.size <= setting->list_max;
    int i;
    for (i = 0; ok && i < value.u.arr.size; i++) {
        toml_datum_t item = value.u.arr.elem[i];
        ok = item.type == TOML_INT64 && item.u.int64 >= setting->min &&
             item.u.int64 <= setting->max;
        values[i] = ok ? item.u.int64 : 0;
    }
    if (ok) {
        setting->set_list(ed, values, value.u.arr.size);
        return;
    }
    problem(ed, value.lineno, LIST_SHAPE, setting->name, (int)setting->list_max, (int)setting->min,
            (int)setting->max);
}

// What a list of words must be, for messages.
#define WORDS_SHAPE "%s must be a list of 1 to %d strings, none of them empty"

// Gives a list of words the strings in `value`, or records what is wrong
// with them, in which case the setting keeps what it had.
static void apply_words(Editor *ed, const Setting *setting, toml_datum_t value) {
    Str words[SETTING_LIST_MAX];
    bool ok = value.type == TOML_ARRAY && value.u.arr.size >= 1 &&
              value.u.arr.size <= setting->list_max;
    int i;
    for (i = 0; ok && i < value.u.arr.size; i++) {
        toml_datum_t item = value.u.arr.elem[i];
        ok = item.type == TOML_STRING && item.u.str.len > 0;
        if (ok && str_copy(&ed->config_arena, (Str){(const u8 *)item.u.str.ptr, item.u.str.len},
                           &words[i]) != CX_OK) {
            problem(ed, value.lineno, "%s: out of memory", setting->name);
            return;
        }
    }
    if (ok) {
        setting->words->set(ed, words, value.u.arr.size);
        return;
    }
    problem(ed, value.lineno, WORDS_SHAPE, setting->name, (int)setting->list_max);
}

// Gives a text setting the string in `value`, or records what is wrong
// with it, in which case the setting keeps what it had.
static void apply_text(Editor *ed, const Setting *setting, toml_datum_t value) {
    Str given = {(const u8 *)value.u.str.ptr, value.type == TOML_STRING ? value.u.str.len : 0};
    Err err = {0};
    Str copy;
    if (value.type != TOML_STRING) {
        problem(ed, value.lineno, "%s must be a string, not %s", setting->name,
                type_name(value.type));
    } else if (setting->text->check(given, &err) != CX_OK) {
        problem(ed, value.lineno, "%s: %s", setting->name, err.msg);
    } else if (str_copy(&ed->config_arena, given, &copy) != CX_OK) {
        problem(ed, value.lineno, "%s: out of memory", setting->name);
    } else {
        setting->text->set(ed, copy);
    }
}

static void apply_settings(Editor *ed, toml_datum_t table) {
    int i;
    for (i = 0; i < table.u.tab.size; i++) {
        Str key = table_key(table, i);
        toml_datum_t value = table.u.tab.value[i];
        const Setting *setting = setting_find(key);
        if (!setting) {
            problem(ed, value.lineno, "[editor] has no setting called '%.*s'", (int)key.len,
                    (const char *)key.ptr);
        } else if (setting->words) {
            apply_words(ed, setting, value);
        } else if (setting->text) {
            apply_text(ed, setting, value);
        } else if (setting->list_max > 0) {
            apply_list(ed, setting, value);
        } else if (setting->choices) {
            apply_choice(ed, setting, value);
        } else if (setting->is_bool && value.type != TOML_BOOLEAN) {
            problem(ed, value.lineno, "%s must be true or false, not %s", setting->name,
                    type_name(value.type));
        } else if (setting->is_bool) {
            setting->set(ed, value.u.boolean ? 1 : 0);
        } else if (value.type != TOML_INT64) {
            problem(ed, value.lineno, "%s must be an integer, not %s", setting->name,
                    type_name(value.type));
        } else if (value.u.int64 < setting->min || value.u.int64 > setting->max) {
            problem(ed, value.lineno, "%s must be between %d and %d", setting->name,
                    (int)setting->min, (int)setting->max);
        } else {
            setting->set(ed, value.u.int64);
        }
    }
}

// The setting called `name`, or CX_ERR_NOT_FOUND with the names there are
// in `err`. Uses `scratch` and leaves it as it found it.
static Status setting_lookup(Arena *scratch, Str name, const Setting **out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    StrBuf names;
    Status st;
    usize s;
    *out = setting_find(name);
    if (*out) return CX_OK;
    strbuf_init(&names, scratch);
    for (s = 0; s < ARRAY_COUNT(SETTINGS); s++) {
        // A list cut short for lack of memory still says enough.
        if (strbuf_appendf(&names, "%s%s", s > 0 ? " " : "", SETTINGS[s].name) != CX_OK) break;
    }
    st = ERR(err, CX_ERR_NOT_FOUND, "no setting called '%.*s' (%.*s)", (int)name.len,
             (const char *)name.ptr, (int)names.len, (const char *)names.ptr);
    arena_rewind(mark);
    return st;
}

Status config_get(const Editor *ed, Arena *a, Str name, Str *out, Err *err) {
    const Setting *setting;
    i64 value;
    *out = (Str){0};
    TRY(setting_lookup(a, name, &setting, err));
    if (setting->text) return str_copy(a, setting->text->get(ed), out);
    if (setting->words) {
        const Str *words;
        isize count = setting->words->get(ed, &words), i;
        StrBuf text;
        strbuf_init(&text, a);
        TRY(strbuf_append_byte(&text, '['));
        for (i = 0; i < count; i++) {
            TRY(strbuf_appendf(&text, "%s\"%.*s\"", i > 0 ? ", " : "", (int)words[i].len,
                               (const char *)words[i].ptr));
        }
        TRY(strbuf_append_byte(&text, ']'));
        *out = strbuf_str(&text);
        return CX_OK;
    }
    if (setting->list_max > 0) {
        i64 values[SETTING_LIST_MAX];
        isize count = setting->get_list(ed, values), i;
        StrBuf text;
        strbuf_init(&text, a);
        TRY(strbuf_append_byte(&text, '['));
        for (i = 0; i < count; i++) {
            TRY(strbuf_appendf(&text, "%s%d", i > 0 ? ", " : "", (int)values[i]));
        }
        TRY(strbuf_append_byte(&text, ']'));
        *out = strbuf_str(&text);
        return CX_OK;
    }
    value = setting->get(ed);
    if (setting->is_bool) return str_copy(a, value ? S("true") : S("false"), out);
    if (setting->choices) {
        Str choices = str_from_cstr(setting->choices), word = {0};
        isize at = 0;
        i64 place;
        for (place = 0; place <= value; place++) word = str_next_word(choices, &at);
        return str_copy(a, word, out);
    }
    {
        StrBuf text;
        strbuf_init(&text, a);
        TRY(strbuf_appendf(&text, "%d", (int)value));
        *out = strbuf_str(&text);
    }
    return CX_OK;
}

Status config_set(Editor *ed, Str name, Str value, Err *err) {
    const Setting *setting;
    i64 number;
    TRY(setting_lookup(ed->scratch, name, &setting, err));
    if (setting->text) {
        Str copy;
        TRY(setting->text->check(value, err));
        TRY(str_copy(&ed->config_arena, value, &copy));
        setting->text->set(ed, copy);
        return CX_OK;
    }
    if (setting->words) {
        // The words may be written as in the file, ["sh", "-c"], or plainly,
        // sh -c; a word in double quotes may hold spaces and commas.
        Str words[SETTING_LIST_MAX];
        isize count = 0, at = 0;
        for (;;) {
            isize start;
            bool quoted;
            while (at < value.len && memchr(" ,[]", value.ptr[at], 4)) at++;
            if (at == value.len) break;
            quoted = value.ptr[at] == '"';
            if (quoted) at++;
            start = at;
            while (at < value.len &&
                   (quoted ? value.ptr[at] != '"' : !memchr(" ,[]\"", value.ptr[at], 5))) {
                at++;
            }
            if (count == setting->list_max || at == start || (quoted && at == value.len)) {
                return ERR(err, CX_ERR_INVALID_ARG, WORDS_SHAPE, setting->name,
                           (int)setting->list_max);
            }
            TRY(str_copy(&ed->config_arena, (Str){value.ptr + start, at - start}, &words[count++]));
            if (quoted) at++;
        }
        if (count == 0) {
            return ERR(err, CX_ERR_INVALID_ARG, WORDS_SHAPE, setting->name, (int)setting->list_max);
        }
        setting->words->set(ed, words, count);
        return CX_OK;
    }
    if (setting->list_max > 0) {
        // The numbers may be written as in the file, "[80, 100]", or plainly,
        // "80 100"; "[]" is none.
        i64 values[SETTING_LIST_MAX];
        isize count = 0, at = 0;
        while (at < value.len) {
            isize start, parsed = 0;
            while (at < value.len && memchr(" ,[]", value.ptr[at], 4)) at++;
            start = at;
            while (at < value.len && !memchr(" ,[]", value.ptr[at], 4)) at++;
            if (at == start) break;
            if (count == setting->list_max ||
                str_parse_count((Str){value.ptr + start, at - start}, &parsed) != CX_OK ||
                parsed < setting->min || parsed > setting->max) {
                return ERR(err, CX_ERR_INVALID_ARG, LIST_SHAPE, setting->name,
                           (int)setting->list_max, (int)setting->min, (int)setting->max);
            }
            values[count++] = parsed;
        }
        setting->set_list(ed, values, count);
        return CX_OK;
    }
    if (setting->choices) {
        number = choice_place(setting, value);
        if (number < 0) {
            return ERR(err, CX_ERR_INVALID_ARG, "%s must be one of: %s", setting->name,
                       setting->choices);
        }
    } else if (setting->is_bool) {
        if (!str_eq(value, S("true")) && !str_eq(value, S("false"))) {
            return ERR(err, CX_ERR_INVALID_ARG, "%s must be true or false", setting->name);
        }
        number = str_eq(value, S("true")) ? 1 : 0;
    } else {
        isize parsed;
        Status st = str_parse_count(value, &parsed);
        if (st != CX_OK && st != CX_ERR_OVERFLOW) {
            return ERR(err, CX_ERR_INVALID_ARG, "%s must be a whole number from %d to %d",
                       setting->name, (int)setting->min, (int)setting->max);
        }
        number = st == CX_OK ? parsed : setting->max + 1;
        if (number < setting->min || number > setting->max) {
            return ERR(err, CX_ERR_INVALID_ARG, "%s must be between %d and %d", setting->name,
                       (int)setting->min, (int)setting->max);
        }
    }
    setting->set(ed, number);
    return CX_OK;
}

Status config_toggle(Editor *ed, Str name, Err *err) {
    const Setting *setting;
    TRY(setting_lookup(ed->scratch, name, &setting, err));
    if (!setting->is_bool) {
        return ERR(err, CX_ERR_INVALID_ARG, "%s is not true or false, so it cannot be toggled",
                   setting->name);
    }
    setting->set(ed, setting->get(ed) ? 0 : 1);
    return CX_OK;
}

// ---------------------------------------------------------------------------
// [keys.<mode>]
// ---------------------------------------------------------------------------

// The keys leading to the binding being read, for messages and for binding.
typedef struct KeyPath {
    i32 mode; // a Mode, or KEYMAP_POPUP
    const char *mode_name;
    Key keys[KEYMAP_MAX_SEQUENCE];
    isize depth;
} KeyPath;

// Works out what one string in a binding means: a command by name; a typed
// command line if it begins with ":"; or, if it begins with "@", a macro of
// the keys after it, in key notation ("@j j d"), pressed as if typed. If it
// names nothing, reports a problem and sets `*out_ok` to false; only running
// out of memory fails.
static Status resolve_step(Editor *ed, toml_datum_t value, ActionStep *out, bool *out_ok) {
    Str text = {(const u8 *)value.u.str.ptr, value.u.str.len};
    isize command;
    *out_ok = false;
    *out = (ActionStep){0};
    if (text.len == 0) {
        problem(ed, value.lineno,
                "an empty binding does nothing: bind the key to \"no_op\" to unbind it");
        return CX_OK;
    }
    if (text.ptr[0] == '@') {
        Key *keys = ARENA_ARRAY(&ed->config_arena, Key, text.len / 2 + 1);
        Str bad;
        if (!keys) return CX_ERR_OOM;
        if (key_parse_sequence(text, 1, keys, text.len / 2 + 1, &out->key_count, &bad) != CX_OK ||
            out->key_count == 0) {
            problem(ed, value.lineno,
                    "a macro is '@' and then keys in key notation, separated by spaces; '%.*s' is not a key",
                    (int)bad.len, (const char *)bad.ptr);
            return CX_OK;
        }
        out->command = ACTION_KEYS;
        out->keys = keys;
        *out_ok = true;
        return CX_OK;
    }
    if (text.ptr[0] == ':') {
        Str line = {text.ptr + 1, text.len - 1}, name = line;
        isize split = 0;
        while (split < line.len && line.ptr[split] != ' ') split++;
        name.len = split;
        if (typed_command_find(name) < 0) {
            problem(ed, value.lineno, "there is no typed command ':%.*s'", (int)name.len,
                    (const char *)name.ptr);
            return CX_OK;
        }
        out->command = ACTION_TYPED;
        TRY(str_copy(&ed->config_arena, line, &out->typed));
        *out_ok = true;
        return CX_OK;
    }
    command = command_find(text);
    if (command < 0) {
        problem(ed, value.lineno, "there is no command called '%.*s'", (int)text.len,
                (const char *)text.ptr);
        return CX_OK;
    }
    out->command = (i32)command;
    *out_ok = true;
    return CX_OK;
}

// Binds the key sequence in `path` to the steps given, the binding being
// written on `line`. A binding that makes others unreachable is reported: a
// key that ran a command cannot also lead to longer sequences, nor the
// reverse. The new binding stands.
static Status bind_steps(Editor *ed, const KeyPath *path, const ActionStep *steps, isize count,
                         i32 line) {
    Action action = {NULL, count};
    KeymapDisplaced lost;
    StrBuf shown;
    i32 id;
    // One plain command is bound as itself; anything else becomes an action.
    if (count == 1 && steps[0].command >= 0) {
        id = steps[0].command;
    } else {
        action.steps = ARENA_ARRAY(&ed->config_arena, ActionStep, count);
        if (!action.steps) return CX_ERR_OOM;
        memcpy(action.steps, steps, (usize)count * sizeof steps[0]);
        TRY(ARRAY_PUSH(&ed->config_arena, &ed->actions, &action));
        id = (i32)(command_count() + ed->actions.len - 1);
    }
    TRY(keymap_bind(&ed->keymaps[path->mode], &ed->config_arena, path->keys, path->depth, id,
                    &lost));
    if (lost.below == 0 && lost.prefix == 0) return CX_OK;
    strbuf_init(&shown, ed->scratch);
    TRY(key_format_sequence(path->keys, path->depth, &shown));
    if (lost.below > 0) {
        problem(ed, line, "[keys.%s] %.*s: replaces the longer bindings that start with it (%d)",
                path->mode_name, (int)shown.len, (const char *)shown.ptr, (int)lost.below);
    } else {
        StrBuf prefix;
        strbuf_init(&prefix, ed->scratch);
        TRY(key_format_sequence(path->keys, lost.prefix, &prefix));
        problem(ed, line, "[keys.%s] %.*s: the binding of '%.*s' is gone, as it now leads to this one",
                path->mode_name, (int)shown.len, (const char *)shown.ptr, (int)prefix.len,
                (const char *)prefix.ptr);
    }
    return CX_OK;
}

static Status apply_binding(Editor *ed, KeyPath *path, toml_datum_t value);

// A table of keys: each entry extends the path by one key.
static Status apply_key_table(Editor *ed, KeyPath *path, toml_datum_t table) {
    int i;
    for (i = 0; i < table.u.tab.size; i++) {
        Str key_text = table_key(table, i);
        toml_datum_t value = table.u.tab.value[i];
        Key key;
        if (key_parse(key_text, &key) != CX_OK) {
            problem(ed, value.lineno, "[keys.%s]: '%.*s' is not a key", path->mode_name,
                    (int)key_text.len, (const char *)key_text.ptr);
            continue;
        }
        if (path->depth == KEYMAP_MAX_SEQUENCE) {
            problem(ed, value.lineno, "[keys.%s]: a key sequence can be at most %d keys long",
                    path->mode_name, KEYMAP_MAX_SEQUENCE);
            continue;
        }
        path->keys[path->depth++] = key;
        TRY(apply_binding(ed, path, value));
        path->depth--;
    }
    return CX_OK;
}

static Status apply_binding(Editor *ed, KeyPath *path, toml_datum_t value) {
    ActionStep one;
    bool resolved;
    StrBuf shown;

    switch (value.type) {
    case TOML_TABLE: return apply_key_table(ed, path, value);

    case TOML_STRING:
        TRY(resolve_step(ed, value, &one, &resolved));
        if (resolved) TRY(bind_steps(ed, path, &one, 1, value.lineno));
        return CX_OK;

    case TOML_ARRAY: {
        isize count = value.u.arr.size, i;
        ActionStep *steps = ARENA_ARRAY(ed->scratch, ActionStep, count);
        bool ok = count > 0;
        if (count > 0 && !steps) return CX_ERR_OOM;
        if (count == 0) problem(ed, value.lineno, "a list of commands cannot be empty");
        for (i = 0; i < count; i++) {
            toml_datum_t item = value.u.arr.elem[i];
            if (item.type != TOML_STRING) {
                problem(ed, item.lineno ? item.lineno : value.lineno,
                        "a list of commands can only hold command names, not %s",
                        type_name(item.type));
                ok = false;
            } else {
                TRY(resolve_step(ed, item, &steps[i], &resolved));
                if (!resolved) ok = false;
                if (resolved && steps[i].command == ACTION_KEYS && i + 1 < count) {
                    problem(ed, item.lineno ? item.lineno : value.lineno,
                            "a macro of keys is pressed after everything else the binding does, "
                            "so it can only be last in a list");
                    ok = false;
                }
            }
        }
        // A list with anything wrong in it is not bound at all: running
        // part of it would do something the user did not ask for.
        if (ok) TRY(bind_steps(ed, path, steps, count, value.lineno));
        return CX_OK;
    }

    case TOML_INT64:
    case TOML_FP64:
    case TOML_BOOLEAN:
    case TOML_DATE:
    case TOML_TIME:
    case TOML_DATETIME:
    case TOML_DATETIMETZ:
    case TOML_UNKNOWN: break;
    }
    strbuf_init(&shown, ed->scratch);
    TRY(key_format_sequence(path->keys, path->depth, &shown));
    problem(ed, value.lineno,
            "[keys.%s] %.*s: a binding is a command name, a list of them, or a table of further keys; not %s",
            path->mode_name, (int)shown.len, (const char *)shown.ptr, type_name(value.type));
    return CX_OK;
}

static Status apply_keys(Editor *ed, toml_datum_t keys) {
    static const struct {
        const char *name;
        i32 mode;
    } MODES[] = {
        {"normal", MODE_NORMAL}, {"insert", MODE_INSERT}, {"select", MODE_SELECT},
        {"prompt", MODE_PROMPT}, {"picker", MODE_PICKER}, {"popup", KEYMAP_POPUP},
        {"shell", KEYMAP_SHELL},
        {"menu", KEYMAP_MENU},
        {"snippet", KEYMAP_SNIPPET},
    };
    int i;
    usize m;
    for (i = 0; i < keys.u.tab.size; i++) {
        Str name = table_key(keys, i);
        toml_datum_t table = keys.u.tab.value[i];
        KeyPath path = {MODE_NORMAL, NULL, {{0, 0}}, 0};
        for (m = 0; m < ARRAY_COUNT(MODES); m++) {
            Str mode_name = {(const u8 *)MODES[m].name, (isize)strlen(MODES[m].name)};
            if (str_eq(name, mode_name)) {
                path.mode = MODES[m].mode;
                path.mode_name = MODES[m].name;
            }
        }
        if (!path.mode_name) {
            problem(ed, table.lineno,
                    "[keys.%.*s]: there is no such mode (normal, insert, select, prompt, picker, "
                    "popup, shell, menu)",
                    (int)name.len, (const char *)name.ptr);
        } else if (table.type != TOML_TABLE) {
            problem(ed, table.lineno, "[keys.%s] must be a table of key bindings, not %s",
                    path.mode_name, type_name(table.type));
        } else {
            TRY(apply_key_table(ed, &path, table));
        }
    }
    return CX_OK;
}

// ---------------------------------------------------------------------------
// [theme]
// ---------------------------------------------------------------------------

// A colour as the file gives it: a string (see theme_color_from_name), a
// whole number for one of the terminal's 256, or a name from the palette.
// A value that is none of these is recorded as a problem.
static bool read_color(Editor *ed, const toml_datum_t *palette, toml_datum_t value, Color *out) {
    Str name;
    int i;
    *out = COLOR_DEFAULT;
    if (value.type == TOML_INT64 && value.u.int64 >= 0 && value.u.int64 <= 255) {
        *out = color_indexed((u8)value.u.int64);
        return true;
    }
    if (value.type != TOML_STRING) {
        problem(ed, value.lineno, "a colour must be a string or a number from 0 to 255, not %s",
                type_name(value.type));
        return false;
    }
    name = (Str){(const u8 *)value.u.str.ptr, value.u.str.len};
    // The palette's names come first, so that a theme may give "red" a
    // red of its own.
    for (i = 0; palette && i < palette->u.tab.size; i++) {
        toml_datum_t entry = palette->u.tab.value[i];
        if (!str_eq(table_key(*palette, i), name)) continue;
        // An entry that is itself wrong has been reported with the palette.
        return entry.type == TOML_STRING &&
               theme_color_from_name((Str){(const u8 *)entry.u.str.ptr, entry.u.str.len}, out);
    }
    if (theme_color_from_name(name, out)) return true;
    problem(ed, value.lineno,
            "'%.*s' is not a colour: use a name (red, light-blue, gray), \"#rrggbb\", "
            "a number from 0 to 255, or a name from [theme.palette]",
            (int)name.len, (const char *)name.ptr);
    return false;
}

// A style as the file gives it: a string, which is the foreground, or a
// table of fg, bg and modifiers. False, with the problems recorded, if any
// part of it is wrong: half a style is not applied.
static bool read_style(Editor *ed, const toml_datum_t *palette, Str key, toml_datum_t value,
                       Style *out) {
    bool ok = true;
    int i, m;
    *out = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0};
    if (value.type == TOML_STRING || value.type == TOML_INT64) {
        return read_color(ed, palette, value, &out->fg);
    }
    if (value.type != TOML_TABLE) {
        problem(ed, value.lineno,
                "%.*s must be a colour, or a table of fg, bg and modifiers, not %s", (int)key.len,
                (const char *)key.ptr, type_name(value.type));
        return false;
    }
    for (i = 0; i < value.u.tab.size; i++) {
        Str field = table_key(value, i);
        toml_datum_t part = value.u.tab.value[i];
        if (str_eq(field, S("fg"))) {
            ok = read_color(ed, palette, part, &out->fg) && ok;
        } else if (str_eq(field, S("bg"))) {
            ok = read_color(ed, palette, part, &out->bg) && ok;
        } else if (str_eq(field, S("modifiers")) && part.type == TOML_ARRAY) {
            for (m = 0; m < part.u.arr.size; m++) {
                toml_datum_t item = part.u.arr.elem[m];
                Str name = {(const u8 *)item.u.str.ptr, item.type == TOML_STRING ? item.u.str.len : 0};
                u32 attr = 0;
                if (item.type == TOML_STRING && theme_attr_from_name(name, &attr)) {
                    out->attrs |= attr;
                    continue;
                }
                problem(ed, item.lineno,
                        "%.*s: a modifier is one of \"bold\", \"dim\", \"italic\", \"underlined\", "
                        "\"reversed\", \"crossed_out\"",
                        (int)key.len, (const char *)key.ptr);
                ok = false;
            }
        } else if (str_eq(field, S("modifiers"))) {
            problem(ed, part.lineno, "%.*s: modifiers must be a list, not %s", (int)key.len,
                    (const char *)key.ptr, type_name(part.type));
            ok = false;
        } else {
            // Most often this is a name with a dot in it written without
            // quotes, which TOML reads as a table inside a table.
            problem(ed, part.lineno,
                    "%.*s: a style has fg, bg and modifiers, not '%.*s' "
                    "(a name with a dot in it needs quotes: \"%.*s.%.*s\")",
                    (int)key.len, (const char *)key.ptr, (int)field.len, (const char *)field.ptr,
                    (int)key.len, (const char *)key.ptr, (int)field.len, (const char *)field.ptr);
            ok = false;
        }
    }
    return ok;
}

// Shorter names first: a general name ("ui.cursor") is then set before
// the particular ones it covers ("ui.cursor.primary"), wherever in the
// file each is written.
static int by_key_length(const void *a, const void *b, void *ctx) {
    const toml_datum_t *table = ctx;
    i32 x = *(const i32 *)a, y = *(const i32 *)b;
    int lx = table->u.tab.len[x], ly = table->u.tab.len[y];
    if (lx != ly) return lx < ly ? -1 : 1;
    return x < y ? -1 : x > y;
}

static Status apply_theme(Editor *ed, toml_datum_t table) {
    ArenaMark mark = arena_mark(ed->scratch);
    const toml_datum_t *palette = NULL;
    isize count = table.u.tab.size, i;
    i32 *order = ARENA_ARRAY(ed->scratch, i32, count > 0 ? count : 1);

    ThemeBase base = THEME_ONE_DARK;

    if (!order) return CX_ERR_OOM;
    // Which built-in theme the styles are laid over.
    for (i = 0; i < count; i++) {
        toml_datum_t value = table.u.tab.value[i];
        Str name = {(const u8 *)value.u.str.ptr, value.type == TOML_STRING ? value.u.str.len : 0};
        if (!str_eq(table_key(table, (int)i), S("inherits"))) continue;
        if (value.type != TOML_STRING || !theme_base_from_name(name, &base)) {
            problem(ed, value.lineno,
                    "inherits must be the name of a built-in theme: \"one-dark\" or \"terminal\"");
        }
    }
    ed->theme = theme_base(base);
    for (i = 0; i < count; i++) {
        order[i] = (i32)i;
        if (!str_eq(table_key(table, (int)i), S("palette"))) continue;
        palette = &table.u.tab.value[i];
        if (palette->type != TOML_TABLE) {
            problem(ed, palette->lineno, "[theme.palette] must be a table of names and colours, not %s",
                    type_name(palette->type));
            palette = NULL;
        }
    }
    // The palette's own colours are checked once, here, not at each use.
    for (i = 0; palette && i < palette->u.tab.size; i++) {
        Color colour;
        Str name = table_key(*palette, (int)i);
        toml_datum_t value = palette->u.tab.value[i];
        Str text = {(const u8 *)value.u.str.ptr, value.type == TOML_STRING ? value.u.str.len : 0};
        if (value.type == TOML_STRING && theme_color_from_name(text, &colour)) continue;
        problem(ed, value.lineno,
                "[theme.palette] %.*s must be a colour: a name, \"#rrggbb\" or \"0\" to \"255\"",
                (int)name.len, (const char *)name.ptr);
    }

    sort_array(order, count, sizeof order[0], by_key_length, &table);
    for (i = 0; i < count; i++) {
        Str key = table_key(table, order[i]);
        toml_datum_t value = table.u.tab.value[order[i]];
        Style style;
        if (str_eq(key, S("palette")) || str_eq(key, S("inherits"))) continue;
        if (!read_style(ed, palette, key, value, &style)) continue;
        if (theme_set(&ed->theme, key, style) == THEME_KEY_UNKNOWN) {
            problem(ed, value.lineno, "[theme] has no style called '%.*s'", (int)key.len,
                    (const char *)key.ptr);
        }
    }
    theme_finish(&ed->theme);
    arena_rewind(mark);
    return CX_OK;
}

// ---------------------------------------------------------------------------
// The file
// ---------------------------------------------------------------------------

Status config_apply(Editor *ed, Str toml) {
    toml_result_t parsed;
    Status st = CX_OK;
    int i;

    if (toml.len > INT32_MAX) {
        problem(ed, 0, "the file is too large to be a configuration file");
        return CX_OK;
    }
    parsed = toml_parse((const char *)toml.ptr, (int)toml.len);
    if (!parsed.ok) {
        // The parser's message already says where; nothing else in the
        // file can be trusted, so nothing is applied.
        problem(ed, 0, "%s", parsed.errmsg);
        toml_free(parsed);
        return CX_OK;
    }

    for (i = 0; i < parsed.toptab.u.tab.size && st == CX_OK; i++) {
        Str key = table_key(parsed.toptab, i);
        toml_datum_t value = parsed.toptab.u.tab.value[i];
        bool is_editor = str_eq(key, S("editor")), is_keys = str_eq(key, S("keys"));
        bool is_theme = str_eq(key, S("theme"));
        if (!is_editor && !is_keys && !is_theme) {
            problem(ed, value.lineno, "'%.*s' is not something celix can be configured with",
                    (int)key.len, (const char *)key.ptr);
        } else if (value.type != TOML_TABLE) {
            problem(ed, value.lineno, "[%.*s] must be a table, not %s", (int)key.len,
                    (const char *)key.ptr, type_name(value.type));
        } else if (is_editor) {
            apply_settings(ed, value);
        } else if (is_theme) {
            st = apply_theme(ed, value);
        } else {
            st = apply_keys(ed, value);
        }
    }
    toml_free(parsed);
    return st;
}

Status config_user_dir(Arena *a, Str *out) {
    Str dir;
    *out = (Str){0};
    TRY(os_config_dir(a, &dir));
    return path_join(a, dir, S("celix"), out);
}

Status config_default_path(Arena *a, Str *out) {
    Str ours;
    *out = (Str){0};
    TRY(config_user_dir(a, &ours));
    return path_join(a, ours, S("config.toml"), out);
}
