#include "editor/search.h"

#include "core/array.h"
#include "core/changeset.h"
#include "core/num.h"
#include "core/regex.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/substitute.h"
#include "core/text.h"
#include "core/utf8.h"
#include "editor/cursor.h"
#include "platform/job.h"

typedef ARRAY_OF(Range) RangeList;

// Compiles `pattern` as the `search-smart-case` setting says: with it, one
// without capital letters matches any case; without, case always counts. A
// faulty pattern is not a failure of the command: `*out_ok` is false and, if
// `report`, the message line says what is wrong with it.
static Status compile(Editor *ed, Str pattern, bool report, Regex *out, bool *out_ok) {
    Err err = {0};
    Status st = regex_compile(pattern, ed->search_smart_case ? REGEX_SMART_CASE : 0, out, &err);
    *out_ok = st == CX_OK;
    if (st != CX_ERR_INVALID_ARG) return st;
    if (report) editor_message(ed, true, "Invalid pattern: %s", err.msg);
    return CX_OK;
}

// A search that was abandoned is something to tell the user, not a failure.
static Status settle_search(Editor *ed, Status st, bool report) {
    if (st != CX_ERR_BUSY) return st;
    if (report) editor_message(ed, true, "Gave up: the pattern takes too long on this text");
    return CX_OK;
}

// With `at_end` the search was one that stops at the end of the text.
static void say_no_match(Editor *ed, Str pattern, bool at_end) {
    if (at_end) {
        editor_message(ed, true, "No more matches");
    } else {
        ArenaMark mark = arena_mark(ed->scratch);
        Str shown;
        if (search_plain_pattern(ed->scratch, pattern, '|', &shown) != CX_OK || shown.len == 0) {
            shown = pattern;
        }
        editor_message(ed, true, "No match for '%.*s'", (int)shown.len, (const char *)shown.ptr);
        arena_rewind(mark);
    }
}

// ---------------------------------------------------------------------------
// Next and previous match
// ---------------------------------------------------------------------------

// The match to move to from `start`: forward, the first that begins at or
// after it; backward, the last that ends at or before it. Failing that, if
// `wrap`, the search goes round the end of the text and `*out_wrapped` is set.
// Forward, no match begins between `start` and `first`, going round the end
// if `first` is before `start`; callers that know of none pass `start`.
static Status find_from(RegexScan *scan, isize start, isize first, bool forward, bool wrap,
                        bool *out_found, Range *out, bool *out_wrapped) {
    bool found = false, before = false, after = false;
    isize from = 0, to = 0, at = 0, len = scan->text.len;
    Range last_before = {0}, last_after = {0};

    *out_found = false;
    *out_wrapped = false;
    *out = range_point(0);
    if (forward) {
        if (first >= start) TRY(regex_scan_find(scan, 0, len, first, &found, &from, &to));
        if (!found && wrap && (first < start || start > 0)) {
            TRY(regex_scan_find(scan, 0, len, first < start ? first : 0, &found, &from, &to));
            *out_wrapped = found;
        }
        *out_found = found;
        *out = range_new(from, to);
        return CX_OK;
    }
    // Patterns only run forwards, so going backward means walking the
    // matches from the top: as far as `start`, or to the very end if there
    // is nothing before `start` and the search has to go round.
    for (;;) {
        TRY(regex_scan_find(scan, 0, len, at, &found, &from, &to));
        if (!found) break;
        if (to <= start) {
            last_before = range_new(from, to);
            before = true;
        } else if (before) {
            break;
        } else {
            last_after = range_new(from, to);
            after = true;
        }
        at = to;
    }
    *out_found = before || (after && wrap);
    *out_wrapped = !before && after && wrap;
    *out = before ? last_before : last_after;
    return CX_OK;
}

