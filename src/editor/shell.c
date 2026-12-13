#include "editor/shell.h"

#include "core/changeset.h"
#include "core/str.h"
#include "core/text.h"
#include "core/transaction.h"
#include "editor/command.h"
#include "editor/disk_watch.h"
#include "editor/editor.h"
#include "editor/popup.h"

// What the arena of the runs may take up: a record for each selection,
// their output, and what growing it leaves behind.
#define SHELL_ARENA_SIZE GB(1)

// Ends every command still running, with no further call from any, and the
// timer. What they wrote stays until the next run.
static void stop_all(Shell *s) {
    isize i;
    for (i = 0; i < s->run_count; i++) {
        if (s->runs[i].process) process_abandon(s->runs[i].process);
        s->runs[i].process = NULL;
    }
    s->running = 0;
    s->run_count = 0;
    if (s->timer) loop_timer_cancel(s->timer);
    s->timer = NULL;
}

// Stops everything, from a callback, once the message line says why the
// result is not used.
static void drop(Editor *ed) {
    stop_all(&ed->shell);
    editor_wake(ed);
}

// --- The result -----------------------------------------------------------------

// Puts the output where the action says, beside or in place of each
// selection as it was, as one undo step, and selects it.
static Status apply_output(Editor *ed) {
    Shell *s = &ed->shell;
    Document *d = ed->doc;
    Str line_break = text_line_ending_str(d->line_ending), shared = {0};
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, s->range_count);
    Range *ranges = ARENA_ARRAY(ed->scratch, Range, s->range_count);
    Transaction t = {0};
    isize i, shift = 0;

    if (!edits || !ranges) return CX_ERR_OOM;
    if (s->action != SHELL_REPLACE) {
        TRY(text_convert_line_breaks(ed->scratch, strbuf_str(&s->runs[0].out), d->line_ending,
                                     &shared));
    }
    for (i = 0; i < s->range_count; i++) {
        Range r = s->ranges[i];
        isize from = s->action == SHELL_APPEND ? range_to(r) : range_from(r);
        isize to = s->action == SHELL_REPLACE ? range_to(r) : from;
        bool ends_line =
            range_to(r) > range_from(r) && rope_byte_at(d->text, range_to(r) - 1) == '\n';
        Str text = shared;
        if (s->action == SHELL_REPLACE) {
            TRY(text_convert_line_breaks(ed->scratch, strbuf_str(&s->runs[i].out), d->line_ending,
                                         &text));
        }
        if (!ends_line && str_ends_with(text, line_break)) text.len -= line_break.len;
        edits[i] = (TextEdit){from, to, text};
        ranges[i] = range_new(from + shift, from + shift + text.len);
        shift += text.len - (to - from);
    }
    TRY(changeset_from_edits(ed->scratch, d->text.len, edits, s->range_count, &t.changes));
    TRY(selection_from_ranges(ed->scratch, ranges, s->range_count, s->primary, &t.selection));
    TRY(document_apply(d, &t));
    TRY(document_commit(d, ed->now_ms));
    if (ed->mode != MODE_NORMAL && ed->mode != MODE_SELECT) return CX_OK;
    return command_normalize_selection(ed);
}

// Keeps the selections whose command ended with 0.
static Status keep_selections(Editor *ed) {
    Shell *s = &ed->shell;
    Range *kept = ARENA_ARRAY(ed->scratch, Range, s->range_count);
    isize i, count = 0, primary = 0;
    if (!kept) return CX_ERR_OOM;
    for (i = 0; i < s->range_count; i++) {
        if (i == s->primary) primary = count; // it, or the next one kept
        if (s->runs[i].exit_code == 0) kept[count++] = s->ranges[i];
    }
    if (count == 0) {
        editor_message(ed, true, "No selection kept: the command ended with other than 0 for each");
        return CX_OK;
    }
    return editor_select(ed, kept, count, primary < count ? primary : count - 1);
}

