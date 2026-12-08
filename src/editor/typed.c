// Typed commands: what can be entered on the command line after ":".
#include "editor/command.h"

#include "core/str.h"
#include "core/strbuf.h"
#include "platform/file.h"
#include "platform/os.h"

// ---------------------------------------------------------------------------
// The commands
// ---------------------------------------------------------------------------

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

// Says which buffers have unsaved changes, and how to go ahead regardless.
static void report_unsaved(Editor *ed, const char *what) {
    StrBuf names;
    isize i, count = editor_modified_count(ed);
    strbuf_init(&names, ed->scratch);
    for (i = 0; i < ed->buffer_count; i++) {
        const Buffer *b = ed->buffers[i];
        Str name = editor_buffer_name(b);
        if (!document_is_modified(&b->doc)) continue;
        // Best effort: a list cut short still says enough.
        if (strbuf_appendf(&names, "%s%.*s", names.len > 0 ? ", " : "", (int)name.len,
                           (const char *)name.ptr) != CX_OK) {
            break;
        }
    }
    editor_message(ed, true, "Unsaved changes in %d buffer%s (%.*s): add ! to %s anyway",
                   (int)count, count == 1 ? "" : "s", (int)names.len, (const char *)names.ptr,
                   what);
}

static Status typed_quit(Editor *ed, Str argument) {
    (void)argument;
    if (editor_modified_count(ed) > 0) {
        report_unsaved(ed, "quit");
        return CX_ERR_BUSY;
    }
    ed->quit = true;
    return CX_OK;
}

static Status typed_quit_force(Editor *ed, Str argument) {
    (void)argument;
    ed->quit = true;
    return CX_OK;
}

static Status typed_write_quit(Editor *ed, Str argument) {
    TRY(write_document(ed, argument));
    if (editor_modified_count(ed) > 0) {
        report_unsaved(ed, "quit");
        return CX_ERR_BUSY;
    }
    ed->quit = true;
    return CX_OK;
}

// Quits even if the write fails.
static Status typed_write_quit_force(Editor *ed, Str argument) {
    Status ignored = write_document(ed, argument);
    (void)ignored; // the user asked to leave regardless
    ed->quit = true;
    return CX_OK;
}

// --- Buffers ---------------------------------------------------------------------

static Status typed_open(Editor *ed, Str argument) {
    if (argument.len == 0) {
        editor_message(ed, true, "open needs a file name");
        return CX_ERR_INVALID_ARG;
    }
    return editor_go_to_file(ed, argument);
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

static Status typed_buffer_close(Editor *ed, Str argument) {
    (void)argument;
    if (document_is_modified(ed->doc)) {
        editor_message(ed, true, "Unsaved changes (add ! to close anyway)");
        return CX_ERR_BUSY;
    }
    return editor_close_buffer(ed, ed->buffer);
}

static Status typed_buffer_close_force(Editor *ed, Str argument) {
    (void)argument;
    return editor_close_buffer(ed, ed->buffer);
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
                                          : languages_for_path(&ed->languages, ed->doc->path);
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

static Status typed_lsp_restart(Editor *ed, Str argument) {
    (void)argument;
    return language_servers_restart(ed);
}

static Status typed_lsp_stop(Editor *ed, Str argument) {
    (void)argument;
    return language_servers_stop(ed);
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
    {"write", "w", write_document, "Save the document, to the given file if one is named"},
    {"write!", "w!", write_document_force,
     "Save the document, over a file that exists or has changed on disk"},
    {"update", "u", typed_update, "Save the document if it has unsaved changes"},
    {"reload", "rl", typed_reload, "Read the file again, unless the buffer has unsaved changes"},
    {"reload!", "rl!", typed_reload_force, "Read the file again, discarding unsaved changes"},
    {"quit", "q quit-all qa", typed_quit, "Quit, unless a buffer has unsaved changes"},
    {"quit!", "q! quit-all! qa!", typed_quit_force, "Quit, discarding unsaved changes"},
    {"write-all", "wa", write_all, "Save every buffer that has changes"},
    {"write-quit-all", "wqa xa", typed_write_quit_all, "Save every buffer and quit"},
    {"open", "o edit e", typed_open, "Open a file, or show it if it is already open"},
    {"new", "n", typed_new, "Open a new, empty buffer"},
    {"buffer-next", "bn bnext", typed_buffer_next, "Show the next buffer"},
    {"buffer-previous", "bp bprev", typed_buffer_previous, "Show the previous buffer"},
    {"buffer-close", "bc bclose", typed_buffer_close, "Close the buffer, unless it has unsaved changes"},
    {"buffer-close!", "bc! bclose!", typed_buffer_close_force, "Close the buffer, discarding unsaved changes"},
    {"write-quit", "wq x", typed_write_quit, "Save the document and quit"},
    {"write-quit!", "wq! x!", typed_write_quit_force, "Save the document and quit, even if saving fails"},
    {"config-reload", "", typed_config_reload, "Read the configuration file again"},
    {"grammar-install", "", typed_grammar_install,
     "Fetch and build the grammar of the language named, or of this file's"},
    {"lsp-restart", "", typed_lsp_restart, "Start this file's language server again"},
    {"lsp-stop", "", typed_lsp_stop, "Stop this file's language server"},
#ifdef CELIX_DEBUG
    {"debug-crash", "", typed_debug_crash, "Crash on purpose (debug builds only)"},
#endif
};

isize typed_command_count(void) {
    return (isize)ARRAY_COUNT(TYPED_COMMANDS);
}

const TypedCommand *typed_command_at(isize index) {
    return &TYPED_COMMANDS[index];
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
    if (found >= 0) return TYPED_COMMANDS[found].fn(ed, argument);
    editor_message(ed, true, "no such command: '%.*s'", (int)name.len, (const char *)name.ptr);
    return CX_ERR_NOT_FOUND;
}
