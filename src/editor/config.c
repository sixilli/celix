#include "editor/config.h"

#include <stdarg.h>
#include <stdio.h>
#include <tomlc17.h>

#include "core/array.h"
#include "core/markdown.h"
#include "core/path.h"
#include "core/sort.h"
#include "core/number.h"
#include "core/str.h"
#include "editor/command.h"
#include "platform/file.h"
#include "port/std_dir.h"

// ---------------------------------------------------------------------------
// Problems
// ---------------------------------------------------------------------------

// Records one thing wrong with the file, with the theme file being read
// (`reading`), or with the workspace's file. Never fails: if it cannot be recorded for lack of memory it
// is still counted.
static void problem(Editor *ed, int line, const char *fmt, ...) PRINTF_LIKE(3, 4);

static void problem(Editor *ed, int line, const char *fmt, ...) {
    ConfigReport *report = &ed->config;
    ConfigProblem p = {(i32)line, {0}, report->reading};
    char text[240];
    va_list ap;
    int len;

    if (p.file.len == 0 && report->in_workspace) p.file = report->workspace;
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
// and returns how many there are. A list with `choices` is of those words
// instead, each given to `set_list` as its place among them, as one word
// alone is. A list has no `set` or `get`. A list of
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
    const char *doc; // one sentence: what it does, and its unit; the settings reference prints it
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

static void set_history_size(Editor *ed, i64 value) {
    ed->history_size_mb = (i32)value;
}

static i64 get_history_size(const Editor *ed) {
    return ed->history_size_mb;
}

static void set_undo_file(Editor *ed, i64 value) {
    ed->undo_file = value != 0;
}

static i64 get_undo_file(const Editor *ed) {
    return ed->undo_file ? 1 : 0;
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

// The longest a notification can be made to stay: ten minutes.
#define NOTIFICATION_TIMEOUT_MAX_MS 600000

static void set_notification_timeout(Editor *ed, i64 value) {
    ed->notification_timeout_ms = (i32)value;
}

static i64 get_notification_timeout(const Editor *ed) {
    return ed->notification_timeout_ms;
}

// The longest wait before a buffer is auto-saved: an hour.
#define AUTO_SAVE_DELAY_MAX_MS 3600000

static void set_auto_save_focus_lost(Editor *ed, i64 value) {
    ed->auto_save_focus_lost = value != 0;
}

static i64 get_auto_save_focus_lost(const Editor *ed) {
    return ed->auto_save_focus_lost ? 1 : 0;
}

static void set_auto_save_delay(Editor *ed, i64 value) {
    ed->auto_save_delay_ms = (i32)value;
    auto_save_update(ed);
}

static i64 get_auto_save_delay(const Editor *ed) {
    return ed->auto_save_delay_ms;
}

static void set_panel_width(Editor *ed, i64 value) {
    ed->panel.width = (i32)value;
}

static i64 get_panel_width(const Editor *ed) {
    return ed->panel.width;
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

static void set_search_smart_case(Editor *ed, i64 value) {
    ed->search_smart_case = value != 0;
    ed->search_shown.compiled = false; // the matches drawn were found under the old rule
}

static i64 get_search_smart_case(const Editor *ed) {
    return ed->search_smart_case ? 1 : 0;
}

static void set_search_wrap_around(Editor *ed, i64 value) {
    ed->search_wrap_around = value != 0;
}

static i64 get_search_wrap_around(const Editor *ed) {
    return ed->search_wrap_around ? 1 : 0;
}

static void set_whitespace(Editor *ed, i64 value) {
    ed->whitespace = (ViewWhitespace)value;
}

static i64 get_whitespace(const Editor *ed) {
    return (i64)ed->whitespace;
}

static void set_rainbow_brackets(Editor *ed, i64 value) {
    ed->rainbow_brackets = value != 0;
}

static i64 get_rainbow_brackets(const Editor *ed) {
    return ed->rainbow_brackets ? 1 : 0;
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

static void set_inlay_hints(Editor *ed, i64 value) {
    ed->inlay_hints = value != 0;
}

static i64 get_inlay_hints(const Editor *ed) {
    return ed->inlay_hints ? 1 : 0;
}

static void set_code_lens(Editor *ed, i64 value) {
    ed->code_lens = value != 0;
}

static i64 get_code_lens(const Editor *ed) {
    return ed->code_lens ? 1 : 0;
}

static void set_ambiguous_width(Editor *ed, i64 value) {
    ed->ambiguous_wide = value == 1;
}

static i64 get_ambiguous_width(const Editor *ed) {
    return ed->ambiguous_wide ? 1 : 0;
}

static void set_inline_diagnostics(Editor *ed, i64 value) {
    isize i;
    ed->inline_diagnostics = (i32)value;
    for (i = 0; i < ed->buffer_count; i++) ed->buffers[i]->doc.inline_diagnostics = (i32)value;
}

static i64 get_inline_diagnostics(const Editor *ed) {
    return ed->inline_diagnostics;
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

static void set_diff_gutter(Editor *ed, i64 value) {
    ed->vcs_diffs.gutter = value != 0;
}

static i64 get_diff_gutter(const Editor *ed) {
    return ed->vcs_diffs.gutter ? 1 : 0;
}

static void set_format_on_save(Editor *ed, i64 value) {
    ed->format_on_save = value != 0;
}

static i64 get_format_on_save(const Editor *ed) {
    return ed->format_on_save ? 1 : 0;
}

static void set_auto_reload(Editor *ed, i64 value) {
    ed->auto_reload = value != 0;
}

static i64 get_auto_reload(const Editor *ed) {
    return ed->auto_reload ? 1 : 0;
}

static void set_insert_final_newline(Editor *ed, i64 value) {
    ed->insert_final_newline = value != 0;
}

static i64 get_insert_final_newline(const Editor *ed) {
    return ed->insert_final_newline ? 1 : 0;
}

static void set_trim_trailing_whitespace(Editor *ed, i64 value) {
    ed->trim_trailing_whitespace = value != 0;
}

static i64 get_trim_trailing_whitespace(const Editor *ed) {
    return ed->trim_trailing_whitespace ? 1 : 0;
}

static void set_editorconfig(Editor *ed, i64 value) {
    ed->editorconfig = value != 0;
}

static i64 get_editorconfig(const Editor *ed) {
    return ed->editorconfig ? 1 : 0;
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

static void set_cursorcolumn(Editor *ed, i64 value) {
    ed->cursorcolumn = value != 0;
}

static i64 get_cursorcolumn(const Editor *ed) {
    return ed->cursorcolumn ? 1 : 0;
}

_Static_assert(VIEW_GUTTERS_MAX <= SETTING_LIST_MAX, "gutters is a list setting");

static void set_gutters(Editor *ed, const i64 *values, isize count) {
    isize i;
    for (i = 0; i < count; i++) ed->gutters.items[i] = (ViewGutter)values[i];
    ed->gutters.count = (i32)count;
}

static isize get_gutters(const Editor *ed, i64 out[SETTING_LIST_MAX]) {
    i32 i;
    for (i = 0; i < ed->gutters.count; i++) out[i] = ed->gutters.items[i];
    return ed->gutters.count;
}

_Static_assert(EDITOR_STATUS_SEGMENTS_MAX <= SETTING_LIST_MAX, "status lines are list settings");

static void set_status_list(EditorStatusList *list, const i64 *values, isize count) {
    isize i;
    for (i = 0; i < count; i++) list->items[i] = (EditorStatusSegment)values[i];
    list->count = (i32)count;
}

static isize get_status_list(const EditorStatusList *list, i64 out[SETTING_LIST_MAX]) {
    i32 i;
    for (i = 0; i < list->count; i++) out[i] = list->items[i];
    return list->count;
}

static void set_status_left(Editor *ed, const i64 *values, isize count) {
    set_status_list(&ed->status_left, values, count);
}

static isize get_status_left(const Editor *ed, i64 out[SETTING_LIST_MAX]) {
    return get_status_list(&ed->status_left, out);
}

static void set_status_center(Editor *ed, const i64 *values, isize count) {
    set_status_list(&ed->status_center, values, count);
}

static isize get_status_center(const Editor *ed, i64 out[SETTING_LIST_MAX]) {
    return get_status_list(&ed->status_center, out);
}

static void set_status_right(Editor *ed, const i64 *values, isize count) {
    set_status_list(&ed->status_right, values, count);
}

static isize get_status_right(const Editor *ed, i64 out[SETTING_LIST_MAX]) {
    return get_status_list(&ed->status_right, out);
}

// The words of "gutters", in the order of ViewGutter, and of the status
// line's segments, in the order of EditorStatusSegment.
#define GUTTER_WORDS "diagnostics line-numbers diff spacer"
#define STATUS_WORDS                                                                               \
    "mode recording file-name file-modification-indicator file-disk-state buffer-index parsing "  \
    "language-server version-control pending-keys register diagnostics selections file-type "     \
    "file-encoding file-line-ending file-bom position"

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

static void set_workspace_config(Editor *ed, i64 value) {
    ed->workspace_config = value != 0;
}

static i64 get_workspace_config(const Editor *ed) {
    return ed->workspace_config ? 1 : 0;
}

// Every setting there is. The settings reference is generated from this.
// The words of "line-number" are in the order of ViewNumbers, those of
// "bufferline" in the order of EditorBufferline, those of the cursor shapes
// in the order of CursorShape, and those of "whitespace" in the order of
// ViewWhitespace; the value of "inline-diagnostics" is the number of
// severities shown, DiagnosticSeverity's order from "error"; the words of
// "gutters" and of the status line's parts are GUTTER_WORDS and STATUS_WORDS.
// "indent" is 0 for a tab, or the number of spaces in one level of indentation. "rulers" are text columns, counting
// from 1. "shell" is the program that runs shell command lines (editor/shell.h)
// and the words that go before the line.
static const Setting SETTINGS[] = {
    {"tab-width", 1, 16, set_tab_width, get_tab_width, false, NULL, 0, NULL, NULL, NULL, NULL,
     "Width of a tab character, in columns."},
    {"indent", 0, EDITOR_INDENT_MAX, set_indent, get_indent, false, NULL, 0, NULL, NULL, NULL,
     NULL, "One level of indentation: a tab if 0, otherwise that many spaces."},
    {"auto-pairs", 0, 1, set_auto_pairs, get_auto_pairs, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Type the closing bracket or quote together with the opening one."},
    {"which-key", 0, 1, set_which_key, get_which_key, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Show the keys that can follow a half-typed key sequence."},
    {"which-key-delay", 0, WHICH_KEY_DELAY_MAX_MS, set_which_key_delay, get_which_key_delay, false,
     NULL, 0, NULL, NULL, NULL, NULL, "Wait before showing those keys, in milliseconds."},
    {"mouse", 0, 1, set_mouse, get_mouse, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Let the mouse place the cursor, select and scroll."},
    {"scrolloff", 0, 1000, set_scrolloff, get_scrolloff, false, NULL, 0, NULL, NULL, NULL, NULL,
     "Lines to keep in view above and below the cursor."},
    {"history-size", 1, 65536, set_history_size, get_history_size, false, NULL, 0, NULL, NULL,
     NULL, NULL,
     "Most memory one buffer's undo history may take, in megabytes; for buffers opened afterwards."},
    {"undo-file", 0, 1, set_undo_file, get_undo_file, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Keep each file's undo history on disk, for later sessions; for files opened afterwards."},
    {"language-server-timeout", 1, LANGUAGE_SERVER_TIMEOUT_MAX_S, set_language_server_timeout,
     get_language_server_timeout, false, NULL, 0, NULL, NULL, NULL, NULL,
     "Wait for a language server's answer before giving up, in seconds."},
    {"line-number", 0, 0, set_line_number, get_line_number, false, "absolute relative both", 0,
     NULL, NULL, NULL, NULL,
     "What the line number column counts from: the top of the file, the cursor, or both."},
    {"bufferline", 0, 0, set_bufferline, get_bufferline, false, "multiple always never", 0, NULL,
     NULL, NULL, NULL, "When to show the line of open buffers at the top."},
    {"true-color", 0, 1, set_true_color, get_true_color, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Use 24-bit colour even where the terminal does not say it can."},
    {"escape-delay", 0, EDITOR_ESCAPE_DELAY_MAX_MS, set_escape_delay, get_escape_delay, false, NULL,
     0, NULL, NULL, NULL, NULL,
     "Wait for more of a key sequence after a lone Escape, in milliseconds."},
    {"cursor-shape-normal", 0, 0, set_cursor_shape_normal, get_cursor_shape_normal, false,
     "block underline bar", 0, NULL, NULL, NULL, NULL, "The cursor's shape in normal mode."},
    {"cursor-shape-insert", 0, 0, set_cursor_shape_insert, get_cursor_shape_insert, false,
     "block underline bar", 0, NULL, NULL, NULL, NULL, "The cursor's shape in insert mode."},
    {"cursor-shape-select", 0, 0, set_cursor_shape_select, get_cursor_shape_select, false,
     "block underline bar", 0, NULL, NULL, NULL, NULL, "The cursor's shape in select mode."},
    {"cursorline", 0, 1, set_cursorline, get_cursorline, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Highlight the line the cursor is on."},
    {"search-highlight", 0, 1, set_search_highlight, get_search_highlight, true, NULL, 0, NULL,
     NULL, NULL, NULL, "Highlight every match of the last search."},
    {"rulers", 1, 1000, NULL, NULL, false, NULL, EDITOR_RULERS_MAX, set_rulers, get_rulers, NULL,
     NULL, "Text columns to mark with a vertical line, counting from 1."},
    {"whitespace", 0, 0, set_whitespace, get_whitespace, false, "none all trailing", 0, NULL, NULL,
     NULL, NULL, "Which spaces and tabs are drawn as visible marks."},
    {"indent-guides", 0, 1, set_indent_guides, get_indent_guides, true, NULL, 0, NULL, NULL, NULL,
     NULL, "Draw a vertical line at each level of indentation."},
    {"rainbow-brackets", 0, 1, set_rainbow_brackets, get_rainbow_brackets, true, NULL, 0, NULL,
     NULL, NULL, NULL, "Colour brackets by how deeply they are nested (theme: rainbow.1 and up)."},
    {"soft-wrap", 0, 1, set_soft_wrap, get_soft_wrap, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Wrap long lines at the window's edge instead of scrolling sideways."},
    {"file-picker-show-hidden", 0, 1, set_file_picker_show_hidden, get_file_picker_show_hidden,
     true, NULL, 0, NULL, NULL, NULL, NULL, "List hidden files in the file picker."},
    {"picker-preview", 0, 1, set_picker_preview, get_picker_preview, true, NULL, 0, NULL, NULL,
     NULL, NULL, "Show a preview of the chosen item beside a picker's list."},
    {"shell", 0, 0, NULL, NULL, false, NULL, SHELL_WORDS_MAX, NULL, NULL, &SHELL_WORDS, NULL,
     "The program and arguments that run a shell command line, which is appended as the last word."},
    {"format-on-save", 0, 1, set_format_on_save, get_format_on_save, true, NULL, 0, NULL, NULL,
     NULL, NULL, "Format a file with its language server when it is saved."},
    {"insert-final-newline", 0, 1, set_insert_final_newline, get_insert_final_newline, true, NULL,
     0, NULL, NULL, NULL, NULL, "End a file with a line break when it is saved."},
    {"trim-trailing-whitespace", 0, 1, set_trim_trailing_whitespace, get_trim_trailing_whitespace,
     true, NULL, 0, NULL, NULL, NULL, NULL, "Remove spaces and tabs at the ends of lines on save."},
    {"editorconfig", 0, 1, set_editorconfig, get_editorconfig, true, NULL, 0, NULL, NULL, NULL,
     NULL, "Follow the .editorconfig files that cover a file."},
    {"jump-label-alphabet", 0, 0, NULL, NULL, false, NULL, 0, NULL, NULL, NULL,
     &JUMP_LABEL_ALPHABET, "The characters goto_word labels words with, best reached first."},
    {"auto-reload", 0, 1, set_auto_reload, get_auto_reload, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Reload a file that changed on disk, when the buffer has no unsaved changes."},
    {"search-smart-case", 0, 1, set_search_smart_case, get_search_smart_case, true, NULL, 0, NULL,
     NULL, NULL, NULL, "Match case only when the search has a capital letter in it."},
    {"search-wrap-around", 0, 1, set_search_wrap_around, get_search_wrap_around, true, NULL, 0,
     NULL, NULL, NULL, NULL, "Carry on a search from the other end of the file."},
    {"diff-gutter", 0, 1, set_diff_gutter, get_diff_gutter, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Mark in the gutter the lines that differ from the last commit."},
    {"inlay-hints", 0, 1, set_inlay_hints, get_inlay_hints, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Show the language server's inline hints, such as types and parameter names."},
    {"code-lens", 0, 1, set_code_lens, get_code_lens, true, NULL, 0, NULL, NULL, NULL, NULL,
     "Show the language server's code lenses, such as references and tests to run, after their "
     "lines."},
    {"inline-diagnostics", 0, 0, set_inline_diagnostics, get_inline_diagnostics, false,
     "off error warning info hint", 0, NULL, NULL, NULL, NULL,
     "Show a diagnostic's message after the end of its line, from this severity up."},
    {"cursorcolumn", 0, 1, set_cursorcolumn, get_cursorcolumn, true, NULL, 0, NULL, NULL, NULL,
     NULL, "Highlight the column the cursor is in."},
    {"gutters", 0, 0, NULL, NULL, false, GUTTER_WORDS, VIEW_GUTTERS_MAX, set_gutters, get_gutters,
     NULL, NULL, "The columns drawn left of the text, in order."},
    {"statusline-left", 0, 0, NULL, NULL, false, STATUS_WORDS, EDITOR_STATUS_SEGMENTS_MAX,
     set_status_left, get_status_left, NULL, NULL,
     "The segments at the left of the status line, in order."},
    {"statusline-center", 0, 0, NULL, NULL, false, STATUS_WORDS, EDITOR_STATUS_SEGMENTS_MAX,
     set_status_center, get_status_center, NULL, NULL,
     "The segments in the middle of the status line, shown when they fit."},
    {"statusline-right", 0, 0, NULL, NULL, false, STATUS_WORDS, EDITOR_STATUS_SEGMENTS_MAX,
     set_status_right, get_status_right, NULL, NULL,
     "The segments at the right of the status line, in order."},
    {"workspace-config", 0, 1, set_workspace_config, get_workspace_config, true, NULL, 0, NULL,
     NULL, NULL, NULL,
     "Lay the workspace's .celix/config.toml over this file, without its shell or its typed and "
     "macro bindings."},
    {"notification-timeout", 1, NOTIFICATION_TIMEOUT_MAX_MS, set_notification_timeout,
     get_notification_timeout, false, NULL, 0, NULL, NULL, NULL, NULL,
     "How long a notification stays in the corner, in milliseconds."},
    {"auto-save-focus-lost", 0, 1, set_auto_save_focus_lost, get_auto_save_focus_lost, true, NULL,
     0, NULL, NULL, NULL, NULL,
     "Write the buffers with changes when the terminal loses focus."},
    {"auto-save-delay", 0, AUTO_SAVE_DELAY_MAX_MS, set_auto_save_delay, get_auto_save_delay, false,
     NULL, 0, NULL, NULL, NULL, NULL,
     "Write a buffer with changes this many milliseconds after the last one; 0 is off."},
    {"ambiguous-width", 0, 0, set_ambiguous_width, get_ambiguous_width, false, "narrow wide", 0,
     NULL, NULL, NULL, NULL,
     "How wide the terminal draws East Asian ambiguous characters, such as Greek letters and box "
     "lines."},
    {"panel-width", PANEL_MIN_WIDTH, 1000, set_panel_width, get_panel_width, false, NULL, 0, NULL,
     NULL, NULL, NULL,
     "Columns the side panel of the file explorer takes, its edge included, when there is room."},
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

// The choice of `setting` at `place`.
static Str choice_word(const Setting *setting, i64 place) {
    Str choices = str_from_cstr(setting->choices), word = {0};
    isize at = 0;
    i64 i;
    for (i = 0; i <= place; i++) word = str_next_word(choices, &at);
    return word;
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

// What a list setting must be, for messages: of numbers, and of words.
#define LIST_SHAPE "%s must be a list of at most %d whole numbers from %d to %d"
#define LIST_WORDS_SHAPE "%s must be a list of at most %d of these, in quotes: %s"

// Gives a list setting the numbers, or the places of the words, in `value`,
// or records what is wrong with them, in which case the setting keeps what
// it had. A word that is not one of the choices is recorded on its own line.
static void apply_list(Editor *ed, const Setting *setting, toml_datum_t value) {
    i64 values[SETTING_LIST_MAX];
    bool ok = value.type == TOML_ARRAY && value.u.arr.size <= setting->list_max;
    int i;
    for (i = 0; ok && i < value.u.arr.size; i++) {
        toml_datum_t item = value.u.arr.elem[i];
        if (setting->choices && item.type == TOML_STRING) {
            Str word = {(const u8 *)item.u.str.ptr, item.u.str.len};
            values[i] = choice_place(setting, word);
            if (values[i] < 0) {
                problem(ed, item.lineno, "%s has no '%.*s': the choices are %s", setting->name,
                        (int)word.len, (const char *)word.ptr, setting->choices);
                return;
            }
            continue;
        }
        ok = !setting->choices && item.type == TOML_INT64 && item.u.int64 >= setting->min &&
             item.u.int64 <= setting->max;
        values[i] = ok ? item.u.int64 : 0;
    }
    if (ok) {
        setting->set_list(ed, values, value.u.arr.size);
    } else if (setting->choices) {
        problem(ed, value.lineno, LIST_WORDS_SHAPE, setting->name, (int)setting->list_max,
                setting->choices);
    } else {
        problem(ed, value.lineno, LIST_SHAPE, setting->name, (int)setting->list_max,
                (int)setting->min, (int)setting->max);
    }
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
        } else if (setting->words && ed->config.in_workspace) {
            problem(ed, value.lineno, "%s is a program to run: only your own file may set it",
                    setting->name);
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
            if (setting->choices) {
                Str word = choice_word(setting, values[i]);
                TRY(strbuf_appendf(&text, "%s\"%.*s\"", i > 0 ? ", " : "", (int)word.len,
                                   (const char *)word.ptr));
            } else {
                TRY(strbuf_appendf(&text, "%s%d", i > 0 ? ", " : "", (int)values[i]));
            }
        }
        TRY(strbuf_append_byte(&text, ']'));
        *out = strbuf_str(&text);
        return CX_OK;
    }
    value = setting->get(ed);
    if (setting->is_bool) return str_copy(a, value ? S("true") : S("false"), out);
    if (setting->choices) return str_copy(a, choice_word(setting, value), out);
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
        // The items may be written as in the file, "[80, 100]" or
        // ["diff", "spacer"], or plainly, "80 100" or diff spacer; "[]" is
        // none.
        i64 values[SETTING_LIST_MAX];
        isize count = 0, at = 0;
        while (at < value.len) {
            isize start, parsed = 0;
            Str item;
            while (at < value.len && memchr(" ,[]\"", value.ptr[at], 5)) at++;
            start = at;
            while (at < value.len && !memchr(" ,[]\"", value.ptr[at], 5)) at++;
            if (at == start) break;
            item = (Str){value.ptr + start, at - start};
            if (setting->choices && count < setting->list_max) {
                parsed = (isize)choice_place(setting, item);
                if (parsed < 0) {
                    return ERR(err, CX_ERR_INVALID_ARG, "%s has no '%.*s': the choices are %s",
                               setting->name, (int)item.len, (const char *)item.ptr,
                               setting->choices);
                }
            } else if (setting->choices) {
                return ERR(err, CX_ERR_INVALID_ARG, LIST_WORDS_SHAPE, setting->name,
                           (int)setting->list_max, setting->choices);
            } else if (count == setting->list_max || number_parse_count(item, &parsed) != CX_OK ||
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
        Status st = number_parse_count(value, &parsed);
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
// names nothing, says what is wrong in `err` with CX_ERR_INVALID_ARG or
// CX_ERR_NOT_FOUND; the step is then not to be used.
static Status parse_step(Editor *ed, Str text, ActionStep *out, Err *err) {
    isize command;
    *out = (ActionStep){0};
    if (text.len == 0) {
        return ERR(err, CX_ERR_INVALID_ARG,
                   "an empty binding does nothing: bind the key to \"no_op\" to unbind it");
    }
    if (text.ptr[0] == '@') {
        Key *keys = ARENA_ARRAY(&ed->config_arena, Key, text.len / 2 + 1);
        Str bad;
        if (!keys) return CX_ERR_OOM;
        if (key_parse_sequence(text, 1, keys, text.len / 2 + 1, &out->key_count, &bad) != CX_OK ||
            out->key_count == 0) {
            return ERR(err, CX_ERR_INVALID_ARG,
                       "a macro is '@' and then keys in key notation, separated by spaces; '%.*s' is not a key",
                       (int)bad.len, (const char *)bad.ptr);
        }
        out->command = ACTION_KEYS;
        out->keys = keys;
        return CX_OK;
    }
    if (text.ptr[0] == ':') {
        Str line = {text.ptr + 1, text.len - 1}, name = line;
        isize split = 0;
        while (split < line.len && line.ptr[split] != ' ') split++;
        name.len = split;
        if (typed_command_find(name) < 0) {
            return ERR(err, CX_ERR_NOT_FOUND, "there is no typed command ':%.*s'", (int)name.len,
                       (const char *)name.ptr);
        }
        out->command = ACTION_TYPED;
        return str_copy(&ed->config_arena, line, &out->typed);
    }
    command = command_find(text);
    if (command < 0) {
        return ERR(err, CX_ERR_NOT_FOUND, "there is no command called '%.*s'", (int)text.len,
                   (const char *)text.ptr);
    }
    out->command = (i32)command;
    return CX_OK;
}

// parse_step for a string of the file: what is wrong with it is recorded as
// a problem on its line and `*out_ok` is false; only running out of memory
// fails. A workspace's file may bind only commands by name: a typed command
// or a macro (which can type one) could run anything.
static Status resolve_step(Editor *ed, toml_datum_t value, ActionStep *out, bool *out_ok) {
    Str text = {(const u8 *)value.u.str.ptr, value.u.str.len};
    Err err = {0};
    Status st;
    if (ed->config.in_workspace && text.len > 0 && (text.ptr[0] == ':' || text.ptr[0] == '@')) {
        *out = (ActionStep){0};
        *out_ok = false;
        problem(ed, value.lineno, "a workspace's file cannot bind a typed command or a macro");
        return CX_OK;
    }
    st = parse_step(ed, text, out, &err);
    *out_ok = st == CX_OK;
    if (st == CX_OK || st == CX_ERR_OOM) return st;
    problem(ed, value.lineno, "%s", err.msg);
    return CX_OK;
}

// Binds the key sequence in `path` to the steps given. A key that ran a
// command cannot also lead to longer sequences, nor the reverse, so a new
// binding takes the place of the ones it makes unreachable. Doing that to
// what the defaults bind is deliberate (a user may replace a group of keys
// by one command, or a command by a group). Doing it to a binding the user
// made, in the file or with :bind, is a mistake, since two of the user's own
// bindings cannot both stand: `*out_notice` then says which was lost, in
// scratch memory; it is empty otherwise, and is also recorded as a problem
// on `line` unless that is 0. The new binding stands.
static Status bind_steps(Editor *ed, const KeyPath *path, const ActionStep *steps, isize count,
                         i32 line, Str *out_notice) {
    Action action = {NULL, count};
    UserBinding mine = {path->mode, path->depth, {{0, 0}}};
    StrBuf notice;
    isize i, k;
    i32 id;
    *out_notice = (Str){0};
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
                    NULL));

    strbuf_init(&notice, ed->scratch);
    for (i = 0; i < ed->user_bindings.len; i++) {
        const UserBinding *other = &ed->user_bindings.items[i];
        isize common = other->depth < path->depth ? other->depth : path->depth;
        StrBuf theirs, ours;
        bool related = other->mode == path->mode;
        for (k = 0; related && k < common; k++) related = key_eq(other->keys[k], path->keys[k]);
        if (!related) continue;
        if (notice.len == 0 && other->depth != path->depth) {
            strbuf_init(&theirs, ed->scratch);
            strbuf_init(&ours, ed->scratch);
            TRY(key_format_sequence(other->keys, other->depth, &theirs));
            TRY(key_format_sequence(path->keys, path->depth, &ours));
            TRY(strbuf_appendf(&notice,
                               other->depth < path->depth
                                   ? "[keys.%s] %.*s: the binding you made of '%.*s' is gone, "
                                     "as it now leads to this one"
                                   : "[keys.%s] %.*s: replaces the binding you made of '%.*s' "
                                     "below it",
                               path->mode_name, (int)ours.len, (const char *)ours.ptr,
                               (int)theirs.len, (const char *)theirs.ptr));
        }
        ed->user_bindings.len--;
        ed->user_bindings.items[i] = ed->user_bindings.items[ed->user_bindings.len];
        i--;
    }
    memcpy(mine.keys, path->keys, (usize)path->depth * sizeof mine.keys[0]);
    TRY(ARRAY_PUSH(&ed->config_arena, &ed->user_bindings, &mine));
    *out_notice = strbuf_str(&notice);
    if (line > 0 && notice.len > 0) {
        problem(ed, line, "%.*s", (int)notice.len, (const char *)notice.ptr);
    }
    return CX_OK;
}

static Status apply_binding(Editor *ed, KeyPath *path, toml_datum_t value);

// The entry of a table of keys that names the group of keys the table is.
// It cannot be a key: a key is one character or one of a fixed set of names,
// and none of those names begins with a "+".
#define GROUP_NAME_ENTRY "+name"

// Gives the group of keys that `path` leads to a name, shown in the which-key
// hints; both the "+name" entry of the file and ":bind <mode> <keys> +name ->
// <name>" come here. CX_ERR_INVALID_ARG for an empty name or no keys in
// `path`, CX_ERR_NOT_FOUND if no keys are bound under it; `err` says which.
static Status name_group(Editor *ed, const KeyPath *path, Str name, Err *err) {
    Status st;
    if (name.len == 0) {
        return ERR(err, CX_ERR_INVALID_ARG,
                   "\"" GROUP_NAME_ENTRY "\" must be a name in quotes, not an empty string");
    }
    if (path->depth == 0) {
        return ERR(err, CX_ERR_INVALID_ARG,
                   "\"" GROUP_NAME_ENTRY "\" names the keys of a table inside it, "
                   "for example space = { \"" GROUP_NAME_ENTRY "\" = \"Leader\" }");
    }
    st = keymap_set_name(&ed->keymaps[path->mode], &ed->config_arena, path->keys, path->depth,
                         name);
    if (st == CX_ERR_NOT_FOUND) {
        return ERR(err, st, "\"" GROUP_NAME_ENTRY "\" names a group, but no keys are bound under it");
    }
    return st;
}

// A table of keys: each entry extends the path by one key, except the one
// called "+name", whose string names the group the table makes (shown in the
// which-key hints). The name is set once the table's own bindings are, as it
// can only go on keys that lead somewhere.
static Status apply_key_table(Editor *ed, KeyPath *path, toml_datum_t table) {
    int i, named = -1;
    for (i = 0; i < table.u.tab.size; i++) {
        Str key_text = table_key(table, i);
        toml_datum_t value = table.u.tab.value[i];
        Key key;
        if (str_eq(key_text, S(GROUP_NAME_ENTRY))) {
            named = i;
            continue;
        }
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
    if (named >= 0) {
        toml_datum_t value = table.u.tab.value[named];
        Str name = {(const u8 *)value.u.str.ptr, value.type == TOML_STRING ? value.u.str.len : 0};
        Err err = {0};
        Status st = CX_OK;
        if (value.type != TOML_STRING) {
            problem(ed, value.lineno, "[keys.%s]: \"" GROUP_NAME_ENTRY "\" must be a name in quotes, not %s",
                    path->mode_name, type_name(value.type));
        } else {
            st = name_group(ed, path, name, &err);
            if (st != CX_OK && st != CX_ERR_OOM) {
                problem(ed, value.lineno, "[keys.%s]: %s", path->mode_name, err.msg);
                st = CX_OK;
            }
        }
        TRY(st);
    }
    return CX_OK;
}

static Status apply_binding(Editor *ed, KeyPath *path, toml_datum_t value) {
    ActionStep one;
    bool resolved;
    StrBuf shown;
    Str notice;

    switch (value.type) {
    case TOML_TABLE: return apply_key_table(ed, path, value);

    case TOML_STRING:
        TRY(resolve_step(ed, value, &one, &resolved));
        if (resolved) TRY(bind_steps(ed, path, &one, 1, value.lineno, &notice));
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
        if (ok) TRY(bind_steps(ed, path, steps, count, value.lineno, &notice));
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

static const struct {
    const char *name;
    i32 mode;
} KEY_MODES[] = {
    {"normal", MODE_NORMAL}, {"insert", MODE_INSERT}, {"select", MODE_SELECT},
    {"prompt", MODE_PROMPT}, {"picker", MODE_PICKER}, {"popup", KEYMAP_POPUP},
    {"shell", KEYMAP_SHELL}, {"menu", KEYMAP_MENU},   {"snippet", KEYMAP_SNIPPET},
    {"dialog", KEYMAP_DIALOG}, {"explorer", KEYMAP_EXPLORER},
};

const char *config_key_mode_name(isize index) {
    return index >= 0 && index < (isize)ARRAY_COUNT(KEY_MODES) ? KEY_MODES[index].name : NULL;
}

Status config_report_legacy_keys(Editor *ed) {
    ArenaMark mark = arena_mark(ed->scratch);
    Status st = CX_OK;
    isize i, k, m;
    ed->legacy_keys = true;
    for (i = 0; st == CX_OK && i < ed->user_bindings.len; i++) {
        const UserBinding *b = &ed->user_bindings.items[i];
        const char *mode = "";
        for (m = 0; m < (isize)ARRAY_COUNT(KEY_MODES); m++) {
            if (KEY_MODES[m].mode == b->mode) mode = KEY_MODES[m].name;
        }
        for (k = 0; k < b->depth; k++) {
            StrBuf key, other_key;
            Key other;
            if (!key_legacy_alias(b->keys[k], &other)) continue;
            strbuf_init(&key, ed->scratch);
            strbuf_init(&other_key, ed->scratch);
            st = key_format(b->keys[k], &key);
            if (st == CX_OK && other.code != 0) st = key_format(other, &other_key);
            if (st != CX_OK) break;
            if (other.code != 0) {
                problem(ed, 0,
                        "[keys.%s] %.*s: a terminal without the kitty keyboard protocol "
                        "cannot tell it from %.*s",
                        mode, (int)key.len, (const char *)key.ptr, (int)other_key.len,
                        (const char *)other_key.ptr);
            } else {
                problem(ed, 0,
                        "[keys.%s] %.*s: a terminal without the kitty keyboard protocol "
                        "sends the character the key types, not Shift and the key",
                        mode, (int)key.len, (const char *)key.ptr);
            }
            break;
        }
    }
    arena_rewind(mark);
    return st;
}

static Status apply_keys(Editor *ed, toml_datum_t keys) {
    int i;
    usize m;
    for (i = 0; i < keys.u.tab.size; i++) {
        Str name = table_key(keys, i);
        toml_datum_t table = keys.u.tab.value[i];
        KeyPath path = {MODE_NORMAL, NULL, {{0, 0}}, 0};
        for (m = 0; m < ARRAY_COUNT(KEY_MODES); m++) {
            if (str_eq(name, str_from_cstr(KEY_MODES[m].name))) {
                path.mode = KEY_MODES[m].mode;
                path.mode_name = KEY_MODES[m].name;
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

// Reads the front of a :bind or :unbind line: a mode, then keys in key
// notation, then if `with_target` the word "->" and what follows it (the
// target, trimmed, in `*out_target`). "->" is no key, so it cannot be taken
// for one. A last key word "+name" is not a key either: `*out_group` is then
// true and the keys are those before it, which may be none. Keys written as
// pasted text are refused: nothing can press them.
static Status read_key_path(Str line, bool with_target, KeyPath *path, Str *out_target,
                            bool *out_group, Err *err) {
    const char *usage = with_target ? "usage: bind <mode> <keys> -> <command>"
                                    : "usage: unbind <mode> <keys>";
    isize at = 0, keys_from, keys_to, before_group = 0, i;
    Str word = str_next_word(line, &at), bad, keys_text;
    bool arrow = false;
    Status st;

    *path = (KeyPath){MODE_NORMAL, NULL, {{0, 0}}, 0};
    *out_target = (Str){0};
    *out_group = false;
    for (i = 0; i < (isize)ARRAY_COUNT(KEY_MODES) && !path->mode_name; i++) {
        if (str_eq(word, str_from_cstr(KEY_MODES[i].name))) {
            path->mode = KEY_MODES[i].mode;
            path->mode_name = KEY_MODES[i].name;
        }
    }
    if (word.len == 0) return ERR(err, CX_ERR_INVALID_ARG, "%s", usage);
    if (!path->mode_name) {
        return ERR(err, CX_ERR_NOT_FOUND,
                   "there is no keymap called '%.*s' (normal, insert, select, prompt, picker, "
                   "popup, shell, menu, snippet)",
                   (int)word.len, (const char *)word.ptr);
    }
    keys_from = keys_to = at;
    for (;;) {
        word = str_next_word(line, &at);
        if (word.len == 0) break;
        if (str_eq(word, S("->"))) {
            arrow = true;
            break;
        }
        *out_group = with_target && str_eq(word, S(GROUP_NAME_ENTRY));
        before_group = keys_to;
        keys_to = at;
    }
    if (arrow != with_target) return ERR(err, CX_ERR_INVALID_ARG, "%s", usage);
    if (*out_group) keys_to = before_group;
    keys_text = (Str){line.ptr + keys_from, keys_to - keys_from};
    st = key_parse_sequence(keys_text, 0, path->keys, KEYMAP_MAX_SEQUENCE, &path->depth, &bad);
    if (st == CX_ERR_OVERFLOW) {
        return ERR(err, CX_ERR_INVALID_ARG, "a key sequence can be at most %d keys long",
                   KEYMAP_MAX_SEQUENCE);
    }
    if (st != CX_OK) {
        return ERR(err, st, "'%.*s' is not a key", (int)bad.len, (const char *)bad.ptr);
    }
    for (i = 0; i < path->depth; i++) {
        if (path->keys[i].mods & KEY_MOD_PASTE) {
            return ERR(err, CX_ERR_INVALID_ARG,
                       "no key can be pasted text, so keys written paste:... would never match; "
                       "they belong in a macro");
        }
    }
    if (path->depth == 0 && !*out_group) return ERR(err, CX_ERR_INVALID_ARG, "%s", usage);
    if (arrow) {
        *out_target = str_trim((Str){line.ptr + at, line.len - at});
        if (out_target->len == 0) return ERR(err, CX_ERR_INVALID_ARG, "%s", usage);
    }
    return CX_OK;
}

Status config_bind(Editor *ed, Str line, Str *out_notice, Err *err) {
    KeyPath path;
    Str target;
    ActionStep *steps;
    isize count = 0, at = 0;
    bool names_group;

    *out_notice = (Str){0};
    TRY(read_key_path(line, true, &path, &target, &names_group, err));
    if (names_group) {
        TRY(name_group(ed, &path, target, err));
        ed->config_is_default = false;
        return CX_OK;
    }
    steps = ARENA_ARRAY(ed->scratch, ActionStep, target.len / 2 + 1);
    if (!steps) return CX_ERR_OOM;
    while (at < target.len) {
        isize start = at, word_at, end = target.len;
        Str step;
        while (start < target.len && target.ptr[start] == ' ') start++;
        word_at = start;
        if (start < target.len && target.ptr[start] != '@') {
            for (;;) {
                Str word = str_next_word(target, &word_at);
                if (word.len == 0) break;
                if (str_eq(word, S(";"))) {
                    end = word_at - 1;
                    break;
                }
            }
        }
        step = str_trim((Str){target.ptr + start, end - start});
        at = end < target.len ? end + 1 : target.len;
        TRY(parse_step(ed, step, &steps[count++], err));
    }
    TRY(bind_steps(ed, &path, steps, count, 0, out_notice));
    ed->config_is_default = false;
    return CX_OK;
}

Status config_unbind(Editor *ed, Str line, Err *err) {
    KeyPath path;
    Str target;
    i32 state = 0, command;
    isize i, k;
    bool names_group;

    TRY(read_key_path(line, false, &path, &target, &names_group, err));
    for (i = 0; i < path.depth; i++) {
        KeymapStep step = keymap_step(&ed->keymaps[path.mode], &state, path.keys[i], &command);
        if (step == KEYMAP_UNBOUND || (step == KEYMAP_MATCHED && i + 1 < path.depth)) {
            return ERR(err, CX_ERR_NOT_FOUND, "those keys are not bound in %s", path.mode_name);
        }
    }
    TRY(keymap_bind(&ed->keymaps[path.mode], &ed->config_arena, path.keys, path.depth,
                    KEYMAP_NO_COMMAND, NULL));
    for (i = 0; i < ed->user_bindings.len; i++) {
        const UserBinding *other = &ed->user_bindings.items[i];
        bool below = other->mode == path.mode && other->depth >= path.depth;
        for (k = 0; below && k < path.depth; k++) below = key_eq(other->keys[k], path.keys[k]);
        if (!below) continue;
        ed->user_bindings.len--;
        ed->user_bindings.items[i] = ed->user_bindings.items[ed->user_bindings.len];
        i--;
    }
    ed->config_is_default = false;
    return CX_OK;
}

// ---------------------------------------------------------------------------
// [theme] and theme files
// ---------------------------------------------------------------------------

// How many theme files a chain of `inherits` may go through, and how large
// one may be.
#define THEME_INHERITS_MAX 8
#define THEME_FILE_MAX_BYTES MB(1)

// The palettes a style's colours may be named from: its own theme's first,
// then those of the themes it inherits, nearest first. An entry is NULL
// where a theme has none, or one of the wrong shape.
typedef struct ThemePalettes {
    const toml_datum_t *items[THEME_INHERITS_MAX + 1];
    isize count;
} ThemePalettes;

// A colour as the file gives it: a string (see theme_color_from_name), a
// whole number for one of the terminal's 256, or a name from a palette.
// A value that is none of these is recorded as a problem.
static bool read_color(Editor *ed, const ThemePalettes *palettes, toml_datum_t value, Color *out) {
    Str name;
    isize p;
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
    // The palettes' names come first, so that a theme may give "red" a
    // red of its own.
    for (p = 0; p < palettes->count; p++) {
        const toml_datum_t *palette = palettes->items[p];
        for (i = 0; palette && i < palette->u.tab.size; i++) {
            toml_datum_t entry = palette->u.tab.value[i];
            if (!str_eq(table_key(*palette, i), name)) continue;
            // An entry that is itself wrong has been reported with its palette.
            return entry.type == TOML_STRING &&
                   theme_color_from_name((Str){(const u8 *)entry.u.str.ptr, entry.u.str.len}, out);
        }
    }
    if (theme_color_from_name(name, out)) return true;
    problem(ed, value.lineno,
            "'%.*s' is not a colour: use a name (red, light-blue, gray), \"#rrggbb\", "
            "a number from 0 to 255, or a name from [theme.palette]",
            (int)name.len, (const char *)name.ptr);
    return false;
}

// A style as the file gives it: a string, which is the foreground, or a
// table of fg, bg, underline and modifiers. False, with the problems
// recorded, if any part of it is wrong: half a style is not applied.
static bool read_style(Editor *ed, const ThemePalettes *palettes, Str key, toml_datum_t value,
                       Style *out) {
    bool ok = true;
    int i, m;
    *out = (Style){COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    if (value.type == TOML_STRING || value.type == TOML_INT64) {
        return read_color(ed, palettes, value, &out->fg);
    }
    if (value.type != TOML_TABLE) {
        problem(ed, value.lineno,
                "%.*s must be a colour, or a table of fg, bg, underline and modifiers, not %s",
                (int)key.len, (const char *)key.ptr, type_name(value.type));
        return false;
    }
    for (i = 0; i < value.u.tab.size; i++) {
        Str field = table_key(value, i);
        toml_datum_t part = value.u.tab.value[i];
        if (str_eq(field, S("fg"))) {
            ok = read_color(ed, palettes, part, &out->fg) && ok;
        } else if (str_eq(field, S("bg"))) {
            ok = read_color(ed, palettes, part, &out->bg) && ok;
        } else if (str_eq(field, S("underline")) && part.type == TOML_TABLE) {
            for (m = 0; m < part.u.tab.size; m++) {
                Str which = table_key(part, m);
                toml_datum_t item = part.u.tab.value[m];
                Str name = {(const u8 *)item.u.str.ptr,
                            item.type == TOML_STRING ? item.u.str.len : 0};
                u32 shape = 0;
                if (str_eq(which, S("color"))) {
                    ok = read_color(ed, palettes, item, &out->underline) && ok;
                } else if (str_eq(which, S("style")) && item.type == TOML_STRING &&
                           theme_underline_from_name(name, &shape)) {
                    out->attrs |= shape;
                } else if (str_eq(which, S("style"))) {
                    problem(ed, item.lineno,
                            "%.*s: an underline's style is one of \"line\", \"curl\", "
                            "\"dotted\", \"dashed\", \"double\"",
                            (int)key.len, (const char *)key.ptr);
                    ok = false;
                } else {
                    problem(ed, item.lineno,
                            "%.*s: an underline has a style and a color, not '%.*s'", (int)key.len,
                            (const char *)key.ptr, (int)which.len, (const char *)which.ptr);
                    ok = false;
                }
            }
        } else if (str_eq(field, S("underline"))) {
            problem(ed, part.lineno, "%.*s: underline must be a table of style and color, not %s",
                    (int)key.len, (const char *)key.ptr, type_name(part.type));
            ok = false;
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
                    "%.*s: a style has fg, bg, underline and modifiers, not '%.*s' "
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

// Lays the styles of one theme's table over the editor's theme: `table` is
// [theme] of config.toml (`in_config`) or the whole of a theme file. Its
// palette is `palettes->items[0]`, which is filled in here; the rest are
// those of the themes it inherits, already checked.
static Status apply_styles(Editor *ed, toml_datum_t table, bool in_config,
                           ThemePalettes *palettes) {
    const char *styles = in_config ? "[theme]" : "the theme";
    const char *palette_name = in_config ? "[theme.palette]" : "[palette]";
    ArenaMark mark = arena_mark(ed->scratch);
    const toml_datum_t *palette = NULL;
    isize count = table.u.tab.size, i;
    i32 *order = ARENA_ARRAY(ed->scratch, i32, count > 0 ? count : 1);

    if (!order) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        order[i] = (i32)i;
        if (!str_eq(table_key(table, (int)i), S("palette"))) continue;
        palette = &table.u.tab.value[i];
        if (palette->type != TOML_TABLE) {
            problem(ed, palette->lineno, "%s must be a table of names and colours, not %s",
                    palette_name, type_name(palette->type));
            palette = NULL;
        }
    }
    palettes->items[0] = palette;
    // The palette's own colours are checked once, here, not at each use.
    for (i = 0; palette && i < palette->u.tab.size; i++) {
        Color colour;
        Str name = table_key(*palette, (int)i);
        toml_datum_t value = palette->u.tab.value[i];
        Str text = {(const u8 *)value.u.str.ptr, value.type == TOML_STRING ? value.u.str.len : 0};
        if (value.type == TOML_STRING && theme_color_from_name(text, &colour)) continue;
        problem(ed, value.lineno,
                "%s %.*s must be a colour: a name, \"#rrggbb\" or \"0\" to \"255\"", palette_name,
                (int)name.len, (const char *)name.ptr);
    }

    sort_array(order, count, sizeof order[0], by_key_length, &table);
    for (i = 0; i < count; i++) {
        Str key = table_key(table, order[i]);
        toml_datum_t value = table.u.tab.value[order[i]];
        Style style;
        ThemeKey set;
        if (str_eq(key, S("palette")) || str_eq(key, S("inherits"))) continue;
        if (!read_style(ed, palettes, key, value, &style)) continue;
        set = theme_set(&ed->theme, key, style);
        if (set == THEME_KEY_UNKNOWN) {
            problem(ed, value.lineno, "%s has no style called '%.*s'", styles, (int)key.len,
                    (const char *)key.ptr);
        } else if (set == THEME_KEY_FULL) {
            problem(ed, value.lineno, "'%.*s' is not used: a theme can style %d names of text",
                    (int)key.len, (const char *)key.ptr, THEME_SCOPES_MAX - 1);
        }
    }
    arena_rewind(mark);
    return CX_OK;
}

Status config_theme_dirs(const Editor *ed, Arena *a, Str out[CONFIG_THEME_DIRS_MAX],
                         isize *out_count) {
    Str runtime[EDITOR_RUNTIME_DIRS], dir;
    const Str *dirs = ed->languages.runtime_dirs;
    isize count = ed->languages.runtime_dir_count, n = 0, i;
    Status st = CX_OK;
    *out_count = 0;
    if (count == 0) {
        TRY(editor_runtime_dirs(a, runtime, &count));
        dirs = runtime;
    }
    st = std_dir_get(a, STD_DIR_CONFIG, &dir);
    if (st == CX_OK) {
        st = path_join(a, dir, S("themes"), &out[n++]);
    } else if (st == CX_ERR_NOT_FOUND) {
        st = CX_OK;
    }
    for (i = 0; st == CX_OK && i < count; i++) st = path_join(a, dirs[i], S("themes"), &out[n++]);
    if (st == CX_OK) *out_count = n;
    return st;
}

// Reads the file of the theme called `name` into `a`: `<name>.toml` in the
// first of the theme directories (config_theme_dirs) that has one. Its
// path and text go in `*out_path` and `*out_text`. CX_ERR_NOT_FOUND if no
// directory has it, CX_ERR_INVALID_ARG if `name` is not a plain file name;
// a file that is there and cannot be read fails as file_read_all does.
static Status theme_file_read(const Editor *ed, Arena *a, Str name, Str *out_path, Str *out_text,
                              Err *err) {
    Str dirs[CONFIG_THEME_DIRS_MAX], file;
    isize count = 0, i;
    Status st = CX_ERR_NOT_FOUND;
    *out_path = (Str){0};
    *out_text = (Str){0};
    for (i = 0; i < name.len; i++) {
        u8 c = name.ptr[i];
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                     c == '_' || c == '-' || (c == '.' && i > 0);
        if (!plain) break;
    }
    if (name.len == 0 || i < name.len) {
        return ERR(err, CX_ERR_INVALID_ARG, "'%.*s' is not the name of a theme", (int)name.len,
                   (const char *)name.ptr);
    }
    TRY(config_theme_dirs(ed, a, dirs, &count));
    TRY(str_concat(a, name, S(".toml"), &file));
    for (i = 0; i < count && st == CX_ERR_NOT_FOUND; i++) {
        TRY(path_join(a, dirs[i], file, out_path));
        st = file_read_all(a, *out_path, (isize)THEME_FILE_MAX_BYTES, out_text, err);
    }
    if (st == CX_ERR_NOT_FOUND) {
        *out_path = (Str){0};
        return ERR(err, st,
                   "there is no theme called '%.*s': none is built in, and no %.*s is in %s",
                   (int)name.len, (const char *)name.ptr, (int)file.len, (const char *)file.ptr,
                   count > 0 ? "the theme directories" : "a theme directory, as there are none");
    }
    if (st != CX_OK) *out_path = (Str){0};
    return st;
}

// Makes the editor's theme the one called `name` (empty for the default)
// with `own`, the [theme] table of config.toml, laid over it if there is
// one; `own`'s `inherits` then names the theme instead. `line` is where
// `name` was given, 0 if not in the file. A theme file may inherit a
// built-in theme or another file, up to THEME_INHERITS_MAX files.
//
// A problem is recorded against the file it is in. What cannot be had (a
// theme that is not there, a file that does not parse, a circle of themes
// inheriting each other) falls back to the default theme under what was
// read; a style that is wrong keeps the one beneath.
static Status apply_theme(Editor *ed, Str name, i32 line, const toml_datum_t *own) {
    ArenaMark mark = arena_mark(ed->scratch);
    toml_result_t parsed[THEME_INHERITS_MAX];
    toml_datum_t tables[THEME_INHERITS_MAX + 1];
    Str paths[THEME_INHERITS_MAX + 1], names[THEME_INHERITS_MAX];
    ThemePalettes palettes = {{0}, 0};
    isize count = 0, files = 0, i, k;
    ThemeBase base = THEME_ONE_DARK;
    Str chosen = {0};
    Status st = CX_OK;

    ed->theme_chosen = true;
    if (own) {
        tables[0] = *own;
        paths[0] = (Str){0};
        count = 1;
    }
    // From the theme chosen down to the built-in one under it.
    for (;;) {
        Str path, text;
        Err why = {0};
        ed->config.reading = count > 0 ? paths[count - 1] : (Str){0};
        if (count > 0) {
            toml_datum_t inherits = toml_get(tables[count - 1], "inherits");
            name = (Str){0};
            line = inherits.lineno;
            if (inherits.type == TOML_STRING) {
                name = (Str){(const u8 *)inherits.u.str.ptr, inherits.u.str.len};
            } else if (inherits.type != TOML_UNKNOWN) {
                problem(ed, line, "inherits must be the name of a theme, not %s",
                        type_name(inherits.type));
            }
        }
        if (name.len == 0) break;
        if (theme_base_from_name(name, &base)) {
            if (chosen.len == 0) chosen = name;
            break;
        }
        for (k = 0; k < files && !str_eq(names[k], name); k++) continue;
        if (k < files) {
            problem(ed, line, "themes inherit each other in a circle: '%.*s' is not read again",
                    (int)name.len, (const char *)name.ptr);
            break;
        }
        if (files == THEME_INHERITS_MAX) {
            problem(ed, line, "themes inherit more than %d deep: '%.*s' is not read",
                    THEME_INHERITS_MAX, (int)name.len, (const char *)name.ptr);
            break;
        }
        st = theme_file_read(ed, ed->scratch, name, &path, &text, &why);
        if (st == CX_ERR_OOM) break;
        if (st != CX_OK) {
            problem(ed, line, "%s", why.msg);
            st = CX_OK;
            break;
        }
        st = str_copy(&ed->config_arena, path, &paths[count]);
        if (st != CX_OK) break;
        ed->config.reading = paths[count];
        parsed[files] = toml_parse((const char *)text.ptr, (int)text.len);
        if (!parsed[files].ok) {
            problem(ed, 0, "%s", parsed[files].errmsg);
            toml_free(parsed[files]);
            break;
        }
        if (chosen.len == 0) chosen = name;
        names[files] = name;
        tables[count++] = parsed[files++].toptab;
    }

    // Then each laid over the one beneath it, with its palette and theirs.
    ed->theme = theme_base(base);
    for (i = count - 1; i >= 0 && st == CX_OK; i--) {
        for (k = palettes.count; k > 0; k--) palettes.items[k] = palettes.items[k - 1];
        palettes.count++;
        ed->config.reading = paths[i];
        st = apply_styles(ed, tables[i], own && i == 0, &palettes);
    }
    ed->config.reading = (Str){0};
    for (i = 0; i < files; i++) toml_free(parsed[i]);
    arena_rewind(mark);
    TRY(st);
    theme_finish(&ed->theme);
    if (chosen.len == 0) chosen = str_from_cstr(theme_base_name(THEME_ONE_DARK));
    st = str_copy(&ed->config_arena, chosen, &ed->theme_name);
    editor_theme_changed(ed);
    return st;
}

Status config_theme(Editor *ed, Str name, Err *err) {
    ArenaMark mark = arena_mark(ed->scratch);
    ThemeBase base;
    Str path, text;
    Status st = CX_OK;
    if (!theme_base_from_name(name, &base)) {
        st = theme_file_read(ed, ed->scratch, name, &path, &text, err);
    }
    arena_rewind(mark);
    TRY(st);
    ed->config_is_default = false;
    return apply_theme(ed, name, 0, NULL);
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
        } else if (is_theme && value.type == TOML_STRING) {
            st = apply_theme(ed, (Str){(const u8 *)value.u.str.ptr, value.u.str.len}, value.lineno,
                             NULL);
        } else if (is_theme && value.type != TOML_TABLE) {
            problem(ed, value.lineno, "theme must be the name of a theme, or a table, not %s",
                    type_name(value.type));
        } else if (value.type != TOML_TABLE) {
            problem(ed, value.lineno, "[%.*s] must be a table, not %s", (int)key.len,
                    (const char *)key.ptr, type_name(value.type));
        } else if (is_editor) {
            apply_settings(ed, value);
        } else if (is_theme) {
            st = apply_theme(ed, (Str){0}, 0, &value);
        } else {
            st = apply_keys(ed, value);
        }
    }
    toml_free(parsed);
    if (st == CX_OK && ed->legacy_keys) st = config_report_legacy_keys(ed);
    return st;
}

Status config_apply_workspace(Editor *ed, Str path, Str toml) {
    Status st;
    TRY(str_copy(&ed->config_arena, path, &ed->config.workspace));
    ed->config.in_workspace = true;
    st = config_apply(ed, toml);
    ed->config.in_workspace = false;
    return st;
}

Status config_settings_reference(const Editor *ed, Arena *scratch, StrBuf *out) {
    usize s;
    TRY(strbuf_append(out, S("# Settings\n\n"
                             "Generated by `celix --settings`; do not edit it by hand.\n\n"
                             "Each is set under `[editor]` in the configuration file, or for the "
                             "session with `:set <name> <value>`.\n\n"
                             "| Setting | Values | Default | Description |\n"
                             "|---|---|---|---|\n")));
    for (s = 0; s < ARRAY_COUNT(SETTINGS); s++) {
        const Setting *setting = &SETTINGS[s];
        Str choices = str_from_cstr(setting->choices), value = {0};
        isize at = 0, place;
        ArenaMark mark;
        Status st;

        TRY(strbuf_appendf(out, "| `%s` | ", setting->name));
        if (setting->text) {
            TRY(strbuf_append(out, S("text")));
        } else if (setting->words) {
            TRY(strbuf_appendf(out, "1 to %d words", (int)setting->list_max));
        } else if (setting->list_max > 0 && setting->choices) {
            TRY(strbuf_appendf(out, "a list of up to %d of: ", (int)setting->list_max));
            for (place = 0; at < choices.len; place++) {
                Str word = str_next_word(choices, &at);
                TRY(strbuf_appendf(out, "%s`\"%.*s\"`", place > 0 ? ", " : "", (int)word.len,
                                   (const char *)word.ptr));
            }
        } else if (setting->list_max > 0) {
            TRY(strbuf_appendf(out, "up to %d whole numbers, each %d to %d", (int)setting->list_max,
                               (int)setting->min, (int)setting->max));
        } else if (setting->choices) {
            for (place = 0; at < choices.len; place++) {
                Str word = str_next_word(choices, &at);
                TRY(strbuf_appendf(out, "%s`\"%.*s\"`", place > 0 ? ", " : "", (int)word.len,
                                   (const char *)word.ptr));
            }
        } else if (setting->is_bool) {
            TRY(strbuf_append(out, S("`true` or `false`")));
        } else {
            TRY(strbuf_appendf(out, "%d to %d", (int)setting->min, (int)setting->max));
        }

        mark = arena_mark(scratch);
        st = setting->words ? CX_OK
                            : config_get(ed, scratch, str_from_cstr(setting->name), &value, NULL);
        if (st == CX_OK) st = strbuf_append(out, S(" | `"));
        if (st == CX_OK) st = markdown_append_cell(out, setting->words ? S("system shell") : value);
        if (st == CX_OK) st = strbuf_append(out, S("` | "));
        arena_rewind(mark);
        TRY(st);
        TRY(markdown_append_cell(out, str_from_cstr(setting->doc)));
        TRY(strbuf_append(out, S(" |\n")));
    }
    return CX_OK;
}

Status config_default_path(Arena *a, Str *out) {
    Str ours;
    *out = (Str){0};
    TRY(std_dir_get(a, STD_DIR_CONFIG, &ours));
    return path_join(a, ours, S("config.toml"), out);
}
