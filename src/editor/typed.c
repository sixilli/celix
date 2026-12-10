// Typed commands: what can be entered on the command line after ":".
#include "editor/command.h"

#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "editor/config.h"
#include "editor/shell.h"
#include "platform/file.h"
#include "platform/os.h"

// ---------------------------------------------------------------------------
// The commands
// ---------------------------------------------------------------------------

// `path` with a leading "~" meaning the user's home directory, in the
// scratch arena. A path that is left as written if there is no home to be
// found.
static Status expand_home(Editor *ed, Str path, Str *out) {
    Str home;
    if (os_home_dir(ed->scratch, &home) != CX_OK) home = (Str){0};
    return path_expand_home(ed->scratch, path, home, out);
}

// Saves the document, to `path` if one is given. Reports the outcome in the
// message line either way. Without `force`, a file that is not this
// document's own, or that another program has changed since it was read, is
// not written over. A file another buffer holds is never taken.
static Status save_document(Editor *ed, Str path, bool force) {
    Err err = {0};
    Str old_path = {0};
    isize old_saved = ed->doc->saved_revision, old_drops = ed->doc->history_drops;
    bool old_known = ed->doc->disk_known, old_exists = ed->doc->disk_exists;
    FileStat old_disk = ed->doc->disk;
    Status st = CX_OK;
    if (path.len > 0) {
        st = expand_home(ed, path, &path);
        if (st != CX_OK) {
            editor_message(ed, true, "cannot use that file name: %s", status_name(st));
            return st;
        }
        Buffer *holder = editor_buffer_for_path(ed, path);
        if (holder && holder != ed->buffer) {
            editor_message(ed, true, "%.*s is already open in another buffer", (int)path.len,
                           (const char *)path.ptr);
            return CX_ERR_EXISTS;
        }
        if (!holder && !force && file_exists(ed->scratch, path)) {
            editor_message(ed, true, "%.*s already exists (add ! to write over it)",
                           (int)path.len, (const char *)path.ptr);
            return CX_ERR_EXISTS;
        }
        // Under another name it is another document to its language
        // server: closed there now, and opened again under the new one.
        language_servers_closing(ed, ed->buffer);
        st = str_copy(ed->scratch, ed->doc->path, &old_path);
        if (st == CX_OK) st = document_set_path(ed->doc, path);
    }
    if (st != CX_OK) {
        editor_message(ed, true, "cannot use that file name: %s", status_name(st));
        return st;
    }
    st = document_save(ed->doc, ed->scratch, ed->now_ms, force, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s%s", err.msg,
                       st == CX_ERR_CHANGED     ? " (add ! to write over it)"
                       : st == CX_ERR_READ_ONLY ? " (add ! to write anyway)"
                                                : "");
        // A write that failed does not change which file the document
        // belongs to, nor what is known of that file. The saved revision
        // is forgotten if the history was dropped on the way.
        if (path.len > 0 && document_set_path(ed->doc, old_path) == CX_OK) {
            ed->doc->saved_revision = ed->doc->history_drops == old_drops ? old_saved : -1;
            ed->doc->disk_known = old_known;
            ed->doc->disk_exists = old_exists;
            ed->doc->disk = old_disk;
        }
        return st;
    }
    language_servers_saved(ed, ed->buffer);
    editor_message(ed, false, "Wrote %d bytes to %.*s%s", (int)ed->doc->text.len,
                   (int)ed->doc->path.len, (const char *)ed->doc->path.ptr,
                   ed->doc->saved_in_place ? " in place (a new file could not replace it)" : "");
    return CX_OK;
}

static Status write_document(Editor *ed, Str path) {
    return save_document(ed, path, false);
}

static Status write_document_force(Editor *ed, Str path) {
    return save_document(ed, path, true);
}

// Saves the document only if it has unsaved changes, on the same terms as
// `:write`.
static Status typed_update(Editor *ed, Str argument) {
    if (!document_is_modified(ed->doc)) {
        editor_message(ed, false, "No unsaved changes");
        return CX_OK;
    }
    return write_document(ed, argument);
}