// Shows the output: in the message line if it is one line that fits there,
// otherwise in a popup.
static Status show_output(Editor *ed) {
    Str text;
    TRY(text_convert_line_breaks(ed->scratch, strbuf_str(&ed->shell.runs[0].out),
                                 TEXT_LINE_ENDING_LF, &text));
    while (text.len > 0 && text.ptr[text.len - 1] == '\n') text.len--;
    if (text.len == 0) {
        editor_message(ed, false, "Shell command done, with no output");
    } else if (!memchr(text.ptr, '\n', (usize)text.len) && text.len < EDITOR_MESSAGE_MAX &&
               text.len <= ed->width) {
        editor_message(ed, false, "%.*s", (int)text.len, (const char *)text.ptr);
    } else {
        TRY(popup_show(ed, text));
    }
    return CX_OK;
}

// Every command has ended well: the result is used, if the text it was
// worked out from is still there.
static void finish(Editor *ed) {
    Shell *s = &ed->shell;
    ArenaMark mark = arena_mark(ed->scratch);
    Status st = CX_OK;

    stop_all(s);
    switch (s->action) {
    case SHELL_IGNORE: break;
    case SHELL_SHOW: st = show_output(ed); break;
    case SHELL_REPLACE:
    case SHELL_INSERT:
    case SHELL_APPEND:
    case SHELL_KEEP:
        if (ed->buffer->id != s->buffer_id || ed->doc->changes != s->changes) {
            editor_message(ed, true, "Shell command dropped: the text changed while it ran");
        } else {
            st = s->action == SHELL_KEEP ? keep_selections(ed) : apply_output(ed);
        }
        break;
    }
    if (st != CX_OK) editor_message(ed, true, "Shell command: %s", status_name(st));
    arena_rewind(mark);
    editor_wake(ed);
}

// --- What the children do ---------------------------------------------------------

static void on_stdout(void *user, Str bytes) {
    ShellRun *run = user;
    Editor *ed = run->ed;
    Shell *s = &ed->shell;
    if (s->action == SHELL_IGNORE || s->action == SHELL_KEEP) return;
    s->output += bytes.len;
    if (s->output > (isize)SHELL_OUTPUT_MAX) {
        editor_message(ed, true, "Shell command dropped: it wrote more than %d MB",
                       (int)(SHELL_OUTPUT_MAX / MB(1)));
        drop(ed);
    } else if (strbuf_append(&run->out, bytes) != CX_OK) {
        editor_message(ed, true, "Shell command dropped: no memory for its output");
        drop(ed);
    }
}

static void on_stderr(void *user, Str bytes) {
    ShellRun *run = user;
    isize take = SHELL_ERROR_MAX - run->error_len;
    if (take > bytes.len) take = bytes.len;
    memcpy(run->error + run->error_len, bytes.ptr, (usize)take);
    run->error_len += take;
}

static void on_exit(void *user, i64 exit_code, bool killed) {
    ShellRun *run = user;
    Editor *ed = run->ed;
    Shell *s = &ed->shell;
    run->process = NULL;
    run->exit_code = exit_code;
    s->running--;
    if (killed) {
        editor_message(ed, true, "Shell command dropped: it was killed");
        drop(ed);
    } else if (exit_code != 0 && s->action != SHELL_KEEP) {
        // The first line it wrote to its standard error, without blanks.
        Str error = str_trim((Str){run->error, run->error_len});
        const u8 *end = error.len > 0 ? memchr(error.ptr, '\n', (usize)error.len) : NULL;
        if (end) error.len = end - error.ptr;
        error = str_trim(error);
        editor_message(ed, true, "Shell command dropped: it ended with %d%s%.*s", (int)exit_code,
                       error.len > 0 ? ": " : "", (int)error.len, (const char *)error.ptr);
        drop(ed);
    } else if (s->running == 0) {
        finish(ed);
    }
    if (s->running == 0) {
        Status st = vcs_refresh_branch(ed);
        if (st != CX_OK) editor_message(ed, true, "Branch not read: %s", status_name(st));
        if (disk_watch_check_all(ed)) editor_wake(ed);
    }
}

