#include "editor/command.h"

#include <stdio.h>

#include "core/array.h"
#include "core/motion.h"
#include "core/num.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/textobject.h"
#include "core/utf8.h"
#include "editor/cursor.h"
#include "editor/file_picker.h"
#include "editor/global_search.h"
#include "editor/search.h"
#include "platform/clipboard.h"

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static isize count_or_one(const Editor *ed) {
    return ed->count > 0 ? ed->count : 1;
}

static bool extending(const Editor *ed) {
    return ed->mode == MODE_SELECT;
}

// Rewrites every range through `fn` and makes the result the selection.
// `arg` is passed through to `fn` untouched.
typedef Range (*RangeFn)(Editor *ed, Rope text, Range r, bool primary, const void *arg);

static Status map_ranges(Editor *ed, RangeFn fn, const void *arg) {
    const Selection *sel = &ed->doc->selection;
    Range *ranges = ARENA_ARRAY(ed->scratch, Range, sel->len);
    isize i;
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        ranges[i] = fn(ed, ed->doc->text, sel->items[i], i == sel->primary, arg);
    }
    return editor_select(ed, ranges, sel->len, sel->primary);
}

// Applies a list of replacements, in ascending order, as one edit. The
// selection is carried through it.
static Status apply_edits(Editor *ed, const TextEdit *edits, isize count) {
    Transaction t = {0};
    if (count == 0) return CX_OK;
    TRY(changeset_from_edits(ed->scratch, ed->doc->text.len, edits, count, &t.changes));
    return document_apply(ed->doc, &t);
}

// The same, with the selection that is to stand afterwards given: `ranges`
// are positions in the text as the edits leave it.
static Status apply_edits_select(Editor *ed, const TextEdit *edits, isize count,
                                 const Range *ranges, isize range_count) {
    Transaction t = {0};
    if (count == 0) return CX_OK;
    TRY(changeset_from_edits(ed->scratch, ed->doc->text.len, edits, count, &t.changes));
    TRY(selection_from_ranges(
        ed->scratch, ranges, range_count,
        ed->doc->selection.primary < range_count ? ed->doc->selection.primary : 0, &t.selection));
    return document_apply(ed->doc, &t);
}

// The same, for a list with one replacement per selection range, in order:
// afterwards each range selects the text that replaced it.
static Status apply_edits_reselect(Editor *ed, const TextEdit *edits, isize count) {
    Range *ranges = ARENA_ARRAY(ed->scratch, Range, count);
    isize i, shift = 0;
    if (count == 0) return CX_OK;
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        isize start = edits[i].from + shift;
        ranges[i] = range_new(start, start + edits[i].text.len);
        shift += edits[i].text.len - (edits[i].to - edits[i].from);
    }
    return apply_edits_select(ed, edits, count, ranges, count);
}

static void set_mode(Editor *ed, Mode mode) {
    ed->mode = mode;
    ed->key_state = 0;
    ed->pending_count = 0;
}

static bool is_blank(u8 c) {
    return c == ' ' || c == '\t';
}

static bool is_line_break(u8 c) {
    return c == '\n' || c == '\r';
}

// The last character a range covers, for finding the last line it touches.
static isize last_char(Rope text, Range r) {
    isize from = range_from(r), to = range_to(r);
    return to > from ? text_prev_grapheme(text, to) : to;
}

Status command_normalize_selection(Editor *ed) {
    const Selection *sel = &ed->doc->selection;
    Range *ranges;
    isize i;
    for (i = 0; i < sel->len; i++) {
        if (range_is_empty(sel->items[i]) && sel->items[i].head < ed->doc->text.len) break;
    }
    if (i == sel->len) return CX_OK; // nothing to widen
    ranges = ARENA_ARRAY(ed->scratch, Range, sel->len);
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) ranges[i] = cursor_widen(ed->doc->text, sel->items[i]);
    return editor_select(ed, ranges, sel->len, sel->primary);
}

// ---------------------------------------------------------------------------
// Movement
// ---------------------------------------------------------------------------

// Movement commands differ only in where the cursor goes.
typedef isize (*TargetFn)(Editor *ed, Rope text, isize cursor, bool primary);

typedef struct MoveArg {
    TargetFn target;
} MoveArg;

static Range move_range(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    const MoveArg *move = arg;
    // In insert mode the cursor is a bar between characters and stays one.
    if (ed->mode == MODE_INSERT) return range_point(move->target(ed, text, r.head, primary));
    return cursor_move(text, r, move->target(ed, text, cursor_pos(text, r), primary), extending(ed));
}

static Status move_cursors(Editor *ed, TargetFn target) {
    MoveArg move = {target};
    return map_ranges(ed, move_range, &move);
}

static isize target_left(Editor *ed, Rope text, isize c, bool primary) {
    (void)primary;
    return motion_left(text, c, count_or_one(ed));
}

static isize target_right(Editor *ed, Rope text, isize c, bool primary) {
    (void)primary;
    return motion_right(text, c, count_or_one(ed));
}

// Vertical movement by `lines` (negative for up). Only the primary cursor
// remembers its column across a run of moves.
static isize move_vertically(Editor *ed, Rope text, isize c, bool primary, isize lines) {
    isize fresh = -1;
    isize *goal = primary ? &ed->goal_column : &fresh;
    if (lines >= 0) return motion_down(text, c, lines, ed->tab_width, goal);
    return motion_up(text, c, -lines, ed->tab_width, goal);
}

static isize target_down(Editor *ed, Rope text, isize c, bool primary) {
    return move_vertically(ed, text, c, primary, count_or_one(ed));
}

static isize target_up(Editor *ed, Rope text, isize c, bool primary) {
    return move_vertically(ed, text, c, primary, -count_or_one(ed));
}

static isize target_line_start(Editor *ed, Rope text, isize c, bool primary) {
    (void)ed;
    (void)primary;
    return text_line_start(text, c);
}

// The last character of the line, rather than the line break after it. In
// insert mode, where the cursor sits between characters, the end itself.
static isize target_line_end(Editor *ed, Rope text, isize c, bool primary) {
    isize start = text_line_start(text, c), end = text_line_end(text, c);
    (void)primary;
    if (ed->mode == MODE_INSERT) return end;
    return end > start ? text_prev_grapheme(text, end) : end;
}

static isize target_first_nonblank(Editor *ed, Rope text, isize c, bool primary) {
    (void)ed;
    (void)primary;
    return motion_first_nonblank(text, c);
}

// With a count, the start of that line; otherwise the first line.
static isize target_file_start(Editor *ed, Rope text, isize c, bool primary) {
    (void)c;
    (void)primary;
    if (ed->count > 0) return rope_line_to_byte(text, ed->count - 1);
    return 0;
}

static isize target_last_line(Editor *ed, Rope text, isize c, bool primary) {
    (void)ed;
    (void)c;
    (void)primary;
    return rope_line_to_byte(text, text.newlines);
}

// With a count, that line; otherwise the last line.
static isize target_line_number(Editor *ed, Rope text, isize c, bool primary) {
    if (ed->count > 0) return target_file_start(ed, text, c, primary);
    return target_last_line(ed, text, c, primary);
}

// The column given as a count, on the cursor's line.
static isize target_column(Editor *ed, Rope text, isize c, bool primary) {
    (void)primary;
    return text_at_column(text, text_line_start(text, c), count_or_one(ed) - 1, ed->tab_width);
}

// The start of the line `offset` from the top of the window, or of the last line if the text
// ends sooner; a negative `offset` counts from the bottom of the window.
static isize window_line_start(Editor *ed, Rope text, isize offset) {
    isize line = ed->view->top_line + (offset < 0 ? editor_view_height(ed) + offset : offset);
    return rope_line_to_byte(text, line > text.newlines ? text.newlines : line);
}

static isize target_window_top(Editor *ed, Rope text, isize c, bool primary) {
    (void)c;
    (void)primary;
    // As near the top as the cursor may be without the view scrolling.
    if (ed->view->top_line == 0) return window_line_start(ed, text, 0);
    return window_line_start(ed, text, view_margin(editor_view_height(ed), ed->scrolloff));
}

static isize target_window_center(Editor *ed, Rope text, isize c, bool primary) {
    (void)c;
    (void)primary;
    return window_line_start(ed, text, editor_view_height(ed) / 2);
}

static isize target_window_bottom(Editor *ed, Rope text, isize c, bool primary) {
    (void)c;
    (void)primary;
    // As near the bottom as the cursor may be without the view scrolling.
    if (ed->view->top_line + editor_view_height(ed) > text.newlines) {
        return window_line_start(ed, text, -1);
    }
    return window_line_start(ed, text, -1 - view_margin(editor_view_height(ed), ed->scrolloff));
}

static Status cmd_move_left(Editor *ed) { return move_cursors(ed, target_left); }
static Status cmd_move_right(Editor *ed) { return move_cursors(ed, target_right); }
static Status cmd_goto_line_start(Editor *ed) { return move_cursors(ed, target_line_start); }
static Status cmd_goto_line_end(Editor *ed) { return move_cursors(ed, target_line_end); }
static Status cmd_goto_first_nonblank(Editor *ed) { return move_cursors(ed, target_first_nonblank); }

// Moves far: where the cursors left from is recorded as a jump.
static Status jump_move(Editor *ed, TargetFn target) {
    TRY(editor_record_jump(ed));
    return move_cursors(ed, target);
}

static Status cmd_goto_file_start(Editor *ed) { return jump_move(ed, target_file_start); }
static Status cmd_goto_last_line(Editor *ed) { return jump_move(ed, target_last_line); }
static Status cmd_goto_line(Editor *ed) { return jump_move(ed, target_line_number); }
static Status cmd_goto_column(Editor *ed) { return move_cursors(ed, target_column); }
static Status cmd_goto_window_top(Editor *ed) { return move_cursors(ed, target_window_top); }
static Status cmd_goto_window_center(Editor *ed) { return move_cursors(ed, target_window_center); }
static Status cmd_goto_window_bottom(Editor *ed) { return move_cursors(ed, target_window_bottom); }

static Status cmd_move_down(Editor *ed) {
    ed->vertical_move = true;
    return move_cursors(ed, target_down);
}

static Status cmd_move_up(Editor *ed) {
    ed->vertical_move = true;
    return move_cursors(ed, target_up);
}

// --- Words: the selection becomes what the cursor crossed --------------------

typedef struct WordMove {
    bool big;
    int kind; // 0: next word start, 1: previous word start, 2: next word end
} WordMove;

// One word step. The new selection is what the step crossed.
//
// Where a step starts depends on what is selected. From a bare cursor it
// starts at the cursor's character. From a selection left by an earlier
// step in the same direction it carries on from that selection's far end,
// so that repeating the key walks word by word instead of re-selecting.
static Range word_step(Rope text, Range r, const WordMove *w) {
    isize c = cursor_pos(text, r);
    isize after = text_next_grapheme(text, c);
    bool wide = range_len(r) > after - c; // more than the cursor's character
    bool onward = wide && r.head > r.anchor;
    bool backward = wide && r.head < r.anchor;
    isize start, target;

    // In every case a step that starts at a line break starts on the far
    // side of it: the break is stepped over, not selected.
    if (w->kind == 0) {
        start = motion_skip_line_breaks(text, onward ? r.head : c, true);
        target = motion_next_word_start(text, start, w->big);
        // A word of one character under a bare cursor is already all that
        // is selected: the step goes on from past it, or repeating the key
        // would never leave it.
        if (!onward && target == after) {
            start = motion_skip_line_breaks(text, after, true);
            target = motion_next_word_start(text, start, w->big);
        }
    } else if (w->kind == 2) {
        // From a bare cursor, look past its character, so that a cursor on
        // the last letter of a word goes on to the next word.
        isize from = onward ? r.head : after;
        isize past = motion_skip_line_breaks(text, from, true);
        if (past != from) {
            start = past;
        } else {
            start = onward ? r.head : c;
        }
        target = motion_next_word_end(text, past, w->big);
    } else if (backward) {
        start = motion_skip_line_breaks(text, r.head, false);
        target = motion_prev_word_start(text, start, w->big);
    } else {
        // Back to the start of the word the cursor is in, taking the
        // cursor's character along; or, from the first letter of a word,
        // to the start of the word before, leaving that letter out.
        start = motion_skip_line_breaks(text, after, false);
        target = motion_prev_word_start(text, start, w->big);
        if (target == c) {
            start = motion_skip_line_breaks(text, c, false);
            target = motion_prev_word_start(text, start, w->big);
        }
    }
    return target == start ? r : range_new(start, target);
}

static Range word_range(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    const WordMove *word = arg;
    isize n = count_or_one(ed), i;
    Range stepped = extending(ed) ? cursor_move(text, r, cursor_pos(text, r), false) : r;
    isize cursor;
    (void)primary;

    for (i = 0; i < n; i++) stepped = word_step(text, stepped, word);
    if (!extending(ed)) return stepped;

    // Extending: keep the anchor, and put the cursor on the last character
    // the steps crossed.
    if (range_eq(stepped, cursor_move(text, r, cursor_pos(text, r), false))) return r;
    cursor = stepped.head > stepped.anchor ? text_prev_grapheme(text, stepped.head) : stepped.head;
    return cursor_move(text, r, cursor, true);
}

static Status move_word(Editor *ed, int kind, bool big) {
    WordMove word = {big, kind};
    return map_ranges(ed, word_range, &word);
}

static Status cmd_next_word_start(Editor *ed) { return move_word(ed, 0, false); }
static Status cmd_prev_word_start(Editor *ed) { return move_word(ed, 1, false); }
static Status cmd_next_word_end(Editor *ed) { return move_word(ed, 2, false); }
static Status cmd_next_long_word_start(Editor *ed) { return move_word(ed, 0, true); }
static Status cmd_prev_long_word_start(Editor *ed) { return move_word(ed, 1, true); }
static Status cmd_next_long_word_end(Editor *ed) { return move_word(ed, 2, true); }

// --- Find a character: f, t, F, T ----------------------------------------------

// The `count`-th occurrence of `ch` after the character at `from`
// (forwards) or before it (backwards), or -1.
static isize find_occurrence(Rope text, isize from, u32 ch, bool forward, isize count) {
    isize pos = from;
    if (forward) {
        pos = text_next_grapheme(text, from);
        while (pos < text.len) {
            Utf8Decoded d = text_codepoint_at(text, pos);
            if (d.codepoint == ch && --count == 0) return pos;
            pos += d.len;
        }
        return -1;
    }
    while (pos > 0) {
        pos = text_prev_codepoint(text, pos);
        if (text_codepoint_at(text, pos).codepoint == ch && --count == 0) return pos;
    }
    return -1;
}