// Reads the buffer's file again in place of its text. Unsaved changes are
// refused unless `force`; with it they are discarded, though undo can still
// bring them back.
static Status reload_document(Editor *ed, bool force) {
    Err err = {0};
    Str name = editor_buffer_name(ed->buffer);
    Status st;
    if (ed->doc->path.len == 0) {
        editor_message(ed, true, "This buffer has no file to reload");
        return CX_ERR_INVALID_ARG;
    }
    if (!force && document_is_modified(ed->doc)) {
        editor_message(ed, true, "%.*s has unsaved changes (add ! to discard them)",
                       (int)name.len, (const char *)name.ptr);
        return CX_ERR_BUSY;
    }
    st = document_reload(ed->doc, ed->scratch, ed->now_ms, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
        return st;
    }
    editor_message(ed, false, "Reloaded %.*s", (int)name.len, (const char *)name.ptr);
    return CX_OK;
}

static Status typed_reload(Editor *ed, Str argument) {
    (void)argument;
    return reload_document(ed, false);
}

static Status typed_reload_force(Editor *ed, Str argument) {
    (void)argument;
    return reload_document(ed, true);
}

// Says which buffers have unsaved changes, other than `except` if it is not
// NULL, and how to go ahead regardless.
static void report_unsaved(Editor *ed, const Buffer *except, const char *what) {
    StrBuf names;
    isize i, count = 0;
    bool listing = true;
    strbuf_init(&names, ed->scratch);
    for (i = 0; i < ed->buffer_count; i++) {
        const Buffer *b = ed->buffers[i];
        Str name = editor_buffer_name(b);
        if (b == except || !document_is_modified(&b->doc)) continue;
        count++;
        // Best effort: a list cut short still says enough.
        if (listing && strbuf_appendf(&names, "%s%.*s", names.len > 0 ? ", " : "", (int)name.len,
                                      (const char *)name.ptr) != CX_OK) {
            listing = false;
        }
    }
    editor_message(ed, true, "Unsaved changes in %d buffer%s (%.*s): add ! to %s anyway",
                   (int)count, count == 1 ? "" : "s", (int)names.len, (const char *)names.ptr,
                   what);
}

// Ends the session; without `force`, not while a buffer has unsaved changes.
static Status quit_all(Editor *ed, bool force) {
    if (!force && editor_modified_count(ed) > 0) {
        report_unsaved(ed, NULL, "quit");
        return CX_ERR_BUSY;
    }
    ed->quit = true;
    return CX_OK;
}

// Closes the window being edited, if there are others: its buffer stays
// open, so nothing is lost and nothing is asked. In the last window, quits as
// quit_all does.
static Status quit_window(Editor *ed, bool force) {
    if (ed->layout.window_count > 1) return editor_close_window(ed, ed->window);
    return quit_all(ed, force);
}

static Status typed_quit(Editor *ed, Str argument) {
    (void)argument;
    return quit_window(ed, false);
}

static Status typed_quit_force(Editor *ed, Str argument) {
    (void)argument;
    return quit_window(ed, true);
}

static Status typed_quit_all(Editor *ed, Str argument) {
    (void)argument;
    return quit_all(ed, false);
}

static Status typed_quit_all_force(Editor *ed, Str argument) {
    (void)argument;
    return quit_all(ed, true);
}

static Status typed_write_quit(Editor *ed, Str argument) {
    TRY(write_document(ed, argument));
    return quit_window(ed, false);
}

// Closes the window, or quits, even if the write fails.
static Status typed_write_quit_force(Editor *ed, Str argument) {
    Status ignored = write_document(ed, argument);
    (void)ignored; // the user asked to leave regardless
    return quit_window(ed, true);
}

// A new window beside or below the one being edited, on the same buffer, or
// on the file named.
static Status split_window(Editor *ed, Str argument, bool side_by_side) {
    Str path;
    Status st;
    if (argument.len == 0) return editor_split(ed, side_by_side);
    st = expand_home(ed, argument, &path);
    if (st != CX_OK) {
        editor_message(ed, true, "cannot use that file name: %s", status_name(st));
        return st;
    }
    return editor_split_go_to_file(ed, side_by_side, path);
}

static Status typed_vsplit(Editor *ed, Str argument) {
    return split_window(ed, argument, true);
}

static Status typed_hsplit(Editor *ed, Str argument) {
    return split_window(ed, argument, false);
}

// --- Buffers ---------------------------------------------------------------------

static Status typed_open(Editor *ed, Str argument) {
    Str path;
    Status st;
    if (argument.len == 0) {
        editor_message(ed, true, "open needs a file name");
        return CX_ERR_INVALID_ARG;
    }
    st = expand_home(ed, argument, &path);
    if (st != CX_OK) {
        editor_message(ed, true, "cannot use that file name: %s", status_name(st));
        return st;
    }
    return editor_go_to_file(ed, path);
}

