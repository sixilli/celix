// Typed commands: what can be entered on the command line after ":".
#include "editor/command.h"

#include "core/str.h"
#include "core/strbuf.h"
#include "platform/os.h"

// ---------------------------------------------------------------------------
// The commands
// ---------------------------------------------------------------------------

// Saves the document, to `path` if one is given. Reports the outcome in the
// message line either way.
static Status write_document(Editor *ed, Str path) {
    Err err = {0};
    Str old_path = {0};
    isize old_saved = ed->doc->saved_revision;
    Status st = CX_OK;
    if (path.len > 0) {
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
    st = document_save(ed->doc, ed->scratch, ed->now_ms, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
        // A write that failed does not change which file the document
        // belongs to.
        if (path.len > 0 && old_path.len > 0 && document_set_path(ed->doc, old_path) == CX_OK) {
            ed->doc->saved_revision = old_saved;
        }
        return st;
    }
    language_servers_saved(ed, ed->buffer);
    editor_message(ed, false, "Wrote %d bytes to %.*s", (int)ed->doc->text.len,
                   (int)ed->doc->path.len, (const char *)ed->doc->path.ptr);
    return CX_OK;
}

static Status typed_write(Editor *ed, Str argument) {
    return write_document(ed, argument);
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
    Err err = {0};
    Status st;
    if (argument.len == 0) {
        editor_message(ed, true, "open needs a file name");
        return CX_ERR_INVALID_ARG;
    }
    TRY(editor_record_jump(ed));
    st = editor_open(ed, argument, &err);
    if (st != CX_OK) editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
    return st;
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
// having saved what it could, if any could not be saved.
static Status write_all(Editor *ed) {
    isize i, written = 0, nameless = 0;
    Err err = {0};
    for (i = 0; i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        if (!document_is_modified(d)) continue;
        if (d->path.len == 0) {
            nameless++;
            continue;
        }
        if (document_save(d, ed->scratch, ed->now_ms, &err) != CX_OK) {
            editor_message(ed, true, "%s", err.msg);
            return CX_ERR_IO;
        }
        language_servers_saved(ed, ed->buffers[i]);
        written++;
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

static Status typed_write_all(Editor *ed, Str argument) {
    (void)argument;
    return write_all(ed);
}

static Status typed_write_quit_all(Editor *ed, Str argument) {
    (void)argument;
    TRY(write_all(ed));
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
    {"write", "w", typed_write, "Save the document, to the given file if one is named"},
    {"quit", "q quit-all qa", typed_quit, "Quit, unless a buffer has unsaved changes"},
    {"quit!", "q! quit-all! qa!", typed_quit_force, "Quit, discarding unsaved changes"},
    {"write-all", "wa", typed_write_all, "Save every buffer that has changes"},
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

// True if `name` is one of the space-separated words in `list`.
static bool word_in(Str name, const char *list) {
    const char *p = list;
    while (*p) {
        const char *start;
        while (*p == ' ') p++;
        start = p;
        while (*p && *p != ' ') p++;
        if (p > start && str_eq(name, (Str){(const u8 *)start, p - start})) return true;
    }
    return false;
}

isize typed_command_find(Str name) {
    isize i;
    for (i = 0; i < typed_command_count(); i++) {
        const TypedCommand *c = &TYPED_COMMANDS[i];
        if (word_in(name, c->name) || word_in(name, c->aliases)) return i;
    }
    return -1;
}

Status typed_command_run(Editor *ed, Str line) {
    Str name, argument;
    isize found, split = 0;

    line = trim(line);
    if (line.len == 0) return CX_OK;
    while (split < line.len && line.ptr[split] != ' ') split++;
    name = (Str){line.ptr, split};
    argument = trim((Str){line.ptr + split, line.len - split});

    found = typed_command_find(name);
    if (found >= 0) return TYPED_COMMANDS[found].fn(ed, argument);
    editor_message(ed, true, "no such command: '%.*s'", (int)name.len, (const char *)name.ptr);
    return CX_ERR_NOT_FOUND;
}