static void on_timeout(void *user) {
    Editor *ed = user;
    editor_message(ed, true, "Shell command dropped: it ran for more than %d seconds",
                   (int)(ed->shell.timeout_ms / 1000));
    drop(ed);
}

// --- Starting and stopping ----------------------------------------------------------

// This is the one place a program is run through a shell, from a string,
// which AGENTS.md otherwise forbids: the line is the user's own, written to
// be read the way their shell reads it. The shell is given it as one
// argument after the setting's words, and on Windows verbatim, so that the
// command interpreter sees the line as it was typed.
Status shell_run(Editor *ed, ShellAction action, Str line) {
    Shell *s = &ed->shell;
    const Selection *sel = &ed->doc->selection;
    bool piped = action == SHELL_REPLACE || action == SHELL_IGNORE || action == SHELL_KEEP;
    Str args[SHELL_WORDS_MAX + 1];
    ProcessOptions o = {0};
    Err err = {0};
    Status st = CX_OK;
    isize i;

    line = str_trim(line);
    if (line.len == 0) return CX_OK;
    if (!ed->loop) {
        editor_message(ed, true, "Shell commands are not available here");
        return CX_OK;
    }
    if (shell_running(ed)) {
        editor_message(ed, true, "A shell command is still running (escape cancels it)");
        return CX_OK;
    }
    if (!s->arena.base) TRY(arena_init(&s->arena, SHELL_ARENA_SIZE));
    arena_reset(&s->arena);
    s->action = action;
    s->buffer_id = ed->buffer->id;
    s->changes = ed->doc->changes;
    s->output = 0;
    s->range_count = action == SHELL_SHOW ? 0 : sel->len;
    s->primary = sel->primary;
    s->ranges = ARENA_ARRAY(&s->arena, Range, sel->len);
    s->runs = arena_push_zero(&s->arena, sizeof(ShellRun) * (usize)(piped ? sel->len : 1),
                              _Alignof(ShellRun));
    if (!s->ranges || !s->runs) return CX_ERR_OOM;
    memcpy(s->ranges, sel->items, sizeof(Range) * (usize)sel->len);

    for (i = 0; i < s->word_count; i++) args[i] = s->words[i];
    args[s->word_count] = line;
    o.args = args;
    o.arg_count = s->word_count + 1;
    o.verbatim = true;
    o.with_input = piped;
    o.on_stdout = on_stdout;
    o.on_stderr = on_stderr;
    o.on_exit = on_exit;
    s->run_count = piped ? sel->len : 1;
    for (i = 0; i < s->run_count && st == CX_OK; i++) {
        ShellRun *run = &s->runs[i];
        run->ed = ed;
        strbuf_init(&run->out, &s->arena);
        o.user = run;
        st = process_spawn(ed->loop, ed->scratch, &o, &run->process, &err);
        if (st != CX_OK) break;
        s->running++;
        if (piped) {
            ArenaMark mark = arena_mark(ed->scratch);
            Str text;
            st = rope_copy_str(ed->scratch, ed->doc->text, range_from(sel->items[i]),
                               range_to(sel->items[i]), &text);
            if (st == CX_OK) st = process_write(run->process, text);
            arena_rewind(mark);
            process_close_input(run->process);
        }
    }
    if (st == CX_OK) {
        st = loop_timer_start(ed->loop, s->timeout_ms, 0, on_timeout, ed, &s->timer, &err);
    }
    if (st != CX_OK) {
        stop_all(s);
        if (!err.msg[0]) return st;
        editor_message(ed, true, "%s", err.msg);
    }
    return CX_OK;
}

bool shell_running(const Editor *ed) {
    return ed->shell.run_count > 0;
}

Status shell_cancel(const CommandContext *cc) {
    if (!shell_running(cc->ed)) return CX_OK;
    stop_all(&cc->ed->shell);
    editor_message(cc->ed, false, "Shell command cancelled");
    return CX_OK;
}

void shell_destroy(Editor *ed) {
    stop_all(&ed->shell);
    arena_destroy(&ed->shell.arena);
}