// Goes to the line the text gives, counting from 1; a line past the end is
// the last one, and 0 the first.
static Status typed_goto(Editor *ed, Str argument) {
    isize line;
    Status st = str_parse_count(argument, &line);
    if (st != CX_OK) {
        editor_message(ed, true, "goto needs a line number");
        return st;
    }
    return command_goto_line(ed, line > 0 ? line : 1);
}

// Moves back or forward through the revisions, a number of steps given or
// else one.
static Status history_steps(Editor *ed, Str argument, HistoryMove move) {
    isize steps = 1;
    if (argument.len > 0) {
        Status st = str_parse_count(argument, &steps);
        if (st != CX_OK || steps < 1) {
            editor_message(ed, true, "needs a number of steps, 1 or more");
            return CX_ERR_INVALID_ARG;
        }
    }
    return command_history_move(ed, move, steps);
}

static Status typed_earlier(Editor *ed, Str argument) {
    return history_steps(ed, argument, HISTORY_EARLIER);
}

static Status typed_later(Editor *ed, Str argument) {
    return history_steps(ed, argument, HISTORY_LATER);
}

static Status typed_new(Editor *ed, Str argument) {
    (void)argument;
    TRY(editor_record_jump(ed));
    return editor_new_buffer(ed);
}

static Status typed_buffer_next(Editor *ed, Str argument) {
    (void)argument;
    TRY(editor_record_jump(ed));
    return editor_step_buffer(ed, 1);
}

static Status typed_buffer_previous(Editor *ed, Str argument) {
    (void)argument;
    TRY(editor_record_jump(ed));
    return editor_step_buffer(ed, -1);
}

// The buffer `name` refers to, as the buffer line or the buffer picker names
// it (the shortest tail of its path that no other buffer shares, or any
// longer tail), or by its whole path, or by any spelling of a file it holds.
// Not found, or a tail that more than one buffer ends with, is explained in
// the message line.
static Status find_buffer(Editor *ed, Str name, Buffer **out) {
    Buffer *found = NULL;
    isize i, matches = 0;

    *out = NULL;
    for (i = 0; i < ed->buffer_count; i++) {
        Str have = editor_buffer_name(ed->buffers[i]);
        isize steps = 1;
        Str tail = path_tail(have, steps);
        while (!str_eq(tail, name) && tail.len < have.len) tail = path_tail(have, ++steps);
        if (!str_eq(tail, name)) continue;
        if (str_eq(have, name)) {
            matches = 1;
            found = ed->buffers[i];
            break;
        }
        found = ed->buffers[i];
        matches++;
    }
    if (matches == 0) {
        Str path;
        if (expand_home(ed, name, &path) == CX_OK) found = editor_buffer_for_path(ed, path);
        matches = found ? 1 : 0;
    }
    if (matches == 0) {
        editor_message(ed, true, "no buffer called '%.*s'", (int)name.len, (const char *)name.ptr);
        return CX_ERR_NOT_FOUND;
    }
    if (matches > 1) {
        editor_message(ed, true, "more than one buffer is called '%.*s': give more of the path",
                       (int)name.len, (const char *)name.ptr);
        return CX_ERR_INVALID_ARG;
    }
    *out = found;
    return CX_OK;
}

// Closes the buffer `argument` names, or the one shown if it is empty.
// Without `force`, a buffer with unsaved changes is kept.
static Status close_named(Editor *ed, Str argument, bool force) {
    Buffer *b = ed->buffer;
    if (argument.len > 0) TRY(find_buffer(ed, argument, &b));
    if (!force && document_is_modified(&b->doc)) {
        Str name = editor_buffer_name(b);
        editor_message(ed, true, "Unsaved changes in %.*s (add ! to close anyway)",
                       (int)name.len, (const char *)name.ptr);
        return CX_ERR_BUSY;
    }
    return editor_close_buffer(ed, b);
}

static Status typed_buffer_close(Editor *ed, Str argument) {
    return close_named(ed, argument, false);
}

static Status typed_buffer_close_force(Editor *ed, Str argument) {
    return close_named(ed, argument, true);
}

// Closes every buffer but the one shown. Without `force`, none is closed if
// any of them has unsaved changes.
static Status close_others(Editor *ed, bool force) {
    isize i;
    if (!force) {
        for (i = 0; i < ed->buffer_count; i++) {
            if (ed->buffers[i] != ed->buffer && document_is_modified(&ed->buffers[i]->doc)) {
                report_unsaved(ed, ed->buffer, "close them");
                return CX_ERR_BUSY;
            }
        }
    }
    for (i = ed->buffer_count - 1; i >= 0; i--) {
        if (ed->buffers[i] != ed->buffer) TRY(editor_close_buffer(ed, ed->buffers[i]));
    }
    return CX_OK;
}