// Moves the selection to `match`. With `extend` the match joins the
// selection as its new primary range; otherwise it replaces the primary.
// With `record`, where it moved from becomes a jump.
static Status select_match(Editor *ed, Range match, bool extend, bool record) {
    const Selection *sel = &ed->doc->selection;
    Range *ranges;
    isize count = sel->len, at = sel->primary;

    if (record) TRY(editor_record_jump(ed));
    ranges = ARENA_ARRAY(ed->scratch, Range, sel->len + 1);
    if (!ranges) return CX_ERR_OOM;
    memcpy(ranges, sel->items, (usize)sel->len * sizeof ranges[0]);
    if (extend) at = count++;
    ranges[at] = match;
    return editor_select(ed, ranges, count, at);
}

// Moves the selection one match on, as select_match does. `first`, forward
// only, is find_from's, or -1 if nothing is known.
static Status step(Editor *ed, RegexScan *scan, bool forward, bool extend, bool record,
                   isize first, bool *out_found, bool *out_wrapped) {
    Range primary = selection_primary(&ed->doc->selection);
    isize start = forward ? range_to(primary) : range_from(primary);
    Range match;

    ASSERT(forward || first < 0);
    TRY(find_from(scan, start, first < 0 ? start : first, forward, ed->search_wrap_around,
                  out_found, &match, out_wrapped));
    if (!*out_found) return CX_OK;
    return select_match(ed, match, extend, record);
}

// The last pattern searched for is the contents of this register, so that
// it can be pasted, and set by yanking into it.
#define SEARCH_REGISTER '/'
// Longer than any pattern typed, shorter than a selection made by accident.
#define SEARCH_PATTERN_MAX KB(64)

Str search_last_pattern(const Editor *ed) {
    return registers_first(&ed->registers, SEARCH_REGISTER);
}

Status search_plain_pattern(Arena *a, Str pattern, u8 alt_sep, Str *out) {
    StrBuf plain;
    isize at = 0;

    *out = (Str){0};
    strbuf_init(&plain, a);
    while (at < pattern.len) {
        u8 c = pattern.ptr[at];
        if (c == '\n' || c == '\r') break;
        if (c == '\\') {
            u8 next;
            if (at + 1 >= pattern.len) break;
            next = pattern.ptr[at + 1];
            if (next == 'n' || next == 'r') break;
            if (next == 'b' || next == 'B' || next == 'A' || next == 'z' || next == 'Z' ||
                next == 'G') {
                at += 2;
                continue;
            }
            if (next == 't') {
                TRY(strbuf_append_byte(&plain, ' '));
                at += 2;
                continue;
            }
            at++;
            {
                Utf8Decoded d = utf8_decode(pattern, at);
                if (d.valid && d.codepoint >= ' ') {
                    TRY(strbuf_append(&plain, (Str){pattern.ptr + at, d.len}));
                }
                at += d.len;
            }
            continue;
        }
        if (c == '|') {
            if (alt_sep == 0) break;
            TRY(strbuf_append_byte(&plain, alt_sep));
            at++;
            continue;
        }
        if (c == '\t') {
            TRY(strbuf_append_byte(&plain, ' '));
            at++;
            continue;
        }
        {
            Utf8Decoded d = utf8_decode(pattern, at);
            if (d.valid && d.codepoint >= ' ') {
                TRY(strbuf_append(&plain, (Str){pattern.ptr + at, d.len}));
            }
            at += d.len;
        }
    }
    *out = strbuf_str(&plain);
    return CX_OK;
}

Status search_remember(Editor *ed, Str pattern) {
    ed->search_hidden = false;
    return registers_set(&ed->registers, SEARCH_REGISTER, &pattern, 1);
}