// Selects from the cursor to the character found (or to just short of it).
static Range find_range(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    isize c = cursor_pos(text, r);
    isize found = find_occurrence(text, c, ed->find_char, ed->find_forward, count_or_one(ed));
    isize pos;
    (void)primary;
    (void)arg;
    if (found < 0) return r;
    if (ed->find_forward) {
        pos = ed->find_till ? text_prev_grapheme(text, found) : found;
        if (pos < c) return r;
        if (extending(ed)) return cursor_move(text, r, pos, true);
        return range_new(c, text_next_grapheme(text, pos));
    }
    pos = ed->find_till ? text_next_grapheme(text, found) : found;
    if (pos > c) return r;
    if (extending(ed)) return cursor_move(text, r, pos, true);
    return range_new(text_next_grapheme(text, c), pos);
}

// The character a key stands for, where a command takes "any character" as
// its argument; 0 if the key is not a character.
static u32 key_as_char(Key key) {
    if (key.mods & (KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_SUPER)) return 0;
    if (key.code == KEY_ENTER) return '\n';
    if (key.code == KEY_TAB) return '\t';
    return key_is_char(key) ? key.code : 0;
}

static Status find_next_key(Editor *ed, Key key) {
    u32 ch = key_as_char(key);
    if (ch == 0) return CX_OK; // Escape, or any other non-character: cancel
    ed->find_char = ch;
    ed->find_valid = true;
    return map_ranges(ed, find_range, NULL);
}

static Status begin_find(Editor *ed, bool forward, bool till) {
    ed->find_forward = forward;
    ed->find_till = till;
    ed->next_key = find_next_key;
    return CX_OK;
}

static Status cmd_find_next_char(Editor *ed) { return begin_find(ed, true, false); }
static Status cmd_find_till_char(Editor *ed) { return begin_find(ed, true, true); }
static Status cmd_find_prev_char(Editor *ed) { return begin_find(ed, false, false); }
static Status cmd_till_prev_char(Editor *ed) { return begin_find(ed, false, true); }

static Status cmd_repeat_last_motion(Editor *ed) {
    if (!ed->find_valid) return CX_OK;
    return map_ranges(ed, find_range, NULL);
}

// --- Matching bracket ---------------------------------------------------------

static isize target_matching_bracket(Editor *ed, Rope text, isize c, bool primary) {
    static const char OPEN[] = "([{<", CLOSE[] = ")]}>";
    const char *open_at, *close_at;
    isize pos = c, depth = 0;
    u8 here, open, close;
    (void)ed;
    (void)primary;
    if (c >= text.len) return c;
    here = rope_byte_at(text, c);
    open_at = here ? strchr(OPEN, here) : NULL;
    close_at = here ? strchr(CLOSE, here) : NULL;
    if (open_at) {
        open = here;
        close = (u8)CLOSE[open_at - OPEN];
        for (; pos < text.len; pos++) {
            u8 b = rope_byte_at(text, pos);
            if (b == open) depth++;
            if (b == close && --depth == 0) return pos;
        }
    } else if (close_at) {
        close = here;
        open = (u8)OPEN[close_at - CLOSE];
        for (; pos >= 0; pos--) {
            u8 b = rope_byte_at(text, pos);
            if (b == close) depth++;
            if (b == open && --depth == 0) return pos;
        }
    }
    return c; // not on a bracket, or it has no partner
}

static Status cmd_match_brackets(Editor *ed) { return move_cursors(ed, target_matching_bracket); }

// ---------------------------------------------------------------------------
// Scrolling
// ---------------------------------------------------------------------------

static isize clamp_top(const Editor *ed, isize top) {
    return num_clamp(top, 0, ed->doc->text.newlines);
}

typedef struct LinesArg {
    isize lines;
} LinesArg;

static Range lines_range(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    const LinesArg *by = arg;
    isize c = ed->mode == MODE_INSERT ? r.head : cursor_pos(text, r);
    isize target = move_vertically(ed, text, c, primary, by->lines);
    if (ed->mode == MODE_INSERT) return range_point(target);
    return cursor_move(text, r, target, extending(ed));
}

// Scrolls the view by `lines` and takes the cursors along.
static Status page(Editor *ed, isize lines) {
    LinesArg by = {lines};
    ed->view->top_line = clamp_top(ed, ed->view->top_line + lines);
    ed->vertical_move = true;
    return map_ranges(ed, lines_range, &by);
}

static isize page_size(const Editor *ed) {
    i32 height = editor_view_height(ed);
    return height > 1 ? height : 1;
}

static isize half_page_size(const Editor *ed) {
    i32 half = editor_view_height(ed) / 2;
    return half > 1 ? half : 1;
}

static Status cmd_page_down(Editor *ed) { return page(ed, page_size(ed) * count_or_one(ed)); }
static Status cmd_page_up(Editor *ed) { return page(ed, -page_size(ed) * count_or_one(ed)); }
static Status cmd_half_page_down(Editor *ed) { return page(ed, half_page_size(ed) * count_or_one(ed)); }
static Status cmd_half_page_up(Editor *ed) { return page(ed, -half_page_size(ed) * count_or_one(ed)); }

// The line the primary cursor is on.
static isize cursor_line(const Editor *ed) {
    Range primary = selection_primary(&ed->doc->selection);
    return rope_byte_to_line(ed->doc->text, cursor_pos(ed->doc->text, primary));
}

static Status cmd_align_view_center(Editor *ed) {
    ed->view->top_line = clamp_top(ed, cursor_line(ed) - editor_view_height(ed) / 2);
    return CX_OK;
}

static Status cmd_align_view_top(Editor *ed) {
    ed->view->top_line = clamp_top(ed, cursor_line(ed));
    return CX_OK;
}

static Status cmd_align_view_bottom(Editor *ed) {
    ed->view->top_line = clamp_top(ed, cursor_line(ed) - editor_view_height(ed) + 1);
    return CX_OK;
}

// Scrolls the view without moving the cursor, unless that would leave the
// cursor nearer the top or bottom row than it is kept (view_scroll_to),
// in which case it is brought back to that distance.
static Status scroll_view(Editor *ed, isize lines) {
    isize line = cursor_line(ed), height = editor_view_height(ed), top;
    isize margin = view_margin(editor_view_height(ed), ed->scrolloff);
    isize last = ed->doc->text.newlines;
    LinesArg by = {0};
    ed->view->top_line = top = clamp_top(ed, ed->view->top_line + lines);
    if (top > num_max(line - margin, 0)) by.lines = top + margin - line;
    if (line + num_min(margin, last - line) > top + height - 1) {
        by.lines = top + height - 1 - margin - line;
    }
    if (by.lines == 0) return CX_OK;
    return map_ranges(ed, lines_range, &by);
}

static Status cmd_scroll_down(Editor *ed) { return scroll_view(ed, count_or_one(ed)); }
static Status cmd_scroll_up(Editor *ed) { return scroll_view(ed, -count_or_one(ed)); }

// ---------------------------------------------------------------------------
// Selection
// ---------------------------------------------------------------------------

static Range range_collapse(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    (void)arg;
    (void)ed;
    (void)primary;
    return cursor_move(text, r, cursor_pos(text, r), false);
}

static Range range_flip(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    (void)arg;
    (void)ed;
    (void)text;
    (void)primary;
    return range_new(r.head, r.anchor);
}

static Range range_forward(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    (void)arg;
    (void)ed;
    (void)text;
    (void)primary;
    return range_new(range_from(r), range_to(r));
}

// The whole of the lines a range touches, line breaks included.
static Range whole_lines(Rope text, Range r) {
    Range lines = range_new(text_line_start(text, range_from(r)),
                            text_next_line_start(text, last_char(text, r)));
    return range_is_forward(r) ? lines : range_new(lines.head, lines.anchor);
}

// Whole lines: the lines the range touches, or one line more if it already
// covers exactly those.
static Range range_extend_line(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    isize from = range_from(r), to = range_to(r), n = count_or_one(ed), i;
    Range lines = whole_lines(text, range_new(from, to));
    (void)arg;
    (void)primary;
    // Reaching the line bounds counts as the first step.
    if (range_from(lines) != from || range_to(lines) != to) n--;
    for (i = 0; i < n; i++) lines.head = text_next_line_start(text, lines.head);
    return lines;
}

static Range range_to_line_bounds(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    (void)arg;
    (void)ed;
    (void)primary;
    return whole_lines(text, r);
}

// The whole lines that lie inside the range; the range itself if there are
// none.
static Range range_shrink_to_lines(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    isize from = range_from(r), to = range_to(r);
    isize first = text_line_start(text, from) == from ? from : text_next_line_start(text, from);
    isize last = to == text.len || text_line_start(text, to) == to ? to : text_line_start(text, to);
    (void)arg;
    (void)ed;
    (void)primary;
    if (first >= last) return r;
    return range_is_forward(r) ? range_new(first, last) : range_new(last, first);
}

static Status cmd_collapse_selection(Editor *ed) { return map_ranges(ed, range_collapse, NULL); }
static Status cmd_flip_selections(Editor *ed) { return map_ranges(ed, range_flip, NULL); }
static Status cmd_ensure_selections_forward(Editor *ed) { return map_ranges(ed, range_forward, NULL); }
static Status cmd_extend_line_below(Editor *ed) { return map_ranges(ed, range_extend_line, NULL); }
static Status cmd_extend_to_line_bounds(Editor *ed) { return map_ranges(ed, range_to_line_bounds, NULL); }
static Status cmd_shrink_to_line_bounds(Editor *ed) { return map_ranges(ed, range_shrink_to_lines, NULL); }

static Status cmd_select_all(Editor *ed) {
    Range all = range_new(0, ed->doc->text.len);
    return editor_select(ed, &all, 1, 0);
}

static Status cmd_keep_primary_selection(Editor *ed) {
    Range primary = selection_primary(&ed->doc->selection);
    return editor_select(ed, &primary, 1, 0);
}

static Status cmd_remove_primary_selection(Editor *ed) {
    const Selection *sel = &ed->doc->selection;
    Range *ranges;
    isize i, n = 0;
    if (sel->len < 2) {
        editor_message(ed, true, "No selections remaining");
        return CX_OK;
    }
    ranges = ARENA_ARRAY(ed->scratch, Range, sel->len);
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        if (i != sel->primary) ranges[n++] = sel->items[i];
    }
    return editor_select(ed, ranges, n, sel->primary < n ? sel->primary : n - 1);
}

static Status rotate_primary(Editor *ed, isize by) {
    const Selection *sel = &ed->doc->selection;
    isize primary = ((sel->primary + by) % sel->len + sel->len) % sel->len;
    return editor_select(ed, sel->items, sel->len, primary);
}

static Status cmd_rotate_selections_forward(Editor *ed) { return rotate_primary(ed, count_or_one(ed)); }
static Status cmd_rotate_selections_backward(Editor *ed) { return rotate_primary(ed, -count_or_one(ed)); }

static Status cmd_merge_selections(Editor *ed) {
    const Selection *sel = &ed->doc->selection;
    Range all = range_new(range_from(sel->items[0]), range_to(sel->items[sel->len - 1]));
    return editor_select(ed, &all, 1, 0);
}

// One selection per line of each selection, without the line breaks.
static Status cmd_split_selection_on_newline(Editor *ed) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    ARRAY_OF(Range) out = {0};
    isize i, primary = 0;

    for (i = 0; i < sel->len; i++) {
        isize from = range_from(sel->items[i]), to = range_to(sel->items[i]);
        isize pos = from;
        if (i == sel->primary) primary = out.len;
        while (pos < to) {
            isize end = text_line_end(text, pos);
            isize stop = end < to ? end : to;
            if (stop > pos) {
                Range piece = range_new(pos, stop);
                TRY(ARRAY_PUSH(ed->scratch, &out, &piece));
            }
            if (end >= to) break;
            pos = text_next_line_start(text, end);
        }
    }
    if (out.len == 0) return CX_OK;
    return editor_select(ed, out.items, out.len, primary < out.len ? primary : out.len - 1);
}

// Selections without the blank space and line breaks at their ends; those
// that are nothing else are dropped.
static Status cmd_trim_selections(Editor *ed) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    Range *ranges = ARENA_ARRAY(ed->scratch, Range, sel->len);
    isize i, n = 0, primary = 0;
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        isize from = range_from(r), to = range_to(r);
        while (from < to && (is_blank(rope_byte_at(text, from)) || is_line_break(rope_byte_at(text, from)))) from++;
        while (to > from && (is_blank(rope_byte_at(text, to - 1)) || is_line_break(rope_byte_at(text, to - 1)))) to--;
        if (from == to) continue;
        if (i == sel->primary) primary = n;
        ranges[n++] = range_is_forward(r) ? range_new(from, to) : range_new(to, from);
    }
    if (n == 0) return map_ranges(ed, range_collapse, NULL); // nothing but blanks anywhere
    return editor_select(ed, ranges, n, primary < n ? primary : n - 1);
}

// Adds, for each selection, a copy at the same columns on the next line
// that is long enough to hold it (or the previous one).
static Status copy_selection_on_line(Editor *ed, isize direction) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    ARRAY_OF(Range) out = {0};
    isize i, primary = sel->primary, tab = ed->tab_width;

    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        isize anchor_line = rope_byte_to_line(text, r.anchor);
        isize head_line = rope_byte_to_line(text, r.head);
        isize anchor_column = text_column_at(text, r.anchor, (i32)tab);
        isize head_column = text_column_at(text, r.head, (i32)tab);
        isize height = (head_line > anchor_line ? head_line - anchor_line : anchor_line - head_line) + 1;
        isize step;
        TRY(ARRAY_PUSH(ed->scratch, &out, &r));
        for (step = height;; step++) {
            isize a_line = anchor_line + direction * step, h_line = head_line + direction * step;
            isize a, h;
            if (a_line < 0 || h_line < 0 || a_line > text.newlines || h_line > text.newlines) break;
            a = text_at_column(text, rope_line_to_byte(text, a_line), anchor_column, (i32)tab);
            h = text_at_column(text, rope_line_to_byte(text, h_line), head_column, (i32)tab);
            // Only a line that reaches both columns can hold the copy.
            if (text_column_at(text, a, (i32)tab) != anchor_column ||
                text_column_at(text, h, (i32)tab) != head_column || a == h) {
                continue;
            }
            {
                Range copy = range_new(a, h);
                if (i == sel->primary) primary = out.len;
                TRY(ARRAY_PUSH(ed->scratch, &out, &copy));
            }
            break;
        }
    }
    return editor_select(ed, out.items, out.len, primary);
}

static Status cmd_copy_selection_on_next_line(Editor *ed) { return copy_selection_on_line(ed, 1); }
static Status cmd_copy_selection_on_prev_line(Editor *ed) { return copy_selection_on_line(ed, -1); }