static Status typed_buffer_close_others(Editor *ed, Str argument) {
    (void)argument;
    return close_others(ed, false);
}

static Status typed_buffer_close_others_force(Editor *ed, Str argument) {
    (void)argument;
    return close_others(ed, true);
}

// Saves every buffer that has changes and a file to save them to. Fails,
// having tried every buffer, if any could not be saved; the message gives
// the first failure.
static Status write_all(Editor *ed, Str argument) {
    isize i, written = 0, nameless = 0, failed = 0;
    Err err = {0}, first = {0};
    (void)argument;
    for (i = 0; i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        if (!document_is_modified(d)) continue;
        if (d->path.len == 0) {
            nameless++;
            continue;
        }
        if (document_save(d, ed->scratch, ed->now_ms, false, &err) != CX_OK) {
            if (failed++ == 0) first = err;
            continue;
        }
        language_servers_saved(ed, ed->buffers[i]);
        written++;
    }
    if (failed > 0) {
        editor_message(ed, true, "Wrote %d buffer%s; %d failed: %s", (int)written,
                       written == 1 ? "" : "s", (int)failed, first.msg);
        return first.code;
    }
    if (nameless > 0) {
        editor_message(ed, true, "Wrote %d buffer%s; %d with no file name %s not saved",
                       (int)written, written == 1 ? "" : "s", (int)nameless,
                       nameless == 1 ? "was" : "were");
        return CX_ERR_INVALID_ARG;
    }
    editor_message(ed, false, "Wrote %d buffer%s", (int)written, written == 1 ? "" : "s");
    return CX_OK;
}

static Status typed_write_quit_all(Editor *ed, Str argument) {
    TRY(write_all(ed, argument));
    ed->quit = true;
    return CX_OK;
}

// Installs a grammar: the one named, or the one this file's language needs.
static Status typed_grammar_install(Editor *ed, Str argument) {
    Language *language = argument.len > 0 ? languages_by_name(&ed->languages, argument)
                                          : document_detect_language(ed->doc, &ed->languages);
    if (!language && argument.len > 0) {
        editor_message(ed, true, "celix knows no language called '%.*s'", (int)argument.len,
                       (const char *)argument.ptr);
        return CX_OK;
    }
    if (!language) {
        editor_message(ed, true, "This file is in no language celix knows: name one");
        return CX_OK;
    }
    return editor_install_grammar(ed, language);
}

// Reads the configuration file again and applies it from scratch.
static Status typed_config_reload(Editor *ed, Str argument) {
    Err err = {0};
    Status st;
    (void)argument;
    st = editor_load_config(ed, ed->config.path, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
    } else if (ed->message[0] == 0) {
        editor_message(ed, false, "Configuration reloaded");
    }
    return st;
}

// Says in the message line what the setting `name` is now.
static Status say_setting(Editor *ed, Str name) {
    Err err = {0};
    Str value;
    Status st = config_get(ed, ed->scratch, name, &value, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
        return st;
    }
    editor_message(ed, false, "%.*s = %.*s", (int)name.len, (const char *)name.ptr, (int)value.len,
                   (const char *)value.ptr);
    return CX_OK;
}

// :set <name> <value>, the value being the rest of the line (a list
// setting takes several numbers).
static Status typed_set(Editor *ed, Str argument) {
    Err err = {0};
    isize at = 0;
    Str name = str_next_word(argument, &at);
    Str value = str_trim((Str){argument.ptr + at, argument.len - at});
    Status st;
    if (value.len == 0) {
        editor_message(ed, true, "set needs a setting and a value: :set <name> <value>");
        return CX_ERR_INVALID_ARG;
    }
    st = config_set(ed, name, value, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
        return st;
    }
    return say_setting(ed, name);
}

static Status typed_get(Editor *ed, Str argument) {
    isize at = 0;
    Str name = str_next_word(argument, &at);
    if (name.len == 0) {
        editor_message(ed, true, "get needs the name of a setting");
        return CX_ERR_INVALID_ARG;
    }
    return say_setting(ed, name);
}

static Status typed_toggle(Editor *ed, Str argument) {
    Err err = {0};
    isize at = 0;
    Str name = str_next_word(argument, &at);
    Status st;
    if (name.len == 0) {
        editor_message(ed, true, "toggle needs the name of a setting");
        return CX_ERR_INVALID_ARG;
    }
    st = config_toggle(ed, name, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
        return st;
    }
    return say_setting(ed, name);
}