Status search_next(Editor *ed, bool forward, bool extend, isize count) {
    Str pattern = search_last_pattern(ed);
    Regex re = {0};
    RegexScan scan;
    bool ok = false, found = true, moved = false, wrapped = false, any_wrapped = false;
    Status st = CX_OK;
    isize i;

    if (pattern.len == 0) {
        editor_message(ed, true, "Nothing has been searched for yet");
        return CX_OK;
    }
    ed->search_hidden = false;
    TRY(compile(ed, pattern, true, &re, &ok));
    if (!ok) return CX_OK;
    regex_scan_init(&scan, &re, ed->scratch, ed->doc->text, REGEX_SCAN_WINDOW);
    for (i = 0; st == CX_OK && found && i < count; i++) {
        st = step(ed, &scan, forward, extend, true, -1, &found, &wrapped);
        if (found) moved = true;
        any_wrapped = any_wrapped || wrapped;
    }
    regex_destroy(&re);
    if (st == CX_OK && moved && ed->search_center) editor_center_view(ed);
    if (st == CX_OK && !found) say_no_match(ed, pattern, !ed->search_wrap_around);
    if (st == CX_OK && found && any_wrapped) editor_message(ed, false, "Wrapped around the document");
    return settle_search(ed, st, true);
}

// ---------------------------------------------------------------------------
// The search pattern from the selection
// ---------------------------------------------------------------------------

static bool is_word_at(Rope text, isize at) {
    return at >= 0 && at < text.len &&
           text_char_class(text_codepoint_at(text, at).codepoint) == CHAR_WORD;
}

// True if exactly one side of `at` is a word character: the place "\b"
// matches.
static bool is_word_boundary(Rope text, isize at) {
    bool word_before = at > 0 && is_word_at(text, text_prev_codepoint(text, at));
    return word_before != is_word_at(text, at);
}

Status search_use_selection(Editor *ed, bool whole_words) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    StrBuf pattern, shown;
    isize i;

    strbuf_init(&pattern, ed->scratch);
    strbuf_init(&shown, ed->scratch);
    for (i = 0; i < sel->len; i++) {
        isize from = range_from(sel->items[i]), to = range_to(sel->items[i]);
        Str chosen;
        if (from == to) continue;
        TRY(rope_copy_str(ed->scratch, text, from, to, &chosen));
        if (pattern.len > 0) {
            TRY(strbuf_append_byte(&pattern, '|'));
            TRY(strbuf_append_byte(&shown, '|'));
        }
        if (whole_words && is_word_boundary(text, from)) TRY(strbuf_append(&pattern, S("\\b")));
        TRY(regex_escape(&pattern, chosen));
        if (whole_words && is_word_boundary(text, to)) TRY(strbuf_append(&pattern, S("\\b")));
        TRY(strbuf_append(&shown, chosen));
    }
    if (pattern.len == 0) return CX_OK;
    if (pattern.len > (isize)SEARCH_PATTERN_MAX) {
        editor_message(ed, true, "The selection is too long to search for");
        return CX_OK;
    }
    TRY(search_remember(ed, strbuf_str(&pattern)));
    editor_message(ed, false, "Searching for '%.*s'", (int)shown.len, (const char *)shown.ptr);
    return CX_OK;
}

// ---------------------------------------------------------------------------
// The matches on screen
// ---------------------------------------------------------------------------

Status search_shown_pattern(Editor *ed, Regex **out) {
    SearchShown *s = &ed->search_shown;
    Str pattern = search_last_pattern(ed);
    bool ok = false;

    *out = NULL;
    if (!ed->search_highlight || ed->search_hidden) return CX_OK;
    if (pattern.len == 0 || pattern.len > (isize)SEARCH_PATTERN_MAX) return CX_OK;
    if (!s->compiled || !str_eq(pattern, s->source)) {
        regex_destroy(&s->regex);
        s->compiled = false;
        s->source = (Str){0};
        if (!s->arena.base) TRY(arena_init(&s->arena, SEARCH_PATTERN_MAX));
        arena_reset(&s->arena);
        TRY(str_copy(&s->arena, pattern, &s->source));
        TRY(compile(ed, pattern, false, &s->regex, &ok));
        s->compiled = true;
    }
    *out = s->regex.code ? &s->regex : NULL;
    return CX_OK;
}