static Status cmd_select_mode(Editor *ed) {
    set_mode(ed, ed->mode == MODE_SELECT ? MODE_NORMAL : MODE_SELECT);
    return CX_OK;
}

// ---------------------------------------------------------------------------
// Modes
// ---------------------------------------------------------------------------

typedef enum InsertAt {
    INSERT_BEFORE,
    INSERT_AFTER,
    INSERT_FIRST_NONBLANK,
    INSERT_LINE_END,
    INSERT_LINE_START
} InsertAt;

static Range insert_point_range(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    isize at = range_from(r);
    (void)ed;
    (void)primary;
    switch (*(const InsertAt *)arg) {
    case INSERT_BEFORE: break;
    case INSERT_AFTER: at = range_to(r); break;
    case INSERT_FIRST_NONBLANK: at = motion_first_nonblank(text, cursor_pos(text, r)); break;
    case INSERT_LINE_END: at = text_line_end(text, cursor_pos(text, r)); break;
    case INSERT_LINE_START: at = text_line_start(text, cursor_pos(text, r)); break;
    }
    return range_point(at);
}

// Places a bar cursor for each range, at the place `at` names, and enters insert mode.
static Status enter_insert(Editor *ed, InsertAt at) {
    TRY(map_ranges(ed, insert_point_range, &at));
    set_mode(ed, MODE_INSERT);
    return CX_OK;
}

static Status cmd_insert_mode(Editor *ed) { return enter_insert(ed, INSERT_BEFORE); }
static Status cmd_append_mode(Editor *ed) { return enter_insert(ed, INSERT_AFTER); }
static Status cmd_insert_at_line_start(Editor *ed) { return enter_insert(ed, INSERT_FIRST_NONBLANK); }
static Status cmd_append_at_line_end(Editor *ed) { return enter_insert(ed, INSERT_LINE_END); }

// Escape. From insert or select mode it returns to normal mode. Pressed in
// normal mode, where there is no mode left to leave, it drops the
// selection: each one shrinks to its cursor.
static Status cmd_normal_mode(Editor *ed) {
    bool already_normal = ed->mode == MODE_NORMAL;
    set_mode(ed, MODE_NORMAL);
    ed->count = 0;
    return already_normal ? map_ranges(ed, range_collapse, NULL) : CX_OK;
}

// --- The command line -----------------------------------------------------------

static Status cmd_prompt_cancel(Editor *ed) {
    ed->prompt_len = 0;
    set_mode(ed, ed->prompt_return);
    return prompt_kind_previews(ed->prompt_kind) ? search_prompt_cancel(ed) : CX_OK;
}

// Opens the command line for `kind` of input. From a command line already
// open (a key bound there by the user), that one is abandoned first.
static Status open_prompt(Editor *ed, PromptKind kind) {
    if (ed->mode == MODE_PROMPT) TRY(cmd_prompt_cancel(ed));
    ed->prompt_return = ed->mode;
    ed->prompt_len = 0;
    ed->prompt_kind = kind;
    set_mode(ed, MODE_PROMPT);
    return prompt_kind_previews(kind) ? search_prompt_begin(ed) : CX_OK;
}

static Status cmd_command_mode(Editor *ed) { return open_prompt(ed, PROMPT_COMMAND); }
static Status cmd_search(Editor *ed) { return open_prompt(ed, PROMPT_SEARCH); }
static Status cmd_rsearch(Editor *ed) { return open_prompt(ed, PROMPT_SEARCH_BACKWARD); }
static Status cmd_select_regex(Editor *ed) { return open_prompt(ed, PROMPT_SELECT); }
static Status cmd_split_selection(Editor *ed) { return open_prompt(ed, PROMPT_SPLIT); }
static Status cmd_keep_selections(Editor *ed) { return open_prompt(ed, PROMPT_KEEP); }
static Status cmd_remove_selections(Editor *ed) { return open_prompt(ed, PROMPT_REMOVE); }
static Status cmd_global_search(Editor *ed) { return open_prompt(ed, PROMPT_GLOBAL_SEARCH); }

static Status cmd_prompt_accept(Editor *ed) {
    Str line = {ed->prompt, ed->prompt_len};
    set_mode(ed, ed->prompt_return);
    switch (ed->prompt_kind) {
    case PROMPT_COMMAND: return typed_command_run(ed, line);
    case PROMPT_GLOBAL_SEARCH: return global_search_start(ed, line, S("."));
    case PROMPT_SEARCH:
    case PROMPT_SEARCH_BACKWARD:
    case PROMPT_SELECT:
    case PROMPT_SPLIT:
    case PROMPT_KEEP:
    case PROMPT_REMOVE: break;
    }
    return search_prompt_accept(ed);
}

// --- Buffers ---------------------------------------------------------------------

static Status cmd_goto_next_buffer(Editor *ed) {
    TRY(editor_record_jump(ed));
    return editor_step_buffer(ed, count_or_one(ed));
}

static Status cmd_goto_previous_buffer(Editor *ed) {
    TRY(editor_record_jump(ed));
    return editor_step_buffer(ed, -count_or_one(ed));
}

// --- Jumps -----------------------------------------------------------------------

static Status cmd_jump_backward(Editor *ed) { return editor_jump(ed, false, count_or_one(ed)); }
static Status cmd_jump_forward(Editor *ed) { return editor_jump(ed, true, count_or_one(ed)); }

static Status cmd_save_selection(Editor *ed) {
    TRY(editor_record_jump(ed));
    editor_message(ed, false, "Selection saved to the jump list");
    return CX_OK;
}

static Status cmd_goto_last_accessed_file(Editor *ed) {
    if (!ed->last_buffer) {
        editor_message(ed, true, "No other buffer has been shown");
        return CX_OK;
    }
    TRY(editor_record_jump(ed));
    return editor_show_buffer(ed, ed->last_buffer);
}

// --- Search ----------------------------------------------------------------------

static Status cmd_search_next(Editor *ed) {
    return search_next(ed, true, extending(ed), count_or_one(ed));
}

static Status cmd_search_prev(Editor *ed) {
    return search_next(ed, false, extending(ed), count_or_one(ed));
}

static Status cmd_search_selection(Editor *ed) { return search_use_selection(ed, false); }
static Status cmd_search_selection_words(Editor *ed) { return search_use_selection(ed, true); }

// Removes the last character typed; backing out of an empty line leaves it.
static Status cmd_prompt_delete_char(Editor *ed) {
    Str line = {ed->prompt, ed->prompt_len};
    if (ed->prompt_len == 0) return cmd_prompt_cancel(ed);
    ed->prompt_len = (i32)utf8_prev(line, ed->prompt_len);
    return CX_OK;
}

static Status cmd_prompt_clear(Editor *ed) {
    ed->prompt_len = 0;
    return CX_OK;
}

// ---------------------------------------------------------------------------
// Registers
// ---------------------------------------------------------------------------

// What the names with a meaning of their own are. Every other name is a
// plain register.
#define REGISTER_DEFAULT '"'    // used when no register is chosen
#define REGISTER_BLACK_HOLE '_' // keeps nothing
#define REGISTER_CLIPBOARD '+'  // the system clipboard
#define REGISTER_PRIMARY '*'    // the primary selection, where there is one
#define REGISTER_PATH '%'       // read-only: the document's file name
#define REGISTER_INDICES '#'    // read-only: 1, 2, 3... one per selection
#define REGISTER_SELECTIONS '.' // read-only: the selected text

// The register the command being run is to use.
static u32 chosen_register(const Editor *ed) {
    return ed->register_name ? ed->register_name : REGISTER_DEFAULT;
}

// "register a", for messages.
static const char *register_label(u32 name, char buf[24]) {
    u8 encoded[UTF8_MAX_BYTES];
    isize len = 0;
    if (utf8_encode(name, encoded, &len) != CX_OK) len = 0;
    snprintf(buf, 24, "register %.*s", (int)len, (const char *)encoded);
    return buf;
}

static bool is_clipboard_register(u32 name) {
    return name == REGISTER_CLIPBOARD || name == REGISTER_PRIMARY;
}

static ClipboardKind clipboard_kind(u32 name) {
    return name == REGISTER_PRIMARY ? CLIPBOARD_PRIMARY : CLIPBOARD_SYSTEM;
}

// Puts `values` in register `name`, whatever kind of register that is.
// A failure has been explained in the message line.
//
// The clipboard holds one piece of text, so several values go to it joined
// by line breaks. They are also kept here as they were, and handed back in
// pieces if the clipboard still holds that same text when it is read.
// Where there is no clipboard to reach, "+" and "*" are plain registers.
static Status register_write(Editor *ed, u32 name, const Str *values, isize count) {
    char label[24];
    if (name == REGISTER_BLACK_HOLE) return CX_OK;
    if (name == REGISTER_PATH || name == REGISTER_INDICES || name == REGISTER_SELECTIONS) {
        editor_message(ed, true, "%s cannot be written to", register_label(name, label));
        return CX_ERR_UNSUPPORTED;
    }
    Status set = registers_set(&ed->registers, name, values, count);
    if (set == CX_ERR_OVERFLOW) {
        editor_message(ed, true, "Too many registers are in use to add %s",
                       register_label(name, label));
        return set;
    }
    if (set != CX_OK) {
        editor_message(ed, true, "Out of memory writing %s", register_label(name, label));
        return set;
    }
    if (is_clipboard_register(name) && ed->use_system_clipboard) {
        Err err = {0};
        Str joined;
        Status st;
        TRY(str_join(ed->scratch, values, count, S("\n"), &joined));
        st = clipboard_set(ed->scratch, clipboard_kind(name), joined, &err);
        if (st != CX_OK && st != CX_ERR_UNSUPPORTED) {
            editor_message(ed, true, "%s", err.msg);
            return st;
        }
    }
    return CX_OK;
}

// The contents of register `name`: `*out_count` values, 0 if it is empty.
// They are good until the next key or the next write to a register. A
// failure has been explained in the message line.
static Status register_read(Editor *ed, u32 name, const Str **out_values, isize *out_count) {
    const Selection *sel = &ed->doc->selection;
    Str *made;
    isize i;

    *out_values = NULL;
    *out_count = 0;
    if (name == REGISTER_BLACK_HOLE) return CX_OK;
    if (name == REGISTER_PATH) {
        made = ARENA_ARRAY(ed->scratch, Str, 1);
        if (!made) return CX_ERR_OOM;
        made[0] = editor_buffer_name(ed->buffer);
        *out_values = made;
        *out_count = 1;
        return CX_OK;
    }
    if (name == REGISTER_INDICES || name == REGISTER_SELECTIONS) {
        made = ARENA_ARRAY(ed->scratch, Str, sel->len);
        if (!made) return CX_ERR_OOM;
        for (i = 0; i < sel->len; i++) {
            if (name == REGISTER_INDICES) {
                StrBuf number;
                strbuf_init(&number, ed->scratch);
                TRY(strbuf_appendf(&number, "%d", (int)i + 1));
                made[i] = strbuf_str(&number);
            } else {
                TRY(rope_slice(ed->scratch, ed->doc->text, range_from(sel->items[i]),
                               range_to(sel->items[i]), &made[i]));
            }
        }
        *out_values = made;
        *out_count = sel->len;
        return CX_OK;
    }
    registers_get(&ed->registers, name, out_values, out_count);
    if (is_clipboard_register(name) && ed->use_system_clipboard) {
        Err err = {0};
        Str now, joined;
        Status st = clipboard_get(ed->scratch, clipboard_kind(name), &now, &err);
        if (st == CX_ERR_UNSUPPORTED) return CX_OK; // a plain register here
        if (st != CX_OK) {
            editor_message(ed, true, "%s", err.msg);
            *out_values = NULL;
            *out_count = 0;
            return st;
        }
        // Still what was put there from here? Then in the pieces it had.
        TRY(str_join(ed->scratch, *out_values, *out_count, S("\n"), &joined));
        if (*out_count > 0 && str_eq(now, joined)) return CX_OK;
        made = ARENA_ARRAY(ed->scratch, Str, 1);
        if (!made) return CX_ERR_OOM;
        made[0] = now;
        *out_values = now.len > 0 ? made : NULL;
        *out_count = now.len > 0 ? 1 : 0;
    }
    return CX_OK;
}

// Reads register `name` for a command that needs something in it. False,
// with the message line saying so, if there is nothing.
static Status register_read_some(Editor *ed, u32 name, const Str **out_values, isize *out_count,
                                 bool *out_some) {
    char label[24];
    *out_some = false;
    TRY(register_read(ed, name, out_values, out_count));
    *out_some = *out_count > 0;
    if (*out_some) return CX_OK;
    if (name == REGISTER_DEFAULT) {
        editor_message(ed, true, "Nothing has been yanked");
    } else if (name == REGISTER_CLIPBOARD) {
        editor_message(ed, true, "The clipboard is empty");
    } else {
        editor_message(ed, true, "Nothing in %s", register_label(name, label));
    }
    return CX_OK;
}

// The text for the i-th selection out of `count` values: one each while
// they last, then the last one again.
static Str value_for(const Str *values, isize count, isize i) {
    return values[i < count ? i : count - 1];
}

// Copies the selected text into register `name`: every selection, or only
// the primary one.
static Status yank_selections(Editor *ed, u32 name, bool primary_only) {
    const Selection *sel = &ed->doc->selection;
    isize count = primary_only ? 1 : sel->len, i;
    Str *values;
    if (name == REGISTER_BLACK_HOLE) return CX_OK; // nothing to copy for
    values = ARENA_ARRAY(ed->scratch, Str, count);
    if (!values) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        Range r = primary_only ? selection_primary(sel) : sel->items[i];
        TRY(rope_slice(ed->scratch, ed->doc->text, range_from(r), range_to(r), &values[i]));
    }
    return register_write(ed, name, values, count);
}

static Status yank(Editor *ed, u32 name, bool primary_only) {
    isize count = primary_only ? 1 : ed->doc->selection.len;
    char label[24];
    TRY(yank_selections(ed, name, primary_only));
    if (name == REGISTER_DEFAULT) {
        editor_message(ed, false, "Yanked %d selection%s", (int)count, count == 1 ? "" : "s");
    } else if (name == REGISTER_CLIPBOARD) {
        editor_message(ed, false, "Yanked %d selection%s to the clipboard", (int)count,
                       count == 1 ? "" : "s");
    } else {
        editor_message(ed, false, "Yanked %d selection%s to %s", (int)count, count == 1 ? "" : "s",
                       register_label(name, label));
    }
    if (ed->mode == MODE_SELECT) set_mode(ed, MODE_NORMAL);
    return CX_OK;
}