// Opens the configuration file: the one that was loaded, or the one that
// would be (it may not exist yet, and is then a new file).
static Status typed_config_open(Editor *ed, Str argument) {
    Str path = ed->config.path;
    (void)argument;
    if (path.len == 0 && config_default_path(ed->scratch, &path) != CX_OK) {
        editor_message(ed, true, "The system gives no place for a configuration file");
        return CX_ERR_NOT_FOUND;
    }
    return editor_go_to_file(ed, path);
}

// Opens the configuration file, at the line of the problem chosen, if it
// was tied to one.
static Status go_to_config_problem(Editor *ed, const PickerItem *item) {
    TRY(typed_config_open(ed, (Str){0}));
    return item->data > 0 ? command_goto_line(ed, (isize)item->data) : CX_OK;
}

static Status place_of_config_problem(Editor *ed, const PickerItem *item, PickerPlace *out) {
    *out = (PickerPlace){0, ed->config.path, item->data > 0 ? (isize)item->data - 1 : -1};
    return CX_OK;
}

// Lists in a picker what was wrong with the configuration file when it was
// last read, each with its line; choosing one opens the file there.
static Status typed_config_problems(Editor *ed, Str argument) {
    const ConfigReport *report = &ed->config;
    isize i;
    (void)argument;
    TRY(picker_begin(&ed->picker, "Configuration problems", go_to_config_problem));
    ed->picker.place = place_of_config_problem;
    for (i = 0; i < report->len; i++) {
        const ConfigProblem *p = &report->items[i];
        StrBuf text;
        strbuf_init(&text, ed->scratch);
        if (p->line > 0) TRY(strbuf_appendf(&text, "line %d  ", (int)p->line));
        TRY(strbuf_append(&text, p->text));
        TRY(picker_add(&ed->picker, strbuf_str(&text), p->line));
    }
    if (report->total > report->len) {
        StrBuf note;
        strbuf_init(&note, ed->scratch);
        TRY(strbuf_appendf(&note, "the first %d of %d", (int)report->len, (int)report->total));
        TRY(picker_set_note(&ed->picker, strbuf_str(&note)));
    }
    return editor_open_picker(ed, "No configuration problems");
}

// :indent-style tabs, or a number of spaces: the unit of indentation of this
// buffer, in place of the one its file was found to use or the `indent`
// setting. With no argument, says which is in force.
static Status typed_indent_style(Editor *ed, Str argument) {
    Document *d = ed->doc;
    i32 indent;
    if (argument.len > 0) {
        isize spaces = 0;
        if (!str_eq(argument, S("tabs")) &&
            (str_parse_count(argument, &spaces) != CX_OK || spaces < 1 ||
             spaces > EDITOR_INDENT_MAX)) {
            editor_message(ed, true, "indent-style takes tabs, or a number of spaces from 1 to %d",
                           EDITOR_INDENT_MAX);
            return CX_ERR_INVALID_ARG;
        }
        d->indent_known = true;
        d->indent = (i32)spaces;
    }
    indent = editor_indent(ed);
    if (indent == 0) {
        editor_message(ed, false, "Indent with tabs");
    } else {
        editor_message(ed, false, "Indent with %d spaces", (int)indent);
    }
    return CX_OK;
}

// :line-ending lf or crlf: the line break of this buffer, every one in the
// text rewritten to match (command_set_line_ending). With no argument, says
// which is in force.
static Status typed_line_ending(Editor *ed, Str argument) {
    if (str_eq_ascii_case(argument, S("lf"))) {
        TRY(command_set_line_ending(ed, TEXT_LINE_ENDING_LF));
    } else if (str_eq_ascii_case(argument, S("crlf"))) {
        TRY(command_set_line_ending(ed, TEXT_LINE_ENDING_CRLF));
    } else if (argument.len > 0) {
        editor_message(ed, true, "line-ending takes lf or crlf");
        return CX_ERR_INVALID_ARG;
    }
    editor_message(ed, false, "Line endings: %s",
                   ed->doc->line_ending == TEXT_LINE_ENDING_CRLF ? "CRLF" : "LF");
    return CX_OK;
}

