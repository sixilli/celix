#include "editor/global_search.h"

#include "core/path.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "editor/cursor.h"
#include "editor/editor.h"
#include "editor/search.h"
#include "platform/os.h"

// How much of a matching line is shown.
#define RESULT_TEXT_MAX 300

// --- Choosing a result --------------------------------------------------------

// What an item's number holds: where in its text the path ends, and the
// line and column of the match (both from 1; the column counts bytes).
static i64 pack(isize path_len, isize line, isize column) {
    if (column > 0xFFFF) column = 0xFFFF;
    return (i64)(((u64)line << 32) | ((u64)column << 16) | (u64)path_len);
}

static Status open_result(Editor *ed, const PickerItem *item) {
    u64 packed = (u64)item->data;
    isize path_len = (isize)(packed & 0xFFFF), column = (isize)((packed >> 16) & 0xFFFF);
    isize line = (isize)(packed >> 32), pos, end;
    Str path = {item->text.ptr, path_len};
    Selection cursor;
    Range where;
    Rope text;
    Err err = {0};
    Status st;

    TRY(editor_record_jump(ed));
    st = editor_open(ed, path, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return st;
    }
    // The file may have changed since it was searched: as near as can be.
    text = ed->doc->text;
    if (line < 1) line = 1;
    if (line - 1 > text.newlines) line = text.newlines + 1;
    pos = rope_line_to_byte(text, line - 1);
    end = text_line_end(text, pos);
    pos += column > 0 ? column - 1 : 0;
    if (pos > end) pos = end;
    // The character there, as a cursor is outside insert mode.
    where = cursor_widen(text, range_point(pos));
    TRY(selection_from_ranges(ed->scratch, &where, 1, 0, &cursor));
    return document_set_selection(ed->doc, &cursor);
}

// True while the picker on screen is the one showing this search.
static bool picker_is_ours(const Editor *ed) {
    return ed->mode == MODE_PICKER && ed->picker.accept == open_result;
}

// --- Reading what ripgrep prints ----------------------------------------------

// A whole number at `*at`, which is moved past it and past the `after`
// that must follow. False if that is not what is there.
static bool read_number(Str s, isize *at, u8 after, isize *out) {
    isize value = 0, start = *at;
    while (*at < s.len && s.ptr[*at] >= '0' && s.ptr[*at] <= '9' && value < 100000000) {
        value = value * 10 + (s.ptr[*at] - '0');
        (*at)++;
    }
    if (*at == start || *at >= s.len || s.ptr[*at] != after) return false;
    (*at)++;
    *out = value;
    return true;
}

// One line of output: "path", a NUL, then "line:column:text". Anything
// else (ripgrep's remarks about binary files, say) is passed over.
static Status add_result(Editor *ed, Str line) {
    GlobalSearch *g = &ed->global_search;
    ArenaMark mark = arena_mark(ed->scratch);
    const u8 *nul = line.len > 0 ? memchr(line.ptr, 0, (usize)line.len) : NULL;
    Str path, text;
    StrBuf item;
    isize at, number = 0, column = 0, i;
    Status st;

    if (!nul) return CX_OK;
    path = (Str){line.ptr, nul - line.ptr};
    at = path.len + 1;
    if (!read_number(line, &at, ':', &number) || !read_number(line, &at, ':', &column)) return CX_OK;
    text = (Str){line.ptr + at, line.len - at};
    // The search was given "." to look in, and says so before every path.
    if (path.len > 2 && path.ptr[0] == '.' && path_is_sep(path.ptr[1])) {
        path = (Str){path.ptr + 2, path.len - 2};
    }
    if (path.len == 0 || path.len > 0xFFFF) return CX_OK;
    // The line without its indentation, cut to a length worth showing,
    // not in the middle of a character.
    while (text.len > 0 && (text.ptr[0] == ' ' || text.ptr[0] == '\t')) {
        text = (Str){text.ptr + 1, text.len - 1};
    }
    while (text.len > 0 && (text.ptr[text.len - 1] == '\r' || text.ptr[text.len - 1] == ' ')) {
        text.len--;
    }
    if (text.len > RESULT_TEXT_MAX) {
        text.len = RESULT_TEXT_MAX;
        while (text.len > 0 && (text.ptr[text.len] & 0xC0) == 0x80) text.len--;
    }

    strbuf_init(&item, ed->scratch);
    st = strbuf_appendf(&item, "%.*s:%d: ", (int)path.len, (const char *)path.ptr, (int)number);
    // Tabs and other control characters have no place in a one-line list.
    for (i = 0; st == CX_OK && i < text.len; i++) {
        u8 c = text.ptr[i] < ' ' ? ' ' : text.ptr[i];
        st = strbuf_append(&item, (Str){&c, 1});
    }
    if (st == CX_OK) st = picker_add(&ed->picker, strbuf_str(&item), pack(path.len, number, column));
    if (st == CX_OK) g->found++;
    arena_rewind(mark);
    return st;
}

// The search is over, for whatever reason: say so in the picker.
static void finish(Editor *ed, const char *note) {
    Status st;
    if (!picker_is_ours(ed)) return;
    st = picker_set_note(&ed->picker, (Str){(const u8 *)note, (isize)strlen(note)});
    // Out of memory for a note: it is left as it was.
    (void)st;
}