static Status cmd_yank(Editor *ed) { return yank(ed, chosen_register(ed), false); }
static Status cmd_yank_to_clipboard(Editor *ed) { return yank(ed, REGISTER_CLIPBOARD, false); }
static Status cmd_yank_main_selection_to_clipboard(Editor *ed) {
    return yank(ed, REGISTER_CLIPBOARD, true);
}

static bool ends_with_line_break(Str s) {
    return s.len > 0 && s.ptr[s.len - 1] == '\n';
}

typedef enum PutWhere { PUT_AFTER, PUT_BEFORE, PUT_REPLACE, PUT_AT_HEAD } PutWhere;

// Puts one of `values` at each selection, as one edit: after it, before it, in place of it, or
// at its head. Text that ends in a line break goes on the line before or after instead of in
// the middle of one. Except at the head, the put text ends up selected.
static Status put_values(Editor *ed, const Str *values, isize count, PutWhere where) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    isize i;
    if (!edits) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        Str value = value_for(values, count, i);
        isize from = range_from(r), to = range_to(r);
        if (where == PUT_AT_HEAD) {
            from = to = r.head;
        } else if (where != PUT_REPLACE) {
            bool after = where == PUT_AFTER;
            if (ends_with_line_break(value)) {
                from = after ? text_next_line_start(text, last_char(text, r))
                             : text_line_start(text, from);
            } else {
                from = after ? to : from;
            }
            to = from;
        }
        edits[i] = (TextEdit){from, to, value};
    }
    return where == PUT_AT_HEAD ? apply_edits(ed, edits, sel->len)
                                : apply_edits_reselect(ed, edits, sel->len);
}

static Status put_register(Editor *ed, u32 name, PutWhere where) {
    const Str *values;
    isize count;
    bool some;
    TRY(register_read_some(ed, name, &values, &count, &some));
    return some ? put_values(ed, values, count, where) : CX_OK;
}

static Status cmd_paste_after(Editor *ed) { return put_register(ed, chosen_register(ed), PUT_AFTER); }
static Status cmd_paste_before(Editor *ed) { return put_register(ed, chosen_register(ed), PUT_BEFORE); }
static Status cmd_paste_clipboard_after(Editor *ed) { return put_register(ed, REGISTER_CLIPBOARD, PUT_AFTER); }
static Status cmd_paste_clipboard_before(Editor *ed) { return put_register(ed, REGISTER_CLIPBOARD, PUT_BEFORE); }

static Status cmd_replace_with_yanked(Editor *ed) { return put_register(ed, chosen_register(ed), PUT_REPLACE); }
static Status cmd_replace_selections_with_clipboard(Editor *ed) {
    return put_register(ed, REGISTER_CLIPBOARD, PUT_REPLACE);
}

// The key after `"` names the register for the command that follows.
static Status select_register_next_key(Editor *ed, Key key) {
    u32 ch = key_as_char(key);
    if (ch == 0) return CX_OK; // cancelled
    ed->register_name = ch;
    ed->register_fresh = true;
    return CX_OK;
}

static Status cmd_select_register(Editor *ed) {
    ed->next_key = select_register_next_key;
    return CX_OK;
}

// Inserts the register named by the next key at every cursor, a value for
// each.
static Status insert_register_next_key(Editor *ed, Key key) {
    u32 name = key_as_char(key);
    if (name == 0) return CX_OK; // cancelled
    return put_register(ed, name, PUT_AT_HEAD);
}

static Status cmd_insert_register(Editor *ed) {
    ed->next_key = insert_register_next_key;
    return CX_OK;
}

// ---------------------------------------------------------------------------
// Editing
// ---------------------------------------------------------------------------

Status command_insert_text(Editor *ed, Str text) {
    return put_values(ed, &text, 1, PUT_AT_HEAD);
}

static Status cmd_open_below(Editor *ed) {
    TRY(enter_insert(ed, INSERT_LINE_END));
    return command_insert_text(ed, S("\n"));
}

static Range range_step_left(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    (void)arg;
    (void)ed;
    (void)primary;
    return range_point(text_prev_grapheme(text, r.head));
}

static Status cmd_open_above(Editor *ed) {
    TRY(enter_insert(ed, INSERT_LINE_START));
    TRY(command_insert_text(ed, S("\n")));
    // The cursors followed the new line break; they belong before it, on
    // the empty line just made.
    return map_ranges(ed, range_step_left, NULL);
}

static Status delete_selection(Editor *ed, bool yank, bool then_insert) {
    const Selection *sel = &ed->doc->selection;
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    isize i, count = 0;
    if (yank) TRY(yank_selections(ed, chosen_register(ed), false));
    if (!edits) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        if (!range_is_empty(r)) edits[count++] = (TextEdit){range_from(r), range_to(r), {0}};
    }
    TRY(apply_edits(ed, edits, count));
    if (then_insert) {
        set_mode(ed, MODE_INSERT);
    } else if (ed->mode == MODE_SELECT) {
        set_mode(ed, MODE_NORMAL);
    }
    return CX_OK;
}

static Status cmd_delete_selection(Editor *ed) { return delete_selection(ed, true, false); }
static Status cmd_delete_selection_noyank(Editor *ed) { return delete_selection(ed, false, false); }
static Status cmd_change_selection(Editor *ed) { return delete_selection(ed, true, true); }
static Status cmd_change_selection_noyank(Editor *ed) { return delete_selection(ed, false, true); }

// --- Deleting beside the cursor, in insert mode ----------------------------------

// What to delete at bar cursor `p`: writes the span [*from, *to), which may
// be empty.
typedef void (*SpanFn)(Rope text, isize p, isize *from, isize *to);

static Status delete_spans(Editor *ed, SpanFn span) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    isize i, count = 0, last_end = 0;
    if (!edits) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize from, to;
        span(text, sel->items[i].head, &from, &to);
        // Two cursors close together may reach for the same text.
        if (from < last_end) from = last_end;
        if (to <= from) continue;
        edits[count++] = (TextEdit){from, to, {0}};
        last_end = to;
    }
    return apply_edits(ed, edits, count);
}

static void span_char_before(Rope text, isize p, isize *from, isize *to) {
    *from = text_prev_grapheme(text, p);
    *to = p;
}

static void span_char_after(Rope text, isize p, isize *from, isize *to) {
    *from = p;
    *to = text_next_grapheme(text, p);
}

static void span_word_before(Rope text, isize p, isize *from, isize *to) {
    *from = motion_prev_word_start(text, p, false);
    *to = p;
}

static void span_word_after(Rope text, isize p, isize *from, isize *to) {
    *from = p;
    *to = motion_next_word_end(text, p, false);
}

// Back to the start of the line; at the start already, the line break
// before it.
static void span_to_line_start(Rope text, isize p, isize *from, isize *to) {
    isize start = text_line_start(text, p);
    *from = start < p ? start : text_prev_grapheme(text, p);
    *to = p;
}

// On to the end of the line; at the end already, the line break after it.
static void span_to_line_end(Rope text, isize p, isize *from, isize *to) {
    isize end = text_line_end(text, p);
    *from = p;
    *to = end > p ? end : text_next_grapheme(text, p);
}

static Status cmd_delete_char_backward(Editor *ed) { return delete_spans(ed, span_char_before); }
static Status cmd_delete_char_forward(Editor *ed) { return delete_spans(ed, span_char_after); }
static Status cmd_delete_word_backward(Editor *ed) { return delete_spans(ed, span_word_before); }
static Status cmd_delete_word_forward(Editor *ed) { return delete_spans(ed, span_word_after); }
static Status cmd_kill_to_line_start(Editor *ed) { return delete_spans(ed, span_to_line_start); }
static Status cmd_kill_to_line_end(Editor *ed) { return delete_spans(ed, span_to_line_end); }
static Status cmd_insert_newline(Editor *ed) { return command_insert_text(ed, S("\n")); }
static Status cmd_insert_tab(Editor *ed) { return command_insert_text(ed, S("\t")); }

// Ends the current undo step without leaving insert mode.
static Status cmd_commit_undo_checkpoint(Editor *ed) {
    return document_commit(ed->doc, ed->now_ms);
}

// --- Rewriting what is selected ----------------------------------------------------

// Replaces each selection with a rewritten copy of itself, keeping it
// selected. `rewrite` appends the new text for one code point.
typedef Status (*RewriteFn)(StrBuf *out, u32 codepoint, const void *arg);

static Status rewrite_selections(Editor *ed, RewriteFn rewrite, const void *arg) {
    const Selection *sel = &ed->doc->selection;
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    isize i;
    if (!edits) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize from = range_from(sel->items[i]), to = range_to(sel->items[i]), at = 0;
        Str old;
        StrBuf out;
        TRY(rope_slice(ed->scratch, ed->doc->text, from, to, &old));
        strbuf_init(&out, ed->scratch);
        while (at < old.len) {
            Utf8Decoded d = utf8_decode(old, at);
            if (d.valid) {
                TRY(rewrite(&out, d.codepoint, arg));
            } else {
                TRY(strbuf_append(&out, (Str){old.ptr + at, d.len})); // leave bad bytes alone
            }
            at += d.len;
        }
        edits[i] = (TextEdit){from, to, strbuf_str(&out)};
    }
    return apply_edits_reselect(ed, edits, sel->len);
}

static Status append_codepoint(StrBuf *out, u32 codepoint) {
    u8 encoded[UTF8_MAX_BYTES];
    isize len;
    TRY(utf8_encode(codepoint, encoded, &len));
    return strbuf_append(out, (Str){encoded, len});
}

static Status rewrite_upper(StrBuf *out, u32 cp, const void *arg) {
    (void)arg;
    return append_codepoint(out, text_to_upper(cp));
}

static Status rewrite_lower(StrBuf *out, u32 cp, const void *arg) {
    (void)arg;
    return append_codepoint(out, text_to_lower(cp));
}

static Status rewrite_switch_case(StrBuf *out, u32 cp, const void *arg) {
    u32 upper = text_to_upper(cp);
    (void)arg;
    return append_codepoint(out, upper != cp ? upper : text_to_lower(cp));
}

// Every character becomes the given one, except line breaks, which stay.
static Status rewrite_with_char(StrBuf *out, u32 cp, const void *arg) {
    const u32 *replacement = arg;
    return append_codepoint(out, cp == '\n' || cp == '\r' ? cp : *replacement);
}

static Status cmd_to_uppercase(Editor *ed) { return rewrite_selections(ed, rewrite_upper, NULL); }
static Status cmd_to_lowercase(Editor *ed) { return rewrite_selections(ed, rewrite_lower, NULL); }
static Status cmd_switch_case(Editor *ed) { return rewrite_selections(ed, rewrite_switch_case, NULL); }

static Status replace_next_key(Editor *ed, Key key) {
    u32 ch = key_as_char(key);
    if (ch == 0) return CX_OK; // cancelled
    return rewrite_selections(ed, rewrite_with_char, &ch);
}

static Status cmd_replace(Editor *ed) {
    ed->next_key = replace_next_key;
    return CX_OK;
}

// --- Whole lines ----------------------------------------------------------------------

// Calls `edit` once for each line the selections touch, in order, and
// applies the replacements it produces. `edit` returns false for no change.
typedef bool (*LineEditFn)(Editor *ed, Rope text, isize line, TextEdit *out);

static Status edit_lines(Editor *ed, LineEditFn edit) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    ARRAY_OF(TextEdit) edits = {0};
    isize i, done_through = -1;
    for (i = 0; i < sel->len; i++) {
        isize line = rope_byte_to_line(text, range_from(sel->items[i]));
        isize last = rope_byte_to_line(text, last_char(text, sel->items[i]));
        if (line <= done_through) line = done_through + 1;
        for (; line <= last; line++) {
            TextEdit e;
            if (edit(ed, text, line, &e)) TRY(ARRAY_PUSH(ed->scratch, &edits, &e));
        }
        if (last > done_through) done_through = last;
    }
    return apply_edits(ed, edits.items, edits.len);
}

static bool line_indent(Editor *ed, Rope text, isize line, TextEdit *out) {
    isize start = rope_line_to_byte(text, line);
    (void)ed;
    if (text_line_end(text, start) == start) return false; // leave empty lines empty
    *out = (TextEdit){start, start, S("\t")};
    return true;
}

// Removes one level of indentation: a tab, or up to a tab's width of spaces.
static bool line_unindent(Editor *ed, Rope text, isize line, TextEdit *out) {
    isize start = rope_line_to_byte(text, line), end = text_line_end(text, start), n = 0;
    if (start < end && rope_byte_at(text, start) == '\t') {
        n = 1;
    } else {
        while (n < ed->tab_width && start + n < end && rope_byte_at(text, start + n) == ' ') n++;
    }
    if (n == 0) return false;
    *out = (TextEdit){start, start + n, {0}};
    return true;
}

static Status repeat_line_edit(Editor *ed, LineEditFn edit) {
    isize i, n = count_or_one(ed);
    for (i = 0; i < n; i++) TRY(edit_lines(ed, edit));
    return CX_OK;
}

static Status cmd_indent(Editor *ed) { return repeat_line_edit(ed, line_indent); }
static Status cmd_unindent(Editor *ed) { return repeat_line_edit(ed, line_unindent); }

// Joins each line the selections touch to the one after it: the line break
// and the indentation that follows become a single space. A selection
// within one line joins that line to the next.
static Status cmd_join_selections(Editor *ed) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    ARRAY_OF(TextEdit) edits = {0};
    isize i, done_through = -1;
    for (i = 0; i < sel->len; i++) {
        isize line = rope_byte_to_line(text, range_from(sel->items[i]));
        isize last = rope_byte_to_line(text, last_char(text, sel->items[i]));
        if (last == line) last = line + 1;
        if (last > text.newlines) last = text.newlines;
        if (line <= done_through) line = done_through + 1;
        for (; line < last; line++) {
            isize end = text_line_end(text, rope_line_to_byte(text, line));
            isize next = rope_line_to_byte(text, line + 1);
            isize resume = motion_first_nonblank(text, next);
            // Nothing follows on the next line: no space is wanted either.
            bool blank_next = resume == text_line_end(text, next);
            TextEdit e = {end, resume, blank_next ? (Str){0} : S(" ")};
            TRY(ARRAY_PUSH(ed->scratch, &edits, &e));
        }
        if (last - 1 > done_through) done_through = last - 1;
    }
    return apply_edits(ed, edits.items, edits.len);
}

// --- History ------------------------------------------------------------------------

static Status history_run(Editor *ed, HistoryMove move) {
    bool stepwise = move == HISTORY_UNDO || move == HISTORY_REDO;
    bool back = move == HISTORY_UNDO || move == HISTORY_EARLIER;
    isize i, n = count_or_one(ed);
    bool moved = false;
    for (i = 0; i < (stepwise ? n : 1); i++) {
        TRY(document_history_move(ed->doc, ed->scratch, ed->now_ms, move, stepwise ? 1 : n,
                                  &moved));
        if (!moved) break;
    }
    if (!moved) {
        editor_message(ed, false,
                       back ? "Already at the oldest change" : "Already at the newest change");
    }
    return CX_OK;
}