void search_shown_destroy(Editor *ed) {
    regex_destroy(&ed->search_shown.regex);
    arena_destroy(&ed->search_shown.arena);
    ed->search_shown = (SearchShown){0};
}

// ---------------------------------------------------------------------------
// Reshaping the selection by pattern
// ---------------------------------------------------------------------------

// Applies `kind` to one range, appending what becomes of it to `out`. The
// pattern sees the range's text on its own: `^` and `$` match at its ends.
static Status reshape_range(Editor *ed, RegexScan *scan, PromptKind kind, Range r,
                            RangeList *out) {
    isize lo = range_from(r), hi = range_to(r), at = lo, piece = lo, from = 0, to = 0;
    bool found = false;

    if (kind == PROMPT_KEEP || kind == PROMPT_REMOVE) {
        TRY(regex_scan_find(scan, lo, hi, lo, &found, &from, &to));
        if (found == (kind == PROMPT_KEEP)) TRY(ARRAY_PUSH(ed->scratch, out, &r));
        return CX_OK;
    }
    for (;;) {
        Range next;
        TRY(regex_scan_find(scan, lo, hi, at, &found, &from, &to));
        if (!found) break;
        // Selecting takes the match; splitting takes what lies before it.
        next = kind == PROMPT_SELECT ? range_new(from, to) : range_new(piece, from);
        if (!range_is_empty(next)) TRY(ARRAY_PUSH(ed->scratch, out, &next));
        piece = to;
        at = to;
    }
    if (kind == PROMPT_SPLIT && piece < hi) {
        Range rest = range_new(piece, hi);
        TRY(ARRAY_PUSH(ed->scratch, out, &rest));
    }
    return CX_OK;
}

// Applies `kind` to the whole selection. `*out_changed` is false, and the
// selection untouched, if nothing would be left.
static Status reshape(Editor *ed, RegexScan *scan, PromptKind kind, bool *out_changed) {
    const Selection *sel = &ed->doc->selection;
    RangeList ranges = {0};
    isize i, primary = 0;

    *out_changed = false;
    for (i = 0; i < sel->len; i++) {
        isize before = ranges.len;
        TRY(reshape_range(ed, scan, kind, sel->items[i], &ranges));
        // The primary stays with what came of the old primary, if anything.
        if (i == sel->primary && ranges.len > before) primary = before;
    }
    if (ranges.len == 0) return CX_OK;
    TRY(editor_select(ed, ranges.items, ranges.len, primary));
    *out_changed = true;
    return CX_OK;
}

// ---------------------------------------------------------------------------
// Substituting
// ---------------------------------------------------------------------------

// What substituting in some lines has come to so far.
typedef struct SubstituteTally {
    TextEdits edits;
    isize count;     // substitutions
    isize lines;     // lines they were made on
    isize last_line; // the line of the last one, -1 before the first
} SubstituteTally;

