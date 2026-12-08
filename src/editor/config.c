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

// A setting is a whole number within limits; or (`is_bool`) true or
// false, which `set` is given as 1 or 0; or (`choices`) one of a few
// words, separated by spaces there, which `set` is given the place of,
// counting from 0.
typedef struct Setting {
    const char *name;
    i64 min;
    i64 max;
    void (*set)(Editor *ed, i64 value);
    bool is_bool;
    const char *choices;
} Setting;

static void set_tab_width(Editor *ed, i64 value) {
    ed->tab_width = (i32)value;
}

static void set_which_key(Editor *ed, i64 value) {
    ed->which_key.enabled = value != 0;
}

static void set_which_key_delay(Editor *ed, i64 value) {
    ed->which_key.delay_ms = (i32)value;
}

static void set_scrolloff(Editor *ed, i64 value) {
    ed->scrolloff = (i32)value;
}

static void set_line_number(Editor *ed, i64 value) {
    ed->line_numbers = (ViewNumbers)value;
}

static void set_bufferline(Editor *ed, i64 value) {
    ed->bufferline = (EditorBufferline)value;
}

// Every setting there is. The settings reference is generated from this.
// The words of "line-number" are in the order of ViewNumbers, and those of
// "bufferline" in the order of EditorBufferline.
static const Setting SETTINGS[] = {
    {"tab-width", 1, 16, set_tab_width, false, NULL},
    {"which-key", 0, 1, set_which_key, true, NULL},
    {"which-key-delay", 0, WHICH_KEY_DELAY_MAX_MS, set_which_key_delay, false, NULL},
    {"scrolloff", 0, 1000, set_scrolloff, false, NULL},
    {"line-number", 0, 0, set_line_number, false, "absolute relative both"},
    {"bufferline", 0, 0, set_bufferline, false, "multiple always never"},
};

// Gives a setting that is one of a few words the place of the word in
// `value`, or records that it is none of them.
static void apply_choice(Editor *ed, const Setting *setting, toml_datum_t value) {
    Str choices = str_from_cstr(setting->choices);
    Str given = {(const u8 *)value.u.str.ptr, value.type == TOML_STRING ? value.u.str.len : 0};
    isize at = 0;
    i64 place;
    for (place = 0; value.type == TOML_STRING && at < choices.len; place++) {
        if (str_eq(str_next_word(choices, &at), given)) {
            setting->set(ed, place);
            return;
        }
    }
    problem(ed, value.lineno, "%s must be one of these, in quotes: %s", setting->name,
            setting->choices);
}

static void apply_settings(Editor *ed, toml_datum_t table) {
    int i;
    usize s;
    for (i = 0; i < table.u.tab.size; i++) {
        Str key = table_key(table, i);
        toml_datum_t value = table.u.tab.value[i];
        const Setting *setting = NULL;
        for (s = 0; s < ARRAY_COUNT(SETTINGS); s++) {
            Str name = {(const u8 *)SETTINGS[s].name, (isize)strlen(SETTINGS[s].name)};
            if (str_eq(key, name)) setting = &SETTINGS[s];
        }
        if (!setting) {
            problem(ed, value.lineno, "[editor] has no setting called '%.*s'", (int)key.len,
                    (const char *)key.ptr);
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

// ---------------------------------------------------------------------------
// [keys.<mode>]
// ---------------------------------------------------------------------------

// The keys leading to the binding being read, for messages and for binding.
typedef struct KeyPath {
    Mode mode;
    const char *mode_name;
    Key keys[KEYMAP_MAX_SEQUENCE];
    isize depth;
} KeyPath;

// Works out what one string in a binding means: a command by name, or a
// typed command line if it begins with ":". If it names nothing, reports a
// problem and sets `*out_ok` to false; only running out of memory fails.
static Status resolve_step(Editor *ed, toml_datum_t value, ActionStep *out, bool *out_ok) {
    Str text = {(const u8 *)value.u.str.ptr, value.u.str.len};
    isize command;
    *out_ok = false;
    if (text.len > 0 && text.ptr[0] == ':') {
        Str line = {text.ptr + 1, text.len - 1}, name = line;
        isize split = 0;
        while (split < line.len && line.ptr[split] != ' ') split++;
        name.len = split;
        if (typed_command_find(name) < 0) {
            problem(ed, value.lineno, "there is no typed command ':%.*s'", (int)name.len,
                    (const char *)name.ptr);
            return CX_OK;
        }
        out->command = -1;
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
    out->typed = (Str){0};
    *out_ok = true;
    return CX_OK;
}

// Binds the key sequence in `path` to the steps given.
static Status bind_steps(Editor *ed, const KeyPath *path, const ActionStep *steps, isize count) {
    Action action = {NULL, count};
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
    return keymap_bind(&ed->keymaps[path->mode], &ed->config_arena, path->keys, path->depth, id);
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
        if (resolved) TRY(bind_steps(ed, path, &one, 1));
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
            }
        }
        // A list with anything wrong in it is not bound at all: running
        // part of it would do something the user did not ask for.
        if (ok) TRY(bind_steps(ed, path, steps, count));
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
        Mode mode;
    } MODES[] = {
        {"normal", MODE_NORMAL},
        {"insert", MODE_INSERT},
        {"select", MODE_SELECT},
        {"prompt", MODE_PROMPT},
        {"picker", MODE_PICKER},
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
                    "[keys.%.*s]: there is no such mode (normal, insert, select, prompt, picker)",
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