static Status cmd_undo(Editor *ed) { return history_run(ed, HISTORY_UNDO); }
static Status cmd_redo(Editor *ed) { return history_run(ed, HISTORY_REDO); }
static Status cmd_earlier(Editor *ed) { return history_run(ed, HISTORY_EARLIER); }
static Status cmd_later(Editor *ed) { return history_run(ed, HISTORY_LATER); }

// ---------------------------------------------------------------------------
// The syntax tree
// ---------------------------------------------------------------------------

// The range a step through the tree leads to, facing the way `r` faces.
// Where the step leads nowhere, `r`.
static Range range_tree_step(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    const SyntaxStep *step = arg;
    isize from, to;
    (void)primary;
    if (!syntax_step(&ed->doc->syntax, *step, range_from(r), range_to(r), &from, &to)) return r;
    return cursor_widen(text, r.head < r.anchor ? range_new(to, from) : range_new(from, to));
}

// Takes every range a step through the tree, `count` times.
static Status tree_step(Editor *ed, SyntaxStep step) {
    isize i, n = count_or_one(ed);
    if (!editor_syntax_ready(ed)) return CX_OK;
    for (i = 0; i < n; i++) TRY(map_ranges(ed, range_tree_step, &step));
    return CX_OK;
}

static Status cmd_expand_selection(Editor *ed) { return tree_step(ed, SYNTAX_PARENT); }
static Status cmd_shrink_selection(Editor *ed) { return tree_step(ed, SYNTAX_FIRST_CHILD); }
static Status cmd_select_next_sibling(Editor *ed) { return tree_step(ed, SYNTAX_NEXT_SIBLING); }
static Status cmd_select_prev_sibling(Editor *ed) { return tree_step(ed, SYNTAX_PREV_SIBLING); }

// The cursor to one end of the node around it.
static Range range_parent_end(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    const bool *to_end = arg;
    isize from, to, pos;
    (void)primary;
    if (!syntax_step(&ed->doc->syntax, SYNTAX_PARENT, range_from(r), range_to(r), &from, &to)) {
        return r;
    }
    pos = *to_end && to > from ? text_prev_grapheme(text, to) : from;
    return cursor_move(text, r, pos, extending(ed));
}

static Status move_parent_end(Editor *ed, bool to_end) {
    if (!editor_syntax_ready(ed)) return CX_OK;
    return map_ranges(ed, range_parent_end, &to_end);
}

static Status cmd_move_parent_node_end(Editor *ed) { return move_parent_end(ed, true); }
static Status cmd_move_parent_node_start(Editor *ed) { return move_parent_end(ed, false); }

// Replaces each range by several nodes of the tree: its node's children,
// or its node and those beside it. A range with none to offer stays.
static Status select_nodes(Editor *ed, SyntaxSet set) {
    const Selection *sel = &ed->doc->selection;
    ARRAY_OF(Range) ranges = {0};
    isize i, k, primary = 0;
    if (!editor_syntax_ready(ed)) return CX_OK;
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        SyntaxSpan *spans;
        isize count;
        TRY(syntax_nodes(&ed->doc->syntax, ed->scratch, set, range_from(r), range_to(r), &spans,
                         &count));
        if (i == sel->primary) primary = ranges.len;
        if (count == 0) TRY(ARRAY_PUSH(ed->scratch, &ranges, &r));
        for (k = 0; k < count; k++) {
            Range node = cursor_widen(ed->doc->text, range_new(spans[k].from, spans[k].to));
            // The main selection stays where it was, if that is among them.
            if (i == sel->primary && spans[k].from == range_from(r) && spans[k].to == range_to(r)) {
                primary = ranges.len;
            }
            TRY(ARRAY_PUSH(ed->scratch, &ranges, &node));
        }
    }
    return editor_select(ed, ranges.items, ranges.len, primary);
}

static Status cmd_select_all_children(Editor *ed) { return select_nodes(ed, SYNTAX_CHILDREN); }
static Status cmd_select_all_siblings(Editor *ed) { return select_nodes(ed, SYNTAX_SIBLINGS); }

// --- Surround: brackets and quotes put round, changed, taken off ------------------

// The opening and closing text a typed character surrounds with: for a
// bracket, the pair it is one of; for anything else, itself both times.
typedef struct Surround {
    u8 open[UTF8_MAX_BYTES];
    u8 close[UTF8_MAX_BYTES];
    isize open_len;
    isize close_len;
} Surround;

static bool surround_for(u32 ch, Surround *out) {
    u32 open, close;
    if (!textobject_delimiters(ch, &open, &close)) open = close = ch;
    return utf8_encode(open, out->open, &out->open_len) == CX_OK &&
           utf8_encode(close, out->close, &out->close_len) == CX_OK;
}

static Status surround_add_next_key(Editor *ed, Key key) {
    const Selection *sel = &ed->doc->selection;
    u32 ch = key_as_char(key);
    Surround with;
    TextEdit *edits;
    Range *ranges;
    isize i, n = 0, shift = 0;

    if (ch == 0 || ch == '\n' || ch == '\t') return CX_OK; // Escape and the like: cancel
    if (!surround_for(ch, &with)) return CX_OK;
    edits = ARENA_ARRAY(ed->scratch, TextEdit, 2 * sel->len);
    ranges = ARENA_ARRAY(ed->scratch, Range, sel->len);
    if (!edits || !ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize from = range_from(sel->items[i]), to = range_to(sel->items[i]);
        Str open = {with.open, with.open_len}, close = {with.close, with.close_len};
        // Where one range ends and the next begins at the same place, the
        // closing of the one and the opening of the other go in together.
        if (n > 0 && edits[n - 1].from == from) {
            TRY(str_concat(ed->scratch, edits[n - 1].text, open, &edits[n - 1].text));
        } else {
            edits[n++] = (TextEdit){from, from, open};
        }
        edits[n++] = (TextEdit){to, to, close};
        // Afterwards each range holds what it held and what was put round it.
        ranges[i] = range_new(from + shift, to + shift + with.open_len + with.close_len);
        if (sel->items[i].head < sel->items[i].anchor) {
            ranges[i] = range_new(ranges[i].head, ranges[i].anchor);
        }
        shift += with.open_len + with.close_len;
    }
    return apply_edits_select(ed, edits, n, ranges, sel->len);
}

static Status cmd_surround_add(Editor *ed) {
    ed->next_key = surround_add_next_key;
    return CX_OK;
}

// One delimiter of a pair that is to be changed or taken off.
typedef struct SurroundMark {
    isize pos;
    bool closing;
} SurroundMark;

static int by_mark_pos(const void *a, const void *b, void *ctx) {
    const SurroundMark *x = a, *y = b;
    (void)ctx;
    return x->pos < y->pos ? -1 : x->pos > y->pos;
}

// Finds the pair of `ch` around each range ('m' for whichever bracket is
// innermost) and replaces its two delimiters by `with`, or by nothing if
// `with` is NULL. Two ranges in the same pair change it once.
static Status surround_change(Editor *ed, u32 ch, const Surround *with) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    SurroundMark *marks = ARENA_ARRAY(ed->scratch, SurroundMark, 2 * sel->len);
    TextEdit *edits;
    isize i, count = 0, n = 0;
    u32 open = 0, close = 0;

    if (!marks) return CX_ERR_OOM;
    if (ch != 'm' && !textobject_delimiters(ch, &open, &close)) {
        editor_message(ed, true, "That is not a bracket or a quote");
        return CX_OK;
    }
    for (i = 0; i < sel->len; i++) {
        isize from = range_from(sel->items[i]), to = range_to(sel->items[i]);
        bool found = ch == 'm' ? textobject_any_pair(text, from, to, true, &from, &to)
                               : textobject_pair(text, from, to, open, close, true, &from, &to);
        if (!found) continue;
        marks[count++] = (SurroundMark){from, false};
        marks[count++] = (SurroundMark){to - 1, true};
    }
    if (count == 0) {
        editor_message(ed, true, "No such pair around the selection");
        return CX_OK;
    }
    sort_array(marks, count, sizeof marks[0], by_mark_pos, NULL);
    edits = ARENA_ARRAY(ed->scratch, TextEdit, count);
    if (!edits) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        Str put = {0};
        if (i > 0 && marks[i].pos == marks[i - 1].pos) continue; // the same pair again
        if (with && marks[i].closing) put = (Str){with->close, with->close_len};
        if (with && !marks[i].closing) put = (Str){with->open, with->open_len};
        edits[n++] = (TextEdit){marks[i].pos, marks[i].pos + 1, put};
    }
    return apply_edits(ed, edits, n);
}

static Status surround_delete_next_key(Editor *ed, Key key) {
    u32 ch = key_as_char(key);
    if (ch == 0) return CX_OK; // Escape and the like: cancel
    return surround_change(ed, ch, NULL);
}

static Status cmd_surround_delete(Editor *ed) {
    ed->next_key = surround_delete_next_key;
    return CX_OK;
}

// The second key of a replacement: what to put in place of the pair the
// first key named.
static Status surround_replace_with_key(Editor *ed, Key key) {
    u32 ch = key_as_char(key);
    Surround with;
    if (ch == 0 || !surround_for(ch, &with)) return CX_OK;
    return surround_change(ed, ed->surround_from, &with);
}

static Status surround_replace_next_key(Editor *ed, Key key) {
    u32 ch = key_as_char(key);
    if (ch == 0) return CX_OK;
    ed->surround_from = ch;
    ed->next_key = surround_replace_with_key;
    return CX_OK;
}

static Status cmd_surround_replace(Editor *ed) {
    ed->next_key = surround_replace_next_key;
    return CX_OK;
}

// --- Text objects: a function, a type, a parameter, a comment ---------------------

// The tree up to date and the language's text objects to hand; if not,
// the reason is in the message line.
static bool objects_ready(Editor *ed) {
    if (!editor_syntax_ready(ed)) return false;
    if (syntax_has_objects(&ed->doc->syntax)) return true;
    editor_message(ed, true, "No text objects are known for this language");
    return false;
}

// Which object a key stands for after "m a" and "m i". False for a key
// that stands for none.
static bool object_for_key(Key key, LanguageObject *out) {
    *out = LANGUAGE_OBJECT_FUNCTION;
    switch (key_as_char(key)) {
    case 'f': *out = LANGUAGE_OBJECT_FUNCTION; return true;
    case 't': *out = LANGUAGE_OBJECT_CLASS; return true;
    case 'a': *out = LANGUAGE_OBJECT_PARAMETER; return true;
    case 'c': *out = LANGUAGE_OBJECT_COMMENT; return true;
    case 'T': *out = LANGUAGE_OBJECT_TEST; return true;
    default: return false;
    }
}

typedef struct ObjectAsk {
    LanguageObject object;
    bool inside;
} ObjectAsk;

// The object the range lies in, facing the way the range faces. Where it
// lies in none, the range.
static Range range_object(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    const ObjectAsk *ask = arg;
    isize from, to;
    (void)primary;
    if (!syntax_object_around(&ed->doc->syntax, ask->object, ask->inside, range_from(r),
                              range_to(r), &from, &to)) {
        return r;
    }
    return cursor_widen(text, r.head < r.anchor ? range_new(to, from) : range_new(from, to));
}

// The objects that need no syntax tree (core/textobject.h): a word, a
// paragraph, what is between brackets or quotes.
typedef struct PlainAsk {
    u32 key; // 'w', 'W', 'p', 'm', or a bracket or quote
    bool inside;
} PlainAsk;

static Range range_plain_object(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    const PlainAsk *ask = arg;
    isize from = range_from(r), to = range_to(r), pos = cursor_pos(text, r);
    u32 open = 0, close = 0;
    bool found;
    (void)ed;
    (void)primary;
    switch (ask->key) {
    case 'w': found = textobject_word(text, pos, false, !ask->inside, &from, &to); break;
    case 'W': found = textobject_word(text, pos, true, !ask->inside, &from, &to); break;
    case 'p': found = textobject_paragraph(text, pos, !ask->inside, &from, &to); break;
    case 'm': found = textobject_any_pair(text, from, to, !ask->inside, &from, &to); break;
    default:
        found = textobject_delimiters(ask->key, &open, &close) &&
                textobject_pair(text, from, to, open, close, !ask->inside, &from, &to);
        break;
    }
    // A selection that is already the whole pair is asking for the next
    // one out: look again from one character wider on each side.
    if (found && !ask->inside && from == range_from(r) && to == range_to(r) && to - from > 1 &&
        from > 0 && to < text.len) {
        isize wide_from = from - 1, wide_to = to + 1;
        if (ask->key == 'm') {
            found = textobject_any_pair(text, wide_from, wide_to, true, &from, &to);
        } else if (textobject_delimiters(ask->key, &open, &close)) {
            found = textobject_pair(text, wide_from, wide_to, open, close, true, &from, &to);
        }
    }
    // Nothing between a pair with nothing in it: the range stays.
    if (!found || to <= from) return r;
    return r.head < r.anchor ? range_new(to, from) : range_new(from, to);
}

static Status select_object(Editor *ed, Key key, bool inside) {
    ObjectAsk ask = {LANGUAGE_OBJECT_FUNCTION, inside};
    PlainAsk plain = {key_as_char(key), inside};
    u32 open, close;
    if (plain.key == 0) return CX_OK; // Escape, or any other non-character: cancel
    if (plain.key == 'w' || plain.key == 'W' || plain.key == 'p' || plain.key == 'm' ||
        textobject_delimiters(plain.key, &open, &close)) {
        return map_ranges(ed, range_plain_object, &plain);
    }
    if (!object_for_key(key, &ask.object)) {
        editor_message(ed, true, "No text object goes by that key (w W p m ( [ { < \" ' ` f t a c T)");
        return CX_OK;
    }
    if (!objects_ready(ed)) return CX_OK;
    return map_ranges(ed, range_object, &ask);
}

static Status object_around_next_key(Editor *ed, Key key) { return select_object(ed, key, false); }
static Status object_inside_next_key(Editor *ed, Key key) { return select_object(ed, key, true); }

static Status cmd_select_textobject_around(Editor *ed) {
    ed->next_key = object_around_next_key;
    return CX_OK;
}

static Status cmd_select_textobject_inside(Editor *ed) {
    ed->next_key = object_inside_next_key;
    return CX_OK;
}

typedef struct ObjectGo {
    LanguageObject object;
    bool forward;
} ObjectGo;