// Substitutes `s` in lines `first` to `last` of the document, adding the
// edits to `tally`.
static Status substitute_lines(Editor *ed, RegexScan *scan, const Substitute *s, isize first,
                               isize last, SubstituteTally *tally) {
    Rope text = ed->doc->text;
    Str line_break = text_line_ending_str(ed->doc->line_ending);
    isize lo = rope_line_to_byte(text, first);
    isize hi = text_line_end(text, rope_line_to_byte(text, last));
    isize at = lo, ended = -1, i;

    while (at <= hi) {
        bool found = false;
        isize from = 0, to = 0, line;
        StrBuf with;
        TextEdit edit;
        TRY(regex_scan_find(scan, lo, hi, at, &found, &from, &to));
        if (!found) break;
        if (from == to && from == ended) {
            if (from >= hi) break;
            at = text_next_grapheme(text, from);
            continue;
        }
        strbuf_init(&with, ed->scratch);
        for (i = 0; i < s->part_count; i++) {
            const SubstitutePart *part = &s->parts[i];
            isize group_from = 0, group_to = 0;
            Str group;
            if (part->group == SUBSTITUTE_TEXT) {
                TRY(strbuf_append(&with, part->text));
            } else if (part->group == SUBSTITUTE_LINE_BREAK) {
                TRY(strbuf_append(&with, line_break));
            } else if (regex_scan_group(scan, part->group, &group_from, &group_to)) {
                TRY(rope_copy_str(ed->scratch, text, group_from, group_to, &group));
                TRY(strbuf_append(&with, group));
            }
        }
        edit = (TextEdit){from, to, strbuf_str(&with)};
        TRY(ARRAY_PUSH(ed->scratch, &tally->edits, &edit));
        line = rope_byte_to_line(text, from);
        tally->count++;
        if (line != tally->last_line) tally->lines++;
        tally->last_line = line;
        ended = to;
        if (!s->every) {
            if (line >= last) break;
            at = num_max(rope_line_to_byte(text, line + 1), to);
        } else if (to > from) {
            at = to;
        } else if (to < hi) {
            at = text_next_grapheme(text, to);
        } else {
            break;
        }
    }
    return CX_OK;
}

Status search_substitute(Editor *ed, Str line) {
    Document *d = ed->doc;
    Rope text = d->text;
    const Selection *sel = &d->selection;
    bool ends_in_break = text.newlines > 0 && rope_byte_at(text, text.len - 1) == '\n';
    isize cursor = rope_byte_to_line(text, cursor_pos(text, selection_primary(sel)));
    isize last = ends_in_break ? text.newlines - 1 : text.newlines, done = -1, i;
    SubstituteTally tally = {.last_line = -1};
    Substitute s;
    Err err = {0};
    Str pattern;
    Regex re = {0};
    RegexScan scan;
    Transaction t = {0};
    u32 flags = REGEX_EMPTY_MATCHES;
    Status st = substitute_parse(ed->scratch, line, cursor, last, &s, &err);

    if (st == CX_ERR_INVALID_ARG) {
        editor_message(ed, true, "%s", err.msg);
        return CX_OK;
    }
    TRY(st);
    pattern = s.pattern.len > 0 ? s.pattern : search_last_pattern(ed);
    if (pattern.len == 0) {
        editor_message(ed, true, "Nothing has been searched for yet");
        return CX_OK;
    }
    if (s.letter_case == SUBSTITUTE_CASE_IGNORE) flags |= REGEX_CASELESS;
    if (s.letter_case == SUBSTITUTE_CASE_DEFAULT && ed->search_smart_case) {
        flags |= REGEX_SMART_CASE;
    }
    st = regex_compile(pattern, flags, &re, &err);
    if (st == CX_ERR_INVALID_ARG) {
        editor_message(ed, true, "Invalid pattern: %s", err.msg);
        return CX_OK;
    }
    TRY(st);
    if (s.pattern.len > 0) st = search_remember(ed, s.pattern);
    regex_scan_init(&scan, &re, ed->scratch, text, REGEX_SCAN_WINDOW);
    // The selections are in order, so a line two of them touch comes up
    // in the second right after the first.
    for (i = 0; st == CX_OK && i < (s.selections ? sel->len : 1); i++) {
        isize first = s.first_line, end = s.last_line;
        if (s.selections) {
            Range r = sel->items[i];
            first = num_max(rope_byte_to_line(text, range_from(r)), done + 1);
            end = rope_byte_to_line(text, num_max(range_from(r), range_to(r) - 1));
            if (first > end) continue;
        }
        st = substitute_lines(ed, &scan, &s, first, end, &tally);
        done = end;
    }
    regex_destroy(&re);
    TRY(settle_search(ed, st, true));
    if (st != CX_OK) return CX_OK;
    if (tally.count == 0) {
        say_no_match(ed, pattern, false);
        return CX_OK;
    }
    TRY(changeset_from_edits(ed->scratch, text.len, tally.edits.items, tally.edits.len,
                             &t.changes));
    TRY(document_apply(d, &t));
    editor_message(ed, false, "%d substitution%s on %d line%s", (int)tally.count,
                   tally.count == 1 ? "" : "s", (int)tally.lines, tally.lines == 1 ? "" : "s");
    return CX_OK;
}

