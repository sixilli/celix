#include "editor/search.h"

#include "core/array.h"
#include "core/regex.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"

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
        editor_message(ed, true, "No match for '%.*s'", (int)pattern.len,
                       (const char *)pattern.ptr);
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

// Moves the selection one match on. With `extend` the match joins the
// selection as its new primary range; otherwise it replaces the primary.
// With `record`, where it moved from becomes a jump. `first`, forward only,
// is find_from's, or -1 if nothing is known.
static Status step(Editor *ed, RegexScan *scan, bool forward, bool extend, bool record,
                   isize first, bool *out_found, bool *out_wrapped) {
    const Selection *sel = &ed->doc->selection;
    Range primary = selection_primary(sel);
    isize start = forward ? range_to(primary) : range_from(primary);
    Range match;
    Range *ranges;
    isize count = sel->len, at = sel->primary;

    ASSERT(forward || first < 0);
    TRY(find_from(scan, start, first < 0 ? start : first, forward, ed->search_wrap_around,
                  out_found, &match, out_wrapped));
    if (!*out_found) return CX_OK;
    if (record) TRY(editor_record_jump(ed));
    ranges = ARENA_ARRAY(ed->scratch, Range, sel->len + 1);
    if (!ranges) return CX_ERR_OOM;
    memcpy(ranges, sel->items, (usize)sel->len * sizeof ranges[0]);
    if (extend) at = count++;
    ranges[at] = match;
    return editor_select(ed, ranges, count, at);
}

// The last pattern searched for is the contents of this register, so that
// it can be pasted, and set by yanking into it.
#define SEARCH_REGISTER '/'
// Longer than any pattern typed, shorter than a selection made by accident.
#define SEARCH_PATTERN_MAX KB(64)

static Str last_pattern(const Editor *ed) {
    return registers_first(&ed->registers, SEARCH_REGISTER);
}

Status search_remember(Editor *ed, Str pattern) {
    ed->search_hidden = false;
    return registers_set(&ed->registers, SEARCH_REGISTER, &pattern, 1);
}

Status search_next(Editor *ed, bool forward, bool extend, isize count) {
    Str pattern = last_pattern(ed);
    Regex re = {0};
    RegexScan scan;
    bool ok = false, found = true, wrapped = false, any_wrapped = false;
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
        any_wrapped = any_wrapped || wrapped;
    }
    regex_destroy(&re);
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
    StrBuf pattern;
    isize i;

    strbuf_init(&pattern, ed->scratch);
    for (i = 0; i < sel->len; i++) {
        isize from = range_from(sel->items[i]), to = range_to(sel->items[i]);
        Str chosen;
        if (from == to) continue;
        TRY(rope_copy_str(ed->scratch, text, from, to, &chosen));
        if (pattern.len > 0) TRY(strbuf_append_byte(&pattern, '|'));
        if (whole_words && is_word_boundary(text, from)) TRY(strbuf_append(&pattern, S("\\b")));
        TRY(regex_escape(&pattern, chosen));
        if (whole_words && is_word_boundary(text, to)) TRY(strbuf_append(&pattern, S("\\b")));
    }
    if (pattern.len == 0) return CX_OK;
    if (pattern.len > (isize)SEARCH_PATTERN_MAX) {
        editor_message(ed, true, "The selection is too long to search for");
        return CX_OK;
    }
    TRY(search_remember(ed, strbuf_str(&pattern)));
    editor_message(ed, false, "Searching for '%.*s'", (int)pattern.len, (const char *)pattern.ptr);
    return CX_OK;
}

// ---------------------------------------------------------------------------
// The matches on screen
// ---------------------------------------------------------------------------

Status search_shown_pattern(Editor *ed, Regex **out) {
    SearchShown *s = &ed->search_shown;
    Str pattern = last_pattern(ed);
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
// The command line
// ---------------------------------------------------------------------------

static bool kind_is_search(PromptKind kind) {
    return kind == PROMPT_SEARCH || kind == PROMPT_SEARCH_BACKWARD;
}

Status search_prompt_cancel(Editor *ed) {
    *ed->view = ed->prompt_view;
    return document_set_selection(ed->doc, &ed->prompt_selection);
}

Status search_prompt_begin(Editor *ed) {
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
// large text does not search all of it again on each key.
static Status apply(Editor *ed, Str pattern, bool final) {
    PromptKind kind = ed->prompt_kind;
    SearchTyped *typed = &ed->search_typed;
    Regex re = {0};
    RegexScan scan;
    bool ok = false, found = false, wrapped = false, literal, extends;
    Status st = CX_OK;

    TRY(search_prompt_cancel(ed));
    // Accepting an empty search repeats the last one.
    if (pattern.len == 0 && final && kind_is_search(kind)) {
        pattern = last_pattern(ed);
    } else if (pattern.len > 0 && final && kind_is_search(kind)) {
        TRY(search_remember(ed, pattern));
    }
    if (pattern.len == 0) return CX_OK;
    TRY(compile(ed, pattern, final, &re, &ok));
    if (!ok) return CX_OK;

    literal =
        kind == PROMPT_SEARCH && pattern.len <= EDITOR_PROMPT_MAX && regex_is_literal(pattern);
    extends = literal && typed->len > 0 && typed->doc == ed->doc &&
              typed->changes == ed->doc->changes && pattern.len >= typed->len &&
              memcmp(pattern.ptr, typed->pattern, (usize)typed->len) == 0;
    regex_scan_init(&scan, &re, ed->scratch, ed->doc->text, REGEX_SCAN_WINDOW);
    if (extends && typed->found_at < 0) {
        found = false;
    } else if (kind_is_search(kind)) {
        st = step(ed, &scan, kind == PROMPT_SEARCH, ed->prompt_return == MODE_SELECT, final,
                  extends ? typed->found_at : -1, &found, &wrapped);
        if (st == CX_OK && final && found && wrapped) {
            editor_message(ed, false, "Wrapped around the document");
        }
    } else {
        st = reshape(ed, &scan, kind, &found);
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