// The next object after the cursor (or the one before), selected: facing
// forward when gone to forward, backward when backward, so that the cursor
// is at the end reached first. Extending keeps the anchor where it was.
static Range range_object_next(Editor *ed, Rope text, Range r, bool primary, const void *arg) {
    const ObjectGo *go = arg;
    isize from, to;
    (void)primary;
    // From where the range starts, not from the cursor: with an object
    // selected, "the one before" is then before it, not itself again.
    if (!syntax_object_next(&ed->doc->syntax, go->object, go->forward, range_from(r), text.len,
                            &from, &to)) {
        return r;
    }
    if (extending(ed)) return cursor_move(text, r, from, true);
    return cursor_widen(text, go->forward ? range_new(from, to) : range_new(to, from));
}

static Status goto_object(Editor *ed, LanguageObject object, bool forward) {
    ObjectGo go = {object, forward};
    isize i, n = count_or_one(ed);
    if (!objects_ready(ed)) return CX_OK;
    TRY(editor_record_jump(ed));
    for (i = 0; i < n; i++) TRY(map_ranges(ed, range_object_next, &go));
    return CX_OK;
}

static Status cmd_goto_next_function(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_FUNCTION, true); }
static Status cmd_goto_prev_function(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_FUNCTION, false); }
static Status cmd_goto_next_class(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_CLASS, true); }
static Status cmd_goto_prev_class(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_CLASS, false); }
static Status cmd_goto_next_parameter(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_PARAMETER, true); }
static Status cmd_goto_prev_parameter(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_PARAMETER, false); }
static Status cmd_goto_next_comment(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_COMMENT, true); }
static Status cmd_goto_prev_comment(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_COMMENT, false); }
static Status cmd_goto_next_test(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_TEST, true); }
static Status cmd_goto_prev_test(Editor *ed) { return goto_object(ed, LANGUAGE_OBJECT_TEST, false); }

// ---------------------------------------------------------------------------
// Diagnostics and language servers
// ---------------------------------------------------------------------------

// Selects what a diagnostic is about (its first character, if it is about
// none) as the only selection, having recorded where the cursor was.
static Status select_diagnostic(Editor *ed, const Diagnostic *said) {
    Rope text = ed->doc->text;
    Range where = said->to > said->from ? range_new(said->from, said->to) : range_point(said->from);
    TRY(editor_record_jump(ed));
    where = cursor_widen(text, where);
    return editor_select(ed, &where, 1, 0);
}

static Status goto_diagnostic(Editor *ed, bool backward) {
    const Diagnostics *list = &ed->doc->diagnostics;
    isize at = range_from(selection_primary(&ed->doc->selection));
    const Diagnostic *said;
    isize n = count_or_one(ed);
    if (list->count == 0) {
        editor_message(ed, false, "Nothing is said to be wrong with this file");
        return CX_OK;
    }
    do {
        said = diagnostics_next(list, at, backward);
        at = said->from;
    } while (--n > 0);
    return select_diagnostic(ed, said);
}

static Status cmd_goto_next_diagnostic(Editor *ed) { return goto_diagnostic(ed, false); }
static Status cmd_goto_prev_diagnostic(Editor *ed) { return goto_diagnostic(ed, true); }

static Status goto_diagnostic_end(Editor *ed, bool last) {
    const Diagnostics *list = &ed->doc->diagnostics;
    if (list->count == 0) {
        editor_message(ed, false, "Nothing is said to be wrong with this file");
        return CX_OK;
    }
    return select_diagnostic(ed, &list->items[last ? list->count - 1 : 0]);
}

static Status cmd_goto_first_diagnostic(Editor *ed) { return goto_diagnostic_end(ed, false); }
static Status cmd_goto_last_diagnostic(Editor *ed) { return goto_diagnostic_end(ed, true); }

static Status cmd_goto_definition(Editor *ed) {
    return language_servers_goto(ed, LSP_LOCATION_DEFINITION);
}
static Status cmd_goto_declaration(Editor *ed) {
    return language_servers_goto(ed, LSP_LOCATION_DECLARATION);
}
static Status cmd_goto_type_definition(Editor *ed) {
    return language_servers_goto(ed, LSP_LOCATION_TYPE_DEFINITION);
}
static Status cmd_goto_implementation(Editor *ed) {
    return language_servers_goto(ed, LSP_LOCATION_IMPLEMENTATION);
}
static Status cmd_goto_reference(Editor *ed) {
    return language_servers_goto(ed, LSP_LOCATION_REFERENCES);
}

static Status accept_diagnostic(Editor *ed, const PickerItem *item) {
    const Diagnostics *list = &ed->doc->diagnostics;
    // A new list may have come while the picker was open.
    if (item->data < 0 || item->data >= list->count) return CX_OK;
    return select_diagnostic(ed, &list->items[item->data]);
}

// Every diagnostic of the document, in a picker: "line:column severity
// message".
static Status cmd_diagnostics_picker(Editor *ed) {
    static const char *const KIND[DIAGNOSTIC_SEVERITY_COUNT] = {"error", "warning", "info", "hint"};
    const Diagnostics *list = &ed->doc->diagnostics;
    Rope text = ed->doc->text;
    StrBuf line;
    isize i, k;
    TRY(picker_begin(&ed->picker, "Diagnostics", accept_diagnostic));
    strbuf_init(&line, ed->scratch);
    for (i = 0; i < list->count; i++) {
        const Diagnostic *said = &list->items[i];
        isize row = rope_byte_to_line(text, said->from);
        strbuf_clear(&line);
        TRY(strbuf_appendf(&line, "%d:%d %s ", (int)row + 1,
                           (int)(said->from - rope_line_to_byte(text, row)) + 1,
                           KIND[said->severity]));
        // One line: the message's own line breaks become spaces.
        for (k = 0; k < said->message.len; k++) {
            u8 c = said->message.ptr[k];
            TRY(strbuf_append_byte(&line, c < ' ' ? (u8)' ' : c));
        }
        TRY(picker_add(&ed->picker, strbuf_str(&line), (i64)i));
    }
    return editor_open_picker(ed, "Nothing is said to be wrong with this file");
}

// ---------------------------------------------------------------------------
// Pickers
// ---------------------------------------------------------------------------

// --- The keys of an open picker ----------------------------------------------------

// A page is the list as drawn; the same sum as in editor_render.
static isize picker_page(const Editor *ed) {
    i32 view_height = editor_view_height(ed);
    isize rows = picker_list_rows(view_height - (view_height >= 12 ? 2 : 0));
    return rows > 1 ? rows - 1 : 1;
}

// Moves the selection, in the list as it is for what has been typed so far
// (typing alone does not bring it up to date: see picker_filter).
static Status picker_step(Editor *ed, isize by) {
    TRY(picker_filter(&ed->picker));
    picker_move(&ed->picker, by);
    return CX_OK;
}

static Status cmd_picker_next(Editor *ed) {
    return picker_step(ed, 1);
}

static Status cmd_picker_previous(Editor *ed) {
    return picker_step(ed, -1);
}

static Status cmd_picker_page_down(Editor *ed) {
    return picker_step(ed, picker_page(ed));
}

static Status cmd_picker_page_up(Editor *ed) {
    return picker_step(ed, -picker_page(ed));
}

// Further than any list is long: a picker holds fewer items than an i32.
static Status cmd_picker_first(Editor *ed) {
    return picker_step(ed, -(isize)INT32_MAX);
}

static Status cmd_picker_last(Editor *ed) {
    return picker_step(ed, (isize)INT32_MAX);
}

static Status cmd_picker_cancel(Editor *ed) {
    editor_close_picker(ed);
    return CX_OK;
}

// Closes the picker and hands the chosen item to whoever opened it. With
// nothing matching there is nothing to choose, and the picker stays.
static Status cmd_picker_accept(Editor *ed) {
    const PickerItem *chosen;
    PickerAcceptFn accept = ed->picker.accept;
    PickerItem item;
    // What was typed just before counts: "abc" and enter in one burst picks
    // the best match for "abc", not what was on screen.
    TRY(picker_filter(&ed->picker));
    chosen = picker_selected(&ed->picker);
    if (!chosen || ed->mode != MODE_PICKER) return CX_OK;
    // A copy: what the choice leads to may open another picker over this one.
    item.data = chosen->data;
    TRY(str_copy(ed->scratch, chosen->text, &item.text));
    editor_close_picker(ed);
    return accept ? accept(ed, &item) : CX_OK;
}

// Removes the last character typed; backing out of an empty query leaves.
static Status cmd_picker_delete_char(Editor *ed) {
    Picker *p = &ed->picker;
    if (p->query_len == 0) return cmd_picker_cancel(ed);
    p->query_len = utf8_prev((Str){p->query, p->query_len}, p->query_len);
    return CX_OK;
}

static Status cmd_picker_clear(Editor *ed) {
    ed->picker.query_len = 0;
    return CX_OK;
}

// --- Things to pick ------------------------------------------------------------------

// The files of the project, and the files below the current directory.
static Status cmd_file_picker(Editor *ed) {
    return file_picker_open(ed, (Str){0}, true);
}

static Status cmd_file_picker_in_current_directory(Editor *ed) {
    return file_picker_open(ed, (Str){0}, false);
}

static Status show_picked_buffer(Editor *ed, const PickerItem *item) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        if (ed->buffers[i]->id == (i32)item->data) {
            TRY(editor_record_jump(ed));
            return editor_show_buffer(ed, ed->buffers[i]);
        }
    }
    return CX_OK; // closed in the meantime
}

// The open buffers: the one last shown first, since that is the one most
// often wanted, then the rest in order, and the current one last.
static Status cmd_buffer_picker(Editor *ed) {
    isize pass, i;
    TRY(picker_begin(&ed->picker, "Buffers", show_picked_buffer));
    for (pass = 0; pass < 3; pass++) {
        for (i = 0; i < ed->buffer_count; i++) {
            const Buffer *b = ed->buffers[i];
            isize rank = 1;
            if (b == ed->last_buffer) {
                rank = 0;
            } else if (b == ed->buffer) {
                rank = 2;
            }
            Str name = editor_buffer_name(b);
            StrBuf line;
            if (rank != pass) continue;
            strbuf_init(&line, ed->scratch);
            TRY(strbuf_appendf(&line, "%.*s%s", (int)name.len, (const char *)name.ptr,
                               document_is_modified(&b->doc) ? " [+]" : ""));
            TRY(picker_add(&ed->picker, strbuf_str(&line), b->id));
        }
    }
    return editor_open_picker(ed, "No buffers");
}

// ---------------------------------------------------------------------------
// Macros and repeat
// ---------------------------------------------------------------------------

// Where a macro goes when no register is chosen for it.
#define REGISTER_MACRO '@'

// Starts recording keys, or stops and puts what was recorded in a register
// as text: the keys in key notation, separated by spaces. A macro can then
// be pasted, edited and yanked back like any other text.
static Status cmd_record_macro(Editor *ed) {
    char label[24];
    StrBuf text;
    Str value;
    isize len;

    if (!ed->macro_recording) {
        ed->macro_register = ed->register_name ? ed->register_name : REGISTER_MACRO;
        ed->macro.len = 0;
        ed->macro_recording = true;
        editor_message(ed, false, "Recording to %s; the same key stops",
                       register_label(ed->macro_register, label));
        return CX_OK;
    }
    ed->macro_recording = false;
    // The keys that ran this command were recorded too; they are not part
    // of the macro.
    len = ed->macro.len - ed->pending_count;
    if (len < 0) len = 0;
    strbuf_init(&text, ed->scratch);
    TRY(key_format_sequence(ed->macro.items, len, &text));
    value = strbuf_str(&text);
    TRY(register_write(ed, ed->macro_register, &value, 1));
    editor_message(ed, false, "Recorded %d key%s to %s", (int)len, len == 1 ? "" : "s",
                   register_label(ed->macro_register, label));
    return CX_OK;
}

// Presses the keys held, as text, in a register.
static Status cmd_replay_macro(Editor *ed) {
    u32 name = ed->register_name ? ed->register_name : REGISTER_MACRO;
    char label[24];
    ARRAY_OF(Key) keys = {0};
    const Str *values;
    isize count, at = 0;
    Str text;
    bool some;

    if (ed->macro_recording && name == ed->macro_register) {
        editor_message(ed, true, "Still recording to %s", register_label(name, label));
        return CX_OK;
    }
    // A macro that replayed itself would never end, and one that replays
    // another can do so through it; neither is allowed.
    if (ed->replaying) {
        editor_message(ed, true, "A macro cannot replay a macro");
        return CX_OK;
    }
    TRY(register_read_some(ed, name, &values, &count, &some));
    if (!some) return CX_OK;
    text = values[0];
    while (at < text.len) {
        isize start;
        Key key;
        while (at < text.len && (text.ptr[at] == ' ' || is_line_break(text.ptr[at]))) at++;
        start = at;
        while (at < text.len && text.ptr[at] != ' ' && !is_line_break(text.ptr[at])) at++;
        if (at == start) break;
        if (key_parse((Str){text.ptr + start, at - start}, &key) != CX_OK) {
            editor_message(ed, true, "%s does not hold keys: '%.*s' is not one",
                           register_label(name, label), (int)(at - start),
                           (const char *)text.ptr + start);
            return CX_OK;
        }
        TRY(ARRAY_PUSH(ed->scratch, &keys, &key));
    }
    return editor_replay_keys(ed, keys.items, keys.len, count_or_one(ed));
}

// Does again what the last stay in insert mode did: the command that began
// it and everything typed until it ended.
static Status cmd_repeat_last_insert(Editor *ed) {
    if (ed->insert.len == 0 || ed->insert_open) return CX_OK;
    return editor_replay_keys(ed, ed->insert.items, ed->insert.len, count_or_one(ed));
}

// ---------------------------------------------------------------------------
// Not there yet
// ---------------------------------------------------------------------------

// For unbinding a key in configuration: a binding that does nothing.
static Status cmd_no_op(Editor *ed) {
    (void)ed;
    return CX_OK;
}

// Bound to the keys of features that do not exist yet, so that pressing one
// says so instead of doing nothing, or something else.
static Status cmd_not_implemented(Editor *ed) {
    StrBuf keys;
    strbuf_init(&keys, ed->scratch);
    TRY(key_format_sequence(ed->pending_keys, ed->pending_count, &keys));
    editor_message(ed, true, "%.*s is not implemented yet", (int)keys.len, (const char *)keys.ptr);
    return CX_OK;
}

// ---------------------------------------------------------------------------
// The table
// ---------------------------------------------------------------------------