// ---------------------------------------------------------------------------
// The command line
// ---------------------------------------------------------------------------

static bool kind_is_search(PromptKind kind) {
    return kind == PROMPT_SEARCH || kind == PROMPT_SEARCH_BACKWARD;
}

// --- The search of a long text, on a worker ----------------------------------
//
// A text longer than SEARCH_BACKGROUND_BYTES is not searched on the main
// thread while a pattern is typed: a gigabyte takes a fifth of a second at
// the least, and seconds backward or for a pattern that starts with no
// literal. The key starts a job that searches a snapshot of the text with a
// pattern compiled for it alone, and returns; what was shown stays until the
// job's answer lands, and then the line is previewed again, which finds the
// answer kept (`ed->search_background`) and shows it. The worker runs
// find_from, as a search on the main thread does, so it finds the same.
//
// The next key that changes what is asked abandons the job: it is told to
// stop, which it notices at its next window, and its answer is dropped when
// it comes back. So does anything that ends the line. A job's record is in
// an arena of its own, with its snapshot and its pattern, until its `done`:
// it outlasts the command line, and editor_destroy waits for `running`.
//
// Enter never waits for a job. If the answer for the line has landed, it is
// used; otherwise the job is abandoned and the search is made at once on the
// main thread, as every accepted search was before. The keys that follow
// enter (in a macro, or typed ahead) act on the match, so the match must be
// there when the command returns; and waiting for the worker instead would
// mean turning the event loop inside a command, where the next key's
// callback would run inside this one.

// Longer texts are searched on a worker while a pattern is typed. A megabyte
// is a few milliseconds for the slowest kind of search on the main thread.
#define SEARCH_BACKGROUND_BYTES ((isize)MB(1))

struct SearchJob {
    Arena arena;    // holds this record and the scan's windows
    Job *job;
    Editor *editor;
    Editor *owner;  // `editor`, or NULL once the answer is not wanted
    SearchAsk ask;
    // From job_start until `done`, the worker's.
    Rope text;      // the snapshot searched
    Regex re;
    isize start, first; // find_from's
    Status st;
    bool found, wrapped;
    Range match;
};

static bool ask_eq(const SearchAsk *a, const SearchAsk *b) {
    return a->kind == b->kind && a->doc == b->doc && a->changes == b->changes &&
           a->wrap == b->wrap && a->smart_case == b->smart_case && a->len == b->len &&
           memcmp(a->pattern, b->pattern, (usize)a->len) == 0;
}

// A RegexScanStopFn.
static bool job_stopped(void *user) {
    return job_is_cancelled(user);
}

// On a worker thread.
static void search_work(Job *job, void *user) {
    SearchJob *j = user;
    RegexScan scan;
    regex_scan_init(&scan, &j->re, &j->arena, j->text, REGEX_SCAN_WINDOW);
    regex_scan_stop_when(&scan, job_stopped, job);
    j->st = find_from(&scan, j->start, j->first, j->ask.kind == PROMPT_SEARCH, j->ask.wrap,
                      &j->found, &j->match, &j->wrapped);
}

static void release_job(SearchJob *j) {
    Arena arena = j->arena;
    rope_release(&j->text);
    regex_destroy(&j->re);
    arena_destroy(&arena);
}