// Sets the language of this buffer by name, in place of the one its file's
// name gives; with no name, or "auto", goes back to the file's name.
static Status typed_set_language(Editor *ed, Str argument) {
    Language *language;
    if (argument.len == 0 || str_eq(argument, S("auto"))) {
        language = document_detect_language(ed->doc, &ed->languages);
        ed->doc->language_chosen = NULL;
        document_set_language(ed->doc, language);
        editor_message(ed, false, "Language: %s", language ? language->name : "none");
        return CX_OK;
    }
    language = languages_by_name(&ed->languages, argument);
    if (!language) {
        editor_message(ed, true, "celix knows no language called '%.*s'", (int)argument.len,
                       (const char *)argument.ptr);
        return CX_ERR_NOT_FOUND;
    }
    ed->doc->language_chosen = language;
    document_set_language(ed->doc, language);
    editor_message(ed, false, "Language: %s", language->name);
    return CX_OK;
}

// Changes the directory celix works in. A relative file name that a buffer
// has is made a full path first, so that it stays the same file.
static Status typed_cd(Editor *ed, Str argument) {
    Err err = {0};
    Str dir, before = {0};
    isize i;
    Status st = expand_home(ed, argument.len > 0 ? argument : S("~"), &dir);
    if (st == CX_OK) st = os_cwd(ed->scratch, &before);
    if (st == CX_OK) st = os_chdir(ed->scratch, dir, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return st;
    }
    st = editor_refresh_cwd(ed);
    if (st != CX_OK) {
        editor_message(ed, true, "Changed directory, but cannot read where it is: %s",
                       status_name(st));
        return st;
    }
    for (i = 0; i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        Str full;
        if (d->path.len == 0 || path_is_absolute(d->path)) continue;
        st = path_join(ed->scratch, before, d->path, &full);
        if (st == CX_OK) st = path_normalize(ed->scratch, full, &full);
        if (st == CX_OK) st = document_respell_path(d, full);
        if (st != CX_OK) {
            editor_message(ed, true, "Changed directory, but could not keep the name of %.*s: %s",
                           (int)d->path.len, (const char *)d->path.ptr, status_name(st));
            return st;
        }
    }
    editor_message(ed, false, "%.*s", (int)ed->cwd.len, (const char *)ed->cwd.ptr);
    return CX_OK;
}

static Status typed_nohlsearch(Editor *ed, Str argument) {
    (void)argument;
    ed->search_hidden = true;
    return CX_OK;
}

static Status typed_pwd(Editor *ed, Str argument) {
    Str cwd;
    Status st = os_cwd(ed->scratch, &cwd);
    (void)argument;
    if (st != CX_OK) {
        editor_message(ed, true, "The current directory cannot be found: %s", status_name(st));
        return st;
    }
    editor_message(ed, false, "%.*s", (int)cwd.len, (const char *)cwd.ptr);
    return CX_OK;
}

static Status typed_lsp_restart(Editor *ed, Str argument) {
    (void)argument;
    return language_servers_restart(ed);
}

static Status typed_lsp_log(Editor *ed, Str argument) {
    (void)argument;
    return language_servers_log(ed);
}

static Status typed_lsp_stop(Editor *ed, Str argument) {
    (void)argument;
    return language_servers_stop(ed);
}

static Status typed_format(Editor *ed, Str argument) {
    (void)argument;
    return language_servers_format(ed);
}

static Status typed_sort(Editor *ed, Str argument) {
    (void)argument;
    return command_sort_selections(ed, false);
}

static Status typed_rsort(Editor *ed, Str argument) {
    (void)argument;
    return command_sort_selections(ed, true);
}

static Status typed_pipe(Editor *ed, Str argument) {
    return shell_run(ed, SHELL_REPLACE, argument);
}

static Status typed_pipe_to(Editor *ed, Str argument) {
    return shell_run(ed, SHELL_IGNORE, argument);
}

static Status typed_insert_output(Editor *ed, Str argument) {
    return shell_run(ed, SHELL_INSERT, argument);
}

static Status typed_append_output(Editor *ed, Str argument) {
    return shell_run(ed, SHELL_APPEND, argument);
}

static Status typed_run_shell_command(Editor *ed, Str argument) {
    return shell_run(ed, SHELL_SHOW, argument);
}

#define REFLOW_WIDTH_DEFAULT 79

// Fills the lines of the selections to the width given, or 79 columns.
static Status typed_reflow(Editor *ed, Str argument) {
    isize width = REFLOW_WIDTH_DEFAULT;
    if (argument.len > 0) {
        Status st = str_parse_count(argument, &width);
        if (st != CX_OK || width < 1) {
            editor_message(ed, true, "reflow needs a width in columns, 1 or more");
            return CX_ERR_INVALID_ARG;
        }
    }
    return command_reflow_selections(ed, width);
}