static const Command COMMANDS[] = {
    // Movement
    {"move_left", cmd_move_left, "Move left"},
    {"move_right", cmd_move_right, "Move right"},
    {"move_up", cmd_move_up, "Move up"},
    {"move_down", cmd_move_down, "Move down"},
    {"next_word_start", cmd_next_word_start, "Select to the start of the next word"},
    {"prev_word_start", cmd_prev_word_start, "Select to the start of the previous word"},
    {"next_word_end", cmd_next_word_end, "Select to the end of the next word"},
    {"next_long_word_start", cmd_next_long_word_start, "Select to the start of the next WORD"},
    {"prev_long_word_start", cmd_prev_long_word_start, "Select to the start of the previous WORD"},
    {"next_long_word_end", cmd_next_long_word_end, "Select to the end of the next WORD"},
    {"find_next_char", cmd_find_next_char, "Select to the next occurrence of a character"},
    {"find_till_char", cmd_find_till_char, "Select to just before the next occurrence of a character"},
    {"find_prev_char", cmd_find_prev_char, "Select to the previous occurrence of a character"},
    {"till_prev_char", cmd_till_prev_char, "Select to just after the previous occurrence of a character"},
    {"repeat_last_motion", cmd_repeat_last_motion, "Repeat the last find-character movement"},
    {"match_brackets", cmd_match_brackets, "Go to the matching bracket"},
    {"goto_line_start", cmd_goto_line_start, "Go to the start of the line"},
    {"goto_line_end", cmd_goto_line_end, "Go to the end of the line"},
    {"goto_first_nonblank", cmd_goto_first_nonblank, "Go to the first non-blank character of the line"},
    {"goto_file_start", cmd_goto_file_start, "Go to the first line, or to the line given as a count"},
    {"goto_last_line", cmd_goto_last_line, "Go to the last line"},
    {"goto_line", cmd_goto_line, "Go to the line given as a count, or to the last line"},
    {"goto_column", cmd_goto_column, "Go to the column given as a count"},
    {"goto_window_top", cmd_goto_window_top, "Go to the first line on screen"},
    {"goto_window_center", cmd_goto_window_center, "Go to the middle line on screen"},
    {"goto_window_bottom", cmd_goto_window_bottom, "Go to the last line on screen"},
    // Scrolling
    {"page_up", cmd_page_up, "Move a screenful up"},
    {"page_down", cmd_page_down, "Move a screenful down"},
    {"half_page_up", cmd_half_page_up, "Move half a screenful up"},
    {"half_page_down", cmd_half_page_down, "Move half a screenful down"},
    {"align_view_center", cmd_align_view_center, "Scroll so the cursor's line is in the middle of the screen"},
    {"align_view_top", cmd_align_view_top, "Scroll so the cursor's line is at the top of the screen"},
    {"align_view_bottom", cmd_align_view_bottom, "Scroll so the cursor's line is at the bottom of the screen"},
    {"scroll_up", cmd_scroll_up, "Scroll the view up a line"},
    {"scroll_down", cmd_scroll_down, "Scroll the view down a line"},
    // Selection
    {"collapse_selection", cmd_collapse_selection, "Shrink each selection to its cursor"},
    {"flip_selections", cmd_flip_selections, "Swap the cursor and anchor of each selection"},
    {"ensure_selections_forward", cmd_ensure_selections_forward, "Make every selection run forwards"},
    {"extend_line_below", cmd_extend_line_below, "Select whole lines, extending by a line each time"},
    {"extend_to_line_bounds", cmd_extend_to_line_bounds, "Extend each selection to whole lines"},
    {"shrink_to_line_bounds", cmd_shrink_to_line_bounds, "Shrink each selection to the whole lines inside it"},
    {"select_all", cmd_select_all, "Select the whole document"},
    {"keep_primary_selection", cmd_keep_primary_selection, "Drop every selection but the primary"},
    {"remove_primary_selection", cmd_remove_primary_selection, "Drop the primary selection"},
    {"rotate_selections_forward", cmd_rotate_selections_forward, "Make the next selection the primary"},
    {"rotate_selections_backward", cmd_rotate_selections_backward, "Make the previous selection the primary"},
    {"merge_selections", cmd_merge_selections, "Merge all selections into one"},
    {"split_selection_on_newline", cmd_split_selection_on_newline, "Split each selection into one per line"},
    {"trim_selections", cmd_trim_selections, "Trim blank space from the ends of each selection"},
    {"copy_selection_on_next_line", cmd_copy_selection_on_next_line, "Add a copy of each selection on the next line"},
    {"copy_selection_on_prev_line", cmd_copy_selection_on_prev_line, "Add a copy of each selection on the previous line"},
    {"select_mode", cmd_select_mode, "Toggle select mode, in which movement extends the selection"},
    // Modes
    {"insert_mode", cmd_insert_mode, "Insert before the selection"},
    {"append_mode", cmd_append_mode, "Insert after the selection"},
    {"insert_at_line_start", cmd_insert_at_line_start, "Insert at the first non-blank character of the line"},
    {"append_at_line_end", cmd_append_at_line_end, "Insert at the end of the line"},
    {"open_below", cmd_open_below, "Open a new line below and insert there"},
    {"open_above", cmd_open_above, "Open a new line above and insert there"},
    {"normal_mode", cmd_normal_mode, "Return to normal mode; in normal mode, drop the selection"},
    {"command_mode", cmd_command_mode, "Type a command"},
    {"goto_next_buffer", cmd_goto_next_buffer, "Show the next buffer"},
    {"goto_previous_buffer", cmd_goto_previous_buffer, "Show the previous buffer"},
    {"goto_last_accessed_file", cmd_goto_last_accessed_file, "Show the buffer that was shown before this one"},
    {"jump_backward", cmd_jump_backward, "Go back to the place before the last jump"},
    {"jump_forward", cmd_jump_forward, "Go forward again after going back"},
    {"save_selection", cmd_save_selection, "Record the selection as a place to come back to"},
    {"select_textobject_around", cmd_select_textobject_around,
     "Select around a text object: then w W (word), p (paragraph), a bracket or quote, m (nearest "
     "brackets), f (function), t (type), a (parameter), c (comment), T (test)"},
    {"select_textobject_inside", cmd_select_textobject_inside,
     "Select inside a text object: then the same keys as around"},
    {"surround_add", cmd_surround_add,
     "Put a pair round each selection: then the bracket, quote or other character"},
    {"surround_delete", cmd_surround_delete,
     "Take off the pair around each selection: then its bracket or quote, or m for the nearest"},
    {"surround_replace", cmd_surround_replace,
     "Change the pair around each selection: then its bracket or quote (or m), then the new one"},
    {"goto_next_function", cmd_goto_next_function, "Go to the next function"},
    {"goto_prev_function", cmd_goto_prev_function, "Go to the previous function"},
    {"goto_next_class", cmd_goto_next_class, "Go to the next type definition"},
    {"goto_prev_class", cmd_goto_prev_class, "Go to the previous type definition"},
    {"goto_next_parameter", cmd_goto_next_parameter, "Go to the next parameter or argument"},
    {"goto_prev_parameter", cmd_goto_prev_parameter, "Go to the previous parameter or argument"},
    {"goto_next_comment", cmd_goto_next_comment, "Go to the next comment"},
    {"goto_prev_comment", cmd_goto_prev_comment, "Go to the previous comment"},
    {"goto_next_test", cmd_goto_next_test, "Go to the next test"},
    {"goto_prev_test", cmd_goto_prev_test, "Go to the previous test"},
    {"goto_next_diagnostic", cmd_goto_next_diagnostic,
     "Select the next thing the language server says is wrong, going round the end"},
    {"goto_prev_diagnostic", cmd_goto_prev_diagnostic,
     "Select the previous thing the language server says is wrong, going round the start"},
    {"goto_first_diagnostic", cmd_goto_first_diagnostic,
     "Select the first thing the language server says is wrong"},
    {"goto_last_diagnostic", cmd_goto_last_diagnostic,
     "Select the last thing the language server says is wrong"},
    {"diagnostics_picker", cmd_diagnostics_picker,
     "Choose from what the language server says is wrong with this file"},
    {"goto_definition", cmd_goto_definition,
     "Go to where the thing under the cursor is defined (asks the language server)"},
    {"goto_declaration", cmd_goto_declaration,
     "Go to where the thing under the cursor is declared (asks the language server)"},
    {"goto_type_definition", cmd_goto_type_definition,
     "Go to where the type of the thing under the cursor is defined (asks the language server)"},
    {"goto_implementation", cmd_goto_implementation,
     "Go to what implements the thing under the cursor (asks the language server)"},
    {"goto_reference", cmd_goto_reference,
     "Go to where the thing under the cursor is used (asks the language server)"},
    {"expand_selection", cmd_expand_selection, "Grow each selection to the syntax node around it"},
    {"shrink_selection", cmd_shrink_selection,
     "Shrink each selection to the first syntax node inside it"},
    {"select_next_sibling", cmd_select_next_sibling, "Select the syntax node after this one"},
    {"select_prev_sibling", cmd_select_prev_sibling, "Select the syntax node before this one"},
    {"select_all_siblings", cmd_select_all_siblings,
     "Select each syntax node beside this one, and this one"},
    {"select_all_children", cmd_select_all_children, "Select each syntax node inside this one"},
    {"move_parent_node_end", cmd_move_parent_node_end,
     "Go to the end of the syntax node around the cursor"},
    {"move_parent_node_start", cmd_move_parent_node_start,
     "Go to the start of the syntax node around the cursor"},
    {"record_macro", cmd_record_macro, "Start recording keys, or stop and keep them in a register"},
    {"replay_macro", cmd_replay_macro, "Press the keys kept in a register"},
    {"repeat_last_insert", cmd_repeat_last_insert, "Do again what the last insertion did"},
    {"file_picker", cmd_file_picker, "Choose a file of the project to open"},
    {"file_picker_in_current_directory", cmd_file_picker_in_current_directory,
     "Choose a file below the current directory to open"},
    {"buffer_picker", cmd_buffer_picker, "Choose an open buffer to show"},
    {"picker_next", cmd_picker_next, "Picker: move to the next item"},
    {"picker_previous", cmd_picker_previous, "Picker: move to the previous item"},
    {"picker_page_down", cmd_picker_page_down, "Picker: move down a page"},
    {"picker_page_up", cmd_picker_page_up, "Picker: move up a page"},
    {"picker_first", cmd_picker_first, "Picker: move to the first item"},
    {"picker_last", cmd_picker_last, "Picker: move to the last item"},
    {"picker_accept", cmd_picker_accept, "Picker: choose the selected item"},
    {"picker_cancel", cmd_picker_cancel, "Picker: close without choosing"},
    {"picker_delete_char", cmd_picker_delete_char, "Picker: delete the last character typed"},
    {"picker_clear", cmd_picker_clear, "Picker: clear what has been typed"},
    {"search", cmd_search, "Search forward for a regular expression"},
    {"global_search", cmd_global_search,
     "Search every file below the current directory for a regular expression"},
    {"rsearch", cmd_rsearch, "Search backward for a regular expression"},
    {"search_next", cmd_search_next, "Go to the next match; in select mode, add it"},
    {"search_prev", cmd_search_prev, "Go to the previous match; in select mode, add it"},
    {"search_selection", cmd_search_selection, "Search for the selected text"},
    {"search_selection_detect_word_boundaries", cmd_search_selection_words,
     "Search for the selected text, as whole words where it is whole words"},
    {"select_regex", cmd_select_regex, "Select every match of a pattern inside the selections"},
    {"split_selection", cmd_split_selection, "Split the selections at every match of a pattern"},
    {"keep_selections", cmd_keep_selections, "Keep only the selections that match a pattern"},
    {"remove_selections", cmd_remove_selections, "Drop the selections that match a pattern"},
    {"prompt_accept", cmd_prompt_accept, "Run what has been typed on the command line"},
    {"prompt_cancel", cmd_prompt_cancel, "Leave the command line without running anything"},
    {"prompt_delete_char", cmd_prompt_delete_char, "Delete the last character on the command line"},
    {"prompt_clear", cmd_prompt_clear, "Clear the command line"},
    // Editing
    {"delete_selection", cmd_delete_selection, "Delete the selection, yanking it"},
    {"delete_selection_noyank", cmd_delete_selection_noyank, "Delete the selection without yanking it"},
    {"change_selection", cmd_change_selection, "Delete the selection, yanking it, and insert in its place"},
    {"change_selection_noyank", cmd_change_selection_noyank, "Delete the selection without yanking it and insert in its place"},
    {"replace", cmd_replace, "Replace every selected character with one character"},
    {"replace_with_yanked", cmd_replace_with_yanked, "Replace the selection with the yanked text"},
    {"switch_case", cmd_switch_case, "Switch the case of the selection"},
    {"to_lowercase", cmd_to_lowercase, "Make the selection lower case"},
    {"to_uppercase", cmd_to_uppercase, "Make the selection upper case"},
    {"indent", cmd_indent, "Indent the selected lines"},
    {"unindent", cmd_unindent, "Unindent the selected lines"},
    {"join_selections", cmd_join_selections, "Join the selected lines"},
    {"yank", cmd_yank, "Yank the selection"},
    {"paste_after", cmd_paste_after, "Paste after the selection"},
    {"paste_before", cmd_paste_before, "Paste before the selection"},
    {"select_register", cmd_select_register, "Choose the register the next command uses"},
    {"insert_register", cmd_insert_register, "Insert the contents of a register"},
    {"yank_to_clipboard", cmd_yank_to_clipboard, "Yank the selections to the system clipboard"},
    {"yank_main_selection_to_clipboard", cmd_yank_main_selection_to_clipboard,
     "Yank the primary selection to the system clipboard"},
    {"paste_clipboard_after", cmd_paste_clipboard_after, "Paste the system clipboard after the selection"},
    {"paste_clipboard_before", cmd_paste_clipboard_before, "Paste the system clipboard before the selection"},
    {"replace_selections_with_clipboard", cmd_replace_selections_with_clipboard,
     "Replace the selection with the system clipboard"},
    {"delete_char_backward", cmd_delete_char_backward, "Delete the character before the cursor"},
    {"delete_char_forward", cmd_delete_char_forward, "Delete the character after the cursor"},
    {"delete_word_backward", cmd_delete_word_backward, "Delete the word before the cursor"},
    {"delete_word_forward", cmd_delete_word_forward, "Delete the word after the cursor"},
    {"kill_to_line_start", cmd_kill_to_line_start, "Delete from the cursor to the start of the line"},
    {"kill_to_line_end", cmd_kill_to_line_end, "Delete from the cursor to the end of the line"},
    {"insert_newline", cmd_insert_newline, "Insert a line break"},
    {"insert_tab", cmd_insert_tab, "Insert a tab"},
    {"commit_undo_checkpoint", cmd_commit_undo_checkpoint, "End the current undo step"},
    // History
    {"undo", cmd_undo, "Undo the last change"},
    {"redo", cmd_redo, "Redo the change last undone"},
    {"earlier", cmd_earlier, "Go to an earlier state of the text, across undo branches"},
    {"later", cmd_later, "Go to a later state of the text, across undo branches"},
    // Placeholders
    {"no_op", cmd_no_op, "Do nothing; bind a key to this to unbind it"},
    {"not_implemented", cmd_not_implemented, "Say that the key's feature is not implemented yet"},
};