// Back on the main thread. An answer still wanted is kept, and the line
// previewed again to show it; if the text has changed since, that preview
// finds the answer is to another question and searches again. A search that
// failed for want of memory is said, not tried again.
static void search_done(void *user, bool cancelled) {
    SearchJob *j = user;
    Editor *ed = j->editor;
    SearchBackground *bg = &ed->search_background;
    bool wanted = j->owner && !cancelled;
    Status st = j->st;

    bg->running--;
    if (j->owner) bg->job = NULL;
    if (wanted && (st == CX_OK || st == CX_ERR_BUSY)) {
        bg->landed = true;
        bg->st = st;
        bg->found = j->found;
        bg->wrapped = j->wrapped;
        bg->match = j->match;
        bg->ask = j->ask;
        st = CX_OK;
    }
    release_job(j);
    if (!wanted) return;
    // Under a picker opened over the line, the answer waits for the next key.
    if (st == CX_OK && ed->mode == MODE_PROMPT) {
        ArenaMark mark = arena_mark(ed->scratch);
        st = search_prompt_preview(ed);
        arena_rewind(mark);
    }
    if (st != CX_OK) editor_message(ed, true, "search: %s", status_name(st));
    editor_wake(ed);
}

// Starts the search `ask` asks for on a worker, from where the line was
// opened. `re`, the pattern compiled, becomes the job's, or is destroyed.
// `first` is step's.
static Status search_start(Editor *ed, const SearchAsk *ask, Regex *re, isize first) {
    Range primary = selection_primary(&ed->prompt_selection);
    isize start = ask->kind == PROMPT_SEARCH ? range_to(primary) : range_from(primary);
    SearchJob *j;
    Arena arena;
    Status st = arena_init(&arena, ed->scratch->reserved);

    j = st == CX_OK ? ARENA_NEW(&arena, SearchJob) : NULL;
    if (!j) {
        if (st == CX_OK) arena_destroy(&arena);
        regex_destroy(re);
        return st == CX_OK ? CX_ERR_OOM : st;
    }
    j->arena = arena;
    j->editor = ed;
    j->owner = ed;
    j->ask = *ask;
    j->text = rope_retain(ed->doc->text);
    j->re = *re;
    *re = (Regex){0};
    j->start = start;
    j->first = first < 0 ? start : first;
    st = job_start(ed->loop, search_work, search_done, j, &j->job, NULL);
    if (st != CX_OK) {
        release_job(j);
        return st;
    }
    ed->search_background.running++;
    ed->search_background.job = j;
    return CX_OK;
}

void search_background_stop(Editor *ed) {
    SearchJob *j = ed->search_background.job;
    if (!j) return;
    j->owner = NULL;
    job_cancel(j->job);
    ed->search_background.job = NULL;
}

Status search_prompt_cancel(Editor *ed) {
    search_background_stop(ed);
    *ed->view = ed->prompt_view;
    return document_set_selection(ed->doc, &ed->prompt_selection);
}

Status search_prompt_begin(Editor *ed) {
    search_background_stop(ed);
    ed->search_background.landed = false;
    arena_reset(&ed->prompt_arena);
    ed->search_typed.len = 0;
    ed->prompt_view = *ed->view;
    return selection_copy(&ed->prompt_arena, &ed->doc->selection, &ed->prompt_selection);
}

