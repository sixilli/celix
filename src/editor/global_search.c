#include "editor/global_search.h"

#include <stdio.h>

#include "core/path.h"
#include "core/regex.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/utf8.h"
#include "editor/cursor.h"
#include "editor/editor.h"
#include "editor/search.h"
#include "editor/workspace.h"
#include "platform/loop.h"
#include "platform/os.h"

// How much of a matching line is shown.
#define RESULT_TEXT_MAX 300
// Debounce delay before spawning ripgrep while typing in live global search.
#define GLOBAL_SEARCH_DELAY_MS 30

// --- Choosing a result --------------------------------------------------------

// What an item's number holds: where in its text the path ends, and the
// line and column of the match (both from 1; the column counts bytes).
static i64 pack(isize path_len, isize line, isize column) {
    if (column > 0xFFFF) column = 0xFFFF;
    return (i64)(((u64)line << 32) | ((u64)column << 16) | (u64)path_len);
}

// The file of a result, from the top of the search, and its line and column.
static Status place_of_result(Editor *ed, const PickerItem *item, PickerPlace *out) {
    u64 packed = (u64)item->data;
    Str path = {item->text.ptr, (isize)(packed & 0xFFFF)}, joined;
    isize column = (isize)((packed >> 16) & 0xFFFF);
    isize line = (isize)(packed >> 32);
    *out = (PickerPlace){0, {0}, -1, 0};
    if (ed->global_search.root.len == 0) {
        joined = path;
    } else {
        TRY(path_join(ed->scratch, ed->global_search.root, path, &joined));
    }
    *out = (PickerPlace){0, joined, line > 0 ? line - 1 : 0, column > 0 ? column - 1 : 0};
    return CX_OK;
}

// Remembers `pattern` as the editor's search pattern so `n` and `N` find it
// in the opened file.
static Status remember_pattern(Editor *ed, Str pattern, bool literal) {
    if (literal) {
        ArenaMark mark = arena_mark(ed->scratch);
        StrBuf escaped;
        Status st;
        strbuf_init(&escaped, ed->scratch);
        st = regex_escape(&escaped, pattern);
        if (st == CX_OK) st = search_remember(ed, strbuf_str(&escaped));
        arena_rewind(mark);
        return st;
    }
    return search_remember(ed, pattern);
}

static Status open_result(Editor *ed, const PickerItem *item) {
    isize line, pos, end;
    PickerPlace place;
    Range where;
    Rope text;

    if (ed->global_search.live) {
        GlobalSearchOptions options;
        Str pattern;
        if (global_search_parse(line_edit_text(&ed->picker.query), &options, &pattern, NULL) ==
                CX_OK &&
            pattern.len > 0) {
            // Best effort: remembering the pattern for `n`/`N` must not stop
            // opening the chosen result.
            Status ignored = remember_pattern(ed, pattern, options.literal);
            (void)ignored;
        }
    }
    TRY(place_of_result(ed, item, &place));
    TRY(editor_go_to_file(ed, place.path));
    // The file may have changed since it was searched: as near as can be.
    text = ed->doc->text;
    line = place.line > text.newlines ? text.newlines : place.line;
    pos = rope_line_to_byte(text, line);
    end = text_line_end(text, pos);
    pos = text_cluster_start(text, pos + place.column < end ? pos + place.column : end);
    // The character there, as a cursor is outside insert mode.
    where = cursor_widen(text, range_point(pos));
    return editor_select(ed, &where, 1, 0);
}

static void clear_preview_search(Editor *ed) {
    GlobalSearch *g = &ed->global_search;
    if (ed->picker.search == &g->regex) ed->picker.search = NULL;
    regex_destroy(&g->regex);
}