isize command_count(void) {
    return (isize)ARRAY_COUNT(COMMANDS);
}

const Command *command_at(isize index) {
    return &COMMANDS[index];
}

isize command_find(Str name) {
    isize i;
    if (name.len <= 0) return -1;
    // Building the keymaps looks up several hundred names at startup, so
    // this is on the path to the first frame. The first letter rules out
    // nearly every candidate before anything is measured or compared.
    for (i = 0; i < command_count(); i++) {
        const char *candidate = COMMANDS[i].name;
        if ((u8)candidate[0] != name.ptr[0]) continue;
        if (strlen(candidate) == (usize)name.len && memcmp(candidate, name.ptr, (usize)name.len) == 0) {
            return i;
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// The default keymap. This is data in the same form as a user's bindings;
// there are no keys anywhere else in the code.
//
// The keys are those Helix users know, taken from its documentation: the
// same key does the same job. Keys whose feature does not exist here yet
// are bound to `not_implemented`, at the end, so that the whole layout is
// visible in one place and nothing surprising happens on an unbound key.
// ---------------------------------------------------------------------------

#define N (1U << (u32)MODE_NORMAL)
#define I (1U << (u32)MODE_INSERT)
#define V (1U << (u32)MODE_SELECT)
#define P (1U << (u32)MODE_PROMPT)
#define K (1U << (u32)MODE_PICKER)

static const DefaultBinding DEFAULT_BINDINGS[] = {
    // --- Movement ---
    {N | V, "h", "move_left"},
    {N | V, "j", "move_down"},
    {N | V, "k", "move_up"},
    {N | V, "l", "move_right"},
    {N | V | I, "left", "move_left"},
    {N | V | I, "down", "move_down"},
    {N | V | I, "up", "move_up"},
    {N | V | I, "right", "move_right"},
    {N | V, "w", "next_word_start"},
    {N | V, "b", "prev_word_start"},
    {N | V, "e", "next_word_end"},
    {N | V, "W", "next_long_word_start"},
    {N | V, "B", "prev_long_word_start"},
    {N | V, "E", "next_long_word_end"},
    {N | V, "f", "find_next_char"},
    {N | V, "t", "find_till_char"},
    {N | V, "F", "find_prev_char"},
    {N | V, "T", "till_prev_char"},
    {N | V, "A-.", "repeat_last_motion"},
    {N | V, "G", "goto_line"},
    {N | V | I, "home", "goto_line_start"},
    {N | V | I, "end", "goto_line_end"},
    {N | V | I, "pageup", "page_up"},
    {N | V | I, "pagedown", "page_down"},
    {N | V, "C-b", "page_up"},
    {N | V, "C-f", "page_down"},
    {N | V, "C-u", "half_page_up"},
    {N | V, "C-d", "half_page_down"},

    // --- Goto mode ---
    {N | V, "g g", "goto_file_start"},
    {N | V, "g e", "goto_last_line"},
    {N | V, "g h", "goto_line_start"},
    {N | V, "g l", "goto_line_end"},
    {N | V, "g s", "goto_first_nonblank"},
    {N | V, "g t", "goto_window_top"},
    {N | V, "g c", "goto_window_center"},
    {N | V, "g b", "goto_window_bottom"},
    {N | V, "g j", "move_down"},
    {N | V, "g k", "move_up"},
    {N | V, "g |", "goto_column"},

    // --- Match mode ---
    {N | V, "m m", "match_brackets"},

    // --- View mode ---
    {N | V, "z z", "align_view_center"},
    {N | V, "z c", "align_view_center"},
    {N | V, "z t", "align_view_top"},
    {N | V, "z b", "align_view_bottom"},
    {N | V, "z j", "scroll_down"},
    {N | V, "z down", "scroll_down"},
    {N | V, "z k", "scroll_up"},
    {N | V, "z up", "scroll_up"},
    {N | V, "z C-f", "page_down"},
    {N | V, "z pagedown", "page_down"},
    {N | V, "z C-b", "page_up"},
    {N | V, "z pageup", "page_up"},
    {N | V, "z C-d", "half_page_down"},
    {N | V, "z C-u", "half_page_up"},

    // --- Selection ---
    {N | V, ";", "collapse_selection"},
    {N | V, "A-;", "flip_selections"},
    {N | V, "A-:", "ensure_selections_forward"},
    {N | V, ",", "keep_primary_selection"},
    {N | V, "A-,", "remove_primary_selection"},
    {N | V, "(", "rotate_selections_backward"},
    {N | V, ")", "rotate_selections_forward"},
    {N | V, "%", "select_all"},
    {N | V, "x", "extend_line_below"},
    {N | V, "X", "extend_to_line_bounds"},
    {N | V, "A-x", "shrink_to_line_bounds"},
    {N | V, "A-s", "split_selection_on_newline"},
    {N | V, "A-minus", "merge_selections"},
    {N | V, "_", "trim_selections"},
    {N | V, "C", "copy_selection_on_next_line"},
    {N | V, "A-C", "copy_selection_on_prev_line"},
    {N | V, "v", "select_mode"},

    // --- Changes ---
    {N | V, "i", "insert_mode"},
    {N | V, "a", "append_mode"},
    {N | V, "I", "insert_at_line_start"},
    {N | V, "A", "append_at_line_end"},
    {N | V, "o", "open_below"},
    {N | V, "O", "open_above"},
    {N | V, "d", "delete_selection"},
    {N | V, "A-d", "delete_selection_noyank"},
    {N | V, "c", "change_selection"},
    {N | V, "A-c", "change_selection_noyank"},
    {N | V, "r", "replace"},
    {N | V, "R", "replace_with_yanked"},
    {N | V, "~", "switch_case"},
    {N | V, "`", "to_lowercase"},
    {N | V, "A-`", "to_uppercase"},
    {N | V, ">", "indent"},
    {N | V, "<", "unindent"},
    {N | V, "J", "join_selections"},
    {N | V, "y", "yank"},
    {N | V, "p", "paste_after"},
    {N | V, "P", "paste_before"},
    {N | V, "u", "undo"},
    {N | V, "U", "redo"},
    {N | V, "A-u", "earlier"},
    {N | V, "A-U", "later"},

    // --- Modes ---
    {N | V | I, "esc", "normal_mode"},
    {N | V, ":", "command_mode"},

    // --- Insert mode ---
    {I, "backspace", "delete_char_backward"},
    {I, "C-h", "delete_char_backward"},
    {I, "S-backspace", "delete_char_backward"},
    {I, "del", "delete_char_forward"},
    {I, "C-d", "delete_char_forward"},
    {I, "C-w", "delete_word_backward"},
    {I, "A-backspace", "delete_word_backward"},
    {I, "A-d", "delete_word_forward"},
    {I, "A-del", "delete_word_forward"},
    {I, "C-u", "kill_to_line_start"},
    {I, "C-k", "kill_to_line_end"},
    {I, "enter", "insert_newline"},
    {I, "C-j", "insert_newline"},
    {I, "tab", "insert_tab"},
    {I, "C-s", "commit_undo_checkpoint"},

    // --- The command line ---
    {N | V, "\"", "select_register"},
    {I, "C-r", "insert_register"},
    {N | V, "space y", "yank_to_clipboard"},
    {N | V, "space Y", "yank_main_selection_to_clipboard"},
    {N | V, "space p", "paste_clipboard_after"},
    {N | V, "space P", "paste_clipboard_before"},
    {N | V, "space R", "replace_selections_with_clipboard"},

    {N | V, "g n", "goto_next_buffer"},
    {N | V, "g p", "goto_previous_buffer"},
    {N | V, "g a", "goto_last_accessed_file"},

    {N | V, "C-o", "jump_backward"},
    {N | V, "C-i", "jump_forward"},
    {N | V, "tab", "jump_forward"},
    {N | V, "C-s", "save_selection"},

    {N | V, "Q", "record_macro"},
    {N | V, "q", "replay_macro"},
    {N | V, ".", "repeat_last_insert"},

    // The files of the project, and those below the current directory.
    {N | V, "space f", "file_picker"},
    {N | V, "space F", "file_picker_in_current_directory"},
    {N | V, "space b", "buffer_picker"},
    {N | V, "space /", "global_search"},

    // By the syntax tree.
    {N | V, "A-o", "expand_selection"},
    {N | V, "A-up", "expand_selection"},
    {N | V, "A-i", "shrink_selection"},
    {N | V, "A-down", "shrink_selection"},
    {N | V, "A-n", "select_next_sibling"},
    {N | V, "A-right", "select_next_sibling"},
    {N | V, "A-p", "select_prev_sibling"},
    {N | V, "A-left", "select_prev_sibling"},
    {N | V, "A-a", "select_all_siblings"},
    {N | V, "A-I", "select_all_children"},
    {N | V, "A-e", "move_parent_node_end"},
    {N | V, "A-b", "move_parent_node_start"},
    {N | V, "m s", "surround_add"},
    {N | V, "m r", "surround_replace"},
    {N | V, "m d", "surround_delete"},
    {N | V, "m a", "select_textobject_around"},
    {N | V, "m i", "select_textobject_inside"},
    {N | V, "] f", "goto_next_function"},
    {N | V, "[ f", "goto_prev_function"},
    {N | V, "] t", "goto_next_class"},
    {N | V, "[ t", "goto_prev_class"},
    {N | V, "] a", "goto_next_parameter"},
    {N | V, "[ a", "goto_prev_parameter"},
    {N | V, "] c", "goto_next_comment"},
    {N | V, "[ c", "goto_prev_comment"},
    {N | V, "] T", "goto_next_test"},
    {N | V, "[ T", "goto_prev_test"},
    {N | V, "] d", "goto_next_diagnostic"},
    {N | V, "[ d", "goto_prev_diagnostic"},
    {N | V, "[ D", "goto_first_diagnostic"},
    {N | V, "] D", "goto_last_diagnostic"},
    {N | V, "g d", "goto_definition"},
    {N | V, "g D", "goto_declaration"},
    {N | V, "g y", "goto_type_definition"},
    {N | V, "g i", "goto_implementation"},
    {N | V, "g r", "goto_reference"},
    {N | V, "space d", "diagnostics_picker"},

    {K, "down", "picker_next"},
    {K, "C-n", "picker_next"},
    {K, "tab", "picker_next"},
    {K, "up", "picker_previous"},
    {K, "C-p", "picker_previous"},
    {K, "S-tab", "picker_previous"},
    {K, "pagedown", "picker_page_down"},
    {K, "C-d", "picker_page_down"},
    {K, "pageup", "picker_page_up"},
    {K, "C-u", "picker_page_up"},
    {K, "home", "picker_first"},
    {K, "end", "picker_last"},
    {K, "enter", "picker_accept"},
    {K, "esc", "picker_cancel"},
    {K, "C-c", "picker_cancel"},
    {K, "backspace", "picker_delete_char"},
    {K, "C-h", "picker_delete_char"},

    {N | V, "/", "search"},
    {N | V, "?", "rsearch"},
    {N | V, "n", "search_next"},
    {N | V, "N", "search_prev"},
    {N | V, "*", "search_selection_detect_word_boundaries"},
    {N | V, "A-*", "search_selection"},
    {N | V, "s", "select_regex"},
    {N | V, "S", "split_selection"},
    {N | V, "K", "keep_selections"},
    {N | V, "A-K", "remove_selections"},

    {P, "enter", "prompt_accept"},
    {P, "esc", "prompt_cancel"},
    {P, "C-c", "prompt_cancel"},
    {P, "backspace", "prompt_delete_char"},
    {P, "C-h", "prompt_delete_char"},
    {P, "C-u", "prompt_clear"},

    // --- Helix keys whose features are still to come ---
    // Selecting and splitting by regular expression
    {N | V, "&", "not_implemented"},
    {N | V, "A-_", "not_implemented"},
    {N | V, "A-(", "not_implemented"},
    {N | V, "A-)", "not_implemented"},
    {N | V, "A-J", "not_implemented"},
    // Numbers, formatting and comments
    {N | V, "C-a", "not_implemented"},
    {N | V, "C-x", "not_implemented"},
    {N | V, "=", "not_implemented"},
    {N | V, "C-c", "not_implemented"},
    // Shell
    {N | V, "|", "not_implemented"},
    {N | V, "A-|", "not_implemented"},
    {N | V, "!", "not_implemented"},
    {N | V, "A-!", "not_implemented"},
    {N | V, "$", "not_implemented"},
    // Goto mode: files, buffers, language server
    {N | V, "g f", "not_implemented"},
    {N | V, "g m", "not_implemented"},
    {N | V, "g .", "not_implemented"},
    {N | V, "g w", "not_implemented"},
    // View mode: the rest
    {N | V, "z m", "not_implemented"},
    {N | V, "Z", "not_implemented"},
    // Windows
    {N | V, "C-w", "not_implemented"},
    // Space mode: pickers, language server, clipboard
    {N | V, "space j", "not_implemented"},
    {N | V, "space g", "not_implemented"},
    {N | V, "space G", "not_implemented"},
    {N | V, "space k", "not_implemented"},
    {N | V, "space s", "not_implemented"},
    {N | V, "space S", "not_implemented"},
    {N | V, "space D", "not_implemented"},
    {N | V, "space r", "not_implemented"},
    {N | V, "space a", "not_implemented"},
    {N | V, "space h", "not_implemented"},
    {N | V, "space '", "not_implemented"},
    {N | V, "space c", "not_implemented"},
    {N | V, "space C", "not_implemented"},
    {N | V, "space A-c", "not_implemented"},
    {N | V, "space w", "not_implemented"},
    {N | V, "space ?", "not_implemented"},
    // Next and previous: diagnostics, functions, changes, paragraphs
    {N | V, "] p", "not_implemented"},
    {N | V, "[ p", "not_implemented"},
    {N | V, "] g", "not_implemented"},
    {N | V, "[ g", "not_implemented"},
    {N | V, "] G", "not_implemented"},
    {N | V, "[ G", "not_implemented"},
    {N | V, "] space", "not_implemented"},
    {N | V, "[ space", "not_implemented"},
    // Insert mode
    {I, "C-x", "not_implemented"},
};

#undef N
#undef I
#undef V
#undef P
#undef K

isize default_binding_count(void) {
    return (isize)ARRAY_COUNT(DEFAULT_BINDINGS);
}

const DefaultBinding *default_binding_at(isize index) {
    return &DEFAULT_BINDINGS[index];
}