// Lists the registers that hold something, in the info box, until the next
// key.
static Status typed_registers(Editor *ed, Str argument) {
    isize i;
    (void)argument;
    for (i = 0; i < ed->registers.len; i++) {
        if (ed->registers.slots[i].count > 0) {
            ed->which_key.registers_listed = true;
            return CX_OK;
        }
    }
    editor_message(ed, false, "No registers hold anything");
    return CX_OK;
}

static Status accept_message(Editor *ed, const PickerItem *item) {
    (void)ed;
    (void)item;
    return CX_OK;
}

// Lists the messages said lately in a picker, the newest first; warnings
// and errors are marked.
static Status typed_messages(Editor *ed, Str argument) {
    isize kept = ed->messages_said < EDITOR_MESSAGES_KEPT ? ed->messages_said : EDITOR_MESSAGES_KEPT;
    isize i;
    (void)argument;
    TRY(picker_begin(&ed->picker, "Messages", accept_message));
    ed->picker.no_place = true;
    for (i = 1; i <= kept; i++) {
        const EditorMessage *m = &ed->messages[(ed->messages_said - i) % EDITOR_MESSAGES_KEPT];
        const char *mark = m->level == MESSAGE_ERROR ? "error: "
                           : m->level == MESSAGE_WARNING ? "warning: "
                                                         : "";
        StrBuf line;
        strbuf_init(&line, ed->scratch);
        TRY(strbuf_appendf(&line, "%s%s", mark, m->text));
        TRY(picker_add(&ed->picker, strbuf_str(&line), i));
    }
    return editor_open_picker(ed, "No messages yet");
}

#ifdef CELIX_DEBUG
// Ends the program abnormally on purpose, to check by hand that the
// terminal is put back however celix dies. Debug builds only.
//   :debug-crash assert    a failed assertion
//   :debug-crash           a crash proper, as from a bad memory access
static Status typed_debug_crash(Editor *ed, Str argument) {
    if (str_eq(argument, S("assert"))) ASSERT(ed == NULL);
    os_crash_for_testing();
    return CX_OK;
}
#endif

static const TypedCommand TYPED_COMMANDS[] = {
    {"write", "w", write_document, "Save, to a file if one is named"},
    {"write!", "w!", write_document_force, "Save, overwriting the file"},
    {"update", "u", typed_update, "Save if there are changes"},
    {"reload", "rl", typed_reload, "Reload the file from disk"},
    {"reload!", "rl!", typed_reload_force, "Reload, discarding changes"},
    {"quit", "q", typed_quit, "Close the window, or quit"},
    {"quit!", "q!", typed_quit_force, "Close the window or quit, discarding changes"},
    {"quit-all", "qa", typed_quit_all, "Quit all"},
    {"quit-all!", "qa!", typed_quit_all_force, "Quit all, discarding changes"},
    {"vsplit", "vs", typed_vsplit, "Split right, on a file if one is named"},
    {"hsplit", "hs sp", typed_hsplit, "Split down, on a file if one is named"},
    {"write-all", "wa", write_all, "Save all buffers"},
    {"write-quit-all", "wqa xa", typed_write_quit_all, "Save all and quit"},
    {"open", "o edit e", typed_open, "Open the named file"},
    {"new", "n", typed_new, "Open an empty buffer"},
    {"buffer-next", "bn bnext", typed_buffer_next, "Next buffer"},
    {"buffer-previous", "bp bprev", typed_buffer_previous, "Previous buffer"},
    {"buffer-close", "bc bclose", typed_buffer_close, "Close this buffer, or the one named"},
    {"buffer-close!", "bc! bclose!", typed_buffer_close_force,
     "Close the buffer, discarding changes"},
    {"buffer-close-others", "bco bcloseothers", typed_buffer_close_others,
     "Close all other buffers"},
    {"buffer-close-others!", "bco! bcloseothers!", typed_buffer_close_others_force,
     "Close other buffers, discarding changes"},
    {"goto", "g", typed_goto, "Go to the given line"},
    {"earlier", "ea", typed_earlier, "Go back in history by a count"},
    {"later", "lat", typed_later, "Go forward in history by a count"},
    {"write-quit", "wq x", typed_write_quit, "Save and close the window or quit"},
    {"write-quit!", "wq! x!", typed_write_quit_force, "Save and close, even if saving fails"},
    {"config-reload", "", typed_config_reload, "Reload the configuration"},
    {"config-open", "", typed_config_open, "Open the configuration file"},
    {"config-problems", "", typed_config_problems, "List configuration problems"},
    {"set", "", typed_set, "Set a setting: :set <name> <value>"},
    {"get", "", typed_get, "Show a setting"},
    {"toggle", "", typed_toggle, "Toggle a boolean setting"},
    {"indent-style", "", typed_indent_style, "Set tabs or a number of spaces"},
    {"line-ending", "", typed_line_ending, "Set lf or crlf line endings"},
    {"set-language", "lang", typed_set_language, "Set the language, or auto to detect"},
    {"cd", "", typed_cd, "Change directory, home if none given"},
    {"nohlsearch", "noh", typed_nohlsearch, "Hide search matches"},
    {"pwd", "", typed_pwd, "Show the current directory"},
    {"grammar-install", "", typed_grammar_install, "Install a grammar, named or for this file"},
    {"lsp-log", "", typed_lsp_log, "Show the language server log"},
    {"lsp-restart", "", typed_lsp_restart, "Restart the language server"},
    {"lsp-stop", "", typed_lsp_stop, "Stop the language server"},
    {"format", "fmt", typed_format, "Format the document"},
    {"sort", "", typed_sort, "Sort selections, or the lines of one"},
    {"rsort", "", typed_rsort, "Sort selections in reverse"},
    {"reflow", "", typed_reflow, "Reflow selections to a width"},
    {"registers", "reg", typed_registers, "Show registers"},
    {"messages", "", typed_messages, "Show recent messages"},
    {"pipe", "", typed_pipe, "Replace selections with command output"},
    {"pipe-to", "", typed_pipe_to, "Pipe selections to a command"},
    {"insert-output", "", typed_insert_output, "Insert command output before selections"},
    {"append-output", "", typed_append_output, "Append command output after selections"},
    {"run-shell-command", "sh", typed_run_shell_command, "Run a command and show its output"},
#ifdef CELIX_DEBUG
    {"debug-crash", "", typed_debug_crash, "Crash on purpose (debug only)"},
#endif
};

