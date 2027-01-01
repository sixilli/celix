// Typed commands: what can be entered on the command line after ":".
#include "editor/command.h"

#include "core/path.h"
#include "core/number.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/substitute.h"
#include "core/text.h"
#include "core/utf8.h"
#include "editor/config.h"
#include "editor/registers.h"
#include "editor/search.h"
#include "editor/shell.h"
#include "editor/workspace.h"
#include "platform/clipboard.h"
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

// The typed command line `command`, then `argument` after a space if there
// is one, in the scratch arena.
static Status command_line(Editor *ed, const char *command, Str argument, Str *out) {
    StrBuf line;
    strbuf_init(&line, ed->scratch);
    *out = (Str){0};
    TRY(strbuf_append(&line, str_from_cstr(command)));
    if (argument.len > 0) {
        TRY(strbuf_append_byte(&line, ' '));
        TRY(strbuf_append(&line, argument));
    }
    *out = strbuf_str(&line);
    return CX_OK;
}

// Saves the document, to `path` if one is given. Reports the outcome in the
// message line either way. Without `force`, a file that is not this
// document's own, or that another program has changed since it was read, or
// that may not be written, is not written over, and a directory that is not
// there is not made for the file: with `ask`, a dialog asks whether to do it
// all the same (CX_ERR_BUSY), else the message line says to add "!". A file
// another buffer holds is never taken. `ask` is the
// typed command the dialog's answer runs ("write!", "write-quit!"), or
// NULL to ask nothing.
static Status save_document(Editor *ed, Str path, bool force, const char *ask) {
    Err err = {0};
    Str old_path = {0};
    isize old_saved = ed->doc->saved_revision, old_drops = ed->doc->history_drops;
    bool old_known = ed->doc->disk_known, old_exists = ed->doc->disk_exists;
    FileStat old_disk = ed->doc->disk;
    Str dir;
    bool no_dir;
    Status st = CX_OK;
    if (oil_is_buffer(ed->buffer)) {
        if (path.len > 0) {
            editor_message(ed, true, "An oil buffer cannot be saved to a file name");
            return CX_ERR_INVALID_ARG;
        }
        return oil_save(ed, ed->buffer, force, ask);
    }
    if (path.len > 0) {
        st = expand_home(ed, path, &path);
        if (st != CX_OK) {
            editor_message(ed, true, "cannot use that file name: %s", status_name(st));
            return st;
        }
        Buffer *holder = editor_buffer_for_path(ed, path);
        if (holder && holder != ed->buffer) {
            editor_message(ed, true, "'%.*s' is already open in another buffer", (int)path.len,
                           (const char *)path.ptr);
            return CX_ERR_EXISTS;
        }
        if (!holder && !force && file_exists(ed->scratch, path)) {
            if (ask) {
                StrBuf question;
                PopupAnswer answer = {S("Write over it"), {0}};
                strbuf_init(&question, ed->scratch);
                TRY(strbuf_appendf(&question, "%.*s already exists.", (int)path.len,
                                   (const char *)path.ptr));
                TRY(command_line(ed, ask, path, &answer.line));
                TRY(popup_ask(ed, strbuf_str(&question), &answer, 1));
                return CX_ERR_BUSY;
            }
            editor_message(ed, true, "'%.*s' already exists (add ! to write over it)",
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
    dir = path_dir(ed->doc->path);
    no_dir = dir.len > 0 && !dir_exists(ed->scratch, dir);
    if (no_dir && !force) {
        Str named = editor_display_path(ed, dir);
        st = ERR(&err, CX_ERR_NOT_FOUND, "The directory '%.*s' does not exist", (int)named.len,
                 (const char *)named.ptr);
    } else if (no_dir) {
        st = dir_create_all(ed->scratch, dir);
        if (st != CX_OK) {
            Str named = editor_display_path(ed, dir);
            st = ERR(&err, st, "cannot make the directory '%.*s': %s", (int)named.len,
                     (const char *)named.ptr, status_name(st));
        }
    }
    if (st == CX_OK) st = document_save_check(ed->doc, ed->scratch, force, &err);
    if (st == CX_OK) {
        st = editor_tidy_for_save(ed, ed->buffer);
        if (st == CX_OK) {
            st = document_save(ed->doc, ed->scratch, ed->now_ms, force, &err);
        } else {
            st = ERR(&err, st, "cannot tidy the text for saving: %s", status_name(st));
        }
    }
    if (st != CX_OK) {
        bool make_dir = no_dir && !force;
        bool question = ask && (st == CX_ERR_CHANGED || st == CX_ERR_READ_ONLY || make_dir);
        if (!question) {
            editor_message(ed, true, "%s%s", err.msg,
                           st == CX_ERR_CHANGED     ? " (add ! to write over it)"
                           : st == CX_ERR_READ_ONLY ? " (add ! to write anyway)"
                           : make_dir               ? " (add ! to make it)"
                                                    : "");
        }
        // A write that failed does not change which file the document
        // belongs to, nor what is known of that file. The saved revision
        // is forgotten if the history was dropped on the way.
        if (path.len > 0 && document_set_path(ed->doc, old_path) == CX_OK) {
            ed->doc->saved_revision = ed->doc->history_drops == old_drops ? old_saved : -1;
            ed->doc->disk_known = old_known;
            ed->doc->disk_exists = old_exists;
            ed->doc->disk = old_disk;
        }
        if (question) {
            PopupAnswer answer = {make_dir                 ? S("Make it and write")
                                  : st == CX_ERR_CHANGED ? S("Write over it")
                                                         : S("Write anyway"),
                                  {0}};
            TRY(command_line(ed, ask, path, &answer.line));
            TRY(popup_ask(ed, str_from_cstr(err.msg), &answer, 1));
            return CX_ERR_BUSY;
        }
        return st;
    }
    language_servers_saved(ed, ed->buffer);
    editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_SAVED, .buffer = ed->buffer->id});
    TRY(vcs_refresh_branch(ed));
    editor_message(ed, false, "Wrote %lld bytes to '%.*s'%s", (long long)ed->doc->disk.size,
                   (int)ed->doc->path.len, (const char *)ed->doc->path.ptr,
                   ed->doc->saved_in_place ? " in place (a new file could not replace it)" : "");
    return CX_OK;
}

static Status write_document(const CommandContext *cc, Str path) {
    return save_document(cc->ed, path, false, "write!");
}

Status command_save_buffer(const CommandContext *cc) {
    return save_document(cc->ed, (Str){0}, false, "write!");
}

static Status write_document_force(const CommandContext *cc, Str path) {
    return save_document(cc->ed, path, true, NULL);
}

// Saves the document only if it has unsaved changes, on the same terms as
// `:write`.
static Status typed_update(const CommandContext *cc, Str argument) {
    if (!document_is_modified(cc->doc)) {
        editor_message(cc->ed, false, "No unsaved changes");
        return CX_OK;
    }
    return write_document(cc, argument);
}

// Reads the buffer's file again in place of its text. Unsaved changes are
// asked about (CX_ERR_BUSY) unless `force`; with it they are discarded,
// though undo can still bring them back. Without `force`, `b` is the buffer
// being edited: the answer reloads that one.
static Status reload_buffer(Editor *ed, Buffer *b, bool force) {
    Err err = {0};
    Str name = editor_buffer_name(b);
    Status st;
    if (!oil_is_buffer(b) && b->doc.path.len == 0) {
        editor_message(ed, true, "This buffer has no file to reload");
        return CX_ERR_INVALID_ARG;
    }
    if (!force && document_is_modified(&b->doc)) {
        static const PopupAnswer DISCARD = {S_INIT("Discard them and reload"), S_INIT("reload!")};
        StrBuf question;
        ASSERT(b == ed->buffer);
        strbuf_init(&question, ed->scratch);
        TRY(strbuf_appendf(&question, "%.*s has unsaved changes.", (int)name.len,
                           (const char *)name.ptr));
        TRY(popup_ask(ed, strbuf_str(&question), &DISCARD, 1));
        return CX_ERR_BUSY;
    }
    st = oil_is_buffer(b) ? oil_reload(ed, b, &err)
                          : document_reload(&b->doc, ed->scratch, ed->now_ms, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
        return st;
    }
    editor_message(ed, false, "Reloaded '%.*s'", (int)name.len, (const char *)name.ptr);
    return CX_OK;
}

static Status typed_reload(const CommandContext *cc, Str argument) {
    (void)argument;
    return reload_buffer(cc->ed, cc->buffer, false);
}

static Status typed_reload_force(const CommandContext *cc, Str argument) {
    (void)argument;
    return reload_buffer(cc->ed, cc->buffer, true);
}

// Reads every buffer that has a file from disk again, discarding changes.
// Fails, having tried every buffer, if any could not be read.
static Status typed_reload_all(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    isize i, done = 0;
    Status failed = CX_OK;
    (void)argument;
    for (i = 0; i < ed->buffer_count; i++) {
        Status st;
        if (ed->buffers[i]->doc.path.len == 0) continue;
        st = reload_buffer(ed, ed->buffers[i], true);
        if (st == CX_OK) done++;
        else if (failed == CX_OK) failed = st;
    }
    if (failed == CX_OK) editor_message(ed, false, "Reloaded %d buffer%s", (int)done, done == 1 ? "" : "s");
    return failed;
}

// Asks, in the dialog, what to do about the buffers that have unsaved
// changes, other than `except` if it is not NULL, naming them; the answers
// are `answers`. Returns CX_ERR_BUSY once asked.
static Status ask_unsaved(Editor *ed, const Buffer *except, const PopupAnswer *answers,
                          i32 count) {
    StrBuf question, names;
    isize i, unsaved = 0;
    bool listing = true;
    strbuf_init(&names, ed->scratch);
    for (i = 0; i < ed->buffer_count; i++) {
        const Buffer *b = ed->buffers[i];
        Str name = editor_buffer_name(b);
        if (b == except || !document_is_modified(&b->doc)) continue;
        unsaved++;
        // Best effort: a list cut short still says enough.
        if (listing && strbuf_appendf(&names, "%s%.*s", names.len > 0 ? ", " : "", (int)name.len,
                                      (const char *)name.ptr) != CX_OK) {
            listing = false;
        }
    }
    strbuf_init(&question, ed->scratch);
    TRY(strbuf_appendf(&question, "Unsaved changes in %d buffer%s (%.*s).", (int)unsaved,
                       unsaved == 1 ? "" : "s", (int)names.len, (const char *)names.ptr));
    TRY(popup_ask(ed, strbuf_str(&question), answers, count));
    return CX_ERR_BUSY;
}

// Ends the session; without `force`, not while a buffer has unsaved changes:
// then whether to save them all first or quit without them is asked.
static Status quit_all(Editor *ed, bool force) {
    static const PopupAnswer QUIT[] = {{S_INIT("Save all and quit"), S_INIT("write-quit-all")},
                                       {S_INIT("Quit without saving"), S_INIT("quit-all!")}};
    if (!force && editor_modified_count(ed) > 0) {
        return ask_unsaved(ed, NULL, QUIT, (i32)ARRAY_COUNT(QUIT));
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

static Status typed_quit(const CommandContext *cc, Str argument) {
    (void)argument;
    return quit_window(cc->ed, false);
}

static Status typed_quit_force(const CommandContext *cc, Str argument) {
    (void)argument;
    return quit_window(cc->ed, true);
}

static Status typed_quit_all(const CommandContext *cc, Str argument) {
    (void)argument;
    return quit_all(cc->ed, false);
}

static Status typed_quit_all_force(const CommandContext *cc, Str argument) {
    (void)argument;
    return quit_all(cc->ed, true);
}

// A refused write is asked about: the answer is `write-quit!`.
static Status typed_write_quit(const CommandContext *cc, Str argument) {
    TRY(save_document(cc->ed, argument, false, "write-quit!"));
    return quit_window(cc->ed, false);
}

// Writes over what refused it, and closes the window or quits only if that
// worked: a write that still fails leaves the text on screen with its error.
static Status typed_write_quit_force(const CommandContext *cc, Str argument) {
    TRY(save_document(cc->ed, argument, true, NULL));
    return quit_window(cc->ed, false);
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

static Status typed_vsplit(const CommandContext *cc, Str argument) {
    return split_window(cc->ed, argument, true);
}

static Status typed_hsplit(const CommandContext *cc, Str argument) {
    return split_window(cc->ed, argument, false);
}

// --- Buffers ---------------------------------------------------------------------

static Status typed_open(const CommandContext *cc, Str argument) {
    Str path;
    Status st;
    if (argument.len == 0) {
        editor_message(cc->ed, true, "open needs a file name");
        return CX_ERR_INVALID_ARG;
    }
    st = expand_home(cc->ed, argument, &path);
    if (st != CX_OK) {
        editor_message(cc->ed, true, "cannot use that file name: %s", status_name(st));
        return st;
    }
    return editor_go_to_file(cc->ed, path);
}

static Status typed_open_force(const CommandContext *cc, Str argument) {
    if (argument.len == 0) return typed_reload_force(cc, argument);
    return typed_open(cc, argument);
}

// Goes to the line the text gives, counting from 1; a line past the end is
// the last one, and 0 the first.
static Status typed_goto(const CommandContext *cc, Str argument) {
    isize line;
    Status st = number_parse_count(argument, &line);
    if (st != CX_OK) {
        editor_message(cc->ed, true, "goto needs a line number");
        return st;
    }
    return command_goto_line(cc->ed, line > 0 ? line : 1);
}

// Moves back or forward through the revisions, a number of steps given or
// else one.
static Status history_steps(Editor *ed, Str argument, HistoryMove move) {
    isize steps = 1;
    if (argument.len > 0) {
        Status st = number_parse_count(argument, &steps);
        if (st != CX_OK || steps < 1) {
            editor_message(ed, true, "needs a number of steps, 1 or more");
            return CX_ERR_INVALID_ARG;
        }
    }
    return command_history_move(ed, move, steps);
}

static Status typed_earlier(const CommandContext *cc, Str argument) {
    return history_steps(cc->ed, argument, HISTORY_EARLIER);
}

static Status typed_later(const CommandContext *cc, Str argument) {
    return history_steps(cc->ed, argument, HISTORY_LATER);
}

// Goes to the revision of the number given, on whichever branch of the
// history it is: 0 is the text as first read, and each change made since
// has the next number.
static Status typed_revision(const CommandContext *cc, Str argument) {
    isize revision = 0;
    if (number_parse_count(argument, &revision) != CX_OK) {
        editor_message(cc->ed, true, "needs a revision's number, 0 or more");
        return CX_ERR_INVALID_ARG;
    }
    return command_history_move(cc->ed, HISTORY_REVISION, revision);
}

static Status typed_undo_log_aside(const CommandContext *cc, Str argument) {
    (void)argument;
    return undo_log_set_aside(cc->ed, cc->doc);
}

static Status typed_new(const CommandContext *cc, Str argument) {
    (void)argument;
    TRY(editor_record_jump(cc->ed));
    return editor_new_buffer(cc->ed);
}

static Status typed_buffer_next(const CommandContext *cc, Str argument) {
    (void)argument;
    TRY(editor_record_jump(cc->ed));
    return editor_step_buffer(cc->ed, 1);
}

static Status typed_buffer_previous(const CommandContext *cc, Str argument) {
    (void)argument;
    TRY(editor_record_jump(cc->ed));
    return editor_step_buffer(cc->ed, -1);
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

// Asks, in the dialog, whether to close the buffer `b`, which has unsaved
// changes, all the same. Returns CX_ERR_BUSY once asked.
Status command_ask_close_buffer(Editor *ed, const Buffer *b) {
    Str name = editor_buffer_name(b);
    PopupAnswer answer = {S("Close without saving"), {0}};
    StrBuf question;
    strbuf_init(&question, ed->scratch);
    TRY(strbuf_appendf(&question, "Unsaved changes in %.*s.", (int)name.len,
                       (const char *)name.ptr));
    TRY(command_line(ed, "buffer-close!", b == ed->buffer ? (Str){0} : name, &answer.line));
    TRY(popup_ask(ed, strbuf_str(&question), &answer, 1));
    return CX_ERR_BUSY;
}

// Closes the buffer `argument` names, or the one shown if it is empty.
// Without `force`, a buffer with unsaved changes is kept, and whether to
// close it all the same is asked (CX_ERR_BUSY). The buffer picker, if open,
// is listed again.
static Status close_named(Editor *ed, Str argument, bool force) {
    Buffer *b = ed->buffer;
    if (argument.len > 0) TRY(find_buffer(ed, argument, &b));
    if (!force && document_is_modified(&b->doc)) return command_ask_close_buffer(ed, b);
    TRY(editor_close_buffer(ed, b));
    return command_relist_buffer_picker(ed);
}

static Status typed_buffer_close(const CommandContext *cc, Str argument) {
    return close_named(cc->ed, argument, false);
}

Status command_close_buffer(const CommandContext *cc) {
    return close_named(cc->ed, (Str){0}, false);
}

static Status typed_buffer_close_force(const CommandContext *cc, Str argument) {
    return close_named(cc->ed, argument, true);
}

// Closes every buffer but the one shown. Without `force`, none is closed if
// any of them has unsaved changes, and whether to close them all the same is
// asked (CX_ERR_BUSY).
static Status close_others(Editor *ed, bool force) {
    static const PopupAnswer CLOSE = {S_INIT("Close without saving"),
                                      S_INIT("buffer-close-others!")};
    isize i;
    if (!force) {
        for (i = 0; i < ed->buffer_count; i++) {
            if (ed->buffers[i] != ed->buffer && document_is_modified(&ed->buffers[i]->doc)) {
                return ask_unsaved(ed, ed->buffer, &CLOSE, 1);
            }
        }
    }
    for (i = ed->buffer_count - 1; i >= 0; i--) {
        if (ed->buffers[i] != ed->buffer) TRY(editor_close_buffer(ed, ed->buffers[i]));
    }
    return CX_OK;
}

Status command_close_other_buffers(const CommandContext *cc) {
    return close_others(cc->ed, false);
}

static Status typed_buffer_close_others(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_close_other_buffers(cc);
}

static Status typed_buffer_close_others_force(const CommandContext *cc, Str argument) {
    (void)argument;
    return close_others(cc->ed, true);
}

Status command_write_buffer(Editor *ed, Buffer *b, bool force, Err *err) {
    Document *d = &b->doc;
    Status st = document_save_check(d, ed->scratch, force, err);
    if (st == CX_OK) {
        st = editor_tidy_for_save(ed, b);
        if (st == CX_OK) {
            st = document_save(d, ed->scratch, ed->now_ms, force, err);
        } else {
            st = ERR(err, st, "cannot tidy '%.*s' for saving: %s", (int)d->path.len,
                     (const char *)d->path.ptr, status_name(st));
        }
    }
    if (st == CX_OK) {
        language_servers_saved(ed, b);
        editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_SAVED, .buffer = b->id});
    }
    return st;
}

// Saves every buffer that has changes and a file to save them to. Fails,
// having tried every buffer, if any could not be saved; the message gives
// the first failure.
static Status save_all(Editor *ed, bool force) {
    isize i, written = 0, nameless = 0, failed = 0;
    Err err = {0}, first = {0};
    Status st;
    for (i = 0; i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        if (oil_is_buffer(ed->buffers[i])) continue;
        if (!document_is_modified(d)) continue;
        if (d->path.len == 0) {
            nameless++;
            continue;
        }
        st = command_write_buffer(ed, ed->buffers[i], force, &err);
        if (st != CX_OK) {
            if (failed++ == 0) first = err;
            continue;
        }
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
    TRY(vcs_refresh_branch(ed));
    editor_message(ed, false, "Wrote %d buffer%s", (int)written, written == 1 ? "" : "s");
    return CX_OK;
}

static Status write_all(const CommandContext *cc, Str argument) {
    (void)argument;
    return save_all(cc->ed, false);
}

static Status write_all_force(const CommandContext *cc, Str argument) {
    (void)argument;
    return save_all(cc->ed, true);
}

static Status typed_write_quit_all(const CommandContext *cc, Str argument) {
    TRY(write_all(cc, argument));
    cc->ed->quit = true;
    return CX_OK;
}

// Ends the session after saving, even if some buffer could not be saved.
static Status typed_write_quit_all_force(const CommandContext *cc, Str argument) {
    Status ignored = write_all_force(cc, argument);
    (void)ignored; // the user asked to leave regardless
    cc->ed->quit = true;
    return CX_OK;
}

// Closes every buffer, leaving the editor on a new empty one. Without
// `force`, none is closed if any has unsaved changes: that is asked about.
static Status close_all(Editor *ed, bool force) {
    static const PopupAnswer CLOSE = {S_INIT("Close them without saving"),
                                      S_INIT("buffer-close-all!")};
    isize i;
    if (!force && editor_modified_count(ed) > 0) return ask_unsaved(ed, NULL, &CLOSE, 1);
    for (i = ed->buffer_count - 1; i >= 0; i--) TRY(editor_close_buffer(ed, ed->buffers[i]));
    return CX_OK;
}

static Status typed_buffer_close_all(const CommandContext *cc, Str argument) {
    (void)argument;
    return close_all(cc->ed, false);
}

static Status typed_buffer_close_all_force(const CommandContext *cc, Str argument) {
    (void)argument;
    return close_all(cc->ed, true);
}

// Saves the buffer, then closes it.
static Status typed_write_buffer_close(const CommandContext *cc, Str argument) {
    TRY(write_document(cc, argument));
    return close_named(cc->ed, (Str){0}, false);
}

// Closes the buffer even if saving fails.
static Status typed_write_buffer_close_force(const CommandContext *cc, Str argument) {
    Status ignored = write_document_force(cc, argument);
    (void)ignored; // the user asked to close regardless
    return close_named(cc->ed, (Str){0}, true);
}

// Ends the session with the exit code given, 1 if none. Without `force`,
// not while a buffer has unsaved changes.
static Status cquit(Editor *ed, Str argument, bool force) {
    isize code = 1;
    if (argument.len > 0) {
        Status st = number_parse_count(argument, &code);
        if (st != CX_OK || code > 255) {
            editor_message(ed, true, "cquit needs an exit code from 0 to 255");
            return CX_ERR_INVALID_ARG;
        }
    }
    TRY(quit_all(ed, force));
    ed->exit_code = (i32)code;
    return CX_OK;
}

static Status typed_cquit(const CommandContext *cc, Str argument) {
    return cquit(cc->ed, argument, false);
}

static Status typed_cquit_force(const CommandContext *cc, Str argument) {
    return cquit(cc->ed, argument, true);
}

// Installs a grammar: the one named, or the one this file's language needs.
static Status typed_grammar_install(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Language *language = argument.len > 0 ? languages_by_name(&ed->languages, argument)
                                          : document_detect_language(cc->doc, &ed->languages);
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

static Status typed_grammar_prompt_dismiss(const CommandContext *cc, Str argument) {
    (void)argument;
    return editor_dismiss_grammar_prompt(cc->ed);
}

// Reads the configuration file again and applies it from scratch.
static Status typed_config_reload(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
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

// :theme <name> chooses a theme for the session; with no name, says which
// is in use. A problem in the theme's file is said as the configuration's
// are, and the rest of it applies.
static Status typed_theme(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Err err = {0};
    isize before = ed->config.total;
    Status st;
    if (argument.len == 0) {
        editor_message(ed, false, "theme = %.*s", (int)ed->theme_name.len,
                       (const char *)ed->theme_name.ptr);
        return CX_OK;
    }
    st = config_theme(ed, argument, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return st;
    }
    if (ed->config.total > before && before < ed->config.len) {
        const ConfigProblem *p = &ed->config.items[before];
        Str file = p->file.len > 0 ? path_base(p->file) : S("config");
        editor_message(ed, true, "%.*s line %d: %.*s", (int)file.len, (const char *)file.ptr,
                       (int)p->line, (int)p->text.len, (const char *)p->text.ptr);
    }
    return CX_OK;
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
static Status typed_set(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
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

static Status typed_get(const CommandContext *cc, Str argument) {
    isize at = 0;
    Str name = str_next_word(argument, &at);
    if (name.len == 0) {
        editor_message(cc->ed, true, "get needs the name of a setting");
        return CX_ERR_INVALID_ARG;
    }
    return say_setting(cc->ed, name);
}

static Status typed_toggle(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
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
static Status open_config(Editor *ed) {
    Str path = ed->config.path;
    if (path.len == 0 && config_default_path(ed->scratch, &path) != CX_OK) {
        editor_message(ed, true, "The system gives no place for a configuration file");
        return CX_ERR_NOT_FOUND;
    }
    return editor_go_to_file(ed, path);
}

Status command_open_config(const CommandContext *cc) {
    return open_config(cc->ed);
}

static Status typed_config_open(const CommandContext *cc, Str argument) {
    (void)argument;
    return open_config(cc->ed);
}

// Opens the file of the problem chosen (an index into `ed->config`), the
// configuration file or a theme file, at its line if it was tied to one.
static Status go_to_config_problem(Editor *ed, const PickerItem *item) {
    const ConfigProblem *p = &ed->config.items[item->data];
    if (p->file.len > 0) {
        TRY(editor_go_to_file(ed, p->file));
    } else {
        TRY(open_config(ed));
    }
    return p->line > 0 ? command_goto_line(ed, (isize)p->line) : CX_OK;
}

static Status place_of_config_problem(Editor *ed, const PickerItem *item, PickerPlace *out) {
    const ConfigProblem *p = &ed->config.items[item->data];
    *out = (PickerPlace){0, p->file.len > 0 ? p->file : ed->config.path,
                         p->line > 0 ? (isize)p->line - 1 : -1, 0};
    return CX_OK;
}

// Lists in a picker what was wrong with the configuration file, and the
// theme files it led to, when they were last read, each with its file and
// line; choosing one opens the file there.
static Status typed_config_problems(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    const ConfigReport *report = &ed->config;
    isize i;
    (void)argument;
    TRY(picker_begin(&ed->picker, "Configuration problems", go_to_config_problem));
    ed->picker.place = place_of_config_problem;
    for (i = 0; i < report->len; i++) {
        const ConfigProblem *p = &report->items[i];
        Str file = path_base(p->file);
        StrBuf text;
        strbuf_init(&text, ed->scratch);
        if (file.len > 0) TRY(strbuf_appendf(&text, "%.*s ", (int)file.len, (const char *)file.ptr));
        if (p->line > 0) TRY(strbuf_appendf(&text, "line %d  ", (int)p->line));
        TRY(strbuf_append(&text, p->text));
        TRY(picker_add(&ed->picker, strbuf_str(&text), i));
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
static Status typed_indent_style(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Document *d = cc->doc;
    i32 indent;
    if (argument.len > 0) {
        isize spaces = 0;
        if (!str_eq(argument, S("tabs")) &&
            (number_parse_count(argument, &spaces) != CX_OK || spaces < 1 ||
             spaces > EDITOR_INDENT_MAX)) {
            editor_message(ed, true, "indent-style takes tabs, or a number of spaces from 1 to %d",
                           EDITOR_INDENT_MAX);
            return CX_ERR_INVALID_ARG;
        }
        d->indent_known = true;
        d->indent = (i32)spaces;
        d->style_indent_known = false;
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
static Status typed_line_ending(const CommandContext *cc, Str argument) {
    if (str_eq_ascii_case(argument, S("lf"))) {
        TRY(command_set_line_ending(cc->ed, TEXT_LINE_ENDING_LF));
    } else if (str_eq_ascii_case(argument, S("crlf"))) {
        TRY(command_set_line_ending(cc->ed, TEXT_LINE_ENDING_CRLF));
    } else if (argument.len > 0) {
        editor_message(cc->ed, true, "line-ending takes lf or crlf");
        return CX_ERR_INVALID_ARG;
    }
    editor_message(cc->ed, false, "Line endings: %s",
                   cc->doc->line_ending == TEXT_LINE_ENDING_CRLF ? "CRLF" : "LF");
    return CX_OK;
}

// :bom on or off: whether the file is written with a byte order mark, in its
// encoding. A change makes the buffer count as unsaved. With no argument,
// says which is in force.
static Status typed_bom(const CommandContext *cc, Str argument) {
    Document *d = cc->doc;
    bool on = d->bom;
    if (str_eq_ascii_case(argument, S("on"))) {
        on = true;
    } else if (str_eq_ascii_case(argument, S("off"))) {
        on = false;
    } else if (argument.len > 0) {
        editor_message(cc->ed, true, "bom takes on or off");
        return CX_ERR_INVALID_ARG;
    }
    if (on && encoding_bom(d->encoding).len == 0) {
        Str name = encoding_name(d->encoding);
        editor_message(cc->ed, true, "%.*s has no byte order mark", (int)name.len,
                       (const char *)name.ptr);
        return CX_ERR_INVALID_ARG;
    }
    if (on != d->bom) {
        d->bom = on;
        d->saved_revision = -1;
    }
    editor_message(cc->ed, false, "Byte order mark: %s", on ? "on" : "off");
    return CX_OK;
}

// :encoding and a name (encoding_from_name): the encoding of the buffer's
// file, kept to from then on. A buffer with no unsaved changes whose file is
// there reads it again in that encoding, which puts right a file judged
// wrongly; any other keeps its text, and its next save writes it in the new
// encoding, with a byte order mark for UTF-16 and none for Windows-1252.
// With no argument, says which is in force.
static Status typed_encoding(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Document *d = cc->doc;
    Encoding encoding;
    Str name;
    if (argument.len > 0) {
        if (!encoding_from_name(argument, &encoding)) {
            editor_message(ed, true, "encoding takes utf-8, utf-16le, utf-16be or windows-1252");
            return CX_ERR_INVALID_ARG;
        }
        if (d->path.len > 0 && d->disk_exists && !document_is_modified(d)) {
            Encoding was = d->encoding;
            bool was_chosen = d->encoding_chosen;
            Err err = {0};
            Status st;
            d->encoding = encoding;
            d->encoding_chosen = true;
            st = document_reload(d, ed->scratch, ed->now_ms, &err);
            if (st != CX_OK) {
                d->encoding = was;
                d->encoding_chosen = was_chosen;
                editor_message(ed, true, "%s", err.msg);
                return st;
            }
        } else if (encoding != d->encoding) {
            d->encoding = encoding;
            if (encoding != ENCODING_UTF8) d->bom = encoding_bom(encoding).len > 0;
            d->saved_revision = -1;
        }
        d->encoding_chosen = true;
    }
    name = encoding_name(d->encoding);
    editor_message(ed, false, "Encoding: %.*s", (int)name.len, (const char *)name.ptr);
    return CX_OK;
}

// Sets the language of this buffer by name, in place of the one its file's
// name gives; with no name, or "auto", goes back to the file's name.
static Status typed_set_language(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Document *d = cc->doc;
    Language *language;
    if (argument.len == 0 || str_eq(argument, S("auto"))) {
        language = document_detect_language(d, &ed->languages);
        d->language_chosen = NULL;
        document_set_language(d, language);
        editor_message(ed, false, "Language: %s", language ? language->name : "none");
        return CX_OK;
    }
    language = languages_by_name(&ed->languages, argument);
    if (!language) {
        editor_message(ed, true, "celix knows no language called '%.*s'", (int)argument.len,
                       (const char *)argument.ptr);
        return CX_ERR_NOT_FOUND;
    }
    d->language_chosen = language;
    document_set_language(d, language);
    editor_message(ed, false, "Language: %s", language->name);
    return CX_OK;
}

// Changes the directory celix works in. A relative file name that a buffer
// has is made a full path first, so that it stays the same file.
static Status typed_cd(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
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
            editor_message(ed, true, "Changed directory, but could not keep the name of '%.*s': %s",
                           (int)d->path.len, (const char *)d->path.ptr, status_name(st));
            return st;
        }
    }
    TRY(vcs_refresh_branch(ed));
    editor_message(ed, false, "%.*s", (int)ed->cwd.len, (const char *)ed->cwd.ptr);
    return CX_OK;
}

static Status typed_nohlsearch(const CommandContext *cc, Str argument) {
    (void)argument;
    cc->ed->search_hidden = true;
    return CX_OK;
}

static Status typed_pwd(const CommandContext *cc, Str argument) {
    Str cwd;
    Status st = os_cwd(cc->scratch, &cwd);
    (void)argument;
    if (st != CX_OK) {
        editor_message(cc->ed, true, "The current directory cannot be found: %s", status_name(st));
        return st;
    }
    editor_message(cc->ed, false, "%.*s", (int)cwd.len, (const char *)cwd.ptr);
    return CX_OK;
}

static Status typed_lsp_restart(const CommandContext *cc, Str argument) {
    return language_servers_restart(cc->ed, argument);
}

static Status typed_lsp_log(const CommandContext *cc, Str argument) {
    return language_servers_log(cc->ed, argument);
}

static Status typed_lsp_stop(const CommandContext *cc, Str argument) {
    return language_servers_stop(cc->ed, argument);
}

static Status typed_lsp_workspace_command(const CommandContext *cc, Str argument) {
    return language_servers_workspace_command(cc->ed, argument);
}

static Status typed_format(const CommandContext *cc, Str argument) {
    (void)argument;
    return language_servers_format(cc->ed);
}

static Status typed_sort(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_sort_selections(cc->ed, false);
}

static Status typed_rsort(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_sort_selections(cc->ed, true);
}

static Status typed_pipe(const CommandContext *cc, Str argument) {
    return shell_run(cc->ed, SHELL_REPLACE, argument);
}

static Status typed_pipe_to(const CommandContext *cc, Str argument) {
    return shell_run(cc->ed, SHELL_IGNORE, argument);
}

static Status typed_insert_output(const CommandContext *cc, Str argument) {
    return shell_run(cc->ed, SHELL_INSERT, argument);
}

static Status typed_append_output(const CommandContext *cc, Str argument) {
    return shell_run(cc->ed, SHELL_APPEND, argument);
}

static Status typed_run_shell_command(const CommandContext *cc, Str argument) {
    return shell_run(cc->ed, SHELL_SHOW, argument);
}

#define REFLOW_WIDTH_DEFAULT 79

// Fills the lines of the selections to the width given, or 79 columns.
static Status typed_reflow(const CommandContext *cc, Str argument) {
    isize width = REFLOW_WIDTH_DEFAULT;
    if (argument.len > 0) {
        Status st = number_parse_count(argument, &width);
        if (st != CX_OK || width < 1) {
            editor_message(cc->ed, true, "reflow needs a width in columns, 1 or more");
            return CX_ERR_INVALID_ARG;
        }
    }
    return command_reflow_selections(cc->ed, width);
}

// Lists the registers that hold something, in the info box, until the next
// key.
static Status typed_registers(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    isize i;
    (void)argument;
    for (i = 0; i < ed->registers.len; i++) {
        if (ed->registers.slots[i].count > 0 &&
            ed->registers.slots[i].name < REGISTERS_HISTORY_BASE) {
            ed->which_key.registers_listed = true;
            return CX_OK;
        }
    }
    editor_message(ed, false, "No registers hold anything");
    return CX_OK;
}

static Status accept_message(Editor *ed, const PickerItem *item) {
    return popup_show(ed, item->text);
}

// Lists the messages said lately in a picker, the newest first; warnings
// and errors are marked. The one chosen is shown whole, wrapped, in the
// popup: the message line and the picker cut what is too wide for them.
static Status typed_messages(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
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

// Opens the log file, with what the log has kept written to it first.
static Status typed_log_open(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Str path;
    Status st;
    (void)argument;
    editor_log_flush(ed);
    st = editor_log_path(ed, &path);
    if (st == CX_ERR_NOT_FOUND) {
        editor_message(ed, true, "The system gives no place for a log");
        return st;
    }
    TRY(st);
    if (!file_exists(ed->scratch, path)) {
        editor_message(ed, false, "Nothing has been logged in '%.*s'", (int)path.len,
                       (const char *)path.ptr);
        return CX_OK;
    }
    return editor_go_to_file(ed, path);
}

// Opens the plugin log, which is written as things are logged
// (plugin/plugins.h).
static Status typed_plugin_log(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Str path = ed->plugin_log_path;
    (void)argument;
    if (path.len == 0) {
        editor_message(ed, false, "No plugins are in use: there is no plugins directory");
        return CX_OK;
    }
    if (!file_exists(ed->scratch, path)) {
        editor_message(ed, false, "Nothing has been logged in '%.*s'", (int)path.len,
                       (const char *)path.ptr);
        return CX_OK;
    }
    return editor_go_to_file(ed, path);
}

// :bind <mode> <keys> -> <steps>, until the configuration is reloaded; see
// config_bind.
static Status typed_bind(const CommandContext *cc, Str argument) {
    Err err = {0};
    Str notice;
    Status st = config_bind(cc->ed, argument, &notice, &err);
    if (st != CX_OK) {
        editor_message(cc->ed, true, "%s", err.msg);
        return st;
    }
    if (notice.len > 0) {
        editor_message_at(cc->ed, MESSAGE_WARNING, "%.*s", (int)notice.len,
                          (const char *)notice.ptr);
    }
    return CX_OK;
}

// :unbind <mode> <keys>, until the configuration is reloaded.
static Status typed_unbind(const CommandContext *cc, Str argument) {
    Err err = {0};
    Status st = config_unbind(cc->ed, argument, &err);
    if (st != CX_OK) editor_message(cc->ed, true, "%s", err.msg);
    return st;
}

// The most `:read` takes from a file.
#define TYPED_READ_MAX MB(64)

// --- Registers and the clipboard ---------------------------------------------

static Status typed_yank_join(const CommandContext *cc, Str argument) {
    return command_register_op(cc, COMMAND_REGISTER_DEFAULT, COMMAND_OP_YANK_JOIN, argument);
}
static Status typed_clipboard_yank(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_register_op(cc, COMMAND_REGISTER_CLIPBOARD, COMMAND_OP_YANK_MAIN, (Str){0});
}
static Status typed_clipboard_yank_join(const CommandContext *cc, Str argument) {
    return command_register_op(cc, COMMAND_REGISTER_CLIPBOARD, COMMAND_OP_YANK_JOIN, argument);
}
static Status typed_clipboard_paste_after(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_register_op(cc, COMMAND_REGISTER_CLIPBOARD, COMMAND_OP_PASTE_AFTER, (Str){0});
}
static Status typed_clipboard_paste_before(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_register_op(cc, COMMAND_REGISTER_CLIPBOARD, COMMAND_OP_PASTE_BEFORE, (Str){0});
}
static Status typed_clipboard_paste_replace(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_register_op(cc, COMMAND_REGISTER_CLIPBOARD, COMMAND_OP_PASTE_REPLACE, (Str){0});
}
static Status typed_primary_clipboard_yank(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_register_op(cc, COMMAND_REGISTER_PRIMARY, COMMAND_OP_YANK_MAIN, (Str){0});
}
static Status typed_primary_clipboard_yank_join(const CommandContext *cc, Str argument) {
    return command_register_op(cc, COMMAND_REGISTER_PRIMARY, COMMAND_OP_YANK_JOIN, argument);
}
static Status typed_primary_clipboard_paste_after(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_register_op(cc, COMMAND_REGISTER_PRIMARY, COMMAND_OP_PASTE_AFTER, (Str){0});
}
static Status typed_primary_clipboard_paste_before(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_register_op(cc, COMMAND_REGISTER_PRIMARY, COMMAND_OP_PASTE_BEFORE, (Str){0});
}
static Status typed_primary_clipboard_paste_replace(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_register_op(cc, COMMAND_REGISTER_PRIMARY, COMMAND_OP_PASTE_REPLACE, (Str){0});
}

// Says how the system clipboard is reached from here.
static Status typed_show_clipboard_provider(const CommandContext *cc, Str argument) {
    char how[128];
    (void)argument;
    cc->ed->clipboard = (Clipboard){0};
    clipboard_describe(&cc->ed->clipboard, cc->ed->perm, cc->scratch, how, (isize)sizeof how);
    editor_message(cc->ed, false, "Clipboard: %s", how);
    return CX_OK;
}

// Empties the register named, or every register if none is. The history of
// yanks is not a register and stays.
static Status typed_clear_register(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    isize i;
    if (argument.len > 0) {
        Utf8Decoded name = utf8_decode(argument, 0);
        if (name.len != argument.len) {
            editor_message(ed, true, "clear-register needs one register name");
            return CX_ERR_INVALID_ARG;
        }
        return registers_set(&ed->registers, name.codepoint, NULL, 0);
    }
    for (i = 0; i < ed->registers.len; i++) {
        if (ed->registers.slots[i].name < REGISTERS_HISTORY_BASE) {
            TRY(registers_set(&ed->registers, ed->registers.slots[i].name, NULL, 0));
        }
    }
    return CX_OK;
}

// --- Files, the screen and the syntax tree --------------------------------------

// Renames the file of the buffer, if it has been written, and points the
// buffer at the new name; language servers are told the old one closed and
// hear of the new one when it is next synced. Unsaved changes stay unsaved.
static Status typed_move(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Document *d = cc->doc;
    Err err = {0};
    Str path;
    Buffer *holder;
    Status st;
    if (argument.len == 0) {
        editor_message(ed, true, "move needs a file name");
        return CX_ERR_INVALID_ARG;
    }
    if (d->path.len == 0) {
        editor_message(ed, true, "This buffer has no file to move");
        return CX_ERR_INVALID_ARG;
    }
    st = expand_home(ed, argument, &path);
    if (st != CX_OK) {
        editor_message(ed, true, "cannot use that file name: %s", status_name(st));
        return st;
    }
    holder = editor_buffer_for_path(ed, path);
    if (holder || file_exists(cc->scratch, path)) {
        editor_message(ed, true, "'%.*s' already exists", (int)path.len, (const char *)path.ptr);
        return CX_ERR_EXISTS;
    }
    if (file_exists(cc->scratch, d->path)) {
        st = file_replace(cc->scratch, d->path, path, &err);
        if (st != CX_OK) {
            editor_message(ed, true, "%s", err.msg);
            return st;
        }
    }
    language_servers_closing(ed, cc->buffer);
    st = document_file_moved(d, cc->scratch, path);
    if (st != CX_OK) {
        editor_message(ed, true, "cannot use that file name: %s", status_name(st));
        return st;
    }
    editor_message(ed, false, "Moved to '%.*s'", (int)path.len, (const char *)path.ptr);
    return CX_OK;
}

// Asks for the whole screen to be drawn again, as the terminal may show
// something else after another program wrote on it.
static Status typed_redraw(const CommandContext *cc, Str argument) {
    (void)argument;
    cc->ed->redraw = true;
    return CX_OK;
}

static Status typed_yank_diagnostic(const CommandContext *cc, Str argument) {
    return command_yank_diagnostics(cc->ed, argument);
}

// Opens the workspace's own configuration file, a new one if it has none.
static Status typed_config_open_workspace(const CommandContext *cc, Str argument) {
    Str path;
    (void)argument;
    TRY(workspace_config_path(cc->scratch, cc->scratch, cc->ed->cwd, &path));
    return editor_go_to_file(cc->ed, path);
}

// Says which highlight scopes cover the primary cursor's character: in a
// popup, all of them; or, with `winner_only`, the one that colours it, in
// the message line.
static Status show_scopes(Editor *ed, bool winner_only) {
    Str text;
    TRY(syntax_scopes_at(&ed->doc->syntax, ed->scratch, ed->doc->text,
                         range_from(selection_primary(&ed->doc->selection)), winner_only, &text));
    if (text.len == 0) {
        editor_message(ed, false, "No highlight scope here");
        return CX_OK;
    }
    if (winner_only) {
        editor_message(ed, false, "%.*s", (int)text.len, (const char *)text.ptr);
        return CX_OK;
    }
    return popup_show(ed, text);
}

static Status typed_tree_sitter_scopes(const CommandContext *cc, Str argument) {
    (void)argument;
    return show_scopes(cc->ed, false);
}

static Status typed_tree_sitter_highlight_name(const CommandContext *cc, Str argument) {
    (void)argument;
    return show_scopes(cc->ed, true);
}

// Shows, in a popup, the syntax subtree that spans the primary selection.
static Status typed_tree_sitter_subtree(const CommandContext *cc, Str argument) {
    Range primary = selection_primary(&cc->doc->selection);
    Str text;
    (void)argument;
    TRY(syntax_subtree(&cc->doc->syntax, cc->scratch, range_from(primary), range_to(primary),
                       &text));
    if (text.len == 0) {
        editor_message(cc->ed, true, "This file has no syntax tree");
        return CX_ERR_NOT_FOUND;
    }
    return popup_show(cc->ed, text);
}

// --- Small ones ---------------------------------------------------------------

static Status typed_echo(const CommandContext *cc, Str argument) {
    editor_message(cc->ed, false, "%.*s", (int)argument.len, (const char *)argument.ptr);
    return CX_OK;
}

static Status typed_noop(const CommandContext *cc, Str argument) {
    (void)cc;
    (void)argument;
    return CX_OK;
}

// Says what the character under the primary cursor is: the character, its
// code point, and its UTF-8 bytes.
static Status typed_character_info(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Rope text = cc->doc->text;
    Range cursor = selection_primary(&cc->doc->selection);
    isize at = cursor.head > cursor.anchor ? text_prev_codepoint(text, cursor.head) : cursor.head;
    Utf8Decoded c;
    u8 bytes[UTF8_MAX_BYTES];
    StrBuf hex;
    isize i, len = 0;
    (void)argument;
    if (at >= text.len) {
        editor_message(ed, false, "End of the buffer");
        return CX_OK;
    }
    c = text_codepoint_at(text, at);
    TRY(utf8_encode(c.codepoint, bytes, &len));
    strbuf_init(&hex, ed->scratch);
    for (i = 0; i < len; i++) TRY(strbuf_appendf(&hex, "%s%02X", i > 0 ? " " : "", (unsigned)bytes[i]));
    if (c.codepoint < 0x20 || c.codepoint == 0x7F) {
        editor_message(ed, false, "U+%04X (control)  UTF-8: %.*s", (unsigned)c.codepoint,
                       (int)hex.len, (const char *)hex.ptr);
    } else {
        editor_message(ed, false, "%.*s  U+%04X  decimal %u  UTF-8: %.*s", (int)len,
                       (const char *)bytes, (unsigned)c.codepoint, (unsigned)c.codepoint,
                       (int)hex.len, (const char *)hex.ptr);
    }
    return CX_OK;
}

// Inserts the text of a file at every cursor, as a paste would.
static Status typed_read(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    Err err = {0};
    Str path, text = {0};
    Status st;
    if (argument.len == 0) {
        editor_message(ed, true, "read needs a file name");
        return CX_ERR_INVALID_ARG;
    }
    st = expand_home(ed, argument, &path);
    if (st == CX_OK) st = file_read_all(cc->scratch, path, (isize)TYPED_READ_MAX, &text, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : "cannot read that file");
        return st;
    }
    return command_insert_text(ed, text);
}

static Status typed_reset_diff_change(const CommandContext *cc, Str argument) {
    (void)argument;
    return command_at(command_find(S("reset_diff_change")))->fn(cc);
}

static Status typed_vsplit_new(const CommandContext *cc, Str argument) {
    (void)argument;
    TRY(editor_split(cc->ed, true));
    return editor_new_buffer(cc->ed);
}

static Status typed_hsplit_new(const CommandContext *cc, Str argument) {
    (void)argument;
    TRY(editor_split(cc->ed, false));
    return editor_new_buffer(cc->ed);
}

#ifdef CELIX_DEBUG
// Ends the program abnormally on purpose, to check by hand that the
// terminal is put back however celix dies. Debug builds only.
//   :debug-crash assert    a failed assertion
//   :debug-crash           a crash proper, as from a bad memory access
static Status typed_debug_crash(const CommandContext *cc, Str argument) {
    if (str_eq(argument, S("assert"))) ASSERT(cc->ed == NULL);
    os_crash_for_testing();
    return CX_OK;
}
#endif

static Status typed_substitute(const CommandContext *cc, Str argument) {
    (void)argument;
    return search_substitute(cc->ed, S("s"));
}

static const TypedCommand TYPED_COMMANDS[] = {
    {"write", "w", write_document, "Save, to a file if one is named"},
    {"write!", "w!", write_document_force, "Save, overwriting the file"},
    {"update", "u", typed_update, "Save if there are changes"},
    {"reload", "rl", typed_reload, "Reload the file from disk"},
    {"reload!", "rl!", typed_reload_force, "Reload, discarding changes"},
    {"reload-all", "rla", typed_reload_all, "Reload every buffer, discarding changes"},
    {"quit", "q", typed_quit, "Close the window, or quit"},
    {"quit!", "q!", typed_quit_force, "Close the window or quit, discarding changes"},
    {"quit-all", "qa", typed_quit_all, "Quit all"},
    {"quit-all!", "qa!", typed_quit_all_force, "Quit all, discarding changes"},
    {"vsplit", "vs vsp", typed_vsplit, "Split right, on a file if one is named"},
    {"vsplit-new", "vnew", typed_vsplit_new, "Split right, on an empty buffer"},
    {"hsplit", "hs sp", typed_hsplit, "Split down, on a file if one is named"},
    {"hsplit-new", "hnew", typed_hsplit_new, "Split down, on an empty buffer"},
    {"write-all", "wa", write_all, "Save all buffers"},
    {"write-all!", "wa!", write_all_force, "Save all buffers, overwriting files"},
    {"write-quit-all", "wqa xa", typed_write_quit_all, "Save all and quit"},
    {"write-quit-all!", "wqa! xa!", typed_write_quit_all_force, "Save all and quit, whatever fails"},
    {"cquit", "cq", typed_cquit, "Quit with an exit code (1 if none)"},
    {"cquit!", "cq!", typed_cquit_force, "Quit with an exit code, discarding changes"},
    {"open", "o edit e", typed_open, "Open the named file"},
    {"open!", "o! edit! e!", typed_open_force,
     "Open the named file, or reload this one discarding changes"},
    {"new", "n", typed_new, "Open an empty buffer"},
    {"buffer-next", "bn bnext", typed_buffer_next, "Next buffer"},
    {"buffer-previous", "bp bprev", typed_buffer_previous, "Previous buffer"},
    {"buffer-close", "bc bclose bd bdelete", typed_buffer_close,
     "Close this buffer, or the one named"},
    {"buffer-close!", "bc! bclose! bd! bdelete!", typed_buffer_close_force,
     "Close the buffer, discarding changes"},
    {"buffer-close-all", "bca bcloseall", typed_buffer_close_all, "Close all buffers"},
    {"buffer-close-all!", "bca! bcloseall!", typed_buffer_close_all_force,
     "Close all buffers, discarding changes"},
    {"write-buffer-close", "wbc", typed_write_buffer_close, "Save and close this buffer"},
    {"write-buffer-close!", "wbc!", typed_write_buffer_close_force,
     "Save and close, even if saving fails"},
    {"buffer-close-others", "bco bcloseothers bcloseother", typed_buffer_close_others,
     "Close all other buffers"},
    {"buffer-close-others!", "bco! bcloseothers! bcloseother!", typed_buffer_close_others_force,
     "Close other buffers, discarding changes"},
    {"goto", "g", typed_goto, "Go to the given line"},
    {"earlier", "ea ear", typed_earlier, "Go back in history by a count"},
    {"later", "lat", typed_later, "Go forward in history by a count"},
    {"revision", "rev", typed_revision, "Go to a numbered state of the history"},
    {"undo-log-aside", "", typed_undo_log_aside, "Start the undo history again, keeping the old"},
    {"write-quit", "wq x", typed_write_quit, "Save and close the window or quit"},
    {"write-quit!", "wq! x!", typed_write_quit_force, "Save over the file, then close or quit"},
    {"config-reload", "", typed_config_reload, "Reload the configuration"},
    {"config-open", "", typed_config_open, "Open the configuration file"},
    {"config-open-workspace", "", typed_config_open_workspace, "Open the workspace configuration"},
    {"move", "mv", typed_move, "Rename this buffer's file"},
    {"redraw", "", typed_redraw, "Draw the whole screen again"},
    {"yank-diagnostic", "", typed_yank_diagnostic, "Yank the diagnostics under the cursor"},
    {"tree-sitter-scopes", "", typed_tree_sitter_scopes, "Show the highlight scopes here"},
    {"tree-sitter-highlight-name", "", typed_tree_sitter_highlight_name,
     "Show the highlight name here"},
    {"tree-sitter-subtree", "", typed_tree_sitter_subtree, "Show the subtree of the selection"},
    {"config-problems", "", typed_config_problems, "List configuration problems"},
    {"set", "set-option", typed_set, "Set a setting: :set <name> <value>"},
    {"get", "get-option", typed_get, "Show a setting"},
    {"toggle", "toggle-option", typed_toggle, "Toggle a boolean setting"},
    {"theme", "", typed_theme, "Choose a theme, or show the one in use"},
    {"indent-style", "", typed_indent_style, "Set tabs or a number of spaces"},
    {"line-ending", "", typed_line_ending, "Set lf or crlf line endings"},
    {"bom", "", typed_bom, "Turn the byte order mark on or off"},
    {"encoding", "", typed_encoding, "Show or set the file's encoding"},
    {"set-language", "lang", typed_set_language, "Set the language, or auto to detect"},
    {"cd", "change-current-directory", typed_cd, "Change directory, home if none given"},
    {"nohlsearch", "noh", typed_nohlsearch, "Hide search matches"},
    {"pwd", "show-directory", typed_pwd, "Show the current directory"},
    {"grammar-install", "", typed_grammar_install, "Install a grammar, named or for this file"},
    {"grammar-prompt-dismiss", "", typed_grammar_prompt_dismiss,
     "Stop asking to install missing grammars"},
    {"lsp-log", "", typed_lsp_log, "Show language server logs, or one named"},
    {"lsp-restart", "", typed_lsp_restart, "Restart language servers, or the named one"},
    {"lsp-stop", "", typed_lsp_stop, "Stop language servers, or the named one"},
    {"lsp-workspace-command", "", typed_lsp_workspace_command, "Run a language server command"},
    {"format", "fmt", typed_format, "Format the document"},
    {"sort", "", typed_sort, "Sort selections, or the lines of one"},
    {"rsort", "", typed_rsort, "Sort selections in reverse"},
    {"reflow", "", typed_reflow, "Reflow selections to a width"},
    {"registers", "reg", typed_registers, "Show registers"},
    {"clear-register", "", typed_clear_register, "Clear a register, or all of them"},
    {"yank-join", "", typed_yank_join, "Yank the selections joined"},
    {"clipboard-yank", "", typed_clipboard_yank, "Yank the main selection to the clipboard"},
    {"clipboard-yank-join", "", typed_clipboard_yank_join, "Yank the selections joined, to the clipboard"},
    {"clipboard-paste-after", "", typed_clipboard_paste_after, "Paste the clipboard after"},
    {"clipboard-paste-before", "", typed_clipboard_paste_before, "Paste the clipboard before"},
    {"clipboard-paste-replace", "", typed_clipboard_paste_replace, "Replace selections with the clipboard"},
    {"primary-clipboard-yank", "", typed_primary_clipboard_yank, "Yank the main selection to the primary selection"},
    {"primary-clipboard-yank-join", "", typed_primary_clipboard_yank_join, "Yank joined selections to the primary selection"},
    {"primary-clipboard-paste-after", "", typed_primary_clipboard_paste_after, "Paste the primary selection after"},
    {"primary-clipboard-paste-before", "", typed_primary_clipboard_paste_before, "Paste the primary selection before"},
    {"primary-clipboard-paste-replace", "", typed_primary_clipboard_paste_replace, "Replace selections with the primary selection"},
    {"show-clipboard-provider", "", typed_show_clipboard_provider, "Show how the clipboard is reached"},
    {"character-info", "char", typed_character_info, "Show the character under the cursor"},
    {"read", "r", typed_read, "Insert a file's text at the cursor"},
    {"echo", "", typed_echo, "Show the arguments in the message line"},
    {"noop", "", typed_noop, "Do nothing"},
    {"reset-diff-change", "diffget diffg", typed_reset_diff_change, "Put the change at the cursor back to HEAD"},
    {"messages", "", typed_messages, "Show recent messages"},
    {"log-open", "", typed_log_open, "Open the log file"},
    {"plugin-log", "", typed_plugin_log, "Open the plugin log"},
    {"substitute", "s", typed_substitute, "Replace matches on lines"},
    {"pipe", "", typed_pipe, "Replace selections with command output"},
    {"pipe-to", "", typed_pipe_to, "Pipe selections to a command"},
    {"insert-output", "", typed_insert_output, "Insert command output before selections"},
    {"append-output", "", typed_append_output, "Append command output after selections"},
    {"run-shell-command", "sh", typed_run_shell_command, "Run a command and show its output"},
    {"bind", "", typed_bind, "Bind keys: :bind <mode> <keys> -> <command>"},
    {"unbind", "", typed_unbind, "Unbind keys: :unbind <mode> <keys>"},
    {"explorer-new", "", explorer_typed_new, "Create a file, or a directory with a '/'"},
    {"explorer-new!", "", explorer_typed_new_force, "Create a file or directory without asking"},
    {"explorer-rename", "", explorer_typed_rename, "Rename the entry chosen in the explorer"},
    {"explorer-rename!", "", explorer_typed_rename_force, "Rename the chosen entry without asking"},
    {"explorer-delete", "", explorer_typed_delete, "Delete a file or empty directory"},
    {"explorer-delete!", "", explorer_typed_delete_force, "Delete without asking"},
    {"oil", "", oil_typed, "Open directory in oil"},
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
    return fn == typed_open || fn == typed_open_force || fn == write_document ||
           fn == write_document_force || fn == typed_update || fn == typed_write_quit ||
           fn == typed_write_quit_force || fn == typed_write_buffer_close ||
           fn == typed_write_buffer_close_force || fn == typed_move || fn == typed_read ||
           fn == typed_cd || fn == typed_vsplit || fn == typed_hsplit || fn == oil_typed;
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

    found = command_typed_lookup(ed, name);
    if (found >= 0) return command_run_typed(ed, found, argument);
    if (substitute_is_command(line)) return search_substitute(ed, line);
    found = typed_command_find(name);
    if (found >= 0) {
        TypedCommandFn fn = TYPED_COMMANDS[found].fn;
        bool saves_all = fn == write_all || fn == write_all_force || fn == typed_write_quit_all ||
                         fn == typed_write_quit_all_force;
        bool saves = saves_all || fn == write_document || fn == write_document_force ||
                     fn == typed_update || fn == typed_write_quit || fn == typed_write_quit_force ||
                     fn == typed_write_buffer_close ||
                     fn == typed_write_buffer_close_force;
        CommandContext cc;
        Status st;
        if (saves && language_servers_save_wait(ed, line, saves_all)) return CX_OK;
        cc = command_context(ed);
        st = fn(&cc, argument);
        if (saves) language_servers_save_done(ed, st);
        return st;
    }
    if (name.ptr[0] >= '0' && name.ptr[0] <= '9') {
        CommandContext cc = command_context(ed);
        return typed_goto(&cc, name);
    }
    editor_message(ed, true, "no such command: '%.*s'", (int)name.len, (const char *)name.ptr);
    return CX_ERR_NOT_FOUND;
}