static void on_output(void *user, Str bytes) {
    Editor *ed = user;
    GlobalSearch *g = &ed->global_search;
    Status st = CX_OK;
    isize at = 0;

    // The picker has gone, or is showing something else: nobody is waiting.
    if (!picker_is_ours(ed)) {
        global_search_stop(ed);
        return;
    }
    while (at < bytes.len && st == CX_OK && g->found < GLOBAL_SEARCH_MAX_RESULTS) {
        const u8 *newline = memchr(bytes.ptr + at, '\n', (usize)(bytes.len - at));
        isize end = newline ? newline - bytes.ptr : bytes.len;
        isize take = end - at;
        if (g->partial_len + take > GLOBAL_SEARCH_LINE_MAX) g->overlong = true;
        if (!g->overlong) {
            memcpy(g->partial + g->partial_len, bytes.ptr + at, (usize)take);
            g->partial_len += take;
        }
        if (!newline) break; // the rest of the line is still to come
        if (!g->overlong) st = add_result(ed, (Str){g->partial, g->partial_len});
        g->partial_len = 0;
        g->overlong = false;
        at = end + 1;
    }
    if (st != CX_OK) {
        editor_message(ed, true, "Global search stopped: %s", status_name(st));
        global_search_stop(ed);
        finish(ed, "(stopped)");
    } else if (g->found >= GLOBAL_SEARCH_MAX_RESULTS) {
        global_search_stop(ed);
        finish(ed, "(there are more)");
    }
    editor_wake(ed);
}

// Keeps the last line of what ripgrep says is wrong. It leads up to the
// point: "regex parse error:", the pattern, a marker, and only then
// "error: unclosed group".
static void on_error_output(void *user, Str bytes) {
    Editor *ed = user;
    GlobalSearch *g = &ed->global_search;
    isize i;
    for (i = 0; i < bytes.len; i++) {
        u8 c = bytes.ptr[i];
        if (c == '\n') {
            g->error_ended = true;
            continue;
        }
        if (c < ' ') continue;
        if (g->error_ended) { // the first character of a further line
            g->error_len = 0;
            g->error_ended = false;
        }
        if (g->error_len < (isize)sizeof g->error - 1) g->error[g->error_len++] = c;
    }
}

static void on_exit(void *user, i64 exit_code, bool killed) {
    Editor *ed = user;
    GlobalSearch *g = &ed->global_search;
    g->process = NULL;
    // ripgrep ends with 0 if it found something, 1 if it found nothing,
    // and 2 if something went wrong, which it has then explained.
    if (killed) {
        finish(ed, "(stopped)");
    } else if (exit_code != 0 && exit_code != 1 && g->found == 0) {
        g->error[g->error_len] = 0;
        if (picker_is_ours(ed)) editor_close_picker(ed);
        editor_message(ed, true, "ripgrep: %s",
                       g->error_len > 0 ? (const char *)g->error : "failed, and did not say why");
    } else if (g->found == 0) {
        if (picker_is_ours(ed)) editor_close_picker(ed);
        editor_message(ed, true, "No matches in any file");
    } else {
        finish(ed, "");
    }
    editor_wake(ed);
}

// --- Starting and stopping ------------------------------------------------------

void global_search_stop(Editor *ed) {
    GlobalSearch *g = &ed->global_search;
    if (!g->process) return;
    process_abandon(g->process);
    g->process = NULL;
}

Status global_search_start(Editor *ed, Str pattern, Str root) {
    GlobalSearch *g = &ed->global_search;
    ProcessOptions options = {0};
    Str args[14], rg;
    Err err = {0};
    isize n = 0;
    Status st;

    global_search_stop(ed);
    if (pattern.len == 0) return CX_OK;
    if (!ed->loop) {
        editor_message(ed, true, "Global search is not available here");
        return CX_OK;
    }
    if (os_find_program(ed->scratch, S("rg" CX_EXE_SUFFIX), &rg) != CX_OK) {
        editor_message(ed, true, "Global search needs ripgrep (rg), which is not installed");
        return CX_OK;
    }
    // What `n` goes by afterwards, so that the match can be found again
    // in the file that is opened.
    TRY(search_remember(ed, pattern));

    args[n++] = rg;
    args[n++] = S("--null"); // a NUL after the path: it may hold a colon itself
    args[n++] = S("--line-number");
    args[n++] = S("--column");
    args[n++] = S("--no-heading");
    args[n++] = S("--color=never");
    args[n++] = S("--smart-case");
    // The editor's own patterns are PCRE2's. ripgrep's usual engine reads
    // nearly all of them the same way, and is faster; with this it turns
    // to PCRE2, if it was built with it, for a pattern the usual one
    // cannot read (look-around, back-references).
    args[n++] = S("--engine=auto");
    args[n++] = S("--max-columns=1000"); // lines longer than this are not worth showing
    args[n++] = S("--regexp"); // so that a pattern starting with '-' is still a pattern
    args[n++] = pattern;
    args[n++] = S("."); // named, or ripgrep would read its standard input
    options.args = args;
    options.arg_count = n;
    options.cwd = root;
    options.on_stdout = on_output;
    options.on_stderr = on_error_output;
    options.on_exit = on_exit;
    options.user = ed;

    TRY(picker_begin(&ed->picker, "Global search", open_result));
    g->found = 0;
    g->partial_len = 0;
    g->overlong = false;
    g->error_len = 0;
    g->error_ended = false;
    st = process_spawn(ed->loop, ed->scratch, &options, &g->process, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return CX_OK;
    }
    TRY(picker_set_note(&ed->picker, S("(searching)")));
    return editor_open_picker(ed, NULL);
}
