#include "editor/global_search.h"

#include <stdio.h>

#include "core/path.h"
#include "core/regex.h"
#include "core/str.h"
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

// The file of a result, from the top of the search, and its line.
static Status place_of_result(Editor *ed, const PickerItem *item, PickerPlace *out) {
    u64 packed = (u64)item->data;
    Str path = {item->text.ptr, (isize)(packed & 0xFFFF)};
    isize line = (isize)(packed >> 32);
    *out = (PickerPlace){0, {0}, line > 0 ? line - 1 : 0};
    if (ed->global_search.root.len == 0) {
        out->path = path;
        return CX_OK;
    }
    return path_join(ed->scratch, ed->global_search.root, path, &out->path);
}

static Status open_result(Editor *ed, const PickerItem *item) {
    isize column = (isize)(((u64)item->data >> 16) & 0xFFFF), line, pos, end;
    PickerPlace place;
    Range where;
    Rope text;

    TRY(place_of_result(ed, item, &place));
    TRY(editor_go_to_file(ed, place.path));
    // The file may have changed since it was searched: as near as can be.
    text = ed->doc->text;
    line = place.line > text.newlines ? text.newlines : place.line;
    pos = rope_line_to_byte(text, line);
    end = text_line_end(text, pos);
    pos += column > 0 ? column - 1 : 0;
    if (pos > end) pos = end;
    // The character there, as a cursor is outside insert mode.
    where = cursor_widen(text, range_point(pos));
    return editor_select(ed, &where, 1, 0);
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

// "(N unsaved buffers not searched)", or nothing when every buffer is
// saved: ripgrep reads the files on disk.
static const char *unsaved_note(const Editor *ed, char *buf, usize cap) {
    isize n = editor_modified_count(ed);
    if (n == 0) return "";
    snprintf(buf, cap, "(%d unsaved buffer%s not searched)", (int)n, n == 1 ? "" : "s");
    return buf;
}

// The search is over, for whatever reason: say so in the picker.
static void finish(Editor *ed, const char *note) {
    char unsaved[64], text[128];
    Status st;
    if (!picker_is_ours(ed)) return;
    snprintf(text, sizeof text, "%s%s%s", note, note[0] ? " " : "",
             unsaved_note(ed, unsaved, sizeof unsaved));
    st = picker_set_note(&ed->picker, str_from_cstr(text));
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
    last_line_feed(&ed->global_search.error, bytes);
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
        const char *why = last_line_text(&g->error);
        if (picker_is_ours(ed)) editor_close_picker(ed);
        editor_message(ed, true, "ripgrep: %s", why[0] ? why : "failed, and did not say why");
    } else if (g->found == 0) {
        char unsaved[64];
        const char *tail = unsaved_note(ed, unsaved, sizeof unsaved);
        if (picker_is_ours(ed)) editor_close_picker(ed);
        editor_message(ed, true, "No matches in any file%s%s", tail[0] ? " " : "", tail);
    } else {
        finish(ed, "");
    }
    editor_wake(ed);
}

// --- Starting and stopping ------------------------------------------------------

// Also says "(stopped)" in the picker that was showing the search, which
// the user may reopen with what had come so far.
void global_search_stop(Editor *ed) {
    GlobalSearch *g = &ed->global_search;
    if (!g->process) return;
    process_abandon(g->process);
    g->process = NULL;
    finish(ed, "(stopped)");
}

Status global_search_parse(Str line, GlobalSearchOptions *out, Str *out_pattern, Err *err) {
    isize at = 0;
    *out = (GlobalSearchOptions){0};
    *out_pattern = (Str){0};
    for (;;) {
        Str word = str_next_word(line, &at);
        if (str_eq(word, S("-F"))) {
            out->literal = true;
        } else if (str_eq(word, S("-g"))) {
            Str glob = str_next_word(line, &at);
            if (glob.len == 0 || out->glob_count == GLOBAL_SEARCH_GLOBS_MAX) {
                *out = (GlobalSearchOptions){0};
                return glob.len == 0
                           ? ERR(err, CX_ERR_INVALID_ARG, "-g needs a glob, as in: -g *.c text")
                           : ERR(err, CX_ERR_INVALID_ARG, "at most %d -g globs",
                                 GLOBAL_SEARCH_GLOBS_MAX);
            }
            out->globs[out->glob_count++] = glob;
        } else {
            isize from = word.len > 0 ? (isize)(word.ptr - line.ptr) : line.len;
            if (str_eq(word, S("--"))) {
                from = at;
                while (from < line.len && (line.ptr[from] == ' ' || line.ptr[from] == '\t')) from++;
            }
            *out_pattern = (Str){line.ptr + from, line.len - from};
            return CX_OK;
        }
    }
}

Status global_search_start(Editor *ed, Str pattern, Str root, const GlobalSearchOptions *options) {
    GlobalSearch *g = &ed->global_search;
    ProcessOptions spawn = {0};
    Str args[24], rg;
    Err err = {0};
    isize n = 0, i;
    Status st;

    global_search_stop(ed);
    if (pattern.len == 0) return CX_OK;
    if (!ed->loop) {
        editor_message(ed, true, "Global search is not available here");
        return CX_OK;
    }
    TRY(editor_probe_health(ed));
    rg = ed->health.path[HEALTH_RG];
    if (rg.len == 0) {
        StrBuf text;
        strbuf_init(&text, ed->scratch);
        TRY(health_missing_text(HEALTH_RG, &text));
        return popup_show_centred(ed, strbuf_str(&text));
    }
    // What `n` goes by afterwards, so that the match can be found again
    // in the file that is opened.
    if (options && options->literal) {
        StrBuf escaped;
        strbuf_init(&escaped, ed->scratch);
        TRY(regex_escape(&escaped, pattern));
        TRY(search_remember(ed, strbuf_str(&escaped)));
    } else {
        TRY(search_remember(ed, pattern));
    }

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
    if (options && options->literal) args[n++] = S("--fixed-strings");
    for (i = 0; options && i < options->glob_count; i++) {
        args[n++] = S("--glob");
        args[n++] = options->globs[i];
    }
    args[n++] = S("--regexp"); // so that a pattern starting with '-' is still a pattern
    args[n++] = pattern;
    args[n++] = S("."); // named, or ripgrep would read its standard input
    spawn.args = args;
    spawn.arg_count = n;
    spawn.cwd = root;
    spawn.on_stdout = on_output;
    spawn.on_stderr = on_error_output;
    spawn.on_exit = on_exit;
    spawn.user = ed;

    TRY(picker_begin(&ed->picker, "Global search", open_result));
    ed->picker.place = place_of_result;
    g->root = (Str){0};
    if (!str_eq(root, S("."))) TRY(str_copy(&ed->picker.arena, root, &g->root));
    g->found = 0;
    g->partial_len = 0;
    g->overlong = false;
    g->error = (LastLine){0};
    st = process_spawn(ed->loop, ed->scratch, &spawn, &g->process, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return CX_OK;
    }
    TRY(picker_set_note(&ed->picker, S("(searching)")));
    return editor_open_picker(ed, NULL);
}