// Starts again from where the line was opened and applies `pattern`.
// `final` is the difference between accepting and previewing: only then is
// anything reported or remembered. A forward search for a literal pattern
// that extends the one searched for before, in the same text, starts where
// that one's match began (`ed->search_typed`): typing a long pattern over a
// large text does not search all of it again on each key. The preview of a
// search over a long text is left to a worker (see above), and what is shown
// stays as it is until that lands.
static Status apply(Editor *ed, Str pattern, bool final) {
    PromptKind kind = ed->prompt_kind;
    SearchTyped *typed = &ed->search_typed;
    SearchBackground *bg = &ed->search_background;
    SearchAsk ask = {0};
    Regex re = {0};
    RegexScan scan;
    bool search = kind_is_search(kind), extend = ed->prompt_return == MODE_SELECT;
    bool ok = false, found = false, wrapped = false, literal, extends, asked, known, background;
    Status st = CX_OK;

    // Accepting an empty pattern prompt uses the last search pattern.
    if (pattern.len == 0 && final) {
        pattern = search_last_pattern(ed);
    } else if (pattern.len > 0 && final && search) {
        TRY(search_remember(ed, pattern));
    }
    asked = search && pattern.len > 0 && pattern.len <= EDITOR_PROMPT_MAX;
    if (asked) {
        ask.kind = kind;
        ask.doc = ed->doc;
        ask.changes = ed->doc->changes;
        ask.wrap = ed->search_wrap_around;
        ask.smart_case = ed->search_smart_case;
        ask.len = pattern.len;
        memcpy(ask.pattern, pattern.ptr, (usize)pattern.len);
    }
    if (asked && !final && bg->job && ask_eq(&bg->job->ask, &ask)) return CX_OK;
    search_background_stop(ed);

    literal =
        kind == PROMPT_SEARCH && pattern.len <= EDITOR_PROMPT_MAX && regex_is_literal(pattern);
    extends = literal && typed->len > 0 && typed->doc == ed->doc &&
              typed->changes == ed->doc->changes && pattern.len >= typed->len &&
              memcmp(pattern.ptr, typed->pattern, (usize)typed->len) == 0;
    known = asked && bg->landed && ask_eq(&bg->ask, &ask);
    background = asked && !final && !known && !(extends && typed->found_at < 0) && ed->loop &&
                 !ed->doc->load && ed->doc->text.len > SEARCH_BACKGROUND_BYTES;
    if (!background) TRY(search_prompt_cancel(ed));
    if (pattern.len == 0) return CX_OK;
    st = compile(ed, pattern, final, &re, &ok);
    if (background && (st != CX_OK || !ok)) TRY(search_prompt_cancel(ed));
    TRY(st);
    if (!ok) return CX_OK;
    if (background) return search_start(ed, &ask, &re, extends ? typed->found_at : -1);

    regex_scan_init(&scan, &re, ed->scratch, ed->doc->text, REGEX_SCAN_WINDOW);
    if (extends && typed->found_at < 0) {
        found = false;
    } else if (known) {
        st = bg->st;
        found = bg->found;
        wrapped = bg->wrapped;
        if (st == CX_OK && found) st = select_match(ed, bg->match, extend, final);
    } else if (search) {
        st = step(ed, &scan, kind == PROMPT_SEARCH, extend, final,
                  extends ? typed->found_at : -1, &found, &wrapped);
    } else {
        st = reshape(ed, &scan, kind, &found);
    }
    if (search && st == CX_OK && final && found && wrapped) {
        editor_message(ed, false, "Wrapped around the document");
    }
    regex_destroy(&re);
    typed->len = 0;
    if (st == CX_OK && literal) {
        typed->doc = ed->doc;
        typed->changes = ed->doc->changes;
        typed->found_at = found ? range_from(selection_primary(&ed->doc->selection)) : -1;
        typed->len = pattern.len;
        memcpy(typed->pattern, pattern.ptr, (usize)pattern.len);
    }
    if (st == CX_OK && final && !found) {
        say_no_match(ed, pattern, kind_is_search(kind) && !ed->search_wrap_around);
    }
    st = settle_search(ed, st, final);
    // An abandoned search may have stopped part of the way through.
    if (st == CX_OK && !found) st = search_prompt_cancel(ed);
    return st;
}

Status search_prompt_preview(Editor *ed) {
    return apply(ed, line_edit_text(&ed->prompt), false);
}

Status search_prompt_accept(Editor *ed) {
    return apply(ed, line_edit_text(&ed->prompt), true);
}