isize typed_command_count(void) {
    return (isize)ARRAY_COUNT(TYPED_COMMANDS);
}

const TypedCommand *typed_command_at(isize index) {
    return &TYPED_COMMANDS[index];
}

bool typed_command_takes_path(isize index) {
    TypedCommandFn fn = TYPED_COMMANDS[index].fn;
    return fn == typed_open || fn == write_document || fn == write_document_force ||
           fn == typed_update || fn == typed_write_quit || fn == typed_write_quit_force ||
           fn == typed_cd || fn == typed_vsplit || fn == typed_hsplit;
}

// ---------------------------------------------------------------------------
// Running a line
// ---------------------------------------------------------------------------

static Str trim(Str s) {
    while (s.len > 0 && s.ptr[0] == ' ') {
        s.ptr++;
        s.len--;
    }
    while (s.len > 0 && s.ptr[s.len - 1] == ' ') s.len--;
    return s;
}

isize typed_command_find(Str name) {
    isize i;
    for (i = 0; i < typed_command_count(); i++) {
        const TypedCommand *c = &TYPED_COMMANDS[i];
        if (str_has_word(str_from_cstr(c->name), name) ||
            str_has_word(str_from_cstr(c->aliases), name)) {
            return i;
        }
    }
    return -1;
}

Status typed_command_run(Editor *ed, Str line) {
    Str name, argument;
    isize found, split = 0;

    line = trim(line);
    if (line.len == 0) return CX_OK;
    name = str_next_word(line, &split);
    argument = trim((Str){line.ptr + split, line.len - split});

    found = typed_command_find(name);
    if (found >= 0) {
        TypedCommandFn fn = TYPED_COMMANDS[found].fn;
        bool saves_all = fn == write_all || fn == typed_write_quit_all;
        bool saves = saves_all || fn == write_document || fn == write_document_force ||
                     fn == typed_update || fn == typed_write_quit || fn == typed_write_quit_force;
        Status st;
        if (saves && language_servers_save_wait(ed, line, saves_all)) return CX_OK;
        st = fn(ed, argument);
        if (saves) language_servers_save_done(ed, st);
        return st;
    }
    if (name.ptr[0] >= '0' && name.ptr[0] <= '9') return typed_goto(ed, name);
    editor_message(ed, true, "no such command: '%.*s'", (int)name.len, (const char *)name.ptr);
    return CX_ERR_NOT_FOUND;
}