// Compiles `pattern` for highlighting matches in the preview pane, using the
// same smart-case and literal rules that ripgrep runs with. A pattern that
// cannot be compiled leaves the preview unhighlighted without failing.
static void set_preview_search(Editor *ed, Str pattern, bool literal) {
    GlobalSearch *g = &ed->global_search;
    ArenaMark mark;
    Str source = pattern;
    Status st = CX_OK;

    clear_preview_search(ed);
    if (pattern.len == 0) return;
    mark = arena_mark(ed->scratch);
    if (literal) {
        StrBuf escaped;
        strbuf_init(&escaped, ed->scratch);
        st = regex_escape(&escaped, pattern);
        source = strbuf_str(&escaped);
    }
    if (st == CX_OK) st = regex_compile(source, REGEX_SMART_CASE, &g->regex, NULL);
    arena_rewind(mark);
    if (st == CX_OK && g->regex.code) ed->picker.search = &g->regex;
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
    char unsaved[64], text[256];
    const char *tail;
    Status st;
    if (!picker_is_ours(ed)) return;
    tail = unsaved_note(ed, unsaved, sizeof unsaved);
    snprintf(text, sizeof text, "%s%s%s", note, note[0] && tail[0] ? " " : "", tail);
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
    if (g->live) {
        if (killed) {
            finish(ed, "(stopped)");
        } else if (exit_code != 0 && exit_code != 1 && g->found == 0) {
            const char *why = last_line_text(&g->error);
            finish(ed, why[0] ? why : "(pattern error)");
        } else if (g->found == 0) {
            finish(ed, "(no matches)");
        } else {
            finish(ed, "");
        }
        editor_wake(ed);
        return;
    }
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

static Status store_root(GlobalSearch *g, Str root) {
    if (!g->arena.base) TRY(arena_init(&g->arena, KB(64)));
    arena_reset(&g->arena);
    g->root = (Str){0};
    if (!str_eq(root, S("."))) TRY(str_copy(&g->arena, root, &g->root));
    return CX_OK;
}

static Status spawn_rg(Editor *ed, Str pattern, const GlobalSearchOptions *options, Err *err) {
    GlobalSearch *g = &ed->global_search;
    ArenaMark mark = arena_mark(ed->scratch);
    ProcessOptions spawn = {0};
    Str args[24];
    isize n = 0, i;
    Status st;

    args[n++] = ed->health.path[HEALTH_RG];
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
    spawn.cwd = g->root.len > 0 ? g->root : S(".");
    spawn.on_stdout = on_output;
    spawn.on_stderr = on_error_output;
    spawn.on_exit = on_exit;
    spawn.user = ed;

    g->found = 0;
    g->partial_len = 0;
    g->overlong = false;
    g->error = (LastLine){0};
    st = process_spawn(ed->loop, ed->scratch, &spawn, &g->process, err);
    arena_rewind(mark);
    return st;
}

// Also says "(stopped)" in the picker that was showing the search, which
// the user may reopen with what had come so far.
void global_search_stop(Editor *ed) {
    GlobalSearch *g = &ed->global_search;
    if (g->timer) {
        loop_timer_cancel(g->timer);
        g->timer = NULL;
    }
    if (!g->process) return;
    process_abandon(g->process);
    g->process = NULL;
    finish(ed, "(stopped)");
}

void global_search_destroy(Editor *ed) {
    GlobalSearch *g = &ed->global_search;
    global_search_stop(ed);
    clear_preview_search(ed);
    if (g->arena.base) arena_destroy(&g->arena);
    *g = (GlobalSearch){0};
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

static void run_live_query(Editor *ed) {
    GlobalSearch *g = &ed->global_search;
    GlobalSearchOptions options;
    Str query = line_edit_text(&ed->picker.query), pattern;
    Err err = {0};
    Status st;

    if (g->process) {
        process_abandon(g->process);
        g->process = NULL;
    }
    picker_clear_items(&ed->picker);
    if (global_search_parse(query, &options, &pattern, &err) != CX_OK) {
        clear_preview_search(ed);
        picker_set_external_needle(&ed->picker, (Str){0});
        finish(ed, err.msg);
        editor_wake(ed);
        return;
    }
    if (pattern.len == 0) {
        clear_preview_search(ed);
        picker_set_external_needle(&ed->picker, (Str){0});
        finish(ed, "");
        editor_wake(ed);
        return;
    }
    picker_set_external_needle(&ed->picker, pattern);
    set_preview_search(ed, pattern, options.literal);
    st = spawn_rg(ed, pattern, &options, &err);
    if (st != CX_OK) {
        finish(ed, err.msg[0] ? err.msg : status_name(st));
    } else {
        // Out of memory for a note: the search still runs.
        Status ignored = picker_set_note(&ed->picker, S("(searching)"));
        (void)ignored;
    }
    editor_wake(ed);
}

static void on_search_timer(void *user) {
    Editor *ed = user;
    GlobalSearch *g = &ed->global_search;
    if (g->timer) {
        loop_timer_cancel(g->timer);
        g->timer = NULL;
    }
    if (!picker_is_ours(ed) || !g->live) return;
    run_live_query(ed);
}

Status global_search_open(Editor *ed, bool here) {
    GlobalSearch *g = &ed->global_search;
    ArenaMark mark;
    Str root = S(".");
    Status st;

    global_search_stop(ed);
    if (!ed->loop) {
        editor_message(ed, true, "Global search is not available here");
        return CX_OK;
    }
    TRY(editor_probe_health(ed));
    mark = arena_mark(ed->scratch);
    if (ed->health.path[HEALTH_RG].len == 0) {
        StrBuf text;
        strbuf_init(&text, ed->scratch);
        st = health_missing_text(HEALTH_RG, &text);
        if (st == CX_OK) st = popup_show_centred(ed, strbuf_str(&text));
        arena_rewind(mark);
        return st;
    }
    if (!here) {
        Str cwd;
        st = os_cwd(ed->scratch, &cwd);
        if (st == CX_OK) st = workspace_root(ed->scratch, ed->scratch, cwd, &root);
        if (st != CX_OK) {
            arena_rewind(mark);
            return st;
        }
        if (str_eq(root, cwd)) root = S(".");
    }
    st = store_root(g, root);
    arena_rewind(mark);
    TRY(st);

    TRY(picker_begin(&ed->picker, here ? "Search directory" : "Global search", open_result));
    clear_preview_search(ed);
    ed->picker.place = place_of_result;
    ed->picker.external_query = true;
    g->live = true;
    g->queried = true;
    g->queried_len = 0;
    g->found = 0;
    g->partial_len = 0;
    g->overlong = false;
    g->error = (LastLine){0};
    TRY(editor_open_picker(ed, NULL));
    finish(ed, "");
    return CX_OK;
}

void global_search_follow(Editor *ed) {
    GlobalSearch *g = &ed->global_search;
    GlobalSearchOptions options;
    Str query, pattern;
    Err err = {0};
    isize copy_len;

    if (!g->live) return;
    if (!picker_is_ours(ed)) {
        global_search_stop(ed);
        return;
    }
    query = line_edit_text(&ed->picker.query);
    if (g->queried && str_eq(query, (Str){g->queried_buf, g->queried_len})) return;
    copy_len = query.len < (isize)sizeof g->queried_buf ? query.len : (isize)sizeof g->queried_buf;
    if (copy_len > 0) memcpy(g->queried_buf, query.ptr, (usize)copy_len);
    g->queried_len = copy_len;
    g->queried = true;

    if (g->process) {
        process_abandon(g->process);
        g->process = NULL;
    }
    if (g->timer) {
        loop_timer_cancel(g->timer);
        g->timer = NULL;
    }
    if (global_search_parse(query, &options, &pattern, &err) != CX_OK) {
        picker_clear_items(&ed->picker);
        clear_preview_search(ed);
        picker_set_external_needle(&ed->picker, (Str){0});
        finish(ed, err.msg);
        return;
    }
    if (pattern.len == 0) {
        picker_clear_items(&ed->picker);
        clear_preview_search(ed);
        picker_set_external_needle(&ed->picker, (Str){0});
        finish(ed, "");
        return;
    }
    picker_set_external_needle(&ed->picker, pattern);
    {
        // Out of memory for a note: the search still runs.
        Status ignored = picker_set_note(&ed->picker, S("(searching)"));
        (void)ignored;
    }
    if (ed->loop &&
        loop_timer_start(ed->loop, GLOBAL_SEARCH_DELAY_MS, 0, on_search_timer, ed, &g->timer,
                         NULL) == CX_OK) {
        return;
    }
    run_live_query(ed);
}

bool global_search_use_last_pattern(Editor *ed) {
    GlobalSearch *g = &ed->global_search;
    GlobalSearchOptions options;
    Str query, pattern, saved, part, first_word, last_word = {0};
    ArenaMark mark;
    StrBuf prepared;
    isize at = 0, word_at = 0, copy_len;

    if (!g->live || !picker_is_ours(ed)) return false;
    query = line_edit_text(&ed->picker.query);
    if (global_search_parse(query, &options, &pattern, NULL) != CX_OK || pattern.len > 0) {
        return false;
    }
    saved = search_last_pattern(ed);
    mark = arena_mark(ed->scratch);
    strbuf_init(&prepared, ed->scratch);
    while (at < saved.len) {
        Utf8Decoded d = utf8_decode(saved, at);
        if (d.codepoint == '\n' || d.codepoint == '\r') break;
        if (d.codepoint == '\t' && !options.literal) {
            if (strbuf_append(&prepared, S("\\t")) != CX_OK) break;
        } else if (d.codepoint == ' ' && prepared.len == 0 && !options.literal) {
            if (strbuf_append(&prepared, S("\\ ")) != CX_OK) break;
        } else if (d.valid && d.codepoint >= ' ') {
            if (strbuf_append(&prepared, (Str){saved.ptr + at, d.len}) != CX_OK) break;
        }
        at += d.len;
    }
    if (prepared.len == 0) {
        arena_rewind(mark);
        finish(ed, "(nothing searched for yet)");
        return true;
    }
    if (str_trim(query).len == 0) {
        line_edit_clear(&ed->picker.query);
        query = (Str){0};
    } else {
        line_edit_move(&ed->picker.query, LINE_EDIT_END);
        if (query.ptr[query.len - 1] != ' ' && query.ptr[query.len - 1] != '\t') {
            editor_input_insert(ed, S(" "));
        }
    }
    while (word_at < query.len) {
        Str w = str_next_word(query, &word_at);
        if (w.len > 0) last_word = w;
    }
    part = strbuf_str(&prepared);
    word_at = 0;
    first_word = str_next_word(part, &word_at);
    if (!str_eq(last_word, S("--")) && str_has_word(S("-F -g --"), first_word)) {
        editor_input_insert(ed, S("-- "));
    }
    editor_input_insert(ed, part);
    arena_rewind(mark);

    if (g->timer) {
        loop_timer_cancel(g->timer);
        g->timer = NULL;
    }
    query = line_edit_text(&ed->picker.query);
    copy_len = query.len < (isize)sizeof g->queried_buf ? query.len : (isize)sizeof g->queried_buf;
    if (copy_len > 0) memcpy(g->queried_buf, query.ptr, (usize)copy_len);
    g->queried_len = copy_len;
    g->queried = true;
    run_live_query(ed);
    return true;
}

Status global_search_start(Editor *ed, Str pattern, Str root, const GlobalSearchOptions *options) {
    GlobalSearch *g = &ed->global_search;
    Err err = {0};
    Status st;

    global_search_stop(ed);
    if (pattern.len == 0) return CX_OK;
    if (!ed->loop) {
        editor_message(ed, true, "Global search is not available here");
        return CX_OK;
    }
    TRY(editor_probe_health(ed));
    if (ed->health.path[HEALTH_RG].len == 0) {
        StrBuf text;
        strbuf_init(&text, ed->scratch);
        TRY(health_missing_text(HEALTH_RG, &text));
        return popup_show_centred(ed, strbuf_str(&text));
    }
    // What `n` goes by afterwards, so that the match can be found again
    // in the file that is opened.
    TRY(remember_pattern(ed, pattern, options && options->literal));
    TRY(store_root(g, root));
    g->live = false;
    g->queried = false;
    g->queried_len = 0;

    TRY(picker_begin(&ed->picker, "Global search", open_result));
    ed->picker.place = place_of_result;
    ed->picker.used_default_query = true;
    set_preview_search(ed, pattern, options && options->literal);
    st = spawn_rg(ed, pattern, options, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return CX_OK;
    }
    TRY(picker_set_note(&ed->picker, S("(searching)")));
    return editor_open_picker(ed, NULL);
}
